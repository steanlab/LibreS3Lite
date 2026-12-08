#!/usr/bin/env python3
"""
Picooc S3 Lite: MQTT BIA Bridge & Multi-User Auto-Matcher
Subscribes to raw ESP8266 scale JSON and manual assignment topic (picooc/s3lite/assign),
supports metric/imperial profiles (height_cm or height_ft_in), computes all BIA metrics,
and publishes per-user state to Home Assistant (MQTT Discovery) and openScale sync.
"""

import json
import os
import time
import urllib.request
import paho.mqtt.client as mqtt

from picooc_bia import analyze, parse_height_cm, smooth_impedance

MQTT_HOST = os.getenv("MQTT_HOST", "127.0.0.1")
MQTT_PORT = int(os.getenv("MQTT_PORT", "1883"))
MQTT_USER = os.getenv("MQTT_USER", "")
MQTT_PASS = os.getenv("MQTT_PASS", "")
RAW_TOPIC = os.getenv("RAW_TOPIC", "picooc/s3lite/measurement")
ASSIGN_TOPIC = os.getenv("ASSIGN_TOPIC", "picooc/s3lite/assign")
BASE_TOPIC = os.getenv("BASE_TOPIC", "picooc/s3lite/users")
AMBIGUOUS_TOPIC = os.getenv("AMBIGUOUS_TOPIC", "picooc/s3lite/unassigned")
PROFILES_PATH = os.getenv("PROFILES_PATH", os.path.join(os.path.dirname(__file__), "profiles.json"))
AMBIGUOUS_WEBHOOK = os.getenv("AMBIGUOUS_WEBHOOK", "")

DEFAULT_PROFILES = [
    {
        "id": "alex",
        "name": "Alex",
        "sex": 1,
        "age": 42,
        "height_cm": 175.0,
        "unit_system": "metric",
        "last_weight": 60.5,
        "last_imp": 520,
        "last_ts": 0,
        "anchor_weight": 60,
        "openscale_topic": "openScaleSync/alex/import"
    }
]


def get_profile_height_cm(user: dict) -> float:
    if "height_cm" in user and float(user["height_cm"]) > 0:
        return float(user["height_cm"])
    if "height_ft_in" in user:
        return parse_height_cm(user["height_ft_in"], imperial=True)
    if "height_in" in user:
        return parse_height_cm(user["height_in"], imperial=True)
    return 170.0


def load_profiles():
    if not os.path.exists(PROFILES_PATH):
        with open(PROFILES_PATH, "w", encoding="utf-8") as f:
            json.dump(DEFAULT_PROFILES, f, indent=2)
        print(f"Created template {PROFILES_PATH}. Edit user profiles and restart.")
    with open(PROFILES_PATH, "r", encoding="utf-8") as f:
        return json.load(f)


def save_profiles(profiles):
    with open(PROFILES_PATH, "w", encoding="utf-8") as f:
        json.dump(profiles, f, indent=2)


def match_user(profiles, weight_kg, raw_imp):
    if not profiles or weight_kg <= 0:
        return None, "no_profiles"

    w_tol = 1.5 if weight_kg <= 30.0 else 3.0
    candidates = [
        p for p in profiles
        if p.get("last_weight", 0) > 0 and abs(p["last_weight"] - weight_kg) <= w_tol
    ]

    if len(candidates) == 0:
        return None, "unknown_weight"
    if len(candidates) == 1:
        return candidates[0], "exact_weight"

    candidates.sort(key=lambda p: abs(p["last_weight"] - weight_kg))
    best_w = candidates[0]["last_weight"]
    narrow = [p for p in candidates if abs(p["last_weight"] - best_w) <= 1.5]
    if len(narrow) == 1:
        return narrow[0], "narrow_weight"

    if raw_imp > 0:
        imp_candidates = [
            p for p in narrow
            if p.get("last_imp", 0) > 0 and abs(p["last_imp"] - raw_imp) <= 50
        ]
        if len(imp_candidates) == 1:
            return imp_candidates[0], "impedance_50"
        if len(imp_candidates) > 1:
            imp_candidates.sort(key=lambda p: abs(p["last_imp"] - raw_imp))
            best_imp = imp_candidates[0]["last_imp"]
            tight = [p for p in imp_candidates if abs(p["last_imp"] - best_imp) <= 20]
            if len(tight) == 1:
                return tight[0], "impedance_20"

    return None, "ambiguous"


