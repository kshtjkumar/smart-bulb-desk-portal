# Hardware Bill of Materials (BOM), Wiring Pinouts & Enclosure Specs

Complete hardware guide for the finalized **Matte Black Art Deco V2 Duo** (screwless, support-free wall-mount enclosures + zero-solder or direct-solder wiring).

For exact FDM slicer settings, 15-minute fit-test calibration, and step-by-step physical assembly order, see **[case/PRINT_AND_ASSEMBLY.md](case/PRINT_AND_ASSEMBLY.md)**.

---

## 1. Complete Bill of Materials (BOM)

All optional components are hot-plug safe — firmware boots cleanly if you omit the LED strip, OLED, knob, or bedside ToF pod.

| Component | Exact Spec / Tested Part | Qty | Required? | Power / Bus | Notes |
|---|---|---:|---|---|---|
| **Desk Console MCU (`ESP #2`)** | `ESP32-S3` DevKit (`N16R8`, dual parallel USB-C, `65.0 × 30.0 mm`) *(or classic `ESP32-DevKit` / `ESP32-C3`)* | 1 | **Required** | `5V` USB-C | Runs Tuya bulb LAN control, OLED/Knob UI, schedules, LED strip & cloud feed |
| **Smart Bulb** | Any **Tuya Wi-Fi RGB+CCT Smart Bulb** (`v3.3` / `v3.4` / `v3.5`, tested on Wipro 12.5W `v3.5` Type B) | 1 | **Required** | Mains AC | Must be paired in Smart Life / Tuya Smart once to extract `local_key` |
| **Desk Display** | `0.96"` I2C 4-pin Monochrome OLED (`SSD1306` / `SSD1315` / `SH1106`, `27.5 × 27.5 mm` PCB — tested: GoldenMorning Blue, Robu SKU `617724`) | 1 | Recommended | `3.3V` I2C (`0x3C`/`0x3D`) | **Watch pin order**: SKU `617724` is `GND, VCC, SCL, SDA` (`GND` first!) |
| **Rotary Encoder** | `M274` / `KY-040` 360° Rotary Encoder Module with push switch (`19 × 32 mm` PCB, `M7` collar, `6.0 mm` D-shaft, `90°` pins — Robu SKU `11517`) | 1 | Recommended | `3.3V` (`+` pin!) | **NEVER connect `+` to `5V`** — protects ESP32-S3 `3.3V` GPIOs |
| **Bedside Pod MCU (`ESP #1`)** | `ESP32-C3` DevKit (`4 MB DIO`, `50.0 × 25.0 mm` up to `54.4 × 25.4 mm`) *(or `ESP32-S3`)* | 1 | Optional *(required for Campus WPA2-Enterprise or Bedside Gestures)* | `5V` USB-C | Runs `esp_iot_ap` NAT SoftAP + Bedside `VL53L5CX` dual-gesture controller |
| **Bedside Gesture Sensor** | `SmartElex VL53L5CX` 8×8 / 4×4 ToF Imager breakout (`25.4 × 25.4 mm`, `0x29` I2C) | 1 | Optional (Bedside Pod) | `3.3V` I2C (`0x29`) | Mount with soldered pins at **TOP edge pointing straight BACK** (or Qwiic pointing straight DOWN) |
| **Wi-Fi LED Strip Controller** | **Magic Home / FluxLED** Wi-Fi RGB controller (`AK001-ZJ21410`, model `0x33`, TCP `5577`, UDP `48899`) + 12V/5V RGB strip | 1 | Optional | Strip PSU | Auto night sleep glow, BSE SENSEX Red/Green, 23:30 Party Mode & `0.55s` bedside palm hold |
| **Wiring** | `9–11 cm` Female-to-Female Dupont jumper wires (or 26–28 AWG silicone hookup wire) | 13 wires | **Required** | — | `9` wires inside Desk Console + `4` wires inside Bedside Pod |
| **Power & Mounting** | 2× `5V 1A+` USB-C power adapters + slim USB-C cables + 3M Command Strips (or 3× wall screws) | 2 sets | **Required** | `5V 1A+` | Slim USB-C plug boots seat cleanly into bottom arch slots |
| **3D Print Filament** | Matte Black PLA / PLA+ (`~140 g` total including fit-test gauge) | 1 roll | Optional (Enclosures) | — | Zero screws, zero brass inserts, zero supports (`case/stl/`) |

---

## 2. Verified GPIO Pinouts

### A. Desk Wall Console — `ESP32-S3-N16R8` (`esp_notifier/`, 9 Wires)

> [!CAUTION]
> On `ESP32-S3-N16R8`, **`GPIO 26–37`** are reserved for Flash / Octal PSRAM, **`GPIO 19–20`** for native USB-CDC, and **`GPIO 0, 3, 45, 46`** for boot strapping. Wire BOTH `M274` `+` and `OLED` `VCC` strictly to **`3V3`** (**NEVER `5V`**). Double-check GoldenMorning SKU `617724` header silkscreen: **`GND` is Pin 1, `VCC` is Pin 2**!

