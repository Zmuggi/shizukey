/*
 * The heart of ShizuKey: finds the phone (USB or Wi-Fi), connects via ADB,
 * checks whether shizuku_server runs and starts it if not.
 */
#include "starter.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "discovery.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "keystore.h"
#include "settings.h"
#include "soc/soc_caps.h"
#include "status.h"
#include "wifi.h"

#if SOC_USB_OTG_SUPPORTED
#include "adb_usb.h"
#endif

static const char *TAG = "starter";

#define EV_ALL (EV_USB | EV_WIFI | EV_START | EV_PAIR | EV_CFG)
#define USER_AUTH_WAIT_MS 60000

typedef enum {
    CY_RUNNING,     /* already running */
    CY_STARTED,     /* we started it */
    CY_NO_PHONE,    /* nothing connected */
    CY_RETRY,       /* not ready yet (booting, wireless debugging off) */
    CY_RETRY_SOON,  /* adbd restarting (tcpip) */
    CY_NOT_PAIRED,
    CY_AUTH_DENIED,
    CY_FAILED,
} cy_t;

static EventGroupHandle_t s_eg;
static adb_key_t *s_key;
static SemaphoreHandle_t s_pair_lock;
static struct {
    char code[16];
    char host[40];
    uint16_t port;
} s_pair_req;
static char s_last_note[120];

static inline int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

/* Logs only when the message differs from the previous note (avoids spam on retries). */
static void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void note(const char *fmt, ...) {
    char buf[120];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    status_set_error("%s", buf);
    if (strcmp(buf, s_last_note) != 0) {
        strlcpy(s_last_note, buf, sizeof(s_last_note));
        ulog("%s", buf);
    }
}

static void trim(char *s) {
    size_t n = strlen(s);
    while (n && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t')) s[--n] = 0;
}

static void last_line(const char *text, char *out, size_t size) {
    const char *end = text + strlen(text);
    while (end > text && (end[-1] == '\n' || end[-1] == '\r')) end--;
    const char *start = end;
    while (start > text && start[-1] != '\n') start--;
    size_t n = (size_t)(end - start) < size - 1 ? (size_t)(end - start) : size - 1;
    memcpy(out, start, n);
    out[n] = 0;
}

static void banner_value(const char *banner, const char *key, char *out, size_t size) {
    out[0] = 0;
    const char *p = strstr(banner, key);
    if (!p) return;
    p += strlen(key);
    size_t n = 0;
    while (p[n] && p[n] != ';' && n < size - 1) n++;
    memcpy(out, p, n);
    out[n] = 0;
}

static void on_adb_event(adb_event_t ev, void *arg) {
    if (ev == ADB_EVENT_WAIT_USER_AUTH) {
        status_set_state(ST_WAIT_AUTH);
        ulog("Please confirm 'Allow USB debugging?' on the phone (tick 'Always allow from this computer')");
    }
}

static void build_start_cmd(const settings_t *c, char *out, size_t size) {
    if (c->cmd[0]) {
        strlcpy(out, c->cmd, size);
        return;
    }
    /* Same command Shizuku itself runs over ADB (<nativeLibraryDir>/libshizuku.so --apk=<apk>),
     * with a fallback to start.sh used by Shizuku < 13.6. */
    snprintf(out, size,
             "P=$(pm path %s 2>/dev/null | grep base.apk | head -n 1 | sed 's/^package://'); "
             "if [ -z \"$P\" ]; then echo 'SK_ERR: package %s is not installed'; exit 1; fi; "
             "D=${P%%/*}; "
             "for A in arm64 arm x86_64 x86; do L=\"$D/lib/$A/libshizuku.so\"; "
             "if [ -f \"$L\" ]; then exec \"$L\" --apk=\"$P\"; fi; done; "
             "S=/storage/emulated/0/Android/data/%s/start.sh; "
             "if [ -f \"$S\" ]; then exec sh \"$S\"; fi; "
             "echo 'SK_ERR: no Shizuku starter found in the app'",
             c->pkg, c->pkg, c->pkg);
}

static bool shizuku_running(adb_conn_t *c, int *rc_out) {
    char out[64];
    int rc = adb_shell(c, "pidof shizuku_server", out, sizeof(out), 8000);
    if (rc_out) *rc_out = rc;
    trim(out);
    return rc == ADB_OK && out[0] != 0;
}

/* Runs once an ADB connection is up. */
static cy_t session(adb_conn_t *c, const char *via, const settings_t *cfg) {
    char out[640], model[48];
    banner_value(c->banner, "ro.product.model=", model, sizeof(model));
    sk_status_t *s = status_lock();
    strlcpy(s->transport, via, sizeof(s->transport));
    if (model[0]) strlcpy(s->phone, model, sizeof(s->phone));
    status_unlock();

    int rc = adb_shell(c, "getprop sys.boot_completed", out, sizeof(out), 8000);
    if (rc != ADB_OK) {
        note("ADB shell failed: %s", adb_strerror(rc));
        return CY_FAILED;
    }
    trim(out);
    if (strcmp(out, "1") != 0) {
        status_set_state(ST_WAIT_BOOT);
        note("Phone is still booting, waiting...");
        return CY_RETRY;
    }

    if (shizuku_running(c, &rc)) return CY_RUNNING;
    if (rc != ADB_OK) {
        note("ADB shell failed: %s", adb_strerror(rc));
        return CY_FAILED;
    }

    if (strcmp(via, "usb") == 0 && cfg->tcpip_port) {
        rc = adb_shell(c, "getprop service.adb.tcp.port", out, sizeof(out), 8000);
        trim(out);
        if (rc == ADB_OK && atoi(out) != cfg->tcpip_port) {
            char svc[24];
            snprintf(svc, sizeof(svc), "tcpip:%u", cfg->tcpip_port);
            ulog("Switching adbd to TCP mode on port %u (adbd restarts)...", cfg->tcpip_port);
            adb_run_service(c, svc, out, sizeof(out), 5000);
            return CY_RETRY_SOON;
        }
    }

    status_set_state(ST_STARTING);
    ulog("Starting Shizuku (%s) via %s...", cfg->cmd[0] ? "custom command" : cfg->pkg, via);
    char *cmd = malloc(1024);
    if (!cmd) return CY_FAILED;
    build_start_cmd(cfg, cmd, 1024);
    rc = adb_shell(c, cmd, out, sizeof(out), 30000);
    free(cmd);
    char tail[110];
    last_line(out, tail, sizeof(tail));
    if (rc != ADB_OK && rc != ADB_ERR_TIMEOUT) {
        note("Start command failed: %s", adb_strerror(rc));
        return CY_FAILED;
    }
    if (strstr(out, "SK_ERR")) {
        note("%s", strstr(out, "SK_ERR") + 8);
        return CY_FAILED;
    }
    if (tail[0]) ulog("  > %s", tail);
    for (int i = 0; i < 8; i++) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        if (shizuku_running(c, NULL)) return CY_STARTED;
    }
    note("Start command ran, but shizuku_server is not running (%s)", tail[0] ? tail : "no output");
    return CY_FAILED;
}

