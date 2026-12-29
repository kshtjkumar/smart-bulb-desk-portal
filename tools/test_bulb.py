#!/usr/bin/env python3
"""CLI probe and manual test driver for Wipro 2.5W (Tuya LAN) smart bulb."""

from __future__ import annotations

import argparse
import json
import os
import sys
import time
from pathlib import Path
from typing import Any

import tinytuya

DEFAULT_BULB_IP = "192.168.4.3"
PROBE_VERSIONS = (3.3, 3.4, 3.5)
MIN_PACKET_GAP_SEC = 0.4

_FALLBACK_ALERT_PATTERNS: dict[str, tuple[float, float, list[tuple[float, float]]]] = {
    "calendar": (
        225.0,
        100.0,
        [(100.0, 0.65), (10.0, 0.45)] * 3,
    ),
    "gmail": (
        0.0,
        100.0,
        [(100.0, 0.45), (10.0, 0.45)] * 3,
    ),
    "discord": (
        285.0,
        100.0,
        [(100.0, 0.4), (10.0, 0.4), (100.0, 0.4), (10.0, 0.9)] * 2,
    ),
    "sleep": (
        25.0,
        100.0,
        [(100.0, 1.1), (12.0, 0.6)] * 3,
    ),
}


def _load_alert_patterns() -> dict[str, tuple[float, float, list[tuple[float, float]]]]:
    patterns = dict(_FALLBACK_ALERT_PATTERNS)
    cfg_path = Path(__file__).resolve().parent.parent / "bulb_config.json"
    if not cfg_path.is_file() or cfg_path.is_symlink():
        return patterns
    try:
        raw = json.loads(cfg_path.read_text(encoding="utf-8"))
        alerts = raw.get("alerts")
        if not isinstance(alerts, dict):
            return patterns
        loaded: dict[str, tuple[float, float, list[tuple[float, float]]]] = {}
        for name, pat in alerts.items():
            if not isinstance(pat, dict):
                continue
            hue = float(pat["hue_deg"]) % 360.0
            sat = float(pat["sat_pct"])
            blinks = int(pat["blinks"])
            high = float(pat["high_pct"])
            low = float(pat["low_pct"])
            on_sec = max(int(pat["on_ms"]), 400) / 1000.0
            off_sec = max(int(pat["off_ms"]), 400) / 1000.0
            pause_sec = max(int(pat["pause_ms"]), 400) / 1000.0
            if bool(pat.get("double_tap", False)):
                steps = [(high, on_sec), (low, off_sec), (high, on_sec), (low, pause_sec)] * blinks
            else:
                steps = [(high, on_sec), (low, off_sec)] * blinks
            loaded[name] = (hue, sat, steps)
        if loaded:
            patterns.update(loaded)
    except Exception:
        return dict(_FALLBACK_ALERT_PATTERNS)
    return patterns


# (hue_deg, sat_pct, list of (brightness_pct, hold_sec) steps)
ALERT_PATTERNS: dict[str, tuple[float, float, list[tuple[float, float]]]] = _load_alert_patterns()

SWITCH_DPS = {"1", "20"}
RESTORABLE_BULB_DPS = {"1", "2", "3", "4", "5", "20", "21", "22", "23", "24"}


def _strip_unquoted_comment(raw: str) -> str:
    """Strip inline # comments only outside matching quotes."""
    in_quote: str | None = None
    for idx, ch in enumerate(raw):
        if ch in ('"', "'") and (idx == 0 or raw[idx - 1] != "\\"):
            if in_quote == ch:
                in_quote = None
            elif in_quote is None:
                in_quote = ch
        elif ch == "#" and in_quote is None and (idx == 0 or raw[idx - 1].isspace()):
            return raw[:idx].strip()
    return raw.strip()


def load_dotenv(env_path: Path) -> None:
    """Populate os.environ from a .env file without overriding existing env vars."""
    if not env_path.is_file():
        return
    for raw_line in env_path.read_text(encoding="utf-8-sig").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        if line.startswith("export "):
            line = line[len("export "):].strip()
        key, raw_value = line.split("=", 1)
        key = key.strip()
        value = _strip_unquoted_comment(raw_value.strip())
        if not key:
            continue
        if len(value) >= 2 and value[0] == value[-1] and value[0] in ('"', "'"):
            value = value[1:-1]
        os.environ.setdefault(key, value)


