# 3D Printing & Physical Assembly Guide — Matte Black Art Deco V2 Duo

100% **screwless**, **support-free** (`<= 45.0°` max overhang), single-material Matte Black PLA wall-mount enclosures for both **ESP #2 Desk Wall Console** and **ESP #1 Bedside Mini Stealth Gesture Pod**.

<p align="center">
  <img src="renders/case_overview.png" width="48%" alt="Desk Wall Console CAD Overview" />
  <img src="renders/esp1_overview.png" width="48%" alt="Bedside Stealth Pod CAD Overview" />
</p>

---

## 1. STL Manifest (`case/stl/`)

All 8 production STLs are audited (`35/35` Desk Console + `27/27` Bedside Pod zero-clash CSG & swept-assembly checks, `0.0 mm²` overhangs `> 50°`, single watertight body, flat on `Z = 0`).

| Step | STL File | Dimensions | Est. Filament (PLA) | Role |
|---|---|---|---:|---|
| **Step 1 (Fit Test)** | [artdeco_desk_fit_test.stl](stl/artdeco_desk_fit_test.stl) | Gauge plate | `8.3 g` (~15 min) | Print **FIRST** to verify D-shaft (`4A`/`4B`/`4C`), M7 bore, OLED pocket & ESP32 widths |
| **Step 2 (Desk Console)** | [artdeco_desk_shell.stl](stl/artdeco_desk_shell.stl) | `54 × 112 × 50 mm` | `64.0 g` | Main Desk Console body (OLED bezel, `Ø 7.75 mm` M7 rotary bore, `ESP32-S3` bay) |
| **Step 2 (Desk Console)** | [artdeco_desk_backplate.stl](stl/artdeco_desk_backplate.stl) | Wall dock | `13.7 g` | Floating shadow-gap wall plate (3M Command Strip pad + 2× `52 mm` keyholes) |
| **Step 2 (Desk Console)** | [artdeco_desk_knob.stl](stl/artdeco_desk_knob.stl) | `Ø 30 × 18.5 mm` | `7.2 g` | 10-lobe Bakelite Art Deco dial (`6.50 mm` D-bore calibrated to `4C`) |
| **Step 2 (Desk Console)** | [artdeco_desk_oled_clip.stl](stl/artdeco_desk_oled_clip.stl) | `31.5 × 11 × 2.75 mm` | `0.6 g` | Gravity-locked dovetail clamp holding `0.96"` OLED flush against front bezel |
| **Step 3 (Bedside Pod)** | [artdeco_esp1_shell.stl](stl/artdeco_esp1_shell.stl) | `46 × 80 × 46 mm` | `39.1 g` | Mini stealth pod body (`10 × 10 mm` `±30°` ToF window + `ESP32-C3` bay) |
| **Step 3 (Bedside Pod)** | [artdeco_esp1_backplate.stl](stl/artdeco_esp1_backplate.stl) | Wall dock | `7.0 g` | Floating shadow-gap wall plate (3M Command Strip pad + central keyhole) |
| **Step 3 (Bedside Pod)** | [artdeco_esp1_tof_clip.stl](stl/artdeco_esp1_tof_clip.stl) | `29.2 × 11 × 2.75 mm` | `0.5 g` | Gravity-locked dovetail clamp holding `SmartElex VL53L5CX` board |

**Total main print filament (Desk + Bedside, excluding fit test):** `~132.1 g` (`~85.5 g` Desk + `~46.6 g` Bedside).

---

## 2. Verified FDM Slicer Settings

| Setting | Value | Notes |
|---|---|---|
| **Nozzle / Material** | `0.4 mm` / Matte Black PLA or PLA+ | Single color — no AMS/MMU needed |
| **Supports** | **OFF** | Every STL verified `<= 45.0°` max overhang (`0.0 mm²` steep) |
| **Orientation** | **DO NOT ROTATE** | Every STL already sits flat on `Z = 0` in optimal print orientation |
| **Layer Height** | `0.20 mm` | Balanced vertical surface quality & dovetail accuracy |
| **Perimeters (Walls)** | `3` (`1.2 mm`) | Strong snap-latches and rotary boss |
| **Top / Bottom Layers** | `4` | Clean Art Deco stepped crown & flat face finish |
| **Infill** | `20%` Gyroid | Rigid, uniform, zero resonance when turning knob |
| **Brim** | Optional `4 mm` outer brim **ONLY** on clips & knob | Not needed on shells or backplates |

