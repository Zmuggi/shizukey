/* TCP socket helpers and TLS 1.3 transport (mbedTLS) for ADB. */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include "adb.h"
#include "adb_port.h"
#include "mbedtls/ssl.h"
#include "psa/crypto.h"

static const char *TAG = "adb_net";

/* Local copies of mbedTLS net error codes (avoids requiring MBEDTLS_NET_C). */
#define NET_SEND_FAILED (-0x004E)
#define NET_RECV_FAILED (-0x004C)

int adb_init(void) {
    psa_status_t st = psa_crypto_init();
    if (st != PSA_SUCCESS) {
        ADB_LOGE(TAG, "psa_crypto_init failed: %d", (int)st);
        return ADB_ERR_CRYPTO;
    }
    return ADB_OK;
}

const char *adb_strerror(int err) {
    switch (err) {
        case ADB_OK: return "ok";
        case ADB_ERR_IO: return "connection lost";
        case ADB_ERR_TIMEOUT: return "timeout";
        case ADB_ERR_PROTO: return "protocol error";
        case ADB_ERR_AUTH: return "authorization rejected";
        case ADB_ERR_TLS: return "TLS handshake failed (not paired?)";
        case ADB_ERR_PAIR: return "pairing failed (wrong code?)";
        case ADB_ERR_NOMEM: return "out of memory";
        case ADB_ERR_CRYPTO: return "crypto error";
        case ADB_ERR_CONNECT: return "connection refused";
        case ADB_ERR_REFUSED: return "service refused";
        case ADB_ERR_ARG: return "invalid argument";
        default: return "unknown error";
    }
}

/* ---- TCP --------------------------------------------------------------- */

static int wait_fd(int fd, bool for_write, int timeout_ms) {
    fd_set set;
    FD_ZERO(&set);
    FD_SET(fd, &set);
    struct timeval tv = {.tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000};
    int r = select(fd + 1, for_write ? NULL : &set, for_write ? &set : NULL, NULL, timeout_ms < 0 ? NULL : &tv);
    if (r < 0) return errno == EINTR ? 0 : -1;
    return r; /* 0 = timeout, 1 = ready */
}

int adb_tcp_connect(const char *host, uint16_t port, int timeout_ms) {
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    if (inet_pton(AF_INET, host, &sa.sin_addr) != 1) {
        struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *res = NULL;
        if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) return ADB_ERR_CONNECT;
        sa.sin_addr = ((struct sockaddr_in *)res->ai_addr)->sin_addr;
        freeaddrinfo(res);
    }
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) return ADB_ERR_IO;
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int r = connect(fd, (struct sockaddr *)&sa, sizeof(sa));
    if (r != 0 && errno != EINPROGRESS) {
        close(fd);
        return ADB_ERR_CONNECT;
    }
    if (r != 0) {
        if (wait_fd(fd, true, timeout_ms) <= 0) {
            close(fd);
            return ADB_ERR_TIMEOUT;
        }
        int err = 0;
        socklen_t len = sizeof(err);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) != 0 || err != 0) {
            close(fd);
            return ADB_ERR_CONNECT;
        }
    }
    fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    return fd;
}

static int adb_io_tcp_send(adb_io_t *io, const void *buf, size_t len) {
    int fd = *(int *)io->ctx;
    const uint8_t *p = buf;
    while (len) {
        ssize_t n = send(fd, p, len, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return ADB_ERR_IO;
        p += n;
        len -= (size_t)n;
    }
    return ADB_OK;
}

static int adb_io_tcp_recv(adb_io_t *io, void *buf, size_t len, int timeout_ms) {
    int fd = *(int *)io->ctx;
    uint8_t *p = buf;
    int64_t deadline = adb_millis() + timeout_ms;
    while (len) {
        int left = (int)(deadline - adb_millis());
        if (left < 0) left = 0;
        int w = wait_fd(fd, false, left);
        if (w < 0) return ADB_ERR_IO;
        if (w == 0) return ADB_ERR_TIMEOUT;
        ssize_t n = recv(fd, p, len, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return ADB_ERR_IO;
        p += n;
        len -= (size_t)n;
    }
    return ADB_OK;
}

void adb_tcp_io_init(adb_io_t *io, int *fd) {
    io->send = adb_io_tcp_send;
    io->recv = adb_io_tcp_recv;
    io->ctx = fd;
}

/* ---- TLS --------------------------------------------------------------- */

struct adb_tls {
    adb_io_t io;
    int fd;
    bool setup;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
};

static int bio_send(void *ctx, const unsigned char *buf, size_t len) {
    adb_tls_t *t = ctx;
    ssize_t n = send(t->fd, buf, len, 0);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return MBEDTLS_ERR_SSL_WANT_WRITE;
        return NET_SEND_FAILED;
    }
    return (int)n;
}

static int bio_recv_timeout(void *ctx, unsigned char *buf, size_t len, uint32_t timeout) {
    adb_tls_t *t = ctx;
    int w = wait_fd(t->fd, false, timeout == 0 ? -1 : (int)timeout);
    if (w < 0) return NET_RECV_FAILED;
    if (w == 0) return MBEDTLS_ERR_SSL_TIMEOUT;
    ssize_t n = recv(t->fd, buf, len, 0);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return MBEDTLS_ERR_SSL_WANT_READ;
        return NET_RECV_FAILED;
    }
    return (int)n; /* 0 = EOF */
}