def get_config() -> dict[str, Any]:
    """Read and validate bulb configuration from environment variables."""
    ip = os.environ.get("BULB_IP", "").strip() or DEFAULT_BULB_IP
    dev_id = os.environ.get("BULB_ID", "").strip()
    local_key = os.environ.get("BULB_LOCAL_KEY", "").strip()
    raw_version = os.environ.get("BULB_VERSION", "").strip()

    missing = []
    if not dev_id:
        missing.append("BULB_ID")
    if not local_key:
        missing.append("BULB_LOCAL_KEY")
    if missing:
        raise ValueError(
            f"Missing {', '.join(missing)}. Copy .env.example to .env and fill your "
            "Smart Life device credentials (see README.md)."
        )

    version: float | None = None
    if raw_version:
        try:
            version = float(raw_version)
        except ValueError as exc:
            raise ValueError(
                f"Invalid BULB_VERSION={raw_version!r}; expected 3.3, 3.4, or 3.5."
            ) from exc
        if version not in PROBE_VERSIONS:
            raise ValueError(
                f"Unsupported BULB_VERSION={version}; expected one of {PROBE_VERSIONS}."
            )

    return {
        "ip": ip,
        "dev_id": dev_id,
        "local_key": local_key,
        "version": version,
    }


def is_tuya_error(res: Any) -> bool:
    """Return True if a tinytuya response dict represents an error."""
    return isinstance(res, dict) and ("Error" in res or "Err" in res)


def format_tuya_error(res: Any) -> str:
    """Render a concise error description from a tinytuya response."""
    if isinstance(res, dict):
        err = res.get("Error") or "Unknown Tuya error"
        code = res.get("Err")
        return f"{err} (Err={code})" if code is not None else str(err)
    return repr(res)


def ensure_tuya_ok(res: Any, action: str) -> Any:
    """Raise RuntimeError when a tinytuya command returns an error dict."""
    if is_tuya_error(res):
        raise RuntimeError(f"{action} failed: {format_tuya_error(res)}")
    return res


def make_bulb(
    dev_id: str,
    ip: str,
    local_key: str,
    version: float,
    timeout: float = 4.0,
    retry_limit: int = 1,
    persist: bool = True,
) -> tinytuya.BulbDevice:
    """Instantiate a configured BulbDevice without logging sensitive credentials."""
    bulb = tinytuya.BulbDevice(
        dev_id,
        address=ip,
        local_key=local_key,
        connection_timeout=timeout,
        connection_retry_limit=retry_limit,
        persist=persist,
    )
    bulb.set_socketTimeout(timeout)
    bulb.set_socketRetryLimit(retry_limit)
    bulb.set_version(version)
    return bulb


def infer_bulb_type(dps: dict[str, Any]) -> str:
    """Infer Tuya bulb schema type ('B' for DP 20+, 'A' for DP 1+)."""
    if "20" in dps:
        return "B"
    if "1" in dps:
        return "A"
    return "unknown"


def apply_inferred_bulb_type(bulb: tinytuya.BulbDevice, dps: dict[str, Any]) -> str:
    """Configure BulbDevice DP mapping only when detect_bulb() left it unconfigured."""
    if bulb.bulb_configured and bulb.bulb_type:
        return str(bulb.bulb_type)
    bulb_type = infer_bulb_type(dps)
    if bulb_type in ("A", "B"):
        # BulbDevice.__init__ pre-populates non-None placeholders that block set_bulb_capabilities
        bulb.dpset["value_min"] = None
        bulb.dpset["value_max"] = None
        bulb.dpset["value_hexformat"] = None
        bulb.set_bulb_type(bulb_type)
    return str(bulb.bulb_type or bulb_type)


def probe_bulb(cfg: dict[str, Any]) -> tuple[float, dict[str, Any], tinytuya.BulbDevice]:
    """Connect and probe protocol version (or validate configured version)."""
    candidates = (cfg["version"],) if cfg["version"] is not None else PROBE_VERSIONS
    errors: dict[str, str] = {}

    for ver in candidates:
        bulb = make_bulb(cfg["dev_id"], cfg["ip"], cfg["local_key"], version=ver, persist=True)
        try:
            st = bulb.status()
        except Exception as exc:
            bulb.set_socketPersistent(False)
            errors[str(ver)] = str(exc)
            continue

        if isinstance(st, dict) and isinstance(st.get("dps"), dict):
            return ver, st, bulb
        bulb.set_socketPersistent(False)
        errors[str(ver)] = format_tuya_error(st)

    summary = "; ".join(f"v{v}: {msg}" for v, msg in errors.items())
    raise RuntimeError(f"Failed to connect to bulb at {cfg['ip']} ({summary})")


def connect_and_init(cfg: dict[str, Any]) -> tuple[float, dict[str, Any], tinytuya.BulbDevice, str]:
    """Probe/connect to bulb and configure bulb_type if unconfigured."""
    ver, st, bulb = probe_bulb(cfg)
    bulb_type = apply_inferred_bulb_type(bulb, st["dps"])
    return ver, st, bulb, bulb_type


