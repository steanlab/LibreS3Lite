#!/usr/bin/env python3
"""
Picooc S3 Lite (LibreS3Lite): Body Composition (BIA) Reference Calculator
Reverse-engineered from libPicooc.so (White/European algorithm branch).
Supports metric (kg, cm) and imperial (lbs, inches or ft-in strings like 5'9").
"""

import argparse
import datetime
import json
import re


def calc_age_from_birthdate(birth_date_str: str, today: datetime.date = None) -> int:
    ref = today or datetime.date.today()
    dob = datetime.date.fromisoformat(str(birth_date_str).strip())
    years = ref.year - dob.year - ((ref.month, ref.day) < (dob.month, dob.day))
    if years <= 0 or years > 120:
        raise ValueError(f"Computed age out of range (1..120): {years}")
    return years


def parse_height_cm(value, imperial: bool = False) -> float:
    """Parse height in cm, or ft-in / inches when imperial=True."""
    if value is None or isinstance(value, bool):
        raise ValueError("Height must be a positive number or ft-in string")
    if isinstance(value, (int, float)):
        height_cm = float(value) * 2.54 if imperial else float(value)
    else:
        s = str(value).strip().lower().replace('"', "").replace("in", "")
        if not s:
            raise ValueError("Height cannot be empty")
        m = re.match(r"^(\d+(?:\.\d+)?)\s*(?:'|ft|-|\s)\s*(\d+(?:\.\d+)?)$", s)
        if m:
            feet = float(m.group(1))
            inches = float(m.group(2))
            height_cm = (feet * 12.0 + inches) * 2.54
        else:
            s_clean = s.replace("'", "").replace("ft", "").strip()
            num = float(s_clean)
            height_cm = num * 2.54 if imperial else num
    if height_cm <= 0:
        raise ValueError(f"Height must be positive, got {height_cm}")
    return height_cm


def format_ft_in(height_cm: float) -> str:
    total_in = round(height_cm / 2.54)
    return f"{total_in // 12}'{total_in % 12}\""


def smooth_impedance(raw_imp: int) -> int:
    """Equivalent to WeightingDirect.getRRR() for a single fresh measurement."""
    if raw_imp <= 0:
        return 0
    return int((raw_imp / 10.0) + 0.5) * 10


def calc_fat_reference(sex: int, age: int, imp: int, height_cm: float, weight_kg: float, anchor_weight: int) -> float:
    if imp <= 0 or weight_kg <= 0:
        return 0.0

    def clamp_fat(val: float) -> float:
        if sex == 1:
            return min(max(val, 5.0), 62.2) if val >= 5.0 else val
        return min(max(val, 6.0), 68.7) if val >= 6.0 else val

    if age <= 15:
        ffm = 0.406 * (height_cm ** 2) / imp + 0.0558 * height_cm + 0.36 * weight_kg + (-5.92 if sex == 1 else -6.48)
        return clamp_fat((weight_kg - ffm) / weight_kg * 100.0)

    def ffm_16_50() -> float:
        c_const = 9.28 if sex == 1 else 10.985
        c_imp = 0.495 if sex == 1 else 0.515
        c_base = 0.7335 if sex == 1 else 0.7785
        d2 = (c_const - 0.0767 * height_cm + 0.0635 * age) / anchor_weight + c_base
        d0 = d2 - (c_imp * (height_cm ** 2)) / (imp * weight_kg) + 1.732e-5 * imp - 0.01 * imp / weight_kg
        return (1.0 - d0) * weight_kg

    def ffm_60_plus() -> float:
        if sex == 1:
            return 0.499 * (height_cm ** 2) / imp + 0.134 * weight_kg + 15.229
        return (
            0.45954 * (height_cm ** 2) / imp
            + 0.204 * weight_kg
            + 0.05113 * height_cm
            + 0.00667 * imp
            - 0.04233 * age
            - 2.66775
        )

    if age <= 50:
        ffm = ffm_16_50()
    elif age <= 60:
        ffm = ((60 - age) * ffm_16_50() + (age - 50) * ffm_60_plus()) / 10.0
    else:
        ffm = ffm_60_plus()

    return clamp_fat((weight_kg - ffm) / weight_kg * 100.0)


