#!/usr/bin/env bash
set -euo pipefail
export PYTHONDONTWRITEBYTECODE=1

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

if [[ -x "$HOME/.local/bin/uv" ]]; then
  UV_BIN="$HOME/.local/bin/uv"
elif command -v uv >/dev/null 2>&1; then
  UV_BIN="$(command -v uv)"
else
  echo "ERROR: uv binary not found" >&2
  exit 1
fi

if [[ -x "$HOME/.nvm/versions/node/v24.16.0/bin/node" ]]; then
  NODE_BIN="$HOME/.nvm/versions/node/v24.16.0/bin/node"
elif command -v node >/dev/null 2>&1; then
  NODE_BIN="$(command -v node)"
else
  echo "ERROR: node binary not found" >&2
  exit 1
fi

TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/smart_bulb_tests.XXXXXX")"
trap 'rm -rf "$TMP_DIR"' EXIT

echo "=== [1/7] Apps Script Node VM test suite & flash.sh check ==="
"$NODE_BIN" "$REPO_ROOT/tests/test_apps_script.mjs"
bash -n "$REPO_ROOT/flash.sh"
"$REPO_ROOT/flash.sh" --help >/dev/null
echo "PASS: flash.sh syntax & --help valid"

echo "=== [2/7] portal_sim/index.html inline <script> syntax check ==="
python3 -B - "$REPO_ROOT/portal_sim/index.html" "$TMP_DIR/portal_sim.js" <<'PY'
import re
import sys
from pathlib import Path

html = Path(sys.argv[1]).read_text(encoding="utf-8")
scripts = re.findall(r"<script(?:\s[^>]*)?>(.*?)</script>", html, flags=re.DOTALL | re.IGNORECASE)
if not scripts:
    raise SystemExit("No <script> block found in portal_sim/index.html")
Path(sys.argv[2]).write_text("\n\n".join(scripts) + "\n", encoding="utf-8")
PY
"$NODE_BIN" --check "$TMP_DIR/portal_sim.js"
echo "PASS: portal_sim/index.html inline <script> syntax valid"

echo "=== [3/7] Python py_compile + --help + bulb_config sync checks ==="
python3 -B - "$REPO_ROOT" "$TMP_DIR" <<'PY'
import contextlib
import copy
import io
import json
import os
import py_compile
import socket
import subprocess
import sys
import threading
from pathlib import Path

repo_root = Path(sys.argv[1])
tmp_dir = Path(sys.argv[2])
for name in ("test_bulb.py", "get_key_qr.py", "sim_bridge.py", "sync_config.py", "setup_magichome.py"):
    src = repo_root / "tools" / name
    py_compile.compile(str(src), cfile=str(tmp_dir / f"{name}c"), doraise=True)
py_compile.compile(
    str(repo_root / "esp_hotspot" / "scripts" / "patch_vl53l5cx.py"),
    cfile=str(tmp_dir / "patch_vl53l5cx.pyc"),
    doraise=True,
)

sys.path.insert(0, str(repo_root / "tools"))
import sync_config  # noqa: E402
import setup_magichome  # noqa: E402

base = json.loads((repo_root / "bulb_config.json").read_text(encoding="utf-8"))
sync_config.validate_config(base)

bad_cases = []
c1 = copy.deepcopy(base); c1["alerts"]["calendar"]["hue_deg"] = 361
bad_cases.append(("hue_361", c1))
c2 = copy.deepcopy(base); c2["alerts"]["gmail"]["on_ms"] = 399
bad_cases.append(("on_ms_399", c2))
c3 = copy.deepcopy(base); c3["sleep_schedule"]["reminder_time"] = "25:00"
bad_cases.append(("bad_hhmm", c3))
c4 = copy.deepcopy(base); c4["sleep_schedule"]["post_action"] = "blink_forever"
bad_cases.append(("bad_post_action", c4))
c5 = copy.deepcopy(base); c5["alerts"]["calendar"]["blinks"] = True
bad_cases.append(("bool_blinks", c5))
c6 = copy.deepcopy(base); c6["bulb_health"]["night_off_time"] = "24:00"
bad_cases.append(("bad_night_off_time", c6))
c7 = copy.deepcopy(base); c7["bulb_health"]["max_continuous_on_mins"] = 10
bad_cases.append(("max_on_10", c7))
c8 = copy.deepcopy(base); c8["bulb_health"]["max_continuous_on_mins"] = 1441
bad_cases.append(("max_on_1441", c8))
c9 = copy.deepcopy(base); c9["bulb_health"]["poll_interval_secs"] = 15
bad_cases.append(("poll_15", c9))
c10 = copy.deepcopy(base); c10["bulb_health"]["max_continuous_on_mins"] = True
bad_cases.append(("bool_max_on", c10))
c11 = copy.deepcopy(base); c11["bulb_health"]["night_off_time"] = "\u0660\u0661:\u0663\u0660"
bad_cases.append(("unicode_digits_hhmm", c11))
c12 = copy.deepcopy(base); c12["bulb_health"]["night_off_time"] = "08:30"
bad_cases.append(("overlap_night_morning_off", c12))
c13 = copy.deepcopy(base); c13["bulb_health"]["default_max_brightness_pct"] = 19
bad_cases.append(("default_br_19", c13))
c14 = copy.deepcopy(base); c14["bulb_health"]["default_max_brightness_pct"] = 101
bad_cases.append(("default_br_101", c14))
c15 = copy.deepcopy(base); c15["bulb_health"]["default_max_brightness_pct"] = True
bad_cases.append(("bool_default_br", c15))
c16 = copy.deepcopy(base); c16["led_strip"]["mac"] = "02:11:22:33:44:04"
bad_cases.append(("strip_mac_colons", c16))
c17 = copy.deepcopy(base); c17["led_strip"]["mac"] = "02112233440Z"
bad_cases.append(("strip_mac_nonhex", c17))
c18 = copy.deepcopy(base); c18["led_strip"]["default_ip"] = "999.1.1.1"
bad_cases.append(("strip_bad_ip", c18))
c19 = copy.deepcopy(base); c19["led_strip"]["night_rgb"] = [256, 0, 0]
bad_cases.append(("strip_rgb_256", c19))
c20 = copy.deepcopy(base); c20["led_strip"]["market_red_rgb"] = [True, 0, 0]
bad_cases.append(("strip_rgb_bool", c20))
c21 = copy.deepcopy(base); c21["led_strip"]["market_green_rgb"] = [0, 255]
bad_cases.append(("strip_rgb_len2", c21))
c22 = copy.deepcopy(base); c22["led_strip"]["night_start"] = "25:00"
bad_cases.append(("strip_bad_hhmm", c22))
c23 = copy.deepcopy(base); c23["led_strip"]["night_end"] = "00:00"
bad_cases.append(("strip_equal_night_window", c23))
c24 = copy.deepcopy(base); c24["led_strip"]["market_morning_end"] = "09:15"
bad_cases.append(("strip_equal_morning_window", c24))
c25 = copy.deepcopy(base); c25["led_strip"]["market_evening_end"] = "19:00"
bad_cases.append(("strip_equal_evening_window", c25))
c26 = copy.deepcopy(base); c26["led_strip"]["market_red_threshold_pct"] = 25.0
bad_cases.append(("strip_thresh_25", c26))
c27 = copy.deepcopy(base); c27["led_strip"]["market_red_threshold_pct"] = True
bad_cases.append(("strip_thresh_bool", c27))
c28 = copy.deepcopy(base); c28["led_strip"]["market_red_threshold_pct"] = float("nan")
bad_cases.append(("strip_thresh_nan", c28))
c29 = copy.deepcopy(base); c29["led_strip"]["market_red_threshold_pct"] = 10 ** 400
bad_cases.append(("strip_thresh_overflow", c29))
c30 = copy.deepcopy(base); c30["led_strip"]["default_ip"] = "224.0.0.1"
bad_cases.append(("strip_multicast_ip", c30))
c31 = copy.deepcopy(base); c31["led_strip"]["market_morning_start"] = "11:00"; c31["led_strip"]["market_morning_end"] = "09:15"
bad_cases.append(("strip_inverted_market_window", c31))
c32 = copy.deepcopy(base); c32["led_strip"]["unknown_field"] = 1
bad_cases.append(("strip_unknown_key", c32))
c33 = copy.deepcopy(base); c33["led_strip"]["wiring"] = "BGR"
bad_cases.append(("strip_bad_wiring", c33))
c34 = copy.deepcopy(base); c34["led_strip"]["party_end"] = "23:30"
bad_cases.append(("strip_equal_party_window", c34))
c35 = copy.deepcopy(base); c35["led_strip"]["party_transition"] = "rainbow"
bad_cases.append(("strip_bad_party_transition", c35))
c36 = copy.deepcopy(base); c36["led_strip"]["party_speed_delay"] = 0
bad_cases.append(("strip_party_speed_0", c36))
c37 = copy.deepcopy(base); c37["led_strip"]["party_speed_delay"] = 32
bad_cases.append(("strip_party_speed_32", c37))
c38 = copy.deepcopy(base); c38["led_strip"]["party_speed_delay"] = True
bad_cases.append(("strip_party_speed_bool", c38))
c39 = copy.deepcopy(base); c39["led_strip"]["party_colors"] = [[255, 0, 0]]
bad_cases.append(("strip_party_colors_1", c39))
c40 = copy.deepcopy(base); c40["led_strip"]["party_colors"] = [[255, 0, 0]] * 17
bad_cases.append(("strip_party_colors_17", c40))
c41 = copy.deepcopy(base); c41["led_strip"]["party_colors"] = [[True, 0, 0], [0, 255, 0]]
bad_cases.append(("strip_party_colors_bool", c41))
c42 = copy.deepcopy(base); c42["midnight_siren"]["step_ms"] = 399
bad_cases.append(("siren_step_ms_399", c42))
c43 = copy.deepcopy(base); c43["midnight_siren"]["duration_secs"] = 301
bad_cases.append(("siren_duration_301", c43))
c44 = copy.deepcopy(base); c44["midnight_siren"]["start_time"] = "24:00"
bad_cases.append(("siren_bad_hhmm", c44))
c45 = copy.deepcopy(base); c45["midnight_siren"]["extra_key"] = 1
bad_cases.append(("siren_unknown_key", c45))

