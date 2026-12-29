#!/usr/bin/env python3
"""Localhost-only HTTP bridge connecting portal_sim/index.html to the Wipro 2.5W Tuya bulb."""

from __future__ import annotations

import argparse
import hmac
import json
import math
import os
import re
import secrets
import sys
import threading
import time
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any

if __package__ == "tools":
    from . import test_bulb
else:
    _THIS_DIR = Path(__file__).resolve().parent
    if str(_THIS_DIR) not in sys.path:
        sys.path.insert(0, str(_THIS_DIR))
    import test_bulb

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_PORT = 8765
BIND_HOST = "127.0.0.1"
MIN_BULB_WRITE_GAP_SEC = 0.12
MAX_REQUEST_BYTES = 16384

_ALLOWED_ORIGIN_RE = re.compile(r"^http://(127\.0\.0\.1|localhost)(?::(\d{1,5}))?$")


def is_allowed_origin(origin: str | None) -> bool:
    """Return True if Origin is absent or http://127.0.0.1|localhost[:port] (rejects 'null')."""
    if origin is None:
        return True
    match = _ALLOWED_ORIGIN_RE.fullmatch(origin)
    if not match:
        return False
    port_str = match.group(2)
    if port_str is not None:
        port = int(port_str)
        if not (1 <= port <= 65535):
            return False
    return True


def _as_finite_float(value: Any, field: str, min_val: float, max_val: float) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError(f"{field} must be a number")
    num = float(value)
    if not math.isfinite(num) or not (min_val <= num <= max_val):
        raise ValueError(f"{field} must be between {min_val} and {max_val}")
    return num


