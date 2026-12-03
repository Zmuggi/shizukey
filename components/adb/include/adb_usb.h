#pragma once
/* ADB over USB, ESP32 as USB host (only on chips with USB-OTG, e.g. ESP32-S3). */
#include <stdbool.h>

#include "adb.h"
#include "esp_err.h"
#include "soc/soc_caps.h"

#ifdef __cplusplus
extern "C" {
#endif

#if SOC_USB_OTG_SUPPORTED
typedef enum {
    ADB_USB_DETACHED = 0, /* phone unplugged */
    ADB_USB_READY,        /* phone with USB debugging found, ADB interface claimed */
    ADB_USB_NO_ADB,       /* USB device without ADB interface (USB debugging off?) */
} adb_usb_state_t;

/* Called from the USB task. */
typedef void (*adb_usb_state_cb_t)(adb_usb_state_t state, const char *product, void *arg);

esp_err_t adb_usb_start(adb_usb_state_cb_t cb, void *arg);
bool adb_usb_ready(void);
/* Stream for adb_connect_io(); valid while adb_usb_ready(). */
adb_io_t *adb_usb_io(void);
const char *adb_usb_product(void);
/* Drops buffered bytes before a new ADB session on the same device. */
void adb_usb_reset_rx(void);
#endif

#ifdef __cplusplus
}
#endif