for label, payload in bad_cases:
    try:
        sync_config.validate_config(payload)
    except sync_config.ConfigError:
        pass
    else:
        raise AssertionError(f"Expected ConfigError for {label}")

zero_cap = copy.deepcopy(base)
zero_cap["bulb_health"]["max_continuous_on_mins"] = 0
zero_cap["bulb_health"]["default_max_brightness_pct"] = 0
zero_cap["led_strip"]["mac"] = "021122334404"
validated_zero = sync_config.validate_config(zero_cap)
assert validated_zero["bulb_health"]["max_continuous_on_mins"] == 0
assert validated_zero["bulb_health"]["default_max_brightness_pct"] == 0
assert validated_zero["led_strip"]["mac"] == "021122334404"
assert sync_config.validate_config(base)["led_strip"]["mac"] == ""

assert setup_magichome.checksum(b"\x81\x8a\x8b") == 0x96
assert setup_magichome.build_status_query() == b"\x81\x8a\x8b\x96"
assert setup_magichome.build_power_packet(True) == b"\x71\x23\x0f\xa3"
assert setup_magichome.build_power_packet(False) == b"\x71\x24\x0f\xa4"
assert setup_magichome.build_wiring_packet("rgb") == b"\x62\x00\x01\x0f\x72"
assert setup_magichome.build_wiring_packet("GRB") == b"\x62\x00\x02\x0f\x73"
assert setup_magichome.build_wiring_packet("brg") == b"\x62\x00\x03\x0f\x74"
try:
    setup_magichome.build_wiring_packet("BGR")
except ValueError:
    pass
else:
    raise AssertionError("Expected ValueError for BGR wiring")
rgb_pkt = setup_magichome.build_rgb_packet(300, -5, 128)
assert len(rgb_pkt) == 8 and rgb_pkt[1:4] == b"\xff\x00\x80" and rgb_pkt[-1] == setup_magichome.checksum(rgb_pkt[:-1])
party_pkt = setup_magichome.build_custom_pattern_packet([(255, 0, 90), (0, 255, 210)], speed_delay=5, transition="gradual")
assert len(party_pkt) == 70 and party_pkt[0] == 0x51 and party_pkt[4:8] == b"\x00\x00\xff\xd2"
assert party_pkt[64:69] == b"\x00\x05\x3a\xff\x0f" and party_pkt[69] == setup_magichome.checksum(party_pkt[:69])
for bad_party_args in (
    ([], 5, "gradual"),
    ([(1, 2, 3)] * 17, 5, "gradual"),
    ([(1, 2, 3)], 0, "gradual"),
    ([(1, 2, 3)], 32, "gradual"),
    ([(1, 2, 3)], True, "gradual"),
    ([(1, 2, 3)], 5, "spin"),
):
    try:
        setup_magichome.build_custom_pattern_packet(*bad_party_args)
    except ValueError:
        pass
    else:
        raise AssertionError(f"Expected ValueError for {bad_party_args}")

party_colors_loaded, party_spd_loaded, party_trans_loaded = setup_magichome.load_party_config(repo_root / "bulb_config.json")
assert len(party_colors_loaded) == 12 and party_spd_loaded == 5 and party_trans_loaded == "gradual"

link_party_cfg = tmp_dir / "link_bulb_config.json"
os.symlink(repo_root / "bulb_config.json", link_party_cfg)
try:
    setup_magichome.load_party_config(link_party_cfg)
except ValueError:
    pass
else:
    raise AssertionError("Expected ValueError for symlinked bulb_config.json in load_party_config")

