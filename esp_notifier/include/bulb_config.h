#pragma once

// AUTO-GENERATED from bulb_config.json by tools/sync_config.py.
// Edit bulb_config.json and run `python3 -B tools/sync_config.py` or `./flash.sh notifier`.

#include <cstdint>

namespace bulbcfg {

struct RgbColor {
  uint8_t r;
  uint8_t g;
  uint8_t b;
  constexpr bool operator==(const RgbColor& other) const {
    return r == other.r && g == other.g && b == other.b;
  }
  constexpr bool operator!=(const RgbColor& other) const { return !(*this == other); }
};

struct AlertPatternConfig {
  bool enabled;
  double hueDeg;
  double satPct;
  uint8_t blinks;
  double highPct;
  double lowPct;
  uint16_t onMs;
  uint16_t offMs;
  bool doubleTap;
  uint16_t pauseMs;
};

enum class SleepPostAction : uint8_t {
  Remind = 0,
  Dim = 1,
  Off = 2,
};

struct SleepScheduleConfig {
  bool enabled;
  int16_t tzOffsetMins;
  uint16_t reminderMinOfDay;
  uint16_t quietStartMinOfDay;
  uint16_t quietEndMinOfDay;
  bool muteAlertsInQuietHours;
  SleepPostAction postAction;
  uint8_t warmBrightnessPct;
  uint8_t warmTempPct;
};

struct BulbHealthConfig {
  bool enabled;
  bool nightOffEnabled;
  uint16_t nightOffMinOfDay;
  bool morningOffEnabled;
  uint16_t morningOffMinOfDay;
  uint16_t maxContinuousOnMins;
  uint16_t pollIntervalSecs;
  uint8_t defaultMaxBrightnessPct;
};

enum class StripWiring : uint8_t {
  Rgb = 1,
  Grb = 2,
  Brg = 3,
};

enum class StripTransition : uint8_t {
  Gradual = 0x3A,
  Jump = 0x3B,
  Strobe = 0x3C,
};

inline constexpr uint8_t kMaxPartyColors = 16U;

struct LedStripConfig {
  bool enabled;
  const char* mac;
  const char* defaultIp;
  StripWiring wiring;
  bool nightSleepEnabled;
  uint16_t nightStartMinOfDay;
  uint16_t nightEndMinOfDay;
  RgbColor nightRgb;
  bool marketEnabled;
  bool marketWeekdaysOnly;
  uint16_t marketMorningStartMinOfDay;
  uint16_t marketMorningEndMinOfDay;
  uint16_t marketEveningStartMinOfDay;
  uint16_t marketEveningEndMinOfDay;
  double marketRedThresholdPct;
  RgbColor marketRedRgb;
  RgbColor marketGreenRgb;
  bool partyEnabled;
  uint16_t partyStartMinOfDay;
  uint16_t partyEndMinOfDay;
  StripTransition partyTransition;
  uint8_t partySpeedDelay;
  uint8_t partyColorCount;
  RgbColor partyColors[kMaxPartyColors];
};

struct MidnightSirenConfig {
  bool enabled;
  uint16_t startMinOfDay;
  uint16_t durationSecs;
  uint16_t stepMs;
  uint16_t primaryHueDeg;
  uint16_t secondaryHueDeg;
  uint8_t satPct;
  uint8_t brightnessPct;
  bool skipIfOff;
};

inline constexpr AlertPatternConfig kCalendar = {
    true,
    225.0,
    100.0,
    3,
    100.0,
    10.0,
    650,
    450,
    false,
    900,
};

inline constexpr AlertPatternConfig kGmail = {
    true,
    0.0,
    100.0,
    3,
    100.0,
    10.0,
    450,
    450,
    false,
    900,
};

inline constexpr AlertPatternConfig kDiscord = {
    false,
    285.0,
    100.0,
    2,
    100.0,
    10.0,
    400,
    400,
    true,
    900,
};

inline constexpr AlertPatternConfig kSleep = {
    true,
    25.0,
    100.0,
    3,
    100.0,
    12.0,
    1100,
    600,
    false,
    900,
};

inline constexpr SleepScheduleConfig kSleepSchedule = {
    true,
    330,
    60,
    90,
    510,
    false,
    SleepPostAction::Dim,
    15,
    10,
};

inline constexpr BulbHealthConfig kBulbHealth = {
    true,
    true,
    90,
    true,
    510,
    240,
    300,
    70,
};

inline constexpr LedStripConfig kLedStrip = {
    true,
    "021122334404",
    "192.168.4.17",
    StripWiring::Grb,
    true,
    0,
    510,
    {26, 7, 0},
    true,
    true,
    555,
    630,
    1140,
    1200,
    0.0,
    {255, 0, 0},
    {0, 255, 0},
    true,
    1410,
    1425,
    StripTransition::Gradual,
    5,
    12,
    {
        {255, 0, 90},
        {255, 0, 200},
        {180, 0, 255},
        {90, 0, 255},
        {0, 60, 255},
        {0, 180, 255},
        {0, 255, 210},
        {0, 255, 90},
        {90, 255, 0},
        {255, 130, 0},
        {255, 45, 0},
        {255, 0, 25},
        {0, 0, 0},
        {0, 0, 0},
        {0, 0, 0},
        {0, 0, 0},
    },
};

inline constexpr MidnightSirenConfig kMidnightSiren = {
    true,
    1439,
    60,
    400,
    0,
    240,
    100,
    100,
    false,
};

inline const AlertPatternConfig& patternByIndex(uint8_t idx) {
  switch (idx) {
    case 0:
      return kCalendar;
    case 1:
      return kGmail;
    case 2:
      return kDiscord;
    case 3:
      return kSleep;
    default:
      return kCalendar;
  }
}

}  // namespace bulbcfg
