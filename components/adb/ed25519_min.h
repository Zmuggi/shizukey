#pragma once
/* Minimal edwards25519 group operations (TweetNaCl-derived), used by SPAKE2. */
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int64_t ed_gf[16];

/* Point in extended coordinates (X:Y:Z:T). */
typedef struct {
    ed_gf p[4];
} ed_point;

/* Group order l, little-endian. */
extern const uint8_t ED_ORDER_LE[32];

/* Decodes a compressed point. Returns 0 on success, -1 if not on the curve. */
int ed_point_decode(ed_point *pt, const uint8_t in[32]);
void ed_point_encode(uint8_t out[32], const ed_point *pt);
void ed_point_add(ed_point *r, const ed_point *a, const ed_point *b);
void ed_point_neg(ed_point *r, const ed_point *a);
/* r = s * base, s is a full 256-bit little-endian scalar (constant time). */
void ed_scalarmult(ed_point *r, const ed_point *base, const uint8_t s[32]);
void ed_scalarmult_base(ed_point *r, const uint8_t s[32]);
/* Reduces a 64-byte little-endian number mod l; result in s[0..31], s[32..63] = 0. */
void ed_sc_reduce64(uint8_t s[64]);

#ifdef __cplusplus
}
#endif
