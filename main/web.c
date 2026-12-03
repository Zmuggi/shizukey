/* Web UI + JSON API, reachable only from devices in the ShizuKey Wi-Fi. */
#include "web.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

#include "esp_app_desc.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "keystore.h"
#include "lwip/sockets.h"
#include "settings.h"
#include "soc/soc_caps.h"
#include "starter.h"
#include "status.h"
#include "wifi.h"

static const char *TAG = "web";

#if SOC_USB_OTG_SUPPORTED
#define HAS_USB_HOST 1
#else
#define HAS_USB_HOST 0
#endif

extern const char index_html_start[] asm("_binary_index_html_start");
extern const char index_html_end[] asm("_binary_index_html_end");

static adb_key_t *s_key;

/* ---- helpers ------------------------------------------------------------ */

static bool from_ap(httpd_req_t *req) {
    int fd = httpd_req_to_sockfd(req);
    struct sockaddr_storage ss;
    socklen_t len = sizeof(ss);
    if (getsockname(fd, (struct sockaddr *)&ss, &len) != 0) return false;
    if (ss.ss_family == AF_INET) return wifi_is_ap_address(((struct sockaddr_in *)&ss)->sin_addr.s_addr);
#if CONFIG_LWIP_IPV6
    if (ss.ss_family == AF_INET6) {
        /* IPv4-mapped IPv6 address */
        struct sockaddr_in6 *a6 = (struct sockaddr_in6 *)&ss;
        uint32_t v4;
        memcpy(&v4, &a6->sin6_addr.un.u8_addr[12], 4);
        return wifi_is_ap_address(v4);
    }
#endif
    return false;
}

static esp_err_t guard(httpd_req_t *req) {
    status_lock()->last_http_ms = esp_timer_get_time() / 1000;
    status_unlock();
    if (from_ap(req)) return ESP_OK;
    httpd_resp_set_status(req, "403 Forbidden");
    httpd_resp_sendstr(req, "ShizuKey settings are only available inside the ShizuKey Wi-Fi.");
    return ESP_FAIL;
}

static void url_decode(char *s) {
    char *o = s;
    for (char *p = s; *p; p++) {
        if (*p == '+') {
            *o++ = ' ';
        } else if (*p == '%' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2])) {
            char hex[3] = {p[1], p[2], 0};
            *o++ = (char)strtol(hex, NULL, 16);
            p += 2;
        } else {
            *o++ = *p;
        }
    }
    *o = 0;
}

/* Reads a form-encoded body (max size-1 bytes). */
static esp_err_t read_body(httpd_req_t *req, char *buf, size_t size) {
    if (req->content_len >= size) return ESP_FAIL;
    size_t got = 0;
    while (got < req->content_len) {
        int r = httpd_req_recv(req, buf + got, req->content_len - got);
        if (r <= 0) return ESP_FAIL;
        got += (size_t)r;
    }
    buf[got] = 0;
    return ESP_OK;
}

static bool form_get(const char *body, const char *key, char *out, size_t size) {
    if (httpd_query_key_value(body, key, out, size) != ESP_OK) return false;
    url_decode(out);
    return true;
}

static bool form_bool(const char *body, const char *key, bool dflt) {
    char v[8];
    if (!form_get(body, key, v, sizeof(v))) return dflt;
    return strcmp(v, "1") == 0 || strcmp(v, "true") == 0 || strcmp(v, "on") == 0;
}

/* Appends a JSON string literal (with escaping) to out. */
static void json_str(char **p, char *end, const char *s) {
    if (*p >= end - 2) return;
    *(*p)++ = '"';
    for (; *s && *p < end - 8; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            *(*p)++ = '\\';
            *(*p)++ = (char)c;
        } else if (c < 0x20) {
            *p += snprintf(*p, end - *p, "\\u%04x", c);
        } else {
            *(*p)++ = (char)c;
        }
    }
    *(*p)++ = '"';
    **p = 0;
}

#define JS(p, end, fmt, ...) ((p) += snprintf((p), (end) - (p), fmt, ##__VA_ARGS__))

static esp_err_t send_json_ok(httpd_req_t *req, bool restart) {
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, restart ? "{\"ok\":true,\"restart\":true}" : "{\"ok\":true}");
}

