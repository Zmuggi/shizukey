#include "discovery.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "lwip/ip4_addr.h"
#include "mdns.h"

static const char *TAG = "discovery";

esp_err_t discovery_init(void) {
    esp_err_t err = mdns_init();
    if (err != ESP_OK) return err;
    mdns_hostname_set("shizukey");
    mdns_instance_name_set("ShizuKey");
    return ESP_OK;
}

int discovery_find(const char *service, uint32_t timeout_ms, adb_endpoint_t *out, int max) {
    mdns_result_t *results = NULL;
    esp_err_t err = mdns_query_ptr(service, "_tcp", timeout_ms, 8, &results);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mdns query %s failed: %s", service, esp_err_to_name(err));
        return 0;
    }
    int n = 0;
    for (mdns_result_t *r = results; r && n < max; r = r->next) {
        if (!r->port) continue;
        uint32_t ip = 0;
        for (mdns_ip_addr_t *a = r->addr; a; a = a->next)
            if (a->addr.type == ESP_IPADDR_TYPE_V4) {
                ip = a->addr.u_addr.ip4.addr;
                break;
            }
        if (!ip && r->hostname) {
            /* Address record missing from the answer: resolve the host name. */
            esp_ip4_addr_t a4;
            if (mdns_query_a(r->hostname, 1500, &a4) == ESP_OK) ip = a4.addr;
        }
        if (!ip) continue;
        bool dup = false;
        for (int i = 0; i < n; i++)
            if (out[i].ip == ip && out[i].port == r->port) dup = true;
        if (dup) continue;
        out[n].ip = ip;
        out[n].port = r->port;
        snprintf(out[n].ip_str, sizeof(out[n].ip_str), IPSTR, IP2STR((esp_ip4_addr_t *)&ip));
        strlcpy(out[n].name, r->instance_name ? r->instance_name : "", sizeof(out[n].name));
        n++;
    }
    mdns_query_results_free(results);
    return n;
}
