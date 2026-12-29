#!/usr/bin/env python3
"""Extract Smart Life / Tuya device_id and local_key via QR login and update .env."""

from __future__ import annotations

import argparse
import ipaddress
import os
import re
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Any

import qrcode
import requests
from tuya_sharing import LoginControl, Manager, SharingTokenListener
from tuya_sharing.exceptions import ApiRequestException

TUYA_CLIENT_ID = "HA_3y9q4ak7g4ephrvke"
TUYA_SCHEMA = "haauthorize"
DEFAULT_BULB_IP = "192.168.4.3"
POLL_INTERVAL_SEC = 2.0
MAX_CONSECUTIVE_NET_ERRORS = 5
MAX_USER_CODE_LEN = 64

_CONTROL_OR_LINE_SEP_RE = re.compile(r"[\x00-\x1f\x7f\x85\u2028\u2029]")


class _NoopTokenListener(SharingTokenListener):
    """Minimal token listener required by tuya_sharing.Manager."""

    def update_token(self, token_info: dict[str, Any]) -> None:
        return None


def mask_secret(value: str) -> str:
    """Return masked secret showing at most the last 4 characters."""
    if not value:
        return "<empty>"
    if len(value) <= 4:
        return "****"
    return f"****{value[-4:]}"


def validate_user_code(raw: str) -> str:
    """Validate and return Smart Life User Code (alphanumeric / - / _, <= 64 chars)."""
    code = raw.strip()
    if not code or len(code) > MAX_USER_CODE_LEN or not re.fullmatch(r"[A-Za-z0-9_-]+", code):
        raise ValueError(
            "Invalid Smart Life User Code. Copy it from Smart Life -> Me -> Settings -> Account and Security."
        )
    return code


def validate_ipv4(raw: str) -> str:
    """Validate and normalize an IPv4 address string."""
    cleaned = raw.strip()
    try:
        return str(ipaddress.IPv4Address(cleaned))
    except ValueError as exc:
        raise ValueError(f"Invalid IPv4 address: {raw!r}") from exc


def _argparse_ipv4(raw: str) -> str:
    try:
        return validate_ipv4(raw)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(str(exc)) from exc


def sanitize_env_value(value: str) -> str:
    """Strip ASCII control chars and Unicode line separators to prevent .env injection."""
    return _CONTROL_OR_LINE_SEP_RE.sub("", value).strip()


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


def bounded_int(min_val: int, max_val: int, name: str):
    """Return an argparse validator for bounded integer options."""

    def _parse(raw: str) -> int:
        try:
            val = int(raw)
        except ValueError as exc:
            raise argparse.ArgumentTypeError(f"{name} must be an integer, got {raw!r}") from exc
        if not (min_val <= val <= max_val):
            raise argparse.ArgumentTypeError(
                f"{name} must be between {min_val} and {max_val}, got {val}"
            )
        return val

    return _parse


def fetch_qr_token(login_control: LoginControl, user_code: str) -> str:
    """Request a Smart Life QR login token from Tuya sharing endpoint."""
    try:
        resp = login_control.qr_code(TUYA_CLIENT_ID, TUYA_SCHEMA, user_code)
    except (requests.RequestException, ValueError, KeyError, TypeError) as exc:
        raise RuntimeError(f"Network/API error requesting Smart Life QR token: {exc}") from exc

    if not isinstance(resp, dict) or not resp.get("success"):
        code = resp.get("code", "unknown") if isinstance(resp, dict) else "unknown"
        msg = resp.get("msg", "Failed to create QR login token") if isinstance(resp, dict) else repr(resp)
        raise RuntimeError(f"Tuya QR request failed (code={code}): {msg}")

    result = resp.get("result")
    qr_token = result.get("qrcode") if isinstance(result, dict) else None
    if not isinstance(qr_token, str) or not qr_token.strip():
        raise RuntimeError("Tuya QR response missing valid string 'qrcode' token.")
    return qr_token.strip()