for bad_cfg_label, mutate_fn in (
    ("bool_chan", lambda s: s.update({"party_colors": [[True, 0, 0], [0, 255, 0]]})),
    ("float_chan", lambda s: s.update({"party_colors": [[255.9, 0, 0], [0, 255, 0]]})),
    ("str_item", lambda s: s.update({"party_colors": ["123", [0, 255, 0]]})),
    ("int_elem", lambda s: s.update({"party_colors": [123, [0, 255, 0]]})),
    ("non_str_trans", lambda s: s.update({"party_transition": 123})),
):
    bad_cfg = copy.deepcopy(base)
    mutate_fn(bad_cfg["led_strip"])
    bad_cfg_path = tmp_dir / f"bad_party_{bad_cfg_label}.json"
    bad_cfg_path.write_text(json.dumps(bad_cfg), encoding="utf-8")
    try:
        setup_magichome.load_party_config(bad_cfg_path)
    except ValueError:
        pass
    else:
        raise AssertionError(f"Expected ValueError in load_party_config for {bad_cfg_label}")
ok_frame = setup_magichome.append_checksum(bytes([0x81, 0x33, 0x23, 0x61, 0x21, 0x05, 10, 20, 30, 40, 2, 0x00, 0x00]))
parsed_ok = setup_magichome.parse_status_response(ok_frame)
assert parsed_ok["valid"] and parsed_ok["checksum_ok"] and parsed_ok["power"] is True
assert parsed_ok["wiring"] == "GRB" and parsed_ok["wiring_num"] == 2 and parsed_ok["speed"] == 5
assert (parsed_ok["r"], parsed_ok["g"], parsed_ok["b"], parsed_ok["version"]) == (10, 20, 30, 2)
bad_frame = ok_frame[:-1] + bytes([(ok_frame[-1] ^ 0xFF)])
bad_parsed = setup_magichome.parse_status_response(bad_frame)
assert bad_parsed["checksum_ok"] is False and bad_parsed["valid"] is False
assert setup_magichome.parse_status_response(b"\x81\x01")["valid"] is False
assert setup_magichome.parse_discovery_line("10.10.123.3,AABBCCDDEEFF,HF-LPB100") == ("10.10.123.3", "AABBCCDDEEFF", "HF-LPB100")
assert setup_magichome.parse_discovery_line("not_an_ip,MAC,MODEL") is None

good_sec = tmp_dir / "good_secrets.h"
good_sec.write_text('#define WIFI_SSID "esp_iot_ap"\n#define WIFI_PASS "pass\\"word\\\\1"\n', encoding="utf-8")
assert setup_magichome.load_wifi_creds_from_secrets(good_sec) == ("esp_iot_ap", 'pass"word\\1')

for bad_label, bad_content in (
    ("newline", '#define WIFI_SSID "esp_iot_ap"\n#define WIFI_PASS "bad\\ninject"\n'),
    ("comma", '#define WIFI_SSID "esp_iot_ap"\n#define WIFI_PASS "abc,def"\n'),
    ("non_ascii", '#define WIFI_SSID "esp_iot_ap"\n#define WIFI_PASS "pässword"\n'),
    ("null_byte", '#define WIFI_SSID "esp_iot_ap"\n#define WIFI_PASS "abc\\0def"\n'),
    ("bad_escape", '#define WIFI_SSID "esp_iot_ap"\n#define WIFI_PASS "abc\\x41"\n'),
):
    bf = tmp_dir / f"bad_{bad_label}.h"
    bf.write_text(bad_content, encoding="utf-8")
    try:
        setup_magichome.load_wifi_creds_from_secrets(bf)
    except ValueError:
        pass
    else:
        raise AssertionError(f"Expected ValueError for {bad_label}")

link_sec = tmp_dir / "link_secrets.h"
os.symlink(good_sec, link_sec)
try:
    setup_magichome.load_wifi_creds_from_secrets(link_sec)
except ValueError:
    pass
else:
    raise AssertionError("Expected ValueError for symlinked secrets.h")

for bad_to in (0, -1, float("nan"), float("inf"), 61.0):
    try:
        setup_magichome._validate_timeout(bad_to)
    except ValueError:
        pass
    else:
        raise AssertionError(f"Expected ValueError for timeout={bad_to}")

# Mock UDP 48899 discovery + AT provisioning (verifying spurious/echo filtering & secret redaction)
secret_pw = "SuperSecretMagicPass99"
prov_sec = tmp_dir / "prov_secrets.h"
prov_sec.write_text(f'#define WIFI_SSID "esp_iot_ap"\n#define WIFI_PASS "{secret_pw}"\n', encoding="utf-8")

udp_srv = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
udp_srv.bind(("127.0.0.1", 0))
udp_port = udp_srv.getsockname()[1]
udp_log = []

def udp_responder():
    udp_srv.settimeout(3.0)
    while True:
        try:
            data, caddr = udp_srv.recvfrom(1024)
        except OSError:
            break
        txt = data.decode("ascii", errors="replace").strip()
        udp_log.append(txt)
        if txt == "HF-A11ASSISTHREAD":
            udp_srv.sendto(b"127.0.0.1,AABBCCDDEEFF,HF-LPB100", caddr)
            # Emit second late discovery packet + spurious echo to test pre-drain & filtering
            udp_srv.sendto(b"127.0.0.1,AABBCCDDEEFF,HF-LPB100", caddr)
        elif txt == "+ok":
            udp_srv.sendto(b"+ok", caddr)
        elif txt == "AT+LVER":
            udp_srv.sendto(b"+ok=V1.02", caddr)
        elif txt.startswith("AT+WSSSID="):
            udp_srv.sendto(b"HF-A11ASSISTHREAD", caddr)
            udp_srv.sendto(b"127.0.0.1,AABBCCDDEEFF,HF-LPB100", caddr)
            udp_srv.sendto(b"+ok", caddr)
        elif txt.startswith("AT+WSKEY="):
            # Intentionally reflect sensitive AT+WSKEY back to prove stdout redaction hides it!
            udp_srv.sendto(f"+ok={txt}".encode("ascii"), caddr)
        elif txt == "AT+WMODE=STA":
            udp_srv.sendto(b"+ok", caddr)
        elif txt == "AT+Z":
            udp_srv.sendto(b"+ok", caddr)
            break

t_udp = threading.Thread(target=udp_responder, daemon=True)
t_udp.start()

cli_sock = setup_magichome.open_udp_session_socket()
try:
    devs = setup_magichome.discover_targets(cli_sock, timeout=0.3, extra_ips=("127.0.0.1",), port=udp_port, include_defaults=False)
    assert devs == [("127.0.0.1", "AABBCCDDEEFF", "HF-LPB100")]
    buf_out = io.StringIO()
    with contextlib.redirect_stdout(buf_out):
        assert setup_magichome.send_at(cli_sock, "127.0.0.1", "+ok", timeout=0.5, port=udp_port) == "+ok"
        assert setup_magichome.send_at(cli_sock, "127.0.0.1", "AT+LVER\r", timeout=0.5, port=udp_port) == "+ok=V1.02"
        assert setup_magichome.send_at(cli_sock, "127.0.0.1", "AT+WSSSID=esp_iot_ap\r", timeout=0.5, port=udp_port) == "+ok"
        k_resp = setup_magichome.send_at(
            cli_sock, "127.0.0.1", f"AT+WSKEY=WPA2PSK,AES,{secret_pw}\r",
            redact_log="AT+WSKEY=WPA2PSK,AES,<REDACTED>", timeout=0.5, port=udp_port,
        )
        assert "+ok" in k_resp
        assert setup_magichome.send_at(cli_sock, "127.0.0.1", "AT+WMODE=STA\r", timeout=0.5, port=udp_port) == "+ok"
        assert setup_magichome.send_at(cli_sock, "127.0.0.1", "AT+Z\r", timeout=0.5, port=udp_port) == "+ok"
    assert secret_pw not in buf_out.getvalue()
    assert f"AT+WSKEY=WPA2PSK,AES,{secret_pw}" in udp_log
