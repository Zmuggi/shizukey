// Fake adbd for host tests, built on BoringSSL like the real adbd.
//
//  port P+0: pairing server (TLS 1.3, exporter, SPAKE2 bob, AES-128-GCM PeerInfo)
//  port P+1: wireless-debugging connect server (CNXN -> STLS -> TLS 1.3 with client cert check)
//  port P+2: classic RSA AUTH (token signature / public key "user confirmation"), like USB
//
// Keys learned through pairing or AUTH confirmation are trusted afterwards,
// exactly like adbd's adb_keys.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/aead.h>
#include <openssl/base64.h>
#include <openssl/bn.h>
#include <openssl/bytestring.h>
#include <openssl/curve25519.h>
#include <openssl/digest.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/hkdf.h>
#include <openssl/mem.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

static std::mutex g_mu;
static std::vector<std::string> g_trusted;  // adb public key strings (base64 part)
static std::string g_code = "123456";
static std::atomic<int> g_failures{0};

#define CHECK(x)                                                     \
    do {                                                             \
        if (!(x)) {                                                  \
            fprintf(stderr, "[fake_adbd] CHECK failed: %s (line %d)\n", #x, __LINE__); \
            ERR_print_errors_fp(stderr);                             \
            g_failures++;                                            \
            return;                                                  \
        }                                                            \
    } while (0)

// ---------------------------------------------------------------- helpers
static bool read_full(int fd, void *buf, size_t n) {
    uint8_t *p = (uint8_t *)buf;
    while (n) {
        ssize_t r = recv(fd, p, n, 0);
        if (r <= 0) return false;
        p += r;
        n -= r;
    }
    return true;
}
static bool write_full(int fd, const void *buf, size_t n) {
    const uint8_t *p = (const uint8_t *)buf;
    while (n) {
        ssize_t r = send(fd, p, n, MSG_NOSIGNAL);
        if (r <= 0) return false;
        p += r;
        n -= r;
    }
    return true;
}
static bool ssl_read_full(SSL *s, void *buf, size_t n) {
    uint8_t *p = (uint8_t *)buf;
    while (n) {
        int r = SSL_read(s, p, (int)n);
        if (r <= 0) return false;
        p += r;
        n -= r;
    }
    return true;
}
static bool ssl_write_full(SSL *s, const void *buf, size_t n) { return SSL_write(s, buf, (int)n) == (int)n; }

static bssl::UniquePtr<EVP_PKEY> g_pkey;
static bssl::UniquePtr<X509> g_cert;

static void make_server_identity() {
    bssl::UniquePtr<RSA> rsa(RSA_new());
    bssl::UniquePtr<BIGNUM> e(BN_new());
    BN_set_word(e.get(), RSA_F4);
    RSA_generate_key_ex(rsa.get(), 2048, e.get(), nullptr);
    g_pkey.reset(EVP_PKEY_new());
    EVP_PKEY_assign_RSA(g_pkey.get(), rsa.release());
    g_cert.reset(X509_new());
    X509_set_version(g_cert.get(), 2);
    ASN1_INTEGER_set(X509_get_serialNumber(g_cert.get()), 1);
    X509_gmtime_adj(X509_getm_notBefore(g_cert.get()), 0);
    X509_gmtime_adj(X509_getm_notAfter(g_cert.get()), 3600);
    X509_set_pubkey(g_cert.get(), g_pkey.get());
    X509_NAME *name = X509_get_subject_name(g_cert.get());
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, (const uint8_t *)"fake-adbd", -1, -1, 0);
    X509_set_issuer_name(g_cert.get(), name);
    X509_sign(g_cert.get(), g_pkey.get(), EVP_sha256());
}

static int accept_any(X509_STORE_CTX *, void *) { return 1; }

static bssl::UniquePtr<SSL_CTX> make_ctx() {
    bssl::UniquePtr<SSL_CTX> ctx(SSL_CTX_new(TLS_method()));
    SSL_CTX_set_min_proto_version(ctx.get(), TLS1_3_VERSION);
    SSL_CTX_set_max_proto_version(ctx.get(), TLS1_3_VERSION);
    SSL_CTX_use_certificate(ctx.get(), g_cert.get());
    SSL_CTX_use_PrivateKey(ctx.get(), g_pkey.get());
    SSL_CTX_set_verify(ctx.get(), SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, nullptr);
    SSL_CTX_set_cert_verify_callback(ctx.get(), accept_any, nullptr);
    return ctx;
}

