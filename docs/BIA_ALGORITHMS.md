# Picooc S3 Lite: Body Composition (BIA) Equations & Reference Stack

This document specifies the body composition calculation pipeline used by `LibreS3Lite` (`scripts/picooc_bia.py`, `scripts/mqtt_bia_bridge.py`, and `examples/home_assistant_package.yaml`) for the European/White profile branch. Because the Picooc S3 Lite hardware transmits **only raw weight (`0.1 kg`) and raw foot-to-foot 50 kHz impedance (`1 Ohm`)** over `UART0`, these equations allow a local server or Home Assistant instance to compute all 10 body composition metrics completely offline.

---

## 1. Input Parameters & Pre-Processing

| Variable | Meaning | Notes |
|---|---|---|
| `sex` | Biological sex | **`1` = Male**, **`0` = Female** |
| `age` | Age in years | Integer years (`>= 16` for adult water, `>= 18` for skeletal muscle) |
| `height_cm` | Height in **cm** | Imperial `ft-in` inputs (such as `5'9"`) convert via `1 in = 2.54 cm` |
| `weight_kg` | Weight in **kg** | Raw scale value `Weight / 10.0` (`1 kg = 2.20462262 lb`) |
| `raw_imp` | Raw impedance in **Ohm** | Raw scale value `IMP` (50 kHz foot-to-foot, `0` indicates weight-only without BIA) |

### 1.1 Impedance Smoothing
For a standalone measurement, raw impedance $R_{\text{raw}}$ (in $\Omega$) is rounded to the nearest $10\ \Omega$:

$$R = \left\lfloor \frac{R_{\text{raw}}}{10.0} + 0.5 \right\rfloor \times 10$$

If a prior valid measurement for the same user exists within **10 minutes** with $|\Delta W| \le 1.0\text{ kg}$ and $|\Delta R_{\text{raw}}| < 10\ \Omega$, reusing the previous smoothed impedance reduces noise across back-to-back weigh-ins. When `raw_imp <= 0`, `analyze()` computes weight, BMI, and ideal weight while returning `None` for all BIA-dependent metrics.

### 1.2 Anchor Weight
A per-user `anchor_weight` (integer kg) stabilizes day-to-day body fat readings. If $\text{round}(W \times 10)$ falls inside $[(\text{anchorWeight} - 1) \times 10, (\text{anchorWeight} + 2) \times 10)$, the persisted `anchor_weight` is kept. Otherwise, `anchor_weight = (int)weight_kg`.

---

## 2. Exact Mathematical Equations

Notation: $W$ = `weight_kg`, $H$ = `height_cm`, $R$ = `smoothed_imp`, $A$ = `age`, $S$ = `sex` ($S \in \{0, 1\}$), and $W_a$ = `anchor_weight`.

### 2.1 Body Mass Index (BMI)
$$\text{BMI} = \frac{W}{(H / 100)^2}$$

### 2.2 Reference Body Fat %
Used both for pediatric/elderly ranges and to select the $c_R$ impedance-squared coefficient in adults.

For **pediatric (`A <= 15`)**:
$$\text{FFM} = 0.406 \frac{H^2}{R} + 0.0558 H + 0.36 W + c_0, \quad c_0 = \begin{cases} -5.92 & S = 1 \\ -6.48 & S = 0 \end{cases}$$

For **adults (`16 <= A <= 50`)**:
$$f_{\text{ratio}} = c_{\text{base}} + \frac{c_1 - 0.0767 H + 0.0635 A}{W_a} - \frac{c_2 H^2}{R \cdot W} + 1.732\times 10^{-5} R - 0.01 \frac{R}{W}$$
where Male ($S = 1$) uses $c_{\text{base}} = 0.7335, c_1 = 9.28, c_2 = 0.495$ and Female ($S = 0$) uses $c_{\text{base}} = 0.7785, c_1 = 10.985, c_2 = 0.515$, giving $\text{FFM}_{16..50} = (1.0 - f_{\text{ratio}}) \cdot W$.

For **older adults (`A > 60`)**:
$$\text{FFM}_{60+} = \begin{cases} 0.499 \frac{H^2}{R} + 0.134 W + 15.229 & S = 1 \\ 0.45954 \frac{H^2}{R} + 0.204 W + 0.05113 H + 0.00667 R - 0.04233 A - 2.66775 & S = 0 \end{cases}$$

For **transition (`51 <= A <= 60`)**, FFM is linearly interpolated as $\text{FFM} = \frac{(60 - A)\cdot \text{FFM}_{16..50} + (A - 50)\cdot \text{FFM}_{60+}}{10}$. Finally, $\text{Fat}_{\text{ref}}\% = \frac{W - \text{FFM}}{W} \times 100$, clamped to $[5.0, 62.2]$ (male) or $[6.0, 68.7]$ (female).