finally:
    cli_sock.close()
    udp_srv.close()
    t_udp.join(timeout=1.0)

# Mock fragmented TCP 5577 status reply assembly & byte bound
tcp_srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
tcp_srv.bind(("127.0.0.1", 0))
tcp_srv.listen(1)
tcp_port = tcp_srv.getsockname()[1]

def tcp_responder():
    conn, _ = tcp_srv.accept()
    with conn:
        _q = conn.recv(64)
        conn.sendall(ok_frame[:5])
        conn.sendall(ok_frame[5:])

t_tcp = threading.Thread(target=tcp_responder, daemon=True)
t_tcp.start()
got_frag = setup_magichome.tcp_exchange("127.0.0.1", setup_magichome.build_status_query(), timeout=1.0, port=tcp_port)
tcp_srv.close()
t_tcp.join(timeout=1.0)
assert got_frag == ok_frame

# End-to-end provision() stdout/stderr secret redaction & empty-pass rejection
empty_sec = tmp_dir / "empty_secrets.h"
empty_sec.write_text('#define WIFI_SSID "esp_iot_ap"\n#define WIFI_PASS ""\n', encoding="utf-8")
res_empty = subprocess.run(
    [sys.executable, "-B", str(repo_root / "tools" / "setup_magichome.py"), "provision", "--secrets", str(empty_sec), "--ip", "127.0.0.1"],
    capture_output=True, text=True, check=False,
)
assert res_empty.returncode == 2
assert "Empty Wi-Fi password" in res_empty.stderr and "Traceback" not in res_empty.stderr

# Negative CLI argument checks (no raw tracebacks)
for bad_argv in (
    ["scan", "--timeout", "0"],
    ["scan", "--timeout", "nan"],
    ["rgb", "127.0.0.1", "256", "0", "0"],
    ["status", "999.1.1.1"],
):
    r_cli = subprocess.run(
        [sys.executable, "-B", str(repo_root / "tools" / "setup_magichome.py"), *bad_argv],
        capture_output=True, text=True, check=False,
    )
    assert r_cli.returncode != 0 and "Traceback" not in r_cli.stderr
PY
python3 -B "$REPO_ROOT/tools/sync_config.py" --check
python3 -B "$REPO_ROOT/tools/sync_config.py" --help >/dev/null
python3 -B "$REPO_ROOT/tools/setup_magichome.py" --help >/dev/null
PYTHONDONTWRITEBYTECODE=1 "$UV_BIN" run --python 3.12 --with tinytuya==1.21.1 --no-build \
  python -B "$REPO_ROOT/tools/test_bulb.py" --help >/dev/null
PYTHONDONTWRITEBYTECODE=1 "$UV_BIN" run --python 3.12 --with tuya-device-sharing-sdk==0.2.15 --with cryptography --with qrcode --no-build \
  python -B "$REPO_ROOT/tools/get_key_qr.py" --help >/dev/null
PYTHONDONTWRITEBYTECODE=1 "$UV_BIN" run --python 3.12 --with tinytuya==1.21.1 --no-build \
  python -B "$REPO_ROOT/tools/sim_bridge.py" --help >/dev/null
echo "PASS: tools/ py_compile, --help, and bulb_config.json sync checks passed"

echo "=== [4/7] tools/sim_bridge.py HTTP security & unit checks ==="
PYTHONDONTWRITEBYTECODE=1 "$UV_BIN" run --python 3.12 --with tinytuya==1.21.1 --no-build \
  python -B - "$REPO_ROOT" "$TMP_DIR" <<'PY'
import http.client
import json
import os
import sys
import threading
from pathlib import Path

repo_root = Path(sys.argv[1])
tmp_dir = Path(sys.argv[2])
sys.path.insert(0, str(repo_root / "tools"))

import sim_bridge
import test_bulb

class FakeBulb:
    def __init__(self) -> None:
        self.calls: list[tuple] = []
        self.closed = False

    def status(self):
        self.calls.append(("status",))
        return {"dps": {"20": False, "21": "white", "22": 800, "23": 500}}

    def turn_on(self):
        self.calls.append(("turn_on",))
        return {"dps": {"20": True}}

    def turn_off(self):
        self.calls.append(("turn_off",))
        return {"dps": {"20": False}}

    def set_hsv(self, h: float, s: float, v: float):
        self.calls.append(("set_hsv", round(h, 6), round(s, 6), round(v, 6)))
        return {"dps": {"20": True, "21": "colour"}}

    def set_white_percentage(self, brightness: int, colourtemp: int):
        self.calls.append(("set_white_percentage", brightness, colourtemp))
        return {"dps": {"21": "white"}}

    def set_socketPersistent(self, _flag: bool) -> None:
        return None

    def close(self) -> None:
        self.closed = True

fake_bulb = FakeBulb()
orig_connect = test_bulb.connect_and_init
test_bulb.connect_and_init = lambda _cfg: (
    3.3,
    {"dps": {"20": False, "21": "white", "22": 800, "23": 500}},
    fake_bulb,
    "B",
)

os.environ["BULB_IP"] = "192.168.4.3"
os.environ["BULB_ID"] = "mockbulb12345678"
os.environ["BULB_LOCAL_KEY"] = "secretkey1234567"
os.environ["BULB_VERSION"] = "3.3"

bridge_token = "unit-test-bridge-token-9876"
ctrl = sim_bridge.BulbController(env_path=tmp_dir / ".env.missing")
server, generated = sim_bridge.create_server(
    port=0,
    bridge_token=bridge_token,
    controller=ctrl,
    ui_path=repo_root / "portal_sim" / "index.html",
    env_path=tmp_dir / ".env.missing",
)
assert generated is False
port = server.server_address[1]
t = threading.Thread(target=server.serve_forever, daemon=True)
t.start()

