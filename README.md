# Dual-ESP32 Smart Bulb & LED Strip Desk Portal

A standalone, **100% local-LAN** dual-ESP32 smart-room system combining a **Tuya Wi-Fi Smart Bulb (`v3.5`/`v3.4`/`v3.3`)**, optional **Magic Home Wi-Fi LED Strip**, a wall-mounted **OLED + Rotary Knob Desk Console (`ESP32-S3`)**, a wireless **Bedside Hand-Gesture Pod (`ESP32-C3` + `VL53L5CX` 30 Hz ToF)** that also doubles as a **Campus `WPA2-Enterprise` or Home `WPA2-PSK` NAT Hotspot**, optional **Google Calendar / Gmail / BSE SENSEX** cloud alerts, and **screwless, support-free 3D-printable Matte Black Art Deco enclosures**.

- **Zero cloud lag for room control**: Knob, OLED, bedside hand gestures, daily schedules, and LED strip all run strictly over local LAN TCP (`6668` / `5577`).
- **Modular & hot-plug safe**: Build the full Duo or start with just **1 ESP32 + 1 Tuya Bulb** — OLED, rotary knob, LED strip, bedside ToF pod, and Google Apps Script are all optional.
- **Open-source hardware & software**: Parametric Python CAD + verified STLs + firmware + 7-stage automated test suite under the [MIT License](LICENSE).

<p align="center">
  <img src="case/renders/desk_console_studio_preview.jpg" width="49%" alt="Matte Black Art Deco Desk Console Concept Preview" />
  <img src="case/renders/bedside_pod_studio_preview.jpg" width="49%" alt="Matte Black Art Deco Bedside Stealth Pod & Room Set Concept Preview" />
</p>
<p align="center">
  <em>Concept studio previews (exact calibrated CAD dimensions: Desk Console 54 × 112 × 50 mm, Bedside Pod 46 × 80 × 46 mm — see engineering views below).</em>
</p>

<p align="center">
  <img src="case/renders/case_overview.png" width="31%" alt="Desk Console Art Deco V2 CAD Overview" />
  <img src="case/renders/esp1_overview.png" width="31%" alt="Bedside VL53L5CX Stealth Pod CAD Overview" />
  <img src="case/renders/wiring_diagram.png" width="31%" alt="Desk Console & Bedside Pod Wiring Diagram" />
</p>

**Deep-dive docs:** [PORTAL_HARDWARE.md](PORTAL_HARDWARE.md) (full BOM & pinouts) · [case/PRINT_AND_ASSEMBLY.md](case/PRINT_AND_ASSEMBLY.md) (3D print settings & assembly) · [ARCHITECTURE.md](ARCHITECTURE.md) (protocols, RTOS & fail-safe internals) · [task.md](task.md) (build log)

---

## 1. Choose Your Setup (Campus Wi-Fi vs. Home Wi-Fi)

| Topology | Who It's For | How Devices Connect |
|---|---|---|
| **A. Full Duo — Campus / Corporate `WPA2-Enterprise`** | University dorms / offices where smart bulbs cannot join `WPA2-Enterprise` Wi-Fi directly | **ESP #1** (`esp_hotspot/`) logs into `WPA2-Enterprise` (`EAP_USERNAME`/`EAP_PASSWORD`), creates private NAT SoftAP `esp_iot_ap` (`192.168.4.x`), and reads bedside ToF gestures. **ESP #2**, Bulb, and Strip join `esp_iot_ap`. |
| **B. Full Duo — Home `2.4 GHz WPA2-PSK`** | Anyone at home wanting both the Desk Console + wireless Bedside Gesture Pod on an isolated IoT subnet | **ESP #1** connects to your home 2.4 GHz Wi-Fi via `UPSTREAM_PASS` (or `setpsk` CLI, leaving `EAP_USERNAME` blank), runs `esp_iot_ap` + bedside ToF gestures. **ESP #2**, Bulb, and Strip join `esp_iot_ap`. |
| **C. Single-ESP Desk Console (Home Router Direct)** | Minimal build — no hotspot or bedside pod needed | Skip `esp_hotspot/`. Point **ESP #2** (`WIFI_SSID`/`WIFI_PASS`), Tuya Bulb, and optional Magic Home Strip directly at your existing `2.4 GHz` home router. |

