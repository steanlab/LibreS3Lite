# Picooc S3 Lite: Hardware & UART0 Protocol Specification

This document describes the hardware architecture, flashing wiring, and `UART0` serial protocol used between the weighing microcontroller and the `ESP8266EX` Wi-Fi module on the **Picooc S3 Lite** (Wi-Fi `ESP8266EX` revision). For body composition equations, see [`docs/BIA_ALGORITHMS.md`](BIA_ALGORITHMS.md).

---

## 1. Hardware Overview

### 1.1 Wi-Fi Module (`ESP8266EX`)
The Wi-Fi board uses an **`ESP8266EX`** (`26 MHz` crystal, 2.4 GHz Wi-Fi only, no BLE) paired with **`4 MB` (32 Mbit) SPI Flash** (for example EON / cFeon `EN25Q32`, JEDEC ID `0x1c 0x3016`). The `ESP8266EX` uses no external `GPIO` pins other than its serial interfaces (`UART0` and `UART1`).

When flashing or backing up flash memory via `esptool.py`, supply a clean `3.3 V` rail capable of at least `500 mA` rather than relying on weak `3.3 V` regulators built into cheap USB-UART adapters. Pull `GPIO0` to `GND` at power-on to enter UART download mode, and remove the `GPIO0 -> GND` jumper for normal flash boot. Use **`DOUT`** flash mode when building custom firmware for broad compatibility across SPI flash vendors.

### 1.2 Main Weighing MCU
A dedicated **`LQFP48`** microcontroller (Holtek `BH67F525x` / `BH67F276x` smart-scale SoC class, often marked with OEM batch codes next to a `GND | PA0 | PA2 | VDD` ICP header) manages all analog and UI tasks: sampling the 4 half-bridge load cells via a 24-bit Delta-Sigma ADC, driving the 50 kHz single-frequency BIA circuit across the 4 ITO glass electrodes, multiplexing the through-glass LED matrix, reading the reset button, and gating power to the `ESP8266EX`.

Do **not** attempt to read, erase, or flash the main MCU via `PA0`/`PA2`. Its internal EEPROM stores factory strain-gauge calibration coefficients, and all measurement data is already exposed cleanly over `UART0`. Note that later Picooc S3 Lite hardware revisions exist on non-ESP8266 Wi-Fi chips (such as WinnerMicro) and are not compatible with this firmware.

### 1.3 Battery Considerations (`4 x AAA`)
Because the `ESP8266EX` is powered through a regulated `3.3 V` rail, `ESP.getVcc()` stays near `3.3 V` until the `4 x AAA` batteries are nearly depleted. Native low-battery (`Lo`) warnings are handled directly on-screen by the main weighing MCU.

---

## 2. Dual-MCU Architecture

```text
+-----------------------------------+        UART0 (9600 8N1)       +----------------------------+
|       Main Measurement MCU        | <===========================> |         ESP8266EX          |
|  - Strain gauges & 24-bit ADC     |  0xAA | len | cmd | ...       |  - Wi-Fi STA / SoftAP      |
|  - 50 kHz BIA analog front-end    |                               |  - LittleFS offline queue  |
|  - Through-glass LED display      |    Power gating / wake-up     |  - MQTT / HTTP Webhook     |
|  - Button & RTC counter (RTS_S)   | ----------------------------> |  - NTP time sync           |
+-----------------------------------+                               +----------------------------+
```

The main MCU wakes when someone steps on the scale, captures weight and 50 kHz impedance, displays the weight on the LED matrix, and powers up the `ESP8266EX` at the end of the measurement cycle. After the `ESP8266EX` confirms upload completion via `0x5A -> status 6` (or offline save via `status 7`), the main MCU concludes the session and removes power from the Wi-Fi module.

---

## 3. `UART0` Serial Protocol Specification

### 3.1 Physical Layer
The inter-MCU link operates on standard **`UART0`** pins **`GPIO1` (`U0TXD`)** and **`GPIO3` (`U0RXD`)** at **`9600 8N1`** (no pin swap). Custom firmware debug output is routed to **`UART1` (`GPIO2`)** at **`115200 8N1`**.