static cy_t cycle_usb(const settings_t *cfg) {
#if SOC_USB_OTG_SUPPORTED
    if (!cfg->use_usb || !adb_usb_ready()) return CY_NO_PHONE;
    sk_status_t *s = status_lock();
    s->state = ST_CONNECTING;
    strlcpy(s->transport, "usb", sizeof(s->transport));
    status_unlock();
    adb_usb_reset_rx();
    adb_conn_t c;
    int rc = adb_connect_io(&c, adb_usb_io(), s_key, USER_AUTH_WAIT_MS, on_adb_event, NULL);
    if (rc == ADB_ERR_AUTH) {
        note("USB debugging was not allowed on the phone");
        return CY_AUTH_DENIED;
    }
    if (rc != ADB_OK) {
        note("USB connection failed: %s", adb_strerror(rc));
        return CY_FAILED;
    }
    cy_t r = session(&c, "usb", cfg);
    adb_close(&c);
    return r;
#else
    return CY_NO_PHONE;
#endif
}

static cy_t cycle_wifi(const settings_t *cfg) {
    if (!cfg->use_wifi) return CY_NO_PHONE;
    sk_status_t *s = status_lock();
    bool sta = s->sta_connected;
    status_unlock();
    if (wifi_client_count() == 0 && !sta) return CY_NO_PHONE;

    adb_endpoint_t eps[4];
    int n = discovery_find(SVC_ADB_CONNECT, 2500, eps, 4);
    int last_rc = ADB_OK;
    bool refused = false;
    for (int i = 0; i < n; i++) {
        s = status_lock();
        s->state = ST_CONNECTING;
        strlcpy(s->transport, "wifi", sizeof(s->transport));
        strlcpy(s->phone_ip, eps[i].ip_str, sizeof(s->phone_ip));
        status_unlock();
        adb_conn_t c;
        int rc = adb_connect_tcp(&c, eps[i].ip_str, eps[i].port, s_key, USER_AUTH_WAIT_MS, on_adb_event, NULL);
        if (rc == ADB_OK) {
            cy_t r = session(&c, "wifi", cfg);
            adb_close(&c);
            return r;
        }
        ESP_LOGW(TAG, "%s:%u: %s", eps[i].ip_str, eps[i].port, adb_strerror(rc));
        if (rc == ADB_ERR_TLS || rc == ADB_ERR_IO) refused = true;
        last_rc = rc;
    }

    /* Classic TCP mode (adb tcpip) as fallback, e.g. opened earlier via USB. */
    if (cfg->tcpip_port) {
        uint32_t ips[4];
        int m = wifi_client_ips(ips, 4);
        for (int i = 0; i < m; i++) {
            char ip[16];
            snprintf(ip, sizeof(ip), "%u.%u.%u.%u", (unsigned)(ips[i] & 0xff), (unsigned)((ips[i] >> 8) & 0xff),
                     (unsigned)((ips[i] >> 16) & 0xff), (unsigned)(ips[i] >> 24));
            adb_conn_t c;
            if (adb_connect_tcp(&c, ip, cfg->tcpip_port, s_key, USER_AUTH_WAIT_MS, on_adb_event, NULL) == ADB_OK) {
                cy_t r = session(&c, "wifi", cfg);
                adb_close(&c);
                return r;
            }
        }
    }

    if (n == 0) {
        status_set_state(ST_IDLE);
        note("Phone is in Wi-Fi, but wireless debugging is not active (yet)");
        return CY_RETRY;
    }
    if (refused) {
        status_set_state(ST_NOT_PAIRED);
        note("Wireless debugging refused the connection - pair ShizuKey first (web UI)");
        return CY_NOT_PAIRED;
    }
    note("Wi-Fi connection failed: %s", adb_strerror(last_rc));
    return CY_FAILED;
}

