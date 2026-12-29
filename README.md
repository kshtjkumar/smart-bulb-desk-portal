# Dual-ESP32 Smart Bulb & LED Strip Desk Portal

A standalone, **100% local-LAN** dual-ESP32 smart-room controller combining a **Tuya Wi-Fi Smart Bulb (`v3.5`/`v3.4`/`v3.3`)**, optional **Magic Home Wi-Fi LED Strip**, a wall-mounted **OLED + Rotary Knob Desk Console (`ESP32-S3`)**, a wireless **Bedside Hand-Gesture Pod (`ESP32-C3` + `VL53L5CX` 30 Hz ToF)** that doubles as a **WPA2-Enterprise or Home WPA2-PSK NAT Hotspot**, optional **Google Calendar / Gmail / BSE SENSEX** alerts, and **screwless, support-free 3D-printable Matte Black Art Deco enclosures**.

- **Zero cloud lag for room control**: Knob, OLED, bedside hand gestures, daily schedules, and LED strip all run directly over local LAN TCP (`6668` / `5577`).
- **Modular & hot-plug safe**: Build the full Duo or start with just **1 ESP32 + 1 Tuya Bulb** — OLED, rotary knob, LED strip, bedside ToF pod, and Google Apps Script are all optional.
- **Open-source hardware & software**: Parametric Python CAD + ready-to-print STLs + firmware + 7-stage offline test suite under the [MIT License](LICENSE).

<p align="center">
  <img src="case/renders/desk_console_studio_preview.jpg" width="49%" alt="Matte Black Art Deco Desk Console Concept Preview" />
  <img src="case/renders/bedside_pod_studio_preview.jpg" width="49%" alt="Matte Black Art Deco Bedside Stealth Pod & Room Set Concept Preview" />
</p>
<p align="center">
  <em>Concept studio previews (calibrated print dimensions: Desk Console 54 × 112 × 50 mm, Bedside Pod 46 × 80 × 46 mm — engineering views below).</em>
</p>

<p align="center">
  <img src="case/renders/case_overview.png" width="31%" alt="Desk Console Art Deco V2 CAD Overview" />
  <img src="case/renders/esp1_overview.png" width="31%" alt="Bedside VL53L5CX Stealth Pod CAD Overview" />
  <img src="case/renders/wiring_diagram.png" width="31%" alt="Desk Console & Bedside Pod Wiring Diagram" />
</p>

**Documentation:** [PORTAL_HARDWARE.md](PORTAL_HARDWARE.md) (BOM & pinouts) · [case/PRINT_AND_ASSEMBLY.md](case/PRINT_AND_ASSEMBLY.md) (3D print & assembly guide) · [ARCHITECTURE.md](ARCHITECTURE.md) (protocols, RTOS & fail-safe internals)

---

## 1. Choose Your Network Setup

| Topology | Best For | How Devices Connect |
|---|---|---|
| **A. Full Duo — Enterprise / Campus `WPA2-Enterprise`** | Dorms or offices where smart bulbs cannot join `WPA2-Enterprise` directly | **ESP #1** (`esp_hotspot/`) logs into `WPA2-Enterprise` (`EAP_USERNAME`/`EAP_PASSWORD`), creates private NAT SoftAP `esp_iot_ap` (`192.168.4.x`), and reads bedside ToF gestures. **ESP #2**, Bulb, and Strip join `esp_iot_ap`. |
| **B. Full Duo — Home `2.4 GHz WPA2-PSK`** | Home setups wanting both Desk Console + wireless Bedside Gesture Pod on an isolated IoT subnet | **ESP #1** connects to your home 2.4 GHz Wi-Fi via `UPSTREAM_PASS` (or `setpsk` CLI), runs `esp_iot_ap` + bedside ToF gestures. **ESP #2**, Bulb, and Strip join `esp_iot_ap`. |
| **C. Single-ESP Desk Console (Home Router Direct)** | Minimal build without hotspot or bedside pod | Skip `esp_hotspot/`. Point **ESP #2** (`WIFI_SSID`/`WIFI_PASS`), Tuya Bulb, and optional Magic Home Strip directly at your `2.4 GHz` home router. |

---

## 2. Bill of Materials (BOM)

