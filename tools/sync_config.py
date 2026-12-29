#!/usr/bin/env python3
"""Validate bulb_config.json and generate esp_notifier/include/bulb_config.h."""

from __future__ import annotations

import argparse
import ipaddress
import json
import math
import os
import re
import sys
import tempfile
from pathlib import Path
from typing import Any

REQUIRED_ALERTS = ("calendar", "gmail", "discord", "sleep")
HHMM_RE = re.compile(r"^([01]\d|2[0-3]):([0-5]\d)$", re.ASCII)
MAC12_RE = re.compile(r"^[0-9A-Fa-f]{12}$", re.ASCII)
POST_ACTION_ENUM = {
    "remind": "SleepPostAction::Remind",
    "dim": "SleepPostAction::Dim",
    "off": "SleepPostAction::Off",
}
STRIP_WIRING_ENUM = {
    "RGB": "StripWiring::Rgb",
    "GRB": "StripWiring::Grb",
    "BRG": "StripWiring::Brg",
}
STRIP_TRANSITION_ENUM = {
    "gradual": "StripTransition::Gradual",
    "jump": "StripTransition::Jump",
    "strobe": "StripTransition::Strobe",
}


class ConfigError(ValueError):
    """Raised when bulb_config.json fails schema or safety validation."""


def _is_int(val: Any) -> bool:
    return isinstance(val, int) and not isinstance(val, bool)


def _is_num(val: Any) -> bool:
    return isinstance(val, (int, float)) and not isinstance(val, bool)


def _require_bool(obj: dict[str, Any], key: str, ctx: str) -> bool:
    val = obj.get(key)
    if not isinstance(val, bool):
        raise ConfigError(f"{ctx}.{key} must be a boolean")
    return val


def _require_int_range(obj: dict[str, Any], key: str, lo: int, hi: int, ctx: str) -> int:
    val = obj.get(key)
    if not _is_int(val) or not (lo <= val <= hi):
        raise ConfigError(f"{ctx}.{key} must be an integer in [{lo}, {hi}]")
    return int(val)


def _require_num_range(obj: dict[str, Any], key: str, lo: float, hi: float, ctx: str) -> float:
    val = obj.get(key)
    if not _is_num(val):
        raise ConfigError(f"{ctx}.{key} must be a finite number in [{lo}, {hi}]")
    try:
        fval = float(val)
    except OverflowError:
        raise ConfigError(f"{ctx}.{key} numeric value out of float range") from None
    if not math.isfinite(fval) or not (lo <= fval <= hi):
        raise ConfigError(f"{ctx}.{key} must be a finite number in [{lo}, {hi}]")
    return fval


def _require_mac12(obj: dict[str, Any], key: str, ctx: str) -> str:
    val = obj.get(key)
    if val == "":
        return ""
    if not isinstance(val, str) or not MAC12_RE.fullmatch(val):
        raise ConfigError(f"{ctx}.{key} must be '' (auto-discover) or a 12-hex-digit MAC string")
    return val.upper()


def _require_ipv4(obj: dict[str, Any], key: str, ctx: str) -> str:
    val = obj.get(key)
    if not isinstance(val, str):
        raise ConfigError(f"{ctx}.{key} must be an IPv4 string")
    try:
        val.encode("ascii")
        addr = ipaddress.IPv4Address(val)
    except (UnicodeEncodeError, ipaddress.AddressValueError):
        raise ConfigError(f"{ctx}.{key} must be a valid IPv4 address (got {val!r})") from None
    if (
        addr.is_multicast
        or addr.is_unspecified
        or addr.is_loopback
        or addr.is_link_local
        or str(addr) == "255.255.255.255"
    ):
        raise ConfigError(f"{ctx}.{key} must be a unicast LAN IPv4 address (got {val!r})")
    return str(addr)


def _require_rgb(obj: dict[str, Any], key: str, ctx: str) -> list[int]:
    val = obj.get(key)
    if not isinstance(val, list) or len(val) != 3:
        raise ConfigError(f"{ctx}.{key} must be a 3-element [R, G, B] list")
    out: list[int] = []
    for idx, ch in enumerate(val):
        if not _is_int(ch) or not (0 <= ch <= 255):
            raise ConfigError(f"{ctx}.{key}[{idx}] must be an integer in [0, 255]")
        out.append(int(ch))
    return out


