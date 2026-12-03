#include "status.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "shizukey";

#define LOG_SIZE 3072

static SemaphoreHandle_t s_lock;
static sk_status_t s_status;
static char s_log[LOG_SIZE];
static size_t s_log_len;

void status_init(void) {
    s_lock = xSemaphoreCreateMutex();
    memset(&s_status, 0, sizeof(s_status));
}

sk_status_t *status_lock(void) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    return &s_status;
}

void status_unlock(void) { xSemaphoreGive(s_lock); }

void status_set_state(sk_state_t st) {
    status_lock()->state = st;
    status_unlock();
}

void status_set_error(const char *fmt, ...) {
    sk_status_t *s = status_lock();
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s->last_error, sizeof(s->last_error), fmt, ap);
    va_end(ap);
    status_unlock();
}

const char *status_state_name(sk_state_t st) {
    static const char *names[] = {"boot",     "setup",     "keygen",  "idle",    "connecting", "wait_auth",
                                  "wait_boot", "starting", "running", "not_paired", "error"};
    return (unsigned)st < sizeof(names) / sizeof(names[0]) ? names[st] : "?";
}

void ulog(const char *fmt, ...) {
    char line[200];
    int64_t s = esp_timer_get_time() / 1000000;
    int n = snprintf(line, sizeof(line), "[%02d:%02d:%02d] ", (int)(s / 3600), (int)(s / 60 % 60), (int)(s % 60));
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof(line) - n, fmt, ap);
    va_end(ap);
    ESP_LOGI(TAG, "%s", line + n);

    xSemaphoreTake(s_lock, portMAX_DELAY);
    size_t len = strlen(line);
    if (len + 1 > LOG_SIZE / 2) len = LOG_SIZE / 2 - 1;
    if (s_log_len + len + 1 >= LOG_SIZE) {
        /* drop the oldest half, at a line boundary */
        size_t cut = s_log_len / 2;
        while (cut < s_log_len && s_log[cut] != '\n') cut++;
        if (cut < s_log_len) cut++;
        memmove(s_log, s_log + cut, s_log_len - cut);
        s_log_len -= cut;
    }
    memcpy(s_log + s_log_len, line, len);
    s_log_len += len;
    s_log[s_log_len++] = '\n';
    xSemaphoreGive(s_lock);
}

size_t ulog_dump(char *buf, size_t size) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    size_t n = s_log_len < size - 1 ? s_log_len : size - 1;
    memcpy(buf, s_log + (s_log_len - n), n);
    buf[n] = 0;
    xSemaphoreGive(s_lock);
    return n;
}