passed = 0
try:
    def req(method: str, path: str, body: bytes | None = None, headers: dict[str, str] | None = None):
        conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
        try:
            conn.request(method, path, body=body, headers=headers or {})
            resp = conn.getresponse()
            raw = resp.read()
            return resp.status, dict(resp.getheaders()), raw.decode("utf-8")
        finally:
            conn.close()

    # 1) GET /health 200 without secrets
    st, _hdrs, text = req("GET", "/health")
    assert st == 200, f"Expected 200, got {st}"
    health = json.loads(text)
    assert health["ok"] is True and health["service"] == "sim_bridge"
    assert "secretkey1234567" not in text and bridge_token not in text
    assert "local_key" not in health and "bridge_token" not in health
    passed += 1

    # 2) POST /portal without X-Bridge-Token -> 401
    st, _hdrs, text = req(
        "POST",
        "/portal",
        body=b'{"mode":"hsv","h":200,"s":100,"v":80}',
        headers={"Content-Type": "application/json"},
    )
    assert st == 401 and json.loads(text)["error"] == "unauthorized"
    passed += 1

    # 3) CORS bypass attempt Origin: null / http://127.0.0.1.evil.com -> 403
    for bad_origin in ("null", "http://127.0.0.1.evil.com", "http://localhost.attacker.com"):
        st, hdrs, text = req("GET", "/health", headers={"Origin": bad_origin})
        assert st == 403 and json.loads(text)["error"] == "forbidden_origin"
        assert "Access-Control-Allow-Origin" not in hdrs
    passed += 1

    # 4) Valid localhost Origin allowed
    st, hdrs, _text = req("GET", "/health", headers={"Origin": f"http://127.0.0.1:{port}"})
    assert st == 200 and hdrs.get("Access-Control-Allow-Origin") == f"http://127.0.0.1:{port}"
    passed += 1

    # 5) Oversized POST body (>16384 B) rejected (sim_bridge returns 400 BAD_REQUEST)
    prefix = b'{"mode":"hsv","h":200,"s":100,"v":80,"pad":"'
    suffix = b'"}'
    pad_len = 16385 - len(prefix) - len(suffix)
    oversized = prefix + (b"a" * pad_len) + suffix
    assert len(oversized) == 16385
    st, _hdrs, text = req(
        "POST",
        "/portal",
        body=oversized,
        headers={
            "Content-Type": "application/json",
            "X-Bridge-Token": bridge_token,
        },
    )
    err_json = json.loads(text)
    assert st in (400, 413) and err_json["ok"] is False and "16384" in err_json["error"]
    passed += 1

    # 6) Valid POST /portal {h, s, v} against mocked bulb
    st, _hdrs, text = req(
        "POST",
        "/portal",
        body=b'{"mode":"hsv","action":"set_hsv","h":200,"s":100,"v":80}',
        headers={
            "Content-Type": "application/json",
            "X-Bridge-Token": bridge_token,
        },
    )
    res_json = json.loads(text)
    assert st == 200 and res_json == {"ok": True, "mode": "hsv", "h": 200.0, "s": 100.0, "v": 80.0}
    assert ("turn_on",) in fake_bulb.calls
    assert ("set_hsv", round(200.0 / 360.0, 6), 1.0, 0.8) in fake_bulb.calls
    passed += 1

    print(f"PASS: sim_bridge HTTP security & unit checks ({passed}/{passed} checks passed)")
finally:
    server.shutdown()
    server.controller.close()
    server.server_close()
    test_bulb.connect_and_init = orig_connect
    assert fake_bulb.closed
PY

echo "=== [5/7] C++17 unit test suites with UBSan (temp build) ==="
UBSAN_FLAGS=(-fsanitize=undefined -fno-sanitize-recover=all)
/usr/bin/clang++ -std=c++17 -Wall -Wextra -Werror "${UBSAN_FLAGS[@]}" \
  -I"$REPO_ROOT/esp_notifier/include" \
  "$REPO_ROOT/tests/test_portal_fsm.cpp" \
  -o "$TMP_DIR/test_portal_fsm"
"$TMP_DIR/test_portal_fsm"
/usr/bin/clang++ -std=c++17 -Wall -Wextra -Werror "${UBSAN_FLAGS[@]}" \
  -I"$REPO_ROOT/esp_notifier/include" \
  "$REPO_ROOT/tests/test_sleep_scheduler.cpp" \
  -o "$TMP_DIR/test_sleep_scheduler"
"$TMP_DIR/test_sleep_scheduler"
/usr/bin/clang++ -std=c++17 -Wall -Wextra -Werror "${UBSAN_FLAGS[@]}" \
  -I"$REPO_ROOT/esp_notifier/include" \
  "$REPO_ROOT/tests/test_bulb_health.cpp" \
  -o "$TMP_DIR/test_bulb_health"
"$TMP_DIR/test_bulb_health"
/usr/bin/clang++ -std=c++17 -Wall -Wextra -Werror "${UBSAN_FLAGS[@]}" \
  -I"$REPO_ROOT/esp_notifier/include" \
  "$REPO_ROOT/tests/test_watchdog_policy.cpp" \
  -o "$TMP_DIR/test_watchdog_policy"
"$TMP_DIR/test_watchdog_policy"
/usr/bin/clang++ -std=c++17 -Wall -Wextra -Werror "${UBSAN_FLAGS[@]}" \
  -I"$REPO_ROOT/esp_notifier/include" \
  "$REPO_ROOT/tests/test_strip_scheduler.cpp" \
  -o "$TMP_DIR/test_strip_scheduler"
"$TMP_DIR/test_strip_scheduler"
ARDUINOJSON_INC=()
if [[ -d "$REPO_ROOT/esp_notifier/.pio/libdeps/esp32-s3-devkitc-1/ArduinoJson/src" ]]; then
  ARDUINOJSON_INC=(-I"$REPO_ROOT/esp_notifier/.pio/libdeps/esp32-s3-devkitc-1/ArduinoJson/src")
fi
/usr/bin/clang++ -std=c++17 -Wall -Wextra -Werror "${UBSAN_FLAGS[@]}" \
  -I"$REPO_ROOT/esp_notifier/include" \
  "${ARDUINOJSON_INC[@]}" \
  "$REPO_ROOT/tests/test_http_request_utils.cpp" \
  -o "$TMP_DIR/test_http_request_utils"
"$TMP_DIR/test_http_request_utils"
/usr/bin/clang++ -std=c++17 -Wall -Wextra -Werror "${UBSAN_FLAGS[@]}" \
  -I"$REPO_ROOT/esp_notifier/include" \
  "$REPO_ROOT/tests/test_oled_ui.cpp" \
  -o "$TMP_DIR/test_oled_ui"
"$TMP_DIR/test_oled_ui"
/usr/bin/clang++ -std=c++17 -pthread -Wall -Wextra -Werror "${UBSAN_FLAGS[@]}" \
  -I"$REPO_ROOT/esp_notifier/include" \
  "$REPO_ROOT/tests/test_bulb_pacing_policy.cpp" \
  -o "$TMP_DIR/test_bulb_pacing_policy"
"$TMP_DIR/test_bulb_pacing_policy"
/usr/bin/clang++ -std=c++17 -Wall -Wextra -Werror "${UBSAN_FLAGS[@]}" \
  -I"$REPO_ROOT/esp_hotspot/include" \
  "$REPO_ROOT/tests/test_mac_allowlist.cpp" \
  -o "$TMP_DIR/test_mac_allowlist"
"$TMP_DIR/test_mac_allowlist"
/usr/bin/clang++ -std=c++17 -Wall -Wextra -Werror "${UBSAN_FLAGS[@]}" \
  -I"$REPO_ROOT/esp_hotspot/include" \
  "$REPO_ROOT/tests/test_serial_auth.cpp" \
  -o "$TMP_DIR/test_serial_auth"
"$TMP_DIR/test_serial_auth"
/usr/bin/clang++ -std=c++17 -Wall -Wextra -Werror "${UBSAN_FLAGS[@]}" \
  -I"$REPO_ROOT/esp_hotspot/include" \
  "$REPO_ROOT/tests/test_wave_gesture.cpp" \
  -o "$TMP_DIR/test_wave_gesture"
