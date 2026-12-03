#include <stdbool.h>

#include "board.h"
#include "sdkconfig.h"

#if CONFIG_SK_BOARD_S3_USB_OTG
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* ESP32-S3-USB-OTG (Espressif user guide / esp-bsp):
 *   GPIO18 USB_SEL      1 = USB D+/D- of the ESP32-S3 go to the USB-A host port, 0 = USB_DEV plug
 *   GPIO12 DEV_VBUS_EN  1 = host port gets 5 V from the USB_DEV plug
 *   GPIO13 BOOST_EN     1 = host port gets 5 V from the battery boost converter
 *   GPIO17 LIMIT_EN     1 = enable the current-limited output switch of the host port (~500 mA)
 * At reset all of them are low, so flashing through the USB_DEV plug keeps working. */
#define PIN_USB_SEL GPIO_NUM_18
#define PIN_DEV_VBUS_EN GPIO_NUM_12
#define PIN_BOOST_EN GPIO_NUM_13
#define PIN_LIMIT_EN GPIO_NUM_17

static const char *TAG = "board";

void board_usb_host_power(bool on) {
    const gpio_config_t io = {
        .pin_bit_mask = (1ULL << PIN_USB_SEL) | (1ULL << PIN_DEV_VBUS_EN) | (1ULL << PIN_BOOST_EN) | (1ULL << PIN_LIMIT_EN),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    static bool configured;
    if (!configured) {
        gpio_config(&io);
        configured = true;
    }
    if (!on) {
        gpio_set_level(PIN_LIMIT_EN, 0);
        gpio_set_level(PIN_DEV_VBUS_EN, 0);
        gpio_set_level(PIN_BOOST_EN, 0);
        gpio_set_level(PIN_USB_SEL, 0);
        ESP_LOGI(TAG, "USB-A host port off");
        return;
    }
    gpio_set_level(PIN_USB_SEL, 1); /* data lines first, then power */
#if CONFIG_SK_OTG_POWER_BATTERY
    gpio_set_level(PIN_DEV_VBUS_EN, 0);
    gpio_set_level(PIN_BOOST_EN, 1);
    const char *src = "battery (boost)";
#else
    gpio_set_level(PIN_BOOST_EN, 0);
    gpio_set_level(PIN_DEV_VBUS_EN, 1);
    const char *src = "USB_DEV plug";
#endif
    vTaskDelay(pdMS_TO_TICKS(20)); /* let the 5 V rail settle before the output switch */
    gpio_set_level(PIN_LIMIT_EN, 1);
    ESP_LOGI(TAG, "ESP32-S3-USB-OTG: USB-A host port on, 5 V from %s", src);
}

#else

void board_usb_host_power(bool on) { (void)on; }

#endif