def select_constant_r(sex: int, age: int, imp: int, bmi: float, fat_ref: float) -> int:
    bmi10 = round(bmi * 10.0)
    fat10 = round(fat_ref * 10.0)
    high_fat = fat10 >= 290
    high_bmi = bmi10 > 249

    if age <= 50:
        if sex == 1:
            if high_fat:
                if high_bmi:
                    table = [(700, 19), (650, 20), (600, 21), (550, 22), (500, 23)]
                    return next((v for thr, v in table if imp >= thr), 25)
                table = [(700, 20), (650, 21), (600, 22), (550, 23), (500, 24)]
                return next((v for thr, v in table if imp >= thr), 25)
            else:
                if high_bmi:
                    table = [(700, 27), (650, 28), (600, 29), (550, 30), (500, 24)]
                    return next((v for thr, v in table if imp >= thr), 31)
                table = [(700, 28), (650, 29), (600, 30), (550, 31), (500, 33)]
                return next((v for thr, v in table if imp >= thr), 35)
        else:
            if high_fat:
                if high_bmi:
                    table = [(700, 25), (650, 26), (600, 27), (550, 28), (500, 29), (400, 30)]
                    return next((v for thr, v in table if imp >= thr), 31)
                table = [(700, 26), (650, 27), (600, 28), (550, 29), (500, 30)]
                return next((v for thr, v in table if imp >= thr), 31)
            else:
                if high_bmi:
                    table = [(700, 33), (650, 34), (600, 35), (550, 36), (500, 37)]
                    return next((v for thr, v in table if imp >= thr), 38)
                table = [(700, 32), (650, 34), (600, 35), (550, 36), (500, 37)]
                return next((v for thr, v in table if imp >= thr), 38)
    else:
        if sex == 1:
            if high_fat:
                if high_bmi:
                    table = [(700, 25), (650, 26), (600, 27), (550, 28), (500, 29)]
                    return next((v for thr, v in table if imp >= thr), 30)
                table = [(700, 29), (650, 31), (600, 30), (550, 28), (500, 24)]
                return next((v for thr, v in table if imp >= thr), 30)
            else:
                if high_bmi:
                    table = [(700, 33), (650, 34), (600, 35), (550, 36), (500, 37), (400, 37)]
                    return next((v for thr, v in table if imp >= thr), 38)
                table = [(700, 33), (650, 34), (600, 35), (550, 36), (500, 37), (400, 38)]
                return next((v for thr, v in table if imp >= thr), 41)
        else:
            if high_fat:
                if high_bmi:
                    table = [(700, 25), (650, 26), (600, 27), (550, 28), (500, 29)]
                    return next((v for thr, v in table if imp >= thr), 30)
                table = [(700, 29), (650, 31), (600, 33), (550, 35), (500, 36), (400, 37)]
                return next((v for thr, v in table if imp >= thr), 38)
            else:
                if high_bmi:
                    table = [(700, 33), (650, 34), (600, 35), (550, 36), (500, 37)]
                    return next((v for thr, v in table if imp >= thr), 39)
                table = [(700, 33), (650, 34), (600, 35), (550, 36), (500, 37), (400, 38)]
                return next((v for thr, v in table if imp >= thr), 41)