---

## 2. Quick Bill of Materials (BOM)

| Part | Tested Spec | Required? | Where Used |
|---|---|---|---|
| **ESP32-S3 DevKit** (`ESP #2`) | `ESP32-S3-N16R8`, dual USB-C (`65 × 30 mm`) | **Required** | Desk Wall Console (`esp_notifier/`) |
| **Tuya Wi-Fi Smart Bulb** | RGB+CCT Tuya `v3.3`/`v3.4`/`v3.5` (tested: Wipro 12.5W `v3.5`) | **Required** | Room ceiling/desk bulb |
| **0.96" I2C OLED Display** | `SSD1306`/`SSD1315`/`SH1106` 4-pin (`27.5 × 27.5 mm`, `3.3V`) | Recommended | Desk Console screen (`GPIO 11` SDA / `GPIO 9` SCL) |
| **M274 / KY-040 Rotary Encoder** | `M7` bushing, `6 mm` D-shaft, push switch (`3.3V`!) | Recommended | Desk Console knob (`GPIO 4/5/6`) |
| **ESP32-C3 DevKit** (`ESP #1`) | `4 MB DIO` (`50 × 25 mm` up to `54.4 × 25.4 mm`) | Optional *(Duo)* | Bedside Pod / NAT Hotspot (`esp_hotspot/`) |
| **SmartElex VL53L5CX ToF Imager** | `25.4 × 25.4 mm`, I2C `0x29`, `3.3V` | Optional *(Duo)* | Bedside hand gestures (`GPIO 6` SDA / `GPIO 7` SCL) |
| **Magic Home Wi-Fi LED Strip** | `AK001-ZJ21410` (`0x33`, TCP `5577`) + RGB strip | Optional | Sleep glow, SENSEX indicator & Party Mode |
| **Jumper Wires, USB-C PSUs & PLA** | `13×` `9–11 cm` F-F Duponts, `2×` `5V 1A+` USB-C, `~140 g` Matte Black PLA | **Required** | Zero-solder wiring & screwless wall mounts |

Full specs, SKUs, and board alternatives: **[PORTAL_HARDWARE.md](PORTAL_HARDWARE.md)**.

---

## 3. Controls, Hand Gestures & Automated Schedules

### Desk Console (`ESP #2` Knob + OLED)

| Action | Result |
|---|---|
| **1st press** *(while OLED asleep)* | Wakes OLED into locked **`STATUS_VIEW`** (shows current White/Warm/Color + Brightness % + clock + SENSEX/strip status) |
| **Next press** *(from `STATUS_VIEW`)* | Enters **`COLOR_MODE`** — turn knob to sweep Hue (`0°–359°`, live preview) |
| **Next press** *(from `COLOR_MODE`)* | Locks color & enters **`BRIGHTNESS_MODE`** — turn knob (`10%–100%`); press again to return to `STATUS_VIEW` |
| **Double-click** *(2 taps)* | Instant **Cool Tube White** (`~6500K`, `70%` brightness) |
| **Triple-click** *(3 taps)* | Instant **Warm Cozy Light** (`~2700K`, `70%` brightness) |
| **Long press (`1.5 s`)** | Toggles Wipro Smart Bulb **ON / OFF** |
| **Any click during alert/siren** | Instantly dismisses the active notification or midnight siren |

*(OLED auto-blanks after `25 s` idle to prevent burn-in, and syncs live whenever you change the bulb from Smart Life app or bedside gestures.)*

### Bedside Stealth Pod (`ESP #1` + `VL53L5CX` 30 Hz ToF)

| Hand Gesture (`7–50 cm` in front of pod) | Result |
|---|---|
| **Quick Wave / Swipe** (`35–480 ms` pass or quick across-sensor swipe) | Toggles **Wipro Smart Bulb ON / OFF** immediately on hand exit (or dismisses an active alert) |
| **Steady Palm Hold (`0.55 s`)** (hold palm stationary `>= 10 cm` above sensor) | Fires **live in-place at `0.55 s`**: toggles **Magic Home LED Strip `PARTY MODE <-> OFF`** with `0 ms` impact on bulb controls |

### Default Daily Automations (`bulb_config.json` — Edit Without Touching C++)

