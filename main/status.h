#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    ST_BOOT = 0,
    ST_SETUP,         /* default AP password still active */
    ST_KEYGEN,        /* generating the RSA key */
    ST_IDLE,          /* waiting for a phone */
    ST_CONNECTING,
    ST_WAIT_AUTH,     /* phone shows "Allow USB debugging?" */
    ST_WAIT_BOOT,     /* phone still booting */
    ST_STARTING,
    ST_RUNNING,       /* Shizuku confirmed running */
    ST_NOT_PAIRED,    /* wireless debugging refuses our key */
    ST_ERROR,
} sk_state_t;

typedef enum { PAIR_IDLE = 0, PAIR_BUSY, PAIR_OK, PAIR_FAIL } pair_state_t;

typedef struct {
    sk_state_t state;
    char transport[8];      /* "usb" / "wifi" / "" */
    char phone[64];         /* model from the ADB banner or USB product string */
    char phone_ip[16];
    bool usb_attached;
    bool sta_connected;
    char sta_ip[16];
    bool paired;
    char paired_with[96];
    bool shizuku_running;
    int64_t last_ok_ms;     /* uptime of last confirmation, 0 = never */
    int attempts;
    char last_error[120];
    pair_state_t pair_state;
    char pair_msg[120];
    int64_t sleep_at_ms;    /* 0 = no sleep scheduled */
    int64_t last_http_ms;
} sk_status_t;

void status_init(void);
/* Lock before reading/writing fields of the returned struct. */
sk_status_t *status_lock(void);
void status_unlock(void);
void status_set_state(sk_state_t st);
void status_set_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
const char *status_state_name(sk_state_t st);

/* User-visible event log (also printed to the serial console). */
void ulog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
size_t ulog_dump(char *buf, size_t size);
