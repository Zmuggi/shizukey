#pragma once
#include <stdint.h>

#include "esp_err.h"

#define SVC_ADB_CONNECT "_adb-tls-connect"
#define SVC_ADB_PAIRING "_adb-tls-pairing"

typedef struct {
    uint32_t ip; /* network byte order */
    uint16_t port;
    char ip_str[16];
    char name[48];
} adb_endpoint_t;

esp_err_t discovery_init(void);
/* Browses an Android wireless-debugging service via mDNS. Returns number of endpoints. */
int discovery_find(const char *service, uint32_t timeout_ms, adb_endpoint_t *out, int max);
