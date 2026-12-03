#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "settings.h"

/* Starts the ShizuKey access point (and optionally joins cfg->sta_ssid). */
esp_err_t wifi_start(const settings_t *cfg);
void wifi_stop(void);
int wifi_client_count(void);
/* IPv4 addresses (network byte order) of devices connected to our AP. */
int wifi_client_ips(uint32_t *ips, int max);
/* True if addr (network byte order) is our own AP address. */
bool wifi_is_ap_address(uint32_t addr);
