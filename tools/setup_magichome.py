#!/usr/bin/env python3
"""Offline UDP 48899 provisioning & local TCP 5577 CLI for Magic Home (FluxLED) strips."""

from __future__ import annotations

import argparse
import ipaddress
import json
import math
import re
import socket
import subprocess
import sys
import time
from pathlib import Path

UDP_DISCOVERY_PORT = 48899
TCP_CONTROL_PORT = 5577
DISCOVERY_TOKEN = b"HF-A11ASSISTHREAD"
MAX_UDP_DATAGRAM = 1024
MAX_TCP_STATUS_BYTES = 256
STANDARD_STATUS_LEN = 14
WIRING_NAME_TO_NUM = {"RGB": 1, "GRB": 2, "BRG": 3}
WIRING_NUM_TO_NAME = {v: k for k, v in WIRING_NAME_TO_NUM.items()}
TRANSITION_CODES = {"gradual": 0x3A, "jump": 0x3B, "strobe": 0x3C}
MAX_CUSTOM_COLORS = 16
DEFAULT_PARTY_COLORS: tuple[tuple[int, int, int], ...] = (
    (255, 0, 90),
    (255, 0, 200),
    (180, 0, 255),
    (90, 0, 255),
    (0, 60, 255),
    (0, 180, 255),
    (0, 255, 210),
    (0, 255, 90),
    (90, 255, 0),
    (255, 130, 0),
    (255, 45, 0),
    (255, 0, 25),
)
DEFAULT_AP_TARGETS = (
    "255.255.255.255",
    "10.10.123.3",
    "10.10.123.255",
    "192.168.4.255",
    "10.10.100.254",
)

DEFINE_STRING_RE_TMPL = r'^\s*#define\s+{name}\s+"((?:[^"\\]|\\.)*)"'


def checksum(data: bytes) -> int:
    """Return 8-bit modular sum used by Magic Home TCP 5577 frames."""
    return sum(data) & 0xFF


def append_checksum(data: bytes) -> bytes:
    """Append trailing 8-bit checksum byte to a Magic Home frame."""
    return bytes(data) + bytes([checksum(data)])


def build_status_query() -> bytes:
    """Return standard Magic Home TCP 5577 status query packet."""
    return append_checksum(bytes([0x81, 0x8A, 0x8B]))


def build_power_packet(on: bool) -> bytes:
    """Build Magic Home TCP 5577 ON (0x23) or OFF (0x24) packet."""
    return append_checksum(bytes([0x71, 0x23 if on else 0x24, 0x0F]))


def build_rgb_packet(r: int, g: int, b: int) -> bytes:
    """Build Magic Home TCP 5577 RGB static color packet (clamped 0..255)."""
    cr = max(0, min(255, int(r)))
    cg = max(0, min(255, int(g)))
    cb = max(0, min(255, int(b)))
    return append_checksum(bytes([0x31, cr, cg, cb, 0x00, 0xF0, 0x0F]))


def build_wiring_packet(wiring: str | int) -> bytes:
    """Build Magic Home TCP 5577 0x62 wiring order packet (RGB=1, GRB=2, BRG=3)."""
    if isinstance(wiring, str):
        key = wiring.strip().upper()
        if key not in WIRING_NAME_TO_NUM:
            raise ValueError(f"Unsupported wiring order {wiring!r}; expected RGB, GRB, or BRG")
        num = WIRING_NAME_TO_NUM[key]
    elif isinstance(wiring, int) and not isinstance(wiring, bool) and wiring in WIRING_NUM_TO_NAME:
        num = wiring
    else:
        raise ValueError(f"Unsupported wiring number {wiring!r}; expected 1..3")
    return append_checksum(bytes([0x62, 0x00, num, 0x0F]))