| Part | Tested Spec | Required? | Where Used |
|---|---|---|---|
| **ESP32-S3 DevKit** (`ESP #2`) | `ESP32-S3-N16R8`, dual USB-C (`65 × 30 mm`) | **Required** | Desk Wall Console (`esp_notifier/`) |
| **Tuya Wi-Fi Smart Bulb** | RGB+CCT Tuya `v3.3`/`v3.4`/`v3.5` (tested: Wipro 12.5W `v3.5`) | **Required** | Room bulb |
| **0.96" I2C OLED Display** | `SSD1306`/`SSD1315`/`SH1106` 4-pin (`27.5 × 27.5 mm`, `3.3V`) | Recommended | Desk Console screen (`GPIO 11` SDA / `GPIO 9` SCL) |
| **KY-040 / M274 Rotary Encoder** | `M7` collar, `6 mm` D-shaft, push switch (`3.3V`) | Recommended | Desk Console knob (`GPIO 4/5/6`) |
| **ESP32-C3 DevKit** (`ESP #1`) | `4 MB DIO` (`50 × 25 mm` up to `54.4 × 25.4 mm`) | Optional *(Duo)* | Bedside Pod / NAT Hotspot (`esp_hotspot/`) |
| **VL53L5CX ToF Imager** | `25.4 × 25.4 mm` breakout, I2C `0x29`, `3.3V` | Optional *(Duo)* | Bedside hand gestures (`GPIO 6` SDA / `GPIO 7` SCL) |
| **Magic Home Wi-Fi LED Strip** | `AK001-ZJ21410` (`0x33`, TCP `5577`) + RGB strip | Optional | Sleep glow, SENSEX indicator & Party Mode |
| **Wires, USB-C PSUs & PLA** | `13×` `9–11 cm` F-F Duponts, `2×` `5V 1A+` USB-C, `~140 g` Matte Black PLA | **Required** | Wiring & screwless wall mounts |

Detailed specs, pin cautions, and alternate MCU notes: **[PORTAL_HARDWARE.md](PORTAL_HARDWARE.md)**.

---

## 3. Controls, Hand Gestures & Schedules

### Desk Console (`ESP #2` Knob + OLED)

| Action | Result |
|---|---|
| **1st press** *(while OLED asleep)* | Wakes OLED into locked **`STATUS_VIEW`** (active White/Warm/Color + Brightness % + clock + strip/SENSEX status) |
| **Next press** *(from `STATUS_VIEW`)* | Enters **`COLOR_MODE`** — rotate knob to sweep Hue (`0°–359°`, live preview) |
| **Next press** *(from `COLOR_MODE`)* | Locks color & enters **`BRIGHTNESS_MODE`** — rotate knob (`10%–100%`); press again to return to `STATUS_VIEW` |
| **Double-click** *(2 taps)* | Instant **Cool Tube White** (`~6500K`, `70%` brightness) |
| **Triple-click** *(3 taps)* | Instant **Warm Cozy Light** (`~2700K`, `70%` brightness) |
| **Long press (`1.5 s`)** | Toggles Smart Bulb **ON / OFF** |
| **Any click during alert/siren** | Instantly dismisses the active notification or midnight siren |

*(OLED auto-blanks after `25 s` idle to prevent burn-in, and stays synced whenever the bulb is changed from the mobile app or bedside pod.)*

### Bedside Stealth Pod (`ESP #1` + `VL53L5CX` 30 Hz ToF)

| Hand Gesture (`7–50 cm` in front of pod) | Result |
|---|---|
| **Quick Wave / Swipe** (`35–480 ms` pass or quick across-sensor swipe) | Toggles **Smart Bulb ON / OFF** immediately on hand exit (or dismisses an active alert) |
| **Steady Palm Hold (`0.55 s`)** (hold palm stationary `>= 10 cm` from sensor) | Fires **live in-place at `0.55 s`**: toggles **Magic Home LED Strip `PARTY MODE <-> OFF`** with `0 ms` delay on bulb controls |

### Default Daily Automations ([bulb_config.json](bulb_config.json))

Edit colors, blink counts, timezone (`tz_offset_mins`), and schedules in JSON without modifying C++:

| Schedule (default IST) | Target | Behavior |
|---|---|---|
| **Google Calendar (T-5 min)** | Smart Bulb | Neon Blue (`225°`) ×3 blinks -> restores prior state |
| **Unread Gmail** *(inbox, <1h, non-self)* | Smart Bulb | Red (`0°`) ×3 crisp flashes -> restores prior state |
| **`23:30 – 23:45` Daily** | LED Strip | 12-stop Graded Neon **Party Mode** -> auto-OFF at `23:45` |
| **`23:59 – 00:00` Daily** | Smart Bulb | `60 s` Red/Blue **Midnight Police Siren** (wakes if OFF, restores at `00:00`, knob-dismissible) |
| **`00:00 – 08:30` Daily** | LED Strip | Dim **Warm Sleep Amber** (`RGB 26,7,0`, ~10%) whenever Smart Bulb is OFF |
| **`01:00` Daily** | Smart Bulb | Warm Sunset (`25°`) ×3 slow blinks -> dims to `15%` warm white (skipped if already OFF) |
| **`01:30` / `08:30` / `240 min` ON** | Smart Bulb | **Longevity Guard**: soft auto-OFF + `70%` per-session default brightness cap (manual override allowed) |
| **`09:15–10:30` & `19:00–20:00` Mon–Fri** | LED Strip | **BSE SENSEX (`^BSESN`)**: Green (`>= 0%`) or Red (`< 0%`), auto-OFF on weekends/holidays |

