# Phase 2 Desk Portal Hardware Guide

Hardware BOM, verified GPIO pinouts, and 3D-printed enclosure specifications for the physical **Desk Portal** (ESP32 #2 controller).

## 0. Finalized M4 Build (Matching Matte Black Art Deco V2 Duo: Desk Wall Console + Bedside Stealth Gesture Pod)

**Zero-solder wall-mount duo**: dropped the `16-LED WS2812B` ring (room bulb + LED strip already provide color/alerts) and built two matching **100% screwless, 100% support-free (`<= 45.0°` max overhang), single-color Matte Black PLA Art Deco V2 wall-mount enclosures** (`case/`) tailored to the user's exact measured boards and Robu.in SKUs.

### Owned Hardware (Measured Dimensions & Exact SKUs)
- **Desk Wall Console (`ESP #2`)**:
  - **MCU (Measured)**: `ESP32-S3` dual parallel USB-C (`65.0 × 30.0 mm`, `N16R8`).
  - **Display (Robu SKU `617724`)**: `GoldenMorning 0.96" I2C 4-pin Blue OLED` (`27.5 × 27.5 mm` PCB, `SSD1306`, `21.74 × 10.86 mm` active area, `-1.5 mm` offset, straight rear pins: **`GND, VCC, SCL, SDA`** — note `GND` first!).
  - **Rotary Encoder (Robu SKU `11517`)**: `M274` / `KY-040` (`19.0 × 32.0 mm` PCB, `M7` bushing, `6.0 mm` **D-shaft** `4.5 mm` flat, 5 pins bent `90°` along PCB).
- **Bedside Mini Stealth Pod (`ESP #1`)**:
  - **MCU (Measured)**: `ESP32-C3` DevKit (`50.0 × 25.0 mm`, runs `esp_iot_ap` hotspot 24/7 + local bedside wave toggle to ESP #2 `192.168.4.10`).
  - **Gesture Sensor (Owned, Pins Soldered)**: `SmartElex ToF Imager - VL53L5CX` (`25.4 × 25.4 mm` square breakout, `6.4 × 3.0 × 1.5 mm` chip centered, `45° × 45°` / `63°` FOV). Wire 4 F-F Duponts directly to soldered header pins (`3V3`, `GND`, `SDA`, `SCL`) and mount board with **soldered pin row at TOP edge** pointing rearward (`0.000 mm³` clash vs shell, ToF clip, and `ESP #1` even with `22 mm` Duponts!). *(Do NOT orient soldered pins at bottom or sides.)*

### Locked Desk Console 9-Wire Circuit (`ESP32-S3-N16R8` Safe GPIOs)

> [!CAUTION]
> On `ESP32-S3-N16R8`, **`GPIO 26–37`** are reserved for Flash / Octal PSRAM, **`GPIO 19–20`** for USB-CDC, and **`GPIO 0, 3, 45, 46`** for boot strapping. Wire BOTH `M274` `+` and `OLED` `VCC` to **`3V3`** (**NEVER `5V`**). Double-check GoldenMorning SKU `617724` header order: **`GND` is pin 1, `VCC` is pin 2**!

| Peripheral | Module Pin | ESP32-S3 Pin | Notes |
|---|---|---|---|
| **0.96" Blue OLED** | `GND` (Pin 1) | `GND` | Common ground (`GND` first on SKU `617724`!) |
| **0.96" Blue OLED** | `VCC` (Pin 2) | `3V3` | Strictly `3.3V` (~10–15 mA; auto-blanks OFF after 25s idle) |
| **0.96" Blue OLED** | `SCL` (Pin 3) | `GPIO 9` | Hardware I2C (`400 kHz` Fast-Mode w/ `100 kHz` auto-fallback, `0x3C`) |
| **0.96" Blue OLED** | `SDA` (Pin 4) | `GPIO 11` | Hardware I2C (`400 kHz` Fast-Mode w/ `100 kHz` auto-fallback, `0x3C`; physically soldered by user — safe GPIO) |
| **M274 / KY-040 Encoder** | `+` (`VCC`) | `3V3` | **Strictly `3.3V`** (protect ESP32-S3 inputs) |
| **M274 / KY-040 Encoder** | `GND` | `GND` | Common ground |
| **M274 / KY-040 Encoder** | `CLK` | `GPIO 4` | Quadrature channel A (already live) |
| **M274 / KY-040 Encoder** | `DT` | `GPIO 5` | Quadrature channel B (already live) |
| **M274 / KY-040 Encoder** | `SW` | `GPIO 6` | Push switch (`INPUT_PULLUP`, active-LOW, already live) |

### Bedside Stealth Pod 4-Wire Qwiic Circuit (`ESP32-C3` Safe Non-Strapping GPIOs)

> [!CAUTION]
> On `ESP32-C3`, **`GPIO 2`, `GPIO 8`, and `GPIO 9`** are hardware boot strapping pins (`GPIO 8` also drives the onboard RGB LED on `ESP32-C3-DevKitM-1`, and `GPIO 9` is the `BOOT` button — pulling it LOW at reset halts `esp_iot_ap` in download mode!). Wire `VL53L5CX` I2C strictly to strapping-free **`GPIO 6` (`SDA`)** and **`GPIO 7` (`SCL`)** at **`3V3`** (never `5V`).

| Peripheral | Qwiic Wire Color | ESP32-C3 Pin | Notes |
|---|---|---|---|
| **SmartElex VL53L5CX** | `Black` (`GND`) | `GND` | Common ground |
| **SmartElex VL53L5CX** | `Red` (`3V3`) | `3V3` | **Strictly `3.3V`** (never `5V`!) |
| **SmartElex VL53L5CX** | `Blue` (`SDA`) | `GPIO 6` | Hardware I2C (`400 kHz` w/ `100 kHz` auto-fallback, `0x29`; 100% strapping-free!) |
| **SmartElex VL53L5CX** | `Yellow` (`SCL`) | `GPIO 7` | Hardware I2C (`400 kHz` w/ `100 kHz` auto-fallback, `0x29`; avoids boot strap `GPIO 2/8/9` & USB `GPIO 18/19`) |

### Firmware Integration (Live in `esp_notifier/` & `esp_hotspot/`)
- **ESP #2 Desk Console OLED (`esp_notifier/include/oled_ui.h`, `oled_ssd1306.h`, `bulb_pacing_policy.h`)**: Zero-dependency host-testable (`Ssd1306DriverBase<Bus>`) `128×64` Art Deco monochrome UI on **`SDA = GPIO 11, SCL = GPIO 9`** (`400 kHz` Fast-Mode I2C w/ automatic `100 kHz` fallback + `60`-frame `400 kHz` self-restore + open-drain 9-clock bus recovery pre-latching `LOW` & verifying `SDA == HIGH && SCL == HIGH` + `5 ms` probe / `15 ms` transfer timeout caps + `Wire.setBufferSize(256)` 2-transaction dirty-page flush (`~6 ms`) invalidating `lastSentValid_` on partial-page NACKs + `30 FPS` frame coalescing & `>= 120 ms` `OledPowerRetryGate` wake/sleep failure throttling live inside wait callbacks + `180°` rotated `0xA0`/`0xC0` default (`oled flip` NVS toggle) + `25 s` auto-sleep `0xAE` resetting to locked `STATUS_VIEW` even when OLED is unplugged/detached so 1st press wakes OLED to inspect what's on, 2nd press enters `COLOR_MODE`, 3rd press selects color & enters `BRIGHTNESS_MODE`, double-click sets `100%`-cool Tube White `70%`, triple-click sets `0%`-warm Cozy Light `70%`, long-press `1.5s` toggles ON/OFF + `5 s` hot-plug auto-reprobe deferred while `hasUrgentPortalWork()` & skipping `Wire.begin` when both pull-ups read `0` + `<50 µs` decoupled `pollPortalInputsFast()` w/ `NOTIFIER_ISR_ATTR` (`IRAM_ATTR` `always_inline`, `.elf`-verified IRAM-resident) race-free SPSC switch edge-capture `ButtonEdgeReplayBuffer` (CAS-keyed `consumedOverflowSeq_` + post-snapshot `drainToFsmWithLiveRead()`) + isolated Core-0 `https_poll` FreeRTOS TLS worker (`12 KB`) & Core-0 `strip_ctrl` FreeRTOS Magic Home TCP `:5577` worker (`8 KB`, 64-byte sliding-window `0x81` stream resync) + closed-loop single-frame-in-flight `LiveBulbPacer` (`160 ms` `~6.25 Hz` continuous-spin streaming / `85 ms` finger-stop settle + `250 ms` non-scanning fast reconnect + `sentSeq` / target-DPS ACK filtering + `2m -> 5m -> 15m` discovery anti-flood cooldown + `1.5s -> 15s` progressive backoff + 4-try daytime `dirty_` offline cap) + in-band two-way Tuya DPS (`20..24`/`1..5`) power & visual (`WHITE`/`WARM`/HSV + brightness) sync (`syncFromObservedBulb()`, `1.5 s` post-Wi-Fi fast boot sync, `3 s`-debounced 32-bit NVS `portal_st` persistence, truthful `WHITE`/`WARM` `TURN:COLOR` display in `COLOR_MODE` prior to rotation, `disconnectPreservingUnsolicited()` post-`FIN` drain, and pre-send `outTargetOn` lock preventing lost-ACK toggle reversal) + `IdempotentPowerRetryQueue` & `StripControlLoop` (`<3ms` `HTTP 202` `toggle_strip_party` & explicit `strip_party` w/ strict `uint32_t` optional `seq` validation, `strip party|toggle` CLI, `strip_party_active` in `GET /health`, 8-slot `seq` dedup, same-target in-flight coalescing & opposite-intent epoch preemption, 3-attempt `0/350/900ms` `0x81`-verified internal retry, slot-aware `StripOverridePolicy` w/ `>=15m` floor + next-slot auto-release + `4h` Party / `8.5h` unsynced fallback caps incl. unsynced-clock post-expiry safety shutoff, `"STRIP PARTY"`/`"LED PARTY"` `STATUS_VIEW` priority over cached `SENSEX`) + `250ms` socket write timeout, `500ms` header/body deadlines (`1s` max) & per-IP `HttpAuthBackoffTable` + `5 s` self-echo `CMD_STATUS` suppression & `>=5 s` unsolicited health poll floor + `6.0 s` user-interaction priority shield, conservative `3.5 s` `"BEDSIDE LIGHT ON/OFF"` & `"LED STRIP PARTY ON/STRIP OFF"` toasts confirmed after hardware toggle, `oled [wake|sleep|test|flip|reinit]` CLI, `oled_ok`/`oled_awake` in `GET /health` & `portal`).
- **ESP #1 Bedside Dual-Gesture Controller (`esp_hotspot/include/wave_gesture.h`, `SparkFun VL53L5CX @ 1.0.3` + `esp_hotspot/scripts/patch_vl53l5cx.py`)**: Hotspot-safe `4×4 @ 30 Hz` (`CLOSEST` target order, `8 ms` poll, `2 ms` active loop, `124B` single-transaction atomic frame read) dual-gesture detector on **`SDA = GPIO 6, SCL = GPIO 7`** (open-drain 9-clock I2C bus recovery verifying `SDA == HIGH && SCL == HIGH` + `<2 ms` boot probe + `0xF0/0x02` ID verify skips init if unplugged or `tof off`, non-reentrant `pollBedsideTof(nowMs, allowReinit)` deferring 86 KB ULD reloads out of nested network/HTTP/scan waits, `400 kHz -> 100 kHz` automatic Dupont I2C fallback on bus errors while keeping `400 kHz` on frame-only stalls, transient `getRangingData` retry, silent `1.5s -> 30s` (`60s` after `>= 3` stall reinits) exponential hot-plug/brownout auto-reinit reset on first valid frame, `900 ms`/`45`-poll `3V3` RAM-brownout frame-stall ULD auto-reload, `(msize & 3) == 0` alignment-checked + exact ST 8-byte UI footer boundary (`i + 8 == data_read_size`, non-all-`0xFF`) & core-block bitmask verified `vl53l5cx_get_ranging_data` preventing mid-read `0xFF`/`0x00` stale-distance `/4` phantom waves + error-checked `RdByte` + early-abort `vl53l5cx_init`/`set_resolution`/`start_ranging`/`set_power_mode`/`stop_ranging`/`check_data_ready` guards; `WaveConfig::forRangingHz(30)` per-zone adaptive static background subtraction w/ `[70..154 mm]` near-clutter non-dead-zoning down to `25 mm` & `>= 30`-frame `~1.0 s` stall-proof clutter latching auto-calibrates static desk/wire/nightstand clutter so **`35..480 ms` Quick Waves & `<= 650 ms` Lateral Swipes** (`>= 0.95` cells X/Y travel incl. 3-column wide palms, `>= 70 mm` open-air, `>= 2` frames) toggle Wipro Bulb ON/OFF in `0 ms` on hand exit and **`0.55 s` Live In-Place Stationary Palm Holds** (`>= 550 ms` live while hovering stationary within `<= 0.85` cells in X/Y or `481..549 ms` stationary exit; `>= 7` hold-valid frames, `>= 4` steady `<= 95 mm/frame` median-depth transitions, majority & `>= 2` foreground zones `>= 95 mm` drooping-finger tolerant, 1-frame `<= 45 ms` `status=255` dropout bridge incl. Frame-1 entry, `< 95 mm` `>480 ms` `contactObstruction_` pillow/arm lift-off latch -> fires immediately while holding and waits in `HOLD_REL` for `220 ms` release; `5.0 s` / `90`-frame clutter latch guard; `350 ms` cooldown) toggle Magic Home LED Strip `PARTY <-> OFF` in `70..500 mm`, verifying SoftAP station association in `10 µs`, resolving ESP #2's `192.168.4.x` IP via 4-tier DHCP/ARP/`AP_STAIPASSIGNED` cache + target-MAC ARP-verified authenticated `.10..20` `/health` (`rx[768]`) 1-candidate-per-tick auto-locator, and delivering `X-Auth-Token` `POST /portal` (`toggle_power` Priority 1 / `toggle_strip_party` Priority 2, shared monotonic `seq` + re-entrant `attemptedSeq` guard) via `<= 8 ms`-sliced non-blocking lwIP TCP connect (`<= 350 ms`, with instant Priority-1 Bulb preemption of in-flight Strip webhook waits) and independent 3-attempt (`0/280/650ms`) `BedsideToggleDeliveryLoop` channels w/ `350 ms` post-success floor, `>8`-in-`8s` -> `1.5s` flutter burst-breaker & `expireStaleTimers()` 49.71-day rollover protection; CLI: `tof [status|grid|on|off|test [strip]|strip|reinit|token <tok>|ip <ipv4>|mac <mac>]`).

### Parametric Refined Art Deco V2 Duo (`case/`) — Matte Black PLA (`0.4 mm` Nozzle, Zero Supports, Zero Screws)
1. **Desk Wall Console (`case/case_params.json` + `case/build_case.py` -> `case/verification_report.json`)**:
   - **Envelope & Audit**: `54.0 × 112.0 × 50.0 mm` (`~85.5 g` sliced PLA total; `93.8 g` incl. fit-test gauge). Calibrated to real campus-printer fit-test (`4C`: `knob_bore_mm: 6.50`, `hole_shrink_comp_mm: 0.50` -> `Ø 7.75 mm` M7 bore). Engineered with generous real-world ruler & stiff-wire buffers (**`65.0..69.5 × 31.3 mm`** buffered `ESP32-S3` bay, **`22–24 mm`** stiff Dupont + wire-bend bays on `ESP32-S3`, `OLED`, and `M274`, `21.0 × 28.6 mm` center wire aisle). Re-loaded binary STLs pass 35/35 zero-clash forensic checks (`0.0 mm³` across 12 static CSG + 8 swept wall-slide `dz = 0..102 mm` including `ESP32-S3` + `2.0 mm` rear soldered pin tips + 8 swept OLED-clip drop/slide `dv = -22..0 mm` + 7 through-hole/knob probes + extreme `22–24 mm` Dupont stress tests), structural retention checks (`39.9 mm³` solid ESP32 bottom stops, `124.72 mm³` knob D-bore hub over `9.5 mm` depth), `connected_bodies == 1`, `z_min == 0.0`, `0` degenerate faces, and `0.0 mm²` overhangs `>50°` (`<= 45.0°` max on all 5 STLs):
     1. `case/stl/artdeco_desk_shell.stl` (`64.0 g` sliced / `116.3 g` solid PLA, `3,879.9 mm²` bed contact, `45.0°` max) — flat face-down Art Deco monolith with 2-tier stepped ziggurat crown + 4 diamond chimney flues, symmetrical bottom plinth, stepped beveled side wings, flush `45°` sunken octagonal OLED amphitheater, 3 vertical V-groove speed-lines, `45°` circular V-groove halo ring + 11 carved radio-tuner ticks, vertical `M274` cradle (`Ø 7.75 mm` M7 bore, `6.8 mm` body depth, `22.75 mm` upward Dupont clearance to OLED), buffered `65..69.5 × 31.3 mm` `ESP32-S3` 4-corner cradle w/ full `2.2 mm` bottom corner stops + split dual-USB-C arch/rib-sweep slot, and recessed floating shadow-gap rear dock.
     2. `case/stl/artdeco_desk_backplate.stl` (`13.7 g` sliced / `25.0 g` solid PLA, `3,301.6 mm²` bed contact, `44.1°` max) — recessed floating shadow-gap X-Y-grain wall dock w/ flat 3M Command Strip pad, 2× vertical keyhole slots (`Ø 9.4 mm` head / `4.8 mm` shank / `52 mm` pitch; snug wall screws lightly if not using Command Strips), compliant bed-flat X-Y spring latches, 4 pin-free centerline ESP32 retention ribs (`|X| = 5.5..7.5 mm`, clear of rear solder pin rows), and full-height bottom USB-C notch.
     3. `case/stl/artdeco_desk_oled_clip.stl` (`0.6 g` sliced / `1.0 g` solid PLA, `286.8 mm²` bed contact, `43.3°` max) — `31.54 × 11.0 × 2.75 mm` flat X-Y-grain gravity-locked vertical dovetail OLED clamp bar (`+0.35 mm` rear SMD clearance, `L = 7.6 mm` compliant cantilever arms at `16.8 MPa` / `SF = 3.0×` in PLA; install OLED + clip BEFORE rotary/ESP32!).
     4. `case/stl/artdeco_desk_knob.stl` (`7.2 g` sliced / `13.1 g` solid PLA, `472.0 mm²` bed contact, `44.8°` max) — commanding `Ø 30.0 × 18.5 mm` 10-lobe scalloped Bakelite Art Deco D-shaft dial (`6.50 mm` D-bore matching fit-test `4C` over `10.45 mm` full axial grip + `45°` outward-flared `Ø 13.6 mm` M7 hex nut skirt pocket + 12-o'clock V-groove pointer).
     5. `case/stl/artdeco_desk_fit_test.stl` (`8.3 g` sliced / `15.1 g` solid PLA, `3,193.2 mm²` bed contact, `45.0°` max, ~15-min print) — mandatory campus-lab fit gauge checking exact sunken OLED bezel/recess, `Ø 7.75 mm` M7 bore + `Ø 19.5 mm` counterbore, **3× D-shaft bores (`6.1/6.3/6.5 mm`)**, AND an **open-edge stepped `31.3 mm` / `26.4 mm` ESP32 stair caliper** matching exact printed cradle widths (accepts full soldered-header `ESP #2` & `ESP #1` DevKits!).
2. **Matching Bedside Mini Art Deco Pod (`case/esp1_params.json` + `case/build_esp1_pod.py` -> `case/esp1_verification_report.json`)**:
   - **Envelope & Audit**: `46.0 × 80.0 × 46.0 mm` (`~46.6 g` sliced PLA total; zero glowing LEDs). Engineered with generous real-world buffers (**`50.0..55.0 × 26.4 mm`** buffered `ESP32-C3` bay covering both `50×25 mm` and official `54.4×25.4 mm` DevKits, **`22.5–23.0 mm`** stiff forward Dupont + bend clearance, `18.9 mm` Qwiic drop bay). Re-loaded binary STLs pass 27/27 zero-clash forensic checks (`0.0 mm³` across 7 static CSG + 8 swept wall-slide `dz = 0..76 mm` including `ESP32-C3` + `2.0 mm` rear soldered pin tips + 8 swept ToF-clip drop/slide `dv = -22..0 mm` + 4 optical/hole probes including **`vl53l5cx_30deg_fov_optical_cone: 0.0 mm³`**), structural retention check (`39.9 mm³` solid ESP32-C3 bottom stops), `connected_bodies == 1`, `z_min == 0.0`, `0` degenerate faces, and `0.0 mm²` overhangs `>50°` (`<= 45.0°` max on all 3 STLs):
     1. `case/stl/artdeco_esp1_shell.stl` (`39.1 g` sliced / `71.2 g` solid PLA, `2,423.9 mm²` bed contact, `45.0°` max) — matching mini Art Deco monolith with 2-tier ziggurat crown + 3 chimney flues, bottom plinth + split USB arch/rib-sweep slot preserving full solid `ESP32-C3` bottom corner stops, stepped beveled wings, wide `10 × 10 mm` `45°`-flared octagonal stealth optical eye (clears ST `±30°` IR keep-out cone in BOTH `0°` and `90°` PCB orientations; rotate `VL53L5CX` `90°` so Qwiic connector points straight down into open center bay!), 3 vertical speed-lines, buffered `50..55 × 26.4 mm` `ESP32-C3` cradle, and floating shadow-gap dock.
     2. `case/stl/artdeco_esp1_backplate.stl` (`7.0 g` sliced / `12.8 g` solid PLA, `1,810.5 mm²` bed contact, `44.0°` max) — recessed floating shadow-gap wall dock w/ flat 3M Command Strip pads, central keyhole slot, compliant X-Y spring latches, 4 pin-free centerline ESP32-C3 retention ribs (`|X| = 4.2..6.0 mm`), and bottom USB notch.
     3. `case/stl/artdeco_esp1_tof_clip.stl` (`0.5 g` sliced / `0.9 g` solid PLA, `263.7 mm²` bed contact, `43.3°` max) — `29.24 × 11.0 × 2.75 mm` flat X-Y-grain gravity-locked vertical dovetail `VL53L5CX` clamp bar (`+0.35 mm` axial clearance, `16.8 MPa` / `SF = 3.0×` cantilevers; install ToF + clip BEFORE ESP32-C3!).
- **Regenerate Anytime After Tweaking Tolerances**:
  ```bash
  PYTHONDONTWRITEBYTECODE=1 uv run --with trimesh --with manifold3d --with numpy --with matplotlib --with pillow python case/build_case.py
  PYTHONDONTWRITEBYTECODE=1 uv run --with trimesh --with manifold3d --with numpy --with matplotlib --with pillow python case/build_esp1_pod.py
  ```
- **MANDATORY Zero-Wasted-Prints Rule**: Print `case/stl/artdeco_desk_fit_test.stl` FIRST (`~15 min`, `8.3 g`), physically test your OLED, M274 M7 bushing, D-shaft fit (`6.1/6.3/6.5 mm`), and soldered `ESP32-S3`/`ESP32-C3` board widths (`31.3/26.4 mm` open stair caliper), tweak `case/case_params.json` / `case/esp1_params.json` only if needed, then print the full Art Deco V2 Duo (`~132.1 g` total Matte Black PLA)!

---

*(Original optional `GC9A01` screen / `EC11` reference guide preserved below for reference.)*

> [!NOTE]
> Defer purchasing Phase 2 `GC9A01` screen hardware unless switching away from the finalized `0.96" Blue OLED + KY-040` build above.

---

## 1. Phase 2 Bill of Materials (BOM)

| Item | Specification | Qty | Est. Price (INR) | Indian Sourcing Notes |
|---|---|---:|---:|---|
| **Primary Display** | `GC9A01` 1.28" Round IPS TFT (`240×240`, SPI, 3.3V logic, 7-pin/8-pin breakout) | 1 | ₹350 – ₹650 | **Robu.in / Amazon.in**: Search `"1.28 inch Round TFT GC9A01 SPI"`. Confirm **3.3V** VCC/logic module (`Waveshare` or standard 7-pin circular PCB). |
| **Budget Alt Display** | `SSD1306` 0.96" I2C OLED (`128×64`, 4-pin, 3.3V–5V) *(or `SH1106` 1.3")* | (1) | ₹130 – ₹220 | **Robu.in / ElectronicsComp**: Cheapest fallback if skipping color dial UI; uses 2 I2C wires (`SDA`/`SCL`). |
| **Rotary Encoder** | `EC11` 5-pin rotary encoder with push switch (`20` detents/rev, `M7×0.75` bushing, `6mm` D-shaft or knurled shaft) **or** `KY-040` breakout module | 1 | ₹35 – ₹120 | **Robu.in / Amazon.in**: Bare `EC11` (~₹35–₹60) fits tighter enclosures and needs `INPUT_PULLUP` + optional 100nF debounce caps; `KY-040` (~₹80–₹120) includes PCB pull-ups (connect `+` pin to **3.3V**, never 5V!). |
| **Aluminum Knob Cap** | Machined knurled aluminum potentiometer knob (`20mm`–`25mm` OD, `6mm` bore) | 1 | ₹90 – ₹180 | **Amazon.in / Robu.in**: Match shaft style (`6mm D-shaft` press-fit vs `6mm` round set-screw with grub screw). Set-screw style fits both `EC11` and `KY-040`. |
| **Controller MCU** | **ESP32-S3-DevKitC-1** *(primary)* or **ESP32-DevKit** *(alt)* | 1 | ₹450 – ₹750 | Existing ESP32 #2 node (already planned in M1/M2). |
| **USB-C Cable** | USB-A/C to USB-C data + power cable (`1.0m`–`1.5m`, slim plug housing or 90° connector) | 1 | ₹150 – ₹300 | **Amazon.in**: Avoid bulky molded strain reliefs > `12mm` wide so plug seats cleanly in rear enclosure slot. |
| **Jumper Wires** | `10cm` & `20cm` Female-to-Female + Male-to-Female Dupont ribbon (`40-pin` pack) | 1 pack | ₹60 – ₹110 | **Robu.in / Amazon.in**: `10cm` leads minimize internal clutter inside the 45° enclosure. |
| **Heat-Set Inserts & Screws** | `M3 × 4mm` (OD `4.6mm`–`5.0mm`) brass knurled heat-set inserts + `M3 × 8mm` SHCS screws | 4 sets | ₹80 – ₹150 | **Robu.in / Amazon.in**: Sold in 20–50 pcs packs; used to fasten bottom cover plate cleanly without stripping PLA/PETG. |
| **Optional Passives** | `100nF` ceramic capacitors (×3) + `10kΩ` resistors (×3) | 1 set | ₹20 – ₹40 | Only needed if using a bare `EC11` encoder without `KY-040` pull-ups for hardware RC debouncing. |

**Estimated Phase 2 Hardware Add-On Total (excluding existing ESP32 #2):**
- **GC9A01 Round Color Build**: **~₹850 – ₹1,550**
- **Budget SSD1306 Monochrome Build**: **~₹630 – ₹1,120**

---

## 2. Verified GPIO Pinouts

### A. ESP32-S3-DevKitC-1 (Primary — SPI2 / `FSPI`)

> [!IMPORTANT]
> On `ESP32-S3-DevKitC-1`, **never** assign peripherals to `GPIO 19`/`GPIO 20` (native USB-CDC used for flashing/serial), `GPIO 26–37` (integrated Flash / Octal PSRAM on N8R8/N16R8 modules), or boot strapping pins `GPIO 0`, `GPIO 3`, `GPIO 45`, `GPIO 46`.

| Peripheral | Module Pin | ESP32-S3 GPIO | Function / Notes |
|---|---|---|---|
| **GC9A01 TFT** | `VCC` | `3V3` | Strictly `3.3V` power |
| **GC9A01 TFT** | `GND` | `GND` | Common ground |
| **GC9A01 TFT** | `SCL` / `SCK` | `GPIO 12` | Native `FSPICLK` |
| **GC9A01 TFT** | `SDA` / `MOSI` | `GPIO 11` | Native `FSPID` |
| **GC9A01 TFT** | `CS` | `GPIO 10` | Native `FSPICS0` |
| **GC9A01 TFT** | `DC` | `GPIO 9` | Data/Command select |
| **GC9A01 TFT** | `RST` | `GPIO 14` | Hardware reset |
| **GC9A01 TFT** | `BL` | `GPIO 13` | Backlight PWM (`LEDC`) or tie to `3V3` |
| **EC11 / KY-040** | `VCC` / `+` | `3V3` *(NC on bare EC11)* | Tie `KY-040` `+` to `3.3V` only (never `5V`) |
| **EC11 / KY-040** | `GND` | `GND` | Common ground (shared with bare `EC11` pin `C`) |
| **EC11 / KY-040** | `CLK` (`A`) | `GPIO 4` | Interrupt-capable quadrature channel A |
| **EC11 / KY-040** | `DT` (`B`) | `GPIO 5` | Interrupt-capable quadrature channel B |
| **EC11 / KY-040** | `SW` | `GPIO 6` | Push switch (`INPUT_PULLUP`, active-LOW) |
| **SSD1306 (Budget Alt)** | `SDA` / `SCL` | `GPIO 11` / `GPIO 9` | Hardware I2C (`400 kHz` w/ `100 kHz` fallback), `VCC` &rarr; `3V3` (active Desk Console wiring) |

---

### B. ESP32-DevKit / WROOM-32 (Alternative — SPI3 / `VSPI`)

> [!IMPORTANT]
> On classic `ESP32-DevKit`, **never** use `GPIO 6–11` (integrated SPI flash), and avoid driving strapping pins (`GPIO 0`, `GPIO 2`, `GPIO 5`, `GPIO 12`, `GPIO 15`) into conflicting boot states. Specifically, `GPIO 5` (used here for `GC9A01 CS`) is a strapping pin (expected HIGH at boot for standard SDIO slave timing): it is safe for active-LOW display `CS` as long as the TFT breakout does not pull `CS` LOW during reset/boot (add a `10 kΩ` pull-up to `3V3` if your `GC9A01` board lacks one). Note that `GPIO 34–39` are **input-only and lack internal pull-ups**, so `EC11` channels are placed on `GPIO 32`, `GPIO 33`, and `GPIO 14` which all support `INPUT_PULLUP`.

| Peripheral | Module Pin | ESP32 GPIO | Function / Notes |
|---|---|---|---|
| **GC9A01 TFT** | `VCC` | `3V3` | Strictly `3.3V` power |
| **GC9A01 TFT** | `GND` | `GND` | Common ground |
| **GC9A01 TFT** | `SCL` / `SCK` | `GPIO 18` | Hardware `VSPI_CLK` |
| **GC9A01 TFT** | `SDA` / `MOSI` | `GPIO 23` | Hardware `VSPI_MOSI` |
| **GC9A01 TFT** | `CS` | `GPIO 5` | Hardware `VSPI_CS0` (strapping pin; keep un-pulled-LOW at boot) |
| **GC9A01 TFT** | `DC` | `GPIO 27` | Safe bidirectional GPIO (avoids WROVER PSRAM `16`/`17`) |
| **GC9A01 TFT** | `RST` | `GPIO 26` | Hardware reset |
| **GC9A01 TFT** | `BL` | `GPIO 25` | Backlight PWM (`LEDC`) |
| **EC11 / KY-040** | `VCC` / `+` | `3V3` *(NC on bare EC11)* | Tie `KY-040` `+` to `3.3V` only |
| **EC11 / KY-040** | `GND` | `GND` | Common ground |
| **EC11 / KY-040** | `CLK` (`A`) | `GPIO 32` | Interrupt-capable + internal pull-up |
| **EC11 / KY-040** | `DT` (`B`) | `GPIO 33` | Interrupt-capable + internal pull-up |
| **EC11 / KY-040** | `SW` | `GPIO 14` | Push switch (`INPUT_PULLUP`, active-LOW) |
| **SSD1306 (Budget Alt)** | `SDA` / `SCL` | `GPIO 21` / `GPIO 22` | Standard `Wire` I2C (`400 kHz`), `VCC` &rarr; `3V3` |

---

## 3. 3D-Printed 45° Desk Enclosure Mechanical Specification

Designed for easy single-piece main shell printing (front bezel facing bed or angled wedge on flat base, minimal supports) with a removable bottom service cover.

### Overall Dimensions & Geometry
- **Outer Envelope**: `80.0 mm (W) × 96.0 mm (D) × 74.0 mm (H)`
- **Front Control Face Angle**: `45°` tilted ergonomic viewing plane (`84.0 mm` sloped face length + `12.0 mm` vertical front skirt)
- **Internal Cavity**: Sized to hold `ESP32-S3-DevKitC-1` (`69.0 × 25.4 mm` official / `69.5 × 28.0 mm` clones — measure before slicing) horizontally along the bottom deck with `≥ 14 mm` vertical Dupont-header bend radius above the board
- **Recommended Material**: Matte Black PLA+ or PETG (`0.20 mm` layer height, `0.40 mm` nozzle, `25%` gyroid infill, `4–6` perimeters)

### Wall Thickness & Print Tolerances
- **Nominal Shell Wall Thickness**: `2.4 mm` (`6 × 0.4 mm` perimeters)
- **Front Faceplate Thickness**: `3.0 mm` overall, stepped down via a rear circular counterbore pocket to **`2.2 mm`** around the rotary encoder bushing so the `M7×0.75` nut engages ≥ 2.5 full threads
- **General Clearance Tolerance**: `+0.25 mm` diametral clearance on slip-fit cutouts (`+0.30 mm` on PCB alignment bosses)

### Cutouts, Bosses & Fastening Features
1. **GC9A01 Display Window (Upper Center of 45° Face)**:
   - **Viewing Aperture**: `Ø 33.6 mm` through-hole (`32.4 mm` active TFT diameter + `0.6 mm` radial bezel margin), chamfered `0.8 mm × 45°` on the front side
   - **Rear Module Pocket**: `38.6 mm (W) × 44.6 mm (H) × 1.6 mm (D)` recessed seat with 4× `M2` or `M3` standoff bosses matching your specific `GC9A01` PCB corner holes (measure PCB before slicing; 7-pin vs 8-pin breakouts vary between `36×38 mm` and `38×44 mm`)
   - **Center Distance to Knob**: `42.0 mm` center-to-center along the 45° face (prevents a `25 mm` aluminum knob cap from overlapping the display bezel)
2. **EC11 / KY-040 Shaft Cutout (Lower Center of 45° Face)**:
   - **Bushing Hole**: `Ø 7.3 mm` circular bore (fits standard `M7` `EC11`/`KY-040` threaded collar)
   - **Anti-Rotation Tab Slot**: `3.0 mm × 1.2 mm` blind slot (`1.5 mm` deep on rear face) positioned `6.0 mm` below the `Ø 7.3 mm` center for bare `EC11` locating tabs
   - **Knob Cap Recess (Optional)**: `Ø 27.0 mm × 0.8 mm` shallow cosmetic reveal around shaft for a `25 mm` knob cap
3. **Rear USB-C Port & Ventilation Slot**:
   - **USB-C Pass-Through**: `12.5 mm (W) × 7.5 mm (H)` rounded-rectangle cutout (`R2.5 mm` corners) centered on the rear vertical wall aligned to the ESP32-S3 USB-C port center (`Z = 8.5 mm` above base interior floor)
   - **Outer Strain-Relief Pocket**: `18.0 mm × 12.0 mm × 1.5 mm` chamfered recess on the outer rear wall to accept standard USB-C overmolds
   - **Ventilation Slots**: 4× `18.0 mm × 2.0 mm` angled louver slots near the top rear lip to vent Wi-Fi / regulator heat without light bleed
4. **Bottom Service Lid & M3 Heat-Set Inserts**:
   - **Corner Bosses**: 4× `Ø 8.5 mm` corner bosses inside the bottom rim, each with a `Ø 4.0 mm × 5.5 mm` deep pilot hole for `M3 × 4mm` brass heat-set inserts
   - **Bottom Plate**: `2.4 mm` thick removable plate with 4× countersunk `Ø 3.4 mm` holes for `M3 × 8mm` screws, plus two internal snap-rails (`25.8 mm` spacing) cradling the ESP32-S3 PCB
   - **Desk Feet**: 4× `Ø 10.0 mm × 0.6 mm` corner recesses for silicone adhesive bumpons to stop the enclosure from sliding while twisting the knob