def calc_body_fat(sex: int, age: int, imp: int, height_cm: float, weight_kg: float, anchor_weight: int = 0) -> float:
    if imp <= 0 or weight_kg <= 0:
        return 0.0
    aw = anchor_weight if anchor_weight > 0 else max(1, int(weight_kg))
    bmi = weight_kg / ((height_cm / 100.0) ** 2)
    fat_ref = calc_fat_reference(sex, age, imp, height_cm, weight_kg, aw)
    if age < 16:
        return round(fat_ref, 1)

    c_r = select_constant_r(sex, age, imp, bmi, fat_ref)
    c_const = 9.28 if sex == 1 else 10.985
    c_imp = 0.495 if sex == 1 else 0.515
    c_base = 0.7335 if sex == 1 else 0.7785

    fat_ratio = (
        c_base
        + (c_const - 0.0767 * height_cm + 0.0635 * age) / aw
        - (c_imp * (height_cm ** 2)) / (imp * weight_kg)
        + 1.732e-5 * imp
        - (c_r / 1e8) * (imp ** 2)
    )
    fat = fat_ratio * 100.0

    if sex == 1:
        fat = min(max(fat, 2.4), 62.2)
    else:
        fat = min(max(fat, 3.6), 68.7)
    return round(fat, 1)


def calc_water_pct(sex: int, age: int, imp: int, height_cm: float, weight_kg: float, body_fat: float) -> float:
    if imp <= 0 or weight_kg <= 0:
        return 0.0
    if age < 16:
        return round((100.0 - body_fat) * (0.83 if sex == 1 else 0.79), 1)
    tbw = 0.3674 * (height_cm ** 2) / imp + 0.17531 * weight_kg - 0.11 * age + 2.83 * sex + 6.53
    pct = (tbw / weight_kg) * 100.0
    cap = 73.8 if sex == 1 else 72.8
    return round(min(pct, cap), 1)


def calc_bone_mass_kg(sex: int, weight_kg: float, body_fat: float) -> float:
    ffm = weight_kg * (1.0 - body_fat / 100.0)
    if sex == 1:
        bone = 0.05 * ffm + 0.00237 * weight_kg
    else:
        bone = 0.0868 * ffm - 0.02085 * weight_kg
    return round(bone, 2)


def calc_skeletal_muscle_pct(sex: int, age: int, imp: int, height_cm: float, weight_kg: float) -> float:
    if age < 18 or imp <= 0 or weight_kg <= 0:
        return 0.0
    if sex == 1:
        smm = 0.3315 * (height_cm ** 2) / imp + 0.119 * weight_kg - 0.0355 * age + 4.4509
        lo, hi = 20.1, 70.1
    else:
        smm = 0.3475 * (height_cm ** 2) / imp + 0.0778 * weight_kg - 0.0355 * age + 3.1369
        lo, hi = 15.1, 68.1
    pct = (smm / weight_kg) * 100.0
    return round(min(max(pct, lo), hi), 1)