When monitoring `GPIO2` debug logs on a live board, keep `GPIO0` disconnected from `GND` and connect **only `GND` and the `RX` pin** of your USB-UART adapter (leaving the adapter's `TX` pin disconnected).

### 3.2 Frame Format & Checksum
All multi-byte integers are **Big-Endian (MSB first)**:

```text
+--------+-----------+-------------+-------------------+----------+
| Byte 0 |  Byte 1   |   Byte 2    |  Bytes 3 .. N-2   | Byte N-1 |
+--------+-----------+-------------+-------------------+----------+
|  0xAA  | total_len | cmd / 0xF1  |     payload       | checksum |
+--------+-----------+-------------+-------------------+----------+
```

`Byte 0` is the sync marker `0xAA`, `Byte 1` is `total_len` (`payload_len + 4`), `Byte 2` is the command byte (`cmd`) on MCU-to-ESP frames or **`0xF1`** on ESP-to-MCU replies (with the echoed command placed at `payload[0]`), and `Byte N-1` is the one's complement 8-bit sum checksum:

```python
def calc_checksum(buf: bytes) -> int:
    # buf includes bytes[0 .. total_len - 2]
    return (~sum(buf)) & 0xFF
```

### 3.3 Command Reference

| Cmd (`pkt[2]`) | Direction | Payload & Purpose | ESP8266 Reply (after `0xAA len 0xF1`) |
|---|---|---|---|
| **`0x54`** | MCU -> ESP | `pkt[3..6]` `meas UTC` (`uint32` BE), `pkt[7..8]` `Weight` (`uint16` BE, `0.1 kg`), `pkt[9..10]` `IMP` (`uint16` BE, `1 Ohm`), `pkt[11]` `RTS_S` (`uint8`) | `[0x54]` (`AA 05 F1 54 B0`) |
| **`0x55`** | MCU -> ESP | Request current UTC time | `[0x55, UTC_B3..B0]` (`AA 09 F1 55 <4B BE> <CHK>`) if synced |
| **`0x56`** | MCU -> ESP | `pkt[3..6]` `Diff UTC` (`uint32` BE), `pkt[11]` `DiffRTS_S` (`uint8`) | `[0x56]` (`AA 05 F1 56 AE`) |
| **`0x5A`** | MCU -> ESP | Periodic status poll for LED Wi-Fi icon and power-off timing | `[0x5A, status]` (`AA 06 F1 5A <status> <CHK>`) |
| **`0x5B`** | MCU -> ESP | Session reset / clear active measurement state | `[0x5B, 0x01]` |
| **`0x5C`** | MCU -> ESP | Hardware Wi-Fi reset button held on scale (triggers SoftAP + OTA) | `[0x5C, 0x08]` |
| **`0x5D`** | MCU -> ESP | Check offline measurement queue status | `[0x5D, 0x00 or 0x01]` |
| **`0x5E`** | MCU -> ESP | Store 12-byte offline measurement record | `[0x5E, 0x01 or 0x00]` |

### 3.4 `0x5A` Status Codes

| Status | Meaning |
|---|---|
| `1` | Idle or Wi-Fi connecting |
| `3` | Wi-Fi connected (`STATION_GOT_IP`), awaiting measurement |
| `4` | Wi-Fi connected, upload in progress |
| **`6`** | **Upload succeeded (`Upload OK`)**, main MCU may complete and power down |
| **`7`** | **Saved locally to offline flash queue after upload timeout** |
| `8` | Wi-Fi reset / SoftAP setup mode active (`0x5C`), keep power on |

---

## 4. Flashing & Updating Custom Firmware

Initial flashing uses `esptool.py` over `GPIO1`/`GPIO3` with `GPIO0` tied to `GND`:

```bash
esptool.py --port /dev/ttyUSB0 --baud 230400 erase_flash
esptool.py --port /dev/ttyUSB0 --baud 230400 write_flash -fm dout 0x00000 firmware.bin
```

Subsequent updates do not require opening the scale again: hold the scale's reset button (`0x5C`), connect to `LibreS3Lite-Setup` (WPA2 password `libres3lite`), open `http://192.168.4.1/update` (default login `admin` / `libres3lite`), and upload a new `.bin` firmware image.