def publish_ha_user_discovery(client, user):
    uid = user["id"]
    uname = user["name"]
    imp_units = (user.get("unit_system", "metric").lower() == "imperial")
    state_topic = f"{BASE_TOPIC}/{uid}/state"

    w_key = "weight_lbs" if imp_units else "weight_kg"
    w_unit = "lb" if imp_units else "kg"
    b_key = "bone_mass_lbs" if imp_units else "bone_mass_kg"
    iw_key = "ideal_weight_lbs" if imp_units else "ideal_weight_kg"

    sensors = [
        (w_key, "Weight", w_unit, "weight", "mdi:scale-bathroom", "measurement"),
        ("bmi", "BMI", "kg/m2", "", "mdi:human-male-height", "measurement"),
        ("bmi_status", "BMI Status", "", "", "mdi:tag-outline", ""),
        ("body_fat_pct", "Body Fat", "%", "", "mdi:percent", "measurement"),
        ("body_fat_status", "Body Fat Status", "", "", "mdi:tag-outline", ""),
        ("muscle_pct", "Body Muscle", "%", "", "mdi:arm-flex", "measurement"),
        ("skeletal_muscle_pct", "Skeletal Muscle", "%", "", "mdi:dumbbell", "measurement"),
        ("water_pct", "Body Water", "%", "", "mdi:water-percent", "measurement"),
        (b_key, "Bone Mass", w_unit, "weight", "mdi:bone", "measurement"),
        ("protein_pct", "Protein", "%", "", "mdi:food-steak", "measurement"),
        ("visceral_fat", "Visceral Fat", "", "", "mdi:stomach", "measurement"),
        ("visceral_fat_status", "Visceral Fat Status", "", "", "mdi:tag-outline", ""),
        ("bmr_kcal", "BMR", "kcal", "", "mdi:fire", "measurement"),
        ("metabolic_age", "Metabolic Age", "years", "", "mdi:calendar-account", "measurement"),
        (iw_key, "Ideal Weight", w_unit, "weight", "mdi:target", "measurement"),
    ]
    for key, label, unit, dev_cls, icon, s_cls in sensors:
        cfg = {
            "name": f"{uname} {label}",
            "unique_id": f"s3lite_{uid}_{key}",
            "state_topic": state_topic,
            "value_template": f"{{{{ value_json.{key} }}}}",
            "icon": icon,
            "device": {
                "identifiers": [f"s3lite_user_{uid}"],
                "name": f"Picooc S3 Lite ({uname})",
                "manufacturer": "Picooc / S3LiteScale",
                "model": "S3 Lite BIA Profile",
            },
        }
        if unit:
            cfg["unit_of_measurement"] = unit
        if dev_cls:
            cfg["device_class"] = dev_cls
        if s_cls:
            cfg["state_class"] = s_cls
        topic = f"homeassistant/sensor/s3lite_{uid}_{key}/config"
        client.publish(topic, json.dumps(cfg), retain=True)


def process_and_publish(client, profiles, user, weight_kg, raw_imp, now_ts, reason):
    anchor_w = int(user.get("anchor_weight") or 0)
    h_cm = get_profile_height_cm(user)
    metrics = analyze(user["sex"], user["age"], h_cm, weight_kg, raw_imp, anchor_w)
    metrics["user_id"] = user["id"]
    metrics["user_name"] = user["name"]
    metrics["match_reason"] = reason
    metrics["meas_utc"] = now_ts

    w10 = round(weight_kg * 10.0)
    if anchor_w <= 0 or w10 >= (anchor_w + 2) * 10 or w10 < (anchor_w - 1) * 10:
        user["anchor_weight"] = int(weight_kg)
    user["last_weight"] = weight_kg
    if raw_imp > 0:
        user["last_imp"] = smooth_impedance(raw_imp)
    user["last_ts"] = now_ts
    save_profiles(profiles)

    state_topic = f"{BASE_TOPIC}/{user['id']}/state"
    client.publish(state_topic, json.dumps(metrics), retain=True)
    print(f"Published for {user['name']} ({reason}): {metrics['weight_kg']} kg, {metrics['body_fat_pct']}% fat")

    os_topic = user.get("openscale_topic", "")
    if os_topic:
        os_payload = {
            "date": now_ts * 1000,
            "weight": metrics["weight_kg"],
            "fat": metrics["body_fat_pct"],
            "water": metrics["water_pct"],
            "muscle": metrics["muscle_pct"],
            "bone": metrics["bone_mass_kg"],
        }
        client.publish(os_topic, json.dumps(os_payload), retain=False)