| Schedule (IST, customizable) | Target | Behavior |
|---|---|---|
| **Google Calendar (T-5 min)** | Smart Bulb | Neon Blue (`225°`) ×3 blinks -> restores prior bulb state |
| **Unread Gmail** *(inbox, <1h, non-self)* | Smart Bulb | Red (`0°`) ×3 crisp flashes -> restores prior state |
| **`23:30 – 23:45` Daily** | LED Strip | 12-stop Graded Neon **Party Mode** -> auto-OFF at `23:45` |
| **`23:59 – 00:00` Daily** | Smart Bulb | `60 s` Red/Blue **Midnight Police Siren** (wakes if OFF, restores at `00:00`, knob-dismissible) |
| **`00:00 – 08:30` Daily** | LED Strip | Dim **Warm Sleep Amber** (`RGB 26,7,0`, ~10%) whenever Smart Bulb is OFF |
| **`01:00` Daily** | Smart Bulb | Warm Sunset (`25°`) ×3 slow blinks -> dims to `15%` warm white (skipped if already OFF) |
| **`01:30` / `08:30` / `240 min` ON** | Smart Bulb | **Longevity Guard**: soft auto-OFF + `70%` per-session default brightness cap (manual override allowed) |
| **`09:15–10:30` & `19:00–20:00` Mon–Fri** | LED Strip | **BSE SENSEX (`^BSESN`)**: Green (`>= 0%`) or Red (`< 0%`), auto-OFF on weekends/holidays |

---

## 4. Prerequisites (macOS & Linux)

