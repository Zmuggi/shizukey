#pragma once
/* SPAKE2 (edwards25519), wire-compatible with BoringSSL / Android adbd pairing. */
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SPAKE2_ROLE_ALICE = 0, /* adb pairing client */
    SPAKE2_ROLE_BOB = 1,   /* adb pairing server */
} spake2_role_t;

typedef struct {
    spake2_role_t role;
    int state;
    uint8_t my_name[32];
    size_t my_name_len;
    uint8_t their_name[32];
    size_t their_name_len;
    uint8_t private_key[32];
    uint8_t my_msg[32];
    uint8_t password_scalar[32];
    uint8_t password_hash[64];
} spake2_ctx_t;

int spake2_init(spake2_ctx_t *ctx, spake2_role_t role, const uint8_t *my_name, size_t my_len,
                const uint8_t *their_name, size_t their_len);
/* Writes our 32-byte message. Returns 0 on success. */
int spake2_generate_msg(spake2_ctx_t *ctx, uint8_t out[32], const uint8_t *password, size_t password_len);
/* Derives the 64-byte shared key from the peer's message. Returns 0 on success. */
int spake2_process_msg(spake2_ctx_t *ctx, uint8_t out_key[64], const uint8_t *their_msg, size_t their_len);
void spake2_clear(spake2_ctx_t *ctx);

#ifdef __cplusplus
}
#endif