### 2.3 Body Fat %
For users aged $\ge 16$, an integer tuning constant $c_R \in [19..41]$ is selected using $\text{HighFat} = (\text{round}(\text{Fat}_{\text{ref}} \times 10) \ge 290)$ and $\text{HighBMI} = (\text{round}(\text{BMI} \times 10) > 249)$:

| Age | Sex | HighFat ($\ge 29\%$) | HighBMI ($> 24.9$) | $R \ge 700$ | $650..699$ | $600..649$ | $550..599$ | $500..549$ | $400..499$ | $< 400$ |
|---|---|---|---|---|---|---|---|---|---|---|
| `<=50` | M | Yes | Yes | 19 | 20 | 21 | 22 | 23 | 25 | 25 |
| `<=50` | M | Yes | No | 20 | 21 | 22 | 23 | 24 | 25 | 25 |
| `<=50` | M | No | Yes | 27 | 28 | 29 | 30 | 24 | 31 | 31 |
| `<=50` | M | No | No | 28 | 29 | 30 | 31 | 33 | 35 | 35 |
| `<=50` | F | Yes | Yes | 25 | 26 | 27 | 28 | 29 | 30 | 31 |
| `<=50` | F | Yes | No | 26 | 27 | 28 | 29 | 30 | 31 | 31 |
| `<=50` | F | No | Yes | 33 | 34 | 35 | 36 | 37 | 38 | 38 |
| `<=50` | F | No | No | 32 | 34 | 35 | 36 | 37 | 38 | 38 |
| `>50` | M | Yes | Yes | 25 | 26 | 27 | 28 | 29 | 30 | 30 |
| `>50` | M | Yes | No | 29 | 31 | 30 | 28 | 24 | 30 | 30 |
| `>50` | M | No | Yes | 33 | 34 | 35 | 36 | 37 | 37 | 38 |
| `>50` | M | No | No | 33 | 34 | 35 | 36 | 37 | 38 | 41 |
| `>50` | F | Yes | Yes | 25 | 26 | 27 | 28 | 29 | 30 | 30 |
| `>50` | F | Yes | No | 29 | 31 | 33 | 35 | 36 | 37 | 38 |
| `>50` | F | No | Yes | 33 | 34 | 35 | 36 | 37 | 39 | 39 |
| `>50` | F | No | No | 33 | 34 | 35 | 36 | 37 | 38 | 41 |

$$\text{Fat}\% = 100 \cdot \left( c_{\text{base}} + \frac{c_1 - 0.0767 H + 0.0635 A}{W_a} - \frac{c_2 H^2}{R \cdot W} + 1.732\times 10^{-5} R - \frac{c_R}{10^8} R^2 \right)$$

Final output is clamped to **$[2.4\%, 62.2\%]$** for males ($S = 1$) and **$[3.6\%, 68.7\%]$** for females ($S = 0$). Lean Body Mass is $\text{FFM}_{\text{kg}} = W \cdot (1 - \text{Fat}\%/100)$.

### 2.4 Total Body Water %
For `A < 16`, $\text{Water}\% = (100 - \text{Fat}\%) \times (0.83 \text{ if } S=1 \text{ else } 0.79)$. For `A >= 16`:

$$\text{TBW}_{\text{kg}} = 0.3674 \frac{H^2}{R} + 0.17531 W - 0.11 A + 2.83 S + 6.53$$
$$\text{Water}\% = \min\left(\frac{\text{TBW}_{\text{kg}}}{W} \times 100, c_{\text{cap}}\right), \quad c_{\text{cap}} = \begin{cases} 73.8\% & S = 1 \\ 72.8\% & S = 0 \end{cases}$$

### 2.5 Bone Mass, Total Muscle %, and Protein %
$$\text{Bone}_{\text{kg}} = \begin{cases} 0.05 \cdot \text{FFM}_{\text{kg}} + 0.00237 \cdot W & S = 1 \text{ (Male)} \\ 0.0868 \cdot \text{FFM}_{\text{kg}} - 0.02085 \cdot W & S = 0 \text{ (Female)} \end{cases}$$
$$\text{Bone}\% = \frac{\text{Bone}_{\text{kg}}}{W} \times 100, \quad \text{Muscle}\% = 100 - \text{Fat}\% - \text{Bone}\%, \quad \text{Protein}\% = 100 - \text{Fat}\% - \text{Water}\% - \text{Bone}\%$$