"$TMP_DIR/test_wave_gesture"

# Clean-build idempotency & compiled ST VL53L5CX 124B frame/footer/bounds verification
python3 -B - "$REPO_ROOT" "$TMP_DIR" <<'PY'
import importlib.util
import shutil
import subprocess
import sys
from pathlib import Path

repo_root = Path(sys.argv[1])
tmp_dir = Path(sys.argv[2])
patch_path = repo_root / "esp_hotspot" / "scripts" / "patch_vl53l5cx.py"
spec = importlib.util.spec_from_file_location("patch_vl53l5cx", patch_path)
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)

lib_src = repo_root / "esp_hotspot" / ".pio" / "libdeps" / "esp32-c3-devkitm-1" / "SparkFun VL53L5CX Arduino Library" / "src"
assert lib_src.is_dir(), f"Missing VL53L5CX libdeps dir: {lib_src}"

# 1) Upgrade active .pio/libdeps in-place and verify second run is a strict no-op (idempotent)
for env_name in ("esp32-c3-devkitm-1", "esp32-s3-devkitc-1"):
    env_src = repo_root / "esp_hotspot" / ".pio" / "libdeps" / env_name / "SparkFun VL53L5CX Arduino Library" / "src"
    if env_src.is_dir():
        mod.apply_patches(env_src)
        snap_before = {p.name: p.read_text(encoding="utf-8") for p in env_src.glob("*") if p.is_file()}
        mod.apply_patches(env_src)
        snap_after = {p.name: p.read_text(encoding="utf-8") for p in env_src.glob("*") if p.is_file()}
        assert snap_before == snap_after, f"patch_vl53l5cx.py not idempotent on {env_name}"

# 1b) Reconstruct pristine upstream SparkFun v1.0.3 files in temp dir and test clean-build patching
pristine_dir = tmp_dir / "vl53_pristine"
shutil.copytree(lib_src, pristine_dir)
for filename, replacements in reversed(mod.PATCH_SPECS):
    fp = pristine_dir / filename
    txt = fp.read_text(encoding="utf-8")
    for entry in reversed(replacements):
        label, old, new = entry[0], entry[1], entry[2]
        assert new in txt, f"Patched snippet '{label}' missing in {filename}"
        txt = txt.replace(new, old, 1)
    fp.write_text(txt, encoding="utf-8")
mod.apply_patches(pristine_dir)
for filename, _ in mod.PATCH_SPECS:
    assert (pristine_dir / filename).read_text(encoding="utf-8") == (lib_src / filename).read_text(encoding="utf-8"), (
        f"Clean-build patch mismatch on {filename}"
    )
mod.apply_patches(pristine_dir)  # Second pass idempotency on clean build

# 2) Compile & execute patched vl53l5cx_start_ranging + vl53l5cx_get_ranging_data on 124B 4x4 frames
vl_dir = tmp_dir / "vl53_host"
vl_dir.mkdir(parents=True, exist_ok=True)
for fn in ("vl53l5cx_api.cpp", "vl53l5cx_api.h", "platform.h"):
    shutil.copy2(lib_src / fn, vl_dir / fn)
