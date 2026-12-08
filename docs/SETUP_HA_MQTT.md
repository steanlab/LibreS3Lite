# Setup Guide: Home Assistant, Mosquitto (Alongside Zigbee2MQTT) & Mobile Sync

This guide explains how to connect a flashed **Picooc S3 Lite (`LibreS3Lite`)** to an existing **Home Assistant + Mosquitto MQTT** installation, including setups running on a laptop or mini-PC alongside **Zigbee2MQTT (Z2M)**, as well as syncing metrics to **Android Health Connect / Google Fit** and **Apple Health**.

---

## 1. Note on Zigbee2MQTT (Z2M)

The Picooc S3 Lite uses **Wi-Fi (`ESP8266EX`)**, not Zigbee. Do **not** try to pair or add the scale inside Zigbee2MQTT. If you already run Zigbee2MQTT and Home Assistant on the same host, you already have a working **Mosquitto MQTT broker**. The scale connects directly to that same Mosquitto broker over Wi-Fi, while Z2M keeps managing your Zigbee devices independently.

---

## 2. Preparing Your Laptop / Server & Mosquitto Broker

### 2.1 Assign a Static LAN IP to the Host
Find your server or laptop LAN IP address (`hostname -I` on Linux, for example `192.168.1.50`) and create a **DHCP reservation** for it in your router so the broker IP never changes after a reboot.

### 2.2 Ensure Mosquitto Listens on All Interfaces (`0.0.0.0:1883`)
When Z2M and HA run on the same laptop, they often connect via `127.0.0.1` (`localhost`). A Wi-Fi scale connecting over your LAN requires Mosquitto to bind to your LAN interface.

If Mosquitto runs natively on Ubuntu/Debian/Lubuntu, inspect `/etc/mosquitto/mosquitto.conf` and `/etc/mosquitto/conf.d/*.conf` and ensure the listener is not restricted to `127.0.0.1`:

```text
listener 1883 0.0.0.0
allow_anonymous false
password_file /etc/mosquitto/passwd
```

If running in Docker / Docker Compose, confirm port `1883:1883` is exposed (or `network_mode: host` is used). Restart Mosquitto after editing config files (`sudo systemctl restart mosquitto`).

### 2.3 Open Firewall Port `1883`
If `ufw` or another firewall is active on your laptop, allow incoming LAN traffic on TCP port `1883`:

```bash
sudo ufw allow 1883/tcp
```

### 2.4 Laptop Sleep Consideration
If Home Assistant and Mosquitto run on a laptop, closing the lid may put the host to sleep. When the broker is unreachable, the scale caches measurements in `LittleFS` (`status = 7`) after 18 seconds and flushes them automatically on the next successful weigh-in while the host is awake. If using a laptop as an always-on server, set `HandleLidSwitch=ignore` in `/etc/systemd/logind.conf` and restart `systemd-logind`.

---

## 3. Configuring the Scale Over Wi-Fi

1. Power on the freshly flashed scale (or hold the scale's reset button `0x5C` if reconfiguring).
2. Connect from your phone or PC to the Wi-Fi network **`LibreS3Lite-Setup`** (password **`libres3lite`**), open **`http://192.168.4.1`**, and sign in with the default portal credentials **`admin`** / **`libres3lite`**.
3. Enter your home **Wi-Fi SSID** and **Password**. Change the **Portal/OTA Password** if desired.
4. Set a **Static IP** outside your router's DHCP pool (for example `192.168.1.180`, gateway `192.168.1.1`, subnet `255.255.255.0`) to enable ~1.2-second wake-to-sleep turnaround on `4 x AAA` batteries.
5. Set **MQTT Host** to your host LAN IP (`192.168.1.50`), **MQTT Port** `1883`, the **MQTT User / Password** used by Mosquitto/Z2M, **MQTT Topic** `picooc/s3lite/measurement`, and **HA MQTT Discovery** `1`.
6. Click **Save & Reboot**.

Step on the scale once. In Home Assistant (`Settings -> Devices & Services -> MQTT`), a new device named **`Picooc S3 Lite`** will appear automatically with `Weight`, `Impedance`, and `Wi-Fi Signal` entities.

---

## 4. Enabling Full BIA Metrics & Multi-User Profiles

Choose either Option A (recommended for multi-user households and `openScale sync`) or Option B (all inside Home Assistant YAML).

### Option A: Multi-User Python Bridge (`scripts/mqtt_bia_bridge.py`)
Run the bridge on the same laptop/server hosting Mosquitto:

```bash
pip install paho-mqtt
MQTT_HOST=127.0.0.1 MQTT_USER=your_user MQTT_PASS=your_pass python3 scripts/mqtt_bia_bridge.py
```

On first launch, it creates `scripts/profiles.json`. Edit each household member (`id`, `name`, `sex` where `1=Male` and `0=Female`, `age`, `height_cm`, approximate `last_weight`, and `openscale_topic`) and restart the script. The bridge automatically matches incoming measurements via Picooc's `±3.0 kg / ±1.5 kg` and `±20-50 Ohm` rules, publishes per-user Home Assistant MQTT Discovery devices with all 12 body composition metrics, and forwards metrics to `openScale sync`.

### Option B: Pure Home Assistant Package (`examples/home_assistant_package.yaml`)
Copy `examples/home_assistant_package.yaml` into `/config/packages/picooc_s3_lite.yaml`, ensure `packages: !include_dir_named packages` is enabled under `homeassistant:` in `configuration.yaml`, restart Home Assistant, and set your sex, age, and height in the dashboard helpers.

---

## 5. Mobile Health Sync (Android & iOS)

### Android (Health Connect & Google Fit via `openScale sync`)
1. Install **`openScale`** and **`openScale sync`** from Google Play or F-Droid and create a user profile inside `openScale`.
2. In `openScale sync`, select that profile, enable **Health Connect** with direction **Export only**, and grant Weight and Body Fat write permissions. In **Google Fit**, enable Health Connect syncing in Settings.
3. In `openScale sync`, enable **MQTT**, enter your Mosquitto host (`192.168.1.50`), port `1883`, credentials, and set direction to **Import only** (or **Both**). Match the `openscale_topic` in `scripts/profiles.json` to the MQTT topic prefix shown in `openScale sync`.

### iOS (Apple Health)
Use the official **Home Assistant iOS Companion App** together with an **Apple Shortcuts** personal automation (triggered manually, on schedule, or via HA notification) calling the Home Assistant REST API or entity state to log `Weight` and `Body Fat Percentage` directly into **Apple Health**.
