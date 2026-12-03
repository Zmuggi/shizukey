#include "settings.h"

#include <stdio.h>
#include <string.h>

#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "sdkconfig.h"
#include "soc/soc_caps.h"

#define NS "cfg"

static settings_t g_cfg;
static SemaphoreHandle_t g_lock;

esp_err_t settings_init(void) {
    g_lock = xSemaphoreCreateMutex();
    return settings_load(&g_cfg);
}

settings_t *cfg_lock(void) {
    xSemaphoreTake(g_lock, portMAX_DELAY);
    return &g_cfg;
}

void cfg_unlock(void) { xSemaphoreGive(g_lock); }

void cfg_copy(settings_t *out) {
    xSemaphoreTake(g_lock, portMAX_DELAY);
    *out = g_cfg;
    xSemaphoreGive(g_lock);
}

esp_err_t cfg_save_locked(void) { return settings_save(&g_cfg); }

void settings_defaults(settings_t *s) {
    memset(s, 0, sizeof(*s));
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    snprintf(s->ap_ssid, sizeof(s->ap_ssid), "ShizuKey-%02X%02X", mac[4], mac[5]);
    strlcpy(s->ap_pass, CONFIG_SK_DEFAULT_AP_PASSWORD, sizeof(s->ap_pass));
    s->ap_pass_set = false;
    strlcpy(s->pkg, DEFAULT_PACKAGE, sizeof(s->pkg));
#if SOC_USB_OTG_SUPPORTED
    s->use_usb = true;
#endif
    s->use_wifi = true;
    s->watchdog = true;
    s->wd_interval = 120;
    s->sleep_after = false;
    s->sleep_delay = 120;
    s->tcpip_port = 0;
    s->no_gateway = true;
    strlcpy(s->lang, "de", sizeof(s->lang));
}

static void get_str(nvs_handle_t h, const char *key, char *dst, size_t size) {
    size_t len = size;
    char tmp[512];
    if (size > sizeof(tmp)) return;
    if (nvs_get_str(h, key, tmp, &len) == ESP_OK) strlcpy(dst, tmp, size);
}

static void get_bool(nvs_handle_t h, const char *key, bool *dst) {
    uint8_t v;
    if (nvs_get_u8(h, key, &v) == ESP_OK) *dst = v != 0;
}

static void get_u16(nvs_handle_t h, const char *key, uint16_t *dst) {
    uint16_t v;
    if (nvs_get_u16(h, key, &v) == ESP_OK) *dst = v;
}

esp_err_t settings_load(settings_t *s) {
    settings_defaults(s);
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK; /* first boot */
    if (err != ESP_OK) return err;
    get_str(h, "ap_ssid", s->ap_ssid, sizeof(s->ap_ssid));
    get_str(h, "ap_pass", s->ap_pass, sizeof(s->ap_pass));
    get_bool(h, "ap_pass_set", &s->ap_pass_set);
    get_str(h, "sta_ssid", s->sta_ssid, sizeof(s->sta_ssid));
    get_str(h, "sta_pass", s->sta_pass, sizeof(s->sta_pass));
    get_str(h, "pkg", s->pkg, sizeof(s->pkg));
    get_str(h, "cmd", s->cmd, sizeof(s->cmd));
    get_bool(h, "use_usb", &s->use_usb);
    get_bool(h, "use_wifi", &s->use_wifi);
    get_bool(h, "watchdog", &s->watchdog);
    get_u16(h, "wd_int", &s->wd_interval);
    get_bool(h, "sleep", &s->sleep_after);
    get_u16(h, "sleep_dly", &s->sleep_delay);
    get_u16(h, "tcpip", &s->tcpip_port);
    get_bool(h, "no_gw", &s->no_gateway);
    get_str(h, "lang", s->lang, sizeof(s->lang));
    nvs_close(h);
#if !SOC_USB_OTG_SUPPORTED
    s->use_usb = false;
#endif
    if (s->wd_interval < 30) s->wd_interval = 30;
    if (!s->pkg[0]) strlcpy(s->pkg, DEFAULT_PACKAGE, sizeof(s->pkg));
    return ESP_OK;
}

esp_err_t settings_save(const settings_t *s) {
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err |= nvs_set_str(h, "ap_ssid", s->ap_ssid);
    err |= nvs_set_str(h, "ap_pass", s->ap_pass);
    err |= nvs_set_u8(h, "ap_pass_set", s->ap_pass_set);
    err |= nvs_set_str(h, "sta_ssid", s->sta_ssid);
    err |= nvs_set_str(h, "sta_pass", s->sta_pass);
    err |= nvs_set_str(h, "pkg", s->pkg);
    err |= nvs_set_str(h, "cmd", s->cmd);
    err |= nvs_set_u8(h, "use_usb", s->use_usb);
    err |= nvs_set_u8(h, "use_wifi", s->use_wifi);
    err |= nvs_set_u8(h, "watchdog", s->watchdog);
    err |= nvs_set_u16(h, "wd_int", s->wd_interval);
    err |= nvs_set_u8(h, "sleep", s->sleep_after);
    err |= nvs_set_u16(h, "sleep_dly", s->sleep_delay);
    err |= nvs_set_u16(h, "tcpip", s->tcpip_port);
    err |= nvs_set_u8(h, "no_gw", s->no_gateway);
    err |= nvs_set_str(h, "lang", s->lang);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err == ESP_OK ? ESP_OK : ESP_FAIL;
}

esp_err_t settings_reset(void) {
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_erase_all(h);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}