def extract_saved_dps(st: dict[str, Any]) -> dict[str, Any]:
    """Extract non-empty DPs from a status() response, omitting conflicting colour DP in white mode."""
    raw_dps = st.get("dps")
    if not isinstance(raw_dps, dict):
        return {}
    dps = {
        str(k): v
        for k, v in raw_dps.items()
        if str(k) != "" and v is not None
    }
    if dps.get("21") == "white":
        dps.pop("24", None)
    if dps.get("2") == "white":
        dps.pop("5", None)
    return dps


def is_bulb_on(dps: dict[str, Any]) -> bool:
    """Check whether the bulb switch DP is currently True."""
    if "20" in dps:
        return bool(dps["20"])
    if "1" in dps:
        return bool(dps["1"])
    return False


def _send_restore_dps(bulb: tinytuya.BulbDevice, dps_payload: dict[str, Any]) -> bool:
    """Send DP restore payload with single filtered fallback if full payload fails."""
    if not dps_payload:
        return True
    try:
        res = bulb.set_multiple_values(dps_payload)
        if not is_tuya_error(res):
            return True
    except Exception:
        res = None

    subset = {k: v for k, v in dps_payload.items() if k in RESTORABLE_BULB_DPS}
    if not subset or subset == dps_payload:
        print(f"Warning: failed to restore bulb DPs: {format_tuya_error(res)}", file=sys.stderr)
        return False

    time.sleep(MIN_PACKET_GAP_SEC)
    try:
        res_sub = bulb.set_multiple_values(subset)
        if not is_tuya_error(res_sub):
            return True
        print(f"Warning: fallback DP restore failed: {format_tuya_error(res_sub)}", file=sys.stderr)
    except Exception as exc:
        print(f"Warning: fallback DP restore raised error: {exc}", file=sys.stderr)
    return False


def restore_bulb_state(bulb: tinytuya.BulbDevice, saved_dps: dict[str, Any], was_on: bool) -> bool:
    """Restore snapshotted DPs cleanly; if originally off, restore attributes before turning off."""
    if not saved_dps:
        return True

    if was_on:
        return _send_restore_dps(bulb, saved_dps)

    non_switch = {k: v for k, v in saved_dps.items() if k not in SWITCH_DPS}
    ok_attrs = True
    if non_switch:
        ok_attrs = _send_restore_dps(bulb, non_switch)
        time.sleep(MIN_PACKET_GAP_SEC)

    try:
        res_off = bulb.turn_off()
        if is_tuya_error(res_off):
            print(f"Warning: failed to turn bulb back off: {format_tuya_error(res_off)}", file=sys.stderr)
            return False
        return ok_attrs
    except Exception as exc:
        print(f"Warning: turn_off restore raised error: {exc}", file=sys.stderr)
        return False


def run_alert_pattern(bulb: tinytuya.BulbDevice, pattern_name: str, initial_dps: dict[str, Any]) -> bool:
    """Execute a named blink pattern with >=400ms Tuya packet pacing and restore prior state."""
    hue_deg, sat_pct, steps = ALERT_PATTERNS[pattern_name]
    saved_dps = extract_saved_dps({"dps": initial_dps})
    was_on = is_bulb_on(initial_dps)
    restored = False

    try:
        if not was_on:
            ensure_tuya_ok(bulb.turn_on(), "turn_on")
            time.sleep(MIN_PACKET_GAP_SEC)

        h_norm = hue_deg / 360.0
        s_norm = sat_pct / 100.0
        for val_pct, hold_sec in steps:
            ensure_tuya_ok(bulb.set_hsv(h_norm, s_norm, val_pct / 100.0), "set_hsv")
            time.sleep(max(hold_sec, MIN_PACKET_GAP_SEC))
    finally:
        # Reset socket cleanly in case KeyboardInterrupt left half-read frames before restoring
        bulb.close()
        time.sleep(MIN_PACKET_GAP_SEC)
        restored = restore_bulb_state(bulb, saved_dps, was_on=was_on)
    return restored


def dump_json(payload: dict[str, Any]) -> None:
    """Print JSON safely even if tinytuya includes raw bytes in error payloads."""
    print(json.dumps(payload, indent=2, default=str))


def cmd_probe(cfg: dict[str, Any]) -> int:
    ver, st, bulb, bulb_type = connect_and_init(cfg)
    try:
        dump_json(
            {
                "ok": True,
                "ip": cfg["ip"],
                "device_id": cfg["dev_id"],
                "version": ver,
                "inferred_bulb_type": bulb_type,
                "dps": st["dps"],
            }
        )
    finally:
        bulb.set_socketPersistent(False)
    return 0