static esp_err_t send_json_err(httpd_req_t *req, const char *msg) {
    char buf[200], *p = buf;
    JS(p, buf + sizeof(buf), "{\"ok\":false,\"error\":");
    json_str(&p, buf + sizeof(buf), msg);
    JS(p, buf + sizeof(buf), "}");
    httpd_resp_set_status(req, "400 Bad Request");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, buf);
}

static void restart_task(void *arg) {
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
}

static void schedule_restart(void) { xTaskCreate(restart_task, "restart", 2048, NULL, 5, NULL); }

/* ---- handlers ----------------------------------------------------------- */

static esp_err_t h_index(httpd_req_t *req) {
    if (guard(req) != ESP_OK) return ESP_OK;
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, index_html_start, index_html_end - index_html_start);
}

static esp_err_t h_status(httpd_req_t *req) {
    if (guard(req) != ESP_OK) return ESP_OK;
    const size_t size = 2600;
    char *buf = malloc(size);
    if (!buf) return httpd_resp_send_500(req);
    char *p = buf, *end = buf + size;
    int64_t now = esp_timer_get_time() / 1000;

    settings_t cfg;
    cfg_copy(&cfg);
    sk_status_t st = *status_lock();
    status_unlock();
    static const char *pair_names[] = {"idle", "busy", "ok", "fail"};

    JS(p, end, "{\"state\":\"%s\",\"transport\":", status_state_name(st.state));
    json_str(&p, end, st.transport);
    JS(p, end, ",\"phone\":");
    json_str(&p, end, st.phone);
    JS(p, end, ",\"phone_ip\":");
    json_str(&p, end, st.phone_ip);
    JS(p, end, ",\"usb_supported\":%s,\"usb\":%s,\"wifi_clients\":%d,\"sta\":%s,\"sta_ip\":",
       HAS_USB_HOST ? "true" : "false", st.usb_attached ? "true" : "false", wifi_client_count(),
       st.sta_connected ? "true" : "false");
    json_str(&p, end, st.sta_ip);
    JS(p, end, ",\"paired\":%s,\"paired_with\":", st.paired ? "true" : "false");
    json_str(&p, end, st.paired_with);
    JS(p, end, ",\"shizuku\":%s,\"last_ok_s\":%lld,\"attempts\":%d,\"error\":", st.shizuku_running ? "true" : "false",
       st.last_ok_ms ? (long long)((now - st.last_ok_ms) / 1000) : -1LL, st.attempts);
    json_str(&p, end, st.last_error);
    JS(p, end, ",\"pair\":{\"state\":\"%s\",\"msg\":", pair_names[st.pair_state & 3]);
    json_str(&p, end, st.pair_msg);
    JS(p, end, "},\"sleep_in\":%lld,\"setup\":%s,\"uptime\":%lld,\"version\":",
       st.sleep_at_ms ? (long long)((st.sleep_at_ms - now) / 1000) : -1LL, cfg.ap_pass_set ? "false" : "true",
       (long long)(now / 1000));
    json_str(&p, end, esp_app_get_description()->version);
    JS(p, end, ",\"chip\":\"%s\",\"key_ready\":%s,\"cfg\":{\"ap_ssid\":", CONFIG_IDF_TARGET,
       s_key->ready ? "true" : "false");
    json_str(&p, end, cfg.ap_ssid);
    JS(p, end, ",\"sta_ssid\":");
    json_str(&p, end, cfg.sta_ssid);
    JS(p, end, ",\"pkg\":");
    json_str(&p, end, cfg.pkg);
    JS(p, end, ",\"cmd\":");
    json_str(&p, end, cfg.cmd);
    JS(p, end,
       ",\"use_usb\":%s,\"use_wifi\":%s,\"watchdog\":%s,\"wd_interval\":%u,\"sleep_after\":%s,\"sleep_delay\":%u,"
       "\"tcpip_port\":%u,\"no_gateway\":%s,\"lang\":",
       cfg.use_usb ? "true" : "false", cfg.use_wifi ? "true" : "false", cfg.watchdog ? "true" : "false",
       cfg.wd_interval, cfg.sleep_after ? "true" : "false", cfg.sleep_delay, cfg.tcpip_port,
       cfg.no_gateway ? "true" : "false");
    json_str(&p, end, cfg.lang);
    JS(p, end, "}}");

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, buf);
    free(buf);
    return err;
}

