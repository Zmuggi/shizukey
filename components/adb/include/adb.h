#pragma once
/*
 * Minimal ADB host (client) for microcontrollers.
 *
 *  - RSA-2048 adb key, adb public-key format, AUTH token signing
 *  - ADB over TCP incl. STLS upgrade to TLS 1.3 (Android 11+ wireless debugging)
 *  - Wireless-debugging pairing (SPAKE2 + AES-128-GCM, Android 11+)
 *  - Generic stream interface so the same protocol code runs over USB bulk
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mbedtls/pk.h"
#include "mbedtls/x509_crt.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- errors ---------------------------------------------------------- */
enum {
    ADB_OK = 0,
    ADB_ERR_IO = -1,          /* socket / USB error, connection closed */
    ADB_ERR_TIMEOUT = -2,     /* no answer in time */
    ADB_ERR_PROTO = -3,       /* unexpected message from the device */
    ADB_ERR_AUTH = -4,        /* device rejected our key */
    ADB_ERR_TLS = -5,         /* TLS handshake failed (key not paired?) */
    ADB_ERR_PAIR = -6,        /* pairing failed (wrong code?) */
    ADB_ERR_NOMEM = -7,
    ADB_ERR_CRYPTO = -8,
    ADB_ERR_CONNECT = -9,     /* TCP connect failed */
    ADB_ERR_REFUSED = -10,    /* service could not be opened */
    ADB_ERR_ARG = -11,
};
const char *adb_strerror(int err);

/* Call once before any TLS use (initialises PSA crypto for TLS 1.3). */
int adb_init(void);

/* ---- key ------------------------------------------------------------- */
#define ADB_PUBKEY_MAX 800

typedef struct {
    mbedtls_pk_context pk;   /* RSA 2048 private key */
    mbedtls_x509_crt crt;    /* self-signed certificate for TLS */
    char pubkey[ADB_PUBKEY_MAX]; /* "<base64> <name>" (NUL-terminated) */
    size_t pubkey_len;       /* strlen(pubkey) */
    bool ready;
} adb_key_t;

void adb_key_init(adb_key_t *k);
void adb_key_free(adb_key_t *k);
/* Generates a fresh RSA-2048 key (slow on MCUs: seconds to a minute). */
int adb_key_generate(adb_key_t *k);
/* Loads a PKCS#1/PKCS#8 DER private key. */
int adb_key_load_der(adb_key_t *k, const uint8_t *der, size_t len);
/* Writes the private key as DER into buf; *out points into buf. */
int adb_key_export_der(adb_key_t *k, uint8_t *buf, size_t size, const uint8_t **out, size_t *out_len);
/* Builds public-key string and certificate. Must be called after generate/load. */
int adb_key_finish(adb_key_t *k, const char *name);
/* Signs an AUTH token (PKCS#1 v1.5, SHA-1 DigestInfo, as adbd expects). */
int adb_key_sign_token(adb_key_t *k, const uint8_t *token, size_t token_len, uint8_t *sig, size_t sig_size,
                       size_t *sig_len);

/* ---- byte stream ----------------------------------------------------- */
typedef struct adb_io adb_io_t;
struct adb_io {
    /* Sends exactly len bytes. Returns ADB_OK or error. */
    int (*send)(adb_io_t *io, const void *buf, size_t len);
    /* Receives exactly len bytes within timeout_ms. Returns ADB_OK or error. */
    int (*recv)(adb_io_t *io, void *buf, size_t len, int timeout_ms);
    void *ctx;
};

/* ---- connection -------------------------------------------------------- */
typedef enum {
    ADB_EVENT_WAIT_USER_AUTH, /* phone shows "Allow USB debugging?" */
} adb_event_t;
typedef void (*adb_event_cb_t)(adb_event_t ev, void *arg);

typedef struct adb_tls adb_tls_t;

typedef struct {
    adb_io_t *io;        /* active stream */
    adb_io_t tcp_io;     /* plain TCP (if TCP transport) */
    adb_tls_t *tls;      /* TLS state after STLS (heap) */
    int fd;              /* socket, -1 if not TCP */
    adb_key_t *key;
    uint32_t max_payload;
    uint32_t next_local_id;
    bool tls_used;
    char banner[400];   /* device banner from CNXN (e.g. "device::ro.product.model=...") */
    uint8_t *rxbuf;      /* max_payload bytes */
    adb_event_cb_t cb;
    void *cb_arg;
} adb_conn_t;

/* Connect over TCP (plain ADB, or wireless debugging with STLS/TLS). */
int adb_connect_tcp(adb_conn_t *c, const char *host, uint16_t port, adb_key_t *key, int auth_wait_ms,
                    adb_event_cb_t cb, void *cb_arg);
/* Connect over an existing stream (e.g. USB bulk endpoints). */
int adb_connect_io(adb_conn_t *c, adb_io_t *io, adb_key_t *key, int auth_wait_ms, adb_event_cb_t cb,
                   void *cb_arg);
/*
 * Opens a service (e.g. "shell:id") and collects its output until the device
 * closes the stream. out is always NUL-terminated (truncated if needed).
 */
int adb_run_service(adb_conn_t *c, const char *service, char *out, size_t out_size, int timeout_ms);
int adb_shell(adb_conn_t *c, const char *cmd, char *out, size_t out_size, int timeout_ms);
void adb_close(adb_conn_t *c);

/* ---- pairing (Android 11+ "Pair device with pairing code") ---------- */
typedef struct {
    char peer_info[128]; /* device GUID as reported by the phone (printable) */
} adb_pair_result_t;

int adb_pair(const char *host, uint16_t port, const char *code, adb_key_t *key, adb_pair_result_t *res);

/* ---- low level, exposed for tests ------------------------------------ */
#define A_SYNC 0x434e5953
#define A_CNXN 0x4e584e43
#define A_AUTH 0x48545541
#define A_OPEN 0x4e45504f
#define A_OKAY 0x59414b4f
#define A_CLSE 0x45534c43
#define A_WRTE 0x45545257
#define A_STLS 0x534c5453
#define A_VERSION 0x01000000
#define A_STLS_VERSION 0x01000000
#define ADB_AUTH_TOKEN 1
#define ADB_AUTH_SIGNATURE 2
#define ADB_AUTH_RSAPUBLICKEY 3
#define ADB_MAX_PAYLOAD 4096

typedef struct {
    uint32_t cmd, arg0, arg1, len;
} adb_msg_hdr_t;

int adb_send_packet(adb_io_t *io, uint32_t cmd, uint32_t arg0, uint32_t arg1, const void *data, size_t len);
/* Receives one packet; payload (if any) is stored in buf (must hold max_payload). */
int adb_recv_packet(adb_io_t *io, adb_msg_hdr_t *hdr, uint8_t *buf, size_t buf_size, int timeout_ms);

/* TCP helpers (also used by pairing) */
int adb_tcp_connect(const char *host, uint16_t port, int timeout_ms);
void adb_tcp_io_init(adb_io_t *io, int *fd);

/* TLS over an already connected socket */
adb_tls_t *adb_tls_new(void);
void adb_tls_free(adb_tls_t *t);
int adb_tls_handshake(adb_tls_t *t, int fd, adb_key_t *key, int timeout_ms);
adb_io_t *adb_tls_io(adb_tls_t *t);
int adb_tls_export(adb_tls_t *t, const char *label, size_t label_len, uint8_t *out, size_t out_len);

#ifdef __cplusplus
}
#endif