class BulbController:
    """Thread-safe controller owning a single persistent Tuya BulbDevice TCP session."""

    def __init__(self, env_path: Path | None = None) -> None:
        self._env_path = env_path if env_path is not None else (REPO_ROOT / ".env")
        self._lock = threading.Lock()
        self._bulb: Any = None
        self._version: float | None = None
        self._bulb_type: str | None = None
        self._ip: str | None = None
        self._is_on: bool | None = None
        self._last_write_ts: float = 0.0
        self._last_error: str | None = None

    def _load_cfg(self) -> dict[str, Any]:
        test_bulb.load_dotenv(self._env_path)
        return test_bulb.get_config()

    def _ensure_connected_locked(self) -> Any:
        if self._bulb is not None:
            return self._bulb
        cfg = self._load_cfg()
        self._ip = cfg["ip"]
        ver, st, bulb, bulb_type = test_bulb.connect_and_init(cfg)
        self._bulb = bulb
        self._version = ver
        self._bulb_type = bulb_type
        dps = st.get("dps") if isinstance(st, dict) else None
        self._is_on = test_bulb.is_bulb_on(dps) if isinstance(dps, dict) else None
        self._last_error = None
        return bulb

    def _reset_session_locked(self) -> None:
        bulb = self._bulb
        self._bulb = None
        self._is_on = None
        if bulb is not None:
            try:
                bulb.set_socketPersistent(False)
            except Exception:
                pass
            try:
                bulb.close()
            except Exception:
                pass

    def _throttle_locked(self) -> None:
        now = time.monotonic()
        remaining = MIN_BULB_WRITE_GAP_SEC - (now - self._last_write_ts)
        if remaining > 0:
            time.sleep(remaining)
        self._last_write_ts = time.monotonic()

    def health_snapshot(self) -> dict[str, Any]:
        """Return safe diagnostics without exposing secrets such as BULB_LOCAL_KEY."""
        configured = False
        ip = self._ip
        try:
            cfg = self._load_cfg()
            configured = True
            ip = cfg["ip"]
        except ValueError:
            configured = False

        with self._lock:
            return {
                "ok": True,
                "service": "sim_bridge",
                "configured": configured,
                "connected": self._bulb is not None,
                "bulb_ip": ip,
                "version": self._version,
                "bulb_type": self._bulb_type,
                "last_error": self._last_error,
            }

    def apply_portal(self, payload: dict[str, Any]) -> dict[str, Any]:
        """Apply hsv, white, or power portal updates with >=120ms pacing."""
        mode = payload.get("mode") or payload.get("action")
        if mode in ("hsv", "set_hsv"):
            hue = _as_finite_float(
                payload.get("h", payload.get("hue", payload.get("hue_deg"))),
                "h",
                0.0,
                360.0,
            )
            sat = _as_finite_float(
                payload.get("s", payload.get("sat", payload.get("sat_pct", 100.0))),
                "s",
                0.0,
                100.0,
            )
            val = _as_finite_float(
                payload.get("v", payload.get("val", payload.get("val_pct", payload.get("brightness", 70.0)))),
                "v",
                0.0,
                100.0,
            )
            return self._send_hsv(hue, sat, val)

        if mode in ("white", "set_white"):
            brightness = _as_finite_float(
                payload.get("brightness", payload.get("v", payload.get("val_pct", 70.0))),
                "brightness",
                10.0,
                100.0,
            )
            temp = _as_finite_float(
                payload.get("temp", payload.get("colourtemp", 50.0)),
                "temp",
                0.0,
                100.0,
            )
            return self._send_white(brightness, temp)

        if mode == "power":
            raw_on = payload.get("on", payload.get("power"))
            if not isinstance(raw_on, bool):
                raise ValueError("power.on must be a boolean")
            return self._send_power(raw_on)

        raise ValueError("Unsupported /portal mode; expected hsv, white, or power")

    def _send_hsv(self, hue_deg: float, sat_pct: float, val_pct: float) -> dict[str, Any]:
        with self._lock:
            self._throttle_locked()
            try:
                bulb = self._ensure_connected_locked()
                if val_pct <= 0.0:
                    test_bulb.ensure_tuya_ok(bulb.turn_off(), "turn_off")
                    self._is_on = False
                    self._last_write_ts = time.monotonic()
                    return {"ok": True, "mode": "power", "on": False}

                if self._is_on is None:
                    st = test_bulb.ensure_tuya_ok(bulb.status(), "status")
                    dps = st.get("dps") if isinstance(st, dict) else None
                    self._is_on = test_bulb.is_bulb_on(dps) if isinstance(dps, dict) else False

                if not self._is_on:
                    test_bulb.ensure_tuya_ok(bulb.turn_on(), "turn_on")
                    self._is_on = True
                    time.sleep(test_bulb.MIN_PACKET_GAP_SEC)

                test_bulb.ensure_tuya_ok(
                    bulb.set_hsv(hue_deg / 360.0, sat_pct / 100.0, val_pct / 100.0),
                    "set_hsv",
                )
                self._is_on = True
                self._last_write_ts = time.monotonic()
                return {
                    "ok": True,
                    "mode": "hsv",
                    "h": hue_deg,
                    "s": sat_pct,
                    "v": val_pct,
                }
            except Exception as exc:
                self._last_error = str(exc)
                self._reset_session_locked()
                raise

    def _send_white(self, brightness_pct: float, temp_pct: float) -> dict[str, Any]:
        with self._lock:
            self._throttle_locked()
            try:
                bulb = self._ensure_connected_locked()
                test_bulb.ensure_tuya_ok(
                    bulb.set_white_percentage(
                        brightness=int(round(brightness_pct)),
                        colourtemp=int(round(temp_pct)),
                    ),
                    "set_white_percentage",
                )
                self._is_on = True
                self._last_write_ts = time.monotonic()
                return {
                    "ok": True,
                    "mode": "white",
                    "brightness": int(round(brightness_pct)),
                    "temp": int(round(temp_pct)),
                }
            except Exception as exc:
                self._last_error = str(exc)
                self._reset_session_locked()
                raise

    def _send_power(self, turn_on: bool) -> dict[str, Any]:
        with self._lock:
            self._throttle_locked()
            try:
                bulb = self._ensure_connected_locked()
                action = "turn_on" if turn_on else "turn_off"
                test_bulb.ensure_tuya_ok(
                    bulb.turn_on() if turn_on else bulb.turn_off(),
                    action,
                )
                self._is_on = turn_on
                self._last_write_ts = time.monotonic()
                return {"ok": True, "mode": "power", "on": turn_on}
            except Exception as exc:
                self._last_error = str(exc)
                self._reset_session_locked()
                raise

    def trigger_alert(self, pattern_name: str) -> dict[str, Any]:
        """Run a named notification pattern and restore prior bulb state."""
        if pattern_name not in test_bulb.ALERT_PATTERNS:
            raise ValueError(
                f"Unknown alert pattern {pattern_name!r}; expected one of {sorted(test_bulb.ALERT_PATTERNS)}"
            )

        with self._lock:
            self._throttle_locked()
            try:
                bulb = self._ensure_connected_locked()
                st = test_bulb.ensure_tuya_ok(bulb.status(), "status")
                dps = st.get("dps") if isinstance(st, dict) else None
                if not isinstance(dps, dict):
                    raise RuntimeError("Bulb status() did not include a dps dictionary")
                restored = test_bulb.run_alert_pattern(bulb, pattern_name, dps)
                self._is_on = test_bulb.is_bulb_on(dps)
                self._last_write_ts = time.monotonic()
                return {
                    "ok": restored,
                    "pattern": pattern_name,
                    "restored": restored,
                }
            except Exception as exc:
                self._last_error = str(exc)
                self._reset_session_locked()
                raise

    def close(self) -> None:
        """Close any active persistent Tuya socket cleanly."""
        with self._lock:
            self._reset_session_locked()