def build_custom_pattern_packet(
    colors: list[tuple[int, int, int]] | tuple[tuple[int, int, int], ...],
    speed_delay: int = 5,
    transition: str = "gradual",
) -> bytes:
    """Build 70-byte Magic Home TCP 5577 0x51 custom multi-color pattern packet."""
    if not isinstance(colors, (list, tuple)) or not (1 <= len(colors) <= MAX_CUSTOM_COLORS):
        raise ValueError(f"colors must contain 1..{MAX_CUSTOM_COLORS} RGB triplets")
    if isinstance(speed_delay, bool) or not isinstance(speed_delay, int) or not (1 <= speed_delay <= 31):
        raise ValueError(f"speed_delay must be an integer in [1, 31] (got {speed_delay!r})")
    if not isinstance(transition, str) or transition.lower() not in TRANSITION_CODES:
        raise ValueError(f"transition must be one of {tuple(TRANSITION_CODES)}")

    msg = bytearray()
    for idx, rgb in enumerate(colors):
        if not isinstance(rgb, (list, tuple)) or len(rgb) != 3:
            raise ValueError(f"color[{idx}] must be a 3-element RGB triplet")
        r, g, b = rgb
        for cidx, ch in enumerate((r, g, b)):
            if isinstance(ch, bool) or not isinstance(ch, int) or not (0 <= ch <= 255):
                raise ValueError(f"color[{idx}][{cidx}] must be an integer in [0, 255]")
        msg.extend((0x51 if idx == 0 else 0x00, r, g, b))
    for _ in range(MAX_CUSTOM_COLORS - len(colors)):
        msg.extend((0x00, 0x01, 0x02, 0x03))
    msg.extend((0x00, speed_delay, TRANSITION_CODES[transition.lower()], 0xFF, 0x0F))
    return append_checksum(bytes(msg))


def parse_status_response(raw: bytes) -> dict:
    """Decode standard 14-byte 0x81 Magic Home status reply."""
    data = bytes(raw)
    if len(data) != STANDARD_STATUS_LEN or data[0] != 0x81:
        return {
            "valid": False,
            "checksum_ok": False,
            "raw_hex": data.hex(),
        }
    csum_ok = checksum(data[:13]) == data[13]
    if not csum_ok:
        return {
            "valid": False,
            "checksum_ok": False,
            "raw_hex": data.hex(),
        }
    power_byte = data[2]
    power = True if power_byte == 0x23 else (False if power_byte == 0x24 else None)
    wiring_num = (data[4] >> 4) & 0x0F
    return {
        "valid": True,
        "checksum_ok": True,
        "model_type": data[1],
        "power": power,
        "mode": data[3],
        "wiring_num": wiring_num,
        "wiring": WIRING_NUM_TO_NAME.get(wiring_num, f"UNKNOWN({wiring_num})"),
        "speed": data[5],
        "r": data[6],
        "g": data[7],
        "b": data[8],
        "warm_white": data[9],
        "version": data[10],
        "raw_hex": data.hex(),
    }


def _decode_c_string_literal(raw: str, label: str) -> str:
    out: list[str] = []
    i = 0
    n = len(raw)
    while i < n:
        ch = raw[i]
        if ch != "\\":
            out.append(ch)
            i += 1
            continue
        if i + 1 >= n:
            raise ValueError(f"{label} has dangling escape")
        nxt = raw[i + 1]
        if nxt in ('"', "\\", "'"):
            out.append(nxt)
            i += 2
        elif nxt == "n":
            out.append("\n")
            i += 2
        elif nxt == "r":
            out.append("\r")
            i += 2
        elif nxt == "t":
            out.append("\t")
            i += 2
        elif nxt == "0":
            out.append("\0")
            i += 2
        else:
            raise ValueError(f"{label} contains unsupported escape sequence")
    return "".join(out)


def _validate_at_param(value: str, label: str, allow_empty: bool) -> str:
    if not allow_empty and not value:
        raise ValueError(f"{label} must not be empty")
    try:
        value.encode("ascii")
    except UnicodeEncodeError:
        raise ValueError(f"{label} must contain ASCII characters only") from None
    if any(ord(c) < 0x20 or ord(c) == 0x7F for c in value):
        raise ValueError(f"{label} contains disallowed control characters")
    if "," in value:
        raise ValueError(f"{label} cannot contain ',' (AT field delimiter)")
    return value


