/*
 * ADB over USB with the ESP32 as USB host (ESP32-S2/S3/P4 with USB-OTG).
 * The phone is the USB device; we look for its ADB interface
 * (class 0xFF / subclass 0x42 / protocol 0x01) and talk over the two bulk endpoints.
 */
#include "sdkconfig.h"
#include "soc/soc_caps.h"

#if SOC_USB_OTG_SUPPORTED

#include <string.h>

#include "adb_usb.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "usb/usb_helpers.h"
#include "usb/usb_host.h"

static const char *TAG = "adb_usb";

#define ADB_CLASS 0xff
#define ADB_SUBCLASS 0x42
#define ADB_PROTOCOL 0x01
#define XFER_SIZE 4096

typedef enum { ACT_NONE = 0, ACT_OPEN = 1, ACT_CLOSE = 2 } action_t;

static struct {
    usb_host_client_handle_t client;
    usb_device_handle_t dev;
    volatile uint32_t actions;
    uint8_t new_addr;
    uint8_t intf;
    uint8_t ep_in, ep_out;
    int mps_in;
    usb_transfer_t *xin, *xout;
    SemaphoreHandle_t sem_in, sem_out;
    SemaphoreHandle_t io_lock; /* held by the I/O task during a transfer; by open/close while (de)initialising */
    volatile bool ready;
    size_t rx_off, rx_avail;
    char product[64];
    adb_io_t io;
    adb_usb_state_cb_t cb;
    void *cb_arg;
} s;

/* ---- transfers ---------------------------------------------------------- */

static void xfer_done(usb_transfer_t *t) { xSemaphoreGive((SemaphoreHandle_t)t->context); }

/* Waits for a submitted transfer; on timeout the endpoint is halted and flushed. */
static int wait_xfer(usb_transfer_t *t, SemaphoreHandle_t sem, int timeout_ms) {
    if (xSemaphoreTake(sem, pdMS_TO_TICKS(timeout_ms)) == pdTRUE) {
        return t->status == USB_TRANSFER_STATUS_COMPLETED ? ADB_OK : ADB_ERR_IO;
    }
    /* Cancel: halt + flush makes the stack complete the transfer as canceled. */
    if (s.dev) {
        usb_host_endpoint_halt(s.dev, t->bEndpointAddress);
        usb_host_endpoint_flush(s.dev, t->bEndpointAddress);
        xSemaphoreTake(sem, pdMS_TO_TICKS(500));
        usb_host_endpoint_clear(s.dev, t->bEndpointAddress);
    }
    return ADB_ERR_TIMEOUT;
}

static int usb_send_locked(const void *buf, size_t len) {
    const uint8_t *p = buf;
    while (len) {
        if (!s.ready) return ADB_ERR_IO;
        size_t n = len < XFER_SIZE ? len : XFER_SIZE;
        memcpy(s.xout->data_buffer, p, n);
        s.xout->num_bytes = (int)n;
        /* Like the adb host: terminate writes that are a multiple of MPS with a ZLP. */
        s.xout->flags = (n == len) ? USB_TRANSFER_FLAG_ZERO_PACK : 0;
        if (usb_host_transfer_submit(s.xout) != ESP_OK) return ADB_ERR_IO;
        int rc = wait_xfer(s.xout, s.sem_out, 5000);
        if (rc != ADB_OK) return rc;
        p += n;
        len -= n;
    }
    return ADB_OK;
}

static int usb_recv_locked(void *buf, size_t len, int timeout_ms) {
    uint8_t *p = buf;
    while (len) {
        if (s.rx_avail) {
            size_t n = len < s.rx_avail ? len : s.rx_avail;
            memcpy(p, s.xin->data_buffer + s.rx_off, n);
            s.rx_off += n;
            s.rx_avail -= n;
            p += n;
            len -= n;
            continue;
        }
        if (!s.ready) return ADB_ERR_IO;
        /* Request exactly what we need (rounded to MPS) so a transfer never
         * spans two ADB writes of the phone. */
        int want = usb_round_up_to_mps((int)len, s.mps_in);
        if (want > XFER_SIZE) want = XFER_SIZE;
        s.xin->num_bytes = want;
        if (usb_host_transfer_submit(s.xin) != ESP_OK) return ADB_ERR_IO;
        int rc = wait_xfer(s.xin, s.sem_in, timeout_ms);
        if (rc != ADB_OK) return rc;
        s.rx_off = 0;
        s.rx_avail = (size_t)s.xin->actual_num_bytes;
    }
    return ADB_OK;
}