def _require_rgb_list(
    obj: dict[str, Any], key: str, min_len: int, max_len: int, ctx: str
) -> list[list[int]]:
    val = obj.get(key)
    if not isinstance(val, list) or not (min_len <= len(val) <= max_len):
        raise ConfigError(f"{ctx}.{key} must be a list of [{min_len}..{max_len}] [R, G, B] colors")
    out: list[list[int]] = []
    for idx, item in enumerate(val):
        if not isinstance(item, list) or len(item) != 3:
            raise ConfigError(f"{ctx}.{key}[{idx}] must be a 3-element [R, G, B] list")
        triplet: list[int] = []
        for cidx, ch in enumerate(item):
            if not _is_int(ch) or not (0 <= ch <= 255):
                raise ConfigError(f"{ctx}.{key}[{idx}][{cidx}] must be an integer in [0, 255]")
            triplet.append(int(ch))
        out.append(triplet)
    return out


def _parse_hhmm(raw: Any, ctx: str) -> int:
    if not isinstance(raw, str):
        raise ConfigError(f"{ctx} must be an HH:MM string")
    m = HHMM_RE.fullmatch(raw)
    if not m:
        raise ConfigError(f"{ctx} must be valid 24-hour HH:MM (got {raw!r})")
    return int(m.group(1)) * 60 + int(m.group(2))


