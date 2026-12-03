/*
 * Android 11+ wireless-debugging pairing client
 * (protocol of system/core/adb/pairing_connection + pairing_auth):
 *
 *   TLS 1.3 (any cert) -> password = code || TLS exporter("adb-label\0", 64)
 *   -> SPAKE2 messages -> HKDF-SHA256 -> AES-128-GCM encrypted PeerInfo exchange.
 */
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "adb.h"
#include "adb_port.h"
#include "mbedtls/gcm.h"
#include "mbedtls/hkdf.h"
#include "mbedtls/md.h"
#include "mbedtls/platform_util.h"
#include "spake2.h"

static const char *TAG = "adb_pair";

#define PAIR_VERSION 1
#define PAIR_TYPE_SPAKE2_MSG 0
#define PAIR_TYPE_PEER_INFO 1
#define PEER_INFO_SIZE 8192
#define MAX_PAYLOAD (PEER_INFO_SIZE * 2)
#define GCM_TAG 16
#define IO_TIMEOUT_MS 15000

static const uint8_t kClientName[] = "adb pair client"; /* names include the NUL, as in AOSP */
static const uint8_t kServerName[] = "adb pair server";
static const char kExportLabel[] = "adb-label"; /* label includes the NUL (sizeof) */
static const char kHkdfInfo[] = "adb pairing_auth aes-128-gcm key";

static int write_packet(adb_io_t *io, uint8_t type, const uint8_t *payload, uint32_t len) {
    uint8_t h[6] = {PAIR_VERSION, type, (uint8_t)(len >> 24), (uint8_t)(len >> 16), (uint8_t)(len >> 8),
                    (uint8_t)len};
    int rc = io->send(io, h, sizeof(h));
    if (rc == ADB_OK) rc = io->send(io, payload, len);
    return rc;
}

static int read_header(adb_io_t *io, uint8_t want_type, uint32_t *len) {
    uint8_t h[6];
    int rc = io->recv(io, h, sizeof(h), IO_TIMEOUT_MS);
    if (rc != ADB_OK) return rc;
    uint32_t n = ((uint32_t)h[2] << 24) | ((uint32_t)h[3] << 16) | ((uint32_t)h[4] << 8) | h[5];
    if (h[0] != PAIR_VERSION || h[1] != want_type || n == 0 || n > MAX_PAYLOAD) {
        ADB_LOGW(TAG, "bad pairing header v=%u t=%u len=%u", h[0], h[1], (unsigned)n);
        return ADB_ERR_PROTO;
    }
    *len = n;
    return ADB_OK;
}

static void nonce_for(uint64_t seq, uint8_t nonce[12]) {
    memset(nonce, 0, 12);
    for (int i = 0; i < 8; i++) nonce[i] = (uint8_t)(seq >> (8 * i)); /* little-endian counter */
}

