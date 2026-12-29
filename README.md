# Dual-ESP32 Smart Bulb & LED Strip Desk Portal

Standalone dual-ESP32 local smart-room system combining a **Tuya `v3.5`/`v3.4`/`v3.3` Smart Bulb** + **Magic Home Wi-Fi LED Strip** + **400 kHz SSD1306 OLED & Rotary Knob Desk Console (`ESP32-S3`)** + **Bedside `VL53L5CX` 30 Hz ToF Dual-Gesture Pod & WPA2-Enterprise NAT Hotspot (`ESP32-C3`)** + **Google Calendar / Gmail / SENSEX Feed** + **Parametric 3D-Printable Matte Black Art Deco Enclosures (`case/`)**.

> **Zero cloud dependency for local control** — knob, OLED, bedside hand gestures, schedules, and LED strip all run strictly over LAN TCP (`6668` / `5577`) on your own ESP32 SoftAP (`192.168.4.x`). Licensed under [MIT](LICENSE).

<p align="center">
  <img src="case/renders/case_overview.png" width="31%" alt="Desk Console Art Deco V2 Enclosure" />
  <img src="case/renders/esp1_overview.png" width="31%" alt="Bedside VL53L5CX Stealth Pod Enclosure" />
  <img src="case/renders/wiring_diagram.png" width="31%" alt="Desk Console & Bedside Pod Wiring Diagram" />
</p>

See [ARCHITECTURE.md](ARCHITECTURE.md), [PORTAL_HARDWARE.md](PORTAL_HARDWARE.md), [task.md](task.md), and [LICENSE](LICENSE).

## 0. First-Time Setup & Instant Flash (Plug One ESP Into USB)

1. **Copy secret templates** (all real credential files are gitignored — never committed):
   ```bash
   cp .env.example .env
   cp esp_hotspot/include/secrets.h.example esp_hotspot/include/secrets.h
   cp esp_notifier/include/secrets.h.example esp_notifier/include/secrets.h
   # Optional: lock your ESP #1 / ESP #2 MACs so ./flash.sh refuses accidental cross-flashing
   cp .flash_boards.env.example .flash_boards.env
   chmod 600 .env .flash_boards.env esp_hotspot/include/secrets.h esp_notifier/include/secrets.h
   ```
2. **Fill in your credentials** in `esp_hotspot/include/secrets.h` (upstream Wi-Fi + SoftAP + `NOTIFIER_MAC` + `NOTIFIER_TOKEN`) and `esp_notifier/include/secrets.h` (SoftAP + Tuya bulb `BULB_ID` / `BULB_LOCAL_KEY` + optional `FEED_URL` / `WEBHOOK_TOKEN` / `STRIP_MAC`), or leave them blank and configure interactively over 115200 USB serial.
3. **Build & flash either board**:

```bash
./flash.sh check      # Identify connected chip, MAC, flash size & role
./flash.sh hotspot    # Build & flash ESP #1 (NAT Hotspot + Bedside ToF)
./flash.sh notifier   # Validate bulb_config.json -> sync -> build & flash ESP #2 (Desk Portal)
./flash.sh monitor    # Open 115200 serial console (commands: help, status, time, health, portal, oled, tof, probe, power, strip, test)
```

`flash.sh` auto-detects the chip (`ESP32-C3` / `ESP32-S3` / `ESP32`) and, when `.flash_boards.env` sets `ESP1_MAC` / `ESP2_MAC`, refuses to cross-flash ESP #1 <-> ESP #2 unless `--force` is passed.

### Customize Notifications & Sleep Time (`bulb_config.json`)

Edit [bulb_config.json](bulb_config.json) (colors, blink counts, `>= 400ms` timings, toggles, IST sleep schedule & quiet hours — zero C++ edits), then flash:

```bash
./flash.sh notifier   # Auto-runs tools/sync_config.py -> bulb_config.h and uploads
```

Default sleep schedule: **`01:00` IST** Warm Sunset (`25°`) x3 slow blinks -> dim warm white (`15%`, skipped if bulb already OFF); **`mute_alerts_in_quiet_hours: false`** keeps Calendar/Gmail alerts active 24/7 (`quiet_start`/`quiet_end` ready in `bulb_config.json` if you ever want overnight muting).

