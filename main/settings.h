#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#define DEFAULT_PACKAGE "moe.shizuku.privileged.api"

typedef struct {
    char ap_ssid[33];
    char ap_pass[65];
    bool ap_pass_set;      /* default password was changed (required before use) */
    char sta_ssid[33];     /* optional: also join this network (e.g. home Wi-Fi) */
    char sta_pass[65];
    char pkg[96];          /* Shizuku (fork) package name */
    char cmd[400];         /* custom start command, empty = built-in starter */
    bool use_usb;          /* ADB over USB (ESP32-S3) */
    bool use_wifi;         /* ADB over wireless debugging */
    bool watchdog;         /* re-check periodically and restart if needed */
    uint16_t wd_interval;  /* seconds */
    bool sleep_after;      /* deep sleep after a successful start */
    uint16_t sleep_delay;  /* seconds before going to sleep */
    uint16_t tcpip_port;   /* 0 = off; otherwise switch adbd to TCP mode on this port (USB only) */
    bool no_gateway;       /* DHCP: offer no gateway/DNS so the phone keeps mobile data */
    char lang[3];          /* "de" / "en" (web UI default) */
} settings_t;

/* Global settings instance, shared by web UI and starter. */
esp_err_t settings_init(void);
settings_t *cfg_lock(void);
void cfg_unlock(void);
/* Copies the current settings (thread-safe). */
void cfg_copy(settings_t *out);
/* Persists the global instance (call while holding cfg_lock). */
esp_err_t cfg_save_locked(void);

esp_err_t settings_load(settings_t *s);
esp_err_t settings_save(const settings_t *s);
void settings_defaults(settings_t *s);
/* Erases the stored settings (the ADB key is kept). */
esp_err_t settings_reset(void);