// Decodes Android's RSAPublicKey struct from "<base64> <name>" into an RSA.
static bssl::UniquePtr<RSA> decode_adb_pubkey(const std::string &s, std::string *b64_out) {
    std::string b64 = s.substr(0, s.find(' '));
    if (b64_out) *b64_out = b64;
    size_t maxlen = 0;
    EVP_DecodedLength(&maxlen, b64.size());
    std::vector<uint8_t> raw(maxlen);
    size_t len = 0;
    if (!EVP_DecodeBase64(raw.data(), &len, raw.size(), (const uint8_t *)b64.data(), b64.size())) return nullptr;
    if (len != 524) return nullptr;
    auto le32 = [&](size_t off) { return (uint32_t)raw[off] | raw[off + 1] << 8 | raw[off + 2] << 16 | (uint32_t)raw[off + 3] << 24; };
    if (le32(0) != 64) return nullptr;
    bssl::UniquePtr<BIGNUM> n(BN_le2bn(raw.data() + 8, 256, nullptr));
    bssl::UniquePtr<BIGNUM> rr(BN_le2bn(raw.data() + 8 + 256, 256, nullptr));
    bssl::UniquePtr<BIGNUM> e(BN_new());
    BN_set_word(e.get(), le32(8 + 512));
    // Check n0inv = -1/n mod 2^32 and rr = 2^4096 mod n (what adbd's verifier relies on).
    uint32_t n0 = le32(8);  // lowest word of the little-endian modulus
    if ((uint32_t)(n0 * le32(4)) != 0xffffffffu) {
        fprintf(stderr, "[fake_adbd] n0inv wrong\n");
        return nullptr;
    }
    bssl::UniquePtr<BIGNUM> r(BN_new()), rr2(BN_new());
    bssl::UniquePtr<BN_CTX> bctx(BN_CTX_new());
    BN_set_bit(r.get(), 4096);
    BN_mod(rr2.get(), r.get(), n.get(), bctx.get());
    if (BN_cmp(rr.get(), rr2.get()) != 0) {
        fprintf(stderr, "[fake_adbd] rr wrong\n");
        return nullptr;
    }
    bssl::UniquePtr<RSA> rsa(RSA_new_public_key(n.get(), e.get()));
    return rsa;
}

static bool cert_matches_key(X509 *cert, RSA *key) {
    bssl::UniquePtr<EVP_PKEY> pk(X509_get_pubkey(cert));
    if (!pk) return false;
    const RSA *crsa = EVP_PKEY_get0_RSA(pk.get());
    if (!crsa) return false;
    return BN_cmp(RSA_get0_n(crsa), RSA_get0_n(key)) == 0 && BN_cmp(RSA_get0_e(crsa), RSA_get0_e(key)) == 0;
}

static bool is_trusted(const std::string &b64) {
    std::lock_guard<std::mutex> l(g_mu);
    for (auto &k : g_trusted)
        if (k == b64) return true;
    return false;
}