1. **Install [`uv`](https://docs.astral.sh/uv/)** (automatically manages Python 3.12, PlatformIO, `esptool`, `tinytuya`, and CAD tools — no global pip/PlatformIO setup required):
   ```bash
   curl -LsSf https://astral.sh/uv/install.sh | sh
   ```
2. **Linux USB serial access** (skip on macOS): add yourself to `dialout` (Ubuntu/Debian/Fedora) or `uucp` (Arch) and re-login so `./flash.sh` can open `/dev/ttyACM0` / `/dev/ttyUSB0`:
   ```bash
   sudo usermod -aG dialout "$USER"
   ```
3. **Clone the repository**:
   ```bash
   git clone https://github.com/kshtjkumar/smart-bulb-desk-portal.git
   cd smart-bulb-desk-portal
   ```

---

## 5. Step-by-Step Build Guide

### Step 1 — Create Your Gitignored Secret Files (`0600`)

All real credentials live in gitignored files (`secrets.h`, `.env`, `.flash_boards.env`) and are never committed:

```bash
cp .env.example .env
cp esp_hotspot/include/secrets.h.example esp_hotspot/include/secrets.h
cp esp_notifier/include/secrets.h.example esp_notifier/include/secrets.h
# Optional: lock your ESP #1 / ESP #2 MACs so ./flash.sh refuses accidental cross-flashing
cp .flash_boards.env.example .flash_boards.env
chmod 600 .env .flash_boards.env esp_hotspot/include/secrets.h esp_notifier/include/secrets.h
```

### Step 2 — Wire & Flash **ESP #1** (`esp_hotspot/`, Optional on Direct Home Wi-Fi)

*(Skip to Step 3 if using Topology C — single ESP32 directly on your home router.)*

1. **Wire `VL53L5CX`** (optional) to `ESP32-C3` strictly at **`3.3V`**: `GND -> GND`, `3V3 -> 3V3`, `SDA -> GPIO 6`, `SCL -> GPIO 7` ([PORTAL_HARDWARE.md](PORTAL_HARDWARE.md#2-verified-gpio-pinouts)).
2. **Edit `esp_hotspot/include/secrets.h`**:
   - **Campus / Enterprise `WPA2-Enterprise`**: set `UPSTREAM_SSID`, `EAP_USERNAME`, `EAP_PASSWORD` (leave `UPSTREAM_PASS ""`).
   - **Home `2.4 GHz WPA2-PSK`**: set `UPSTREAM_SSID` and `UPSTREAM_PASS` (`8..64` chars), leave `EAP_USERNAME ""` and `EAP_PASSWORD ""`.
   - Set your private SoftAP name/password (`AP_SSID`, `AP_PASS` `8..63` chars).
   - *(You can also leave credentials blank and set them later over USB serial via `ssid <name>` + `set <user> <pass>` or `setpsk <pass>`.)*
3. **Plug ONLY ESP #1 into USB and flash**:
   ```bash
   ./flash.sh check      # Prints chip type & MAC (optionally paste MAC into .flash_boards.env as ESP1_MAC)
   ./flash.sh hotspot    # Auto-detects ESP32-C3 / ESP32-S3 on macOS (/dev/cu.*) & Linux (/dev/ttyACM*/USB*)
   ./flash.sh monitor    # Verify: sta_ok=YES, ap_up=YES, napt=ON, tof=ON (press Ctrl+C to exit)
   ```

### Step 3 — Pair Tuya Smart Bulb & Extract `BULB_ID` + `BULB_LOCAL_KEY`

1. Install **Smart Life** (or **Tuya Smart**) on your phone *(vendor apps like Wipro Next block QR local-key extraction)*.
2. Reset the bulb (power cycle OFF–ON **3×** until fast blinking) and pair it onto **`esp_iot_ap`** (or your `2.4 GHz` home Wi-Fi).
3. In Smart Life, find your **User Code**: **Me -> Settings -> Account and Security -> User Code**.
4. Connect your computer to **`esp_iot_ap`** (or same home Wi-Fi) and run the QR key extractor (auto-writes `BULB_ID` & `BULB_LOCAL_KEY` to `.env` with `0600` permissions):
   ```bash
   uv run --python 3.12 --with tuya-device-sharing-sdk==0.2.15 --with cryptography --with qrcode --no-build tools/get_key_qr.py
   ```
   Scan the terminal QR code in Smart Life (**Home -> `+` -> Scan -> Confirm Login**). *(Tip: pass `--light-bg` on light terminals, or `--qr-png qr.png` to save an image — add `--open-qr` on macOS to open automatically.)*
5. Probe and live-test your bulb:
   ```bash
   uv run --python 3.12 --with tinytuya==1.21.1 --no-build tools/test_bulb.py probe
   uv run --python 3.12 --with tinytuya==1.21.1 --no-build tools/test_bulb.py alert calendar
   ```

### Step 4 — *(Optional)* Provision Magic Home LED Strip & Copy `STRIP_MAC`

Provision `AK001-ZJ21410` offline onto `esp_iot_ap` (zero phone app required):

1. Set `WIFI_SSID` and `WIFI_PASS` in `esp_notifier/include/secrets.h` first (the provisioner reads them locally without printing passwords).
2. Reset the strip controller (unplug/replug **4×** until it flashes and broadcasts `LEDnetXXXXXX`), join `LEDnetXXXXXX` on your computer, and run:
   ```bash
   python3 -B tools/setup_magichome.py provision
   ```
3. Reconnect your computer to `esp_iot_ap`, scan to discover your strip's **12-hex MAC**, and test it:
   ```bash
   python3 -B tools/setup_magichome.py scan
   python3 -B tools/setup_magichome.py status <STRIP_IP>
   python3 -B tools/setup_magichome.py party <STRIP_IP>
   ```
4. Copy the 12-hex MAC printed by `scan` (e.g. `A1B2C3D4E5F6`) into **`#define STRIP_MAC`** in `esp_notifier/include/secrets.h` (this overrides the placeholder in `bulb_config.json` without dirtying git!).
   *(Note: If Red and Green are swapped on your physical LED strip, edit `"wiring": "RGB"` or `"GRB"` in `bulb_config.json` or run `strip wiring rgb|grb` over ESP #2 serial.)*

### Step 5 — *(Optional)* Deploy Google Calendar + Gmail + SENSEX Apps Script Feed

1. Open [Google Apps Script](https://script.google.com) -> **New project**.
2. Paste [apps_script/notifications_feed.gs](apps_script/notifications_feed.gs).
3. Select `setupToken` in the toolbar and click **Run** once -> approve permissions -> open **Project Settings -> Script Properties** and copy `API_TOKEN`.
4. Click **Deploy -> New deployment -> Web app** (`Execute as: Me`, `Who has access: Anyone`) -> copy the `/exec` URL.
5. Verify JSON output:
   ```bash
   curl -L "<WEB_APP_URL>?token=<API_TOKEN>"
   ```

### Step 6 — Wire & Flash **ESP #2** (`esp_notifier/`) & Link Bedside Gestures

1. **Wire Desk Console** (`ESP32-S3`) strictly at **`3.3V`** ([PORTAL_HARDWARE.md](PORTAL_HARDWARE.md#2-verified-gpio-pinouts)):
   - **OLED (`GND-VCC-SCL-SDA`!)**: `GND -> GND`, `VCC -> 3V3`, `SCL -> GPIO 9`, `SDA -> GPIO 11`
   - **Rotary Encoder (`M274`/`KY-040`)**: `+ -> 3V3`, `GND -> GND`, `CLK -> GPIO 4`, `DT -> GPIO 5`, `SW -> GPIO 6`
2. **Edit `esp_notifier/include/secrets.h`**:
   - Set `WIFI_SSID` / `WIFI_PASS` (`esp_iot_ap` or your home 2.4 GHz Wi-Fi).
   - Paste `BULB_ID`, `BULB_LOCAL_KEY`, and `BULB_IP` from `.env` (leave `BULB_VERSION 0` for auto-probe `3.5 -> 3.4 -> 3.3`).
   - Generate a random `WEBHOOK_TOKEN` (e.g. `openssl rand -hex 16`) — required for HTTP `/health`, `/alert`, `/portal`, and ESP #1 bedside gestures.
   - Optionally paste `FEED_URL`, `FEED_TOKEN`, and `STRIP_MAC`.
3. **Customize schedules/colors** (optional): edit [bulb_config.json](bulb_config.json) (all timings, colors, timezone offset `tz_offset_mins`, sleep/siren/strip schedules — `./flash.sh notifier` automatically validates and regenerates `esp_notifier/include/bulb_config.h`).
4. **Plug ONLY ESP #2 into USB and flash**:
   ```bash
   ./flash.sh check      # Note ESP #2 MAC (paste into .flash_boards.env as ESP2_MAC & esp_hotspot secrets.h as NOTIFIER_MAC)
   ./flash.sh notifier   # Syncs bulb_config.json -> compiles -> flashes ESP32-S3 / ESP32 / ESP32-C3
   ./flash.sh monitor    # Run 'status', 'oled test', 'probe', 'test calendar', 'strip status'
   ```
5. **Link ESP #1 Bedside Gestures -> ESP #2** *(Duo only)*:
   - Set `NOTIFIER_MAC` = ESP #2's MAC and `NOTIFIER_TOKEN` = ESP #2's `WEBHOOK_TOKEN` in `esp_hotspot/include/secrets.h` (and re-run `./flash.sh hotspot`), **or** set them live over ESP #1 serial without re-flashing:
     ```text
     tof mac <ESP2_MAC>
     tof token <WEBHOOK_TOKEN>
     tof test          # Toggles Wipro bulb from ESP #1
     tof test strip    # Toggles Magic Home LED strip Party Mode from ESP #1
     ```

### Step 7 — 3D Print & Assemble the Art Deco V2 Enclosures (`case/`)

1. Print **`case/stl/artdeco_desk_fit_test.stl`** **FIRST** (`8.3 g`, `~15 min`) to confirm your printer's knob D-shaft bore (`4A`/`4B`/`4C`), M7 rotary bore, OLED pocket, and ESP32 widths before printing the main shells.
2. Slice the remaining 7 STLs with **Supports: OFF**, **Orientation: DO NOT ROTATE** (`Z = 0` flat), `0.20 mm` layer height, `3` walls, `20%` Gyroid infill (`~132.1 g` Matte Black PLA total).
3. Follow the exact assembly order in **[case/PRINT_AND_ASSEMBLY.md](case/PRINT_AND_ASSEMBLY.md)** (*install OLED + clip FIRST on Desk Console; install `VL53L5CX` with soldered pins at TOP pointing BACK + clip FIRST on Bedside Pod; slide shells onto wall backplates BEFORE plugging USB-C cables from below*).

---

## 6. Browser Simulator (`portal_sim/`)

Preview the rotary knob & Desk Portal UI in any browser — or drive your real bulb from your computer:
- **Offline UI**: open [portal_sim/index.html](portal_sim/index.html) directly in a browser.
- **Live Bulb Bridge**:
  ```bash
  uv run --python 3.12 --with tinytuya==1.21.1 --no-build tools/sim_bridge.py
  ```
  Open `http://127.0.0.1:8765`, paste the printed `X-Bridge-Token`, and toggle **Live Bridge ON**.

---

## 7. USB Serial CLI & Security Hardening

Open `./flash.sh monitor` (`115200` baud) on either board:

| Board | Essential Commands |
|---|---|
| **ESP #1 (`esp_hotspot/`)** | `status`, `clients`, `scan`, `netcheck`, `ssid <name>`, `set <user> <pass>` *(WPA2-Enterprise)*, `setpsk <pass>` *(Home WPA2-PSK)*, `ap <ssid> <pass>`, `txpower <8.5..19.5\|default>`, `tof [status\|grid\|on\|off\|test [strip]\|reinit\|token\|ip\|mac]`, `acl [status\|lock\|on\|off\|add\|del\|clear]`, `setmaster <pass>`, `unlock <pass>`, `lock` |
| **ESP #2 (`esp_notifier/`)** | `status`, `time`, `health`, `probe`, `power <on\|off>`, `test <calendar\|gmail\|discord\|sleep\|police>`, `portal`, `oled [wake\|sleep\|test\|flip\|reinit]`, `strip [status\|on\|off\|party [on\|off\|toggle]\|toggle\|auto\|scan\|market\|wiring <rgb\|grb\|brg>\|rgb <r> <g> <b>\|test <night\|red\|green\|party>\|setip <ipv4>]`, `setwifi`, `setbulb`, `setfeed`, `setwebhook`, `setmaster <pass>`, `unlock <pass>`, `lock` |

**Optional 2-Command Security Lock (Recommended after setup):**
1. **Lock SoftAP MAC Allowlist (ESP #1)**: while only your trusted devices (ESP #2, bulb, strip, laptop/phone) are connected to `esp_iot_ap`, run `acl lock` to snapshot and block unknown Wi-Fi clients automatically.
2. **Lock Serial Consoles (ESP #1 & ESP #2)**: run `setmaster <8..64_char_pass>` on each board (stored as salted SHA-256 in NVS; auto-relocks after `5 min` idle with brute-force lockout).

---

## 8. Troubleshooting Quick Reference

| Symptom | Fix |
|---|---|
| **OLED stays blank after boot** | Check GoldenMorning pin order (**`GND` is Pin 1, `VCC` is Pin 2**!) and `3V3` supply. Run `oled reinit` over ESP #2 serial; if upside-down, run `oled flip` (persisted in NVS). |
| **ESP #1 won't boot when `VL53L5CX` is wired** | You wired to a boot strapping pin (`GPIO 2/8/9`). Move sensor strictly to **`SDA = GPIO 6`**, **`SCL = GPIO 7`**, `3V3`. |
| **Bedside wave detected on ESP #1 (`waves` increments), bulb doesn't toggle** | Confirm `NOTIFIER_TOKEN` on ESP #1 matches `WEBHOOK_TOKEN` on ESP #2 (`tof token <tok>`) and `NOTIFIER_MAC` matches ESP #2's MAC (`tof mac <mac>`). Run `tof test` to verify HTTP `200`/`202`. |
| **Magic Home LED strip shows Green when Red is commanded** | Run `strip wiring grb` (or `rgb`) on ESP #2 serial and update `"wiring"` in [bulb_config.json](bulb_config.json). |
| **Linux `./flash.sh` says permission denied on `/dev/ttyACM0`** | Run `sudo usermod -aG dialout "$USER"`, log out & back in, or pass `--port /dev/ttyACM0`. |

---

## 9. Automated Offline Test Suite

Runs all 7 verification stages (Apps Script VM tests, `flash.sh` check, `sim_bridge` tests, 11 UBSan C++17 host suites, C++ <-> `tinytuya` v3.3/v3.4/v3.5 wire interop, all 5 PlatformIO firmware builds, and ESP32-S3 ELF ISR IRAM disassembly audit):

```bash
PYTHONDONTWRITEBYTECODE=1 bash tests/run_all_tests.sh
```

For full protocol details, FreeRTOS worker design, watchdogs, and security invariants, see **[ARCHITECTURE.md](ARCHITECTURE.md)**.