def render_qr(
    qr_token: str,
    light_bg: bool,
    qr_png_path: Path | None = None,
    open_qr: bool = False,
) -> str:
    """Build Tuya QR URI, print ASCII QR, and optionally write/open a 0600 PNG."""
    qr_uri = f"tuyaSmart--qrLogin?token={qr_token}"
    qr = qrcode.QRCode(
        border=4,
        box_size=12,
        error_correction=qrcode.constants.ERROR_CORRECT_Q,
    )
    qr.add_data(qr_uri)
    qr.make(fit=True)
    print("\nScan this QR code in Smart Life (Home -> top-right '+' / Scan icon -> Confirm Login):\n", flush=True)
    if not light_bg and sys.stdout.isatty():
        qr.print_ascii(tty=True)
    else:
        qr.print_ascii(invert=not light_bg)
    print("", flush=True)

    if qr_png_path is not None:
        if qr_png_path.is_symlink():
            raise RuntimeError(f"Refusing to overwrite symlinked QR PNG path: {qr_png_path}")
        qr_png_path.parent.mkdir(parents=True, exist_ok=True)
        img = qr.make_image(fill_color="black", back_color="white")
        fd, tmp_name = tempfile.mkstemp(prefix=".qr.tmp.", suffix=".png", dir=str(qr_png_path.parent))
        tmp_path = Path(tmp_name)
        fd_owned = False
        try:
            with os.fdopen(fd, "wb") as fh:
                fd_owned = True
                os.fchmod(fh.fileno(), 0o600)
                img.save(fh, format="PNG")
            os.replace(tmp_path, qr_png_path)
        except Exception:
            if not fd_owned:
                try:
                    os.close(fd)
                except OSError:
                    pass
            tmp_path.unlink(missing_ok=True)
            raise
        print(f"Saved temporary QR image: {qr_png_path}", flush=True)
        if open_qr:
            subprocess.run(["open", str(qr_png_path)], check=False)
            print("Opened QR image in default viewer.", flush=True)
    return qr_uri


def poll_login(
    login_control: LoginControl,
    qr_token: str,
    user_code: str,
    timeout_sec: int,
) -> dict[str, Any]:
    """Poll login_result until user confirms on phone or timeout expires."""
    print(f"Waiting up to {timeout_sec}s for phone confirmation", end="", flush=True)
    deadline = time.monotonic() + timeout_sec
    consecutive_errors = 0
    last_status = "pending"

    while time.monotonic() < deadline:
        try:
            ret, info = login_control.login_result(qr_token, TUYA_CLIENT_ID, user_code)
            consecutive_errors = 0
        except (requests.RequestException, ValueError) as exc:
            consecutive_errors += 1
            last_status = str(exc)
            if consecutive_errors >= MAX_CONSECUTIVE_NET_ERRORS:
                print("")
                raise RuntimeError(f"Repeated network errors polling QR login: {exc}") from exc
            print("!", end="", flush=True)
        else:
            if ret and isinstance(info, dict):
                print(" authorized!")
                return info
            if isinstance(info, dict):
                code = info.get("code")
                msg = info.get("msg")
                if code or msg:
                    last_status = f"code={code}, msg={msg}"
            print(".", end="", flush=True)

        remaining = deadline - time.monotonic()
        if remaining <= 0:
            break
        time.sleep(min(POLL_INTERVAL_SEC, remaining))

    print("")
    raise RuntimeError(f"Timed out waiting for QR confirmation in Smart Life app ({last_status}).")


def fetch_devices(user_code: str, login_info: dict[str, Any]) -> list[Any]:
    """Authenticate Manager and return list of CustomerDevice objects."""
    required = ("t", "uid", "expire_time", "access_token", "refresh_token", "terminal_id", "endpoint")
    missing = [k for k in required if k not in login_info or login_info[k] in (None, "")]
    if missing:
        raise RuntimeError(f"Tuya login response missing required fields: {', '.join(missing)}")

    token_info = {
        "t": login_info["t"],
        "uid": login_info["uid"],
        "expire_time": login_info["expire_time"],
        "access_token": login_info["access_token"],
        "refresh_token": login_info["refresh_token"],
    }
    manager = Manager(
        TUYA_CLIENT_ID,
        user_code,
        str(login_info["terminal_id"]),
        str(login_info["endpoint"]),
        token_response=token_info,
        listener=_NoopTokenListener(),
    )
    try:
        manager.update_device_cache()
    except (requests.RequestException, ApiRequestException, ValueError, AttributeError, TypeError, KeyError) as exc:
        raise RuntimeError(f"Failed to fetch devices from Smart Life cloud: {exc}") from exc
    return list(manager.device_map.values())


