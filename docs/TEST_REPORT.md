# Test report – ESP32-C3 (Wi-Fi mode)

**Hardware:** Seeed Studio XIAO ESP32-C3 (ESP32-C3 rev 0.4, 4 MB flash), external antenna attached.
**Phone:** Xiaomi 15T Pro, HyperOS 3.0, Android 17.
**Shizuku:** 13.6.0 with the HyperOS autostart patches (Wi-Fi allowlist, ShizuKey detection, wireless debugging switched off again after the start).
**Firmware:** this repository, built with ESP-IDF 5.5.6 for `esp32c3` (`release/shizukey-esp32c3.bin`).

| Test | Result |
|---|---|
| Build for `esp32c3` | OK – app 0xFA100 bytes, 33 % of the partition free |
| Flash single image at 0x0 | OK – hash verified |
| Access point `ShizuKey-XXXX` (WPA2/WPA3) | visible on the phone, channel 6 |
| DHCP without gateway (`no_gateway`, default) | phone gets 192.168.4.2/24, **no default route**, mobile data stays the internet connection |
| First connection | Android 17 asks once “Allow wireless debugging on this network?” → *always allow* |
| Emergency start | Shizuku stopped while connected to the ShizuKey Wi-Fi → started again after **2 s** by the Shizuku app itself |

Notes

- The XIAO ESP32-C3 needs its external antenna – without it the signal is very weak.
- Settings can also be written without the web UI by flashing an NVS image to 0x9000
  (namespace `cfg`: `ap_pass`, `ap_pass_set=1`, `no_gw=1`, `lang`). The default password
  `shizukey` is refused by the firmware on purpose.
- The ESP's own ADB start (pairing the key) was not needed in this setup: with the Shizuku
  autostart patches the phone starts Shizuku itself as soon as it is connected to the key's Wi-Fi.
- ESP32-S3-USB-OTG: the board needs firmware support for its USB host power path
  (USB_SEL GPIO18, BOOST_EN GPIO13 or DEV_VBUS_EN GPIO12, LIMIT_EN GPIO17). This is now a board option
  (`sdkconfig.defaults.s3_usb_otg`) – it builds, but has **not been tested on real hardware**.

## Not tested on real hardware

- The ESP's own ADB start (USB and wireless debugging, pairing).
- All ESP32-S3 boards / USB mode, the ESP32-S3-USB-OTG board option.
- ESP32-C6 and classic ESP32.