static void do_pair(void) {
    char code[16], host[40];
    uint16_t port;
    xSemaphoreTake(s_pair_lock, portMAX_DELAY);
    strlcpy(code, s_pair_req.code, sizeof(code));
    strlcpy(host, s_pair_req.host, sizeof(host));
    port = s_pair_req.port;
    xSemaphoreGive(s_pair_lock);

    sk_status_t *s = status_lock();
    s->pair_state = PAIR_BUSY;
    strlcpy(s->pair_msg, "Searching for the pairing service...", sizeof(s->pair_msg));
    status_unlock();

    adb_endpoint_t ep = {0};
    bool found = false;
    if (host[0] && port) {
        strlcpy(ep.ip_str, host, sizeof(ep.ip_str));
        ep.port = port;
        found = true;
    } else {
        for (int i = 0; i < 4 && !found; i++) found = discovery_find(SVC_ADB_PAIRING, 2500, &ep, 1) > 0;
    }
    int rc = ADB_ERR_CONNECT;
    adb_pair_result_t res = {0};
    if (found) {
        ulog("Pairing with %s:%u...", ep.ip_str, ep.port);
        s = status_lock();
        snprintf(s->pair_msg, sizeof(s->pair_msg), "Pairing with %s...", ep.ip_str);
        status_unlock();
        rc = adb_pair(ep.ip_str, ep.port, code, s_key, &res);
    }
    s = status_lock();
    if (rc == ADB_OK) {
        s->pair_state = PAIR_OK;
        s->paired = true;
        strlcpy(s->paired_with, res.peer_info, sizeof(s->paired_with));
        snprintf(s->pair_msg, sizeof(s->pair_msg), "Paired with %.100s", res.peer_info);
    } else {
        s->pair_state = PAIR_FAIL;
        if (!found)
            strlcpy(s->pair_msg, "Pairing service not found: keep the pairing dialog open and the phone in the ShizuKey Wi-Fi",
                    sizeof(s->pair_msg));
        else
            snprintf(s->pair_msg, sizeof(s->pair_msg), "Pairing failed: %s", adb_strerror(rc));
    }
    char msg[120];
    strlcpy(msg, s->pair_msg, sizeof(msg));
    status_unlock();
    ulog("%s", msg);
    if (rc == ADB_OK) {
        keystore_set_paired(res.peer_info);
        starter_notify(EV_START);
    }
}

static void go_to_sleep(void) {
    ulog("Going to deep sleep. Power-cycle ShizuKey (e.g. phone reboot) to wake it up.");
    vTaskDelay(pdMS_TO_TICKS(300));
    wifi_stop();
    esp_deep_sleep_start(); /* no wake-up source: sleeps until reset / power loss */
}