class SimBridgeHTTPServer(ThreadingHTTPServer):
    """ThreadingHTTPServer carrying bridge token, UI HTML path, and shared BulbController."""

    daemon_threads = True
    allow_reuse_address = True

    def __init__(
        self,
        server_address: tuple[str, int],
        bridge_token: str,
        controller: BulbController,
        ui_path: Path,
    ) -> None:
        self.bridge_token = bridge_token
        self.controller = controller
        self.ui_path = ui_path
        super().__init__(server_address, SimBridgeHandler)


class SimBridgeHandler(BaseHTTPRequestHandler):
    """HTTP request handler enforcing localhost CORS, X-Bridge-Token auth, and JSON validation."""

    server: SimBridgeHTTPServer

    def log_message(self, format: str, *args: Any) -> None:
        # Never log headers or secret tokens; emit only concise request status lines.
        sys.stderr.write(f"[sim_bridge] {self.address_string()} - {format % args}\n")

    def _apply_cors_if_allowed(self) -> bool:
        origin = self.headers.get("Origin")
        if not is_allowed_origin(origin):
            self._send_json(
                HTTPStatus.FORBIDDEN,
                {"ok": False, "error": "forbidden_origin"},
                include_cors=False,
            )
            return False
        return True

    def _write_cors_headers(self) -> None:
        origin = self.headers.get("Origin")
        if origin is not None and is_allowed_origin(origin):
            self.send_header("Access-Control-Allow-Origin", origin)
            self.send_header("Vary", "Origin")
            self.send_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS")
            self.send_header(
                "Access-Control-Allow-Headers",
                "Content-Type, X-Bridge-Token, X-Auth-Token",
            )

    def _send_json(
        self,
        status: HTTPStatus,
        payload: dict[str, Any],
        include_cors: bool = True,
    ) -> None:
        body = json.dumps(payload).encode("utf-8")
        self.send_response(int(status))
        if include_cors:
            self._write_cors_headers()
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def _check_auth(self) -> bool:
        supplied = self.headers.get("X-Bridge-Token")
        expected = self.server.bridge_token
        if not supplied or not expected:
            self._send_json(HTTPStatus.UNAUTHORIZED, {"ok": False, "error": "unauthorized"})
            return False
        if not hmac.compare_digest(supplied.encode("utf-8"), expected.encode("utf-8")):
            self._send_json(HTTPStatus.UNAUTHORIZED, {"ok": False, "error": "unauthorized"})
            return False
        return True

    def _read_json_body(self) -> dict[str, Any]:
        raw_len = self.headers.get("Content-Length")
        if raw_len is None:
            raise ValueError("Missing Content-Length header")
        try:
            length = int(raw_len)
        except ValueError as exc:
            raise ValueError("Invalid Content-Length header") from exc
        if length <= 0 or length > MAX_REQUEST_BYTES:
            raise ValueError(f"Request body size must be 1..{MAX_REQUEST_BYTES} bytes")
        raw = self.rfile.read(length)
        try:
            parsed = json.loads(raw.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError) as exc:
            raise ValueError("Invalid JSON request body") from exc
        if not isinstance(parsed, dict):
            raise ValueError("JSON body must be an object")
        return parsed

    def do_OPTIONS(self) -> None:
        if not self._apply_cors_if_allowed():
            return
        self.send_response(int(HTTPStatus.NO_CONTENT))
        self._write_cors_headers()
        self.send_header("Access-Control-Max-Age", "600")
        self.end_headers()

    def do_GET(self) -> None:
        if not self._apply_cors_if_allowed():
            return

        path = self.path.split("?", 1)[0]
        if path in ("/", "/index.html"):
            if not self.server.ui_path.is_file():
                self._send_json(HTTPStatus.NOT_FOUND, {"ok": False, "error": "portal_ui_missing"})
                return
            html = self.server.ui_path.read_bytes()
            self.send_response(int(HTTPStatus.OK))
            self._write_cors_headers()
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(html)))
            self.end_headers()
            self.wfile.write(html)
            return

        if path == "/health":
            self._send_json(HTTPStatus.OK, self.server.controller.health_snapshot())
            return

        self._send_json(HTTPStatus.NOT_FOUND, {"ok": False, "error": "not_found"})

    def do_POST(self) -> None:
        if not self._apply_cors_if_allowed():
            return
        if not self._check_auth():
            return

        path = self.path.split("?", 1)[0]
        try:
            payload = self._read_json_body()
        except ValueError as exc:
            self._send_json(HTTPStatus.BAD_REQUEST, {"ok": False, "error": str(exc)})
            return

        try:
            if path == "/portal":
                result = self.server.controller.apply_portal(payload)
                self._send_json(HTTPStatus.OK, result)
                return

            if path == "/alert":
                pattern = payload.get("pattern") or payload.get("type")
                if not isinstance(pattern, str):
                    raise ValueError("Missing alert 'pattern'")
                result = self.server.controller.trigger_alert(pattern.strip().lower())
                status = HTTPStatus.OK if result.get("ok") else HTTPStatus.BAD_GATEWAY
                self._send_json(status, result)
                return

            self._send_json(HTTPStatus.NOT_FOUND, {"ok": False, "error": "not_found"})
        except ValueError as exc:
            self._send_json(HTTPStatus.BAD_REQUEST, {"ok": False, "error": str(exc)})
        except RuntimeError as exc:
            self._send_json(HTTPStatus.BAD_GATEWAY, {"ok": False, "error": str(exc)})
        except Exception as exc:
            self._send_json(HTTPStatus.INTERNAL_SERVER_ERROR, {"ok": False, "error": str(exc)})