static esp_err_t h_log(httpd_req_t *req) {
    if (guard(req) != ESP_OK) return ESP_OK;
    char *buf = malloc(3200);
    if (!buf) return httpd_resp_send_500(req);
    ulog_dump(buf, 3200);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, buf);
    free(buf);
    return err;
}

static esp_err_t h_pubkey(httpd_req_t *req) {
    if (guard(req) != ESP_OK) return ESP_OK;
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_sendstr(req, s_key->ready ? s_key->pubkey : "");
}

static bool valid_pkg(const char *s) {
    if (!*s || strlen(s) > 95) return false;
    for (; *s; s++)
        if (!isalnum((unsigned char)*s) && *s != '.' && *s != '_') return false;
    return true;
}

static esp_err_t h_config(httpd_req_t *req) {
    if (guard(req) != ESP_OK) return ESP_OK;
    char *body = malloc(2048);
    if (!body) return httpd_resp_send_500(req);
    if (read_body(req, body, 2048) != ESP_OK) {
        free(body);
        return send_json_err(req, "request too large");
    }
    char *v = malloc(1200); /* URL-encoded values can be 3x longer than decoded */
    if (!v) {
        free(body);
        return httpd_resp_send_500(req);
    }
    const size_t vs = 1200;
    settings_t *c = cfg_lock();
    settings_t old = *c, n = *c;
    const char *err = NULL;

    if (form_get(body, "ap_ssid", v, vs) && v[0]) {
        if (strlen(v) > 32) err = "Wi-Fi name too long";
        else strlcpy(n.ap_ssid, v, sizeof(n.ap_ssid));
    }
    if (form_get(body, "ap_pass", v, vs) && v[0]) {
        if (strlen(v) < 8 || strlen(v) > 63) err = "Wi-Fi password must have 8-63 characters";
        else if (strcmp(v, CONFIG_SK_DEFAULT_AP_PASSWORD) == 0) err = "Please choose a password other than the default";
        else {
            strlcpy(n.ap_pass, v, sizeof(n.ap_pass));
            n.ap_pass_set = true;
        }
    }
    if (!n.ap_pass_set && !err) err = "Set your own Wi-Fi password first";

    if (old.ap_pass_set) { /* everything else only after the initial setup */
        if (form_get(body, "sta_ssid", v, vs) && strlen(v) <= 32) strlcpy(n.sta_ssid, v, sizeof(n.sta_ssid));
        if (form_get(body, "sta_pass", v, vs) && v[0] && strlen(v) <= 64) strlcpy(n.sta_pass, v, sizeof(n.sta_pass));
        if (!n.sta_ssid[0]) n.sta_pass[0] = 0;
        if (form_get(body, "pkg", v, vs)) {
            if (!valid_pkg(v)) err = "Invalid package name";
            else strlcpy(n.pkg, v, sizeof(n.pkg));
        }
        if (form_get(body, "cmd", v, vs)) {
            if (strlen(v) >= sizeof(n.cmd)) err = "Start command too long (max. 399 characters)";
            else strlcpy(n.cmd, v, sizeof(n.cmd));
        }
        if (strstr(body, "use_usb=")) n.use_usb = HAS_USB_HOST && form_bool(body, "use_usb", n.use_usb);
        if (strstr(body, "use_wifi=")) n.use_wifi = form_bool(body, "use_wifi", n.use_wifi);
        if (strstr(body, "watchdog=")) n.watchdog = form_bool(body, "watchdog", n.watchdog);
        if (strstr(body, "sleep_after=")) n.sleep_after = form_bool(body, "sleep_after", n.sleep_after);
        if (strstr(body, "no_gateway=")) n.no_gateway = form_bool(body, "no_gateway", n.no_gateway);
        if (form_get(body, "wd_interval", v, vs)) {
            int x = atoi(v);
            n.wd_interval = (uint16_t)(x < 30 ? 30 : x > 3600 ? 3600 : x);
        }
        if (form_get(body, "sleep_delay", v, vs)) {
            int x = atoi(v);
            n.sleep_delay = (uint16_t)(x < 30 ? 30 : x > 3600 ? 3600 : x);
        }
        if (form_get(body, "tcpip_port", v, vs)) {
            int x = atoi(v);
            n.tcpip_port = (uint16_t)(x <= 0 ? 0 : x < 1024 || x > 65535 ? 5555 : x);
        }
        if (form_get(body, "lang", v, vs) && (!strcmp(v, "de") || !strcmp(v, "en")))
            strlcpy(n.lang, v, sizeof(n.lang));
    }
    if (!n.use_usb && !n.use_wifi && !err) err = "Enable at least one connection type";

    bool restart = false;
    if (!err) {
        restart = strcmp(old.ap_ssid, n.ap_ssid) || strcmp(old.ap_pass, n.ap_pass) ||
                  strcmp(old.sta_ssid, n.sta_ssid) || strcmp(old.sta_pass, n.sta_pass) ||
                  old.no_gateway != n.no_gateway || old.use_usb != n.use_usb;
        *c = n;
        if (cfg_save_locked() != ESP_OK) err = "Saving failed";
    }
    cfg_unlock();
    free(body);
    free(v);
    if (err) return send_json_err(req, err);
    ulog("Settings saved%s", restart ? ", restarting" : "");
    if (restart) schedule_restart();
    else starter_notify(EV_CFG);
    return send_json_ok(req, restart);
}