### 2.6 Skeletal Muscle % (`A >= 18`)
Returns `0.0` if `A < 18`. Male ($S = 1$) uses $\text{SMM}_{\text{kg}} = 0.3315 \frac{H^2}{R} + 0.119 W - 0.0355 A + 4.4509$ clamped to $[20.1\%, 70.1\%]$, while Female ($S = 0$) uses $\text{SMM}_{\text{kg}} = 0.3475 \frac{H^2}{R} + 0.0778 W - 0.0355 A + 3.1369$ clamped to $[15.1\%, 68.1\%]$, giving $\text{SkeletalMuscle}\% = \frac{\text{SMM}_{\text{kg}}}{W} \times 100$.

### 2.7 Visceral Fat Index
$$\text{raw} = \left\lfloor \frac{9400 \cdot \text{BMI} + 31 R + 1049 A - 210772}{1000} \right\rfloor$$
$$\text{VisceralFat} = \min\left(\left\lfloor \frac{\max(0, \min(\text{raw}, 65535))}{10} \right\rfloor, 29\right) + 1 \quad \in [1..30]$$

### 2.8 Basal Metabolic Rate (BMR)
$$\text{BMR} = \max\left(\text{round}\left(\frac{\text{BMR}_1 + \text{BMR}_2}{2}\right), \text{round}(21.6 \cdot \text{FFM} + 370.0)\right)$$

| Age | $\text{BMR}_1$ Male ($S = 1$) | $\text{BMR}_1$ Female ($S = 0$) |
|---|---|---|
| `<= 3` | $28.2 W + 8.59 H - 371.0$ | $30.4 W + 7.03 H - 287.0$ |
| `4..10` | $15.1 W + 3.13 H + 306.0$ | $15.9 W + 2.10 H + 349.0$ |
| `11..17` | $15.6 W + 2.66 H + 299.0$ | $9.4 W + 2.49 H + 462.0$ |
| `18..30` | $14.4 W + 3.13 H + 113.0$ | $10.4 W + 6.15 H - 282.0$ |
| `31..60` | $11.4 W + 5.41 H - 137.0$ | $8.18 W + 5.02 H - 11.6$ |
| `> 60` | $11.4 W + 5.41 H - 256.0$ | $8.52 W + 4.21 H + 10.7$ |

Model 2 ($\text{BMR}_2$) uses Fat Mass $\text{FM} = W \cdot \text{Fat}\%/100$ stratified by BMI and converted from $\text{kJ}$ to $\text{kcal}$ ($\times 1000 / 4.184$):

| BMI Range | Equation ($\times 1000 / 4.184$) |
|---|---|
| `<= 18.5` | $0.08961 \cdot \text{FFM} + 0.05662 \cdot \text{FM} + 0.667$ |
| `18.5..25.0` | $0.0455 \cdot \text{FFM} + 0.0278 \cdot \text{FM} - 0.01291 A + (4.513 \text{ if } S=1 \text{ else } 3.634)$ |
| `25.0..30.0` | $0.03776 \cdot \text{FFM} + 0.03013 \cdot \text{FM} - 0.01196 A + (4.858 \text{ if } S=1 \text{ else } 3.928)$ |
| `> 30.0` | $0.05685 \cdot \text{FFM} + 0.04022 \cdot \text{FM} - 0.01402 A + (3.626 \text{ if } S=1 \text{ else } 2.818)$ |

### 2.9 Ideal BMR & Metabolic Age

| Age | Ideal BMR Male ($S = 1$) | Ideal BMR Female ($S = 0$) |
|---|---|---|
| `<= 9` | $42.48 \cdot W$ | $40.176 \cdot W$ |
| `10..12` | $35.136 \cdot W$ | $33.264 \cdot W$ |
| `13..15` | $29.52 \cdot W$ | $27.936 \cdot W$ |
| `16..19` | $26.352 \cdot W$ ($W \le 73.5$), else $17.5 W + 651$ | $24.192 \cdot W$ |
| `20..24` | $24.048 \cdot W$ ($W \le 78.6$), else $15.3 W + 679$ | $23.328 \cdot W$ |
| `25..29` | $22.896 \cdot W$ ($W \le 89.4$), else $15.3 W + 679$ | $22.032 \cdot W$ |
| `30..34` | $22.896 \cdot W$ ($W \le 77.8$), else $11.6 W + 879$ | $22.032 \cdot W$ |
| `35..54` | $22.176 \cdot W$ ($W \le 83.1$), else $11.6 W + 879$ | $21.168 \cdot W$ |
| `55..69` | $21.744 \cdot W$ ($W \le 86.7$), else $11.6 W + 879$ | $20.736 \cdot W$ |
| `>= 70` | $20.88 \cdot W$ | $20.736 \cdot W$ |