(vl_dir / "Arduino.h").write_text("#pragma once\n", encoding="utf-8")
(vl_dir / "SparkFun_VL53L5CX_IO.h").write_text("#pragma once\nclass SparkFun_VL53L5CX_IO;\n", encoding="utf-8")
(vl_dir / "vl53l5cx_buffers.h").write_text(
    "#pragma once\n#include <stdint.h>\n"
    "static const uint8_t VL53L5CX_FIRMWARE[0x15001] = {0};\n"
    "static const uint8_t VL53L5CX_DEFAULT_CONFIGURATION[1024] = {0};\n"
    "static const uint8_t VL53L5CX_DEFAULT_XTALK[1024] = {0};\n"
    "static const uint8_t VL53L5CX_GET_NVM_CMD[64] = {0};\n",
    encoding="utf-8",
)
(vl_dir / "test_vl53_uld.cpp").write_text(r"""
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "vl53l5cx_api.h"

static uint8_t g_mockWire[512]{};
static uint8_t g_rdStatus = 0;
static uint8_t g_wrStatus = 0;
static uint32_t g_rdCalls = 0;
static uint32_t g_wrCalls = 0;
static uint32_t g_waitCalls = 0;

uint8_t RdByte(VL53L5CX_Platform*, uint16_t, uint8_t* v) { ++g_rdCalls; *v = 0; return g_rdStatus; }
uint8_t WrByte(VL53L5CX_Platform*, uint16_t, uint8_t) { ++g_wrCalls; return g_wrStatus; }
uint8_t WrMulti(VL53L5CX_Platform*, uint16_t, uint8_t*, uint32_t) { ++g_wrCalls; return g_wrStatus; }
uint8_t WaitMs(VL53L5CX_Platform*, uint32_t) { ++g_waitCalls; return 0; }
void SwapBuffer(uint8_t* buffer, uint16_t size) {
  for (uint32_t i = 0; i < size; i += 4) {
    uint32_t tmp = (uint32_t(buffer[i]) << 24) | (uint32_t(buffer[i+1]) << 16) |
                   (uint32_t(buffer[i+2]) << 8) | uint32_t(buffer[i+3]);
    std::memcpy(&buffer[i], &tmp, 4);
  }
}
uint8_t RdMulti(VL53L5CX_Platform*, uint16_t reg, uint8_t* dst, uint32_t size) {
  ++g_rdCalls;
  if (g_rdStatus != 0) return g_rdStatus;
  if (reg == VL53L5CX_UI_CMD_START) {
    std::memset(dst, 0, size);
    if (size >= 12) { dst[4] = 4; dst[5] = 4; SwapBuffer(dst, (uint16_t)size); }
    return 0;
  }
  if (reg == VL53L5CX_UI_CMD_STATUS) {
    std::memset(dst, 0, size);
    if (size >= 2) { dst[0] = 0x00; dst[1] = 0x03; }
    return 0;
  }
  std::memcpy(dst, g_mockWire, size);
  return 0;
}
static void putBE32(uint8_t* p, uint32_t v) {
  p[0] = (v >> 24) & 0xFF; p[1] = (v >> 16) & 0xFF; p[2] = (v >> 8) & 0xFF; p[3] = v & 0xFF;
}
static void buildValid124Frame(uint8_t* buf, int16_t distMm, uint8_t statusVal) {
  std::memset(buf, 0, 128);
  buf[0] = 9;
  putBE32(&buf[16], 0x54B400C0U);
  putBE32(&buf[32], 0x54C00040U);
  putBE32(&buf[40], 0xCF7C0101U);
  for (int z = 0; z < 16; ++z) buf[44 + z] = 1;
  SwapBuffer(&buf[44], 16);
  putBE32(&buf[60], 0xD33C0102U);
  for (int z = 0; z < 16; ++z) {
    int16_t rawQ2 = static_cast<int16_t>(distMm * 4);
    std::memcpy(&buf[64 + z * 2], &rawQ2, 2);
  }
  SwapBuffer(&buf[64], 32);
  putBE32(&buf[96], 0xD47C0101U);
  for (int z = 0; z < 16; ++z) buf[100 + z] = statusVal;
  SwapBuffer(&buf[100], 16);
  const uint8_t footer[8] = {0x00, 0x00, 0x00, 0x0F, 0x05, 0x01, 0x00, 124U};
  std::memcpy(&buf[116], footer, 8);
}
static void assertCond(bool c, const char* msg) {
  if (!c) { std::fprintf(stderr, "FAIL [vl53_uld]: %s\n", msg); std::exit(1); }
}
int main() {
  static VL53L5CX_Configuration dev{};
  static VL53L5CX_ResultsData res{};
  assertCond(vl53l5cx_start_ranging(&dev) == 0, "start_ranging succeeds");
  assertCond(dev.data_read_size == 124U, "4x4 minimal frame is 124B (<=128B single I2C chunk)");

  // 1) Valid 124B frame with ST 8-byte UI footer (both 0x0000000F and real-silicon non-zero header/CRC trailers) succeeds!
  buildValid124Frame(g_mockWire, 215, 5);
  assertCond(vl53l5cx_get_ranging_data(&dev, &res) == VL53L5CX_STATUS_OK,
             "valid 124B frame with ST 8B footer returns STATUS_OK");
  for (int z = 0; z < 16; ++z) {
    assertCond(res.distance_mm[z] == 215 && res.target_status[z] == 5U,
               "Q14.2 distance_mm (/4) and target_status decoded accurately");
  }
  buildValid124Frame(g_mockWire, 340, 9);
  putBE32(&g_mockWire[116], 0x1234004FU);
  putBE32(&g_mockWire[120], 0xA5C3007CU);
  assertCond(vl53l5cx_get_ranging_data(&dev, &res) == VL53L5CX_STATUS_OK && res.distance_mm[0] == 340,
             "real-silicon non-zero upper-bit type=0xF 8B UI trailer succeeds");
  buildValid124Frame(g_mockWire, 410, 5);
  putBE32(&g_mockWire[116], 0x0501007CU);
  putBE32(&g_mockWire[120], 0x99AA5512U);
  assertCond(vl53l5cx_get_ranging_data(&dev, &res) == VL53L5CX_STATUS_OK && res.distance_mm[0] == 410,
             "real-silicon non-0xF CRC/status 8B UI trailer at exact data_read_size-8 boundary succeeds");
  for (int z = 0; z < 16; ++z) res.distance_mm[z] = 1800;
  buildValid124Frame(g_mockWire, 215, 5);
  std::memset(&g_mockWire[116], 0xFF, 8U);
  assertCond(vl53l5cx_get_ranging_data(&dev, &res) != VL53L5CX_STATUS_OK && res.distance_mm[0] == 1800,
             "tail-only 8B 0xFF disconnect rejected without dividing distance_mm");

  // 2) Corrupt I2C payload block header claiming oversized payload returns STATUS_ERROR
  buildValid124Frame(g_mockWire, 215, 5);
  putBE32(&g_mockWire[60], 0xD33C0FF2U); // type=2, size=0xFF => msize=510 > 124
  assertCond(vl53l5cx_get_ranging_data(&dev, &res) == VL53L5CX_STATUS_ERROR,
             "corrupt oversized payload block header rejected before memcpy");

  // 3) Corrupt DISTANCE block exceeding sizeof(res.distance_mm) even when < data_read_size
  dev.data_read_size = 256U;
  std::memset(g_mockWire, 0, sizeof(g_mockWire));
  putBE32(&g_mockWire[16], 0xD33C0502U); // type=2, size=0x50 (80) => msize=160 > sizeof(int16_t[64])=128
  assertCond(vl53l5cx_get_ranging_data(&dev, &res) == VL53L5CX_STATUS_ERROR,
             "sizeof(distance_mm) overflow guard rejects oversized block");
  dev.data_read_size = 124U;

  // 4) I2C RdMulti failure aborts immediately without touching results
  buildValid124Frame(g_mockWire, 333, 9);
  g_rdStatus = VL53L5CX_STATUS_ERROR;
  assertCond(vl53l5cx_get_ranging_data(&dev, &res) == VL53L5CX_STATUS_ERROR,
             "RdMulti error propagated immediately");
  g_rdStatus = 0;

  // 4b) Mid-read 0xFF I2C disconnect (0xFFFFFFFF at byte 16) returns error & leaves distance_mm untouched (ESP1-H1)
  for (int z = 0; z < 16; ++z) res.distance_mm[z] = 1800;
  buildValid124Frame(g_mockWire, 215, 5);
  std::memset(&g_mockWire[16], 0xFF, 124U - 16U);
  assertCond(vl53l5cx_get_ranging_data(&dev, &res) != VL53L5CX_STATUS_OK,
             "mid-read 0xFF (0xFFFFFFFF at byte 16) returns non-zero error");
  assertCond(res.distance_mm[0] == 1800,
             "mid-read 0xFF leaves pre-populated distance_mm[0]=1800 untouched (never /4 -> 450)");

  // 4c) Mid-read 0x00 I2C glitch (msize=0) returns error & leaves distance_mm untouched (ESP1-H1)
  for (int z = 0; z < 16; ++z) res.distance_mm[z] = 1800;
  buildValid124Frame(g_mockWire, 215, 5);
  std::memset(&g_mockWire[16], 0x00, 124U - 16U);
  assertCond(vl53l5cx_get_ranging_data(&dev, &res) != VL53L5CX_STATUS_OK,
             "mid-read 0x00 (msize=0) returns non-zero error");
  assertCond(res.distance_mm[0] == 1800,
             "mid-read 0x00 leaves pre-populated distance_mm[0]=1800 untouched (never /4 -> 450)");

  // 4d) Unaligned block size ((msize & 3) != 0) rejected before misaligned Block_header* UB & leaves distance_mm untouched
  for (int z = 0; z < 16; ++z) res.distance_mm[z] = 1800;
  buildValid124Frame(g_mockWire, 215, 5);
  putBE32(&g_mockWire[16], 0x54B40051U); // type=1, size=5 => msize=5 ((msize & 3) != 0)
  assertCond(vl53l5cx_get_ranging_data(&dev, &res) != VL53L5CX_STATUS_OK,
             "unaligned (msize & 3) != 0 returns non-zero error without misaligned UB");
  assertCond(res.distance_mm[0] == 1800,
             "unaligned msize error leaves pre-populated distance_mm[0]=1800 untouched");

  // 5) Early-abort guards on vl53l5cx_init / vl53l5cx_set_resolution / vl53l5cx_start_ranging
  //    prevent cascading ten 2.0s _vl53l5cx_poll_for_answer() timeouts (~20.1s freeze)
  g_wrStatus = VL53L5CX_STATUS_ERROR;
  g_rdCalls = g_wrCalls = g_waitCalls = 0;
  assertCond(vl53l5cx_init(&dev) == VL53L5CX_STATUS_ERROR, "init aborts on initial WrByte failure");
  assertCond(g_wrCalls == 1U && g_rdCalls == 0U && g_waitCalls == 0U,
             "init aborts on very first WrByte before SW-reboot sleep or 6x poll_for_answer loops");
  g_wrStatus = 0;

  g_rdStatus = VL53L5CX_STATUS_ERROR;
  g_rdCalls = g_wrCalls = g_waitCalls = 0;
  assertCond(vl53l5cx_set_resolution(&dev, VL53L5CX_RESOLUTION_4X4) == VL53L5CX_STATUS_ERROR,
             "set_resolution aborts on DCI read error");
  assertCond(g_rdCalls == 1U && g_waitCalls == 0U,
             "set_resolution aborts immediately without cascading into offset/xtalk polls");

  g_rdCalls = g_wrCalls = g_waitCalls = 0;
  assertCond(vl53l5cx_start_ranging(&dev) == VL53L5CX_STATUS_ERROR,
             "start_ranging aborts on get_resolution error");
  assertCond(g_rdCalls == 1U && g_waitCalls == 0U,
             "start_ranging aborts before 4x DCI/UI poll_for_answer loops");
  g_rdStatus = 0;

  g_wrStatus = VL53L5CX_STATUS_ERROR;
  g_rdCalls = g_wrCalls = g_waitCalls = 0;
  assertCond(vl53l5cx_start_ranging(&dev) == VL53L5CX_STATUS_ERROR,
             "start_ranging aborts on DCI write error");
  assertCond(g_waitCalls == 0U,
             "start_ranging DCI write error aborts without entering UI poll timeouts");
  g_wrStatus = 0;

  // 6) check_data_ready / stop_ranging / set_power_mode abort cleanly on RdMulti/RdByte failure
  dev.streamcount = 42U;
  dev.temp_buffer[0] = 99U;
  dev.temp_buffer[1] = 0x5U;
  dev.temp_buffer[2] = 0x5U;
  dev.temp_buffer[3] = 0x10U;
  uint8_t isReady = 1U;
  g_rdStatus = VL53L5CX_STATUS_ERROR;
  assertCond(vl53l5cx_check_data_ready(&dev, &isReady) == VL53L5CX_STATUS_ERROR,
             "check_data_ready propagates RdMulti failure");
  assertCond(isReady == 0U && dev.streamcount == 42U,
             "check_data_ready zeroes isReady and preserves streamcount on RdMulti failure");

  g_rdCalls = g_wrCalls = g_waitCalls = 0;
  assertCond(vl53l5cx_stop_ranging(&dev) == VL53L5CX_STATUS_ERROR,
             "stop_ranging aborts immediately when unplugged RdMulti fails");
  assertCond(g_rdCalls == 1U && g_wrCalls == 0U && g_waitCalls == 0U,
             "stop_ranging skips 8x cleanup writes/polls on initial RdMulti error");

  g_rdCalls = g_wrCalls = g_waitCalls = 0;
  assertCond(vl53l5cx_set_power_mode(&dev, VL53L5CX_POWER_MODE_SLEEP) == VL53L5CX_STATUS_ERROR,
             "set_power_mode aborts immediately when get_power_mode fails");
  assertCond(g_waitCalls == 0U, "set_power_mode error never enters poll_for_answer");
  g_rdStatus = 0;

  std::printf("PASS: patched VL53L5CX ULD 124B frame/footer/bounds/corruption/early-abort checks (29/29 passed)\n");
  return 0;
}
""", encoding="utf-8")
subprocess.run(
    ["/usr/bin/clang++", "-std=c++17", "-O1", "-g",
     "-fsanitize=undefined", "-fno-sanitize-recover=all",
     f"-I{vl_dir}", str(vl_dir / "test_vl53_uld.cpp"),
     str(vl_dir / "vl53l5cx_api.cpp"), "-o", str(vl_dir / "test_vl53_uld")],
    check=True,
)
subprocess.run([str(vl_dir / "test_vl53_uld")], check=True)
PY

