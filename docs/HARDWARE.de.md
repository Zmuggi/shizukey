# Hardware-Anleitung für Bastler

Welches Board, was anlöten, wie mit Strom versorgen – für beide Betriebsarten von ShizuKey.

## Die zwei Wege im Überblick

| | **USB-Weg** | **WLAN-Weg** |
|---|---|---|
| Wie | ESP ist USB-**Host**, das Handy hängt per Kabel dran (wie an einem PC) | ESP öffnet ein eigenes WLAN, das Handy verbindet sich |
| Geht mit | **nur ESP32-S3** (USB-OTG im Chip; S2 theoretisch auch) – ⚠️ noch nicht mit echter Hardware getestet | **jedem ESP32 mit WLAN**: C3, C6, S3, klassischer ESP32 |
| Braucht am Handy | USB-Debugging an (bleibt nach Neustart an) | Android 11+ mit kabellosem Debugging; nach einem Neustart muss es jemand einschalten (Shizuku-Autostart, Automations-App) |
| Nach Neustart unterwegs | anstecken – fertig, auch ohne WLAN | WLAN einschalten, ESP mit Strom versorgen |
| Löten | DevKit: 4 Drähte an eine USB-A-Buchse · OTG-Board: nichts | nichts (optional Akku) |

**Warum nicht C3/C6 für USB?** Für ADB über USB muss der ESP die Rolle des PCs übernehmen (USB-Host).
C3 und C6 haben nur einen fest eingebauten USB-Anschluss für Seriell/Debug, der immer „Gerät“ ist – einen
USB-Host gibt es dort nicht. Die Firmware schaltet USB auf diesen Chips deshalb ab.

## Welche Boards gehen?

| Board | Weg | Löten / Zubehör | Status-LED (menuconfig) | Taster |
|---|---|---|---|---|
| **ESP32-S3-DevKitC-1** ⚠️ ungetestet | USB + WLAN | USB-A-Buchse an 5V, GND, GPIO19, GPIO20 (siehe unten) | WS2812, GPIO48 (v1.0) bzw. GPIO38 (v1.1) | BOOT = GPIO0 |
| **ESP32-S3-USB-OTG** (Espressif) ⚠️ ungetestet | USB + WLAN + Akku | nichts – echte USB-A-Host-Buchse; eigene Board-Option in der Firmware (siehe unten) | einfache LEDs GPIO15 (grün) / GPIO16 (gelb) | OK = GPIO0 |
| Kleine S3-Boards (SuperMini, S3-Zero, XIAO S3) ⚠️ ungetestet | WLAN; USB nur, wenn GPIO19/20 als Pin oder Lötpunkt erreichbar sind | wie DevKit, sonst nur WLAN | laut Pinbelegung des Herstellers | BOOT = GPIO0 |
| **Seeed XIAO ESP32-C3** ✅ getestet | WLAN | Antenne aufstecken! optional LiPo an BAT+/BAT− | keine eigene LED → „None“ oder LED mit Widerstand an einen freien GPIO | BOOT = GPIO9 |
| ESP32-C3 SuperMini | WLAN | – | einfache LED GPIO8, aktiv-low | BOOT = GPIO9 |
| ESP32-C6-DevKitC-1, C6 SuperMini | WLAN | – | WS2812, GPIO8 | BOOT = GPIO9 |
| Seeed XIAO ESP32-C6 | WLAN | optional LiPo an BAT+/BAT− | laut Pinbelegung des Herstellers | BOOT = GPIO9 |
| Klassischer ESP32 (DevKit V1 …) | WLAN | – (geflasht wird über den USB-Seriell-Wandler) | meist GPIO2 | BOOT = GPIO0 |

**Nicht geeignet:** ESP32-H2 (kein WLAN), ESP32-P4 (kein WLAN im Chip), ESP8266.
**Ungetestet:** ESP32-S2, ESP32-C5.

Fertige Dateien zum Flashen: `release/shizukey-esp32s3.bin`, `…-esp32s3-usb-otg.bin`, `…-esp32c6.bin`, `…-esp32c3.bin`.
Für andere Pins: `idf.py menuconfig` → *ShizuKey* (LED-Typ, LED-Pin, Taster-Pin), dann selbst bauen.

## USB-Weg mit ESP32-S3-DevKitC-1 (4 Drähte)

![DevKitC-1 mit USB-A-Buchse](img/s3_devkitc_usb_a.svg)

> ⚠️ Der USB-Weg ist bisher **nicht mit echter Hardware getestet** (nur im Emulator). Rückmeldungen willkommen!

Du brauchst: S3-DevKitC-1, eine **USB-A-Buchse auf Platine** („USB-A female breakout“), 4 Drähte,
ein normales **USB-A→USB-C-Kabel** und eine Powerbank.

| DevKit-Pin | USB-A-Buchse | Kabelfarbe (USB-Standard) |
|---|---|---|
| 5V | VBUS | rot |
| GPIO19 | D− | weiß |
| GPIO20 | D+ | grün |
| GND | GND | schwarz |

- Strom kommt über die Buchse **„UART“** (Powerbank). Die Buchse **„USB“** bleibt frei – sie liefert keine 5 V
  und meldet sich als Gerät, deshalb geht ein USB-C-Kabel von dort direkt zum Handy nicht.
- **Kein C→C-Kabel** zum Handy: Erst das A→C-Kabel enthält den Widerstand, der dem Handy „du hängst an einem Host“ sagt.
- Das Handy lädt eventuell ein wenig über VBUS – die Powerbank muss das liefern (ca. 0,5 A reichen).
- Nur **eine** Stromquelle gleichzeitig anschließen.