def _validate_timeout(value: float) -> float:
    if not isinstance(value, (int, float)) or isinstance(value, bool):
        raise ValueError("timeout must be numeric")
    fval = float(value)
    if not math.isfinite(fval) or not (0.1 <= fval <= 60.0):
        raise ValueError("timeout must be finite in [0.1, 60.0] seconds")
    return fval


def load_wifi_creds_from_secrets(secrets_path: Path) -> tuple[str, str]:
    """Read WIFI_SSID and WIFI_PASS safely from secrets.h without printing secrets."""
    if secrets_path.is_symlink():
        raise ValueError(f"Refusing symlink path: {secrets_path}")
    if not secrets_path.is_file():
        raise FileNotFoundError(f"Secrets file not found: {secrets_path}")
    text = secrets_path.read_text(encoding="utf-8")

    ssid_match = re.search(DEFINE_STRING_RE_TMPL.format(name="WIFI_SSID"), text, re.MULTILINE)
    pass_match = re.search(DEFINE_STRING_RE_TMPL.format(name="WIFI_PASS"), text, re.MULTILINE)
    if not ssid_match or not pass_match:
        raise ValueError(f"WIFI_SSID or WIFI_PASS macro missing in {secrets_path}")

    ssid = _validate_at_param(
        _decode_c_string_literal(ssid_match.group(1), "WIFI_SSID"), "WIFI_SSID", False
    )
    password = _validate_at_param(
        _decode_c_string_literal(pass_match.group(1), "WIFI_PASS"), "WIFI_PASS", True
    )
    return ssid, password


def _run_cmd_stdout(cmd: list[str]) -> str | None:
    try:
        res = subprocess.run(
            cmd,
            capture_output=True,
            text=True,
            timeout=2.0,
            check=False,
        )
    except (OSError, subprocess.SubprocessError):
        return None
    val = res.stdout.strip()
    return val or None


def _find_wifi_interfaces() -> list[str]:
    """Return macOS Wi-Fi BSD interface name first if discoverable, plus en0..en3."""
    ifaces: list[str] = []
    out = _run_cmd_stdout(["networksetup", "-listallhardwareports"])
    if out:
        blocks = out.split("Hardware Port:")
        wifi_devs: list[str] = []
        other_devs: list[str] = []
        for blk in blocks:
            m = re.search(r"Device:\s*(en\d+)", blk)
            if not m:
                continue
            dev = m.group(1)
            if "wi-fi" in blk.lower() or "airport" in blk.lower():
                wifi_devs.append(dev)
            else:
                other_devs.append(dev)
        ifaces.extend(wifi_devs)
        for d in other_devs:
            if d not in ifaces:
                ifaces.append(d)
    for fallback in ("en0", "en1", "en2"):
        if fallback not in ifaces:
            ifaces.append(fallback)
    return ifaces


def active_network_targets() -> tuple[list[str], list[str]]:
    """Return active macOS IPv4 addresses and candidate broadcast/router targets."""
    local_ips: list[str] = []
    targets: list[str] = []
    for iface in _find_wifi_interfaces():
        ip = _run_cmd_stdout(["ipconfig", "getifaddr", iface])
        if not ip:
            continue
        try:
            ipaddress.IPv4Address(ip)
        except ipaddress.AddressValueError:
            continue
        if ip not in local_ips:
            local_ips.append(ip)
        mask = _run_cmd_stdout(["ipconfig", "getoption", iface, "subnet_mask"]) or "255.255.255.0"
        try:
            bcast = str(ipaddress.IPv4Interface(f"{ip}/{mask}").network.broadcast_address)
            if bcast not in targets:
                targets.append(bcast)
        except ValueError:
            pass
        router = _run_cmd_stdout(["ipconfig", "getoption", iface, "router"])
        if router:
            try:
                ipaddress.IPv4Address(router)
                if router not in targets:
                    targets.append(router)
            except ipaddress.AddressValueError:
                pass
    return local_ips, targets


def open_udp_session_socket() -> socket.socket:
    """Open one persistent UDP socket bound on wildcard IP so broadcast + unicast replies arrive."""
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(("", 0))
    return sock