echo "=== [6/7] C++ TuyaProtocol <-> tinytuya v3.3/v3.4/v3.5 interop, negative security & mock E2E ==="
PYTHONDONTWRITEBYTECODE=1 "$UV_BIN" run --python 3.12 --with tinytuya==1.21.1 --no-build \
  python -B "$REPO_ROOT/tests/test_tuya_interop.py"

echo "=== [7/7] PlatformIO firmware builds (no upload) & ESP32-S3 ISR IRAM ELF audit ==="
"$UV_BIN" run --python 3.12 --with platformio pio run -d "$REPO_ROOT/esp_hotspot" -e esp32-c3-devkitm-1 -e esp32-s3-devkitc-1
"$UV_BIN" run --python 3.12 --with platformio pio run -d "$REPO_ROOT/esp_notifier" -e esp32-s3-devkitc-1 -e esp32-c3-devkitm-1 -e esp32dev

python3 -B - "$REPO_ROOT" <<'PY'
import glob
import os
import re
import subprocess
import sys
from pathlib import Path

repo_root = Path(sys.argv[1])
elf_path = repo_root / "esp_notifier" / ".pio" / "build" / "esp32-s3-devkitc-1" / "firmware.elf"
assert elf_path.is_file(), f"Missing ESP32-S3 ELF: {elf_path}"
objdumps = glob.glob(os.path.expanduser("~/.platformio/packages/toolchain-xtensa-esp-elf/bin/xtensa-esp32s3-elf-objdump"))
assert objdumps, "xtensa-esp32s3-elf-objdump not found"
disasm = subprocess.check_output([objdumps[0], "-d", "-C", str(elf_path)], text=True)
lines = disasm.splitlines()

for isr_name in ("onPortalEncoderIsr()", "onPortalSwitchIsr()"):
    start_idx = next((i for i, l in enumerate(lines) if l.endswith(f"{isr_name}>:")), None)
    assert start_idx is not None, f"ISR symbol {isr_name} missing in firmware.elf"
    header_addr = int(lines[start_idx].split()[0], 16)
    assert 0x40370000 <= header_addr < 0x403E0000, (
        f"{isr_name} at 0x{header_addr:08x} is NOT in ESP32-S3 IRAM!"
    )
    body = []
    for l in lines[start_idx + 1:]:
        if re.match(r"^[0-9a-f]{8} <.+>:$", l):
            break
        body.append(l)
    assert body, f"Empty disassembly body for {isr_name}"
    for l in body:
        parts = l.split("\t", 2)
        if len(parts) < 3:
            continue
        operand_text = parts[2]
        # Reject any call or literal-pool reference into SPI Flash (.flash.text 0x42xxxxxx / .flash.rodata 0x3cxxxxxx)
        for hex_tok in re.findall(r"\b([0-9a-f]{8})\b", operand_text):
            addr = int(hex_tok, 16)
            assert not (0x42000000 <= addr < 0x44000000), (
                f"FLASH-CACHE PANIC HAZARD in {isr_name}: flash-resident code ref 0x{addr:08x} in '{l.strip()}'"
            )
            assert not (0x3C000000 <= addr < 0x3D000000), (
                f"FLASH-CACHE PANIC HAZARD in {isr_name}: flash-resident rodata ref 0x{addr:08x} in '{l.strip()}'"
            )
print("PASS: ESP32-S3 ELF IRAM disassembly audit (onPortalEncoderIsr & onPortalSwitchIsr 100% IRAM/ROM-resident)")
PY

echo "ALL_TESTS_PASSED"