static int adb_io_tls_send(adb_io_t *io, const void *buf, size_t len) {
    adb_tls_t *t = io->ctx;
    const uint8_t *p = buf;
    while (len) {
        int n = mbedtls_ssl_write(&t->ssl, p, len);
        if (n == MBEDTLS_ERR_SSL_WANT_WRITE || n == MBEDTLS_ERR_SSL_WANT_READ) continue;
        if (n <= 0) {
            ADB_LOGW(TAG, "ssl_write: -0x%04x", (unsigned)-n);
            return ADB_ERR_IO;
        }
        p += n;
        len -= (size_t)n;
    }
    return ADB_OK;
}

static int adb_io_tls_recv(adb_io_t *io, void *buf, size_t len, int timeout_ms) {
    adb_tls_t *t = io->ctx;
    uint8_t *p = buf;
    int64_t deadline = adb_millis() + timeout_ms;
    while (len) {
        int left = (int)(deadline - adb_millis());
        if (left <= 0) return ADB_ERR_TIMEOUT;
        mbedtls_ssl_conf_read_timeout(&t->conf, (uint32_t)left);
        int n = mbedtls_ssl_read(&t->ssl, p, len);
        if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
#ifdef MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
        if (n == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) continue;
#endif
        if (n == MBEDTLS_ERR_SSL_TIMEOUT) return ADB_ERR_TIMEOUT;
        if (n <= 0) {
            if (n != 0 && n != MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY)
                ADB_LOGW(TAG, "ssl_read: -0x%04x", (unsigned)-n);
            return ADB_ERR_IO;
        }
        p += n;
        len -= (size_t)n;
    }
    return ADB_OK;
}

adb_tls_t *adb_tls_new(void) {
    adb_tls_t *t = calloc(1, sizeof(*t));
    if (!t) return NULL;
    t->fd = -1;
    mbedtls_ssl_init(&t->ssl);
    mbedtls_ssl_config_init(&t->conf);
    t->io.send = adb_io_tls_send;
    t->io.recv = adb_io_tls_recv;
    t->io.ctx = t;
    return t;
}

void adb_tls_free(adb_tls_t *t) {
    if (!t) return;
    if (t->setup) mbedtls_ssl_close_notify(&t->ssl);
    mbedtls_ssl_free(&t->ssl);
    mbedtls_ssl_config_free(&t->conf);
    free(t);
}

adb_io_t *adb_tls_io(adb_tls_t *t) { return &t->io; }

int adb_tls_handshake(adb_tls_t *t, int fd, adb_key_t *key, int timeout_ms) {
    t->fd = fd;
    int rc = mbedtls_ssl_config_defaults(&t->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                         MBEDTLS_SSL_PRESET_DEFAULT);
    if (rc != 0) goto fail;
    mbedtls_ssl_conf_min_tls_version(&t->conf, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_max_tls_version(&t->conf, MBEDTLS_SSL_VERSION_TLS1_3);
    /* adbd uses self-signed certificates; trust is established by pairing. */
    mbedtls_ssl_conf_authmode(&t->conf, MBEDTLS_SSL_VERIFY_NONE);
    mbedtls_ssl_conf_rng(&t->conf, adb_rng, NULL);
    mbedtls_ssl_conf_read_timeout(&t->conf, (uint32_t)timeout_ms);
    rc = mbedtls_ssl_conf_own_cert(&t->conf, &key->crt, &key->pk);
    if (rc != 0) goto fail;
    rc = mbedtls_ssl_setup(&t->ssl, &t->conf);
    if (rc != 0) goto fail;
    t->setup = true;
    mbedtls_ssl_set_bio(&t->ssl, t, bio_send, NULL, bio_recv_timeout);

    int64_t deadline = adb_millis() + timeout_ms;
    while ((rc = mbedtls_ssl_handshake(&t->ssl)) != 0) {
        if (rc != MBEDTLS_ERR_SSL_WANT_READ && rc != MBEDTLS_ERR_SSL_WANT_WRITE) goto fail;
        if (adb_millis() > deadline) {
            rc = MBEDTLS_ERR_SSL_TIMEOUT;
            goto fail;
        }
    }
    ADB_LOGD(TAG, "TLS handshake done: %s", mbedtls_ssl_get_ciphersuite(&t->ssl));
    return ADB_OK;
fail:
    ADB_LOGW(TAG, "TLS handshake failed: -0x%04x", (unsigned)-rc);
    return rc == MBEDTLS_ERR_SSL_TIMEOUT ? ADB_ERR_TIMEOUT : ADB_ERR_TLS;
}

int adb_tls_export(adb_tls_t *t, const char *label, size_t label_len, uint8_t *out, size_t out_len) {
    int rc = mbedtls_ssl_export_keying_material(&t->ssl, out, out_len, label, label_len, NULL, 0, 0);
    if (rc != 0) {
        ADB_LOGE(TAG, "export_keying_material: -0x%04x", (unsigned)-rc);
        return ADB_ERR_CRYPTO;
    }
    return ADB_OK;
}