---

## 4. Prerequisites

1. **Install [`uv`](https://docs.astral.sh/uv/)** (bootstraps Python 3.12, PlatformIO, `esptool`, `tinytuya`, and CAD dependencies automatically):
   ```bash
   curl -LsSf https://astral.sh/uv/install.sh | sh
   ```
2. **Linux serial permissions** *(skip on macOS)*: add your user to `dialout` (Debian/Ubuntu/Fedora) or `uucp` (Arch) and re-login:
   ```bash
   sudo usermod -aG dialout "$USER"
   ```
3. **Clone the repository**:
   ```bash
   git clone https://github.com/kshtjkumar/smart-bulb-desk-portal.git
   cd smart-bulb-desk-portal
   ```

---

## 5. Step-by-Step Setup

### Step 1 — Initialize Configuration Files

```bash
cp .env.example .env
cp esp_hotspot/include/secrets.h.example esp_hotspot/include/secrets.h
cp esp_notifier/include/secrets.h.example esp_notifier/include/secrets.h
```

### Step 2 — Wire & Flash **ESP #1** (`esp_hotspot/`, Optional on Direct Home Wi-Fi)

*(Skip to Step 3 if connecting ESP #2 directly to your home router.)*

1. **Wire `VL53L5CX`** (optional) to `ESP32-C3` at **`3.3V`**: `GND -> GND`, `3V3 -> 3V3`, `SDA -> GPIO 6`, `SCL -> GPIO 7` ([PORTAL_HARDWARE.md](PORTAL_HARDWARE.md#2-verified-gpio-pinouts)).
2. **Edit `esp_hotspot/include/secrets.h`**:
   - **Enterprise / Campus `WPA2-Enterprise`**: set `UPSTREAM_SSID`, `EAP_USERNAME`, `EAP_PASSWORD` (leave `UPSTREAM_PASS ""`).
   - **Home `2.4 GHz WPA2-PSK`**: set `UPSTREAM_SSID` and `UPSTREAM_PASS` (`8..63` chars), leave `EAP_*` blank.
   - Set `AP_SSID` and `AP_PASS` (`8..63` chars), plus a shared random `NOTIFIER_TOKEN` (same value you will put in `WEBHOOK_TOKEN` on ESP #2).
   - *(Credentials can also be configured later over USB serial via `ssid`, `set`, or `setpsk`.)*
3. **Plug ONLY ESP #1 into USB and flash**:
   ```bash
   ./flash.sh hotspot    # Auto-detects ESP32-C3 / ESP32-S3 USB port
   ./flash.sh monitor    # Verify: sta_ok=YES, ap_up=YES, napt=ON, tof=ON (Ctrl+C to exit)
   ```

### Step 3 — Pair Tuya Smart Bulb & Extract Local Key

1. Install **Smart Life** or **Tuya Smart** on your phone *(vendor-branded apps often block QR local-key login)*.
2. Reset the bulb (power cycle OFF–ON **3×** until blinking) and pair it onto **`esp_iot_ap`** (or your `2.4 GHz` home Wi-Fi).
3. In the app, find your **User Code**: **Me -> Settings -> Account and Security -> User Code**.
4. Connect your computer to **`esp_iot_ap`** (or the same home Wi-Fi) and run the QR key tool (writes `BULB_ID` & `BULB_LOCAL_KEY` to `.env`):
   ```bash
   uv run --python 3.12 --with tuya-device-sharing-sdk==0.2.15 --with cryptography --with qrcode --no-build tools/get_key_qr.py
   ```
   Scan the terminal QR code in Smart Life (**Home -> `+` -> Scan -> Confirm Login**). *(Tip: use `--light-bg` on light terminals or `--qr-png qr.png` to save an image.)*
5. Probe and live-test your bulb:
   ```bash
   uv run --python 3.12 --with tinytuya==1.21.1 --no-build tools/test_bulb.py probe
   uv run --python 3.12 --with tinytuya==1.21.1 --no-build tools/test_bulb.py alert calendar
   ```

### Step 4 — *(Optional)* Provision Magic Home LED Strip

Configure `AK001-ZJ21410` offline onto `esp_iot_ap` without any phone app:

1. Set `WIFI_SSID` and `WIFI_PASS` in `esp_notifier/include/secrets.h` first.
2. Reset the strip controller (unplug/replug **4×** until it broadcasts `LEDnetXXXXXX`), join `LEDnetXXXXXX` on your computer, and run:
   ```bash
   python3 -B tools/setup_magichome.py provision
   ```
3. Reconnect to `esp_iot_ap` and verify connectivity (ESP #2 auto-discovers the strip automatically over UDP `48899`):
   ```bash
   python3 -B tools/setup_magichome.py scan
   python3 -B tools/setup_magichome.py party <STRIP_IP>
   ```
   *(If Red and Green are swapped on your strip, set `"wiring": "RGB"` or `"GRB"` in [bulb_config.json](bulb_config.json) or run `strip wiring rgb|grb` over ESP #2 serial.)*

### Step 5 — *(Optional)* Deploy Google Calendar + Gmail + SENSEX Cloud Feed

1. Open [Google Apps Script](https://script.google.com) -> **New project** and paste [apps_script/notifications_feed.gs](apps_script/notifications_feed.gs).
2. Select `setupToken` -> click **Run** once -> approve permissions -> copy `API_TOKEN` from **Project Settings -> Script Properties**.
3. Click **Deploy -> New deployment -> Web app** (`Execute as: Me`, `Who has access: Anyone`) -> copy the `/exec` URL.
4. Verify the endpoint:
   ```bash
   curl -L "<WEB_APP_URL>?token=<API_TOKEN>"
   ```

### Step 6 — Wire & Flash **ESP #2** (`esp_notifier/`)

1. **Wire Desk Console** (`ESP32-S3`) strictly at **`3.3V`** ([PORTAL_HARDWARE.md](PORTAL_HARDWARE.md#2-verified-gpio-pinouts)):
   - **0.96" OLED**: `GND -> GND`, `VCC -> 3V3`, `SCL -> GPIO 9`, `SDA -> GPIO 11` *(verify `GND`/`VCC` order on your PCB!)*
   - **Rotary Encoder (`KY-040`/`M274`)**: `+ -> 3V3`, `GND -> GND`, `CLK -> GPIO 4`, `DT -> GPIO 5`, `SW -> GPIO 6`
2. **Edit `esp_notifier/include/secrets.h`**:
   - Set `WIFI_SSID` / `WIFI_PASS` (`esp_iot_ap` or your `2.4 GHz` home Wi-Fi).
   - Paste `BULB_ID`, `BULB_LOCAL_KEY`, and `BULB_IP` from `.env` (leave `BULB_VERSION 0` for auto-probe `3.5 -> 3.4 -> 3.3`).
   - Set `WEBHOOK_TOKEN` (matching `NOTIFIER_TOKEN` on ESP #1 — e.g. `openssl rand -hex 16`).
   - Optionally paste `FEED_URL` and `FEED_TOKEN` from Step 5.
3. **Customize schedules/colors** (optional): edit [bulb_config.json](bulb_config.json) — `./flash.sh notifier` validates and syncs it automatically.
4. **Plug ONLY ESP #2 into USB and flash**:
   ```bash
   ./flash.sh notifier   # Syncs bulb_config.json -> compiles -> flashes ESP32-S3 / ESP32 / ESP32-C3
   ./flash.sh monitor    # Test: 'status', 'oled test', 'probe', 'test calendar', 'strip status'
   ```
   *(If you configured ESP #1 earlier without `NOTIFIER_TOKEN`, link bedside gestures live over ESP #1 serial with `tof token <WEBHOOK_TOKEN>` and verify via `tof test` / `tof test strip` — ESP #1 locates ESP #2 on `esp_iot_ap` automatically.)*

### Step 7 — 3D Print & Assemble the Enclosures (`case/`)

1. Print **`case/stl/artdeco_desk_fit_test.stl`** **FIRST** (`8.3 g`, `~15 min`) to confirm your printer's knob D-shaft bore (`4A`/`4B`/`4C`), M7 collar bore, OLED pocket, and ESP32 widths before printing the main shells.
2. Slice the remaining 7 STLs with **Supports: OFF**, **Orientation: DO NOT ROTATE** (`Z = 0` flat), `0.20 mm` layer height, `3` walls, `20%` Gyroid infill (`~132.1 g` Matte Black PLA total).
3. Follow the assembly sequence in **[case/PRINT_AND_ASSEMBLY.md](case/PRINT_AND_ASSEMBLY.md)** (*install OLED + clip FIRST sliding UP into dovetails on Desk Console; install `VL53L5CX` with soldered pins at TOP pointing BACK + clip FIRST on Bedside Pod; slide shells DOWN onto wall backplates BEFORE plugging USB-C from below*).

---

## 6. Browser Simulator (`portal_sim/`)

Preview the rotary knob & Desk Portal UI in any browser — or test against your live bulb:
- **Offline UI**: open [portal_sim/index.html](portal_sim/index.html) directly.
- **Live Bridge**:
  ```bash
  uv run --python 3.12 --with tinytuya==1.21.1 --no-build tools/sim_bridge.py
  ```
  Open `http://127.0.0.1:8765`, enter the printed `X-Bridge-Token`, and toggle **Live Bridge ON**.

---

## 7. USB Serial CLI & Optional Hardening

Open `./flash.sh monitor` (`115200` baud) on either board:

| Board | Essential Commands |
|---|---|
| **ESP #1 (`esp_hotspot/`)** | `status`, `clients`, `scan`, `netcheck`, `ssid <name>`, `set <user> <pass>` *(WPA2-Enterprise)*, `setpsk <pass>` *(Home WPA2-PSK)*, `ap <ssid> <pass>`, `txpower <8.5..19.5\|default>`, `tof [status\|grid\|on\|off\|test [strip]\|reinit\|token\|ip]`, `acl [status\|lock\|on\|off\|add\|del\|clear]`, `setmaster <pass>`, `unlock <pass>`, `lock` |
| **ESP #2 (`esp_notifier/`)** | `status`, `time`, `health`, `probe`, `power <on\|off>`, `test <calendar\|gmail\|discord\|sleep\|police>`, `portal`, `oled [wake\|sleep\|test\|flip\|reinit]`, `strip [status\|on\|off\|party [on\|off\|toggle]\|toggle\|auto\|scan\|market\|wiring <rgb\|grb\|brg>\|rgb <r> <g> <b>\|test <night\|red\|green\|party>\|setip <ipv4>]`, `setwifi`, `setbulb`, `setfeed`, `setwebhook`, `setmaster <pass>`, `unlock <pass>`, `lock` |

**Optional Security Locks:**
- **SoftAP Client Lock (`acl lock` on ESP #1)**: while only your trusted devices are connected to `esp_iot_ap`, run `acl lock` to snapshot and block unknown Wi-Fi clients.
- **Serial Console Password (`setmaster <pass>` on ESP #1 & #2)**: locks USB serial commands behind a salted SHA-256 password in NVS with `5 min` auto-relock.

---

## 8. Troubleshooting

| Symptom | Fix |
|---|---|
| **OLED stays blank after boot** | Check `GND`/`VCC` silkscreen order on your OLED PCB and confirm `3V3` supply. Run `oled reinit` over ESP #2 serial; if upside-down, run `oled flip`. |
| **ESP #1 won't boot with `VL53L5CX` connected** | Avoid ESP32-C3 boot strapping pins (`GPIO 2/8/9`). Wire strictly to **`SDA = GPIO 6`**, **`SCL = GPIO 7`**, `3V3`. |
| **Bedside gesture fires on ESP #1 (`waves` increments), bulb doesn't toggle** | Confirm `NOTIFIER_TOKEN` on ESP #1 matches `WEBHOOK_TOKEN` on ESP #2 (`tof token <tok>`). Run `tof test` to verify HTTP `200`/`202`. |
| **Magic Home LED strip shows Green instead of Red** | Run `strip wiring grb` (or `rgb`) on ESP #2 serial and update `"wiring"` in [bulb_config.json](bulb_config.json). |
| **Linux `./flash.sh` permission denied on `/dev/ttyACM0`** | Run `sudo usermod -aG dialout "$USER"`, log out & back in, or pass `--port /dev/ttyACM0`. |

---

## 9. Automated Offline Test Suite

Runs all 7 verification stages (Apps Script VM tests, `flash.sh` check, `sim_bridge` tests, 11 UBSan C++17 host suites, C++ <-> `tinytuya` v3.3/v3.4/v3.5 wire interop, all 5 PlatformIO firmware builds, and ESP32-S3 ELF ISR IRAM disassembly audit):

```bash
PYTHONDONTWRITEBYTECODE=1 bash tests/run_all_tests.sh
```

Deep protocol, FreeRTOS worker, watchdog, and security details: **[ARCHITECTURE.md](ARCHITECTURE.md)**.
