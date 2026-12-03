#pragma once
#include <stdint.h>

#include "adb.h"
#include "esp_err.h"

#define EV_USB (1u << 0)   /* USB phone attached/detached */
#define EV_WIFI (1u << 1)  /* phone joined our AP / we joined home Wi-Fi */
#define EV_START (1u << 2) /* manual "start now" */
#define EV_PAIR (1u << 3)  /* pairing requested */
#define EV_CFG (1u << 4)   /* settings changed */

esp_err_t starter_init(adb_key_t *key);
void starter_notify(uint32_t events);
/* Queues a pairing attempt. host may be empty (auto-discovery via mDNS). */
esp_err_t starter_request_pair(const char *code, const char *host, uint16_t port);