int adb_pair(const char *host, uint16_t port, const char *code, adb_key_t *key, adb_pair_result_t *res) {
    if (!key->ready || !code || !*code) return ADB_ERR_ARG;
    if (res) memset(res, 0, sizeof(*res));

    int rc;
    int fd = -1;
    size_t code_len = 0;
    uint32_t n = 0;
    adb_io_t *io = NULL;
    uint8_t msg[32], key_material[64], aes_key[16], nonce[12];
    adb_tls_t *tls = NULL;
    uint8_t *peer = NULL, *buf = NULL, *pw = NULL;
    spake2_ctx_t sp;
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    memset(&sp, 0, sizeof(sp));

    fd = adb_tcp_connect(host, port, 5000);
    if (fd < 0) {
        rc = fd;
        goto out;
    }
    tls = adb_tls_new();
    if (!tls) {
        rc = ADB_ERR_NOMEM;
        goto out;
    }
    rc = adb_tls_handshake(tls, fd, key, IO_TIMEOUT_MS);
    if (rc != ADB_OK) goto out;
    io = adb_tls_io(tls);

    /* password = pairing code || exported keying material */
    code_len = strlen(code);
    pw = malloc(code_len + 64);
    if (!pw) {
        rc = ADB_ERR_NOMEM;
        goto out;
    }
    memcpy(pw, code, code_len);
    rc = adb_tls_export(tls, kExportLabel, sizeof(kExportLabel), pw + code_len, 64);
    if (rc != ADB_OK) goto out;

    spake2_init(&sp, SPAKE2_ROLE_ALICE, kClientName, sizeof(kClientName), kServerName, sizeof(kServerName));
    if (spake2_generate_msg(&sp, msg, pw, code_len + 64) != 0) {
        rc = ADB_ERR_CRYPTO;
        goto out;
    }
    rc = write_packet(io, PAIR_TYPE_SPAKE2_MSG, msg, sizeof(msg));
    if (rc != ADB_OK) goto out;

    rc = read_header(io, PAIR_TYPE_SPAKE2_MSG, &n);
    if (rc != ADB_OK) goto out;
    buf = malloc(PEER_INFO_SIZE + GCM_TAG);
    peer = calloc(1, PEER_INFO_SIZE);
    if (!buf || !peer || n > PEER_INFO_SIZE + GCM_TAG) {
        rc = buf && peer ? ADB_ERR_PROTO : ADB_ERR_NOMEM;
        goto out;
    }
    rc = io->recv(io, buf, n, IO_TIMEOUT_MS);
    if (rc != ADB_OK) goto out;
    if (spake2_process_msg(&sp, key_material, buf, n) != 0) {
        rc = ADB_ERR_PAIR;
        goto out;
    }

    rc = mbedtls_hkdf(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), NULL, 0, key_material, sizeof(key_material),
                      (const unsigned char *)kHkdfInfo, sizeof(kHkdfInfo) - 1, aes_key, sizeof(aes_key));
    mbedtls_platform_zeroize(key_material, sizeof(key_material));
    if (rc == 0) rc = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, aes_key, 128);
    mbedtls_platform_zeroize(aes_key, sizeof(aes_key));
    if (rc != 0) {
        rc = ADB_ERR_CRYPTO;
        goto out;
    }

    /* Our PeerInfo: type ADB_RSA_PUB_KEY (0) + "<base64> <name>\0" */
    peer[0] = 0;
    memcpy(peer + 1, key->pubkey, key->pubkey_len + 1);
    nonce_for(0, nonce);
    if (mbedtls_gcm_crypt_and_tag(&gcm, MBEDTLS_GCM_ENCRYPT, PEER_INFO_SIZE, nonce, sizeof(nonce), NULL, 0, peer,
                                  buf, GCM_TAG, buf + PEER_INFO_SIZE) != 0) {
        rc = ADB_ERR_CRYPTO;
        goto out;
    }
    rc = write_packet(io, PAIR_TYPE_PEER_INFO, buf, PEER_INFO_SIZE + GCM_TAG);
    if (rc != ADB_OK) goto out;

    rc = read_header(io, PAIR_TYPE_PEER_INFO, &n);
    if (rc != ADB_OK) {
        /* adbd drops the connection if it cannot decrypt our PeerInfo. */
        if (rc == ADB_ERR_IO) rc = ADB_ERR_PAIR;
        goto out;
    }
    if (n != PEER_INFO_SIZE + GCM_TAG) {
        rc = ADB_ERR_PROTO;
        goto out;
    }
    rc = io->recv(io, buf, n, IO_TIMEOUT_MS);
    if (rc != ADB_OK) goto out;
    nonce_for(0, nonce);
    if (mbedtls_gcm_auth_decrypt(&gcm, PEER_INFO_SIZE, nonce, sizeof(nonce), NULL, 0, buf + PEER_INFO_SIZE,
                                 GCM_TAG, buf, peer) != 0) {
        rc = ADB_ERR_PAIR;
        goto out;
    }
    if (res) {
        size_t j = 0;
        for (size_t i = 1; i < PEER_INFO_SIZE && peer[i] && j < sizeof(res->peer_info) - 1; i++)
            if (peer[i] >= 0x20 && peer[i] < 0x7f) res->peer_info[j++] = (char)peer[i];
        res->peer_info[j] = 0;
    }
    ADB_LOGI(TAG, "paired with %s", res ? res->peer_info : "device");
    rc = ADB_OK;

out:
    spake2_clear(&sp);
    mbedtls_gcm_free(&gcm);
    if (pw) {
        mbedtls_platform_zeroize(pw, code_len + 64);
        free(pw);
    }
    free(buf);
    free(peer);
    adb_tls_free(tls);
    if (fd >= 0) close(fd);
    return rc;
}
