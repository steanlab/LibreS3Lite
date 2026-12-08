import datetime
import os
import sys
import types
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "scripts"))

import picooc_bia

if "paho" not in sys.modules:
    paho_mod = types.ModuleType("paho")
    mqtt_mod = types.ModuleType("paho.mqtt")
    client_mod = types.ModuleType("paho.mqtt.client")
    client_mod.Client = object
    paho_mod.mqtt = mqtt_mod
    mqtt_mod.client = client_mod
    sys.modules["paho"] = paho_mod
    sys.modules["paho.mqtt"] = mqtt_mod
    sys.modules["paho.mqtt.client"] = client_mod

import mqtt_bia_bridge


class TestPicoocBia(unittest.TestCase):
    def test_verified_official_reference_measurements(self):
        r1 = picooc_bia.analyze(sex=1, age=42, height_cm=175.0, weight_kg=60.5, raw_imp=520, anchor_weight=60)
        self.assertEqual(r1["bmi"], 19.8)
        self.assertEqual(r1["body_fat_pct"], 14.7)
        self.assertEqual(r1["muscle_pct"], 80.8)
        self.assertEqual(r1["water_pct"], 61.1)
        self.assertEqual(r1["bone_mass_kg"], 2.72)
        self.assertEqual(round(r1["bone_mass_kg"], 1), 2.7)
        self.assertEqual(r1["protein_pct"], 19.7)
        self.assertEqual(r1["skeletal_muscle_pct"], 49.1)
        self.assertEqual(r1["visceral_fat"], 4)
        self.assertEqual(r1["bmr_kcal"], 1534)
        self.assertEqual(r1["metabolic_age"], 40)

        r2 = picooc_bia.analyze(sex=1, age=42, height_cm=175.0, weight_kg=60.4, raw_imp=520, anchor_weight=60)
        self.assertEqual(r2["bmi"], 19.7)
        self.assertEqual(r2["body_fat_pct"], 14.6)
        self.assertEqual(r2["muscle_pct"], 80.9)
        self.assertEqual(r2["water_pct"], 61.2)
        self.assertEqual(r2["bone_mass_kg"], 2.72)
        self.assertEqual(round(r2["bone_mass_kg"], 1), 2.7)
        self.assertEqual(r2["bmr_kcal"], 1533)
        self.assertEqual(r2["metabolic_age"], 40)

    def test_weight_only_without_bia(self):
        res = picooc_bia.analyze(sex=1, age=42, height_cm=175.0, weight_kg=60.5, raw_imp=0)
        self.assertEqual(res["bmi"], 19.8)
        self.assertIsNone(res["body_fat_pct"])
        self.assertIsNone(res["muscle_pct"])
        self.assertIsNone(res["protein_pct"])
        self.assertIsNone(res["visceral_fat"])
        self.assertIsNone(res["bmr_kcal"])
        self.assertEqual(res["body_fat_status"], "No BIA")

    def test_invalid_inputs_raise(self):
        with self.assertRaises(ValueError):
            picooc_bia.analyze(sex=2, age=30, height_cm=175, weight_kg=70, raw_imp=500)
        with self.assertRaises(ValueError):
            picooc_bia.analyze(sex=1, age=30, height_cm=0, weight_kg=70, raw_imp=500)
        with self.assertRaises(ValueError):
            picooc_bia.analyze(sex=1, age=30, height_cm=175, weight_kg=0, raw_imp=500)
        with self.assertRaises(ValueError):
            picooc_bia.parse_height_cm("")

    def test_imperial_height_and_age_from_birthdate(self):
        self.assertAlmostEqual(picooc_bia.parse_height_cm("5'9\"", imperial=True), 175.26, places=2)
        age = picooc_bia.calc_age_from_birthdate("1990-10-20", today=datetime.date(2026, 10, 19))
        self.assertEqual(age, 35)
        age_next = picooc_bia.calc_age_from_birthdate("1990-10-20", today=datetime.date(2026, 10, 20))
        self.assertEqual(age_next, 36)

    def test_bridge_profile_matching_and_validation(self):
        profiles = [
            {"id": "a", "name": "A", "last_weight": 70.0, "last_imp": 500},
            {"id": "b", "name": "B", "last_weight": 70.8, "last_imp": 610},
        ]
        user, reason = mqtt_bia_bridge.match_user(profiles, 70.2, 505)
        self.assertEqual(user["id"], "a")
        self.assertEqual(reason, "impedance_50")

        single = [{"id": "a", "name": "A", "last_weight": 70.0, "last_imp": 500}]
        user2, reason2 = mqtt_bia_bridge.match_user(single, 70.5, 720)
        self.assertIsNone(user2)
        self.assertEqual(reason2, "impedance_mismatch")

        with self.assertRaises(ValueError):
            mqtt_bia_bridge.get_profile_height_cm({"id": "bad"})


if __name__ == "__main__":
    unittest.main()