static void starter_task(void *arg) {
    int64_t next_check = now_ms() + 1000; /* first look shortly after boot */
    int fails = 0;
    bool was_running = false;
    for (;;) {
        int64_t now = now_ms();
        int64_t wake = next_check ? next_check : now + 5000;
        sk_status_t *s = status_lock();
        int64_t sleep_at = s->sleep_at_ms, last_http = s->last_http_ms;
        status_unlock();
        if (sleep_at && sleep_at < wake) wake = sleep_at;
        int64_t wait = wake - now;
        if (wait < 10) wait = 10;
        if (wait > 5000) wait = 5000;

        EventBits_t ev = xEventGroupWaitBits(s_eg, EV_ALL, pdTRUE, pdFALSE, pdMS_TO_TICKS(wait));
        now = now_ms();
        if (ev & EV_PAIR) do_pair();
        if (ev & (EV_USB | EV_WIFI | EV_START | EV_CFG)) {
            next_check = now;
            fails = 0;
        }

        if (sleep_at && now >= sleep_at) {
            if (now - last_http < 60000) {
                /* someone is using the web UI: postpone */
                status_lock()->sleep_at_ms = last_http + 60000;
                status_unlock();
            } else {
                go_to_sleep();
            }
        }

        if (!next_check || now < next_check) continue;

        settings_t cfg;
        cfg_copy(&cfg);
        if (!cfg.ap_pass_set) {
            status_set_state(ST_SETUP);
            next_check = now + 5000;
            continue;
        }

        cy_t r = cycle_usb(&cfg);
        if (r == CY_NO_PHONE) r = cycle_wifi(&cfg);
        now = now_ms();

        switch (r) {
            case CY_RUNNING:
            case CY_STARTED: {
                s = status_lock();
                s->state = ST_RUNNING;
                s->shizuku_running = true;
                s->last_ok_ms = now;
                s->attempts = 0;
                s->last_error[0] = 0;
                if (cfg.sleep_after && !s->sleep_at_ms) s->sleep_at_ms = now + (int64_t)cfg.sleep_delay * 1000;
                int64_t sl = s->sleep_at_ms;
                status_unlock();
                s_last_note[0] = 0;
                if (r == CY_STARTED)
                    ulog("Shizuku started successfully");
                else if (!was_running)
                    ulog("Shizuku is running");
                if (sl && cfg.sleep_after && (r == CY_STARTED || !was_running))
                    ulog("Deep sleep in %d s", (int)((sl - now) / 1000));
                was_running = true;
                fails = 0;
                next_check = cfg.watchdog ? now + (int64_t)cfg.wd_interval * 1000 : 0;
                break;
            }
            case CY_NO_PHONE:
                s = status_lock();
                s->state = ST_IDLE;
                s->shizuku_running = false;
                s->transport[0] = 0;
                status_unlock();
                was_running = false;
                next_check = 0; /* wait for USB / Wi-Fi events */
                break;
            case CY_RETRY:
                next_check = now + 10000;
                break;
            case CY_RETRY_SOON:
                next_check = now + 3000;
                break;
            case CY_NOT_PAIRED:
                was_running = false;
                next_check = now + 60000;
                break;
            case CY_AUTH_DENIED:
                status_set_state(ST_ERROR);
                was_running = false;
                next_check = now + 30000;
                break;
            case CY_FAILED:
            default: {
                fails++;
                int64_t backoff = 10000LL << (fails - 1 < 5 ? fails - 1 : 5);
                if (backoff > 300000) backoff = 300000;
                s = status_lock();
                s->state = ST_ERROR;
                s->shizuku_running = false;
                s->attempts = fails;
                status_unlock();
                was_running = false;
                next_check = now + backoff;
                break;
            }
        }
    }
}

esp_err_t starter_init(adb_key_t *key) {
    s_key = key;
    s_eg = xEventGroupCreate();
    s_pair_lock = xSemaphoreCreateMutex();
    char peer[96];
    if (keystore_get_paired(peer, sizeof(peer))) {
        sk_status_t *s = status_lock();
        s->paired = true;
        strlcpy(s->paired_with, peer, sizeof(s->paired_with));
        status_unlock();
    }
    /* TLS handshakes with RSA-2048 need a generous stack. */
    return xTaskCreate(starter_task, "starter", 12288, NULL, 4, NULL) == pdPASS ? ESP_OK : ESP_FAIL;
}

void starter_notify(uint32_t events) {
    if (s_eg) xEventGroupSetBits(s_eg, events);
}

esp_err_t starter_request_pair(const char *code, const char *host, uint16_t port) {
    xSemaphoreTake(s_pair_lock, portMAX_DELAY);
    strlcpy(s_pair_req.code, code, sizeof(s_pair_req.code));
    strlcpy(s_pair_req.host, host ? host : "", sizeof(s_pair_req.host));
    s_pair_req.port = port;
    xSemaphoreGive(s_pair_lock);
    sk_status_t *s = status_lock();
    s->pair_state = PAIR_BUSY;
    strlcpy(s->pair_msg, "Queued...", sizeof(s->pair_msg));
    status_unlock();
    starter_notify(EV_PAIR);
    return ESP_OK;
}