def print_devices(devices: list[Any], show_keys: bool) -> None:
    """Display discovered Smart Life devices with masked or visible local_key."""
    print(f"\nFound {len(devices)} device(s):")
    for idx, dev in enumerate(devices, start=1):
        name = getattr(dev, "name", "") or "Unnamed"
        category = getattr(dev, "category", "") or "?"
        dev_id = getattr(dev, "id", "") or "?"
        online = getattr(dev, "online", None)
        raw_key = str(getattr(dev, "local_key", "") or "")
        shown_key = raw_key if show_keys else mask_secret(raw_key)
        print(
            f"  [{idx}] {name} | category={category} | id={dev_id} | "
            f"online={online} | local_key={shown_key}"
        )


def choose_device(devices: list[Any], auto_select: bool = False) -> Any:
    """Select target bulb automatically if 1 device or auto_select, else prompt user."""
    if len(devices) == 1:
        return devices[0]
    default_idx = 1
    for idx, dev in enumerate(devices, start=1):
        if getattr(dev, "category", "") == "dj":
            default_idx = idx
            break
    if auto_select:
        chosen = devices[default_idx - 1]
        print(
            f"\nAuto-selected device [{default_idx}]: {getattr(chosen, 'name', '') or getattr(chosen, 'id', '?')}",
            flush=True,
        )
        return chosen
    while True:
        raw = input(f"\nSelect device number to save to .env [default {default_idx}]: ").strip()
        if not raw:
            return devices[default_idx - 1]
        if raw.isdigit():
            choice = int(raw)
            if 1 <= choice <= len(devices):
                return devices[choice - 1]
        print(f"Enter a number between 1 and {len(devices)}.")


def _extract_existing_env_ip(lines: list[str]) -> str | None:
    """Return validated existing BULB_IP value from .env lines if set and valid."""
    for raw_line in lines:
        stripped = raw_line.strip()
        if not stripped or stripped.startswith("#") or "=" not in stripped:
            continue
        if stripped.startswith("export "):
            stripped = stripped[len("export "):].strip()
        key, raw_val = stripped.split("=", 1)
        if key.strip() == "BULB_IP":
            cleaned = _strip_unquoted_comment(raw_val.strip())
            if len(cleaned) >= 2 and cleaned[0] == cleaned[-1] and cleaned[0] in ('"', "'"):
                cleaned = cleaned[1:-1]
            try:
                return validate_ipv4(cleaned)
            except ValueError:
                return None
    return None


