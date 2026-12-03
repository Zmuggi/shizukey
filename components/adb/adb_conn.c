/* ADB protocol: packet framing, connection handshake (AUTH / STLS), services. */
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "adb.h"
#include "adb_port.h"

static const char *TAG = "adb";

#define HANDSHAKE_TIMEOUT_MS 10000
#define TLS_TIMEOUT_MS 10000
#define CONNECT_TIMEOUT_MS 5000

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t get_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int adb_send_packet(adb_io_t *io, uint32_t cmd, uint32_t arg0, uint32_t arg1, const void *data, size_t len) {
    uint8_t h[24];
    uint32_t sum = 0;
    const uint8_t *d = data;
    for (size_t i = 0; i < len; i++) sum += d[i];
    put_le32(h, cmd);
    put_le32(h + 4, arg0);
    put_le32(h + 8, arg1);
    put_le32(h + 12, (uint32_t)len);
    put_le32(h + 16, sum);
    put_le32(h + 20, cmd ^ 0xffffffffu);
    int rc = io->send(io, h, sizeof(h));
    if (rc == ADB_OK && len) rc = io->send(io, data, len);
    return rc;
}

int adb_recv_packet(adb_io_t *io, adb_msg_hdr_t *hdr, uint8_t *buf, size_t buf_size, int timeout_ms) {
    uint8_t h[24];
    int rc = io->recv(io, h, sizeof(h), timeout_ms);
    if (rc != ADB_OK) return rc;
    hdr->cmd = get_le32(h);
    hdr->arg0 = get_le32(h + 4);
    hdr->arg1 = get_le32(h + 8);
    hdr->len = get_le32(h + 12);
    if (get_le32(h + 20) != (hdr->cmd ^ 0xffffffffu)) {
        ADB_LOGW(TAG, "bad packet magic");
        return ADB_ERR_PROTO;
    }
    if (hdr->len > buf_size) {
        ADB_LOGW(TAG, "packet too large (%u)", (unsigned)hdr->len);
        return ADB_ERR_PROTO;
    }
    if (hdr->len) {
        /* The payload follows the header immediately; give it some slack. */
        rc = io->recv(io, buf, hdr->len, timeout_ms > 5000 ? timeout_ms : 5000);
        if (rc != ADB_OK) return rc;
    }
    return ADB_OK;
}

static int handshake(adb_conn_t *c, int auth_wait_ms, bool allow_tls) {
    static const char host_banner[] = "host::"; /* sent including the NUL */
    int rc = adb_send_packet(c->io, A_CNXN, A_VERSION, ADB_MAX_PAYLOAD, host_banner, sizeof(host_banner));
    if (rc != ADB_OK) return rc;

    bool sent_sig = false, sent_pub = false;
    int timeout = HANDSHAKE_TIMEOUT_MS;
    for (;;) {
        adb_msg_hdr_t h;
        rc = adb_recv_packet(c->io, &h, c->rxbuf, ADB_MAX_PAYLOAD, timeout);
        if (rc == ADB_ERR_TIMEOUT && sent_pub) return ADB_ERR_AUTH; /* user did not confirm */
        if (rc != ADB_OK) return rc;

        switch (h.cmd) {
            case A_STLS: {
                if (!allow_tls || c->tls_used) return ADB_ERR_PROTO;
                rc = adb_send_packet(c->io, A_STLS, A_STLS_VERSION, 0, NULL, 0);
                if (rc != ADB_OK) return rc;
                c->tls = adb_tls_new();
                if (!c->tls) return ADB_ERR_NOMEM;
                rc = adb_tls_handshake(c->tls, c->fd, c->key, TLS_TIMEOUT_MS);
                if (rc != ADB_OK) return rc;
                c->io = adb_tls_io(c->tls);
                c->tls_used = true;
                break;
            }
            case A_AUTH: {
                if (h.arg0 != ADB_AUTH_TOKEN) return ADB_ERR_PROTO;
                if (!sent_sig) {
                    uint8_t sig[256];
                    size_t sig_len = 0;
                    rc = adb_key_sign_token(c->key, c->rxbuf, h.len, sig, sizeof(sig), &sig_len);
                    if (rc != ADB_OK) return rc;
                    rc = adb_send_packet(c->io, A_AUTH, ADB_AUTH_SIGNATURE, 0, sig, sig_len);
                    sent_sig = true;
                } else if (!sent_pub) {
                    /* Key unknown to the phone: offer it, the user has to confirm. */
                    rc = adb_send_packet(c->io, A_AUTH, ADB_AUTH_RSAPUBLICKEY, 0, c->key->pubkey,
                                         c->key->pubkey_len + 1);
                    sent_pub = true;
                    timeout = auth_wait_ms;
                    if (c->cb) c->cb(ADB_EVENT_WAIT_USER_AUTH, c->cb_arg);
                } else {
                    return ADB_ERR_AUTH;
                }
                if (rc != ADB_OK) return rc;
                break;
            }
            case A_CNXN: {
                c->max_payload = h.arg1 < ADB_MAX_PAYLOAD ? h.arg1 : ADB_MAX_PAYLOAD;
                if (c->max_payload < 256) c->max_payload = 256;
                size_t n = h.len < sizeof(c->banner) - 1 ? h.len : sizeof(c->banner) - 1;
                memcpy(c->banner, c->rxbuf, n);
                c->banner[n] = 0;
                return ADB_OK;
            }
            case A_OKAY:
            case A_WRTE:
            case A_CLSE:
                /* Stale stream traffic from a previous session on the same
                 * USB link; adbd resets its streams on our CNXN. */
                break;
            default:
                ADB_LOGW(TAG, "unexpected packet 0x%08x during handshake", (unsigned)h.cmd);
                return ADB_ERR_PROTO;
        }
    }
}

