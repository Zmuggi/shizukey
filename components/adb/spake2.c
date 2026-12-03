/*
 * SPAKE2 over edwards25519, wire-compatible with BoringSSL's
 * SPAKE2_generate_msg / SPAKE2_process_msg (crypto/curve25519/spake25519.cc),
 * which is what Android's adbd uses for wireless-debugging pairing.
 */
#include "spake2.h"

#include <string.h>

#include "adb_port.h"
#include "ed25519_min.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/sha512.h"

/* Encodings of the M and N points from BoringSSL's spake25519.cc. */
static const uint8_t kSpakeM[32] = {0x5a, 0xda, 0x7e, 0x4b, 0xf6, 0xdd, 0xd9, 0xad, 0xb6, 0x62, 0x6d,
                                    0x32, 0x13, 0x1c, 0x6b, 0x5c, 0x51, 0xa1, 0xe3, 0x47, 0xa3, 0x47,
                                    0x8f, 0x53, 0xcf, 0xcf, 0x44, 0x1b, 0x88, 0xee, 0xd1, 0x2e};
static const uint8_t kSpakeN[32] = {0x10, 0xe3, 0xdf, 0x0a, 0xe3, 0x7d, 0x8e, 0x7a, 0x99, 0xb5, 0xfe,
                                    0x74, 0xb4, 0x46, 0x72, 0x10, 0x3d, 0xbd, 0xdc, 0xbd, 0x06, 0xaf,
                                    0x68, 0x0d, 0x71, 0x32, 0x9a, 0x11, 0x69, 0x3b, 0xc7, 0x78};

static void left_shift_3(uint8_t n[32]) {
    uint8_t carry = 0;
    for (int i = 0; i < 32; i++) {
        uint8_t next = n[i] >> 5;
        n[i] = (uint8_t)((n[i] << 3) | carry);
        carry = next;
    }
}

/* dst += src if mask == 0xff (constant time), 256-bit little-endian. */
static void scalar_cond_add(uint8_t dst[32], const uint8_t src[32], uint8_t mask) {
    unsigned carry = 0;
    for (int i = 0; i < 32; i++) {
        unsigned s = (unsigned)dst[i] + (unsigned)(src[i] & mask) + carry;
        dst[i] = (uint8_t)s;
        carry = s >> 8;
    }
}

static void scalar_double(uint8_t s[32]) {
    unsigned carry = 0;
    for (int i = 0; i < 32; i++) {
        unsigned v = ((unsigned)s[i] << 1) | carry;
        s[i] = (uint8_t)v;
        carry = v >> 8;
    }
}

static uint8_t bit_mask(uint8_t v) { return (uint8_t)(0u - (unsigned)(v != 0)); }

int spake2_init(spake2_ctx_t *ctx, spake2_role_t role, const uint8_t *my_name, size_t my_len,
                const uint8_t *their_name, size_t their_len) {
    if (my_len > sizeof(ctx->my_name) || their_len > sizeof(ctx->their_name)) return -1;
    memset(ctx, 0, sizeof(*ctx));
    ctx->role = role;
    memcpy(ctx->my_name, my_name, my_len);
    ctx->my_name_len = my_len;
    memcpy(ctx->their_name, their_name, their_len);
    ctx->their_name_len = their_len;
    return 0;
}