static int usb_send(adb_io_t *io, const void *buf, size_t len) {
    xSemaphoreTake(s.io_lock, portMAX_DELAY);
    int rc = s.ready ? usb_send_locked(buf, len) : ADB_ERR_IO;
    xSemaphoreGive(s.io_lock);
    return rc;
}

static int usb_recv(adb_io_t *io, void *buf, size_t len, int timeout_ms) {
    xSemaphoreTake(s.io_lock, portMAX_DELAY);
    int rc = usb_recv_locked(buf, len, timeout_ms);
    xSemaphoreGive(s.io_lock);
    return rc;
}

/* ---- device handling ------------------------------------------------------ */

static void utf16_to_ascii(const usb_str_desc_t *d, char *out, size_t size) {
    size_t j = 0;
    if (d) {
        int n = (d->bLength - 2) / 2;
        for (int i = 0; i < n && j < size - 1; i++) {
            uint16_t c = d->wData[i];
            out[j++] = (c >= 0x20 && c < 0x7f) ? (char)c : '?';
        }
    }
    out[j] = 0;
}

static void close_device(void) {
    bool was_ready = s.ready;
    s.ready = false; /* new I/O fails fast */
    if (s.dev) {
        /* Cancel in-flight transfers. Their completion callbacks are delivered
         * through this (client) task, so pump events until the I/O task has
         * seen them and released io_lock. */
        if (s.xin) usb_host_endpoint_halt(s.dev, s.ep_in), usb_host_endpoint_flush(s.dev, s.ep_in);
        if (s.xout) usb_host_endpoint_halt(s.dev, s.ep_out), usb_host_endpoint_flush(s.dev, s.ep_out);
    }
    while (xSemaphoreTake(s.io_lock, pdMS_TO_TICKS(20)) != pdTRUE) usb_host_client_handle_events(s.client, 0);
    for (int i = 0; i < 5; i++) usb_host_client_handle_events(s.client, 0);
    if (s.dev) {
        usb_host_interface_release(s.client, s.dev, s.intf);
        if (s.xin) usb_host_transfer_free(s.xin);
        if (s.xout) usb_host_transfer_free(s.xout);
        s.xin = s.xout = NULL;
        usb_host_device_close(s.client, s.dev);
        s.dev = NULL;
    }
    s.rx_avail = s.rx_off = 0;
    s.product[0] = 0;
    xSemaphoreGive(s.io_lock);
    if (was_ready && s.cb) s.cb(ADB_USB_DETACHED, "", s.cb_arg);
}

static void open_device(uint8_t addr) {
    usb_device_handle_t dev;
    if (usb_host_device_open(s.client, addr, &dev) != ESP_OK) return;

    const usb_config_desc_t *cfg;
    if (usb_host_get_active_config_descriptor(dev, &cfg) != ESP_OK) {
        usb_host_device_close(s.client, dev);
        return;
    }
    int offset = 0;
    const usb_standard_desc_t *d = (const usb_standard_desc_t *)cfg;
    const usb_intf_desc_t *found = NULL;
    while ((d = usb_parse_next_descriptor_of_type(d, cfg->wTotalLength, USB_B_DESCRIPTOR_TYPE_INTERFACE, &offset))) {
        const usb_intf_desc_t *intf = (const usb_intf_desc_t *)d;
        if (intf->bInterfaceClass == ADB_CLASS && intf->bInterfaceSubClass == ADB_SUBCLASS &&
            intf->bInterfaceProtocol == ADB_PROTOCOL && intf->bNumEndpoints == 2) {
            found = intf;
            break;
        }
    }
    if (!found) {
        char product[64] = "";
        usb_device_info_t info;
        if (usb_host_device_info(dev, &info) == ESP_OK) utf16_to_ascii(info.str_desc_product, product, sizeof(product));
        ESP_LOGI(TAG, "device %u (%s) has no ADB interface", addr, product);
        usb_host_device_close(s.client, dev);
        if (s.cb) s.cb(ADB_USB_NO_ADB, product, s.cb_arg);
        return;
    }
    uint8_t ep_in = 0, ep_out = 0;
    int mps_in = 64;
    for (int i = 0; i < 2; i++) {
        int off = 0;
        const usb_ep_desc_t *ep = usb_parse_endpoint_descriptor_by_index(found, i, cfg->wTotalLength, &off);
        if (!ep || USB_EP_DESC_GET_XFERTYPE(ep) != USB_TRANSFER_TYPE_BULK) continue;
        if (USB_EP_DESC_GET_EP_DIR(ep)) {
            ep_in = ep->bEndpointAddress;
            mps_in = USB_EP_DESC_GET_MPS(ep);
        } else {
            ep_out = ep->bEndpointAddress;
        }
    }
    if (!ep_in || !ep_out || usb_host_interface_claim(s.client, dev, found->bInterfaceNumber,
                                                      found->bAlternateSetting) != ESP_OK) {
        ESP_LOGW(TAG, "cannot claim ADB interface");
        usb_host_device_close(s.client, dev);
        return;
    }

    xSemaphoreTake(s.io_lock, portMAX_DELAY);
    s.dev = dev;
    s.intf = found->bInterfaceNumber;
    s.ep_in = ep_in;
    s.ep_out = ep_out;
    s.mps_in = mps_in;
    bool ok = usb_host_transfer_alloc(XFER_SIZE, 0, &s.xin) == ESP_OK &&
              usb_host_transfer_alloc(XFER_SIZE, 0, &s.xout) == ESP_OK;
    if (ok) {
        s.xin->device_handle = dev;
        s.xin->bEndpointAddress = ep_in;
        s.xin->callback = xfer_done;
        s.xin->context = s.sem_in;
        s.xout->device_handle = dev;
        s.xout->bEndpointAddress = ep_out;
        s.xout->callback = xfer_done;
        s.xout->context = s.sem_out;
        /* drain stale completions */
        xSemaphoreTake(s.sem_in, 0);
        xSemaphoreTake(s.sem_out, 0);
        s.rx_avail = s.rx_off = 0;
        usb_device_info_t info;
        if (usb_host_device_info(dev, &info) == ESP_OK) utf16_to_ascii(info.str_desc_product, s.product, sizeof(s.product));
        s.ready = true;
    }
    xSemaphoreGive(s.io_lock);
    if (!ok) {
        ESP_LOGW(TAG, "out of memory for USB transfers");
        close_device();
        return;
    }
    ESP_LOGI(TAG, "ADB interface ready: '%s' (in 0x%02x mps %d, out 0x%02x)", s.product, ep_in, mps_in, ep_out);
    if (s.cb) s.cb(ADB_USB_READY, s.product, s.cb_arg);
}