// ------------------------------------------------------------ pairing server
static void pairing_session(int fd) {
    auto ctx = make_ctx();
    bssl::UniquePtr<SSL> ssl(SSL_new(ctx.get()));
    SSL_set_fd(ssl.get(), fd);
    if (SSL_accept(ssl.get()) != 1) {
        fprintf(stderr, "[fake_adbd] pairing TLS accept failed\n");
        ERR_print_errors_fp(stderr);
        g_failures++;
        return;
    }
    static const char kLabel[] = "adb-label";
    uint8_t ekm[64];
    CHECK(SSL_export_keying_material(ssl.get(), ekm, sizeof(ekm), kLabel, sizeof(kLabel), nullptr, 0, 0));
    std::vector<uint8_t> pw(g_code.begin(), g_code.end());
    pw.insert(pw.end(), ekm, ekm + 64);

    static const uint8_t kClientName[] = "adb pair client";
    static const uint8_t kServerName[] = "adb pair server";
    bssl::UniquePtr<SPAKE2_CTX> sp(
        SPAKE2_CTX_new(spake2_role_bob, kServerName, sizeof(kServerName), kClientName, sizeof(kClientName)));
    uint8_t mymsg[32];
    size_t mymsg_len = 0;
    CHECK(SPAKE2_generate_msg(sp.get(), mymsg, &mymsg_len, sizeof(mymsg), pw.data(), pw.size()));

    auto send_pkt = [&](uint8_t type, const uint8_t *p, uint32_t n) {
        uint8_t h[6] = {1, type, (uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n};
        return ssl_write_full(ssl.get(), h, 6) && ssl_write_full(ssl.get(), p, n);
    };
    auto recv_pkt = [&](uint8_t type, std::vector<uint8_t> *out) {
        uint8_t h[6];
        if (!ssl_read_full(ssl.get(), h, 6)) return false;
        uint32_t n = (uint32_t)h[2] << 24 | h[3] << 16 | h[4] << 8 | h[5];
        if (h[0] != 1 || h[1] != type || n == 0 || n > 16384) return false;
        out->resize(n);
        return ssl_read_full(ssl.get(), out->data(), n);
    };

    CHECK(send_pkt(0, mymsg, mymsg_len));
    std::vector<uint8_t> theirs;
    CHECK(recv_pkt(0, &theirs));
    uint8_t keymat[64];
    size_t keymat_len = 0;
    CHECK(SPAKE2_process_msg(sp.get(), keymat, &keymat_len, sizeof(keymat), theirs.data(), theirs.size()));

    uint8_t key[16];
    static const uint8_t info[] = "adb pairing_auth aes-128-gcm key";
    CHECK(HKDF(key, sizeof(key), EVP_sha256(), keymat, keymat_len, nullptr, 0, info, sizeof(info) - 1));
    bssl::ScopedEVP_AEAD_CTX aead;
    CHECK(EVP_AEAD_CTX_init(aead.get(), EVP_aead_aes_128_gcm(), key, sizeof(key), EVP_AEAD_DEFAULT_TAG_LENGTH,
                            nullptr));
    uint8_t nonce[12] = {0};

    // Server's PeerInfo: ADB_DEVICE_GUID
    std::vector<uint8_t> info_plain(8192, 0);
    info_plain[0] = 1;
    const char *guid = "adb-FAKESERIAL-a1b2c3";
    memcpy(info_plain.data() + 1, guid, strlen(guid));
    std::vector<uint8_t> ct(8192 + 16);
    size_t ct_len = 0;
    CHECK(EVP_AEAD_CTX_seal(aead.get(), ct.data(), &ct_len, ct.size(), nonce, 12, info_plain.data(), 8192, nullptr,
                            0));
    // adbd reads the client's PeerInfo after writing its own.
    CHECK(send_pkt(1, ct.data(), (uint32_t)ct_len));
    std::vector<uint8_t> enc;
    CHECK(recv_pkt(1, &enc));
    std::vector<uint8_t> plain(enc.size());
    size_t plain_len = 0;
    if (!EVP_AEAD_CTX_open(aead.get(), plain.data(), &plain_len, plain.size(), nonce, 12, enc.data(), enc.size(),
                           nullptr, 0)) {
        fprintf(stderr, "[fake_adbd] pairing: cannot decrypt client PeerInfo (wrong code)\n");
        return;  // expected for the wrong-code test; just drop the connection like adbd
    }
    CHECK(plain_len == 8192);
    CHECK(plain[0] == 0);  // ADB_RSA_PUB_KEY
    std::string pub((const char *)plain.data() + 1);
    std::string b64;
    auto rsa = decode_adb_pubkey(pub, &b64);
    CHECK(rsa != nullptr);
    // The key sent in PeerInfo must be the key of the TLS client certificate.
    bssl::UniquePtr<X509> peer(SSL_get_peer_certificate(ssl.get()));
    CHECK(peer && cert_matches_key(peer.get(), rsa.get()));
    {
        std::lock_guard<std::mutex> l(g_mu);
        g_trusted.push_back(b64);
    }
    fprintf(stderr, "[fake_adbd] paired key '%s...'\n", pub.substr(pub.find(' ')).c_str());
}

// ------------------------------------------------------------ ADB messages
struct Msg {
    uint32_t cmd, a0, a1;
    std::vector<uint8_t> data;
};
template <typename R>
static bool recv_msg(R rd, Msg *m) {
    uint8_t h[24];
    if (!rd(h, 24)) return false;
    auto le = [&](int o) { return (uint32_t)h[o] | h[o + 1] << 8 | h[o + 2] << 16 | (uint32_t)h[o + 3] << 24; };
    m->cmd = le(0);
    m->a0 = le(4);
    m->a1 = le(8);
    uint32_t len = le(12), sum = le(16), magic = le(20);
    if (magic != (m->cmd ^ 0xffffffffu)) return false;
    m->data.resize(len);
    if (len && !rd(m->data.data(), len)) return false;
    uint32_t s = 0;
    for (auto b : m->data) s += b;
    if (s != sum) {
        fprintf(stderr, "[fake_adbd] checksum mismatch\n");
        return false;
    }
    return true;
}
template <typename W>
static bool send_msg(W wr, uint32_t cmd, uint32_t a0, uint32_t a1, const void *data, size_t len) {
    uint8_t h[24];
    uint32_t sum = 0;
    for (size_t i = 0; i < len; i++) sum += ((const uint8_t *)data)[i];
    uint32_t v[6] = {cmd, a0, a1, (uint32_t)len, sum, cmd ^ 0xffffffffu};
    for (int i = 0; i < 6; i++)
        for (int j = 0; j < 4; j++) h[i * 4 + j] = (uint8_t)(v[i] >> (8 * j));
    return wr(h, 24) && (len == 0 || wr(data, len));
}

static const uint32_t CNXN = 0x4e584e43, AUTH = 0x48545541, OPEN = 0x4e45504f, OKAY = 0x59414b4f,
                      CLSE = 0x45534c43, WRTE = 0x45545257, STLS = 0x534c5453;

// Serves shell streams until the client disconnects.
template <typename R, typename W>
static void serve_streams(R rd, W wr) {
    const char banner[] = "device::ro.product.name=fake;ro.product.model=Fake Phone 9;ro.product.device=fake;features=shell_v2";
    send_msg(wr, CNXN, 0x01000001, 256 * 1024, banner, sizeof(banner));
    uint32_t next_remote = 100;
    bool shizuku_running = false;
    Msg m;
    while (recv_msg(rd, &m)) {
        if (m.cmd != OPEN) continue;
        std::string svc((const char *)m.data.data());
        uint32_t local = m.a0, me = next_remote++;
        std::string out;
        if (svc == "shell:refuse-me") {
            send_msg(wr, CLSE, 0, local, nullptr, 0);
            continue;
        }
        if (svc.rfind("shell:", 0) == 0) {
            std::string cmd = svc.substr(6);
            if (cmd.find("pidof shizuku_server") != std::string::npos)
                out = shizuku_running ? "4242\n" : "";
            else if (cmd.find("libshizuku.so") != std::string::npos) {
                shizuku_running = true;
                out = "info: starter begin\ninfo: shizuku_server pid is 4242\ninfo: shizuku_starter exit with 0\n";
            } else if (cmd.find("getprop sys.boot_completed") != std::string::npos)
                out = "1\n";
            else if (cmd.find("big") != std::string::npos)
                out = std::string(10000, 'x');
            else
                out = "ran: " + cmd + "\n";
        } else {
            send_msg(wr, CLSE, 0, local, nullptr, 0);
            continue;
        }
        send_msg(wr, OKAY, me, local, nullptr, 0);
        for (size_t off = 0; off < out.size(); off += 4096) {
            size_t n = std::min<size_t>(4096, out.size() - off);
            send_msg(wr, WRTE, me, local, out.data() + off, n);
            Msg ack;
            if (!recv_msg(rd, &ack) || ack.cmd != OKAY) return;
        }
        send_msg(wr, CLSE, me, local, nullptr, 0);
        Msg c;
        if (!recv_msg(rd, &c) || c.cmd != CLSE) return;
    }
}

// --------------------------------------------------- wireless connect server
static void connect_session(int fd) {
    auto rd = [&](void *b, size_t n) { return read_full(fd, b, n); };
    auto wr = [&](const void *b, size_t n) { return write_full(fd, b, n); };
    Msg m;
    CHECK(recv_msg(rd, &m) && m.cmd == CNXN);
    CHECK(send_msg(wr, STLS, 0x01000000, 0, nullptr, 0));
    CHECK(recv_msg(rd, &m) && m.cmd == STLS);
    auto ctx = make_ctx();
    bssl::UniquePtr<SSL> ssl(SSL_new(ctx.get()));
    SSL_set_fd(ssl.get(), fd);
    if (SSL_accept(ssl.get()) != 1) {
        fprintf(stderr, "[fake_adbd] connect TLS accept failed\n");
        return;
    }
    // adbd accepts the TLS client only if its key is in adb_keys.
    bssl::UniquePtr<X509> peer(SSL_get_peer_certificate(ssl.get()));
    CHECK(peer);
    bool ok = false;
    {
        std::lock_guard<std::mutex> l(g_mu);
        for (auto &k : g_trusted) {
            auto rsa = decode_adb_pubkey(k + " x", nullptr);
            if (rsa && cert_matches_key(peer.get(), rsa.get())) ok = true;
        }
    }
    if (!ok) {
        fprintf(stderr, "[fake_adbd] connect: unknown client key, closing\n");
        return;
    }
    auto srd = [&](void *b, size_t n) { return ssl_read_full(ssl.get(), b, n); };
    auto swr = [&](const void *b, size_t n) { return ssl_write_full(ssl.get(), b, n); };
    // Like adbd (adbd_auth_verified -> send_connect): the device sends CNXN
    // right after the TLS handshake; the host does not resend its CNXN.
    serve_streams(srd, swr);
}

// ------------------------------------------------------ classic AUTH server
static void auth_session(int fd) {
    auto rd = [&](void *b, size_t n) { return read_full(fd, b, n); };
    auto wr = [&](const void *b, size_t n) { return write_full(fd, b, n); };
    Msg m;
    CHECK(recv_msg(rd, &m) && m.cmd == CNXN);
    for (;;) {
        uint8_t token[20];
        RAND_bytes(token, sizeof(token));
        CHECK(send_msg(wr, AUTH, 1, 0, token, sizeof(token)));
        CHECK(recv_msg(rd, &m) && m.cmd == AUTH);
        if (m.a0 == 2) {  // signature
            bool verified = false;
            std::lock_guard<std::mutex> l(g_mu);
            for (auto &k : g_trusted) {
                auto rsa = decode_adb_pubkey(k + " x", nullptr);
                if (rsa && RSA_verify(NID_sha1, token, sizeof(token), m.data.data(), m.data.size(), rsa.get()))
                    verified = true;
            }
            if (verified) break;
            continue;  // adbd sends a fresh token
        }
        if (m.a0 == 3) {  // public key -> "user taps Allow" after a short delay
            CHECK(!m.data.empty() && m.data.back() == 0);
            std::string pub((const char *)m.data.data());
            std::string b64;
            CHECK(decode_adb_pubkey(pub, &b64) != nullptr);
            usleep(300 * 1000);
            std::lock_guard<std::mutex> l(g_mu);
            g_trusted.push_back(b64);
            break;
        }
        CHECK(false);
    }
    serve_streams(rd, wr);
}

static int listen_on(int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, (sockaddr *)&a, sizeof(a)) != 0 || listen(s, 8) != 0) {
        perror("bind");
        exit(2);
    }
    return s;
}

int main(int argc, char **argv) {
    int base = argc > 1 ? atoi(argv[1]) : 37000;
    make_server_identity();
    void (*handlers[3])(int) = {pairing_session, connect_session, auth_session};
    std::vector<std::thread> threads;
    for (int i = 0; i < 3; i++) {
        int ls = listen_on(base + i);
        threads.emplace_back([ls, h = handlers[i]] {
            for (;;) {
                int c = accept(ls, nullptr, nullptr);
                if (c < 0) continue;
                std::thread([c, h] {
                    h(c);
                    close(c);
                }).detach();
            }
        });
    }
    fprintf(stderr, "[fake_adbd] listening on %d..%d\n", base, base + 2);
    // Exit when stdin closes; report internal check failures via exit code.
    char buf[16];
    while (read(0, buf, sizeof(buf)) > 0) {
    }
    fprintf(stderr, "[fake_adbd] internal failures: %d\n", g_failures.load());
    _exit(g_failures.load() ? 1 : 0);
}
