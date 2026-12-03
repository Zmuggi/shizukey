#include "keystore.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_mac.h"
#include "nvs.h"
#include "status.h"

static const char *TAG = "keystore";
#define NS "key"

esp_err_t keystore_load_or_create(adb_key_t *key) {
    adb_key_init(key);
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    char name[40];
    snprintf(name, sizeof(name), "shizukey@esp32-%02x%02x", mac[4], mac[5]);

    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;

    size_t len = 0;
    if (nvs_get_blob(h, "rsa", NULL, &len) == ESP_OK && len > 0 && len < 2048) {
        uint8_t *der = malloc(len);
        if (der && nvs_get_blob(h, "rsa", der, &len) == ESP_OK && adb_key_load_der(key, der, len) == ADB_OK &&
            adb_key_finish(key, name) == ADB_OK) {
            free(der);
            nvs_close(h);
            ESP_LOGI(TAG, "ADB key loaded");
            return ESP_OK;
        }
        free(der);
        ESP_LOGW(TAG, "stored key unusable, generating a new one");
    }

    status_set_state(ST_KEYGEN);
    ulog("Generating RSA-2048 key (one-time, may take up to a minute)...");
    int rc = adb_key_generate(key);
    if (rc == ADB_OK) rc = adb_key_finish(key, name);
    if (rc != ADB_OK) {
        nvs_close(h);
        return ESP_FAIL;
    }
    uint8_t *buf = malloc(2000);
    const uint8_t *der;
    size_t der_len;
    if (buf && adb_key_export_der(key, buf, 2000, &der, &der_len) == ADB_OK) {
        err = nvs_set_blob(h, "rsa", der, der_len);
        nvs_erase_key(h, "paired");
        if (err == ESP_OK) err = nvs_commit(h);
    } else {
        err = ESP_FAIL;
    }
    free(buf);
    nvs_close(h);
    ulog("Key ready");
    return err;
}

esp_err_t keystore_set_paired(const char *peer) {
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_str(h, "paired", peer);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

bool keystore_get_paired(char *out, size_t size) {
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    size_t len = size;
    bool ok = nvs_get_str(h, "paired", out, &len) == ESP_OK;
    nvs_close(h);
    return ok;
}

esp_err_t keystore_forget(void) {
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_erase_all(h);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}