def drain_udp_socket(sock: socket.socket, max_packets: int = 32) -> None:
    """Flush any stale buffered datagrams before issuing the next AT command."""
    prev_timeout = sock.gettimeout()
    try:
        sock.settimeout(0.0)
        for _ in range(max_packets):
            try:
                sock.recvfrom(MAX_UDP_DATAGRAM)
            except (BlockingIOError, socket.timeout, OSError):
                break
    finally:
        sock.settimeout(prev_timeout)


def parse_discovery_line(raw: str) -> tuple[str, str, str] | None:
    """Parse '<ip>,<mac>,<model>' reply from UDP 48899 discovery."""
    parts = [p.strip() for p in raw.strip().split(",")]
    if len(parts) < 2:
        return None
    try:
        ipaddress.IPv4Address(parts[0])
    except ipaddress.AddressValueError:
        return None
    mac = parts[1]
    model = parts[2] if len(parts) >= 3 else ""
    return parts[0], mac, model


def discover_targets(
    sock: socket.socket,
    timeout: float = 2.5,
    extra_ips: tuple[str, ...] = (),
    port: int = UDP_DISCOVERY_PORT,
    include_defaults: bool = True,
) -> list[tuple[str, str, str]]:
    """Broadcast HF-A11ASSISTHREAD on UDP 48899 and collect responding controllers."""
    timeout = _validate_timeout(timeout)
    local_ips: list[str] = []
    dynamic_targets: list[str] = []
    if include_defaults:
        local_ips, dynamic_targets = active_network_targets()

    seen_targets: list[str] = []
    pool = (*extra_ips, *dynamic_targets, *(DEFAULT_AP_TARGETS if include_defaults else ()))
    for ip in pool:
        if ip and ip not in seen_targets:
            seen_targets.append(ip)

    drain_udp_socket(sock)
    for dest in seen_targets:
        try:
            sock.sendto(DISCOVERY_TOKEN, (dest, port))
        except OSError:
            pass

    devices: dict[tuple[str, str], tuple[str, str, str]] = {}
    deadline = time.monotonic() + timeout
    while True:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            break
        sock.settimeout(remaining)
        try:
            data, addr = sock.recvfrom(MAX_UDP_DATAGRAM)
        except (socket.timeout, OSError):
            break
        if addr[0] in local_ips and data == DISCOVERY_TOKEN:
            continue
        text = data.decode("ascii", errors="replace").strip()
        if not text or text == DISCOVERY_TOKEN.decode("ascii"):
            continue
        parsed = parse_discovery_line(text)
        if parsed:
            devices[(parsed[0], parsed[1])] = parsed
    return list(devices.values())


def send_at(
    sock: socket.socket,
    ip: str,
    cmd: str,
    redact_log: str | None = None,
    timeout: float = 2.0,
    port: int = UDP_DISCOVERY_PORT,
) -> str:
    """Send one AT/control UDP 48899 command on the bound socket, filtering spurious packets."""
    timeout = _validate_timeout(timeout)
    cmd_stripped = cmd.strip()
    print(f"> {redact_log if redact_log is not None else cmd_stripped}")
    drain_udp_socket(sock)
    sock.sendto(cmd.encode("ascii"), (ip, port))

    deadline = time.monotonic() + timeout
    while True:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            return ""
        sock.settimeout(remaining)
        try:
            data, addr = sock.recvfrom(MAX_UDP_DATAGRAM)
        except (socket.timeout, OSError):
            return ""
        if addr[0] != ip:
            continue
        text = data.decode("ascii", errors="replace").strip()
        if not text:
            continue
        if text == DISCOVERY_TOKEN.decode("ascii"):
            continue
        if cmd_stripped.upper().startswith("AT") and text == cmd_stripped:
            continue
        if parse_discovery_line(text) is not None:
            continue
        return text