static bool setup_done(void) {
    bool done = cfg_lock()->ap_pass_set;
    cfg_unlock();
    return done;
}

static esp_err_t h_pair(httpd_req_t *req) {
    if (guard(req) != ESP_OK) return ESP_OK;
    if (!setup_done()) return send_json_err(req, "Finish the setup first");
    char body[200], code[16] = "", host[40] = "", port[8] = "";
    if (read_body(req, body, sizeof(body)) != ESP_OK) return send_json_err(req, "bad request");
    form_get(body, "code", code, sizeof(code));
    form_get(body, "host", host, sizeof(host));
    form_get(body, "port", port, sizeof(port));
    size_t len = strlen(code);
    bool digits = len >= 6 && len <= 10;
    for (size_t i = 0; i < len; i++) digits &= isdigit((unsigned char)code[i]) != 0;
    if (!digits) return send_json_err(req, "The pairing code has 6 digits");
    if (!s_key->ready) return send_json_err(req, "Key is still being generated");
    starter_request_pair(code, host, (uint16_t)atoi(port));
    return send_json_ok(req, false);
}

static esp_err_t h_start(httpd_req_t *req) {
    if (guard(req) != ESP_OK) return ESP_OK;
    if (!setup_done()) return send_json_err(req, "Finish the setup first");
    ulog("Manual start requested");
    starter_notify(EV_START);
    return send_json_ok(req, false);
}

static esp_err_t h_reboot(httpd_req_t *req) {
    if (guard(req) != ESP_OK) return ESP_OK;
    ulog("Reboot requested");
    schedule_restart();
    return send_json_ok(req, true);
}

static esp_err_t h_forget(httpd_req_t *req) {
    if (guard(req) != ESP_OK) return ESP_OK;
    if (!setup_done()) return send_json_err(req, "Finish the setup first");
    keystore_forget();
    ulog("Key and pairing deleted, restarting");
    schedule_restart();
    return send_json_ok(req, true);
}

esp_err_t web_start(adb_key_t *key) {
    s_key = key;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.max_uri_handlers = 12;
    cfg.stack_size = 6144;
    cfg.lru_purge_enable = true;
    httpd_handle_t server = NULL;
    esp_err_t err = httpd_start(&server, &cfg);
    if (err != ESP_OK) return err;
    const httpd_uri_t uris[] = {
        {.uri = "/", .method = HTTP_GET, .handler = h_index},
        {.uri = "/api/status", .method = HTTP_GET, .handler = h_status},
        {.uri = "/api/log", .method = HTTP_GET, .handler = h_log},
        {.uri = "/api/pubkey", .method = HTTP_GET, .handler = h_pubkey},
        {.uri = "/api/config", .method = HTTP_POST, .handler = h_config},
        {.uri = "/api/pair", .method = HTTP_POST, .handler = h_pair},
        {.uri = "/api/start", .method = HTTP_POST, .handler = h_start},
        {.uri = "/api/reboot", .method = HTTP_POST, .handler = h_reboot},
        {.uri = "/api/forget", .method = HTTP_POST, .handler = h_forget},
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) httpd_register_uri_handler(server, &uris[i]);
    ESP_LOGI(TAG, "web UI on http://192.168.4.1/");
    return ESP_OK;
}