Daily Midnight Police Siren (`midnight_siren` in [bulb_config.json](bulb_config.json)): **`23:59–00:00` IST (`60s`)** alternating Red (`0°`) <-> Blue (`240°`) strobe at hardware-safe `400ms` pacing; wakes the bulb if OFF and restores exact prior state at `00:00` (instant knob-click dismiss, also testable via `test police` CLI or `POST /alert {"pattern":"police"}`).

Bulb longevity & auto-cooling (`bulb_health` in [bulb_config.json](bulb_config.json)): **`01:30` IST** night auto soft-OFF, **`08:30` IST** morning auto soft-OFF, **`240` min (4 hr)** max continuous-ON thermal cool-off guard (polled every `300s`), and **`default_max_brightness_pct: 70`** (caps fresh turn-ON brightness to `70%` once per ON session, while allowing manual brightness raises above `70%` until next OFF and keeping alerts at `100%`). Soft-OFF keeps wall power ready (~0.3–0.5W standby) so 24/7 Calendar/Gmail alerts still wake the bulb and restore back to OFF.

### Verified Hardware Map & Clean Folder Layout

| Component | Board / Spec | MAC / Endpoint | Firmware / Folder |
|---|---|---|---|
| **ESP #1 (NAT Hotspot)** | ESP32-C3 (4MB DIO) | `02:11:22:33:44:01` / `192.168.4.1` | [esp_hotspot/](esp_hotspot/) |
| **ESP #2 (Notifier)** | ESP32-S3 (`16MB` / `N16R8`) | `02:11:22:33:44:02` / `192.168.4.10` | [esp_notifier/](esp_notifier/) |
| **Wipro 12.5W Bulb** | Tuya `v3.5`, Type B | `02:11:22:33:44:03` / `192.168.4.12:6668` | Controlled by `esp_notifier/` |
| **Magic Home LED Strip** | `AK001-ZJ21410` (`0x33`, v10) | `021122334404` / `192.168.4.17:5577` | Night sleep glow + SENSEX status |
| **Patterns & Schedules** | Single JSON config | Bulb + sleep + `led_strip` (IST) | [bulb_config.json](bulb_config.json), [sync_config.py](tools/sync_config.py) |
| **Cloud Feed** | Google Apps Script | `apps_script/notifications_feed.gs` | [apps_script/](apps_script/) |
| **Mac CLI Tools & Sim** | Python + HTML UI | Bulb/Magic Home CLI + bridge + UI | [tools/](tools/), [portal_sim/](portal_sim/) |
| **3D Art Deco V2 Duo** | Parametric CSG (`trimesh`/`manifold3d`) | Matte Black Desk Console (5 STLs) + Bedside VL53L5CX Pod (3 STLs) | [case/](case/), [PORTAL_HARDWARE.md](PORTAL_HARDWARE.md) |
| **Test Suite** | 7-stage offline suite | `bash tests/run_all_tests.sh` | [tests/](tests/) |

## 1. ESP #1 Clean NAT Hotspot (`esp_hotspot/`)

Clean WPA2-Enterprise (`campus-wpa2e`) -> SoftAP (`esp_iot_ap`) NAT router (`esp32-c3-devkitm-1` default; `esp32-s3-devkitc-1` optional):
1. Copy `esp_hotspot/include/secrets.h.example` to `esp_hotspot/include/secrets.h` (gitignored, `0600`) and fill in your upstream Wi-Fi + SoftAP + optional `NOTIFIER_MAC`/`NOTIFIER_TOKEN`/`MASTER_PASS`. Also editable over 115200 USB serial (`set <user> <pass>`, `ap <ssid> <pass>`).
2. Re-flash anytime with:
   ```bash
   ./flash.sh hotspot
   ./flash.sh monitor
   ```
