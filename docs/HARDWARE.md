# Hardware guide for makers

Which board, what to solder, how to power it – for both ShizuKey modes. *(Deutsch: [HARDWARE.de.md](HARDWARE.de.md))*

## The two modes at a glance

| | **USB mode** | **Wi-Fi mode** |
|---|---|---|
| How | the ESP is the USB **host**, the phone is plugged in like into a PC | the ESP opens its own Wi-Fi, the phone connects |
| Works with | **ESP32-S3 only** (USB OTG in the chip; S2 in theory) – ⚠️ not yet tested on real hardware | **any ESP32 with Wi-Fi**: C3, C6, S3, classic ESP32 |
| Phone needs | USB debugging on (stays on after reboot) | Android 11+ with wireless debugging; after a reboot something has to switch it on (Shizuku autostart, automation app) |
| After a reboot on the road | plug in – done, no Wi-Fi needed | switch Wi-Fi on, power the ESP |
| Soldering | DevKit: 4 wires to a USB-A socket · OTG board: none | none (optional battery) |

**Why not C3/C6 for USB?** For ADB over USB the ESP has to play the PC's role (USB host). C3 and C6 only have a
fixed USB Serial/JTAG controller that is always a *device* – there is no USB host. The firmware disables USB on
these chips.

## Which boards work?

| Board | Mode | Soldering / extras | Status LED (menuconfig) | Button |
|---|---|---|---|---|
| **ESP32-S3-DevKitC-1** ⚠️ untested | USB + Wi-Fi | USB-A socket to 5V, GND, GPIO19, GPIO20 (see below) | WS2812, GPIO48 (v1.0) / GPIO38 (v1.1) | BOOT = GPIO0 |
| **ESP32-S3-USB-OTG** (Espressif) ⚠️ untested | USB + Wi-Fi + battery | none – real USB-A host port; dedicated board option in the firmware (see below) | plain LEDs GPIO15 (green) / GPIO16 (yellow) | OK = GPIO0 |
| Small S3 boards (SuperMini, S3-Zero, XIAO S3) ⚠️ untested | Wi-Fi; USB only if GPIO19/20 are on a pin or pad | like the DevKit, otherwise Wi-Fi only | see the vendor's pinout | BOOT = GPIO0 |
| **Seeed XIAO ESP32-C3** ✅ tested | Wi-Fi | attach the antenna! optional LiPo on BAT+/BAT− | no user LED → "None" or an LED with resistor on a free GPIO | BOOT = GPIO9 |
| ESP32-C3 SuperMini | Wi-Fi | – | plain LED GPIO8, active low | BOOT = GPIO9 |
| ESP32-C6-DevKitC-1, C6 SuperMini | Wi-Fi | – | WS2812, GPIO8 | BOOT = GPIO9 |
| Seeed XIAO ESP32-C6 | Wi-Fi | optional LiPo on BAT+/BAT− | see the vendor's pinout | BOOT = GPIO9 |
| Classic ESP32 (DevKit V1 …) | Wi-Fi | – (flashed via the USB-serial chip) | usually GPIO2 | BOOT = GPIO0 |

**Not suitable:** ESP32-H2 (no Wi-Fi), ESP32-P4 (no Wi-Fi in the chip), ESP8266.
**Untested:** ESP32-S2, ESP32-C5.

Ready-made images: `release/shizukey-esp32s3.bin`, `…-esp32s3-usb-otg.bin`, `…-esp32c6.bin`, `…-esp32c3.bin`.
Other pins: `idf.py menuconfig` → *ShizuKey* (LED type, LED pin, button pin), then build yourself.

## USB mode with ESP32-S3-DevKitC-1 (4 wires)

![DevKitC-1 with USB-A socket](img/en/s3_devkitc_usb_a.svg)

> ⚠️ USB mode has **not yet been tested on real hardware** (emulator only). Reports welcome!

You need: S3-DevKitC-1, a **USB-A female breakout board**, 4 wires, a normal **USB-A→USB-C cable** and a power bank.

| DevKit pin | USB-A socket | Wire colour (USB standard) |
|---|---|---|
| 5V | VBUS | red |
| GPIO19 | D− | white |
| GPIO20 | D+ | green |
| GND | GND | black |

- Power goes into the **"UART"** port (power bank). Leave the **"USB"** port free – it does not output 5 V and
  identifies as a device, so a USB-C cable from there straight to the phone does not work.
- **No C→C cable** to the phone: the A→C cable contains the resistor that tells the phone "you are connected to a host".
- The phone may draw a little charging current over VBUS – the power bank has to supply it (about 0.5 A is enough).
- Connect only **one** power source at a time.

