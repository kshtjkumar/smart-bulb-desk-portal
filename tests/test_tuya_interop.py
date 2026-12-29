#!/usr/bin/env python3
"""Cross-language interoperability and E2E tests for C++ TuyaProtocol <-> tinytuya==1.21.1."""

from __future__ import annotations

import hmac
import json
import os
import platform
import queue
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from hashlib import sha256
from pathlib import Path
from typing import Any

import tinytuya
from tinytuya.core import (
    command_types as CT,
    crypto_helper as CH,
    header as H,
    message_helper as MH,
)

REPO_ROOT = Path(__file__).resolve().parent.parent
TUYA_PROTOCOL_CPP = REPO_ROOT / "esp_notifier" / "src" / "tuya_protocol.cpp"
ESP_NOTIFIER_INC = REPO_ROOT / "esp_notifier" / "include"

HOST_DRIVER_CPP = r"""
#include "tuya_protocol.h"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

std::string toHex(const uint8_t* data, size_t len) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(len * 2);
  for (size_t i = 0; i < len; ++i) {
    out.push_back(kHex[(data[i] >> 4) & 0x0Fu]);
    out.push_back(kHex[data[i] & 0x0Fu]);
  }
  return out;
}

std::string toHexVec(const std::vector<uint8_t>& v) {
  return toHex(v.data(), v.size());
}

std::string strToHex(const std::string& s) {
  return toHex(reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

bool fromHex(const std::string& hex, std::vector<uint8_t>& out) {
  if ((hex.size() % 2) != 0) {
    return false;
  }
  out.clear();
  out.reserve(hex.size() / 2);
  auto nibble = [](char c, uint8_t& v) -> bool {
    if (c >= '0' && c <= '9') {
      v = static_cast<uint8_t>(c - '0');
      return true;
    }
    if (c >= 'a' && c <= 'f') {
      v = static_cast<uint8_t>(10 + (c - 'a'));
      return true;
    }
    if (c >= 'A' && c <= 'F') {
      v = static_cast<uint8_t>(10 + (c - 'A'));
      return true;
    }
    return false;
  };
  for (size_t i = 0; i < hex.size(); i += 2) {
    uint8_t hi = 0;
    uint8_t lo = 0;
    if (!nibble(hex[i], hi) || !nibble(hex[i + 1], lo)) {
      return false;
    }
    out.push_back(static_cast<uint8_t>((hi << 4) | lo));
  }
  return true;
}

}  // namespace

int main() {
  tuya::TuyaSession session;
  std::string line;
  while (std::getline(std::cin, line)) {
    if (line.empty()) {
      continue;
    }
    std::istringstream iss(line);
    std::string op;
    iss >> op;

    if (op == "QUIT") {
      std::cout << "OK\n" << std::flush;
      return 0;
    }

    if (op == "INIT") {
      std::string verStr;
      std::string keyHex;
      if (!(iss >> verStr >> keyHex)) {
        std::cout << "ERR bad_args\n" << std::flush;
        continue;
      }
      std::vector<uint8_t> keyBytes;
      if (!fromHex(keyHex, keyBytes) || keyBytes.size() != 16) {
        std::cout << "ERR bad_key\n" << std::flush;
        continue;
      }
      tuya::ProtocolVersion ver = tuya::parseProtocolVersion(verStr.c_str());
      if (ver == tuya::ProtocolVersion::Auto) {
        std::cout << "ERR bad_ver\n" << std::flush;
        continue;
      }
      session.init(ver, keyBytes.data());
      std::cout << "OK\n" << std::flush;
      continue;
    }

    if (op == "SET_DEVICE22") {
      int flag = 0;
      iss >> flag;
      session.setDevice22(flag != 0);
      std::cout << "OK\n" << std::flush;
      continue;
    }

    if (op == "BUILD_STATUS") {
      std::string devId;
      uint64_t ts = 0;
      if (!(iss >> devId >> ts)) {
        std::cout << "ERR bad_args\n" << std::flush;
        continue;
      }
      uint32_t cmd = 0;
      std::string json = session.buildStatusPayloadJson(devId, ts, cmd);
      std::cout << "OK " << cmd << " " << strToHex(json) << "\n" << std::flush;
      continue;
    }

    if (op == "BUILD_CONTROL") {
      std::string devId;
      uint64_t ts = 0;
      std::string dpsHex;
      if (!(iss >> devId >> ts >> dpsHex)) {
        std::cout << "ERR bad_args\n" << std::flush;
        continue;
      }
      std::vector<uint8_t> dpsBytes;
      if (!fromHex(dpsHex, dpsBytes)) {
        std::cout << "ERR bad_hex\n" << std::flush;
        continue;
      }
      std::string dpsStr(dpsBytes.begin(), dpsBytes.end());
      uint32_t cmd = 0;
      std::string json = session.buildControlPayloadJson(devId, ts, dpsStr, cmd);
      std::cout << "OK " << cmd << " " << strToHex(json) << "\n" << std::flush;
      continue;
    }

    if (op == "HANDSHAKE_STEP1") {
      std::vector<uint8_t> frame;
      if (!session.buildHandshakeStep1(frame)) {
        std::cout << "ERR step1_failed\n" << std::flush;
        continue;
      }
      std::cout << "OK " << toHexVec(frame) << " "
                << toHex(session.localNonce(), 16) << "\n"
                << std::flush;
      continue;
    }

    if (op == "HANDSHAKE_STEP2") {
      std::string respHex;
      if (!(iss >> respHex)) {
        std::cout << "ERR bad_args\n" << std::flush;
        continue;
      }
      std::vector<uint8_t> respBytes;
      if (!fromHex(respHex, respBytes)) {
        std::cout << "ERR bad_hex\n" << std::flush;
        continue;
      }
      tuya::ParseResult pr = session.unpackNextFrame(respBytes.data(), respBytes.size());
      if (pr.status != tuya::ParseResult::Status::Ok) {
        std::cout << "ERR unpack_status_" << static_cast<int>(pr.status) << "\n" << std::flush;
        continue;
      }
      std::vector<uint8_t> step3Frame;
      if (!session.handleHandshakeStep2(pr.message, step3Frame)) {
        std::cout << "ERR step2_failed\n" << std::flush;
        continue;
      }
      std::cout << "OK " << toHexVec(step3Frame) << " "
                << toHex(session.sessionKey(), 16) << " "
                << toHex(session.remoteNonce(), 16) << "\n"
                << std::flush;
      continue;
    }

    if (op == "IS_READY") {
      std::cout << "OK " << (session.isSessionReady() ? 1 : 0) << "\n" << std::flush;
      continue;
    }

    if (op == "PACK") {
      uint32_t cmd = 0;
      std::string payloadHex;
      if (!(iss >> cmd >> payloadHex)) {
        std::cout << "ERR bad_args\n" << std::flush;
        continue;
      }
      std::vector<uint8_t> payload;
      if (payloadHex != "-") {
        if (!fromHex(payloadHex, payload)) {
          std::cout << "ERR bad_hex\n" << std::flush;
          continue;
        }
      }
      std::vector<uint8_t> frame;
      if (!session.encodeCommand(cmd, payload.data(), payload.size(), frame)) {
        std::cout << "ERR encode_failed\n" << std::flush;
        continue;
      }
      std::cout << "OK " << toHexVec(frame) << "\n" << std::flush;
      continue;
    }

    if (op == "UNPACK") {
      std::string frameHex;
      if (!(iss >> frameHex)) {
        std::cout << "ERR bad_args\n" << std::flush;
        continue;
      }
      std::vector<uint8_t> frameBytes;
      if (!fromHex(frameHex, frameBytes)) {
        std::cout << "ERR bad_hex\n" << std::flush;
        continue;
      }
      tuya::ParseResult pr = session.unpackNextFrame(frameBytes.data(), frameBytes.size());
      const char* statusStr = "INVALID";
      if (pr.status == tuya::ParseResult::Status::NeedMore) {
        statusStr = "NEEDMORE";
      } else if (pr.status == tuya::ParseResult::Status::Ok) {
        statusStr = "OK";
      }
      std::string jsonOut;
      bool dev22 = false;
      bool jsonOk = false;
      if (pr.status == tuya::ParseResult::Status::Ok) {
        jsonOk = session.decodeJsonPayload(pr.message, jsonOut, &dev22);
      }
      std::cout << "OK " << statusStr << " " << pr.consumedBytes << " "
                << pr.message.seqno << " " << pr.message.cmd << " "
                << pr.message.retcode << " " << (pr.message.crcGood ? 1 : 0) << " "
                << (pr.message.payload.empty() ? "-" : toHexVec(pr.message.payload)) << " "
                << (jsonOk ? 1 : 0) << " "
                << (jsonOut.empty() ? "-" : strToHex(jsonOut)) << " "
                << (dev22 ? 1 : 0) << "\n"
                << std::flush;
      continue;
    }

    if (op == "HSV") {
      double h = 0.0, s = 0.0, v = 0.0;
      if (!(iss >> h >> s >> v)) {
        std::cout << "ERR bad_args\n" << std::flush;
        continue;
      }
      std::cout << "OK " << tuya::hsvToHexV2(h, s, v) << " "
                << tuya::hsvToHexV1(h, s, v) << "\n"
                << std::flush;
      continue;
    }

    if (op == "PARSE_HSV2" || op == "PARSE_HSV1") {
      std::string hex;
      if (!(iss >> hex)) {
        std::cout << "ERR bad_args\n" << std::flush;
        continue;
      }
      int h = -1, s = -1, v = -1;
      const bool ok = (op == "PARSE_HSV2")
                          ? tuya::parseHsvHexV2(hex.c_str(), h, s, v)
                          : tuya::parseHsvHexV1(hex.c_str(), h, s, v);
      std::cout << "OK " << (ok ? 1 : 0) << " " << h << " " << s << " " << v << "\n"
                << std::flush;
      continue;
    }

    if (op == "PARSE_SLICE") {
      std::string s;
      size_t start = 0;
      size_t count = 0;
      if (!(iss >> s >> start >> count)) {
        std::cout << "ERR bad_args\n" << std::flush;
        continue;
      }
      if (s == "-") {
        s.clear();
      }
      uint32_t val = 0;
      const bool ok = tuya::parseFixedHexSlice(s.c_str(), start, count, val);
      std::cout << "OK " << (ok ? 1 : 0) << " " << val << "\n" << std::flush;
      continue;
    }

    std::cout << "ERR unknown_op\n" << std::flush;
  }
  return 0;
}
"""


