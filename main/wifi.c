#include "wifi.h"

#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "lwip/ip4_addr.h"
#include "starter.h"
#include "status.h"

static const char *TAG = "wifi";

static esp_netif_t *s_ap, *s_sta;
static bool s_sta_enabled;
static int s_sta_retry;
static esp_timer_handle_t s_retry_timer;

static void retry_connect(void *arg) { esp_wifi_connect(); }

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    if (base == WIFI_EVENT) {
        switch (id) {
            case WIFI_EVENT_AP_STACONNECTED: {
                wifi_event_ap_staconnected_t *e = data;
                ulog("Phone joined the ShizuKey Wi-Fi (" MACSTR ")", MAC2STR(e->mac));
                break;
            }
            case WIFI_EVENT_AP_STADISCONNECTED: {
                wifi_event_ap_stadisconnected_t *e = data;
                ulog("Device left the ShizuKey Wi-Fi (" MACSTR ")", MAC2STR(e->mac));
                break;
            }
            case WIFI_EVENT_STA_START:
                if (s_sta_enabled) esp_wifi_connect();
                break;
            case WIFI_EVENT_STA_DISCONNECTED: {
                sk_status_t *s = status_lock();
                bool was = s->sta_connected;
                s->sta_connected = false;
                s->sta_ip[0] = 0;
                status_unlock();
                if (was) ulog("Left home Wi-Fi");
                if (s_sta_enabled) {
                    /* Back off (2 s ... 60 s): scanning disturbs our own AP, which
                     * matters when the home network is out of reach. */
                    int64_t delay_ms = 2000LL << (s_sta_retry < 5 ? s_sta_retry : 5);
                    if (delay_ms > 60000) delay_ms = 60000;
                    s_sta_retry++;
                    esp_timer_stop(s_retry_timer);
                    esp_timer_start_once(s_retry_timer, delay_ms * 1000);
                }
                break;
            }
            default:
                break;
        }
    } else if (base == IP_EVENT) {
        if (id == IP_EVENT_AP_STAIPASSIGNED) {
            ip_event_ap_staipassigned_t *e = data;
            sk_status_t *s = status_lock();
            snprintf(s->phone_ip, sizeof(s->phone_ip), IPSTR, IP2STR(&e->ip));
            status_unlock();
            ulog("Phone got IP " IPSTR, IP2STR(&e->ip));
            starter_notify(EV_WIFI);
        } else if (id == IP_EVENT_STA_GOT_IP) {
            ip_event_got_ip_t *e = data;
            s_sta_retry = 0;
            sk_status_t *s = status_lock();
            s->sta_connected = true;
            snprintf(s->sta_ip, sizeof(s->sta_ip), IPSTR, IP2STR(&e->ip_info.ip));
            status_unlock();
            ulog("Connected to home Wi-Fi, IP " IPSTR, IP2STR(&e->ip_info.ip));
            starter_notify(EV_WIFI);
        }
    }
}

esp_err_t wifi_start(const settings_t *cfg) {
    ESP_ERROR_CHECK(esp_netif_init());
    s_ap = esp_netif_create_default_wifi_ap();
    s_sta = esp_netif_create_default_wifi_sta();

    if (cfg->no_gateway) {
        /* No default route / DNS: Android keeps using mobile data for the
         * internet and treats our network as local-only. */
        uint8_t offer = 0;
        esp_netif_dhcps_stop(s_ap);
        esp_netif_dhcps_option(s_ap, ESP_NETIF_OP_SET, ESP_NETIF_ROUTER_SOLICITATION_ADDRESS, &offer, sizeof(offer));
        esp_netif_dhcps_start(s_ap);
    }

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));

    s_sta_enabled = cfg->sta_ssid[0] != 0;
    const esp_timer_create_args_t targs = {.callback = retry_connect, .name = "sta_retry"};
    ESP_ERROR_CHECK(esp_timer_create(&targs, &s_retry_timer));
    ESP_ERROR_CHECK(esp_wifi_set_mode(s_sta_enabled ? WIFI_MODE_APSTA : WIFI_MODE_AP));

    wifi_config_t ap = {0};
    strlcpy((char *)ap.ap.ssid, cfg->ap_ssid, sizeof(ap.ap.ssid));
    ap.ap.ssid_len = (uint8_t)strlen(cfg->ap_ssid);
    strlcpy((char *)ap.ap.password, cfg->ap_pass, sizeof(ap.ap.password));
    ap.ap.channel = 6;
    ap.ap.max_connection = 4;
    ap.ap.authmode = WIFI_AUTH_WPA2_WPA3_PSK;
    ap.ap.pmf_cfg.capable = true;
    ap.ap.pmf_cfg.required = false;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));

    if (s_sta_enabled) {
        wifi_config_t sta = {0};
        strlcpy((char *)sta.sta.ssid, cfg->sta_ssid, sizeof(sta.sta.ssid));
        strlcpy((char *)sta.sta.password, cfg->sta_pass, sizeof(sta.sta.password));
        sta.sta.threshold.authmode = cfg->sta_pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
        sta.sta.pmf_cfg.capable = true;
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta));
    }
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(TAG, "AP '%s' up%s", cfg->ap_ssid, s_sta_enabled ? " (+ station)" : "");
    return ESP_OK;
}

void wifi_stop(void) { esp_wifi_stop(); }

int wifi_client_count(void) {
    wifi_sta_list_t list;
    return esp_wifi_ap_get_sta_list(&list) == ESP_OK ? list.num : 0;
}

int wifi_client_ips(uint32_t *ips, int max) {
    wifi_sta_list_t list;
    if (esp_wifi_ap_get_sta_list(&list) != ESP_OK || list.num == 0) return 0;
    esp_netif_pair_mac_ip_t pairs[ESP_WIFI_MAX_CONN_NUM];
    int n = list.num < ESP_WIFI_MAX_CONN_NUM ? list.num : ESP_WIFI_MAX_CONN_NUM;
    for (int i = 0; i < n; i++) {
        memcpy(pairs[i].mac, list.sta[i].mac, 6);
        pairs[i].ip.addr = 0;
    }
    if (esp_netif_dhcps_get_clients_by_mac(s_ap, n, pairs) != ESP_OK) return 0;
    int out = 0;
    for (int i = 0; i < n && out < max; i++)
        if (pairs[i].ip.addr) ips[out++] = pairs[i].ip.addr;
    return out;
}

bool wifi_is_ap_address(uint32_t addr) {
    esp_netif_ip_info_t info;
    return esp_netif_get_ip_info(s_ap, &info) == ESP_OK && info.ip.addr == addr;
}
