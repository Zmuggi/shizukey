/*
 * ShizuKey - starts Shizuku on an Android phone from an ESP32,
 * over USB (ESP32-S3 as USB host) or wireless debugging (any ESP32 with Wi-Fi).
 */
#include <string.h>

#include "adb.h"
#include "board.h"
#include "discovery.h"
#include "esp_app_desc.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_system.h"
#include "keystore.h"
#include "led.h"
#include "nvs_flash.h"
#include "settings.h"
#include "soc/soc_caps.h"
#include "starter.h"
#include "status.h"
#include "web.h"
#include "wifi.h"

#if SOC_USB_OTG_SUPPORTED
#include "adb_usb.h"
#endif

static adb_key_t s_key;

#if SOC_USB_OTG_SUPPORTED
static void on_usb(adb_usb_state_t state, const char *product, void *arg) {
    sk_status_t *s = status_lock();
    s->usb_attached = state == ADB_USB_READY;
    if (state == ADB_USB_READY && product[0]) strlcpy(s->phone, product, sizeof(s->phone));
    if (state == ADB_USB_NO_ADB)
        snprintf(s->last_error, sizeof(s->last_error), "USB device '%.40s' has no ADB interface: enable USB debugging",
                 product);
    status_unlock();
    switch (state) {
        case ADB_USB_READY:
            ulog("Phone connected via USB (%s)", product[0] ? product : "ADB device");
            break;
        case ADB_USB_NO_ADB:
            ulog("USB device '%s' found, but USB debugging is off (Developer options)", product);
            return;
        default:
            ulog("USB phone disconnected");
            break;
    }
    starter_notify(EV_USB);
}
#endif

void app_main(void) {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    status_init();
    ESP_ERROR_CHECK(settings_init());
    settings_t cfg;
    cfg_copy(&cfg);
    status_set_state(cfg.ap_pass_set ? ST_BOOT : ST_SETUP);
    led_start();

    ulog("ShizuKey %s on %s", esp_app_get_description()->version, CONFIG_IDF_TARGET);
    ESP_ERROR_CHECK(wifi_start(&cfg));
    ESP_ERROR_CHECK(discovery_init());
    ESP_ERROR_CHECK(adb_init() == ADB_OK ? ESP_OK : ESP_FAIL);
    ESP_ERROR_CHECK(web_start(&s_key));
    if (!cfg.ap_pass_set)
        ulog("Setup: join Wi-Fi '%s' (password '%s') and open http://192.168.4.1", cfg.ap_ssid, cfg.ap_pass);
    else
        ulog("Wi-Fi '%s' ready, web UI: http://192.168.4.1", cfg.ap_ssid);

    if (keystore_load_or_create(&s_key) != ESP_OK) {
        status_set_error("Could not create the ADB key");
        status_set_state(ST_ERROR);
        ulog("FATAL: could not create the ADB key");
        return;
    }
    status_set_state(cfg.ap_pass_set ? ST_IDLE : ST_SETUP);
    ESP_ERROR_CHECK(starter_init(&s_key));

#if SOC_USB_OTG_SUPPORTED
    if (cfg.use_usb) {
        board_usb_host_power(true); /* ESP32-S3-USB-OTG: route USB + 5 V to the USB-A host port */
        err = adb_usb_start(on_usb, NULL);
        if (err != ESP_OK) ulog("USB host could not be started: %s", esp_err_to_name(err));
    }
#endif
}