int spake2_generate_msg(spake2_ctx_t *ctx, uint8_t out[32], const uint8_t *password, size_t password_len) {
    if (ctx->state != 0) return -1;

    uint8_t tmp[64];
    adb_random(tmp, sizeof(tmp));
    ed_sc_reduce64(tmp);
    /* Multiply by the cofactor so the peer's small-order component is cleared. */
    left_shift_3(tmp);
    memcpy(ctx->private_key, tmp, 32);

    ed_point P;
    ed_scalarmult_base(&P, ctx->private_key);

    uint8_t pw_hash[64];
    if (mbedtls_sha512(password, password_len, pw_hash, 0) != 0) return -1;
    memcpy(ctx->password_hash, pw_hash, 64);
    ed_sc_reduce64(pw_hash);

    /* BoringSSL's "password scalar hack": add multiples of l so that the
     * scalar becomes a multiple of eight (see spake25519.cc). */
    uint8_t pw_scalar[32];
    memcpy(pw_scalar, pw_hash, 32);
    uint8_t order[32];
    memcpy(order, ED_ORDER_LE, 32);
    scalar_cond_add(pw_scalar, order, bit_mask(pw_scalar[0] & 1));
    scalar_double(order);
    scalar_cond_add(pw_scalar, order, bit_mask(pw_scalar[0] & 2));
    scalar_double(order);
    scalar_cond_add(pw_scalar, order, bit_mask(pw_scalar[0] & 4));
    memcpy(ctx->password_scalar, pw_scalar, 32);

    ed_point base, mask, Pstar;
    if (ed_point_decode(&base, ctx->role == SPAKE2_ROLE_ALICE ? kSpakeM : kSpakeN) != 0) return -1;
    ed_scalarmult(&mask, &base, ctx->password_scalar);
    ed_point_add(&Pstar, &P, &mask);
    ed_point_encode(ctx->my_msg, &Pstar);
    memcpy(out, ctx->my_msg, 32);

    mbedtls_platform_zeroize(tmp, sizeof(tmp));
    mbedtls_platform_zeroize(pw_hash, sizeof(pw_hash));
    mbedtls_platform_zeroize(pw_scalar, sizeof(pw_scalar));
    ctx->state = 1;
    return 0;
}

static int hash_lp(mbedtls_sha512_context *sha, const uint8_t *data, size_t len) {
    uint8_t len_le[8];
    uint64_t l = len;
    for (int i = 0; i < 8; i++) {
        len_le[i] = (uint8_t)(l & 0xff);
        l >>= 8;
    }
    if (mbedtls_sha512_update(sha, len_le, 8) != 0) return -1;
    return mbedtls_sha512_update(sha, data, len);
}

int spake2_process_msg(spake2_ctx_t *ctx, uint8_t out_key[64], const uint8_t *their_msg, size_t their_len) {
    if (ctx->state != 1 || their_len != 32) return -1;

    ed_point Qstar, base, peers_mask, neg_mask, Q, dh;
    if (ed_point_decode(&Qstar, their_msg) != 0) return -1;
    if (ed_point_decode(&base, ctx->role == SPAKE2_ROLE_ALICE ? kSpakeN : kSpakeM) != 0) return -1;
    ed_scalarmult(&peers_mask, &base, ctx->password_scalar);
    ed_point_neg(&neg_mask, &peers_mask);
    ed_point_add(&Q, &Qstar, &neg_mask);
    ed_scalarmult(&dh, &Q, ctx->private_key);

    uint8_t dh_enc[32];
    ed_point_encode(dh_enc, &dh);

    mbedtls_sha512_context sha;
    mbedtls_sha512_init(&sha);
    int rc = mbedtls_sha512_starts(&sha, 0);
    if (rc == 0) {
        if (ctx->role == SPAKE2_ROLE_ALICE) {
            rc |= hash_lp(&sha, ctx->my_name, ctx->my_name_len);
            rc |= hash_lp(&sha, ctx->their_name, ctx->their_name_len);
            rc |= hash_lp(&sha, ctx->my_msg, 32);
            rc |= hash_lp(&sha, their_msg, 32);
        } else {
            rc |= hash_lp(&sha, ctx->their_name, ctx->their_name_len);
            rc |= hash_lp(&sha, ctx->my_name, ctx->my_name_len);
            rc |= hash_lp(&sha, their_msg, 32);
            rc |= hash_lp(&sha, ctx->my_msg, 32);
        }
        rc |= hash_lp(&sha, dh_enc, 32);
        rc |= hash_lp(&sha, ctx->password_hash, 64);
        if (rc == 0) rc = mbedtls_sha512_finish(&sha, out_key);
    }
    mbedtls_sha512_free(&sha);
    mbedtls_platform_zeroize(dh_enc, sizeof(dh_enc));
    if (rc != 0) return -1;
    ctx->state = 2;
    return 0;
}

void spake2_clear(spake2_ctx_t *ctx) { mbedtls_platform_zeroize(ctx, sizeof(*ctx)); }
