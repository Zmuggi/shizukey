#pragma once
/* Platform shim so the ADB code builds both on ESP-IDF and on a Linux host (tests). */
#include <stddef.h>
#include <stdint.h>

#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define ADB_LOGE(tag, fmt, ...) ESP_LOGE(tag, fmt, ##__VA_ARGS__)
#define ADB_LOGW(tag, fmt, ...) ESP_LOGW(tag, fmt, ##__VA_ARGS__)
#define ADB_LOGI(tag, fmt, ...) ESP_LOGI(tag, fmt, ##__VA_ARGS__)
#define ADB_LOGD(tag, fmt, ...) ESP_LOGD(tag, fmt, ##__VA_ARGS__)

static inline void adb_random(void *buf, size_t len) {
    /* RSA key generation calls this thousands of times in a tight loop; a
     * short sleep now and then keeps the idle task (and its watchdog) alive. */
    static unsigned calls;
    if ((++calls & 31) == 0) vTaskDelay(1);
    esp_fill_random(buf, len);
}
static inline int64_t adb_millis(void) { return esp_timer_get_time() / 1000; }
static inline void adb_sleep_ms(int ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }

#else /* host build */
#include <stdio.h>
#include <sys/random.h>
#include <time.h>
#include <unistd.h>

#define ADB_LOG_(lvl, tag, fmt, ...) fprintf(stderr, lvl " (%s) " fmt "\n", tag, ##__VA_ARGS__)
#define ADB_LOGE(tag, fmt, ...) ADB_LOG_("E", tag, fmt, ##__VA_ARGS__)
#define ADB_LOGW(tag, fmt, ...) ADB_LOG_("W", tag, fmt, ##__VA_ARGS__)
#define ADB_LOGI(tag, fmt, ...) ADB_LOG_("I", tag, fmt, ##__VA_ARGS__)
#define ADB_LOGD(tag, fmt, ...) ((void)0)

static inline void adb_random(void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    while (len) {
        ssize_t n = getrandom(p, len, 0);
        if (n <= 0) continue;
        p += n;
        len -= (size_t)n;
    }
}
static inline int64_t adb_millis(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static inline void adb_sleep_ms(int ms) { usleep((useconds_t)ms * 1000); }
#endif

/* mbedTLS-compatible RNG callback backed by adb_random(). */
static inline int adb_rng(void *ctx, unsigned char *out, size_t len) {
    (void)ctx;
    adb_random(out, len);
    return 0;
}