def find_openssl_prefix() -> Path:
    """Locate Homebrew OpenSSL prefix on macOS."""
    for pkg in ("openssl@3", "openssl"):
        brew_bin = shutil.which("brew")
        if brew_bin:
            proc = subprocess.run(
                [brew_bin, "--prefix", pkg],
                capture_output=True,
                text=True,
                check=False,
            )
            if proc.returncode == 0 and proc.stdout.strip():
                candidate = Path(proc.stdout.strip())
                if (candidate / "include" / "openssl" / "evp.h").is_file():
                    return candidate
    for fallback in (
        Path("/opt/homebrew/opt/openssl@3"),
        Path("/usr/local/opt/openssl@3"),
        Path("/opt/homebrew/opt/openssl"),
        Path("/usr/local/opt/openssl"),
    ):
        if (fallback / "include" / "openssl" / "evp.h").is_file():
            return fallback
    raise RuntimeError("Could not locate OpenSSL headers/libs via brew or standard paths.")


def detect_openssl_arch_flags(openssl_prefix: Path) -> list[str]:
    """Ensure clang++ architecture matches the installed OpenSSL libcrypto dylib."""
    libcrypto = openssl_prefix / "lib" / "libcrypto.dylib"
    if not libcrypto.exists():
        return []
    lipo = shutil.which("lipo")
    if lipo:
        proc = subprocess.run([lipo, "-archs", str(libcrypto)], capture_output=True, text=True, check=False)
        if proc.returncode == 0:
            archs = proc.stdout.strip().split()
            host_machine = platform.machine()
            if host_machine == "arm64" and "arm64" not in archs and "x86_64" in archs:
                return ["-arch", "x86_64"]
            if host_machine == "x86_64" and "x86_64" not in archs and "arm64" in archs:
                return ["-arch", "arm64"]
    return []


def compile_host_driver(build_dir: Path) -> Path:
    """Compile esp_notifier/src/tuya_protocol.cpp + inline driver inside temp build_dir."""
    driver_cpp = build_dir / "host_driver.cpp"
    driver_cpp.write_text(HOST_DRIVER_CPP, encoding="utf-8")
    out_bin = build_dir / "tuya_host_driver"

    openssl_prefix = find_openssl_prefix()
    arch_flags = detect_openssl_arch_flags(openssl_prefix)
    cmd = [
        "/usr/bin/clang++",
        "-std=c++17",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-fsanitize=undefined",
        "-fno-sanitize-recover=all",
        "-DTUYA_HOST_TEST",
        *arch_flags,
        f"-I{ESP_NOTIFIER_INC}",
        f"-I{openssl_prefix / 'include'}",
        str(TUYA_PROTOCOL_CPP),
        str(driver_cpp),
        f"-L{openssl_prefix / 'lib'}",
        f"-Wl,-rpath,{openssl_prefix / 'lib'}",
        "-lcrypto",
        "-o",
        str(out_bin),
    ]
    proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(
            f"clang++ compile failed (rc={proc.returncode}):\n"
            f"CMD: {' '.join(cmd)}\nSTDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"
        )
    return out_bin


