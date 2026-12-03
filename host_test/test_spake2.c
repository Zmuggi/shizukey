/* Interop test: our SPAKE2 against BoringSSL's SPAKE2 (the implementation adbd uses). */
#include <openssl/curve25519.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "adb_port.h"
#include "spake2.h"

static const uint8_t kClient[] = "adb pair client";
static const uint8_t kServer[] = "adb pair server";

static int run(int ours_is_alice, const uint8_t *pw_a, size_t la, const uint8_t *pw_b, size_t lb, int expect_equal) {
    spake2_ctx_t mine;
    SPAKE2_CTX *theirs;
    uint8_t my_msg[32], their_msg[32], my_key[64], their_key[64];
    size_t their_msg_len = 0, their_key_len = 0;

    if (ours_is_alice) {
        spake2_init(&mine, SPAKE2_ROLE_ALICE, kClient, sizeof(kClient), kServer, sizeof(kServer));
        theirs = SPAKE2_CTX_new(spake2_role_bob, kServer, sizeof(kServer), kClient, sizeof(kClient));
    } else {
        spake2_init(&mine, SPAKE2_ROLE_BOB, kServer, sizeof(kServer), kClient, sizeof(kClient));
        theirs = SPAKE2_CTX_new(spake2_role_alice, kClient, sizeof(kClient), kServer, sizeof(kServer));
    }
    if (spake2_generate_msg(&mine, my_msg, pw_a, la) != 0) return 1;
    if (!SPAKE2_generate_msg(theirs, their_msg, &their_msg_len, sizeof(their_msg), pw_b, lb)) return 1;
    if (spake2_process_msg(&mine, my_key, their_msg, their_msg_len) != 0) return 1;
    if (!SPAKE2_process_msg(theirs, their_key, &their_key_len, sizeof(their_key), my_msg, sizeof(my_msg))) return 1;
    SPAKE2_CTX_free(theirs);
    int equal = their_key_len == 64 && memcmp(my_key, their_key, 64) == 0;
    return equal == expect_equal ? 0 : 1;
}

int main(void) {
    int failures = 0;
    for (int i = 0; i < 300; i++) {
        uint8_t pw[100], other[100];
        size_t len = 1 + (size_t)(rand() % 99);
        adb_random(pw, len);
        memcpy(other, pw, len);
        other[rand() % len] ^= 1;
        failures += run(1, pw, len, pw, len, 1);
        failures += run(0, pw, len, pw, len, 1);
        failures += run(1, pw, len, other, len, 0);
    }
    printf("spake2 interop: %s (%d failures)\n", failures ? "FAIL" : "OK", failures);
    return failures ? 1 : 0;
}
