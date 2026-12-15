# LibreS3Lite: Open-Source Firmware & Local BIA Stack for Picooc S3 Lite

[![Release](https://img.shields.io/github/v/release/steanlab/LibreS3Lite)](https://github.com/steanlab/LibreS3Lite/releases)
[![License](https://img.shields.io/github/license/steanlab/LibreS3Lite)](LICENSE)
![ESP8266](https://img.shields.io/badge/ESP8266EX-only-E7352C?logo=espressif&logoColor=white)
![PlatformIO](https://img.shields.io/badge/PlatformIO-esp12e-F5822A?logo=platformio&logoColor=white)
![MQTT](https://img.shields.io/badge/MQTT-Auto--Discovery-660066?logo=mqtt&logoColor=white)
![HA](https://img.shields.io/badge/Home%20Assistant-supported-18BCF2?logo=homeassistant&logoColor=white)
![Cloud](https://img.shields.io/badge/Cloud-none-success)
![TLS](https://img.shields.io/badge/TLS-not%20supported-lightgrey)

An open-source project (MIT License) providing cloud-free firmware and a complete local body composition calculation stack for the **Picooc S3 Lite** Wi-Fi smart scale (`ESP8266EX` revision). It preserves **100% of the scale's hardware capabilities** (weight measurement, 50 kHz bioelectrical impedance analysis [BIA], RTC synchronization, offline flash buffering, on-screen Wi-Fi status icons, and button-triggered Wi-Fi reset) while routing all data through standard local-first ecosystems: MQTT with Home Assistant Auto-Discovery, JSON Webhooks, Android Health Connect / Google Fit via `openScale sync`, Apple Health, InfluxDB, and Grafana.

---

## Why This Project Exists

Smart body scales rarely fail because of load cells or ITO-coated glass, which easily last 10 to 15 years. They become e-waste when vendor clouds shut down, get blocked, or stop syncing with mobile fitness platforms. Because the Picooc S3 Lite already has a built-in Wi-Fi radio (`ESP8266EX`), custom firmware turns it into a faster, 100% local smart scale that requires no nearby phone or Bluetooth proxy during weigh-ins. With static IP and cached router channel support, each measurement uploads in roughly 1 to 1.5 seconds on `4 x AAA` batteries.

---

## Hardware Platform

| Component | Specification |
|---|---|
| **Device** | Picooc S3 Lite Smart Scale (Wi-Fi `ESP8266EX` revision) |
| **Power Supply** | `4 x AAA` batteries (6.0 V nominal, regulated 3.3 V logic) |
| **Wi-Fi SoC** | `ESP8266EX` (Xtensa LX106, 26 MHz crystal, 2.4 GHz Wi-Fi) |
| **SPI Flash** | `4 MB` (32 Mbit), EON / cFeon `EN25Q32` (use `DOUT` flash mode when building) |
| **Sensors** | 4 half-bridge strain gauges (Wheatstone bridge) + ITO glass 50 kHz BIA electrodes |
| **Main Weighing MCU** | Dedicated `LQFP48` weighing MCU (Holtek `BH67F525x` / `BH67F276x` class) |

The `ESP8266EX` handles networking only and has no direct connections to the load cells, display, buttons, or BIA electrodes. The main weighing MCU wakes on platform load, performs measurements, drives the LED display, controls power to the `ESP8266EX`, and communicates over `UART0` (`GPIO1/GPIO3` at `9600 8N1`).

---

## Backing Up Before Flashing

Before flashing custom firmware, always back up your stock 4 MB SPI flash twice and verify matching SHA-256 checksums:

```bash
esptool.py --port /dev/ttyUSB0 --baud 230400 read_flash 0x00000 0x400000 scale_backup_1.bin
esptool.py --port /dev/ttyUSB0 --baud 230400 read_flash 0x00000 0x400000 scale_backup_2.bin
sha256sum scale_backup_1.bin scale_backup_2.bin
```

To restore your backup later:

```bash
esptool.py --port /dev/ttyUSB0 --baud 230400 write_flash -fm dout 0x00000 scale_backup_1.bin
```

> **Privacy Warning:** A full flash backup contains your previously saved Wi-Fi SSID and password. Never share or commit raw `.bin` backup files.

---

## Features & Integrations

The firmware and companion scripts support **MQTT with Home Assistant Auto-Discovery**, a generic **JSON HTTP POST Webhook** (`http://`, Node-RED, openHAB, Domoticz, InfluxDB, Grafana), and both **Metric (`kg`, `cm`)** and **Imperial (`lb`, `ft-in`)** units.

Body composition analytics (BMI, body fat %, total muscle %, skeletal muscle %, total body water %, bone mass, protein %, visceral fat index, BMR, metabolic age, ideal weight, and healthy zone grading) run locally via `scripts/picooc_bia.py`, `scripts/mqtt_bia_bridge.py`, or pure Home Assistant templates in `examples/home_assistant_package.yaml`. Household multi-user matching uses `±3.0 kg` / `±1.5 kg` and `±20-50 Ohm` disambiguation (plus a configurable `±150 Ohm` sanity check) paired with two-way **Home Assistant Companion App Actionable Notifications** (`picooc/s3lite/assign`). Weight-only readings without BIA (`raw_imp == 0`) are reported without synthetic body composition guesses.

Mobile health sync works cloud-free on Android via **MQTT -> `openScale sync` -> Android Health Connect -> Google Fit** (plus `Wger` and `InfluxDB` inside `openScale sync`), and on iOS via **Apple Shortcuts** reading from Home Assistant. Holding the scale's factory reset button (`cmd 0x5C`) or booting with empty Wi-Fi settings opens a WPA2-protected SoftAP setup portal (`LibreS3Lite-Setup` at `192.168.4.1`, Wi-Fi password `libres3lite`, default portal login `admin` / `libres3lite`) with unit selection and authenticated browser-based OTA firmware updates (`/update`). When Wi-Fi is unreachable, up to 64 CRC-protected measurements buffer in `LittleFS` with independent MQTT and Webhook delivery tracking.

---

## Requirements & Important Caveats

**Local server or broker required (no standalone phone mode).** The scale has no Bluetooth (`BLE`), no built-in BIA calculator, and no mobile app of its own. The `ESP8266EX` stays powered off between weigh-ins, wakes for roughly 1.5 seconds to push raw weight and impedance to an **MQTT broker** or a local **`http://` Webhook**, and powers down again. You need a receiver on your network such as Home Assistant, Mosquitto on a home server or Raspberry Pi (on Android, running Mosquitto in `Termux` is an advanced workaround, while iOS requires an external server).

**Hardware revision and `2.4 GHz` Wi-Fi only.** Only the **`ESP8266EX`** hardware revision is supported (later WinnerMicro revisions are incompatible). The radio supports `2.4 GHz` Wi-Fi only, and router client isolation (`AP Isolation`) must be disabled so the scale can reach your LAN broker.

**Plain TCP only and static IP recommended.** To preserve `4 x AAA` battery life and achieve 1.2-second upload cycles, TLS is disabled (`https://` webhooks and `mqtts://` brokers are not supported). Assigning a static IP outside your router's DHCP pool is strongly recommended to avoid multi-second DHCP delays on every weigh-in.

**Web portal availability and admin credentials.** Because the main MCU cuts power to the `ESP8266EX` after each session, the web UI is offline during normal operation. Open it by holding the scale's reset button (`cmd 0x5C` starts `LibreS3Lite-Setup` with Wi-Fi password `libres3lite` and default portal login `admin` / `libres3lite`) or by sending a retained `1` to `<mqttTopic>/ota` for LAN OTA on the next weigh-in (auto-reboots after 5 minutes idle). Note that holding the hardware reset button does not reset a custom portal password, so losing it requires reflashing via UART.

**Offline buffer, minimum weight filter, and weight-only reads.** If Wi-Fi or the broker is unreachable for 18 seconds, up to 64 CRC-protected measurements are buffered in `LittleFS` and flushed on the next successful weigh-in. Readings below `3.0 kg` are ignored by default to filter accidental taps (configurable in the portal, set `0` to disable). Stepping on the scale with socks (`impedance = 0`) yields weight, BMI, and ideal weight only, with no synthetic BIA estimates.

**Stock Picooc app stops working.** Flashing `LibreS3Lite` disconnects the scale from Picooc's vendor servers. Returning to stock firmware is only possible by restoring your pre-flash 4 MB SPI backup.

---

## Repository Contents

| File | Contents |
|---|---|
| [`src/main.cpp`](src/main.cpp) | Production `ESP8266EX` firmware (`9600` UART0, fast Wi-Fi, CRC-checked `LittleFS` queue, MQTT Discovery, Webhook, SoftAP & OTA) |
| [`platformio.ini`](platformio.ini) | PlatformIO build configuration (`esp12e`, `dout` flash mode, `littlefs`) |
| [`scripts/picooc_bia.py`](scripts/picooc_bia.py) | Standalone Python 3 BIA calculator (`kg/cm` and `lbs/ft-in`, healthy zone grading) |
| [`scripts/mqtt_bia_bridge.py`](scripts/mqtt_bia_bridge.py) | Multi-user MQTT BIA service with HA Discovery, `openScale sync`, and manual assignment (`picooc/s3lite/assign`) |
| [`examples/home_assistant_package.yaml`](examples/home_assistant_package.yaml) | Pure Home Assistant package with native BIA templates and two-way Companion App notifications |
| [`docs/HARDWARE_AND_PROTOCOL.md`](docs/HARDWARE_AND_PROTOCOL.md) | Hardware wiring, flashing guide, and `UART0` (`9600 8N1`) inter-MCU protocol specification |
| [`docs/BIA_ALGORITHMS.md`](docs/BIA_ALGORITHMS.md) | Complete BIA equations, healthy reference thresholds, and multi-user matching logic |
| [`docs/SETUP_HA_MQTT.md`](docs/SETUP_HA_MQTT.md) | Setup guide for Home Assistant, Mosquitto (alongside Zigbee2MQTT), `openScale sync`, and Apple Health |
| [`LICENSE`](LICENSE) | MIT License |

---

## Press & Media

| Publication / Platform | Article / Page | Date |
|---|---|---|
| **Electronics For You** | [New Firmware Keeps A Smart Scale Off The Cloud](https://www.electronicsforu.com/news/new-firmware-keeps-a-smart-scale-off-the-cloud) | Dec 2026 |
| **Open Source For You** | [Open-Source Firmware Brings Local Control To Picooc Smart Scales](https://www.opensourceforu.com/2026/12/open-source-firmware-brings-local-control-to-picooc-smart-scales/) | Dec 2026 |
| **Hackaday.io** | [LibreS3Lite: Open Firmware for Picooc S3 Lite](https://hackaday.io/project/207586-libres3lite-open-firmware-for-picooc-s3-lite) | Dec 2026 |
| **LockerGnome** | [LibreS3Lite Evicts the Cloud From Picooc S3 Lite Smart Scales and Turns Them Into Local Home Assistant Gear](https://lockergnome.com/libres3lite-evicts-cloud-picooc-s3-lite-smart-scales/) | Dec 2026 |
