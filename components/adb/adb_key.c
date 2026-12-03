#include <stdlib.h>
#include <string.h>

#include "adb.h"
#include "adb_port.h"
#include "mbedtls/base64.h"
#include "mbedtls/bignum.h"
#include "mbedtls/rsa.h"
#include "mbedtls/x509_crt.h"

static const char *TAG = "adb_key";

#define MOD_BYTES 256
#define MOD_WORDS (MOD_BYTES / 4)
#define RAW_PUBKEY_LEN (4 + 4 + MOD_BYTES + MOD_BYTES + 4) /* 524 */

void adb_key_init(adb_key_t *k) {
    memset(k, 0, sizeof(*k));
    mbedtls_pk_init(&k->pk);
    mbedtls_x509_crt_init(&k->crt);
}

void adb_key_free(adb_key_t *k) {
    mbedtls_pk_free(&k->pk);
    mbedtls_x509_crt_free(&k->crt);
    memset(k, 0, sizeof(*k));
}

int adb_key_generate(adb_key_t *k) {
    mbedtls_pk_free(&k->pk);
    mbedtls_pk_init(&k->pk);
    int rc = mbedtls_pk_setup(&k->pk, mbedtls_pk_info_from_type(MBEDTLS_PK_RSA));
    if (rc == 0) rc = mbedtls_rsa_gen_key(mbedtls_pk_rsa(k->pk), adb_rng, NULL, 2048, 65537);
    if (rc != 0) {
        ADB_LOGE(TAG, "RSA key generation failed: -0x%04x", (unsigned)-rc);
        return ADB_ERR_CRYPTO;
    }
    return ADB_OK;
}

int adb_key_load_der(adb_key_t *k, const uint8_t *der, size_t len) {
    mbedtls_pk_free(&k->pk);
    mbedtls_pk_init(&k->pk);
    int rc = mbedtls_pk_parse_key(&k->pk, der, len, NULL, 0, adb_rng, NULL);
    if (rc != 0 || mbedtls_pk_get_type(&k->pk) != MBEDTLS_PK_RSA ||
        mbedtls_pk_get_bitlen(&k->pk) != MOD_BYTES * 8) {
        ADB_LOGE(TAG, "stored key invalid: -0x%04x", (unsigned)-rc);
        return ADB_ERR_CRYPTO;
    }
    return ADB_OK;
}

int adb_key_export_der(adb_key_t *k, uint8_t *buf, size_t size, const uint8_t **out, size_t *out_len) {
    int n = mbedtls_pk_write_key_der(&k->pk, buf, size);
    if (n <= 0) return ADB_ERR_CRYPTO;
    *out = buf + size - (size_t)n;
    *out_len = (size_t)n;
    return ADB_OK;
}

/* Inverse of an odd 32-bit number modulo 2^32 (Newton iteration). */
static uint32_t inv32(uint32_t a) {
    uint32_t x = a; /* correct to 3 bits */
    for (int i = 0; i < 5; i++) x *= 2u - a * x;
    return x;
}

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* Android's RSAPublicKey struct (libcrypto_utils/android_pubkey.cpp). */
static int encode_raw_pubkey(adb_key_t *k, uint8_t out[RAW_PUBKEY_LEN]) {
    mbedtls_rsa_context *rsa = mbedtls_pk_rsa(k->pk);
    mbedtls_mpi N, E, R, RR;
    mbedtls_mpi_init(&N);
    mbedtls_mpi_init(&E);
    mbedtls_mpi_init(&R);
    mbedtls_mpi_init(&RR);
    int rc = mbedtls_rsa_export(rsa, &N, NULL, NULL, NULL, &E);
    uint8_t n_le[MOD_BYTES];
    if (rc == 0) rc = mbedtls_mpi_write_binary_le(&N, n_le, sizeof(n_le));
    /* rr = (2^2048)^2 mod N */
    if (rc == 0) rc = mbedtls_mpi_lset(&R, 1);
    if (rc == 0) rc = mbedtls_mpi_shift_l(&R, MOD_BYTES * 8);
    if (rc == 0) rc = mbedtls_mpi_mul_mpi(&RR, &R, &R);
    if (rc == 0) rc = mbedtls_mpi_mod_mpi(&RR, &RR, &N);
    if (rc == 0) {
        uint32_t n0 = (uint32_t)n_le[0] | ((uint32_t)n_le[1] << 8) | ((uint32_t)n_le[2] << 16) |
                      ((uint32_t)n_le[3] << 24);
        uint32_t n0inv = (uint32_t)(0u - inv32(n0));
        uint32_t e = 0;
        uint8_t e_be[4];
        rc = mbedtls_mpi_write_binary(&E, e_be, 4);
        e = ((uint32_t)e_be[0] << 24) | ((uint32_t)e_be[1] << 16) | ((uint32_t)e_be[2] << 8) | e_be[3];
        put_le32(out, MOD_WORDS);
        put_le32(out + 4, n0inv);
        memcpy(out + 8, n_le, MOD_BYTES);
        if (rc == 0) rc = mbedtls_mpi_write_binary_le(&RR, out + 8 + MOD_BYTES, MOD_BYTES);
        put_le32(out + 8 + 2 * MOD_BYTES, e);
    }
    mbedtls_mpi_free(&N);
    mbedtls_mpi_free(&E);
    mbedtls_mpi_free(&R);
    mbedtls_mpi_free(&RR);
    return rc == 0 ? ADB_OK : ADB_ERR_CRYPTO;
}