static void client_event_cb(const usb_host_client_event_msg_t *msg, void *arg) {
    switch (msg->event) {
        case USB_HOST_CLIENT_EVENT_NEW_DEV:
            s.new_addr = msg->new_dev.address;
            s.actions |= ACT_OPEN;
            break;
        case USB_HOST_CLIENT_EVENT_DEV_GONE:
            if (s.dev == msg->dev_gone.dev_hdl) {
                s.ready = false; /* fail fast in the I/O task */
                s.actions |= ACT_CLOSE;
            }
            break;
        default:
            break;
    }
}

static void host_lib_task(void *arg) {
    for (;;) {
        uint32_t flags = 0;
        usb_host_lib_handle_events(portMAX_DELAY, &flags);
        if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) usb_host_device_free_all();
    }
}

static void client_task(void *arg) {
    usb_host_client_config_t cfg = {
        .is_synchronous = false,
        .max_num_event_msg = 5,
        .async = {.client_event_callback = client_event_cb, .callback_arg = NULL},
    };
    ESP_ERROR_CHECK(usb_host_client_register(&cfg, &s.client));
    for (;;) {
        usb_host_client_handle_events(s.client, portMAX_DELAY);
        uint32_t a = s.actions;
        s.actions = 0;
        if (a & ACT_CLOSE) close_device();
        if ((a & ACT_OPEN) && !s.dev) open_device(s.new_addr);
    }
}

esp_err_t adb_usb_start(adb_usb_state_cb_t cb, void *arg) {
    s.cb = cb;
    s.cb_arg = arg;
    s.sem_in = xSemaphoreCreateBinary();
    s.sem_out = xSemaphoreCreateBinary();
    s.io_lock = xSemaphoreCreateMutex();
    s.io.send = usb_send;
    s.io.recv = usb_recv;
    s.io.ctx = NULL;
    usb_host_config_t host_cfg = {.skip_phy_setup = false, .intr_flags = ESP_INTR_FLAG_LEVEL1};
    esp_err_t err = usb_host_install(&host_cfg);
    if (err != ESP_OK) return err;
    xTaskCreate(host_lib_task, "usb_host", 4096, NULL, 6, NULL);
    xTaskCreate(client_task, "usb_adb", 4096, NULL, 5, NULL);
    return ESP_OK;
}

bool adb_usb_ready(void) { return s.ready; }
adb_io_t *adb_usb_io(void) { return &s.io; }
const char *adb_usb_product(void) { return s.product; }
void adb_usb_reset_rx(void) { s.rx_avail = s.rx_off = 0; }

#endif /* SOC_USB_OTG_SUPPORTED */