| Peripheral | Module Pin | ESP32-S3 Pin | Notes |
|---|---|---|---|
| **0.96" I2C OLED** | `GND` (Pin 1) | `GND` | Common ground (`GND` first on SKU `617724`) |
| **0.96" I2C OLED** | `VCC` (Pin 2) | `3V3` | Strictly `3.3V` (`~10–15 mA`; auto-blanks OFF after `25s` idle) |
| **0.96" I2C OLED** | `SCL` (Pin 3) | `GPIO 9` | Hardware I2C (`400 kHz` Fast-Mode w/ `100 kHz` auto-fallback, `0x3C`/`0x3D`) |
| **0.96" I2C OLED** | `SDA` (Pin 4) | `GPIO 11` | Hardware I2C (`400 kHz` w/ `100 kHz` auto-fallback; safe GPIO) |
| **M274 / KY-040 Encoder** | `+` (`VCC`) | `3V3` | **Strictly `3.3V`** (never `5V`) |
| **M274 / KY-040 Encoder** | `GND` | `GND` | Common ground |
| **M274 / KY-040 Encoder** | `CLK` | `GPIO 4` | Interrupt-capable quadrature channel A |
| **M274 / KY-040 Encoder** | `DT` | `GPIO 5` | Interrupt-capable quadrature channel B |
| **M274 / KY-040 Encoder** | `SW` | `GPIO 6` | Push switch (`INPUT_PULLUP`, active-LOW, IRAM edge-capture ISR) |

### B. Bedside Mini Stealth Pod — `ESP32-C3` (`esp_hotspot/`, 4 Wires)

> [!CAUTION]
> On `ESP32-C3`, **`GPIO 2`, `GPIO 8`, and `GPIO 9`** are boot strapping pins (`GPIO 8` drives the onboard RGB LED on `ESP32-C3-DevKitM-1`, and pulling `GPIO 9` LOW at reset halts the board in ROM download mode!). Wire `VL53L5CX` strictly to strapping-free **`GPIO 6` (`SDA`)** and **`GPIO 7` (`SCL`)** at **`3V3`**.

| Peripheral | Qwiic Wire Color | ESP32-C3 Pin | Notes |
|---|---|---|---|
| **SmartElex VL53L5CX** | `Black` (`GND`) | `GND` | Common ground |
| **SmartElex VL53L5CX** | `Red` (`3V3`) | `3V3` | **Strictly `3.3V`** (never `5V`) |
| **SmartElex VL53L5CX** | `Blue` (`SDA`) | `GPIO 6` | Hardware I2C (`400 kHz` w/ `100 kHz` auto-fallback, `0x29`; strapping-free) |
| **SmartElex VL53L5CX** | `Yellow` (`SCL`) | `GPIO 7` | Hardware I2C (`400 kHz` w/ `100 kHz` auto-fallback, `0x29`; avoids USB `18/19`) |

### C. Alternative Board Notes (`esp_notifier/` on Classic `ESP32-DevKit` or `ESP32-C3`)

`esp_notifier/platformio.ini` includes build environments for `esp32-s3-devkitc-1` (default, with rotary knob + OLED hardware active via `#if ENABLE_PORTAL_HW && defined(CONFIG_IDF_TARGET_ESP32S3)` in `esp_notifier/src/main.cpp`), `esp32dev`, and `esp32-c3-devkitm-1` (headless HTTP/cloud notifier + bulb/strip controller without knob/OLED hardware by default). If adapting the knob & OLED to a classic `ESP32-DevKit`, avoid SPI flash pins `GPIO 6–11` and input-only `GPIO 34–39`; update `kPortalPinClk` / `kPortalPinDt` / `kPortalPinSw` (all `< 32` for `GPIO_IN_REG`, e.g., `GPIO 25/26/27`) and `kPortalPinOledSda` / `kPortalPinOledScl` (`GPIO 21/22`) plus the `#if` guard in `esp_notifier/src/main.cpp`.

---

## 3. Enclosure Design & Mechanical Verification Summary (`case/`)

Both enclosures are generated from open parametric Python CSG scripts (`trimesh` + `manifold3d`) and verified automatically against re-loaded binary STLs:

| Enclosure | Outer Envelope | Sliced PLA Weight | Internal Buffers & Key Features | Automated Audit |
|---|---|---:|---|---|
| **Desk Wall Console** ([build_case.py](case/build_case.py), [case_params.json](case/case_params.json)) | `54.0 × 112.0 × 50.0 mm` | `~85.5 g` (`+8.3 g` fit test) | `65.0..69.5 × 31.3 mm` ESP32-S3 cradle w/ `39.9 mm³` bottom stops, `22–24 mm` stiff-Dupont bend bays, `21.0 × 28.6 mm` wire aisle, `4C`-calibrated `Ø 7.75 mm` M7 bore & `6.50 mm` D-shaft knob (`124.72 mm³` hub), gravity-locked dovetail OLED clip (`SF = 3.0×`), recessed shadow-gap wall dock | **35/35 `PASS`** ([verification_report.json](case/verification_report.json)), `0.0 mm³` clash, `<= 45.0°` overhang |
| **Bedside Stealth Pod** ([build_esp1_pod.py](case/build_esp1_pod.py), [esp1_params.json](case/esp1_params.json)) | `46.0 × 80.0 × 46.0 mm` | `~46.6 g` | `50.0..55.0 × 26.4 mm` ESP32-C3 cradle w/ `39.9 mm³` bottom stops, `22.5–23.0 mm` stiff-Dupont clearance, `10 × 10 mm` `45°`-flared octagonal optical eye (`0.0 mm³` interference with ST `±30°` IR FOV keep-out cone), gravity-locked ToF clip, recessed shadow-gap wall dock, zero glowing LEDs | **27/27 `PASS`** ([esp1_verification_report.json](case/esp1_verification_report.json)), `0.0 mm³` clash, `<= 45.0°` overhang |

Full slicer settings, fit-test walkthrough, tolerance tuning commands, and assembly sequence: **[case/PRINT_AND_ASSEMBLY.md](case/PRINT_AND_ASSEMBLY.md)**.
