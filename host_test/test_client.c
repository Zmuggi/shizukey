/* End-to-end test of the adb component against fake_adbd (BoringSSL). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "adb.h"
#include "adb_port.h"

#ifndef TEST_HOST
#define TEST_HOST "127.0.0.1"
#endif

static int failures = 0;
#define EXPECT(cond, ...)                                    \
    do {                                                     \
        if (cond) {                                          \
            printf("  ok   " __VA_ARGS__);                   \
        } else {                                             \
            printf("  FAIL " __VA_ARGS__);                   \
            failures++;                                      \
        }                                                    \
        printf("\n");                                        \
    } while (0)

static int auth_events = 0;
static void on_event(adb_event_t ev, void *arg) {
    (void)arg;
    if (ev == ADB_EVENT_WAIT_USER_AUTH) auth_events++;
}

static void make_key(adb_key_t *k, const char *name) {
    adb_key_init(k);
    int64_t t = adb_millis();
    if (adb_key_generate(k) != ADB_OK || adb_key_finish(k, name) != ADB_OK) {
        printf("key generation failed\n");
        exit(1);
    }
    printf("  key %s generated in %lld ms\n", name, (long long)(adb_millis() - t));
}

int main(int argc, char **argv) {
    int base = argc > 1 ? atoi(argv[1]) : 37000;
    uint16_t p_pair = base, p_conn = base + 1, p_auth = base + 2;
    char out[2048];
    int rc;

    if (adb_init() != ADB_OK) return 1;
    adb_key_t key, key2;
    make_key(&key, "shizukey@test");

    /* Export for the independent python check of the public-key format. */
    uint8_t der_buf[2000];
    const uint8_t *der;
    size_t der_len;
    adb_key_export_der(&key, der_buf, sizeof(der_buf), &der, &der_len);
    FILE *f = fopen("/tmp/sk_key.der", "wb");
    if (f) {
        fwrite(der, 1, der_len, f);
        fclose(f);
    }
    f = fopen("/tmp/sk_pub.txt", "w");
    if (f) {
        fputs(key.pubkey, f);
        fclose(f);
    }

    /* Key round trip through DER */
    adb_key_t key_rt;
    adb_key_init(&key_rt);
    rc = adb_key_load_der(&key_rt, der, der_len);
    if (rc == ADB_OK) rc = adb_key_finish(&key_rt, "shizukey@test");
    EXPECT(rc == ADB_OK && strcmp(key_rt.pubkey, key.pubkey) == 0, "key DER round trip");
    adb_key_free(&key_rt);

    printf("pairing\n");
    adb_pair_result_t pr;
    rc = adb_pair(TEST_HOST, p_pair, "000000", &key, &pr);
    EXPECT(rc == ADB_ERR_PAIR, "wrong code rejected (rc=%d %s)", rc, adb_strerror(rc));

    adb_conn_t c;
    rc = adb_connect_tcp(&c, TEST_HOST, p_conn, &key, 3000, on_event, NULL);
    EXPECT(rc != ADB_OK, "TLS connect refused before pairing (rc=%d %s)", rc, adb_strerror(rc));

    int64_t t0 = adb_millis();
    rc = adb_pair(TEST_HOST, p_pair, "123456", &key, &pr);
    EXPECT(rc == ADB_OK, "pairing with correct code (rc=%d %s, %lld ms)", rc, adb_strerror(rc),
           (long long)(adb_millis() - t0));
    EXPECT(strcmp(pr.peer_info, "adb-FAKESERIAL-a1b2c3") == 0, "peer info '%s'", pr.peer_info);

    printf("wireless connect (STLS + TLS 1.3)\n");
    rc = adb_connect_tcp(&c, TEST_HOST, p_conn, &key, 3000, on_event, NULL);
    EXPECT(rc == ADB_OK && c.tls_used, "connected over TLS (rc=%d %s)", rc, adb_strerror(rc));
    if (rc == ADB_OK) {
        EXPECT(strstr(c.banner, "ro.product.model=Fake Phone 9") != NULL, "banner '%.40s...'", c.banner);
        rc = adb_shell(&c, "pidof shizuku_server", out, sizeof(out), 5000);
        EXPECT(rc == ADB_OK && out[0] == 0, "pidof before start -> empty");
        rc = adb_shell(&c, "/data/app/x/lib/arm64/libshizuku.so --apk=/x", out, sizeof(out), 5000);
        EXPECT(rc == ADB_OK && strstr(out, "pid is 4242"), "start command output");
        rc = adb_shell(&c, "pidof shizuku_server", out, sizeof(out), 5000);
        EXPECT(rc == ADB_OK && strcmp(out, "4242\n") == 0, "pidof after start -> '4242'");
        rc = adb_shell(&c, "big", out, sizeof(out), 5000);
        EXPECT(rc == ADB_OK && strlen(out) == sizeof(out) - 1, "large output truncated safely (%zu)", strlen(out));
        rc = adb_shell(&c, "refuse-me", out, sizeof(out), 5000);
        EXPECT(rc == ADB_ERR_REFUSED, "refused service (rc=%d)", rc);
        rc = adb_shell(&c, "echo still alive", out, sizeof(out), 5000);
        EXPECT(rc == ADB_OK && strstr(out, "still alive"), "stream ids keep working");
        adb_close(&c);
    }

    printf("classic AUTH (USB-style)\n");
    auth_events = 0;
    rc = adb_connect_tcp(&c, TEST_HOST, p_auth, &key, 3000, on_event, NULL);
    EXPECT(rc == ADB_OK && auth_events == 0, "paired key accepted by signature (rc=%d, prompts=%d)", rc, auth_events);
    if (rc == ADB_OK) adb_close(&c);

    make_key(&key2, "other@test");
    auth_events = 0;
    rc = adb_connect_tcp(&c, TEST_HOST, p_auth, &key2, 5000, on_event, NULL);
    EXPECT(rc == ADB_OK && auth_events == 1, "new key -> user prompt -> accepted (rc=%d, prompts=%d)", rc,
           auth_events);
    if (rc == ADB_OK) {
        rc = adb_shell(&c, "getprop sys.boot_completed", out, sizeof(out), 5000);
        EXPECT(rc == ADB_OK && strcmp(out, "1\n") == 0, "shell over classic connection");
        adb_close(&c);
    }
    auth_events = 0;
    rc = adb_connect_tcp(&c, TEST_HOST, p_auth, &key2, 3000, on_event, NULL);
    EXPECT(rc == ADB_OK && auth_events == 0, "second connect: signature only (prompts=%d)", auth_events);
    if (rc == ADB_OK) adb_close(&c);

    adb_key_free(&key);
    adb_key_free(&key2);
    printf("%s (%d failures)\n", failures ? "FAILED" : "ALL OK", failures);
    return failures ? 1 : 0;
}