def tcp_exchange(
    ip: str,
    packet: bytes,
    expect_reply: bool = True,
    expected_len: int = STANDARD_STATUS_LEN,
    timeout: float = 2.5,
    port: int = TCP_CONTROL_PORT,
) -> bytes:
    """Send one binary Magic Home frame over TCP 5577 and read bounded response."""
    timeout = _validate_timeout(timeout)
    ipaddress.IPv4Address(ip)
    with socket.create_connection((ip, port), timeout=timeout) as conn:
        conn.settimeout(timeout)
        conn.sendall(packet)
        if not expect_reply:
            return b""
        buf = bytearray()
        deadline = time.monotonic() + timeout
        while len(buf) < expected_len and len(buf) < MAX_TCP_STATUS_BYTES:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            conn.settimeout(remaining)
            try:
                chunk = conn.recv(MAX_TCP_STATUS_BYTES - len(buf))
            except socket.timeout:
                break
            if not chunk:
                break
            buf.extend(chunk)
        return bytes(buf[:MAX_TCP_STATUS_BYTES])


def _print_tcp_status(ip: str, port: int = TCP_CONTROL_PORT) -> None:
    try:
        raw = tcp_exchange(ip, build_status_query(), expect_reply=True, timeout=2.0, port=port)
    except OSError as exc:
        print(f"  tcp:{port} query unavailable ({exc})")
        return
    if not raw:
        print(f"  tcp:{port} no status bytes returned")
        return
    st = parse_status_response(raw)
    if st["valid"]:
        pwr = "ON" if st["power"] is True else ("OFF" if st["power"] is False else "UNKNOWN")
        print(
            f"  tcp:{port} model=0x{st['model_type']:02x} power={pwr} mode=0x{st['mode']:02x} "
            f"speed={st['speed']} wiring={st['wiring']} rgb=({st['r']},{st['g']},{st['b']}) "
            f"ww={st['warm_white']} ver={st['version']} csum_ok={st['checksum_ok']} raw={st['raw_hex']}"
        )
    else:
        print(f"  tcp:{port} invalid/non-standard reply csum_ok={st['checksum_ok']} raw={st['raw_hex']}")


def cmd_scan(args: argparse.Namespace) -> int:
    sock = open_udp_session_socket()
    try:
        found = discover_targets(sock, timeout=args.timeout)
    finally:
        sock.close()
    if not found:
        print("No Magic Home devices answered UDP 48899 discovery on the active network.")
        return 1
    for ip, mac, model in found:
        print(f"[found] ip={ip} mac={mac} model={model or 'unknown'}")
        _print_tcp_status(ip)
    return 0