def notify_ambiguous(payload):
    if not AMBIGUOUS_WEBHOOK:
        return
    try:
        req = urllib.request.Request(
            AMBIGUOUS_WEBHOOK,
            data=json.dumps(payload).encode("utf-8"),
            headers={"Content-Type": "application/json"},
            method="POST",
        )
        urllib.request.urlopen(req, timeout=3)
    except Exception as exc:
        print(f"Webhook notify failed: {exc}")


def on_connect(client, userdata, flags, reason_code, properties=None):
    print(f"Connected to MQTT ({reason_code}), subscribing to {RAW_TOPIC} and {ASSIGN_TOPIC}")
    client.subscribe(RAW_TOPIC)
    client.subscribe(ASSIGN_TOPIC)
    for user in userdata["profiles"]:
        publish_ha_user_discovery(client, user)


def on_message(client, userdata, msg):
    profiles = load_profiles()
    userdata["profiles"] = profiles

    if msg.topic == ASSIGN_TOPIC:
        pending = userdata.get("last_unassigned")
        if not pending:
            print("No pending unassigned measurement to assign")
            return
        try:
            cmd = json.loads(msg.payload.decode("utf-8"))
            target_id = str(cmd.get("user_id", "")).strip()
        except Exception as exc:
            print(f"Bad assign payload: {exc}")
            return
        if target_id in ("", "guest", "ignore"):
            userdata["last_unassigned"] = None
            print("Pending weigh-in discarded as guest")
            return
        user = next((p for p in profiles if p["id"] == target_id), None)
        if not user:
            print(f"Unknown user_id in assign: {target_id}")
            return
        process_and_publish(
            client, profiles, user,
            pending["weight_kg"], pending["impedance_ohm"], pending["meas_utc"],
            "manual_assign"
        )
        userdata["last_unassigned"] = None
        return

    try:
        raw = json.loads(msg.payload.decode("utf-8"))
        weight_kg = float(raw["weight_kg"])
        raw_imp = int(raw.get("impedance_ohm", 0))
    except Exception as exc:
        print(f"Bad payload: {exc}")
        return

    now_ts = int(raw.get("meas_utc") or time.time())
    user, reason = match_user(profiles, weight_kg, raw_imp)

    if not user:
        ambiguous_payload = {
            "reason": reason,
            "weight_kg": weight_kg,
            "weight_lbs": round(weight_kg * 2.20462262, 1),
            "impedance_ohm": raw_imp,
            "meas_utc": now_ts,
            "candidates": [p["id"] for p in profiles],
        }
        userdata["last_unassigned"] = ambiguous_payload
        client.publish(AMBIGUOUS_TOPIC, json.dumps(ambiguous_payload), retain=False)
        notify_ambiguous(ambiguous_payload)
        print(f"Unassigned weigh-in ({reason}): {weight_kg} kg, {raw_imp} Ohm")
        return

    userdata["last_unassigned"] = None
    process_and_publish(client, profiles, user, weight_kg, raw_imp, now_ts, reason)


def main():
    profiles = load_profiles()
    userdata = {"profiles": profiles, "last_unassigned": None}
    cb_api = getattr(mqtt, "CallbackAPIVersion", None)
    client = mqtt.Client(cb_api.VERSION2, userdata=userdata) if cb_api else mqtt.Client(userdata=userdata)

    if MQTT_USER:
        client.username_pw_set(MQTT_USER, MQTT_PASS)
    client.on_connect = on_connect
    client.on_message = on_message
    client.connect(MQTT_HOST, MQTT_PORT, 60)
    client.loop_forever()


if __name__ == "__main__":
    main()