def update_env_file(
    env_path: Path,
    dev_id: str,
    local_key: str,
    explicit_ip: str | None = None,
    example_path: Path | None = None,
) -> str:
    """Update .env safely (no symlinks, sanitized values, atomic 0600 permissions)."""
    if env_path.is_symlink() or (example_path is not None and example_path.is_symlink()):
        raise RuntimeError("Refusing to read or overwrite symlinked .env/.env.example path.")

    if env_path.is_file():
        seed_lines = env_path.read_text(encoding="utf-8-sig").splitlines()
    elif example_path is not None and example_path.is_file():
        seed_lines = example_path.read_text(encoding="utf-8-sig").splitlines()
    else:
        seed_lines = []

    target_ip = validate_ipv4(explicit_ip) if explicit_ip is not None else (
        _extract_existing_env_ip(seed_lines) or DEFAULT_BULB_IP
    )
    clean_id = sanitize_env_value(dev_id)
    clean_key = sanitize_env_value(local_key)
    if not clean_id or not clean_key:
        raise ValueError("Selected device id or local_key is empty after sanitization.")

    updates = {
        "BULB_IP": target_ip,
        "BULB_ID": clean_id,
        "BULB_LOCAL_KEY": clean_key,
    }

    seen: set[str] = set()
    out_lines: list[str] = []
    for raw_line in seed_lines:
        stripped = raw_line.strip()
        if stripped and not stripped.startswith("#") and "=" in stripped:
            check_line = stripped[len("export "):].strip() if stripped.startswith("export ") else stripped
            key = check_line.split("=", 1)[0].strip()
            if key in updates:
                out_lines.append(f"{key}={updates[key]}")
                seen.add(key)
                continue
        out_lines.append(raw_line)

    for key, val in updates.items():
        if key not in seen:
            out_lines.append(f"{key}={val}")

    content = "\n".join(out_lines) + "\n"
    fd, tmp_name = tempfile.mkstemp(prefix=".env.tmp.", dir=str(env_path.parent))
    tmp_path = Path(tmp_name)
    fd_owned_by_file = False
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as fh:
            fd_owned_by_file = True
            os.fchmod(fh.fileno(), 0o600)
            fh.write(content)
        os.replace(tmp_path, env_path)
    except Exception:
        if not fd_owned_by_file:
            try:
                os.close(fd)
            except OSError:
                pass
        tmp_path.unlink(missing_ok=True)
        raise
    return target_ip


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Extract Smart Life bulb device_id and local_key via QR login."
    )
    parser.add_argument(
        "--user-code",
        help="Smart Life User Code (Me -> Settings -> Account and Security).",
    )
    parser.add_argument(
        "--ip",
        type=_argparse_ipv4,
        default=None,
        help=f"Override BULB_IP written to .env (defaults to existing .env BULB_IP or {DEFAULT_BULB_IP}).",
    )
    parser.add_argument(
        "--light-bg",
        action="store_true",
        help="Disable ANSI/inverted QR rendering for non-ANSI light-background terminals.",
    )
    parser.add_argument(
        "--qr-png",
        type=Path,
        default=None,
        help="Write temporary 0600 QR PNG to path and delete it once polling finishes.",
    )
    parser.add_argument(
        "--open-qr",
        action="store_true",
        help="Open --qr-png image automatically on macOS (requires --qr-png).",
    )
    parser.add_argument(
        "--auto-select",
        action="store_true",
        help="Automatically select first light/bulb device ('dj') without prompting.",
    )
    parser.add_argument(
        "--timeout",
        type=bounded_int(10, 600, "timeout"),
        default=180,
        help="Seconds to wait for QR scan confirmation (10-600, default 180).",
    )
    parser.add_argument(
        "--no-write-env",
        action="store_true",
        help="Do not write selected device credentials into .env.",
    )
    parser.add_argument(
        "--show-keys",
        action="store_true",
        help="Print full local_key values to stdout (masked by default).",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    if args.open_qr and args.qr_png is None:
        parser.error("--open-qr requires --qr-png")
    repo_root = Path(__file__).resolve().parent.parent

    try:
        raw_code = args.user_code if args.user_code is not None else input("Smart Life User Code: ")
        user_code = validate_user_code(raw_code)

        login_control = LoginControl()
        qr_token = fetch_qr_token(login_control, user_code)
        try:
            render_qr(
                qr_token,
                light_bg=args.light_bg,
                qr_png_path=args.qr_png,
                open_qr=args.open_qr,
            )
            login_info = poll_login(login_control, qr_token, user_code, args.timeout)
        finally:
            if args.qr_png is not None:
                args.qr_png.unlink(missing_ok=True)
        devices = fetch_devices(user_code, login_info)
        if not devices:
            print("No devices found in Smart Life account.", file=sys.stderr)
            return 1

        print_devices(devices, show_keys=args.show_keys)

        if not args.no_write_env:
            selected = choose_device(devices, auto_select=args.auto_select)
            dev_id = str(getattr(selected, "id", "") or "")
            local_key = str(getattr(selected, "local_key", "") or "")
            if not dev_id or not local_key:
                raise RuntimeError("Selected device is missing 'id' or 'local_key'.")
            env_path = repo_root / ".env"
            saved_ip = update_env_file(
                env_path,
                dev_id=dev_id,
                local_key=local_key,
                explicit_ip=args.ip,
                example_path=repo_root / ".env.example",
            )
            print(
                f"\nSaved BULB_ID={dev_id}, BULB_IP={saved_ip}, and BULB_LOCAL_KEY "
                f"to {env_path} (mode 0600)."
            )
            print(
                "Next: uv run --python 3.12 --with tinytuya==1.21.1 --no-build "
                "tools/test_bulb.py probe"
            )
    except (KeyboardInterrupt, EOFError):
        print("\nCancelled.", file=sys.stderr)
        return 130
    except (ValueError, RuntimeError) as exc:
        print(f"Error: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
