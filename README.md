# epaper-badge

**English** | [Türkçe](README.tr.md)

<p align="center">
  <img src="docs/badge.jpg" alt="The e-paper badge at HASAT 2026, Teknopark İstanbul" width="360">
</p>

Firmware for an e-paper name badge built on an ESP32-S3 SiP board (NAR-ESP32S3-DK) and a
Good Display GDEY0397T81P panel (3.97", 800×480, SSD1677, 4 gray levels).

The badge shows a person card (event banner, photo, name, company, title and a vCard QR code),
pulls its content from a web panel over Wi-Fi, counts daily steps with the on-board motion sensor
and shows a full-screen **FALL DETECTED** message after a fall.

> **Before you use it:** the server address in this repository is a placeholder (`https://example.com`).
> The badge cannot sync until you point it at your own panel. See [Server connection](#server-connection).

> ⚠️ **Engineering samples.** The hardware described here is at engineering-sample stage. Series
> production will use a new hardware revision; pin assignments and power settings may change.

## Where to buy · Website

Corezzle boards and kits are available at the **[Corezzle Shop](https://shop.corezzle.com)**.
For more about Corezzle and our products, visit **[corezzle.com](https://www.corezzle.com/en)**.

## Features

- Portrait 480×800 person card with 4 gray levels and a photo (224×280).
- Setup over the badge's own Wi-Fi access point: scan the QR code on the screen with a phone,
  fill in the form, and the badge redraws itself.
- Panel sync over HTTPS: pairing with a 6-digit code, profile and photo download, status reports.
- Shared badge mode: the badge listens to Bluetooth advertisements of nearby watches and shows
  the card of the person wearing it (listen only; it never connects or advertises).
- Daily step count from the ICM-42670-P pedometer, sent to the panel and shown under the battery level.
- Fall display: free-fall event from the sensor, then a 2-second stillness check so shaking the
  badge by hand does not trigger it. The message clears after 8 seconds or on a short button press.
- Battery level from the AXP2101 power chip; light sleep 60 s after the last activity.

## Hardware

| Part | Notes |
|---|---|
| Board | ESP32-S3 SiP, 32 MB flash, AXP2101 PMIC, ICM-42670-P IMU (I2C 0x68) |
| Panel | Good Display GDEY0397T81P via DESPI-C02 adapter (RESE switch at 0.47 Ω) |

Wiring (DESPI-C02 → board):

| DESPI-C02 | GPIO |
|---|---|
| 3.3V | 3V3 |
| GND | GND |
| SDI | GPIO4 |
| SCK | GPIO5 |
| CS | GPIO6 |
| D/C | GPIO7 |
| RES | GPIO43 |
| BUSY | GPIO44 |

Pins are set in `platformio.ini` (`build_flags`). Do not plug or unplug the panel cable while the
board is powered.

Other pins:

| GPIO | Connected to |
|---|---|
| 0 | BOOT button, active low (also wakes the badge from sleep) |
| 14 / 15 | I2C SCL / SDA: PMIC (`0x34`) and ICM-42670-P motion sensor (`0x68`) |
| 19 / 20 | USB D− / D+ (console and flashing) |
| 21 | Motion sensor INT1 |
| 33–37 | Used by the octal PSRAM; not available |

The power button is wired to the PMIC (PWRON), not to a GPIO; the firmware reads it over I2C.

### Power (PMIC)

The board uses an **X-Powers AXP2101** power management chip on I2C (address `0x34`, SDA GPIO15,
SCL GPIO14). Engineering samples carry the linear-charger version of the chip (Chip ID `0x47`): its LDO
outputs start switched off and its registers lose their values when power is removed, so the firmware
writes the settings it needs on every boot.

| Output | Feeds | Set by this firmware |
|---|---|---|
| DCDC1 | VCC3V3: ESP32-S3, flash and PSRAM | Left as the PMIC starts |
| ALDO1 | A3V3: touch controller, RTC and the I2C pull-up resistors | Left as the PMIC starts |
| ALDO2 | Brought out to a board pin (display power on the watch) | Left as the PMIC starts |
| ALDO3 | Vibration motor | Left as the PMIC starts |
| ALDO4 | Motion sensor I/O supply (VDDIO) | 3.3 V, for the motion sensor |
| DCDC2, DCDC3, DCDC4, BLDO1, BLDO2, DLDO1, DLDO2 | Not connected | — |
| DCDC5 | Not used: its output is tied to the VSYS node, keep it off | — |

Other settings (`src/pmic.c`):

- Battery voltage measurement, battery detection and the fuel gauge (battery percentage) are switched on.
  Charger settings are not changed.
- The PMIC's own long-press power-off (REG `0x22` bit 1) is turned off; holding the power button for
  10 seconds powers the badge off from software instead.
- The PMIC's PWROK output drives the ESP32-S3 reset line (CHIP_PU). The PMIC interrupt line is not
  connected; the firmware polls the chip.
- The TS pin has a 10 kΩ thermistor.

## Build and flash

Requirements: [PlatformIO](https://platformio.org/). The ESP-IDF framework is installed automatically
and LVGL 9.2.2 is downloaded from the PlatformIO registry.

```bash
pio run -e pulsar_epaper
```

Flash with PlatformIO:

```bash
pio run -e pulsar_epaper -t upload
```

or with the included script, which writes in 256 KB pieces and resumes after a USB drop:

```bash
NAR_ENV=pulsar_epaper NAR_PORT=/dev/cu.usbmodemXXXX zsh tools/nar_yukle.sh
```

The partition table has custom partitions (`partitions.csv`), so the first flash must be a full flash.

## Server connection

The badge talks to a web panel over **HTTPS (REST/JSON)**. There is no MQTT connection in this firmware.
To use your own server:

1. **Server address**: change the default in `src/panel.c`:

   ```c
   #define URL_VARSAYILAN "https://example.com"
   ```

   or set it at runtime over the USB console (stored in NVS, kept across reboots):

   ```
   panel url https://your-panel.example.org
   ```

2. **Pairing screen text**: the address shown on the pairing screen is in `src/kart.c`
   (`kart_eslesme_goster`). Replace `example.com` there with your panel's address.

3. **Server API**: your panel must implement the endpoints described in
   [`docs/panel-api.md`](docs/panel-api.md): pairing (`/api/badge/pair/start`, `/api/badge/pair/poll`),
   profile and photo (`/api/badge/profile`, `/api/badge/photo`), display reports (`/api/badge/shown`),
   shared-badge wearers (`/api/badge/wearers`, `/api/badge/wearer`) and daily steps (`/api/badge/steps`).
   Every `POST` must carry the header `X-Requested-With: iot-panel`.

4. **TLS**: the badge uses the ESP-IDF certificate bundle, so a server with a certificate from a
   public CA works without changes.

5. **Wi-Fi**: the network name and password are entered on the badge's setup page, never in the source code.

## USB console (115200)

Some useful commands; type `help` for the full list.

| Command | What it does |
|---|---|
| `kart bilgi` | Profile and screen state |
| `kart goster` | Redraws the card |
| `panel durum \| esle \| esitle \| unut \| url <address>` | Panel status, pairing, sync, forget, server address |
| `wifi tara` | Scans Wi-Fi networks |
| `imu adim` | Step counter |
| `imu dusme <cm>` | Fall threshold (default 30 cm, until reboot) |
| `uyku` / `uyku iz` | Sleep state / persistent event log |
| `epd durum` | Panel driver state |

## Buttons

| Press | Action |
|---|---|
| Short (BOOT or power) | Sync with the panel |
| Hold 5 s (BOOT or power) | Wi-Fi setup screen |
| Power, hold 10 s | Power off |

## Status

This is development firmware. It has been tried on a small number of boards; battery life and
current consumption have not been measured. Use at your own risk.

## License

Apache License 2.0. See [LICENSE](LICENSE) and [NOTICE](NOTICE).
Fonts in `src/yazi` are Google Sans Flex under the SIL Open Font License 1.1 (see `src/yazi/OFL.txt`).
