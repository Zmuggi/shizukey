/* Status LED (WS2812 or plain GPIO) and BOOT-button factory reset. */
#include "led.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "settings.h"
#include "status.h"

#if CONFIG_SK_LED_WS2812
#include "led_strip.h"
static led_strip_handle_t s_strip;
#endif

static const char *TAG = "led";

typedef struct {
    uint8_t r, g, b;
    uint16_t on_ms, off_ms; /* off_ms == 0 -> solid */
    uint8_t blinks;         /* blinks per cycle (1 or 2) */
} pattern_t;

static pattern_t pattern_for(sk_state_t st, bool shizuku) {
    switch (st) {
        case ST_SETUP: return (pattern_t){20, 20, 20, 900, 900, 1};
        case ST_KEYGEN: return (pattern_t){30, 0, 30, 150, 150, 1};
        case ST_IDLE: return (pattern_t){0, 0, 30, 80, 1900, 1};
        case ST_CONNECTING:
        case ST_STARTING: return (pattern_t){30, 20, 0, 120, 120, 1};
        case ST_WAIT_AUTH:
        case ST_WAIT_BOOT: return (pattern_t){30, 0, 30, 120, 900, 2};
        case ST_RUNNING: return (pattern_t){0, 25, 0, 1000, 0, 1};
        case ST_NOT_PAIRED: return (pattern_t){30, 10, 0, 500, 500, 1};
        case ST_ERROR: return (pattern_t){40, 0, 0, 200, 800, 2};
        default: return (pattern_t){10, 10, 10, 100, 400, 1};
    }
}

static void set_led(bool on, const pattern_t *p) {
#if CONFIG_SK_LED_WS2812
    if (on) led_strip_set_pixel(s_strip, 0, p->r, p->g, p->b);
    else led_strip_set_pixel(s_strip, 0, 0, 0, 0);
    led_strip_refresh(s_strip);
#elif CONFIG_SK_LED_GPIO
#ifdef CONFIG_SK_LED_ACTIVE_LOW /* an unset bool option is not defined at all */
    gpio_set_level(CONFIG_SK_LED_PIN, !on);
#else
    gpio_set_level(CONFIG_SK_LED_PIN, on);
#endif
#endif
}

/* Waits ms while watching the BOOT button (held 5 s -> reset settings and restart). */
static void wait_and_poll(int ms, int *held_ms) {
    while (ms > 0) {
        int step = ms > 50 ? 50 : ms;
        vTaskDelay(pdMS_TO_TICKS(step));
        ms -= step;
#if CONFIG_SK_BUTTON_PIN >= 0
        if (gpio_get_level(CONFIG_SK_BUTTON_PIN) == 0) {
            *held_ms += step;
            if (*held_ms >= 5000) {
                ulog("Button held 5 s: resetting settings");
                settings_reset();
                vTaskDelay(pdMS_TO_TICKS(300));
                esp_restart();
            }
        } else {
            *held_ms = 0;
        }
#endif
    }
}

static void led_task(void *arg) {
    int held = 0;
    for (;;) {
        sk_status_t *s = status_lock();
        sk_state_t st = s->state;
        bool shizuku = s->shizuku_running;
        status_unlock();
        pattern_t p = pattern_for(st, shizuku);
        if (p.off_ms == 0) {
            set_led(true, &p);
            wait_and_poll(p.on_ms, &held);
            continue;
        }
        for (int i = 0; i < p.blinks; i++) {
            set_led(true, &p);
            wait_and_poll(p.on_ms, &held);
            set_led(false, &p);
            wait_and_poll(i + 1 < p.blinks ? 150 : p.off_ms, &held);
        }
    }
}

void led_start(void) {
#if CONFIG_SK_LED_WS2812
    led_strip_config_t strip_cfg = {
        .strip_gpio_num = CONFIG_SK_LED_PIN,
        .max_leds = 1,
    };
    led_strip_rmt_config_t rmt_cfg = {.resolution_hz = 10 * 1000 * 1000};
    if (led_strip_new_rmt_device(&strip_cfg, &rmt_cfg, &s_strip) != ESP_OK) {
        ESP_LOGW(TAG, "no WS2812 on GPIO %d", CONFIG_SK_LED_PIN);
        return;
    }
    led_strip_clear(s_strip);
#elif CONFIG_SK_LED_GPIO
    gpio_reset_pin(CONFIG_SK_LED_PIN);
    gpio_set_direction(CONFIG_SK_LED_PIN, GPIO_MODE_OUTPUT);
#endif
#if CONFIG_SK_BUTTON_PIN >= 0
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << CONFIG_SK_BUTTON_PIN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&io);
#endif
    xTaskCreate(led_task, "led", 3072, NULL, 2, NULL);
}