def calc_visceral_fat(age: int, imp: int, bmi: float) -> int:
    if imp <= 0 or bmi <= 0:
        return 0
    raw = int((940.0 * (10.0 * bmi) + 31.0 * imp + 1049.0 * age - 210772.0) / 1000.0)
    raw = max(0, min(raw, 65535))
    raw -= raw % 10
    return min(raw // 10, 29) + 1


def calc_bmr(sex: int, age: int, height_cm: float, weight_kg: float, body_fat: float) -> int:
    ffm = weight_kg * (1.0 - body_fat / 100.0)
    fm = weight_kg * body_fat / 100.0
    bmi = weight_kg / ((height_cm / 100.0) ** 2)

    if sex == 1:
        if age <= 3:
            bmr1 = 28.2 * weight_kg + 8.59 * height_cm - 371.0
        elif age <= 10:
            bmr1 = 15.1 * weight_kg + 3.13 * height_cm + 306.0
        elif age <= 17:
            bmr1 = 15.6 * weight_kg + 2.66 * height_cm + 299.0
        elif age <= 30:
            bmr1 = 14.4 * weight_kg + 3.13 * height_cm + 113.0
        elif age <= 60:
            bmr1 = 11.4 * weight_kg + 5.41 * height_cm - 137.0
        else:
            bmr1 = 11.4 * weight_kg + 5.41 * height_cm - 256.0
    else:
        if age <= 3:
            bmr1 = 30.4 * weight_kg + 7.03 * height_cm - 287.0
        elif age <= 10:
            bmr1 = 15.9 * weight_kg + 2.10 * height_cm + 349.0
        elif age <= 17:
            bmr1 = 9.4 * weight_kg + 2.49 * height_cm + 462.0
        elif age <= 30:
            bmr1 = 10.4 * weight_kg + 6.15 * height_cm - 282.0
        elif age <= 60:
            bmr1 = 8.18 * weight_kg + 5.02 * height_cm - 11.6
        else:
            bmr1 = 8.52 * weight_kg + 4.21 * height_cm + 10.7

    if bmi <= 18.5:
        bmr2 = (0.08961 * ffm + 0.05662 * fm + 0.667) * 1000.0 / 4.184
    elif bmi <= 25.0:
        c = 4.513 if sex == 1 else 3.634
        bmr2 = (0.0455 * ffm + 0.0278 * fm - 0.01291 * age + c) * 1000.0 / 4.184
    elif bmi <= 30.0:
        c = 4.858 if sex == 1 else 3.928
        bmr2 = (0.03776 * ffm + 0.03013 * fm - 0.01196 * age + c) * 1000.0 / 4.184
    else:
        c = 3.626 if sex == 1 else 2.818
        bmr2 = (0.05685 * ffm + 0.04022 * fm - 0.01402 * age + c) * 1000.0 / 4.184

    bmr_avg = int(round((bmr1 + bmr2) * 0.5))
    bmr_katch = int(round(21.6 * ffm + 370.0))
    return max(bmr_avg, bmr_katch)


def calc_ideal_bmr(sex: int, age: int, weight_kg: float) -> int:
    if age <= 9:
        val = weight_kg * (42.48 if sex == 1 else 40.176)
    elif age <= 12:
        val = weight_kg * (35.136 if sex == 1 else 33.264)
    elif age <= 15:
        val = weight_kg * (29.52 if sex == 1 else 27.936)
    elif age <= 19:
        if sex == 1:
            val = (weight_kg * 26.352) if weight_kg <= 73.5 else (17.5 * weight_kg + 651.0)
        else:
            val = weight_kg * 24.192
    elif age <= 24:
        if sex == 1:
            val = (weight_kg * 24.048) if weight_kg <= 78.6 else (15.3 * weight_kg + 679.0)
        else:
            val = weight_kg * 23.328
    elif age <= 29:
        if sex == 1:
            val = (weight_kg * 22.896) if weight_kg <= 89.4 else (15.3 * weight_kg + 679.0)
        else:
            val = weight_kg * 22.032
    elif age <= 34:
        if sex == 1:
            val = (weight_kg * 22.896) if weight_kg <= 77.8 else (11.6 * weight_kg + 879.0)
        else:
            val = weight_kg * 22.032
    elif age <= 54:
        if sex == 1:
            val = (weight_kg * 22.176) if weight_kg <= 83.1 else (11.6 * weight_kg + 879.0)
        else:
            val = weight_kg * 21.168
    elif age <= 69:
        if sex == 1:
            val = (weight_kg * 21.744) if weight_kg <= 86.7 else (11.6 * weight_kg + 879.0)
        else:
            val = weight_kg * 20.736
    else:
        val = weight_kg * (20.88 if sex == 1 else 20.736)
    return int(round(val))


def calc_metabolic_age(sex: int, age: int, bmr: int, weight_kg: float) -> int:
    if age < 18:
        return age
    ideal = float(calc_ideal_bmr(sex, age, weight_kg))
    if age <= 25:
        if bmr >= ideal:
            return age
        low_thr = 0.9 if sex == 1 else 0.95
        if bmr >= low_thr * ideal:
            shift = int(round(3.0 - 2.0 * (bmr - low_thr * ideal) / (ideal - low_thr * ideal)))
        elif bmr >= 0.5 * ideal:
            shift = int(round(7.0 - 4.0 * (bmr - 0.5 * ideal) / (low_thr * ideal - 0.5 * ideal)))
        else:
            shift = 5 if sex == 1 else 8
        return age + shift

    hi_mul = 1.15 if sex == 1 else 1.10
    mid_mul = 1.10 if sex == 1 else 1.07
    low_mul = 0.90 if sex == 1 else 0.95
    if bmr >= hi_mul * ideal:
        return age - 3
    if bmr >= mid_mul * ideal:
        shift = int(round(1.0 + (bmr - mid_mul * ideal) / (hi_mul * ideal - mid_mul * ideal)))
        return age - shift
    if bmr >= ideal:
        return age
    if bmr >= low_mul * ideal:
        shift = int(round(4.0 - 3.0 * (bmr - low_mul * ideal) / (ideal - low_mul * ideal)))
        return age + shift
    if bmr >= 0.5 * ideal:
        shift = int(round(8.0 - 4.0 * (bmr - 0.5 * ideal) / (low_mul * ideal - 0.5 * ideal)))
        return age + shift
    return age + 9


def calc_ideal_weight_kg(sex: int, age: int, height_cm: float) -> float:
    if age >= 61:
        ideal = (0.59 * height_cm - 44.3) if sex == 1 else (0.51 * height_cm - 30.4)
    elif age >= 16:
        ideal = ((height_cm - 152.4) * 1.01 + 48.9) if sex == 1 else ((height_cm - 152.4) * 0.956 + 45.4)
    else:
        ideal = 21.5 * ((height_cm / 100.0) ** 2)
    return round(max(10.0, ideal), 1)


def grade_bmi(bmi: float) -> str:
    if bmi < 18.5:
        return "Low"
    if bmi <= 25.0:
        return "Normal"
    if bmi <= 30.0:
        return "High"
    return "Obese"


def grade_visceral_fat(vf: int) -> str:
    if vf <= 9:
        return "Normal"
    if vf <= 14:
        return "High"
    return "Very High"


def grade_body_fat(sex: int, age: int, fat_pct: float) -> str:
    if fat_pct <= 0:
        return "Unknown"
    if sex == 1:
        k = 0 if age < 30 else (1 if age < 40 else (2 if age < 50 else (3 if age <= 60 else 4)))
        thr = [5.0, 10.1 + k, 15.1 + k, 20.1 + k, 25.1 + k]
    else:
        k = 0 if age < 30 else (1 if age < 40 else (2 if age < 50 else 3))
        thr = [5.0, 19.1 + k, 24.1 + k, 29.1 + k, 34.1 + k]
    if fat_pct < thr[1]:
        return "Low"
    if fat_pct < thr[2]:
        return "Optimal"
    if fat_pct < thr[3]:
        return "Normal"
    if fat_pct < thr[4]:
        return "High"
    return "Very High"


def analyze(sex: int, age: int, height_cm: float, weight_kg: float, raw_imp: int, anchor_weight: int = 0) -> dict:
    if sex not in (0, 1):
        raise ValueError(f"sex must be 1 (Male) or 0 (Female), got {sex}")
    if age <= 0 or age > 120:
        raise ValueError(f"age must be in 1..120, got {age}")
    if height_cm <= 0:
        raise ValueError(f"height_cm must be positive, got {height_cm}")
    if weight_kg <= 0:
        raise ValueError(f"weight_kg must be positive, got {weight_kg}")
    if raw_imp < 0:
        raise ValueError(f"raw_imp cannot be negative, got {raw_imp}")

    imp = smooth_impedance(raw_imp)
    bmi = weight_kg / ((height_cm / 100.0) ** 2)
    ideal_weight_kg = calc_ideal_weight_kg(sex, age, height_cm)

    base = {
        "weight_kg": round(weight_kg, 1),
        "weight_lbs": round(weight_kg * 2.20462262, 1),
        "height_cm": round(height_cm, 1),
        "height_ft_in": format_ft_in(height_cm),
        "raw_imp_ohm": raw_imp,
        "smoothed_imp_ohm": imp,
        "bmi": round(bmi, 1),
        "bmi_status": grade_bmi(bmi),
        "ideal_weight_kg": ideal_weight_kg,
        "ideal_weight_lbs": round(ideal_weight_kg * 2.20462262, 1),
    }

    if imp <= 0:
        base.update({
            "body_fat_pct": None,
            "body_fat_status": "No BIA",
            "muscle_pct": None,
            "skeletal_muscle_pct": None,
            "water_pct": None,
            "bone_mass_kg": None,
            "bone_mass_lbs": None,
            "protein_pct": None,
            "visceral_fat": None,
            "visceral_fat_status": "No BIA",
            "bmr_kcal": None,
            "metabolic_age": None,
            "lean_body_mass_kg": None,
            "lean_body_mass_lbs": None,
        })
        return base

    fat = calc_body_fat(sex, age, imp, height_cm, weight_kg, anchor_weight)
    water = calc_water_pct(sex, age, imp, height_cm, weight_kg, fat)
    bone_kg = calc_bone_mass_kg(sex, weight_kg, fat)
    bone_pct = (bone_kg / weight_kg) * 100.0
    muscle_pct = round(100.0 - fat - bone_pct, 1)
    protein_pct = round(100.0 - fat - water - bone_pct, 1)
    skeletal_muscle_pct = calc_skeletal_muscle_pct(sex, age, imp, height_cm, weight_kg)
    visceral = calc_visceral_fat(age, imp, bmi)
    bmr = calc_bmr(sex, age, height_cm, weight_kg, fat)
    metabolic_age = calc_metabolic_age(sex, age, bmr, weight_kg)
    ffm = round(weight_kg * (1.0 - fat / 100.0), 1)

    base.update({
        "body_fat_pct": fat,
        "body_fat_status": grade_body_fat(sex, age, fat),
        "muscle_pct": muscle_pct,
        "skeletal_muscle_pct": skeletal_muscle_pct,
        "water_pct": water,
        "bone_mass_kg": bone_kg,
        "bone_mass_lbs": round(bone_kg * 2.20462262, 2),
        "protein_pct": protein_pct,
        "visceral_fat": visceral,
        "visceral_fat_status": grade_visceral_fat(visceral),
        "bmr_kcal": bmr,
        "metabolic_age": metabolic_age,
        "lean_body_mass_kg": ffm,
        "lean_body_mass_lbs": round(ffm * 2.20462262, 1),
    })
    return base


if __name__ == "__main__":
    p = argparse.ArgumentParser(description="Picooc S3 Lite (LibreS3Lite) BIA Reference Calculator")
    p.add_argument("--sex", type=int, required=True, help="1=Male, 0=Female")
    p.add_argument("--age", type=int, default=0, help="Age in years (or use --birth-date)")
    p.add_argument("--birth-date", type=str, default="", help="Optional YYYY-MM-DD birth date")
    p.add_argument("--height", type=str, required=True, help="cm, or inches / ft-in (e.g. 5'9\") with --imperial")
    p.add_argument("--weight", type=float, required=True, help="Weight in kg (or lbs with --imperial)")
    p.add_argument("--imp", type=int, required=True, help="Raw impedance in Ohm (0 for weight-only)")
    p.add_argument("--anchor", type=int, default=0, help="Optional persisted anchor weight (kg)")
    p.add_argument("--imperial", action="store_true", help="Treat --height as inches/ft-in and --weight as lbs")
    p.add_argument("--json", action="store_true", help="Print JSON output")
    args = p.parse_args()

    age_val = calc_age_from_birthdate(args.birth_date) if args.birth_date else args.age
    h_cm = parse_height_cm(args.height, args.imperial)
    w_kg = args.weight / 2.20462262 if args.imperial else args.weight
    res = analyze(args.sex, age_val, h_cm, w_kg, args.imp, args.anchor)
    if args.json:
        print(json.dumps(res, indent=2))
    else:
        for k, v in res.items():
            print(f"{k:22s}: {v}")