## USB-Weg mit ESP32-S3-USB-OTG (ohne Löten, mit Akku)

![ESP32-S3-USB-OTG](img/s3_usb_otg_board.svg)

Das Board von Espressif hat eine echte **USB-A-Host-Buchse**, einen USB-A-Stecker zum Laden und einen
Akku-Anschluss. Damit die Host-Buchse Strom und Daten bekommt, setzt die Firmware mit der Board-Option
**„ESP32-S3-USB-OTG“** beim Start diese Pins:

| GPIO | Signal | Wert | Bedeutung |
|---|---|---|---|
| 18 | USB_SEL | 1 | USB-Datenleitungen auf die Host-Buchse |
| 12 | DEV_VBUS_EN | 1 | 5 V für die Host-Buchse vom USB-A-Stecker (Ladegerät/Powerbank) |
| 13 | BOOST_EN | 1 | **oder** 5 V aus dem Akku (Spannungswandler) |
| 17 | LIMIT_EN | 1 | Strombegrenzung der Host-Buchse (ca. 500 mA) einschalten |

> ⚠️ **Noch nicht mit echter Hardware getestet.** Die Pins stammen aus Espressifs Board-Dokumentation.

- **Fertige Datei:** `release/shizukey-esp32s3-usb-otg.bin` (Strom für die Host-Buchse aus dem Akku).
- **Selbst bauen:** `idf.py -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.s3_usb_otg" set-target esp32s3 build`
  – oder `idf.py menuconfig` → *ShizuKey* → *Board* = *ESP32-S3-USB-OTG*.
- **Ohne Akku:** in menuconfig *5 V for the USB-A host port* = *USB_DEV plug* wählen (Strom dann vom Ladegerät/Powerbank am USB_DEV-Stecker).
- **Flashen:** den USB_DEV-Stecker in den PC, BOOT gedrückt halten, RESET drücken. Beim Reset ist die Host-Buchse aus,
  der USB-Anschluss hängt dann am Stecker – Flashen geht wie bei jedem S3.
- **LED:** grün an GPIO15. **Taster:** OK = GPIO0 (5 s halten = Einstellungen zurücksetzen).

## WLAN-Weg (C3, C6, S3, ESP32) – Stromversorgung

![Stromversorgung im WLAN-Modus](img/wlan_strom.svg)

- **A – Strom vom Handy:** USB-C→USB-C-Kabel vom Handy zum Board. Klappt nur, wenn das Board am USB-C
  CC-Widerstände hat (die meisten DevKits und XIAO ja, manche SuperMinis nicht).
- **B – Board ohne CC-Widerstände:** OTG-Adapter (USB-C-Stecker → USB-A-Buchse) am Handy, dann ein A→C-Kabel.
- **C – eigener Akku:** Bei den Seeed-XIAO-Boards einen LiPo 3,7 V **mit Schutzschaltung** an die Lötpunkte
  **BAT+ / BAT−** auf der Rückseite löten (Polung beachten!). Geladen wird über den USB-C-Anschluss.
- Immer möglich: Powerbank oder Auto-Ladegerät.

Einmalig einrichten: mit dem WLAN *ShizuKey-XXXX* verbinden (Passwort `shizukey`), `http://192.168.4.1` öffnen,
eigenes WLAN-Passwort setzen und **„kein Gateway“ eingeschaltet lassen** (dann nutzt das Handy fürs Internet
weiter die mobilen Daten). Danach am Handy kabelloses Debugging in diesem WLAN mit *„Immer zulassen“* bestätigen.

## Welche Handys?

| Voraussetzung | USB-Weg | WLAN-Weg |
|---|---|---|
| Android-Version | ab Android 7 (Shizuku) | ab Android 11 (kabelloses Debugging) |
| Einmalig | „USB-Debugging zulassen – immer von diesem Gerät“ bestätigen | WLAN des ShizuKey speichern, Debugging dort „immer zulassen“ |
| Nach Neustart | nichts | Jemand muss kabelloses Debugging einschalten: Shizuku-Autostart (Android 13+, `WRITE_SECURE_SETTINGS`), ein Shizuku-Build mit ShizuKey-Erkennung oder eine Automations-App |
| Xiaomi/HyperOS | zusätzlich „USB-Debugging (Sicherheitseinstellungen)“ | Shizuku in „Hintergrund-Autostart“ erlauben |

**Mit echter Hardware getestet:** nur Seeed XIAO ESP32-C3 im WLAN-Modus + Xiaomi 15T Pro (HyperOS 3, Android 17) –
Notstart von Shizuku in 2 s, gestartet von einem Shizuku-Build mit ShizuKey-Erkennung (siehe [TEST_REPORT.md](TEST_REPORT.md)).
**Noch nicht getestet:** alle ESP32-S3-Boards und der USB-Weg, die OTG-Board-Option, ESP32-C6 und klassischer ESP32 auf
echter Hardware, der ADB-Start durch den ESP selbst. Rückmeldungen zu anderen Boards und Handys sind willkommen.

## Einkaufsliste (Beispiele)

| Ziel | Teile |
|---|---|
| WLAN, klein, mit Akku | Seeed XIAO ESP32-C3 oder -C6 + kleine Klebeantenne (liegt bei) + LiPo 3,7 V, 100–400 mAh |
| WLAN, billig | ESP32-C3- oder C6-SuperMini + USB-C-Kabel |
| USB, Lötkolben vorhanden | ESP32-S3-DevKitC-1 + USB-A-Buchsen-Platine + 4 Drähte + A→C-Kabel + Powerbank |
| USB, ohne Löten, mit Akku | ESP32-S3-USB-OTG + Li-Ion-Akku (Board-Option eingebaut, ⚠️ ungetestet) |