3. **SoftAP MAC Allowlist (ACL), Bedside VL53L5CX Wave Toggle & Serial Master Password** (NVS-persisted):
   - **Bedside Dual-Gesture Control (`esp_hotspot/include/wave_gesture.h`)**: Optional `SmartElex VL53L5CX` (`4×4 @ 30 Hz`, `CLOSEST` target order, `124B` single-chunk atomic frame read w/ `(msize & 3) == 0` alignment, exact ST 8-byte UI footer boundary (`i + 8 == data_read_size`, non-all-`0xFF`) & core-block bitmask verification preventing mid-read `0xFF`/`0x00` stale-distance `/4` phantom waves, `8ms` poll cadence, I2C `0x29`, strapping-free `SDA=GPIO 6, SCL=GPIO 7`, `3V3`, `400 kHz -> 100 kHz` automatic Dupont fallback on bus errors). Open-drain 9-clock I2C stuck-bus recovery (`SDA == HIGH && SCL == HIGH` verified) + fast `<2ms` boot probe skips init cleanly when unplugged or `tof off`, non-reentrant `pollBedsideTof(nowMs, allowReinit)` prevents 86 KB ULD reloads inside nested network/HTTP/scan waits, silent `1.5s -> 30s` (`60s` after `>= 3` stall reinits) exponential auto-reinit recovers from I2C disconnects without tight-looping, early-abort ULD patches (`patch_vl53l5cx.py`, incl. `init`/`set_resolution`/`start_ranging`/`set_power_mode`/`stop_ranging`/`check_data_ready`) prevent `~20.1s` cascading poll freezes & stale `streamcount` corruption, and a `900ms`/`45`-poll RAM-brownout frame-stall watchdog automatically re-uploads the 86 KB ULD firmware if a `3V3` Dupont bounce resets the flashless `VL53L5CX` to ROM idle. Per-zone adaptive background subtraction (`WaveConfig::forRangingHz(30)`, `60mm` foreground delta w/ `[70..154mm]` near-clutter non-dead-zoning & `>= 30`-frame `~1.0s` stall-proof clutter latching) learns static desk/nightstand/wire clutter and classifies two zero-lag gestures in `70..500mm` (`25mm` in front of close latched clutter, `target_status` `5/6/9/10`, `350ms` cooldown):
     1. **Quick Wave (`35..480ms` pass + exit, or `<= 650ms` lateral `c0 <-> c3` / `r0 <-> r3` swipe across `>= 1.25` grid cells, `>= 2` consecutive frames across `>= 2` foreground zones)** -> toggles **Wipro Bulb ON / OFF** in `0ms` on hand exit (or dismisses an active alert/police siren) via Priority-1 `POST /portal {"action":"toggle_power","seq":N}`.
     2. **Live `0.55s` Stationary Palm Hold (`>= 550ms` stationary X/Y/Z hold over sensor, `>= 7` hold-valid frames & `>= 4` steady `<= 95mm/frame` median-depth transitions, majority & `>= 2` foreground zones `>= 95mm` so 1 drooping finger never vetoes 5 palm zones, 1-frame `<= 45ms` `status=255` ToF dropout bridge, and `< 95mm` pillow lift-off reset; also catches `481..549ms` stationary exit)** -> **fires immediately in `0.55s` while your hand is still hovering** so the LED strip visibly switches **`PARTY MODE <-> STRIP OFF`** right before your eyes, then waits cleanly in `HOLD_REL` for hand release (`5.0s` / `90`-frame clutter latch guard ensures your hand is never masked as furniture) via Priority-2 `POST /portal {"action":"toggle_strip_party","seq":N}` (independent `BedsideToggleDeliveryLoop` channels sharing a single monotonic non-zero `seq` counter with `<= 8ms`-sliced non-blocking TCP connect + instant Priority-1 Bulb preemption of in-flight Strip webhook waits so strip cooldown/retries never block or delay a bulb quick wave!).
     Checks SoftAP station association in `10 µs`, resolves ESP #2's `192.168.4.x` IP dynamically by MAC (`02:11:22:33:44:02`) via 4-tier SoftAP DHCP/ARP/`AP_STAIPASSIGNED` cache + target-MAC ARP-verified authenticated `.10..20` `/health` 1-candidate-per-tick auto-locator, and delivers via non-blocking 3-attempt (`0/280/650ms`) `BedsideToggleDeliveryLoop` (`350ms` per-channel post-success floor + `>8`-in-`8s` -> `1.5s` flutter burst-breaker + `expireStaleTimers()` 49.71-day rollover protection + `abortPermanent()` short-circuit on HTTP `4xx`/`503`). Configure token once via `tof token <webhook_token>` (or `#define NOTIFIER_TOKEN` in `esp_hotspot/include/secrets.h`); CLI: `tof [status|grid|on|off|test [strip]|strip|reinit|token <tok>|ip <ipv4>|mac <mac>]`.
   - **MAC Allowlist** (disabled by default to avoid lockouts; max 16 unicast MACs): run `acl lock` while only your trusted devices (ESP #2, bulb, strip, Mac/phone) are connected to snapshot & enable ACL in one command, or manage via `acl status|add|del|on|off|clear`. Unauthorized MACs are immediately deauthenticated (`esp_wifi_deauth_sta`) on join + verified on a `5s` background sweep.
   - **Serial Master Password** (salted SHA-256 in NVS, never plaintext): run `setmaster <pass>` (`8..64` printable non-space ASCII chars) over `./flash.sh monitor` to lock `clients`, `status`, `acl`, `tof`, `scan`, `set`, `ap`, `clear`, and DHCP MAC logs behind `unlock <pass>` (auto-relocks after `5m` idle; `30s`/`120s` brute-force lockout after `3`/`6` failed attempts; `lock` / `clearmaster`).

## 2. Milestone 0: Bulb Local Key & Live Control Test

1. **Re-pair bulb in Smart Life (iPhone)**:
   - Install **Smart Life** (or **Tuya Smart**) app on iPhone (Wipro Next blocks QR key extraction).
   - Reset Wipro 12.5W bulb (power cycle OFF-ON 3x until fast blinking) and pair onto `esp_iot_ap`.
2. **Extract `device_id` + `local_key` via QR login** (auto-writes `.env` with `0600` permissions):
   - In Smart Life: **Me -> Settings -> Account and Security -> User Code**.
   - Run:
     ```bash
     ~/.local/bin/uv run --python 3.12 --with tuya-device-sharing-sdk==0.2.15 --with cryptography --with qrcode --no-build tools/get_key_qr.py
     ```
   - Scan the QR inside Smart Life (**Home -> '+' / Scan -> Confirm Login**). *(Optional flags: `--light-bg`, `--ip <bulb_ip>`, `--qr-png <path> --open-qr`, `--auto-select`.)*
3. **Probe & test live bulb**:
   ```bash
   ~/.local/bin/uv run --python 3.12 --with tinytuya==1.21.1 --no-build tools/test_bulb.py probe
   ~/.local/bin/uv run --python 3.12 --with tinytuya==1.21.1 --no-build tools/test_bulb.py alert calendar
   ```

## 3. Milestone 1 & 2: Google Calendar + Gmail Web App Feed

1. Open [Google Apps Script](https://script.google.com) -> **New project**.
2. Paste `apps_script/notifications_feed.gs` (unified Calendar + Gmail + cached SENSEX with per-section fault isolation).
3. Select `setupToken` and click **Run** once:
   - Grant Google permissions; open **Project Settings -> Script Properties** and copy `API_TOKEN`.
4. **Deploy -> New deployment -> Web app** (`Execute as: Me`, `Who has access: Anyone`) -> copy `/exec` URL.
5. Verify JSON endpoint:
   ```bash
   curl -L "<WEB_APP_URL>?token=<API_TOKEN>"
   ```

## 4. Standalone ESP32 #2 Firmware (`esp_notifier/`)

Supports Tuya LAN v3.5/v3.4/v3.3 (`-Os`, `16 KB` `loopTask` stack across all targets + isolated `12 KB` Core-0 FreeRTOS `https_poll` background TLS worker task + isolated `8 KB` Core-0 FreeRTOS `strip_ctrl` background Magic Home TCP `:5577` worker task w/ 64-byte sliding-window `0x81` stream resync), 60s Calendar + Gmail feed polling (`httputil::validateFeedUrlAndToken` host `<128B` & `3x` `%XX`-encoded URL `<512B` validation, staggered `12s` after boot, exponential backoff up to `5m` on transport, `{"ok":false}`, or invalid-config failures without `100 Hz` spin, rebooting on cloud outage, or blocking `loopTask`), port 80 HTTP webhooks (`250ms` socket write timeout, `500ms` pre-auth header & body deadlines, `1s` max request cap + per-IP `HttpAuthBackoffTable` `2s..30s` brute-force guard clearing only after complete body delivery, `/health` incl. `strip_party_active`, `/alert` w/ `5s` cooldown, `/portal` incl. non-stalling idempotent `toggle_power` w/ `<5ms` `202` cold-queue handoff or `<=450ms` `sentSeq`/target-DPS-verified hot fast-path latching pre-send `outTargetOn` against lost-ACK toggle reversal, async `<3ms` `202` `toggle_strip_party` + explicit `strip_party` + `strip_auto` w/ strict `uint32_t` optional `seq` validation backed by `StripControlLoop` same-target coalescing, 3-attempt `0/350/900ms` `0x81`-verified internal recovery & slot-aware `StripOverridePolicy` holds incl. unsynced-clock post-expiry safety shutoff so Magic Home `:5577` settles/offline retries never block Wipro Bulb `:6668`, paced/backoff-aware `rotate`/`set_hsv`/`set_white`, `double_press` Tube White, `triple_press` Warm Light), M4 `M274`/`KY-040` rotary encoder (`ENABLE_PORTAL_HW 1`: `IRAM_ATTR` encoder & `SW=GPIO 6` race-free `always_inline` edge-capture `ButtonEdgeReplayBuffer`, 1st press wakes OLED `STATUS_VIEW`, 2nd press `COLOR_MODE`, 3rd press `BRIGHTNESS_MODE`, 2× click Cool Tube White, 3× click Warm Light, `1.5s` hold ON/OFF), `0.96"` Blue `SSD1306`/`SSD1315`/`SH1106` `400 kHz` Fast-Mode I2C OLED live UI (`SDA=GPIO 11, SCL=GPIO 9`, `5ms` probe / `15ms` transfer timeouts, open-drain 9-clock bus recovery, partial-page NACK `lastSentValid_` invalidation, auto `100 kHz` fallback + `60`-frame `400 kHz` self-restore, `30 FPS` coalesced dirty-page flush & `>=120ms` `OledPowerRetryGate` wake/sleep failure throttling live across wait loops, `180°` rotated `0xA0`/`0xC0` default, `25s` anti-burn-in auto-sleep syncing `STATUS_VIEW` even when unplugged/detached, `"STRIP PARTY"` / `"LED PARTY"` `STATUS_VIEW` priority over cached `SENSEX`, `"BEDSIDE LIGHT ON/OFF"` & `"LED STRIP PARTY ON/STRIP OFF"` confirmed `3.5s` toasts, closed-loop 1-in-flight `LiveBulbPacer` `160 ms` stream / `85 ms` settle + passive two-way Tuya DPS `20..24`/`1..5` & `3s`-debounced 32-bit NVS `portal_st` visual sync (`1.5s` post-Wi-Fi fast boot sync, truthful `WHITE`/`WARM` `TURN:COLOR` `COLOR_MODE` prior to rotation, `disconnectPreservingUnsolicited()` post-`FIN` drain) + `IdempotentPowerRetryQueue` 3-attempt power recovery + `2m -> 5m -> 15m` discovery anti-flood cooldowns + `30s -> 300s` offline bulb poll backoff & `<=2`-try scheduled night caps + `6s` user-interaction priority shield & `hasClient()` preemption, `oled [wake|sleep|test|flip|reinit]` CLI), and `<=512B`/`<=4`-line bounded Serial NVS CLI:
1. Copy `esp_notifier/include/secrets.h.example` to `esp_notifier/include/secrets.h` (gitignored, `0600`) and fill in SoftAP, bulb, feed, webhook, `STRIP_MAC`, and optional serial `MASTER_PASS` credentials. Also configurable over 115200 USB serial (`unlock <pass>`, `setwifi`, `setbulb`, `setfeed`, `setwebhook`, `setmaster`, `lock`).
2. Re-flash anytime (`ESP32-S3`, `ESP32-C3`, or `ESP32` auto-detected) with:
   ```bash
   ./flash.sh notifier
   ```

## 5. Desk Portal Simulator & Local Bridge (`portal_sim/`)

Test the rotary knob + Desk Portal browser UI before assembling Phase 2 hardware ([PORTAL_HARDWARE.md](PORTAL_HARDWARE.md)):
- **Offline UI**: open `portal_sim/index.html` in any browser.
- **Live Bulb Control from Mac**:
  ```bash
  ~/.local/bin/uv run --python 3.12 --with tinytuya==1.21.1 --no-build tools/sim_bridge.py
  ```
  Open `http://127.0.0.1:8765`, enter the printed `X-Bridge-Token`, and turn Live Bridge ON.

## 6. Magic Home Wi-Fi LED Strip ([tools/setup_magichome.py](tools/setup_magichome.py) & `esp_notifier/`)

Zero-dependency offline provisioning + autonomous ESP #2 automation for `AK001-ZJ21410` (`021122334404`, TCP `5577` 8-byte `0x31` RGB frames):
- **Autonomous Schedule (`led_strip` in [bulb_config.json](bulb_config.json))**:
  - **Night Sleep Glow (`00:00–08:30` IST, daily)**: Turns strip ON in dim Warm Sleep Amber `RGB(26, 7, 0)` (~10% brightness) when the Wipro bulb is **OFF** (polls bulb every `30s` at night + reacts `< 1s` to Tuya unsolicited pushes); turns strip OFF if bulb turns ON or at `08:30`.
  - **Graded Neon Party Mode (`23:30–23:45` IST, daily)**: Starts 12-stop smooth color-wheel `0x51` fade (`gradual` `0x3A`, `delay=5`) daily regardless of bulb power state, then auto-OFF at `23:45`.
  - **BSE SENSEX Open (`09:15–10:30` IST, Mon–Fri)** & **Evening Close (`19:00–20:00` IST, Mon–Fri)**: ESP #2 fetches Yahoo Finance `^BSESN` directly over TLS (`query1` + `query2` fallback, builtin DigiCert CA bundle, `8KB` response cap, `1m` cadence near market windows / `30m` idle / `5m` error backoff, with HTTP `Date` wall-clock fallback and monotonic `market_ts` merging against Apps Script `market` cache) -> **Red `RGB(255, 0, 0)`** (`change_pct < 0%`) or **Green `RGB(0, 255, 0)`** (`>= 0%`), accommodating Yahoo's 15m BSE delay for a full `60m` morning glow (`09:30–10:30` IST), auto-OFF at `10:30` / `20:00`, stays OFF on weekends/market holidays.
  - **100% PWM Note**: Single-channel colors like `(0, 255, 0)` already drive `255/255` PWM on `AK001-ZJ21410`; all-channel white `(255, 255, 255)` runs all 3 LED dies simultaneously.
- **Bedside Gesture & API Control (`toggle_strip_party` / `strip_party`)**: Holding a stationary palm for **`0.55s` (`>= 550ms` live in-place while hovering, or `481..549ms` stationary exit)** over ESP #1's VL53L5CX immediately toggles Magic Home **`PARTY MODE <-> STRIP OFF`** asynchronously via `StripControlLoop` + Core-0 `strip_ctrl` worker (`<3ms` `HTTP 202`, single-socket `TCP_NODELAY` `:5577` fast-path incl. single-socket `toggleCustomPattern` cold inspection, skipping `0x71 0x23` when already ON + `70ms`/`90ms` adaptive same-socket `0x81` verification w/ power-on-drop self-heal & `isStripAutoJobInFlight()` / `wasFrameTransmitted()` polarity protection, `300ms` fast gesture dead-IP probe + gesture-priority pipelined UDP `48899` MAC discovery exempt from knob/background lockouts with self-IP filtering & Wi-Fi reconnect reset, `0ms` impact on Wipro bulb/knob/OLED, slot-aware `StripOverridePolicy` w/ `>=15m` min-hold floor + automatic release on next schedule slot transition + `4h` Party thermal cap / `8.5h` unsynced-clock fallback cap; explicit `POST /portal {"action":"strip_party","on":true|false,"seq":optional}` is also supported, and `strip auto` or `POST /portal {"action":"strip_auto"}` resumes schedule anytime).
- **ESP #2 Serial Commands**: `strip status|on|off|party [on|off|toggle]|toggle|auto|scan|market`, `strip wiring <rgb|grb|brg>`, `strip rgb <r> <g> <b>`, `strip test <night|red|green|party>` (`5m` hold), `strip setip <ipv4>`.
- **Wiring Auto-Fix (`wiring: "GRB"`)**: Configures/self-heals controller channel mapping via `0x62 0x00 0x02 0x0F 0x73` so Red/Green/Blue match physical 4-pin `GRB` LED strip channels.
- **Mac Provisioning / Manual CLI**:
  1. Reset controller (unplug/replug **4×** until flashing `LEDnetXXXXXX`), switch Mac Wi-Fi to `LEDnetXXXXXX`, and run:
     ```bash
     python3 -B tools/setup_magichome.py provision
     ```
     *(Reads `WIFI_SSID` + `WIFI_PASS` from `esp_notifier/include/secrets.h` safely without printing passwords.)*
  2. Switch Mac Wi-Fi back to `esp_iot_ap` and scan/test locally:
     ```bash
     python3 -B tools/setup_magichome.py scan
     python3 -B tools/setup_magichome.py status 192.168.4.17
     python3 -B tools/setup_magichome.py rgb 192.168.4.17 26 7 0
     python3 -B tools/setup_magichome.py party 192.168.4.17
     ```

## 7. 24/7 Crash-Proofing & Auto-Recovery

Both ESPs run standalone on wall USB power (`5V 1A+` recommended; no Mac needed):
- **ESP #1 (`esp_hotspot/`)**: Auto-retries `campus-wpa2e` (`5s`/`8s`/`15s` backoff) via non-blocking async `WiFi.scanNetworks(true, ...)` with `WiFi.setScanActiveMinTime(30/50)` (trying cached BSSID/channel first and throttling full scans to `>=45s` @ `75ms/ch` when SoftAP clients are active so `esp_iot_ap` stays lag-free), preserves DHCPS leases & active LAN/NAPT sessions across unchanged-channel `startOrUpdateSoftAp()` calls, runs non-disruptive in-place STA resets instead of `5m` `esp_restart()` whenever `esp_iot_ap` SoftAP / ToF is active so router outages never drop local bedside/desk control, **60s hardware TWDT** (`esp_task_wdt`), and 30s sustained low-heap (`<20KB`) reboot.
- **ESP #2 (`esp_notifier/`)**: Compiled at **`-Os`** with **`16 KB` `loopTask` stack**, `WiFi.setAutoReconnect(false)` + controlled 10s `esp_iot_ap` retry loop, **60s hardware TWDT** preserving Core-0 `IDLE0` coverage, direct bounded HTTPS body reader (`5s` handshake / `2.5s` connect / `4.5s` read / `6s` deadline / `<= 2` host-allowlisted HTTPS redirects), clean TCP FIN (`MSG_PEEK == 0`) detection + bounded port-80 `NetworkServer` (`250ms` socket timeout, `2KB` header/body caps, `500ms` header/body & `1s` total request deadlines, strict `http://127.0.0.1|localhost` CORS), queued non-nested feed alerts, 5m retryable daily `01:00`/`01:30`/`08:30` schedules w/ 49.71-day rollover-safe `nonZeroMs` sentinels, 2-miss (day) / 3-miss (night) wall-switch health session reset, aborted unsnapshotted alerts (`playAlert()`), `0x62` wiring-heal cooldown (`30m` after 2 failures), exponential backoff on cloud feed failures or invalid feed URLs (`60s -> 300s`, zero `100 Hz` spin, no reboot wiping bulb thermal timer) and unplugged strip retries (`30s -> 300s`), 5m Wi-Fi-down reboot, 30s sustained low-heap (`<24KB` free or `<32KB` contiguous `max_alloc_heap`) reboot, authenticated non-DNS `IPAddress` Tuya bulb discovery + Magic Home strip MAC->IP (`UDP 48899` verified against `remoteIP()`), and exposes `reset_reason`, `wdt_active`, `feed_fails`, `max_alloc_heap`, `strip_*`, `market_*` on `status` and `GET /health`.

## 8. Automated Test Suite

Run all Apps Script, JS, Python, C++ (`PortalStateMachine`, `RotaryDecoder`, `OledUi`, `BulbPacingPolicy`, `SleepScheduler`, `BulbHealthPolicy`, `StripScheduler`, `WatchdogPolicy`, `HttpRequestUtils`, `MacAllowlist`, `SerialAuth`, `WaveGestureDetector`), C++ <-> `tinytuya` v3.3/v3.4/v3.5 interop, PlatformIO firmware builds, and ESP32-S3 ELF ISR IRAM disassembly checks:
```bash
bash tests/run_all_tests.sh
```