def validate_config(raw: Any) -> dict[str, Any]:
    """Validate full bulb_config dictionary and normalize numeric fields."""
    if not isinstance(raw, dict):
        raise ConfigError("Root config must be a JSON object")

    tz_offset = _require_int_range(raw, "timezone_offset_mins", -720, 840, "root")

    alerts_raw = raw.get("alerts")
    if not isinstance(alerts_raw, dict):
        raise ConfigError("alerts must be a JSON object")

    normalized_alerts: dict[str, dict[str, Any]] = {}
    for name in REQUIRED_ALERTS:
        pat = alerts_raw.get(name)
        if not isinstance(pat, dict):
            raise ConfigError(f"alerts.{name} must be a JSON object")
        ctx = f"alerts.{name}"
        hue = _require_num_range(pat, "hue_deg", 0.0, 360.0, ctx)
        if hue >= 360.0:
            hue = 0.0
        normalized_alerts[name] = {
            "enabled": _require_bool(pat, "enabled", ctx),
            "hue_deg": hue,
            "sat_pct": _require_num_range(pat, "sat_pct", 0.0, 100.0, ctx),
            "blinks": _require_int_range(pat, "blinks", 1, 10, ctx),
            "high_pct": _require_num_range(pat, "high_pct", 10.0, 100.0, ctx),
            "low_pct": _require_num_range(pat, "low_pct", 1.0, 100.0, ctx),
            "on_ms": _require_int_range(pat, "on_ms", 400, 5000, ctx),
            "off_ms": _require_int_range(pat, "off_ms", 400, 5000, ctx),
            "double_tap": _require_bool(pat, "double_tap", ctx),
            "pause_ms": _require_int_range(pat, "pause_ms", 400, 5000, ctx),
        }

    sched_raw = raw.get("sleep_schedule")
    if not isinstance(sched_raw, dict):
        raise ConfigError("sleep_schedule must be a JSON object")
    sctx = "sleep_schedule"
    post_action = sched_raw.get("post_action")
    if not isinstance(post_action, str) or post_action not in POST_ACTION_ENUM:
        raise ConfigError(
            f"sleep_schedule.post_action must be one of {tuple(POST_ACTION_ENUM)}"
        )

    normalized_sched = {
        "enabled": _require_bool(sched_raw, "enabled", sctx),
        "tz_offset_mins": tz_offset,
        "reminder_min_of_day": _parse_hhmm(sched_raw.get("reminder_time"), f"{sctx}.reminder_time"),
        "quiet_start_min_of_day": _parse_hhmm(sched_raw.get("quiet_start"), f"{sctx}.quiet_start"),
        "quiet_end_min_of_day": _parse_hhmm(sched_raw.get("quiet_end"), f"{sctx}.quiet_end"),
        "mute_alerts_in_quiet_hours": _require_bool(
            sched_raw, "mute_alerts_in_quiet_hours", sctx
        ),
        "post_action": post_action,
        "warm_brightness_pct": _require_int_range(
            sched_raw, "warm_brightness_pct", 10, 100, sctx
        ),
        "warm_temp_pct": _require_int_range(sched_raw, "warm_temp_pct", 0, 100, sctx),
    }

    health_raw = raw.get("bulb_health")
    if not isinstance(health_raw, dict):
        raise ConfigError("bulb_health must be a JSON object")
    hctx = "bulb_health"
    max_on_raw = health_raw.get("max_continuous_on_mins")
    if not _is_int(max_on_raw) or (max_on_raw != 0 and not (15 <= max_on_raw <= 1440)):
        raise ConfigError(
            "bulb_health.max_continuous_on_mins must be 0 or an integer in [15, 1440]"
        )

    def_br_raw = health_raw.get("default_max_brightness_pct")
    if not _is_int(def_br_raw) or (def_br_raw != 0 and not (20 <= def_br_raw <= 100)):
        raise ConfigError(
            "bulb_health.default_max_brightness_pct must be 0 or an integer in [20, 100]"
        )

    normalized_health = {
        "enabled": _require_bool(health_raw, "enabled", hctx),
        "night_off_enabled": _require_bool(health_raw, "night_off_enabled", hctx),
        "night_off_min_of_day": _parse_hhmm(
            health_raw.get("night_off_time"), f"{hctx}.night_off_time"
        ),
        "morning_off_enabled": _require_bool(health_raw, "morning_off_enabled", hctx),
        "morning_off_min_of_day": _parse_hhmm(
            health_raw.get("morning_off_time"), f"{hctx}.morning_off_time"
        ),
        "max_continuous_on_mins": int(max_on_raw),
        "poll_interval_secs": _require_int_range(
            health_raw, "poll_interval_secs", 30, 3600, hctx
        ),
        "default_max_brightness_pct": int(def_br_raw),
    }

    if normalized_health["night_off_enabled"] and normalized_health["morning_off_enabled"]:
        n_min = normalized_health["night_off_min_of_day"]
        m_min = normalized_health["morning_off_min_of_day"]
        diff_mins = min((n_min - m_min) % 1440, (m_min - n_min) % 1440)
        if diff_mins < 2:
            raise ConfigError(
                "bulb_health.night_off_time and morning_off_time must be at least 2 minutes apart when both enabled"
            )

    strip_raw = raw.get("led_strip")
    if not isinstance(strip_raw, dict):
        raise ConfigError("led_strip must be a JSON object")
    expected_strip_keys = {
        "enabled",
        "mac",
        "default_ip",
        "wiring",
        "night_sleep_enabled",
        "night_start",
        "night_end",
        "night_rgb",
        "market_enabled",
        "market_weekdays_only",
        "market_morning_start",
        "market_morning_end",
        "market_evening_start",
        "market_evening_end",
        "market_red_threshold_pct",
        "market_red_rgb",
        "market_green_rgb",
        "party_enabled",
        "party_start",
        "party_end",
        "party_transition",
        "party_speed_delay",
        "party_colors",
    }
    extra_strip_keys = set(strip_raw.keys()) - expected_strip_keys
    if extra_strip_keys:
        raise ConfigError(f"led_strip contains unexpected keys: {sorted(extra_strip_keys)}")
    lctx = "led_strip"
    raw_wiring = strip_raw.get("wiring")
    if not isinstance(raw_wiring, str) or raw_wiring.upper() not in STRIP_WIRING_ENUM:
        raise ConfigError(
            f"led_strip.wiring must be one of {tuple(STRIP_WIRING_ENUM)}"
        )
    wiring = raw_wiring.upper()
    night_start = _parse_hhmm(strip_raw.get("night_start"), f"{lctx}.night_start")
    night_end = _parse_hhmm(strip_raw.get("night_end"), f"{lctx}.night_end")
    morning_start = _parse_hhmm(strip_raw.get("market_morning_start"), f"{lctx}.market_morning_start")
    morning_end = _parse_hhmm(strip_raw.get("market_morning_end"), f"{lctx}.market_morning_end")
    evening_start = _parse_hhmm(strip_raw.get("market_evening_start"), f"{lctx}.market_evening_start")
    evening_end = _parse_hhmm(strip_raw.get("market_evening_end"), f"{lctx}.market_evening_end")
    night_sleep_enabled = _require_bool(strip_raw, "night_sleep_enabled", lctx)
    market_enabled = _require_bool(strip_raw, "market_enabled", lctx)
    party_enabled = _require_bool(strip_raw, "party_enabled", lctx)
    party_start = _parse_hhmm(strip_raw.get("party_start"), f"{lctx}.party_start")
    party_end = _parse_hhmm(strip_raw.get("party_end"), f"{lctx}.party_end")
    raw_transition = strip_raw.get("party_transition")
    if not isinstance(raw_transition, str) or raw_transition.lower() not in STRIP_TRANSITION_ENUM:
        raise ConfigError(
            f"led_strip.party_transition must be one of {tuple(STRIP_TRANSITION_ENUM)}"
        )
    party_transition = raw_transition.lower()
    party_speed_delay = _require_int_range(strip_raw, "party_speed_delay", 1, 31, lctx)
    party_colors = _require_rgb_list(strip_raw, "party_colors", 2, 16, lctx)

    if night_sleep_enabled and night_start == night_end:
        raise ConfigError("led_strip.night_start and night_end cannot be equal when night_sleep_enabled")
    if market_enabled and morning_start >= morning_end:
        raise ConfigError(
            "led_strip.market_morning_start must be earlier than market_morning_end when market_enabled"
        )
    if market_enabled and evening_start >= evening_end:
        raise ConfigError(
            "led_strip.market_evening_start must be earlier than market_evening_end when market_enabled"
        )
    if party_enabled and party_start == party_end:
        raise ConfigError("led_strip.party_start and party_end cannot be equal when party_enabled")

    normalized_strip = {
        "enabled": _require_bool(strip_raw, "enabled", lctx),
        "mac": _require_mac12(strip_raw, "mac", lctx),
        "default_ip": _require_ipv4(strip_raw, "default_ip", lctx),
        "wiring": wiring,
        "night_sleep_enabled": night_sleep_enabled,
        "night_start_min_of_day": night_start,
        "night_end_min_of_day": night_end,
        "night_rgb": _require_rgb(strip_raw, "night_rgb", lctx),
        "market_enabled": market_enabled,
        "market_weekdays_only": _require_bool(strip_raw, "market_weekdays_only", lctx),
        "market_morning_start_min_of_day": morning_start,
        "market_morning_end_min_of_day": morning_end,
        "market_evening_start_min_of_day": evening_start,
        "market_evening_end_min_of_day": evening_end,
        "market_red_threshold_pct": _require_num_range(
            strip_raw, "market_red_threshold_pct", -20.0, 20.0, lctx
        ),
        "market_red_rgb": _require_rgb(strip_raw, "market_red_rgb", lctx),
        "market_green_rgb": _require_rgb(strip_raw, "market_green_rgb", lctx),
        "party_enabled": party_enabled,
        "party_start_min_of_day": party_start,
        "party_end_min_of_day": party_end,
        "party_transition": party_transition,
        "party_speed_delay": party_speed_delay,
        "party_colors": party_colors,
    }

    siren_raw = raw.get("midnight_siren")
    if not isinstance(siren_raw, dict):
        raise ConfigError("midnight_siren must be a JSON object")
    expected_siren_keys = {
        "enabled",
        "start_time",
        "duration_secs",
        "step_ms",
        "primary_hue_deg",
        "secondary_hue_deg",
        "sat_pct",
        "brightness_pct",
        "skip_if_off",
    }
    extra_siren_keys = set(siren_raw.keys()) - expected_siren_keys
    if extra_siren_keys:
        raise ConfigError(f"midnight_siren contains unexpected keys: {sorted(extra_siren_keys)}")
    mctx = "midnight_siren"
    normalized_siren = {
        "enabled": _require_bool(siren_raw, "enabled", mctx),
        "start_min_of_day": _parse_hhmm(siren_raw.get("start_time"), f"{mctx}.start_time"),
        "duration_secs": _require_int_range(siren_raw, "duration_secs", 5, 300, mctx),
        "step_ms": _require_int_range(siren_raw, "step_ms", 400, 2000, mctx),
        "primary_hue_deg": _require_int_range(siren_raw, "primary_hue_deg", 0, 359, mctx),
        "secondary_hue_deg": _require_int_range(siren_raw, "secondary_hue_deg", 0, 359, mctx),
        "sat_pct": _require_int_range(siren_raw, "sat_pct", 0, 100, mctx),
        "brightness_pct": _require_int_range(siren_raw, "brightness_pct", 10, 100, mctx),
        "skip_if_off": _require_bool(siren_raw, "skip_if_off", mctx),
    }

    return {
        "timezone_offset_mins": tz_offset,
        "alerts": normalized_alerts,
        "sleep_schedule": normalized_sched,
        "bulb_health": normalized_health,
        "led_strip": normalized_strip,
        "midnight_siren": normalized_siren,
    }


