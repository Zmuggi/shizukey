# ShizuKey

**Ein kleiner ESP32-Stick, der [Shizuku](https://shizuku.rikka.app) auf deinem Android-Handy startet – anstecken, fertig.**

*English: [README.md](README.md)*

Shizuku braucht ADB zum Starten, und nach jedem Neustart muss es jemand wieder starten.
Ohne Root heißt das meist kabelloses Debugging, und das geht nur, solange das Handy in
einem WLAN ist. Unterwegs nervt das, und falls Google irgendwann ADB über localhost
sperrt, geht es gar nicht mehr. ShizuKey ist ein externer ADB-Host auf einem ESP32:

| | **ESP32-S3** (USB + WLAN) | **ESP32-C6** (WLAN) |
|---|---|---|
| Verbindung zum Handy | **USB** (ESP32 ist USB-Host) und kabelloses Debugging | kabelloses Debugging |
| WLAN am Handy nötig | nein (USB) | das eigene ShizuKey-WLAN, ohne Internet |
| Einmalig am Handy | „USB-Debugging zulassen“ → *Immer zulassen* | einmal mit 6-stelligem Code koppeln |
| Strom | Powerbank (der S3 lädt das Handy mit) | vom USB-C-Port des Handys |
| Funktioniert ohne ADB über localhost | ja | ja |

Nach der einmaligen Einrichtung läuft alles von selbst: ShizuKey bemerkt das Handy
(USB eingesteckt bzw. Handy im ShizuKey-WLAN), verbindet sich per ADB, prüft, ob
`shizuku_server` läuft, und startet ihn sonst. Ein optionaler Watchdog prüft regelmäßig
nach.

> ⚠️ **Stand:** Die ADB-Implementierung (RSA-Autorisierung wie bei USB, TLS 1.3 für
> kabelloses Debugging, SPAKE2-Kopplung) ist gegen ein nachgebautes adbd auf Basis von
> BoringSSL getestet, also der Bibliothek, die auch Androids adbd verwendet. Getestet
> wurde auf dem PC und im Emulator (QEMU) für Xtensa (S3) und RISC-V (C3/C6). Mit echter
> Hardware getestet ist bisher: **Seeed XIAO ESP32-C3 als WLAN-Zugangspunkt** mit einem Xiaomi 15T Pro (Shizuku
> startet über einen Shizuku-Build mit ShizuKey-Erkennung, siehe [docs/TEST_REPORT.md](docs/TEST_REPORT.md)).
> **Noch nicht mit echter Hardware getestet:** der ADB-Start durch den ESP selbst (USB und kabelloses Debugging),
> alle ESP32-S3-Boards (USB-Weg) und die Board-Option für das ESP32-S3-USB-OTG. Rückmeldungen willkommen!

---

## Hardware

**Schaltbilder, Board-Liste und Stromversorgung für Bastler: [docs/HARDWARE.de.md](docs/HARDWARE.de.md)**.

### ESP32-S3 (USB + WLAN) – „anstecken und vergessen“

Jedes ESP32-S3-Board mit mindestens 4 MB Flash (z. B. ESP32-S3-DevKitC-1). Das Handy
ist das USB-*Gerät*, also muss der ESP es mit 5 V versorgen. Der native USB-C-Port des
DevKits gibt keine 5 V aus. Deshalb kommt eine USB-A-Buchse (Breakout) an die nativen
USB-Pins:

```
 Powerbank ──USB-C──▶ DevKit-Port "UART"/"COM"  (Strom + serielle Konsole)

 DevKit-Pin        USB-A-Buchse (Breakout)
 ──────────        ───────────────────────
 5V        ──────▶ VBUS
 GPIO19    ──────▶ D-
 GPIO20    ──────▶ D+
 GND       ──────▶ GND

 USB-A-Buchse ──normales USB-A→USB-C-Kabel──▶ Handy
```

Das normale A→C-Kabel enthält den Widerstand, der dem Handy „du hängst an einem Host“
signalisiert. Boards mit echter USB-A-Host-Buchse und VBUS-Schalter (z. B.
ESP32-S3-USB-OTG) brauchen eine board-spezifische GPIO-Einstellung für die Host-Stromversorgung
(USB_SEL GPIO18, BOOST_EN GPIO13 oder DEV_VBUS_EN GPIO12, LIMIT_EN GPIO17). Für das ESP32-S3-USB-OTG ist
das als Board-Option eingebaut (`sdkconfig.defaults.s3_usb_otg`, Release-Datei `shizukey-esp32s3-usb-otg.bin`) –
**noch nicht mit echter Hardware getestet**, siehe [docs/HARDWARE.de.md](docs/HARDWARE.de.md).

> Von den zwei USB-Buchsen am S3-DevKit ist nur die mit „USB“ beschriftete der native
> Port (Host-fähig). Die andere ist ein USB-UART-Wandler zum Flashen.

### ESP32-C6 (WLAN) – Strom vom Handy

Jedes ESP32-C6-Board (DevKitC-1, SuperMini, …). Mit einem USB-C-Kabel ans Handy
anschließen, das Handy versorgt ihn. Boards ohne CC-Widerstände am USB-C-Port (manche
SuperMinis) brauchen einen OTG-Adapter (USB-C-Stecker → USB-A-Buchse) plus A→C-Kabel.
ESP32-C3 oder klassischer ESP32 funktionieren genauso (nur WLAN).

### ESP32-C3 (WLAN) – getestet

Getestet mit **Seeed Studio XIAO ESP32-C3** (externe Antenne aufstecken!) und Xiaomi 15T Pro
(HyperOS 3, Android 17): Notstart von Shizuku in 2 s, siehe [docs/TEST_REPORT.md](docs/TEST_REPORT.md).
Release-Datei: `release/shizukey-esp32c3.bin`.

## Flashen

**Ohne Toolchain:** Die `.bin` für deinen Chip aus dem Release laden und mit dem
[ESP Web Flasher (esptool-js)](https://espressif.github.io/esptool-js/) an Adresse
**0x0** flashen.

**Aus dem Quellcode** (ESP-IDF ≥ 5.4, getestet mit 5.5):

```sh
idf.py set-target esp32s3        # oder esp32c6 / esp32c3
idf.py build flash monitor
```

LED- und Taster-Pins lassen sich mit `idf.py menuconfig` → *ShizuKey* ändern.

## Einrichtung (einmalig)

1. **Handy:** *Entwickleroptionen* → *USB-Debugging* einschalten.
   - **Xiaomi / HyperOS / MIUI:** zusätzlich *USB-Debugging (Sicherheitseinstellungen)*.
   - **Ab Android 11:** *ADB-Autorisierungs-Timeout deaktivieren* einschalten. Sonst
     kann Android den Schlüssel von ShizuKey nach 7 Tagen ohne Verbindung entfernen,
     zum Beispiel im Urlaub.
2. Mit dem WLAN **ShizuKey-XXXX** verbinden (Passwort `shizukey`) und
   `http://192.168.4.1` öffnen. Ein eigenes WLAN-Passwort festlegen; vorher geht nichts
   anderes. ShizuKey startet neu, dann mit dem neuen Passwort verbinden. Meldet das
   Handy *Kein Internet*: **verbunden bleiben / nicht mehr fragen**.
3. **USB (S3):** Handy anstecken. *USB-Debugging zulassen?* bestätigen und **Von diesem
   Computer immer zulassen** anhaken.
4. **WLAN (S3 oder C6):** In der ShizuKey-Weboberfläche *Mit dem Handy koppeln* öffnen.
   Am Handy *Kabelloses Debugging* → *Gerät über einen Kopplungscode koppeln* wählen,
   den Dialog offen lassen (Split-Screen) und den Code eingeben. Wenn Android fragt, ob
   kabelloses Debugging in diesem Netz erlaubt werden soll: **In diesem Netzwerk immer
   zulassen**.

Fertig. Ab jetzt startet ShizuKey Shizuku, sobald es das Handy sieht.

### WLAN-Modus: Wer schaltet kabelloses Debugging nach dem Neustart ein?

Android schaltet kabelloses Debugging bei jedem Neustart aus. Für den WLAN-Weg muss
etwas auf dem Handy es wieder einschalten (`settings put global adb_wifi_enabled 1`),
zum Beispiel:
- Shizukus eigenes *Beim Booten starten* (ab Android 13, mit `WRITE_SECURE_SETTINGS`),
  oder ein Fork wie Shizuku Next,
- die Shizuku-Patches aus *shizuku-hyperos-autostart* (getestet mit HyperOS 3 / Android 17): Shizuku startet
  sich selbst, sobald das Handy in einem gemerkten WLAN oder im ShizuKey-WLAN ist, schaltet kabelloses
  Debugging in anderen Netzen nie ein und nach dem Start wieder aus,
- eine Automations-App (MacroDroid / Tasker / Automate: Systemeinstellung, *global*,
  `adb_wifi_enabled` = `1`),
- deine eigene App.

**Der USB-Weg braucht das alles nicht**, denn USB-Debugging bleibt über Neustarts an.

### Zuhause und unterwegs

- **Unterwegs:** Das ShizuKey-WLAN ist das einzige bekannte Netz, also verbindet sich
  das Handy automatisch.
- **Zuhause:** Das Handy bleibt im Heim-WLAN. Trag dein Heim-WLAN in den Einstellungen
  ein, dann verbindet sich ShizuKey zusätzlich damit und findet das Handy dort.
- Das ShizuKey-WLAN **nicht** genauso nennen wie dein Heim-WLAN: Android würde zuhause
  zum näheren ESP wechseln und hätte kein Internet mehr.

## Einstellungen

| Einstellung | Bedeutung |
|---|---|
| Paketname | `moe.shizuku.privileged.api` oder der Paketname deines Forks |
| Eigener Startbefehl | ersetzt den eingebauten Starter (`adb shell`-Syntax) |
| ADB über USB / WLAN | welche Wege genutzt werden (USB wird zuerst versucht) |
| Watchdog + Intervall | regelmäßig prüfen und Shizuku bei Bedarf neu starten |
| Nach Start schlafen | Tiefschlaf nach Erfolg. Für Boards, die vom Handy versorgt werden: Beim Neustart des Handys fällt der Strom weg und ShizuKey wacht wieder auf |
| adb-TCP-Port nach USB-Start | führt einmal pro Boot `adb tcpip <port>` aus, damit Apps Shizuku selbst neu starten können |
| Heim-WLAN | ShizuKey verbindet sich zusätzlich damit und findet das Handy dort |
| Kein Gateway | DHCP bietet kein Gateway/DNS an, das Handy bleibt im mobilen Internet |

**BOOT-Taste 5 s halten** setzt alle Einstellungen zurück (Schlüssel und Kopplung
bleiben erhalten).

## LED

| LED | Bedeutung |
|---|---|
| weiß, langsam | Einrichtung nötig (Standardpasswort) |
| blauer Blitz alle 2 s | wartet auf das Handy |
| gelb, schnell | verbindet / startet Shizuku |
| magenta Doppelblitz | am Handy bestätigen / Handy startet noch |
| grün | Shizuku läuft |
| orange | nicht gekoppelt (WLAN) |
| roter Doppelblitz | Fehler – siehe Protokoll in der Weboberfläche |

## Sicherheit

- ShizuKey hat einen ADB-Schlüssel, dem das Handy vertraut. Wer ShizuKey kontrolliert,
  kann `adb shell`-Befehle auf dem Handy ausführen. Also gut aufbewahren und ein
  starkes WLAN-Passwort verwenden.
- Die Weboberfläche ist nur im ShizuKey-WLAN erreichbar (nicht im Heimnetz) und bleibt
  gesperrt, bis das Standardpasswort geändert ist.
- *Schlüssel & Kopplung löschen* (Weboberfläche → Erweitert) erzeugt einen neuen
  Schlüssel. Den alten am Handy ebenfalls entfernen: *USB-Debugging-Autorisierungen
  aufheben* und unter *Kabelloses Debugging* die gekoppelten Geräte.

## Fehlersuche

- **Über USB passiert nichts:** Ist USB-Debugging an? Das Protokoll meldet
  *„USB debugging is off“*, wenn das Handy ohne ADB-Schnittstelle erscheint. Außerdem
  die Verdrahtung prüfen: Das Handy muss 5 V auf VBUS sehen.
- **„Wireless debugging is not active“:** Das Handy ist im ShizuKey-WLAN, aber
  kabelloses Debugging ist aus. Siehe oben, wer es nach dem Neustart einschaltet.
- **„refused the connection – pair first“:** Die Kopplung fehlt oder wurde entfernt.
  Neu koppeln.
- **Shizuku startet nicht:** Paketnamen prüfen. Im Protokoll steht die letzte Zeile
  der Starter-Ausgabe.

## Verwandte Projekte und Dank

| Was | Wo |
|---|---|
| 📖 Anleitung (HyperOS, Shizuku, mobile Daten) | [XDA-Thread](https://xdaforums.com/t/guide-xiaomi-15t-pro-hyperos-3-android-17-shizuku-that-survives-reboots-no-more-5g-but-no-internet-and-a-few-more-fixes-no-root.4811338/) |
| 🔧 Shizuku, das sich in gemerkten WLANs und im ShizuKey-WLAN selbst startet | [shizuku-hyperos-autostart](https://github.com/Zmuggi/shizuku-hyperos-autostart) |
| 🤖 MacroDroid-Makros (Shizuku-Wächter, WLAN, mobile Daten …) | [macrodroid-hyperos](https://github.com/Zmuggi/macrodroid-hyperos) · Reddit (link follows) |

Danke an **RikkaW** und alle Mitwirkenden für [Shizuku](https://github.com/RikkaApps/Shizuku) und an **Espressif**
für [ESP-IDF](https://github.com/espressif/esp-idf).

## Lizenz

MIT (siehe [LICENSE](LICENSE)). Credits siehe [README.md](README.md#credits--licences).
ShizuKey ist kein offizielles Projekt von Shizuku / RikkaApps oder Google.