def cmd_status(cfg: dict[str, Any]) -> int:
    ver, st, bulb, bulb_type = connect_and_init(cfg)
    try:
        dump_json(
            {
                "ok": True,
                "ip": cfg["ip"],
                "version": ver,
                "inferred_bulb_type": bulb_type,
                "status": st,
            }
        )
    finally:
        bulb.set_socketPersistent(False)
    return 0


def cmd_power(cfg: dict[str, Any], turn_on: bool) -> int:
    ver, _, bulb, bulb_type = connect_and_init(cfg)
    try:
        action = "on" if turn_on else "off"
        res = ensure_tuya_ok(bulb.turn_on() if turn_on else bulb.turn_off(), action)
        dump_json(
            {
                "ok": True,
                "action": action,
                "version": ver,
                "inferred_bulb_type": bulb_type,
                "response": res,
            }
        )
    finally:
        bulb.set_socketPersistent(False)
    return 0


def cmd_color(cfg: dict[str, Any], hue_deg: float, sat_pct: float, val_pct: float) -> int:
    ver, st, bulb, bulb_type = connect_and_init(cfg)
    try:
        if not is_bulb_on(st["dps"]):
            ensure_tuya_ok(bulb.turn_on(), "turn_on")
            time.sleep(MIN_PACKET_GAP_SEC)
        res = ensure_tuya_ok(
            bulb.set_hsv(hue_deg / 360.0, sat_pct / 100.0, val_pct / 100.0),
            "set_hsv",
        )
        dump_json(
            {
                "ok": True,
                "action": "color",
                "hsv": {"hue_deg": hue_deg, "sat_pct": sat_pct, "val_pct": val_pct},
                "version": ver,
                "inferred_bulb_type": bulb_type,
                "response": res,
            }
        )
    finally:
        bulb.set_socketPersistent(False)
    return 0


def cmd_alert(cfg: dict[str, Any], pattern_name: str) -> int:
    ver, st, bulb, bulb_type = connect_and_init(cfg)
    try:
        restored = run_alert_pattern(bulb, pattern_name, st["dps"])
        dump_json(
            {
                "ok": restored,
                "action": "alert",
                "pattern": pattern_name,
                "version": ver,
                "inferred_bulb_type": bulb_type,
                "restored": restored,
            }
        )
        return 0 if restored else 1
    finally:
        bulb.set_socketPersistent(False)


def bounded_float(min_val: float, max_val: float, name: str):
    """Return an argparse type validator for bounded float arguments."""

    def _parse(raw: str) -> float:
        try:
            val = float(raw)
        except ValueError as exc:
            raise argparse.ArgumentTypeError(f"{name} must be a number, got {raw!r}") from exc
        if not (min_val <= val <= max_val):
            raise argparse.ArgumentTypeError(
                f"{name} must be between {min_val} and {max_val}, got {val}"
            )
        return val

    return _parse


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Probe and manually test Wipro 2.5W Tuya smart bulb over LAN."
    )
    sub = parser.add_subparsers(dest="command", required=True)

    sub.add_parser("probe", help="Auto-detect Tuya version (3.3/3.4/3.5) and print DP map.")
    sub.add_parser("status", help="Print current bulb JSON status.")
    sub.add_parser("on", help="Turn bulb ON.")
    sub.add_parser("off", help="Turn bulb OFF.")

    color_p = sub.add_parser("color", help="Set HSV color (hue 0-360, sat 0-100, val 1-100).")
    color_p.add_argument("hue_deg", type=bounded_float(0.0, 360.0, "hue_deg"))
    color_p.add_argument("sat_pct", type=bounded_float(0.0, 100.0, "sat_pct"))
    color_p.add_argument("val_pct", type=bounded_float(1.0, 100.0, "val_pct"))

    alert_p = sub.add_parser("alert", help="Play notification blink pattern and restore prior state.")
    alert_p.add_argument("pattern", choices=sorted(ALERT_PATTERNS.keys()))
    return parser


def main(argv: list[str] | None = None) -> int:
    repo_root = Path(__file__).resolve().parent.parent
    load_dotenv(repo_root / ".env")

    parser = build_parser()
    args = parser.parse_args(argv)

    try:
        cfg = get_config()
        if args.command == "probe":
            return cmd_probe(cfg)
        if args.command == "status":
            return cmd_status(cfg)
        if args.command == "on":
            return cmd_power(cfg, turn_on=True)
        if args.command == "off":
            return cmd_power(cfg, turn_on=False)
        if args.command == "color":
            return cmd_color(cfg, args.hue_deg, args.sat_pct, args.val_pct)
        if args.command == "alert":
            return cmd_alert(cfg, args.pattern)
        parser.error(f"Unknown command: {args.command}")
    except (ValueError, RuntimeError) as exc:
        print(f"Error: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