static int build_cert(adb_key_t *k) {
    mbedtls_x509write_cert w;
    mbedtls_x509write_crt_init(&w);
    const size_t size = 1400;
    uint8_t *buf = malloc(size);
    if (!buf) return ADB_ERR_NOMEM;
    static const unsigned char serial[1] = {1};
    int rc = 0;
    mbedtls_x509write_crt_set_version(&w, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&w, MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(&w, &k->pk);
    mbedtls_x509write_crt_set_issuer_key(&w, &k->pk);
    if (rc == 0) rc = mbedtls_x509write_crt_set_subject_name(&w, "CN=ShizuKey");
    if (rc == 0) rc = mbedtls_x509write_crt_set_issuer_name(&w, "CN=ShizuKey");
    if (rc == 0) rc = mbedtls_x509write_crt_set_serial_raw(&w, (unsigned char *)serial, sizeof(serial));
    if (rc == 0) rc = mbedtls_x509write_crt_set_validity(&w, "20000101000000", "20991231235959");
    int n = 0;
    if (rc == 0) {
        n = mbedtls_x509write_crt_der(&w, buf, size, adb_rng, NULL);
        if (n <= 0) rc = n ? n : -1;
    }
    if (rc == 0) {
        mbedtls_x509_crt_free(&k->crt);
        mbedtls_x509_crt_init(&k->crt);
        rc = mbedtls_x509_crt_parse_der(&k->crt, buf + size - n, (size_t)n);
    }
    mbedtls_x509write_crt_free(&w);
    free(buf);
    if (rc != 0) {
        ADB_LOGE(TAG, "certificate creation failed: -0x%04x", (unsigned)-rc);
        return ADB_ERR_CRYPTO;
    }
    return ADB_OK;
}

int adb_key_finish(adb_key_t *k, const char *name) {
    uint8_t raw[RAW_PUBKEY_LEN];
    int rc = encode_raw_pubkey(k, raw);
    if (rc != ADB_OK) return rc;
    size_t olen = 0;
    if (mbedtls_base64_encode((unsigned char *)k->pubkey, sizeof(k->pubkey), &olen, raw, sizeof(raw)) != 0)
        return ADB_ERR_CRYPTO;
    size_t name_len = strlen(name);
    if (olen + 1 + name_len + 1 > sizeof(k->pubkey)) return ADB_ERR_ARG;
    k->pubkey[olen] = ' ';
    memcpy(k->pubkey + olen + 1, name, name_len + 1);
    k->pubkey_len = olen + 1 + name_len;

    mbedtls_rsa_set_padding(mbedtls_pk_rsa(k->pk), MBEDTLS_RSA_PKCS_V15, MBEDTLS_MD_NONE);
    rc = build_cert(k);
    if (rc != ADB_OK) return rc;
    k->ready = true;
    return ADB_OK;
}

int adb_key_sign_token(adb_key_t *k, const uint8_t *token, size_t token_len, uint8_t *sig, size_t sig_size,
                       size_t *sig_len) {
    /* adbd verifies with RSA_verify(NID_sha1, token, 20, ...): the token is
     * treated as a SHA-1 digest and wrapped in a PKCS#1 v1.5 DigestInfo. */
    if (token_len != 20 || sig_size < MOD_BYTES) return ADB_ERR_ARG;
    mbedtls_rsa_context *rsa = mbedtls_pk_rsa(k->pk);
    mbedtls_rsa_set_padding(rsa, MBEDTLS_RSA_PKCS_V15, MBEDTLS_MD_NONE);
    int rc = mbedtls_rsa_pkcs1_sign(rsa, adb_rng, NULL, MBEDTLS_MD_SHA1, 20, token, sig);
    if (rc != 0) {
        ADB_LOGE(TAG, "token signing failed: -0x%04x", (unsigned)-rc);
        return ADB_ERR_CRYPTO;
    }
    *sig_len = MOD_BYTES;
    return ADB_OK;
}