def _fmt_double(val: float) -> str:
    if val == 0.0:
        return "0.0"
    txt = f"{val:.4f}".rstrip("0").rstrip(".")
    return f"{txt}.0" if "." not in txt else txt


def _fmt_alert_initializer(pat: dict[str, Any]) -> str:
    return (
        "{\n"
        f"    {'true' if pat['enabled'] else 'false'},\n"
        f"    {_fmt_double(pat['hue_deg'])},\n"
        f"    {_fmt_double(pat['sat_pct'])},\n"
        f"    {pat['blinks']},\n"
        f"    {_fmt_double(pat['high_pct'])},\n"
        f"    {_fmt_double(pat['low_pct'])},\n"
        f"    {pat['on_ms']},\n"
        f"    {pat['off_ms']},\n"
        f"    {'true' if pat['double_tap'] else 'false'},\n"
        f"    {pat['pause_ms']},\n"
        "}"
    )


def _fmt_rgb_initializer(rgb: list[int]) -> str:
    return f"{{{rgb[0]}, {rgb[1]}, {rgb[2]}}}"


def render_header(cfg: dict[str, Any]) -> str:
    """Render deterministic C++17 bulb_config.h header text from validated config."""
    alerts = cfg["alerts"]
    sched = cfg["sleep_schedule"]
    health = cfg["bulb_health"]
    strip = cfg["led_strip"]
    siren = cfg["midnight_siren"]
    post_enum = POST_ACTION_ENUM[sched["post_action"]]

    lines = [
        "#pragma once",
        "",
        "// AUTO-GENERATED from bulb_config.json by tools/sync_config.py.",
        "// Edit bulb_config.json and run `python3 -B tools/sync_config.py` or `./flash.sh notifier`.",
        "",
        "#include <cstdint>",
        "",
        "namespace bulbcfg {",
        "",
        "struct RgbColor {",
        "  uint8_t r;",
        "  uint8_t g;",
        "  uint8_t b;",
        "  constexpr bool operator==(const RgbColor& other) const {",
        "    return r == other.r && g == other.g && b == other.b;",
        "  }",
        "  constexpr bool operator!=(const RgbColor& other) const { return !(*this == other); }",
        "};",
        "",
        "struct AlertPatternConfig {",
        "  bool enabled;",
        "  double hueDeg;",
        "  double satPct;",
        "  uint8_t blinks;",
        "  double highPct;",
        "  double lowPct;",
        "  uint16_t onMs;",
        "  uint16_t offMs;",
        "  bool doubleTap;",
        "  uint16_t pauseMs;",
        "};",
        "",
        "enum class SleepPostAction : uint8_t {",
        "  Remind = 0,",
        "  Dim = 1,",
        "  Off = 2,",
        "};",
        "",
        "struct SleepScheduleConfig {",
        "  bool enabled;",
        "  int16_t tzOffsetMins;",
        "  uint16_t reminderMinOfDay;",
        "  uint16_t quietStartMinOfDay;",
        "  uint16_t quietEndMinOfDay;",
        "  bool muteAlertsInQuietHours;",
        "  SleepPostAction postAction;",
        "  uint8_t warmBrightnessPct;",
        "  uint8_t warmTempPct;",
        "};",
        "",
        "struct BulbHealthConfig {",
        "  bool enabled;",
        "  bool nightOffEnabled;",
        "  uint16_t nightOffMinOfDay;",
        "  bool morningOffEnabled;",
        "  uint16_t morningOffMinOfDay;",
        "  uint16_t maxContinuousOnMins;",
        "  uint16_t pollIntervalSecs;",
        "  uint8_t defaultMaxBrightnessPct;",
        "};",
        "",
        "enum class StripWiring : uint8_t {",
        "  Rgb = 1,",
        "  Grb = 2,",
        "  Brg = 3,",
        "};",
        "",
        "enum class StripTransition : uint8_t {",
        "  Gradual = 0x3A,",
        "  Jump = 0x3B,",
        "  Strobe = 0x3C,",
        "};",
        "",
        "inline constexpr uint8_t kMaxPartyColors = 16U;",
        "",
        "struct LedStripConfig {",
        "  bool enabled;",
        "  const char* mac;",
        "  const char* defaultIp;",
        "  StripWiring wiring;",
        "  bool nightSleepEnabled;",
        "  uint16_t nightStartMinOfDay;",
        "  uint16_t nightEndMinOfDay;",
        "  RgbColor nightRgb;",
        "  bool marketEnabled;",
        "  bool marketWeekdaysOnly;",
        "  uint16_t marketMorningStartMinOfDay;",
        "  uint16_t marketMorningEndMinOfDay;",
        "  uint16_t marketEveningStartMinOfDay;",
        "  uint16_t marketEveningEndMinOfDay;",
        "  double marketRedThresholdPct;",
        "  RgbColor marketRedRgb;",
        "  RgbColor marketGreenRgb;",
        "  bool partyEnabled;",
        "  uint16_t partyStartMinOfDay;",
        "  uint16_t partyEndMinOfDay;",
        "  StripTransition partyTransition;",
        "  uint8_t partySpeedDelay;",
        "  uint8_t partyColorCount;",
        "  RgbColor partyColors[kMaxPartyColors];",
        "};",
        "",
        "struct MidnightSirenConfig {",
        "  bool enabled;",
        "  uint16_t startMinOfDay;",
        "  uint16_t durationSecs;",
        "  uint16_t stepMs;",
        "  uint16_t primaryHueDeg;",
        "  uint16_t secondaryHueDeg;",
        "  uint8_t satPct;",
        "  uint8_t brightnessPct;",
        "  bool skipIfOff;",
        "};",
        "",
        f"inline constexpr AlertPatternConfig kCalendar = {_fmt_alert_initializer(alerts['calendar'])};",
        "",
        f"inline constexpr AlertPatternConfig kGmail = {_fmt_alert_initializer(alerts['gmail'])};",
        "",
        f"inline constexpr AlertPatternConfig kDiscord = {_fmt_alert_initializer(alerts['discord'])};",
        "",
        f"inline constexpr AlertPatternConfig kSleep = {_fmt_alert_initializer(alerts['sleep'])};",
        "",
        "inline constexpr SleepScheduleConfig kSleepSchedule = {",
        f"    {'true' if sched['enabled'] else 'false'},",
        f"    {sched['tz_offset_mins']},",
        f"    {sched['reminder_min_of_day']},",
        f"    {sched['quiet_start_min_of_day']},",
        f"    {sched['quiet_end_min_of_day']},",
        f"    {'true' if sched['mute_alerts_in_quiet_hours'] else 'false'},",
        f"    {post_enum},",
        f"    {sched['warm_brightness_pct']},",
        f"    {sched['warm_temp_pct']},",
        "};",
        "",
        "inline constexpr BulbHealthConfig kBulbHealth = {",
        f"    {'true' if health['enabled'] else 'false'},",
        f"    {'true' if health['night_off_enabled'] else 'false'},",
        f"    {health['night_off_min_of_day']},",
        f"    {'true' if health['morning_off_enabled'] else 'false'},",
        f"    {health['morning_off_min_of_day']},",
        f"    {health['max_continuous_on_mins']},",
        f"    {health['poll_interval_secs']},",
        f"    {health['default_max_brightness_pct']},",
        "};",
        "",
        "inline constexpr LedStripConfig kLedStrip = {",
        f"    {'true' if strip['enabled'] else 'false'},",
        f"    \"{strip['mac']}\",",
        f"    \"{strip['default_ip']}\",",
        f"    {STRIP_WIRING_ENUM[strip['wiring']]},",
        f"    {'true' if strip['night_sleep_enabled'] else 'false'},",
        f"    {strip['night_start_min_of_day']},",
        f"    {strip['night_end_min_of_day']},",
        f"    {_fmt_rgb_initializer(strip['night_rgb'])},",
        f"    {'true' if strip['market_enabled'] else 'false'},",
        f"    {'true' if strip['market_weekdays_only'] else 'false'},",
        f"    {strip['market_morning_start_min_of_day']},",
        f"    {strip['market_morning_end_min_of_day']},",
        f"    {strip['market_evening_start_min_of_day']},",
        f"    {strip['market_evening_end_min_of_day']},",
        f"    {_fmt_double(strip['market_red_threshold_pct'])},",
        f"    {_fmt_rgb_initializer(strip['market_red_rgb'])},",
        f"    {_fmt_rgb_initializer(strip['market_green_rgb'])},",
        f"    {'true' if strip['party_enabled'] else 'false'},",
        f"    {strip['party_start_min_of_day']},",
        f"    {strip['party_end_min_of_day']},",
        f"    {STRIP_TRANSITION_ENUM[strip['party_transition']]},",
        f"    {strip['party_speed_delay']},",
        f"    {len(strip['party_colors'])},",
        "    {",
        *[
            f"        {_fmt_rgb_initializer(strip['party_colors'][i] if i < len(strip['party_colors']) else [0, 0, 0])},"
            for i in range(16)
        ],
        "    },",
        "};",
        "",
        "inline constexpr MidnightSirenConfig kMidnightSiren = {",
        f"    {'true' if siren['enabled'] else 'false'},",
        f"    {siren['start_min_of_day']},",
        f"    {siren['duration_secs']},",
        f"    {siren['step_ms']},",
        f"    {siren['primary_hue_deg']},",
        f"    {siren['secondary_hue_deg']},",
        f"    {siren['sat_pct']},",
        f"    {siren['brightness_pct']},",
        f"    {'true' if siren['skip_if_off'] else 'false'},",
        "};",
        "",
        "inline const AlertPatternConfig& patternByIndex(uint8_t idx) {",
        "  switch (idx) {",
        "    case 0:",
        "      return kCalendar;",
        "    case 1:",
        "      return kGmail;",
        "    case 2:",
        "      return kDiscord;",
        "    case 3:",
        "      return kSleep;",
        "    default:",
        "      return kCalendar;",
        "  }",
        "}",
        "",
        "}  // namespace bulbcfg",
        "",
    ]
    return "\n".join(lines)