---

## 3. Step 1 — Mandatory 15-Minute Fit-Test Calibration (`artdeco_desk_fit_test.stl`)

<p align="center">
  <img src="renders/fit_test_guide.png" width="75%" alt="Fit-Test Gauge Inspection Guide" />
</p>

Before spending 6–8 hours printing both shells, print **`case/stl/artdeco_desk_fit_test.stl`** (`8.3 g`, `~15 min`) and test your actual hardware:

1. **OLED recess**: Your `0.96"` OLED PCB (`27.5 × 27.5 mm`) should drop in cleanly face-down with the active glass centered inside the octagonal window.
2. **Rotary M7 bore**: Your `M274` / `KY-040` threaded collar (`M7`) should pass smoothly through hole **3** (`Ø 7.75 mm`, includes `0.50 mm` hole-shrink compensation) and fasten with the supplied nut.
3. **D-shaft knob bores (`4A` / `4B` / `4C`)**: Press your rotary encoder's `6.0 mm` D-shaft into the three test bores:
   - `4A` = `6.10 mm` (tight / well-tuned direct-drive printer)
   - `4B` = `6.30 mm` (medium)
   - `4C` = `6.50 mm` (shipped default — includes standard `0.4 mm` FDM hole-shrinkage compensation)
4. **Open-edge ESP32 stair caliper**: Slide your soldered `ESP32-S3` (`<= 31.3 mm` wide) and `ESP32-C3` (`<= 26.4 mm` wide) boards into the stepped side gauge to confirm snug cradle fit.

### Need to Adjust Tolerances for Your Printer?

Edit [case_params.json](case_params.json) (`knob_bore_mm`, `hole_shrink_comp_mm`, `esp_w_mm`, `esp_h_mm`) or [esp1_params.json](esp1_params.json), then regenerate all STLs, verification JSONs, and renders in 2 commands (requires `uv`):

```bash
PYTHONDONTWRITEBYTECODE=1 uv run --with trimesh --with manifold3d --with numpy --with matplotlib --with pillow python case/build_case.py
PYTHONDONTWRITEBYTECODE=1 uv run --with trimesh --with manifold3d --with numpy --with matplotlib --with pillow python case/build_esp1_pod.py
```

Both scripts automatically re-load the exported binary STLs and verify `0.0 mm³` collisions + `<= 45.0°` overhangs before exiting `0`.

---

## 4. Wiring & Pre-Assembly Checks

<p align="center">
  <img src="renders/wiring_diagram.png" width="85%" alt="Desk Console and Bedside Pod Wiring Diagram" />
</p>

> [!CAUTION]
> 1. **3.3V ONLY**: Power the `0.96"` OLED, `M274` rotary encoder (`+`), and `VL53L5CX` strictly from **`3V3`** — **NEVER `5V`**.
> 2. **Verify OLED `GND`/`VCC` Pin Order**: Check your `0.96"` OLED silkscreen before powering! Many modules use **`GND, VCC, SCL, SDA`** (`GND` first), while others swap `VCC` and `GND`.
> 3. **ESP32-C3 Strapping Pins**: On ESP #1, wire `VL53L5CX` strictly to strapping-free **`GPIO 6` (`SDA`)** and **`GPIO 7` (`SCL`)** — never `GPIO 2`, `8`, or `9`.
> 4. **Wire Length**: Use **`9–11 cm`** Female-to-Female Dupont leads (or direct soldered silicone wire) so the harness folds cleanly into the `21.0 × 28.6 mm` center wire aisle. Full pinout tables are in [PORTAL_HARDWARE.md](../PORTAL_HARDWARE.md).

**Flash & live-test both boards over USB (`./flash.sh hotspot`, `./flash.sh notifier`, check OLED + knob + ToF sensor) BEFORE snapping them into the printed shells!**