static int conn_prepare(adb_conn_t *c, adb_key_t *key, adb_event_cb_t cb, void *cb_arg) {
    memset(c, 0, sizeof(*c));
    c->fd = -1;
    c->key = key;
    c->cb = cb;
    c->cb_arg = cb_arg;
    c->next_local_id = 1;
    c->max_payload = ADB_MAX_PAYLOAD;
    c->rxbuf = malloc(ADB_MAX_PAYLOAD);
    return c->rxbuf ? ADB_OK : ADB_ERR_NOMEM;
}

int adb_connect_tcp(adb_conn_t *c, const char *host, uint16_t port, adb_key_t *key, int auth_wait_ms,
                    adb_event_cb_t cb, void *cb_arg) {
    int rc = conn_prepare(c, key, cb, cb_arg);
    if (rc != ADB_OK) return rc;
    int fd = adb_tcp_connect(host, port, CONNECT_TIMEOUT_MS);
    if (fd < 0) {
        adb_close(c);
        return fd;
    }
    c->fd = fd;
    adb_tcp_io_init(&c->tcp_io, &c->fd);
    c->io = &c->tcp_io;
    rc = handshake(c, auth_wait_ms, true);
    if (rc != ADB_OK) adb_close(c);
    return rc;
}

int adb_connect_io(adb_conn_t *c, adb_io_t *io, adb_key_t *key, int auth_wait_ms, adb_event_cb_t cb,
                   void *cb_arg) {
    int rc = conn_prepare(c, key, cb, cb_arg);
    if (rc != ADB_OK) return rc;
    c->io = io;
    rc = handshake(c, auth_wait_ms, false);
    if (rc != ADB_OK) adb_close(c);
    return rc;
}

int adb_run_service(adb_conn_t *c, const char *service, char *out, size_t out_size, int timeout_ms) {
    if (out && out_size) out[0] = 0;
    size_t slen = strlen(service);
    if (slen + 1 > c->max_payload) return ADB_ERR_ARG;
    uint32_t local = c->next_local_id++;
    if (c->next_local_id == 0) c->next_local_id = 1;
    int rc = adb_send_packet(c->io, A_OPEN, local, 0, service, slen + 1);
    if (rc != ADB_OK) return rc;

    uint32_t remote = 0;
    size_t used = 0;
    int64_t deadline = adb_millis() + timeout_ms;
    for (;;) {
        int left = (int)(deadline - adb_millis());
        if (left <= 0) {
            if (remote) adb_send_packet(c->io, A_CLSE, local, remote, NULL, 0);
            return ADB_ERR_TIMEOUT;
        }
        adb_msg_hdr_t h;
        rc = adb_recv_packet(c->io, &h, c->rxbuf, ADB_MAX_PAYLOAD, left);
        if (rc != ADB_OK) return rc;
        if (h.arg1 != local) continue; /* not for our stream */
        switch (h.cmd) {
            case A_OKAY:
                remote = h.arg0;
                break;
            case A_WRTE:
                if (!remote) remote = h.arg0;
                if (out && out_size > 1) {
                    size_t n = h.len;
                    if (n > out_size - 1 - used) n = out_size - 1 - used;
                    memcpy(out + used, c->rxbuf, n);
                    used += n;
                    out[used] = 0;
                }
                rc = adb_send_packet(c->io, A_OKAY, local, h.arg0, NULL, 0);
                if (rc != ADB_OK) return rc;
                break;
            case A_CLSE:
                if (!remote && h.arg0 == 0) return ADB_ERR_REFUSED;
                adb_send_packet(c->io, A_CLSE, local, h.arg0, NULL, 0);
                return ADB_OK;
            default:
                break;
        }
    }
}

int adb_shell(adb_conn_t *c, const char *cmd, char *out, size_t out_size, int timeout_ms) {
    size_t n = strlen(cmd) + 7;
    char *svc = malloc(n);
    if (!svc) return ADB_ERR_NOMEM;
    memcpy(svc, "shell:", 6);
    memcpy(svc + 6, cmd, n - 6);
    int rc = adb_run_service(c, svc, out, out_size, timeout_ms);
    free(svc);
    return rc;
}

void adb_close(adb_conn_t *c) {
    if (c->tls) {
        adb_tls_free(c->tls);
        c->tls = NULL;
    }
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
    free(c->rxbuf);
    c->rxbuf = NULL;
    c->io = NULL;
}