def resolve_bridge_token(env_path: Path | None = None) -> tuple[str, bool]:
    """Load BRIDGE_TOKEN from env/.env or generate a fresh 24-byte URL-safe secret."""
    test_bulb.load_dotenv(env_path if env_path is not None else (REPO_ROOT / ".env"))
    existing = os.environ.get("BRIDGE_TOKEN", "").strip()
    if existing:
        return existing, False
    return secrets.token_urlsafe(24), True


def create_server(
    port: int = DEFAULT_PORT,
    bridge_token: str | None = None,
    controller: BulbController | None = None,
    ui_path: Path | None = None,
    env_path: Path | None = None,
) -> tuple[SimBridgeHTTPServer, bool]:
    """Construct a localhost-only SimBridgeHTTPServer instance."""
    if bridge_token:
        token, generated = bridge_token, False
    else:
        token, generated = resolve_bridge_token(env_path=env_path)

    ctrl = controller if controller is not None else BulbController(env_path=env_path)
    portal_html = ui_path if ui_path is not None else (REPO_ROOT / "portal_sim" / "index.html")
    server = SimBridgeHTTPServer((BIND_HOST, port), token, ctrl, portal_html)
    return server, generated


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Localhost HTTP bridge for Wipro 2.5W Desk Portal Simulator."
    )
    parser.add_argument(
        "--port",
        type=int,
        default=DEFAULT_PORT,
        help=f"Port on {BIND_HOST} (default: {DEFAULT_PORT})",
    )
    args = parser.parse_args(argv)
    if not (1 <= args.port <= 65535):
        parser.error("--port must be between 1 and 65535")
    return args


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    server, generated = create_server(port=args.port)
    actual_port = server.server_address[1]
    print(f"Sim Bridge listening on http://{BIND_HOST}:{actual_port}")
    print(f"Portal Simulator URL: http://{BIND_HOST}:{actual_port}/")
    if generated:
        print(f"X-Bridge-Token (generated once): {server.bridge_token}")
    else:
        print("X-Bridge-Token loaded from BRIDGE_TOKEN environment/.env")

    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nShutting down Sim Bridge...")
    finally:
        server.controller.close()
        server.server_close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