---

## 5. Zero-Mistake Physical Assembly Order

<p align="center">
  <img src="renders/case_cross_section.png" width="48%" alt="Desk Console Internal Cross-Section" />
  <img src="renders/esp1_cross_section.png" width="48%" alt="Bedside Pod Internal Cross-Section" />
</p>

### A. Desk Wall Console (`ESP #2` + OLED + Rotary Knob)

Follow this exact sequence (the OLED clip slides vertically through the rotary bay before the encoder is installed):

1. **Install OLED + `oled_clip` FIRST**:
   - Attach the 4 wires (`GND`, `VCC`, `SCL`, `SDA`) to the OLED's rear straight header.
   - Place the OLED face-down into the sunken octagonal window (header pins at top/rear edge matching the pocket).
   - Drop **`artdeco_desk_oled_clip.stl`** into the open lower bay and slide **UP** into the closed-top vertical dovetail rails until the compliant cantilevers seat snugly against the back of the OLED PCB.
2. **Install `M274` Rotary Encoder + `knob`**:
   - Attach the 5 wires (`GND`, `+`, `SW`, `DT`, `CLK`) to the `M274` encoder's `90°`-bent pins.
   - Seat the `M274` PCB inside its vertical cradle with the **5 bent pins pointing UP** into the center wire aisle, passing the `M7` bushing through the front `Ø 7.75 mm` bore.
   - Thread the `M7` hex nut onto the front collar finger-snug (recessed inside the knob skirt), then press **`artdeco_desk_knob.stl`** firmly onto the D-shaft (`12 o'clock` pointer notch aligned).
3. **Seat `ESP32-S3`**:
   - Route the 9 wires neatly through the center wire aisle (`21.0 × 28.6 mm`) and plug/solder onto `ESP32-S3` (`GND`, `3V3`, `GPIO 4/5/6/9/11`).
   - Drop the `ESP32-S3` into its 4-corner rear cradle with the **dual USB-C ports pointing DOWN** toward the bottom arch slot, resting on the solid bottom corner stops.
4. **Wall Mount & Final Dock**:
   - Mount **`artdeco_desk_backplate.stl`** flat to the wall using **3M Command Strips** (flat back pad) or 2× wall screws (`52 mm` vertical pitch; leave screw heads slightly proud so the backplate drops onto the keyholes).
   - Slide the assembled console shell **DOWN** onto the mounted backplate until the spring latches click into the shadow-gap dock **BEFORE** plugging your USB-C power cable in from underneath.

### B. Bedside Mini Stealth Pod (`ESP #1` + `VL53L5CX`)

1. **Install `VL53L5CX` + `tof_clip` FIRST**:
   - Attach the 4 wires (`GND`, `3V3`, `SDA`, `SCL`) to the `SmartElex VL53L5CX` board.
   - Seat the `VL53L5CX` face-down into the `10 × 10 mm` octagonal optical window with the **soldered 4-pin header at the TOP edge pointing straight BACK** *(do NOT orient soldered pins at the bottom or sides; if using the vertical Qwiic connector instead, rotate the board `90°` so the Qwiic cable exits straight DOWN into the center bay)*.
   - Drop **`artdeco_esp1_tof_clip.stl`** into the open lower bay and slide **UP** into the closed-top vertical dovetail rails until seated.
2. **Seat `ESP32-C3`**:
   - Connect the 4 wires to `ESP32-C3` (`GND`, `3V3`, `GPIO 6` SDA, `GPIO 7` SCL).
   - Drop the `ESP32-C3` into its 4-corner cradle with the **USB-C port pointing DOWN** toward the bottom arch slot.
3. **Wall Mount & Final Dock**:
   - Mount **`artdeco_esp1_backplate.stl`** beside your bed (3M Command Strips or central keyhole).
   - Slide the pod shell **DOWN** onto the backplate **BEFORE** plugging your USB-C power cable in from underneath.
   - Keep the front optical eye unobstructed (`>= 10 cm` open air above/in front of the sensor; static nightstand/bedframe clutter within `50 cm` is automatically learned and subtracted after `~1 s`).