def _reject_symlink(path: Path) -> None:
    if path.is_symlink():
        raise ConfigError(f"Refusing symlink path: {path}")


def _write_atomic(path: Path, content: str) -> None:
    _reject_symlink(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=".bulb_cfg.tmp.", dir=str(path.parent))
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as handle:
            handle.write(content)
        os.chmod(tmp_name, 0o644)
        os.replace(tmp_name, path)
    finally:
        if os.path.exists(tmp_name):
            os.unlink(tmp_name)


def load_validated_config(config_path: Path) -> dict[str, Any]:
    _reject_symlink(config_path)
    if not config_path.is_file():
        raise ConfigError(f"Config file not found: {config_path}")
    try:
        raw = json.loads(config_path.read_text(encoding="utf-8"))
    except json.JSONDecodeError as exc:
        raise ConfigError(f"Invalid JSON in {config_path}: {exc}") from exc
    return validate_config(raw)


def main(argv: list[str] | None = None) -> int:
    repo_root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(
        description="Validate bulb_config.json and sync esp_notifier/include/bulb_config.h."
    )
    parser.add_argument(
        "--config",
        type=Path,
        default=repo_root / "bulb_config.json",
        help="Path to bulb_config.json",
    )
    parser.add_argument(
        "--out",
        type=Path,
        default=repo_root / "esp_notifier" / "include" / "bulb_config.h",
        help="Output C++ header path",
    )
    parser.add_argument(
        "--check",
        action="store_true",
        help="Validate config and verify output header is up-to-date without writing.",
    )
    args = parser.parse_args(argv)

    try:
        cfg = load_validated_config(args.config)
        rendered = render_header(cfg)
        if args.check:
            _reject_symlink(args.out)
            if not args.out.is_file():
                raise ConfigError(f"Generated header missing: {args.out}")
            current = args.out.read_text(encoding="utf-8")
            if current != rendered:
                raise ConfigError(
                    f"{args.out} is out of sync with {args.config}; run `python3 -B tools/sync_config.py`"
                )
            print(f"OK: {args.out} matches {args.config}")
            return 0

        _write_atomic(args.out, rendered)
        print(f"OK: wrote {args.out} from {args.config}")
        return 0
    except ConfigError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