For `A >= 18`, Metabolic Age compares actual $\text{BMR}$ to $\text{IdealBMR}$: for adults `A > 25`, ratios above `1.10 / 1.15` (male) or `1.07 / 1.10` (female) shift chronological age down by `-1` to `-3` years, while lower ratios shift age up by `+1` to `+9` years.

### 2.10 Ideal Weight
For **adults `16 <= A <= 60`**: $(H - 152.4) \cdot 1.01 + 48.9$ for males ($S = 1$) and $(H - 152.4) \cdot 0.956 + 45.4$ for females ($S = 0$). For **older adults `A >= 61`**: $0.59 \cdot H - 44.3$ for males and $0.51 \cdot H - 30.4$ for females.

---

## 3. Healthy Reference Ranges & BodyScore Weights

| Metric | Group / Condition | Thresholds |
|---|---|---|
| **BMI** | International | `< 18.5` Low, `18.5 - 25.0` Normal, `25.0 - 30.0` High, `> 30.0` Obese |
| **Visceral Fat** | International | `1 - 9` Normal, `10 - 14` High, `>= 15` Very High |
| **Bone Mass (Male)** | Adult (`< 65 / 65..95 / > 95 kg`) | `2.7 ± 0.2 kg` / `3.3 ± 0.2 kg` / `3.7 ± 0.2 kg` |
| **Bone Mass (Female)** | Adult (`< 50 / 50..75 / > 75 kg`) | `2.0 ± 0.2 kg` / `2.4 ± 0.2 kg` / `3.0 ± 0.2 kg` |
| **Water % (Male)** | `<31 / 31..39 / 40..49 / 50..60 / >60` | `54-68%` / `52-66%` / `50-64%` / `48-59%` / `47-58%` |
| **Water % (Female)** | `<31 / 31..39 / 40..49 / 50..60 / >60` | `47-58%` / `46-56%` / `45-55%` / `44-54%` / `40-48%` |
| **Body Fat % (Male 20+)** | European (`k = 0,1,2,3,4` per decade) | `[5.0, 10.1+k, 15.1+k, 20.1+k, 25.1+k, 37.1+k]` |
| **Body Fat % (Female 20-49)** | European (`k = 0,1,2` per decade) | `[5.0, 19.1+k, 24.1+k, 29.1+k, 34.1+k, 42.1+k]` |

A 100-point composite BodyScore sums five weighted subscores: **Weight (`29` pts) + Body Fat (`29` pts) + Muscle (`24` pts) + Water (`10` pts) + Bone Mass (`8` pts) = `100` pts**.

---

## 4. Verification Against Official App Measurements

Tested on two real weigh-ins (`sex = 1` Male, `height = 175 cm`, `age = 42`, `smoothed_imp = 520 Ohm`):

| Metric | Official App (`60.5 kg`) | `LibreS3Lite` (`60.5 kg`) | Official App (`60.4 kg`) | `LibreS3Lite` (`60.4 kg`) |
|---|---|---|---|---|
| **BMI** | `19.8` | `19.8` | `19.7` | `19.7` |
| **Body Fat %** | `14.7%` | `14.7%` | `14.6%` | `14.6%` |
| **Body Muscle %** | `80.8%` | `80.8%` | `80.9%` | `80.9%` |
| **Total Body Water %** | `61.1%` | `61.1%` | `61.2%` | `61.2%` |
| **Bone Mass** | `2.7 kg` | `2.7 kg` | `2.7 kg` | `2.7 kg` |
| **Protein %** | `19.7%` | `19.7%` | `19.7%` | `19.7%` |
| **Skeletal Muscle %** | `49.1%` | `49.1%` | `49.1%` | `49.1%` |
| **Visceral Fat Index** | `4` | `4` | `4` | `4` |
| **BMR** | `1534 kcal` | `1534 kcal` | `1533 kcal` | `1533 kcal` |
| **Metabolic Age** | `40` | `40` | `40` | `40` |

---

## 5. Multi-User Auto-Matching

To assign incoming Wi-Fi weigh-ins across household profiles, `scripts/mqtt_bia_bridge.py` filters profiles within **±3.0 kg** of their last reading (or **±1.5 kg** when `weight <= 30.0 kg`). When a single candidate matches by weight and both current and stored impedance values are positive, an optional `IMP_SANITY_TOL` check (default `±150 Ohm`) guards against assigning a guest reading. When multiple users fall into weight range, it narrows to **±1.5 kg** and disambiguates using smoothed impedance within **±50 Ω** and **±20 Ω**. Ambiguous or unknown readings queue in `picooc/s3lite/unassigned` and await confirmation via `picooc/s3lite/assign`.