class CppHostClient:
    """Persistent stdin/stdout session controller for compiled C++ TuyaProtocol driver."""

    def __init__(self, bin_path: Path) -> None:
        self._proc = subprocess.Popen(
            [str(bin_path)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            bufsize=1,
        )

    def _cmd(self, line: str) -> list[str]:
        assert self._proc.stdin is not None and self._proc.stdout is not None
        self._proc.stdin.write(line + "\n")
        self._proc.stdin.flush()
        resp = self._proc.stdout.readline()
        if not resp:
            err = self._proc.stderr.read() if self._proc.stderr else ""
            raise RuntimeError(f"C++ driver exited unexpectedly on {line!r}: {err}")
        parts = resp.strip().split(" ")
        if not parts or parts[0] != "OK":
            raise RuntimeError(f"C++ driver error for {line!r}: {resp.strip()}")
        return parts[1:]

    def init(self, version: str, local_key: bytes) -> None:
        assert len(local_key) == 16
        self._cmd(f"INIT {version} {local_key.hex()}")

    def set_device22(self, enabled: bool) -> None:
        self._cmd(f"SET_DEVICE22 {1 if enabled else 0}")

    def build_status(self, dev_id: str, ts: int) -> tuple[int, bytes]:
        cmd_s, json_hex = self._cmd(f"BUILD_STATUS {dev_id} {ts}")
        return int(cmd_s), bytes.fromhex(json_hex)

    def build_control(self, dev_id: str, ts: int, dps_json: str) -> tuple[int, bytes]:
        cmd_s, json_hex = self._cmd(f"BUILD_CONTROL {dev_id} {ts} {dps_json.encode().hex()}")
        return int(cmd_s), bytes.fromhex(json_hex)

    def handshake_step1(self) -> tuple[bytes, bytes]:
        frame_hex, nonce_hex = self._cmd("HANDSHAKE_STEP1")
        return bytes.fromhex(frame_hex), bytes.fromhex(nonce_hex)

    def handshake_step2(self, resp_frame: bytes) -> tuple[bytes, bytes, bytes]:
        step3_hex, sess_hex, rnonce_hex = self._cmd(f"HANDSHAKE_STEP2 {resp_frame.hex()}")
        return bytes.fromhex(step3_hex), bytes.fromhex(sess_hex), bytes.fromhex(rnonce_hex)

    def try_handshake_step2(self, resp_frame: bytes) -> tuple[bool, str]:
        assert self._proc.stdin is not None and self._proc.stdout is not None
        self._proc.stdin.write(f"HANDSHAKE_STEP2 {resp_frame.hex()}\n")
        self._proc.stdin.flush()
        resp = self._proc.stdout.readline().strip()
        if resp.startswith("OK "):
            return True, resp
        return False, resp

    def is_ready(self) -> bool:
        (flag,) = self._cmd("IS_READY")
        return flag == "1"

    def pack(self, cmd: int, payload: bytes) -> bytes:
        payload_hex = payload.hex() if payload else "-"
        (frame_hex,) = self._cmd(f"PACK {cmd} {payload_hex}")
        return bytes.fromhex(frame_hex)

    def unpack(self, frame: bytes) -> dict[str, Any]:
        parts = self._cmd(f"UNPACK {frame.hex()}")
        status, consumed, seqno, cmd, retcode, crc_good, payload_hex, json_ok, json_hex, dev22 = parts
        return {
            "status": status,
            "consumed": int(consumed),
            "seqno": int(seqno),
            "cmd": int(cmd),
            "retcode": int(retcode),
            "crc_good": crc_good == "1",
            "payload": b"" if payload_hex == "-" else bytes.fromhex(payload_hex),
            "json_ok": json_ok == "1",
            "json": "" if json_hex == "-" else bytes.fromhex(json_hex).decode("utf-8"),
            "device22": dev22 == "1",
        }

    def hsv(self, h: float, s: float, v: float) -> tuple[str, str]:
        v2, v1 = self._cmd(f"HSV {h} {s} {v}")
        return v2, v1

    def parse_hsv(self, op: str, hex_str: str) -> tuple[bool, int, int, int]:
        ok, h, s, v = self._cmd(f"{op} {hex_str}")
        return ok == "1", int(h), int(s), int(v)

    def parse_slice(self, s: str, start: int, count: int) -> tuple[bool, int]:
        tok = s if s else "-"
        ok, val = self._cmd(f"PARSE_SLICE {tok} {start} {count}")
        return ok == "1", int(val)

    def close(self) -> None:
        if self._proc.poll() is None:
            try:
                self._cmd("QUIT")
            except Exception:
                self._proc.terminate()
            self._proc.wait(timeout=5)


def make_bulb_no_connect(dev_id: str, key_str: str, version: float) -> tinytuya.BulbDevice:
    """Create a tinytuya BulbDevice configured for encoding/decoding without opening a socket."""
    dev = tinytuya.BulbDevice(dev_id, address="127.0.0.1", local_key=key_str, version=version, persist=False)
    return dev


def pack_55aa_response(seqno: int, cmd: int, retcode: int, payload: bytes, hmac_key: bytes | None) -> bytes:
    """Pack a device->controller 55AA response frame with 4-byte big-endian retcode."""
    wire_payload = struct.pack(">I", retcode) + payload
    msg = MH.TuyaMessage(seqno, cmd, retcode, wire_payload, 0, True, H.PREFIX_55AA_VALUE, False)
    return MH.pack_message(msg, hmac_key=hmac_key)


def run_v33_interop(cpp: CppHostClient) -> int:
    """Verify bidirectional v3.3 interoperability and byte-for-byte framing."""
    checks = 0
    dev_id = "bf1234567890abcdef12"
    key_str = "k9#Tp2!xQ7mW4zR1"
    key_bytes = key_str.encode("latin1")
    ts = 1700001234

    cpp.init("3.3", key_bytes)
    dev = make_bulb_no_connect(dev_id, key_str, 3.3)

    # 1) C++ DP_QUERY -> tinytuya decode + byte-for-byte comparison with tinytuya._encode_message
    cmd_q, json_q = cpp.build_status(dev_id, ts)
    assert cmd_q == CT.DP_QUERY
    cpp_frame_q = cpp.pack(cmd_q, json_q)

    dev.seqno = 1
    py_frame_q = dev._encode_message(MH.MessagePayload(CT.DP_QUERY, json_q))
    assert cpp_frame_q == py_frame_q, "v3.3 DP_QUERY frame mismatch vs tinytuya._encode_message"

    umsg_q = MH.unpack_message(cpp_frame_q, hmac_key=None, no_retcode=True)
    assert umsg_q.crc_good and umsg_q.cmd == CT.DP_QUERY and umsg_q.seqno == 1
    decoded_q = dev._decode_payload(umsg_q.payload)
    assert decoded_q == json.loads(json_q.decode("utf-8"))
    checks += 1

    # 2) C++ CONTROL -> tinytuya decode (verifies 15-byte '3.3\0...' header + AES-ECB)
    dps_obj = '{"20":true,"21":"colour","24":"00c803e803e8"}'
    cmd_c, json_c = cpp.build_control(dev_id, ts, dps_obj)
    assert cmd_c == CT.CONTROL
    cpp_frame_c = cpp.pack(cmd_c, json_c)

    dev.seqno = 2
    py_frame_c = dev._encode_message(MH.MessagePayload(CT.CONTROL, json_c))
    assert cpp_frame_c == py_frame_c, "v3.3 CONTROL frame mismatch vs tinytuya._encode_message"

    umsg_c = MH.unpack_message(cpp_frame_c, hmac_key=None, no_retcode=True)
    assert umsg_c.crc_good and umsg_c.cmd == CT.CONTROL and umsg_c.seqno == 2
    assert umsg_c.payload.startswith(b"3.3" + b"\x00" * 12)
    decoded_c = dev._decode_payload(umsg_c.payload)
    assert decoded_c == json.loads(json_c.decode("utf-8"))
    checks += 1

    # 3) tinytuya -> C++ response without '3.3\0...' header (DP_QUERY response)
    resp_json_1 = b'{"dps":{"20":false,"21":"white","22":800,"23":500}}'
    enc_1 = CH.AESCipher(key_bytes).encrypt(resp_json_1, use_base64=False)
    frame_1 = pack_55aa_response(seqno=1, cmd=CT.DP_QUERY, retcode=0, payload=enc_1, hmac_key=None)
    unp_1 = cpp.unpack(frame_1)
    assert unp_1["status"] == "OK" and unp_1["crc_good"] and unp_1["json_ok"]
    assert json.loads(unp_1["json"]) == json.loads(resp_json_1.decode("utf-8"))
    checks += 1

    # 4) tinytuya -> C++ response WITH '3.3\0...' header (STATUS / CONTROL response)
    resp_json_2 = b'{"dps":{"20":true,"21":"colour","24":"00c803e803e8"}}'
    enc_2 = b"3.3" + b"\x00" * 12 + CH.AESCipher(key_bytes).encrypt(resp_json_2, use_base64=False)
    frame_2 = pack_55aa_response(seqno=2, cmd=CT.STATUS, retcode=0, payload=enc_2, hmac_key=None)
    unp_2 = cpp.unpack(frame_2)
    assert unp_2["status"] == "OK" and unp_2["crc_good"] and unp_2["json_ok"]
    assert json.loads(unp_2["json"]) == json.loads(resp_json_2.decode("utf-8"))
    checks += 1

    # 5) Also verify tinytuya._encode_message control packet wrapped as 55AA device frame -> C++
    py_ctrl = dev._encode_message(MH.MessagePayload(CT.CONTROL, resp_json_2))
    py_hdr = MH.parse_header(py_ctrl)
    py_inner = MH.unpack_message(py_ctrl, header=py_hdr, hmac_key=None, no_retcode=True)
    repacked = pack_55aa_response(py_inner.seqno, py_inner.cmd, 0, py_inner.payload, hmac_key=None)
    unp_3 = cpp.unpack(repacked)
    assert unp_3["status"] == "OK" and unp_3["crc_good"] and unp_3["json_ok"]
    assert json.loads(unp_3["json"]) == json.loads(resp_json_2.decode("utf-8"))
    checks += 1

    return checks


def run_v34_interop(cpp: CppHostClient) -> int:
    """Verify v3.4 3-way session key handshake and bidirectional 55AA HMAC+ECB packets."""
    checks = 0
    dev_id = "bf1234567890abcdef34"
    key_str = "A1b2C3d4E5f6G7h8"
    key_bytes = key_str.encode("latin1")
    ts = 1700003400

    cpp.init("3.4", key_bytes)
    dev = make_bulb_no_connect(dev_id, key_str, 3.4)

    # 1) C++ Step 1 -> Python unpacks SESS_KEY_NEG_START (v3.4 encrypts payload with AES-ECB under real_local_key)
    step1_frame, cpp_local_nonce = cpp.handshake_step1()
    step1_msg = MH.unpack_message(step1_frame, hmac_key=key_bytes, no_retcode=True)
    assert step1_msg.crc_good
    assert step1_msg.cmd == CT.SESS_KEY_NEG_START
    client_nonce = CH.AESCipher(key_bytes).decrypt(
        step1_msg.payload, use_base64=False, decode_text=False
    )
    assert len(client_nonce) == 16 and client_nonce == cpp_local_nonce
    checks += 1

    # 2) Python server builds SESS_KEY_NEG_RESP (AES-ECB encrypted, HMAC'd with real_local_key)
    server_nonce = os.urandom(16)
    client_hmac = hmac.new(key_bytes, client_nonce, sha256).digest()
    resp_plain = server_nonce + client_hmac
    assert len(resp_plain) == 48
    resp_enc = CH.AESCipher(key_bytes).encrypt(resp_plain, use_base64=False)
    resp_frame = pack_55aa_response(step1_msg.seqno, CT.SESS_KEY_NEG_RESP, 0, resp_enc, hmac_key=key_bytes)

    # 3) C++ Step 2 -> emits SESS_KEY_NEG_FINISH + derives session key
    step3_frame, cpp_sess_key, cpp_rnonce = cpp.handshake_step2(resp_frame)
    assert cpp_rnonce == server_nonce
    step3_msg = MH.unpack_message(step3_frame, hmac_key=key_bytes, no_retcode=True)
    assert step3_msg.crc_good and step3_msg.cmd == CT.SESS_KEY_NEG_FINISH
    step3_plain = CH.AESCipher(key_bytes).decrypt(step3_msg.payload, use_base64=False, decode_text=False)
    expected_step3_hmac = hmac.new(key_bytes, server_nonce, sha256).digest()
    assert step3_plain == expected_step3_hmac

    # Python derives exact same 16-byte session key per tinytuya._negotiate_session_key_generate_finalize
    xored = bytes(a ^ b for a, b in zip(client_nonce, server_nonce))
    py_sess_key = CH.AESCipher(key_bytes).encrypt(xored, use_base64=False, pad=False)
    assert len(py_sess_key) == 16 and cpp_sess_key == py_sess_key
    checks += 1

    # 4) Bidirectional encrypted traffic using derived session key
    dev.local_key = py_sess_key
    dev.seqno = 3  # C++ seqno after step1(1), step3(2)

    cmd_q, json_q = cpp.build_status(dev_id, ts)
    assert cmd_q == CT.DP_QUERY_NEW
    cpp_frame_q = cpp.pack(cmd_q, json_q)
    py_frame_q = dev._encode_message(MH.MessagePayload(CT.DP_QUERY_NEW, json_q))
    assert cpp_frame_q == py_frame_q, "v3.4 DP_QUERY_NEW mismatch vs tinytuya._encode_message"
    umsg_q = MH.unpack_message(cpp_frame_q, hmac_key=py_sess_key, no_retcode=True)
    assert umsg_q.crc_good and dev._decode_payload(umsg_q.payload) == {}
    checks += 1

    cmd_c, json_c = cpp.build_control(dev_id, ts, '{"20":true,"21":"colour","24":"002803e803e8"}')
    assert cmd_c == CT.CONTROL_NEW
    cpp_frame_c = cpp.pack(cmd_c, json_c)
    py_frame_c = dev._encode_message(MH.MessagePayload(CT.CONTROL_NEW, json_c))
    assert cpp_frame_c == py_frame_c, "v3.4 CONTROL_NEW mismatch vs tinytuya._encode_message"
    umsg_c = MH.unpack_message(cpp_frame_c, hmac_key=py_sess_key, no_retcode=True)
    assert umsg_c.crc_good
    decoded_c = dev._decode_payload(umsg_c.payload)
    assert decoded_c["dps"] == {"20": True, "21": "colour", "24": "002803e803e8"}
    checks += 1

    # Python -> C++ device response (with '3.4\0...' header inside AES-ECB)
    resp_json = b'{"protocol":4,"t":1700003401,"data":{"dps":{"20":true,"21":"colour","22":750}}}'
    resp_inner = b"3.4" + b"\x00" * 12 + resp_json
    resp_ct = CH.AESCipher(py_sess_key).encrypt(resp_inner, use_base64=False)
    dev_resp_frame = pack_55aa_response(4, CT.STATUS, 0, resp_ct, hmac_key=py_sess_key)
    unp = cpp.unpack(dev_resp_frame)
    assert unp["status"] == "OK" and unp["crc_good"] and unp["json_ok"]
    assert json.loads(unp["json"]) == json.loads(resp_json.decode("utf-8"))
    checks += 1

    return checks


def run_v35_interop(cpp: CppHostClient) -> int:
    """Verify v3.5 3-way session key handshake and bidirectional 6699 AES-GCM packets."""
    checks = 0
    dev_id = "bf1234567890abcdef35"
    key_str = "Z9y8X7w6V5u4T3s2"
    key_bytes = key_str.encode("latin1")
    ts = 1700003500

    cpp.init("3.5", key_bytes)
    dev = make_bulb_no_connect(dev_id, key_str, 3.5)

    # 1) C++ Step 1 -> Python unpacks 6699 SESS_KEY_NEG_START
    step1_frame, cpp_local_nonce = cpp.handshake_step1()
    step1_msg = MH.unpack_message(step1_frame, hmac_key=key_bytes, no_retcode=True)
    assert step1_msg.prefix == H.PREFIX_6699_VALUE
    assert step1_msg.crc_good and step1_msg.cmd == CT.SESS_KEY_NEG_START
    client_nonce = step1_msg.payload
    assert len(client_nonce) == 16 and client_nonce == cpp_local_nonce
    assert step1_msg.iv is not None and len(step1_msg.iv) == 12
    checks += 1

    # 2) Python server builds 6699 SESS_KEY_NEG_RESP with retcode=0
    server_nonce = os.urandom(16)
    client_hmac = hmac.new(key_bytes, client_nonce, sha256).digest()
    resp_plain = server_nonce + client_hmac
    resp_msg = MH.TuyaMessage(
        step1_msg.seqno,
        CT.SESS_KEY_NEG_RESP,
        0,
        resp_plain,
        0,
        True,
        H.PREFIX_6699_VALUE,
        True,
    )
    resp_frame = MH.pack_message(resp_msg, hmac_key=key_bytes)

    # 3) C++ Step 2 -> emits 6699 SESS_KEY_NEG_FINISH + derives 16-byte GCM session key
    step3_frame, cpp_sess_key, cpp_rnonce = cpp.handshake_step2(resp_frame)
    assert cpp_rnonce == server_nonce
    step3_msg = MH.unpack_message(step3_frame, hmac_key=key_bytes, no_retcode=True)
    assert step3_msg.prefix == H.PREFIX_6699_VALUE
    assert step3_msg.crc_good and step3_msg.cmd == CT.SESS_KEY_NEG_FINISH
    assert step3_msg.payload == hmac.new(key_bytes, server_nonce, sha256).digest()
    assert step3_msg.iv is not None and len(step3_msg.iv) == 12

    # Python derives exact same 16-byte GCM session key per tinytuya._negotiate_session_key_generate_finalize
    xored = bytes(a ^ b for a, b in zip(client_nonce, server_nonce))
    py_sess_key = CH.AESCipher(key_bytes).encrypt(
        xored, use_base64=False, pad=False, iv=client_nonce[:12]
    )[12:28]
    assert len(py_sess_key) == 16 and cpp_sess_key == py_sess_key
    checks += 1

    # 4) Bidirectional 6699 AES-GCM encrypted packets + fresh random 12-byte IV check
    dev.local_key = py_sess_key
    seen_ivs: list[bytes] = [step1_msg.iv, step3_msg.iv]

    cmd_q, json_q = cpp.build_status(dev_id, ts)
    assert cmd_q == CT.DP_QUERY_NEW
    frame_q = cpp.pack(cmd_q, json_q)
    umsg_q = MH.unpack_message(frame_q, hmac_key=py_sess_key, no_retcode=True)
    assert umsg_q.prefix == H.PREFIX_6699_VALUE and umsg_q.crc_good
    assert umsg_q.iv is not None and len(umsg_q.iv) == 12
    seen_ivs.append(umsg_q.iv)
    assert dev._decode_payload(umsg_q.payload) == {}
    checks += 1

    for idx, dps in enumerate(
        (
            '{"20":true,"21":"colour","24":"011d03e803e8"}',
            '{"20":true,"21":"white","22":800,"23":500}',
        ),
        start=1,
    ):
        cmd_c, json_c = cpp.build_control(dev_id, ts + idx, dps)
        assert cmd_c == CT.CONTROL_NEW
        frame_c = cpp.pack(cmd_c, json_c)
        umsg_c = MH.unpack_message(frame_c, hmac_key=py_sess_key, no_retcode=True)
        assert umsg_c.prefix == H.PREFIX_6699_VALUE and umsg_c.crc_good
        assert umsg_c.iv is not None and len(umsg_c.iv) == 12
        seen_ivs.append(umsg_c.iv)
        decoded = dev._decode_payload(umsg_c.payload)
        assert decoded["dps"] == json.loads(dps)
    # Every packet used a fresh, non-zero 12-byte IV
    assert len(set(seen_ivs)) == len(seen_ivs), f"Duplicate GCM IV detected: {seen_ivs!r}"
    assert all(iv != b"\x00" * 12 for iv in seen_ivs)
    checks += 1

    # 5) Python -> C++ device response (6699 with retcode=0 and '3.5\0...' header)
    resp_json = b'{"protocol":4,"t":1700003505,"data":{"dps":{"20":true,"21":"colour","24":"00c803e803e8"}}}'
    resp_msg = MH.TuyaMessage(
        9,
        CT.STATUS,
        0,
        b"3.5" + b"\x00" * 12 + resp_json,
        0,
        True,
        H.PREFIX_6699_VALUE,
        True,
    )
    dev_resp_frame = MH.pack_message(resp_msg, hmac_key=py_sess_key)
    unp = cpp.unpack(dev_resp_frame)
    assert unp["status"] == "OK" and unp["crc_good"] and unp["json_ok"]
    assert unp["retcode"] == 0 and unp["cmd"] == CT.STATUS and unp["seqno"] == 9
    assert json.loads(unp["json"]) == json.loads(resp_json.decode("utf-8"))
    checks += 1

    # 6) Tamper resistance: flipping 1 bit in GCM AAD or tag MUST fail unpackNextFrame
    tampered_aad = bytearray(dev_resp_frame)
    tampered_aad[7] ^= 0x01  # inside header[4..18) AAD
    unp_bad_aad = cpp.unpack(bytes(tampered_aad))
    assert unp_bad_aad["status"] == "INVALID"

    tampered_tag = bytearray(dev_resp_frame)
    tampered_tag[-8] ^= 0x80  # inside 16-byte GCM tag before 0x00009966 suffix
    unp_bad_tag = cpp.unpack(bytes(tampered_tag))
    assert unp_bad_tag["status"] == "INVALID"
    checks += 1

    return checks


def run_hsv_checks(cpp: CppHostClient) -> int:
    """Verify hsvToHexV2 and hsvToHexV1 match tinytuya.BulbDevice.hsv_to_hexvalue across 14 vectors."""
    vectors = [
        (0.0, 0.0, 0.0),
        (0.0, 100.0, 100.0),
        (40.0, 100.0, 10.0),
        (40.0, 100.0, 50.0),
        (60.0, 100.0, 100.0),
        (120.0, 100.0, 100.0),
        (180.0, 25.0, 10.0),
        (200.0, 100.0, 100.0),
        (200.0, 100.0, 12.0),
        (215.0, 37.0, 63.0),
        (240.0, 100.0, 100.0),
        (285.0, 100.0, 12.0),
        (359.0, 50.0, 75.0),
        (360.0, 100.0, 100.0),
    ]
    for h_deg, s_pct, v_pct in vectors:
        cpp_v2, cpp_v1 = cpp.hsv(h_deg, s_pct, v_pct)
        py_v2 = tinytuya.BulbDevice.hsv_to_hexvalue(h_deg / 360.0, s_pct / 100.0, v_pct / 100.0, "hsv16")
        py_v1 = tinytuya.BulbDevice.hsv_to_hexvalue(h_deg / 360.0, s_pct / 100.0, v_pct / 100.0, "rgb8")
        assert cpp_v2 == py_v2, f"hsvToHexV2 mismatch at ({h_deg},{s_pct},{v_pct}): {cpp_v2} != {py_v2}"
        assert cpp_v1 == py_v1, f"hsvToHexV1 mismatch at ({h_deg},{s_pct},{v_pct}): {cpp_v1} != {py_v1}"
        ok2, dh2, ds2, dv2 = cpp.parse_hsv("PARSE_HSV2", cpp_v2)
        assert ok2, f"parseHsvHexV2 rejected valid {cpp_v2}"
        exp_h = int(h_deg) % 360
        assert dh2 == exp_h and ds2 == int(round(s_pct)) and dv2 == int(round(v_pct)), (
            f"parseHsvHexV2 roundtrip mismatch: got ({dh2},{ds2},{dv2}) vs ({exp_h},{s_pct},{v_pct})"
        )
        ok1, dh1, ds1, dv1 = cpp.parse_hsv("PARSE_HSV1", cpp_v1)
        assert ok1, f"parseHsvHexV1 rejected valid {cpp_v1}"
        assert abs(dv1 - int(round(v_pct))) <= 1, f"parseHsvHexV1 val mismatch: {dv1} vs {v_pct}"
        if s_pct > 0.0 and v_pct > 0.0:
            assert abs(ds1 - int(round(s_pct))) <= 1
            hue_diff = min(abs(dh1 - exp_h), 360 - abs(dh1 - exp_h))
            assert hue_diff <= 2, f"parseHsvHexV1 hue drift {dh1} vs {exp_h}"

    # Negative bounds / malformed hex rejection
    for bad_v2 in ("016903e803e8", "000003e903e8", "000003e803e9", "000003e803e", "000003e803ez"):
        ok_bad, _, _, _ = cpp.parse_hsv("PARSE_HSV2", bad_v2)
        assert not ok_bad, f"parseHsvHexV2 accepted invalid {bad_v2}"
    for bad_v1 in ("ffffff0169ffff", "ffffff0000fff", "zzffff0000ffff"):
        ok_bad, _, _, _ = cpp.parse_hsv("PARSE_HSV1", bad_v1)
        assert not ok_bad, f"parseHsvHexV1 accepted invalid {bad_v1}"

    # Direct parseFixedHexSlice OOB & size_t wraparound guards
    assert cpp.parse_slice("00f0a5", 2, 4) == (True, 0xF0A5)
    for bad_slice in (
        ("00f0", 5, 2),                       # start > strlen(s)
        ("00f0", 2, 3),                       # start + count > strlen(s)
        ("00f0", (1 << 64) - 2, 4),           # size_t start + count wraparound!
        ("", 0, 1),                           # empty string
        ("00f0a5c3", 0, 0),                   # count == 0
        ("00f0a5c311", 0, 9),                 # count > 8
    ):
        ok_sl, _ = cpp.parse_slice(*bad_slice)
        assert not ok_sl, f"parseFixedHexSlice accepted OOB {bad_slice}"
    return len(vectors) + 3


class MockTuyaV33Server:
    """Minimal localhost TCP mock Tuya v3.3 Type B bulb server on an ephemeral port."""

    def __init__(self, local_key: bytes, initial_dps: dict[str, Any]) -> None:
        self.local_key = local_key
        self._lock = threading.Lock()
        self.dps: dict[str, Any] = dict(initial_dps)
        self.events: list[tuple[int, dict[str, Any]]] = []
        self._stop = threading.Event()
        self._sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self._sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self._sock.bind(("127.0.0.1", 0))
        self.port = int(self._sock.getsockname()[1])
        self._sock.listen(8)
        self._sock.settimeout(0.2)
        self._thread = threading.Thread(target=self._serve, daemon=True)

    def start(self) -> None:
        self._thread.start()

    def stop(self) -> None:
        self._stop.set()
        try:
            self._sock.close()
        except OSError:
            pass
        self._thread.join(timeout=3.0)

    def _serve(self) -> None:
        while not self._stop.is_set():
            try:
                conn, _ = self._sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            t = threading.Thread(target=self._handle_client, args=(conn,), daemon=True)
            t.start()

    def _recv_exact(self, conn: socket.socket, n: int) -> bytes | None:
        buf = bytearray()
        while len(buf) < n and not self._stop.is_set():
            try:
                chunk = conn.recv(n - len(buf))
            except socket.timeout:
                continue
            except OSError:
                return None
            if not chunk:
                return None
            buf.extend(chunk)
        return bytes(buf) if len(buf) == n else None

    def _handle_client(self, conn: socket.socket) -> None:
        conn.settimeout(0.25)
        try:
            while not self._stop.is_set():
                hdr_bytes = self._recv_exact(conn, 16)
                if hdr_bytes is None:
                    break
                prefix, seqno, cmd, length = struct.unpack(">4I", hdr_bytes)
                if prefix != H.PREFIX_55AA_VALUE or length < 8 or length > 4096:
                    break
                rest = self._recv_exact(conn, length)
                if rest is None:
                    break
                frame = hdr_bytes + rest
                umsg = MH.unpack_message(frame, hmac_key=None, no_retcode=True)
                if not umsg.crc_good:
                    break

                raw_payload = umsg.payload
                if raw_payload.startswith(b"3.3"):
                    raw_payload = raw_payload[15:]
                plain = CH.AESCipher(self.local_key).decrypt(
                    raw_payload, use_base64=False, decode_text=False
                )
                req = json.loads(plain.decode("utf-8"))

                with self._lock:
                    if cmd in (CT.DP_QUERY, CT.DP_QUERY_NEW):
                        resp_obj = {"dps": dict(self.dps)}
                        self.events.append((cmd, {}))
                        resp_body = CH.AESCipher(self.local_key).encrypt(
                            json.dumps(resp_obj, separators=(",", ":")).encode("utf-8"),
                            use_base64=False,
                        )
                    elif cmd in (CT.CONTROL, CT.CONTROL_NEW):
                        new_dps = req.get("dps")
                        if not isinstance(new_dps, dict):
                            new_dps = (req.get("data") or {}).get("dps", {})
                        self.dps.update(new_dps)
                        self.events.append((cmd, dict(new_dps)))
                        resp_obj = {"dps": dict(new_dps)}
                        resp_body = b"3.3" + b"\x00" * 12 + CH.AESCipher(self.local_key).encrypt(
                            json.dumps(resp_obj, separators=(",", ":")).encode("utf-8"),
                            use_base64=False,
                        )
                    else:
                        resp_body = b""

                resp_frame = pack_55aa_response(seqno, cmd, 0, resp_body, hmac_key=None)
                conn.sendall(resp_frame)
        except Exception:
            pass
        finally:
            try:
                conn.close()
            except OSError:
                pass


def run_tool_test_bulb(args: list[str], port: int, env_overrides: dict[str, str]) -> dict[str, Any]:
    """Run tools/test_bulb.py main(args) in an isolated subprocess routed to mock port."""
    runner_code = (
        "import sys, tinytuya\n"
        "orig_bulb = tinytuya.BulbDevice\n"
        "def _mock_bulb(*a, **kw):\n"
        f"    kw.setdefault('port', {port})\n"
        "    return orig_bulb(*a, **kw)\n"
        "tinytuya.BulbDevice = _mock_bulb\n"
        f"sys.path.insert(0, {str(REPO_ROOT / 'tools')!r})\n"
        "import test_bulb\n"
        f"sys.exit(test_bulb.main({args!r}))\n"
    )
    env = os.environ.copy()
    env.update(env_overrides)
    proc = subprocess.run(
        [sys.executable, "-B", "-c", runner_code],
        cwd=str(REPO_ROOT),
        env=env,
        capture_output=True,
        text=True,
        timeout=30,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(
            f"tools/test_bulb.py {' '.join(args)} failed (rc={proc.returncode}):\n"
            f"STDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"
        )
    return json.loads(proc.stdout)


def run_mock_tuya_e2e() -> int:
    """Spin up local mock Tuya v3.3 TCP server and exercise tools/test_bulb.py probe & alert."""
    key_str = "k9#Tp2!xQ7mW4zR1"
    dev_id = "mockwipro0123456789"
    initial_dps = {
        "20": False,
        "21": "white",
        "22": 800,
        "23": 500,
        "24": "000003e803e8",
    }
    server = MockTuyaV33Server(key_str.encode("latin1"), initial_dps)
    server.start()
    try:
        base_env = {
            "BULB_IP": "127.0.0.1",
            "BULB_ID": dev_id,
            "BULB_LOCAL_KEY": key_str,
            "BULB_VERSION": "",  # exercises auto-probe (3.3 first)
        }

        # 1) tools/test_bulb.py probe
        probe_out = run_tool_test_bulb(["probe"], server.port, base_env)
        assert probe_out["ok"] is True
        assert probe_out["ip"] == "127.0.0.1"
        assert probe_out["device_id"] == dev_id
        assert probe_out["version"] == 3.3
        assert probe_out["inferred_bulb_type"] == "B"
        assert probe_out["dps"]["20"] is False
        assert probe_out["dps"]["21"] == "white"

        # 2) tools/test_bulb.py alert calendar (originally OFF + white -> turn_on -> 6 neon-blue pulses -> restore attrs -> turn_off)
        server.events.clear()
        alert_env = dict(base_env, BULB_VERSION="3.3")
        alert_out = run_tool_test_bulb(["alert", "calendar"], server.port, alert_env)
        assert alert_out["ok"] is True
        assert alert_out["action"] == "alert"
        assert alert_out["pattern"] == "calendar"
        assert alert_out["restored"] is True

        ctrl_updates = [dps for cmd, dps in server.events if cmd in (CT.CONTROL, CT.CONTROL_NEW)]
        # Expected sequence:
        # [0]: turn_on {'20': True}
        # [1..6]: 6 neon-blue blink steps (hue=225 -> 00e1, sat=100% -> 03e8, val=100% -> 03e8 / 10% -> 0064)
        # [7]: non-switch restore {'21': 'white', '22': 800, '23': 500} (no '24' when white, no '20')
        # [8]: turn_off {'20': False}
        assert len(ctrl_updates) == 9, f"Expected 9 control updates, got {len(ctrl_updates)}: {ctrl_updates}"
        assert ctrl_updates[0] == {"20": True}
        assert ctrl_updates[1].get("21") == "colour"
        expected_hexes = ["00e103e803e8", "00e103e80064"] * 3
        for idx, exp_hex in enumerate(expected_hexes, start=1):
            if "20" in ctrl_updates[idx]:
                assert ctrl_updates[idx]["20"] is True
            if "21" in ctrl_updates[idx]:
                assert ctrl_updates[idx]["21"] == "colour"
            assert ctrl_updates[idx]["24"] == exp_hex
        assert ctrl_updates[7] == {"21": "white", "22": 800, "23": 500}
        assert ctrl_updates[8] == {"20": False}
        assert server.dps["20"] is False
        assert server.dps["21"] == "white"
        assert server.dps["22"] == 800
        assert server.dps["23"] == 500
    finally:
        server.stop()
    return 2


def run_security_negative_checks(cpp: CppHostClient) -> int:
    """Verify negative security invariants: downgrade rejection, HMAC tamper/mismatch, and forged PKCS7."""
    checks = 0
    key_str = "SecTestKey123456"
    key_bytes = key_str.encode("latin1")
    sample_json = b'{"dps":{"20":true}}'

    # Helper to build a valid v3.3 55AA frame, v3.4 55AA frame, and v3.5 6699 frame
    v33_enc = b"3.3" + b"\x00" * 12 + CH.AESCipher(key_bytes).encrypt(sample_json, use_base64=False)
    v33_frame = pack_55aa_response(1, CT.STATUS, 0, v33_enc, hmac_key=None)

    v34_plain = b"3.4" + b"\x00" * 12 + sample_json
    v34_enc = CH.AESCipher(key_bytes).encrypt(v34_plain, use_base64=False)
    v34_frame = pack_55aa_response(2, CT.STATUS, 0, v34_enc, hmac_key=key_bytes)

    v35_msg = MH.TuyaMessage(
        3, CT.STATUS, 0, b"3.5" + b"\x00" * 12 + sample_json, 0, True, H.PREFIX_6699_VALUE, True
    )
    v35_frame = MH.pack_message(v35_msg, hmac_key=key_bytes)

    # a) V35 strictly rejects 000055AA downgrade frames; V33 and V34 reject 00006699 frames
    cpp.init("3.5", key_bytes)
    for downgrade in (v33_frame, v34_frame):
        res = cpp.unpack(downgrade)
        assert res["status"] == "INVALID" and res["consumed"] == 4
        assert not res["crc_good"] and not res["json_ok"]
    checks += 1

    for lower_ver in ("3.3", "3.4"):
        cpp.init(lower_ver, key_bytes)
        res = cpp.unpack(v35_frame)
        assert res["status"] == "INVALID" and res["consumed"] == 4
        assert not res["crc_good"] and not res["json_ok"]
    checks += 1

    # b) V34 rejects outer HMAC tamper AND handshake HMAC/nonce mismatch
    cpp.init("3.4", key_bytes)
    tampered_v34 = bytearray(v34_frame)
    tampered_v34[-8] ^= 0x40  # flip bit inside 32-byte HMAC before AA55 suffix
    res_tampered = cpp.unpack(bytes(tampered_v34))
    assert res_tampered["status"] == "INVALID" and not res_tampered["crc_good"] and not res_tampered["json_ok"]
    checks += 1

    # V34 handshake inner HMAC mismatch (valid outer frame HMAC, altered client_nonce HMAC)
    step1_frame, client_nonce = cpp.handshake_step1()
    assert not cpp.is_ready()
    step1_msg = MH.unpack_message(step1_frame, hmac_key=key_bytes, no_retcode=True)
    assert step1_msg.crc_good
    server_nonce = os.urandom(16)
    bad_client_hmac = bytearray(hmac.new(key_bytes, client_nonce, sha256).digest())
    bad_client_hmac[0] ^= 0xFF
    bad_resp_enc = CH.AESCipher(key_bytes).encrypt(server_nonce + bytes(bad_client_hmac), use_base64=False)
    bad_resp_frame = pack_55aa_response(step1_msg.seqno, CT.SESS_KEY_NEG_RESP, 0, bad_resp_enc, hmac_key=key_bytes)
    ok_step2, err_step2 = cpp.try_handshake_step2(bad_resp_frame)
    assert not ok_step2 and err_step2 == "ERR step2_failed"
    assert not cpp.is_ready()
    checks += 1

    # V34 handshake outer HMAC tamper on SESS_KEY_NEG_RESP
    cpp.init("3.4", key_bytes)
    step1_frame_2, client_nonce_2 = cpp.handshake_step1()
    step1_msg_2 = MH.unpack_message(step1_frame_2, hmac_key=key_bytes, no_retcode=True)
    good_hmac_2 = hmac.new(key_bytes, client_nonce_2, sha256).digest()
    good_resp_enc_2 = CH.AESCipher(key_bytes).encrypt(server_nonce + good_hmac_2, use_base64=False)
    good_resp_frame_2 = bytearray(
        pack_55aa_response(step1_msg_2.seqno, CT.SESS_KEY_NEG_RESP, 0, good_resp_enc_2, hmac_key=key_bytes)
    )
    good_resp_frame_2[-6] ^= 0x01
    ok_outer, err_outer = cpp.try_handshake_step2(bytes(good_resp_frame_2))
    assert not ok_outer and err_outer == "ERR unpack_status_2"
    assert not cpp.is_ready()

    # Also confirm valid handshake step3 (FINISH) fails HMAC verification if remoteNonce is altered
    cpp.init("3.4", key_bytes)
    step1_frame_3, client_nonce_3 = cpp.handshake_step1()
    step1_msg_3 = MH.unpack_message(step1_frame_3, hmac_key=key_bytes, no_retcode=True)
    good_hmac_3 = hmac.new(key_bytes, client_nonce_3, sha256).digest()
    good_resp_enc_3 = CH.AESCipher(key_bytes).encrypt(server_nonce + good_hmac_3, use_base64=False)
    good_resp_frame_3 = pack_55aa_response(step1_msg_3.seqno, CT.SESS_KEY_NEG_RESP, 0, good_resp_enc_3, hmac_key=key_bytes)
    step3_frame, _sess, _rnonce = cpp.handshake_step2(good_resp_frame_3)
    assert cpp.is_ready()
    step3_msg = MH.unpack_message(step3_frame, hmac_key=key_bytes, no_retcode=True)
    step3_plain = CH.AESCipher(key_bytes).decrypt(step3_msg.payload, use_base64=False, decode_text=False)
    altered_rnonce = bytearray(server_nonce)
    altered_rnonce[0] ^= 0x01
    assert step3_plain != hmac.new(key_bytes, bytes(altered_rnonce), sha256).digest()
    checks += 1

    # c) V33 (and V34) reject forged PKCS7 padding bytes (0x00, 0x11, 0xFF, inconsistent bytes) without OOB read
    cpp.init("3.3", key_bytes)
    forged_blocks = [
        b'{"dps":{"1":1}}\x00',                # padLen == 0x00
        b'{"dps":{"1":1}}\x11',                # padLen == 0x11 (> 16)
        b'{"dps":{"1":1}}\xff',                # padLen == 0xFF (>> block len 16)
        b'{"dps":{"1":1}}\x04'[:-4] + b'\x01\x02\x03\x04',  # inconsistent PKCS7 bytes for padLen=4
    ]
    for seq_idx, raw_block in enumerate(forged_blocks, start=10):
        assert len(raw_block) == 16
        ct_forged = CH.AESCipher(key_bytes).encrypt(raw_block, use_base64=False, pad=False)
        forged_v33 = pack_55aa_response(seq_idx, CT.STATUS, 0, ct_forged, hmac_key=None)
        res_v33 = cpp.unpack(forged_v33)
        assert res_v33["status"] == "OK" and res_v33["crc_good"]
        assert not res_v33["json_ok"], f"V33 accepted forged PKCS7 block {raw_block!r}"
    checks += 1

    cpp.init("3.4", key_bytes)
    for seq_idx, raw_block in enumerate(forged_blocks[:3], start=20):
        ct_forged = CH.AESCipher(key_bytes).encrypt(raw_block, use_base64=False, pad=False)
        forged_v34 = pack_55aa_response(seq_idx, CT.STATUS, 0, ct_forged, hmac_key=key_bytes)
        res_v34 = cpp.unpack(forged_v34)
        assert res_v34["status"] == "INVALID" and not res_v34["json_ok"]
    checks += 1

    # d) V33 rejects unencrypted plaintext JSON injection (must be AES-ECB encrypted)
    cpp.init("3.3", key_bytes)
    plain_v33 = pack_55aa_response(30, CT.STATUS, 0, b"3.3" + b"\x00" * 12 + sample_json, hmac_key=None)
    res_plain = cpp.unpack(plain_v33)
    assert res_plain["status"] == "OK" and res_plain["crc_good"]
    assert not res_plain["json_ok"], "V33 must reject unencrypted plaintext JSON"
    checks += 1

    return checks


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="tuya_interop_") as tmp:
        build_dir = Path(tmp)
        bin_path = compile_host_driver(build_dir)
        cpp = CppHostClient(bin_path)
        try:
            v33_n = run_v33_interop(cpp)
            v34_n = run_v34_interop(cpp)
            v35_n = run_v35_interop(cpp)
            hsv_n = run_hsv_checks(cpp)
            neg_n = run_security_negative_checks(cpp)
        finally:
            cpp.close()

    e2e_n = run_mock_tuya_e2e()
    total = v33_n + v34_n + v35_n + hsv_n + neg_n + e2e_n
    print(
        f"PASS: v3.3={v33_n}, v3.4={v34_n}, v3.5={v35_n}, "
        f"hsv={hsv_n}, neg_sec={neg_n}, mock_e2e={e2e_n} (total={total}/{total} checks passed)"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
