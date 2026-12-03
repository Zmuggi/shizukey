# Changelog

## Unreleased
- Release image for ESP32-C3 (`release/shizukey-esp32c3.bin`), tested with Seeed XIAO ESP32-C3.
- README: ESP32-S3-USB-OTG needs GPIO setup for the USB host power path (was: "works without wiring").
- New board option **ESP32-S3-USB-OTG** (Kconfig *Board*, `sdkconfig.defaults.s3_usb_otg`): switches the USB-A host
  port on at start-up (USB_SEL, DEV_VBUS_EN or BOOST_EN, LIMIT_EN), green LED on GPIO15. **Untested on real hardware.**
- Build workflow: also builds `esp32c3` and `esp32s3-usb-otg`. ESP-IDF pinned to v5.5.6 (v5.5.0 lacks
  `mbedtls_ssl_export_keying_material`), no fail-fast, BoringSSL host build fixed for GCC 15.
- Fix: a plain GPIO status LED that is *not* active-low (`SK_LED_ACTIVE_LOW` off) did not compile.
- README status: what has and has not been tested on real hardware.
- Test report: emergency start with a Shizuku build that detects the ShizuKey Wi-Fi.
- Hardware guide for makers (`docs/HARDWARE.md`, German `docs/HARDWARE.de.md`) with wiring diagrams:
  board list, USB mode (ESP32-S3 only), Wi-Fi mode power options, ESP32-S3-USB-OTG pins, phone requirements.