## USB mode with ESP32-S3-USB-OTG (no soldering, with battery)

![ESP32-S3-USB-OTG](img/en/s3_usb_otg_board.svg)

Espressif's board has a real **USB-A host port**, a USB-A plug for charging and a battery connector. To power and
connect the host port the firmware sets these pins at start-up with the board option **"ESP32-S3-USB-OTG"**:

| GPIO | Signal | Value | Meaning |
|---|---|---|---|
| 18 | USB_SEL | 1 | route the USB data lines to the host port |
| 12 | DEV_VBUS_EN | 1 | 5 V for the host port from the USB-A plug (charger/power bank) |
| 13 | BOOST_EN | 1 | **or** 5 V from the battery (boost converter) |
| 17 | LIMIT_EN | 1 | enable the host port's current limit (about 500 mA) |

> ⚠️ **Not yet tested on real hardware.** The pins are taken from Espressif's board documentation.

- **Ready-made image:** `release/shizukey-esp32s3-usb-otg.bin` (host port powered from the battery).
- **Build yourself:** `idf.py -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.s3_usb_otg" set-target esp32s3 build`
  – or `idf.py menuconfig` → *ShizuKey* → *Board* = *ESP32-S3-USB-OTG*.
- **No battery fitted:** choose *5 V for the USB-A host port* = *USB_DEV plug* (power from the charger/power bank on the USB_DEV plug).
- **Flashing:** plug USB_DEV into the PC, hold BOOT, press RESET. At reset the host port is off and USB is routed to the
  plug, so flashing works like on any S3.
- **LED:** green on GPIO15. **Button:** OK = GPIO0 (hold 5 s = reset settings).

## Wi-Fi mode (C3, C6, S3, ESP32) – power

![Power options in Wi-Fi mode](img/en/wlan_strom.svg)

- **A – powered by the phone:** USB-C→USB-C cable from the phone to the board. Only works if the board has CC
  resistors on its USB-C port (most DevKits and XIAO do, some SuperMinis don't).
- **B – board without CC resistors:** OTG adapter (USB-C plug → USB-A socket) on the phone, then an A→C cable.
- **C – own battery:** on Seeed XIAO boards solder a 3.7 V LiPo **with protection circuit** to the **BAT+ / BAT−**
  pads on the back (mind the polarity!). It charges via USB-C.
- Always possible: power bank or car charger.

One-time setup: join the Wi-Fi *ShizuKey-XXXX* (password `shizukey`), open `http://192.168.4.1`, set your own
Wi-Fi password and **keep "no gateway" enabled** (the phone keeps using mobile data for the internet). Then allow
wireless debugging on this network on the phone with *"Always allow"*.

## Which phones?

| Requirement | USB mode | Wi-Fi mode |
|---|---|---|
| Android version | Android 7+ (Shizuku) | Android 11+ (wireless debugging) |
| Once | confirm "Allow USB debugging – always from this device" | save the ShizuKey Wi-Fi, "always allow" debugging there |
| After a reboot | nothing | something has to switch wireless debugging on: Shizuku autostart (Android 13+, `WRITE_SECURE_SETTINGS`), a Shizuku build with ShizuKey detection, or an automation app |
| Xiaomi/HyperOS | also "USB debugging (Security settings)" | allow Shizuku in "Background autostart" |

**Tested on real hardware:** only Seeed XIAO ESP32-C3 in Wi-Fi mode + Xiaomi 15T Pro (HyperOS 3, Android 17) –
emergency start of Shizuku in 2 s, started by a Shizuku build with ShizuKey detection (see [TEST_REPORT.md](TEST_REPORT.md)).
**Not yet tested:** all ESP32-S3 boards and USB mode, the OTG board option, ESP32-C6 and classic ESP32 on real hardware,
the ESP's own ADB start. Reports for other boards and phones are welcome.

## Shopping list (examples)

| Goal | Parts |
|---|---|
| Wi-Fi, small, with battery | Seeed XIAO ESP32-C3 or -C6 + the included antenna + LiPo 3.7 V, 100–400 mAh |
| Wi-Fi, cheap | ESP32-C3 or C6 SuperMini + USB-C cable |
| USB, you can solder | ESP32-S3-DevKitC-1 + USB-A breakout + 4 wires + A→C cable + power bank |
| USB, no soldering, battery | ESP32-S3-USB-OTG + Li-ion battery (board option built in, ⚠️ untested) |