def cmd_provision(args: argparse.Namespace) -> int:
    target_ip: str | None = None
    if args.ip:
        try:
            target_ip = str(ipaddress.IPv4Address(args.ip))
        except ipaddress.AddressValueError:
            print(f"ERROR: Invalid --ip address '{args.ip}'", file=sys.stderr)
            return 2

    repo_root = Path(__file__).resolve().parent.parent
    secrets_path = (
        Path(args.secrets)
        if args.secrets
        else (repo_root / "esp_notifier" / "include" / "secrets.h")
    )

    try:
        if args.ssid is not None:
            ssid = _validate_at_param(args.ssid, "--ssid", False)
            password = _validate_at_param(args.password or "", "--pass", True)
        else:
            ssid, password = load_wifi_creds_from_secrets(secrets_path)
            if args.password is not None:
                password = _validate_at_param(args.password, "--pass", True)
    except (OSError, ValueError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2

    if not password and not args.open_wifi:
        print(
            "ERROR: Empty Wi-Fi password; refusing OPEN network provisioning (pass --open-wifi if intentional).",
            file=sys.stderr,
        )
        return 2

    sock = open_udp_session_socket()
    try:
        extra = (target_ip,) if target_ip else ()
        found = discover_targets(sock, timeout=args.timeout, extra_ips=extra)
        if target_ip:
            matched = [d for d in found if d[0] == target_ip]
            if matched:
                ip, mac, model = matched[0]
            else:
                ip, mac, model = target_ip, "unknown", "manual"
                # Re-ping target IP directly on same UDP socket so AT session unlocks, then drain.
                discover_targets(sock, timeout=0.6, extra_ips=(target_ip,), include_defaults=False)
                drain_udp_socket(sock)
        else:
            if not found:
                print(
                    "ERROR: No LEDnet/Magic Home controller found on UDP 48899.\n"
                    "Confirm your computer's Wi-Fi is connected to the flashing LEDnetXXXXXX AP and retry.",
                    file=sys.stderr,
                )
                return 1
            ip, mac, model = found[0]
            if len(found) > 1:
                print(f"[warn] Multiple devices found ({len(found)}); targeting first: {ip}")

        print(f"[target] ip={ip} mac={mac} model={model or 'unknown'}")
        _print_tcp_status(ip)

        ack = send_at(sock, ip, "+ok", timeout=1.0)
        if ack:
            print(f"< {ack}")

        lver = send_at(sock, ip, "AT+LVER\r", timeout=1.5)
        if lver:
            print(f"< {lver}")

        ssid_resp = send_at(sock, ip, f"AT+WSSSID={ssid}\r", timeout=2.0)
        print(f"< {ssid_resp or '(timeout)'}")
        if "+ok" not in ssid_resp.lower():
            print(
                f"ERROR: Controller ({ip}, model={model or 'unknown'}) did not accept AT+WSSSID.\n"
                "Controller may use an updated non-HF-AT protocol — verify protocol compatibility.",
                file=sys.stderr,
            )
            return 2

        if password:
            key_cmd = f"AT+WSKEY=WPA2PSK,AES,{password}\r"
            key_log = "AT+WSKEY=WPA2PSK,AES,<REDACTED>"
        else:
            key_cmd = "AT+WSKEY=OPEN,NONE\r"
            key_log = "AT+WSKEY=OPEN,NONE"
        key_resp = send_at(sock, ip, key_cmd, redact_log=key_log, timeout=2.0)
        key_ok = "+ok" in key_resp.lower()
        print(f"< {'+ok (redacted)' if key_ok else '(rejected/timeout, redacted)'}")
        if not key_ok:
            print("ERROR: Controller rejected AT+WSKEY.", file=sys.stderr)
            return 2

        mode_resp = send_at(sock, ip, "AT+WMODE=STA\r", timeout=2.0)
        print(f"< {mode_resp or '(timeout)'}")
        if "+ok" not in mode_resp.lower():
            print("ERROR: Controller rejected AT+WMODE=STA.", file=sys.stderr)
            return 2

        z_resp = send_at(sock, ip, "AT+Z\r", timeout=1.5)
        print(f"< {z_resp or '(rebooting)'}")
        print(
            f"\nPROVISIONED_OK -> Controller rebooting into '{ssid}'.\n"
            f"Switch your computer's Wi-Fi back to '{ssid}' and run:\n"
            "  python3 -B tools/setup_magichome.py scan"
        )
        return 0
    finally:
        sock.close()


def _parse_ipv4(raw: str) -> str:
    try:
        return str(ipaddress.IPv4Address(raw))
    except ipaddress.AddressValueError as exc:
        raise argparse.ArgumentTypeError(f"Invalid IPv4 address '{raw}'") from exc


def _parse_timeout(raw: str) -> float:
    try:
        val = float(raw)
        return _validate_timeout(val)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(str(exc)) from exc


def _parse_u8(raw: str) -> int:
    try:
        val = int(raw, 10)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(f"Expected integer in 0..255 (got {raw!r})") from exc
    if not (0 <= val <= 255):
        raise argparse.ArgumentTypeError(f"RGB value must be in 0..255 (got {val})")
    return val


def _parse_speed_delay(raw: str) -> int:
    try:
        val = int(raw, 10)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(f"Expected integer in 1..31 (got {raw!r})") from exc
    if not (1 <= val <= 31):
        raise argparse.ArgumentTypeError(f"speed_delay must be in 1..31 (got {val})")
    return val


def load_party_config(config_path: Path | None = None) -> tuple[list[tuple[int, int, int]], int, str]:
    """Load validated party_colors, party_speed_delay, and party_transition from bulb_config.json."""
    cfg_path = config_path or (Path(__file__).resolve().parent.parent / "bulb_config.json")
    if cfg_path.is_symlink():
        raise ValueError(f"Refusing symlink path: {cfg_path}")
    if not cfg_path.exists():
        return [tuple(c) for c in DEFAULT_PARTY_COLORS], 5, "gradual"
    if not cfg_path.is_file():
        raise ValueError(f"Config path is not a regular file: {cfg_path}")
    raw = json.loads(cfg_path.read_text(encoding="utf-8"))
    strip = raw.get("led_strip") if isinstance(raw, dict) else None
    if not isinstance(strip, dict):
        return [tuple(c) for c in DEFAULT_PARTY_COLORS], 5, "gradual"
    colors_raw = strip.get("party_colors")
    speed = strip.get("party_speed_delay", 5)
    trans_raw = strip.get("party_transition", "gradual")
    if not isinstance(trans_raw, str):
        raise ValueError("led_strip.party_transition in bulb_config.json must be a string")
    trans = trans_raw.lower()
    if not isinstance(colors_raw, list) or not (2 <= len(colors_raw) <= MAX_CUSTOM_COLORS):
        raise ValueError("led_strip.party_colors in bulb_config.json is invalid")
    colors: list[tuple[int, int, int]] = []
    for idx, c in enumerate(colors_raw):
        if not isinstance(c, list) or len(c) != 3:
            raise ValueError(f"led_strip.party_colors[{idx}] must be a 3-element [R, G, B] list")
        for cidx, ch in enumerate(c):
            if isinstance(ch, bool) or not isinstance(ch, int) or not (0 <= ch <= 255):
                raise ValueError(
                    f"led_strip.party_colors[{idx}][{cidx}] must be an integer in [0, 255]"
                )
        colors.append((c[0], c[1], c[2]))
    # Validate full packet build here so malformed JSON fails cleanly
    build_custom_pattern_packet(colors, speed, trans)
    return colors, speed, trans


def cmd_status(args: argparse.Namespace) -> int:
    _print_tcp_status(args.ip)
    return 0


def cmd_power(args: argparse.Namespace, on: bool) -> int:
    try:
        tcp_exchange(args.ip, build_power_packet(on), expect_reply=False, timeout=2.5)
    except OSError as exc:
        print(f"ERROR: Failed sending power command to {args.ip}: {exc}", file=sys.stderr)
        return 1
    print(f"[magic_home] Sent {'ON' if on else 'OFF'} to {args.ip}:{TCP_CONTROL_PORT}")
    return 0


def cmd_rgb(args: argparse.Namespace) -> int:
    pkt = build_rgb_packet(args.r, args.g, args.b)
    try:
        tcp_exchange(args.ip, pkt, expect_reply=False, timeout=2.5)
    except OSError as exc:
        print(f"ERROR: Failed sending RGB command to {args.ip}: {exc}", file=sys.stderr)
        return 1
    print(f"[magic_home] Sent RGB=({args.r},{args.g},{args.b}) to {args.ip}:{TCP_CONTROL_PORT}")
    return 0


def cmd_wiring(args: argparse.Namespace) -> int:
    pkt = build_wiring_packet(args.order)
    try:
        tcp_exchange(args.ip, pkt, expect_reply=False, timeout=2.5)
    except OSError as exc:
        print(f"ERROR: Failed sending wiring command to {args.ip}: {exc}", file=sys.stderr)
        return 1
    print(f"[magic_home] Set wiring={args.order.upper()} on {args.ip}:{TCP_CONTROL_PORT}")
    return 0


def cmd_party(args: argparse.Namespace) -> int:
    try:
        colors, def_speed, def_trans = load_party_config()
        speed = args.speed if args.speed is not None else def_speed
        trans = args.transition if args.transition is not None else def_trans
        pkt = build_custom_pattern_packet(colors, speed, trans)
        tcp_exchange(args.ip, build_power_packet(True), expect_reply=False, timeout=2.5)
        time.sleep(0.45)
        tcp_exchange(args.ip, pkt, expect_reply=False, timeout=2.5)
        time.sleep(0.5)
    except (OSError, ValueError, json.JSONDecodeError) as exc:
        print(f"ERROR: Failed sending party pattern to {args.ip}: {exc}", file=sys.stderr)
        return 1
    print(
        f"[magic_home] Started party pattern ({len(colors)} colors, {trans}, delay={speed}) on {args.ip}:{TCP_CONTROL_PORT}"
    )
    _print_tcp_status(args.ip)
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Offline UDP 48899 provisioner & local TCP 5577 controller for Magic Home strips."
    )
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_scan = sub.add_parser("scan", help="Discover Magic Home controllers on active network")
    p_scan.add_argument(
        "--timeout", type=_parse_timeout, default=2.5, help="UDP discovery timeout seconds [0.1..60]"
    )

    p_prov = sub.add_parser(
        "provision",
        help="Provision controller AP (LEDnetXXXXXX) onto SoftAP via UDP 48899 AT commands",
    )
    p_prov.add_argument("--ssid", default=None, help="Target Wi-Fi SSID (default: read secrets.h)")
    p_prov.add_argument("--pass", dest="password", default=None, help="Target Wi-Fi password")
    p_prov.add_argument("--ip", default=None, help="Explicit controller AP IP (optional)")
    p_prov.add_argument("--secrets", default=None, help="Path to esp_notifier secrets.h")
    p_prov.add_argument(
        "--open-wifi", action="store_true", help="Explicitly allow empty password (OPEN Wi-Fi)"
    )
    p_prov.add_argument(
        "--timeout", type=_parse_timeout, default=2.5, help="UDP discovery timeout seconds [0.1..60]"
    )

    p_st = sub.add_parser("status", help="Query TCP 5577 status from controller IP")
    p_st.add_argument("ip", type=_parse_ipv4, help="Controller IPv4 address")

    p_on = sub.add_parser("on", help="Turn Magic Home strip ON over TCP 5577")
    p_on.add_argument("ip", type=_parse_ipv4, help="Controller IPv4 address")

    p_off = sub.add_parser("off", help="Turn Magic Home strip OFF over TCP 5577")
    p_off.add_argument("ip", type=_parse_ipv4, help="Controller IPv4 address")

    p_rgb = sub.add_parser("rgb", help="Set static RGB color over TCP 5577")
    p_rgb.add_argument("ip", type=_parse_ipv4, help="Controller IPv4 address")
    p_rgb.add_argument("r", type=_parse_u8, help="Red 0..255")
    p_rgb.add_argument("g", type=_parse_u8, help="Green 0..255")
    p_rgb.add_argument("b", type=_parse_u8, help="Blue 0..255")

    p_wire = sub.add_parser("wiring", help="Set 4-pin strip channel wiring order (RGB/GRB/BRG)")
    p_wire.add_argument("ip", type=_parse_ipv4, help="Controller IPv4 address")
    p_wire.add_argument("order", choices=("rgb", "grb", "brg", "RGB", "GRB", "BRG"), help="Channel order")

    p_party = sub.add_parser("party", help="Start custom 0x51 neon party pattern over TCP 5577")
    p_party.add_argument("ip", type=_parse_ipv4, help="Controller IPv4 address")
    p_party.add_argument(
        "--speed", type=_parse_speed_delay, default=None, help="Step delay 1 (fastest)..31 (slowest)"
    )
    p_party.add_argument(
        "--transition", choices=("gradual", "jump", "strobe"), default=None, help="Transition type"
    )

    args = parser.parse_args(argv)
    if args.cmd == "scan":
        return cmd_scan(args)
    if args.cmd == "provision":
        return cmd_provision(args)
    if args.cmd == "status":
        return cmd_status(args)
    if args.cmd == "on":
        return cmd_power(args, True)
    if args.cmd == "off":
        return cmd_power(args, False)
    if args.cmd == "rgb":
        return cmd_rgb(args)
    if args.cmd == "wiring":
        return cmd_wiring(args)
    if args.cmd == "party":
        return cmd_party(args)
    return 1


if __name__ == "__main__":
    sys.exit(main())
