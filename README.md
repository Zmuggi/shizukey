# ShizuKey

**A tiny ESP32 dongle that starts [Shizuku](https://shizuku.rikka.app) on your Android phone – plug it in, done.**

*Deutsche Anleitung: [README.de.md](README.de.md)*

Shizuku needs ADB to start, and after every reboot someone has to start it again. On
non-rooted phones that usually means wireless debugging, which only works while the
phone is in a Wi-Fi network – annoying on the road, and it may stop working entirely if
Google ever blocks ADB over localhost. ShizuKey is an external ADB host on an ESP32:

| | **ESP32-S3** (USB + Wi-Fi) | **ESP32-C6** (Wi-Fi) |
|---|---|---|
| Talks to the phone via | **USB** (ESP32 is the USB host) and wireless debugging | wireless debugging |
| Needs Wi-Fi on the phone | no (USB) | its own ShizuKey Wi-Fi, no internet needed |
| One-time setup on the phone | "Allow USB debugging" → *Always allow* | pair once with a 6-digit code |
| Power | power bank (the S3 also charges the phone) | from the phone's USB-C port |
| Works without ADB-over-localhost | yes | yes |

After the one-time setup ShizuKey runs on its own: it notices the phone (USB plug-in, or
the phone joining the ShizuKey Wi-Fi), connects over ADB, checks whether
`shizuku_server` is running and starts it if not. An optional watchdog re-checks
periodically.

> ⚠️ **Status:** The ADB implementation (USB-style RSA auth, TLS 1.3 wireless
> debugging, SPAKE2 pairing) is tested against a fake adbd built on BoringSSL – the
> library Android's adbd uses – on the host and inside QEMU for Xtensa (S3) and
> RISC-V (C3/C6). Tested on real hardware so far: **Seeed XIAO ESP32-C3 as Wi-Fi
> access point** with a Xiaomi 15T Pro (Shizuku started by a Shizuku build with ShizuKey detection,
> see [docs/TEST_REPORT.md](docs/TEST_REPORT.md)). **Not yet tested on real hardware:** the ESP's own ADB start
> (USB and wireless debugging), all ESP32-S3 boards (USB mode) and the ESP32-S3-USB-OTG board option.
> Reports welcome!

---

## How it works

- **ADB client in C** (`components/adb`): RSA-2048 key in NVS, Android public-key
  format, `AUTH` token signing, `STLS` upgrade to TLS 1.3 (mbedTLS), wireless-debugging
  pairing (SPAKE2 compatible with BoringSSL, HKDF, AES-128-GCM), shell services.
- **USB host** (S3 only): finds the phone's ADB interface (class `ff/42/01`) and uses
  its bulk endpoints – exactly what a PC does with `adb shell`.
- **Wi-Fi**: ShizuKey opens its own access point (no gateway, so the phone keeps using
  mobile data) and finds the phone's `_adb-tls-connect` service via mDNS. Optionally it
  also joins your home Wi-Fi and finds the phone there.
- **Start command**: the same one Shizuku uses internally,
  `<nativeLibraryDir>/libshizuku.so --apk=<apk>`, with a fallback to `start.sh` for
  older Shizuku versions. Package name and command are configurable (forks).
- **Web UI** at `http://192.168.4.1` (only reachable from inside the ShizuKey Wi-Fi):
  status, pairing, settings, log. German / English.

## Hardware

**Wiring diagrams, board list and power options for makers: [docs/HARDWARE.md](docs/HARDWARE.md)** (German: [docs/HARDWARE.de.md](docs/HARDWARE.de.md)).

### ESP32-S3 (USB + Wi-Fi) – "plug in and forget"

Any ESP32-S3 board with ≥4 MB flash (e.g. ESP32-S3-DevKitC-1). The phone is the USB
*device*, so the ESP must supply 5 V to it. The DevKit's native USB-C port does not
output 5 V, so wire a USB-A socket (breakout board) to the native USB pins:

```
 Power bank ──USB-C──▶ DevKit "UART"/"COM" port  (power + serial console)

 DevKit pin        USB-A socket (breakout)
 ──────────        ───────────────────────
 5V        ──────▶ VBUS
 GPIO19    ──────▶ D-
 GPIO20    ──────▶ D+
 GND       ──────▶ GND

 USB-A socket ──normal USB-A→USB-C cable──▶ phone
```

The standard A→C cable contains the resistor that tells the phone "you are connected
to a host". Boards with a real USB-A host port and VBUS switch (e.g. ESP32-S3-USB-OTG)
need board-specific GPIO setup for the host power path (USB_SEL GPIO18, BOOST_EN GPIO13 or
DEV_VBUS_EN GPIO12, LIMIT_EN GPIO17). For the ESP32-S3-USB-OTG this is built in as board option
(`sdkconfig.defaults.s3_usb_otg`, release `shizukey-esp32s3-usb-otg.bin`) – **not yet tested on real
hardware**, see [docs/HARDWARE.md](docs/HARDWARE.md).

### ESP32-C6 (Wi-Fi) – powered by the phone

Any ESP32-C6 board (DevKitC-1, SuperMini, …). Connect it to the phone with a USB-C
cable; the phone powers it. Boards without CC resistors on their USB-C port (some
SuperMinis) need an OTG adapter (USB-C plug → USB-A socket) plus an A→C cable.
An ESP32-C3 or classic ESP32 works the same way (Wi-Fi only).

### ESP32-C3 (Wi-Fi) – tested

Tested with a **Seeed Studio XIAO ESP32-C3** (attach the external antenna!) and a Xiaomi 15T Pro
(HyperOS 3, Android 17): emergency start of Shizuku in 2 s, see [docs/TEST_REPORT.md](docs/TEST_REPORT.md).
Release image: `release/shizukey-esp32c3.bin`.

## Flashing

**Without a toolchain:** download the `.bin` for your chip from the release and flash it
with [ESP Web Flasher / esptool-js](https://espressif.github.io/esptool-js/) at
address **0x0**.

**From source** (ESP-IDF ≥ 5.4, tested with 5.5):

```sh
idf.py set-target esp32s3        # or esp32c6 / esp32c3
idf.py build flash monitor
```

LED and button pins can be changed with `idf.py menuconfig` → *ShizuKey*.

## Setup (once)

1. **Phone:** enable *Developer options* → *USB debugging*.
   - **Xiaomi / HyperOS / MIUI:** also enable *USB debugging (Security settings)*.
   - **Android 11+:** enable *Disable adb authorization timeout*. Otherwise Android
     revokes ShizuKey's key after 7 days without a connection – e.g. during a holiday.
2. Join the Wi-Fi **ShizuKey-XXXX** (password `shizukey`) and open
   `http://192.168.4.1`. Choose your own Wi-Fi password – nothing else works before
   that. ShizuKey restarts; reconnect with the new password. If the phone says
   *No internet*: **stay connected / don't ask again**.
3. **USB (S3):** plug the phone in. Confirm *Allow USB debugging?* and tick **Always
   allow from this computer**.
4. **Wi-Fi (S3 or C6):** in the ShizuKey web UI, open *Pair with the phone*. On the
   phone go to *Wireless debugging* → *Pair device with pairing code*, keep the dialog
   open (split screen) and enter the code. When Android asks whether to allow wireless
   debugging on this network: **Always allow on this network**.

That's it. From now on ShizuKey starts Shizuku whenever it sees the phone.

### Wi-Fi mode: who switches wireless debugging on after a reboot?

Android switches wireless debugging off on every reboot. For the Wi-Fi path something
on the phone has to turn it back on (`settings put global adb_wifi_enabled 1`), for
example:
- Shizuku's own *start on boot* (Android 13+, with `WRITE_SECURE_SETTINGS` granted),
  or a fork such as Shizuku Next,
- the Shizuku patches from *shizuku-hyperos-autostart* (tested on HyperOS 3 / Android 17): Shizuku starts
  itself as soon as the phone is in a remembered Wi-Fi or in the ShizuKey Wi-Fi, never switches wireless
  debugging on in other networks and switches it off again after the start,
- an automation app (MacroDroid / Tasker / Automate: system setting, *global*,
  `adb_wifi_enabled` = `1`),
- your own app.

The **USB path needs none of this** – USB debugging stays enabled across reboots.

## Settings

| Setting | Meaning |
|---|---|
| Package name | `moe.shizuku.privileged.api` or your fork's package |
| Custom start command | runs instead of the built-in starter (`adb shell` syntax) |
| ADB over USB / Wi-Fi | which paths to use (USB is tried first) |
| Watchdog + interval | re-check periodically and restart Shizuku if it died |
| Sleep after start | deep sleep after success – for phone-powered boards: the phone's reboot cuts power and wakes ShizuKey again |
| adb TCP port after USB start | runs `adb tcpip <port>` once per boot, so apps can restart Shizuku themselves |
| Home Wi-Fi | ShizuKey also joins this network and finds the phone there |
| No gateway | DHCP offers no gateway/DNS, so the phone keeps mobile internet |

Hold the **BOOT button for 5 s** to reset all settings (the key and pairing are kept).

## LED

| LED | Meaning |
|---|---|
| white, slow | setup needed (default password) |
| blue flash every 2 s | waiting for the phone |
| yellow, fast | connecting / starting Shizuku |
| magenta double flash | confirm on the phone / phone still booting |
| green | Shizuku is running |
| orange | not paired (Wi-Fi) |
| red double flash | error – see web UI log |

## Security notes

- ShizuKey holds an ADB key the phone trusts: whoever controls ShizuKey can run
  `adb shell` commands on your phone. Keep it with you, use a strong Wi-Fi password.
- The web UI is only served to devices inside the ShizuKey Wi-Fi (not on the home
  network) and is locked until the default password is changed.
- *Delete key & pairing* (web UI → Advanced) creates a new key; also revoke the old one
  on the phone (*Revoke USB debugging authorizations*, *Wireless debugging* → paired
  devices).

## Troubleshooting

- **Nothing happens over USB:** is USB debugging on? The log says
  *"USB debugging is off"* when the phone shows up without an ADB interface. Check the
  wiring: the phone must see 5 V on VBUS.
- **"Wireless debugging is not active":** the phone is in the ShizuKey Wi-Fi but
  wireless debugging is off – see *who switches wireless debugging on*.
- **"refused the connection – pair first":** pairing missing or revoked; pair again.
- **Shizuku does not start:** check the package name; open the log – the last line of
  the starter's output is shown.

## Development

```
components/adb/     ADB client (portable C, mbedTLS) + USB host transport
main/               app: Wi-Fi, mDNS, web UI, starter state machine, LED
host_test/          tests: SPAKE2 vs BoringSSL, client vs fake adbd (BoringSSL),
                    public-key format vs python adb-shell, QEMU test app
```

```sh
# host tests (needs a BoringSSL build and pip install adb-shell cryptography)
BORINGSSL=~/boringssl host_test/run_tests.sh
```

`host_test/qemu_app` runs the same client test on the real ESP-IDF build inside
QEMU (`esp32s3` / `esp32c3`), connected to `fake_adbd` on the host via `open_eth`.

## Related projects & thanks

| What | Where |
|---|---|
| 📖 Guide (HyperOS, Shizuku, mobile data) | [XDA thread](https://xdaforums.com/t/guide-xiaomi-15t-pro-hyperos-3-android-17-shizuku-that-survives-reboots-no-more-5g-but-no-internet-and-a-few-more-fixes-no-root.4811338/) |
| 🔧 Shizuku that starts itself in remembered Wi-Fi and in the ShizuKey Wi-Fi | [shizuku-hyperos-autostart](https://github.com/Zmuggi/shizuku-hyperos-autostart) |
| 🤖 MacroDroid macros (Shizuku watchdog, Wi-Fi, mobile data …) | [macrodroid-hyperos](https://github.com/Zmuggi/macrodroid-hyperos) · Reddit (link follows) |

Thanks to **RikkaW** and all contributors for [Shizuku](https://github.com/RikkaApps/Shizuku) and to **Espressif**
for [ESP-IDF](https://github.com/espressif/esp-idf).

## Credits & licences

- ShizuKey: MIT licence (see [LICENSE](LICENSE)).
- Field/group arithmetic in `ed25519_min.c` is derived from **TweetNaCl** (public
  domain).
- SPAKE2 is wire-compatible with **BoringSSL**'s `spake25519.cc`; the M/N point
  constants are taken from there (Apache-2.0).
- Protocol details from **AOSP adb** (Apache-2.0) and **Shizuku** by RikkaApps
  (Apache-2.0).

ShizuKey is not affiliated with Shizuku / RikkaApps or Google.
