#pragma once

#include <cmath>
#include <cstdint>

#include "bulb_config.h"
#include "sleep_scheduler.h"

enum class StripMode : uint8_t {
  Off = 0,
  NightSleep = 1,
  MarketMorning = 2,
  MarketEvening = 3,
  Party = 4,
};

// Pure time-window schedule slot independent of Wipro bulb power state and live Yahoo quotes,
// so waving the Wipro Bulb ON/OFF during 00:00-08:30 NightSleep never triggers a slot change
// that prematurely kills an active user-toggled Strip Party override.
enum class StripScheduleSlot : uint8_t {
  IdleOff = 0,
  MarketMorning = 1,
  MarketEvening = 2,
  Party = 3,
  NightSleep = 4,
};

struct MarketSnapshot {
  bool valid = false;
  double changePct = 0.0;
  int64_t marketTs = 0;
};

struct StripTarget {
  StripMode mode = StripMode::Off;
  bool powerOn = false;
  bulbcfg::RgbColor rgb{0, 0, 0};
  bool isCustomPattern = false;
  uint8_t patternTransition = 0;
  uint8_t patternSpeedDelay = 0;

  constexpr bool operator==(const StripTarget& other) const {
    return mode == other.mode && powerOn == other.powerOn && rgb == other.rgb &&
           isCustomPattern == other.isCustomPattern &&
           patternTransition == other.patternTransition &&
           patternSpeedDelay == other.patternSpeedDelay;
  }
  constexpr bool operator!=(const StripTarget& other) const { return !(*this == other); }
};

class StripScheduler {
 public:
  static const char* modeToString(StripMode m) {
    switch (m) {
      case StripMode::NightSleep:
        return "night_sleep";
      case StripMode::MarketMorning:
        return "market_morning";
      case StripMode::MarketEvening:
        return "market_evening";
      case StripMode::Party:
        return "party";
      case StripMode::Off:
      default:
        return "off";
    }
  }

  static const char* slotToString(StripScheduleSlot s) {
    switch (s) {
      case StripScheduleSlot::NightSleep:
        return "night_sleep";
      case StripScheduleSlot::MarketMorning:
        return "market_morning";
      case StripScheduleSlot::MarketEvening:
        return "market_evening";
      case StripScheduleSlot::Party:
        return "party";
      case StripScheduleSlot::IdleOff:
      default:
        return "idle_off";
    }
  }

  // Returns 0=Sunday, 1=Monday, ..., 6=Saturday (Unix epoch 1970-01-01 was Thursday = 4).
  static uint8_t dayOfWeekFromLocalDay(int64_t localDay) {
    const int64_t mod = ((localDay % 7LL) + 7LL) % 7LL;
    return static_cast<uint8_t>((mod + 4LL) % 7LL);
  }

  static bool isWeekday(int64_t localDay) {
    const uint8_t dow = dayOfWeekFromLocalDay(localDay);
    return dow >= 1U && dow <= 5U;
  }

  static bool isInTimeWindow(uint16_t minOfDay, uint16_t startMin, uint16_t endMin) {
    if (startMin == endMin) {
      return false;
    }
    if (startMin < endMin) {
      return minOfDay >= startMin && minOfDay < endMin;
    }
    return minOfDay >= startMin || minOfDay < endMin;
  }

  static bool isMarketFreshForLocalDay(const MarketSnapshot& market,
                                       int16_t tzOffsetMins,
                                       int64_t expectedLocalDay) {
    if (!market.valid || !std::isfinite(market.changePct)) {
      return false;
    }
    uint16_t mktMin = 0;
    int64_t mktDay = 0;
    if (!SleepScheduler::toLocalMinAndDay(market.marketTs, tzOffsetMins, mktMin, mktDay)) {
      return false;
    }
    return mktDay == expectedLocalDay;
  }

  static constexpr int64_t kMaxMarketFutureSkewSec = 300LL;

  static bool shouldAcceptMarketUpdate(const MarketSnapshot& current,
                                       const MarketSnapshot& candidate,
                                       int64_t nowUtcSec = 0LL) {
    if (!candidate.valid || !std::isfinite(candidate.changePct) ||
        !SleepScheduler::isClockValid(candidate.marketTs)) {
      return false;
    }
    if (SleepScheduler::isClockValid(nowUtcSec) &&
        candidate.marketTs > nowUtcSec + kMaxMarketFutureSkewSec) {
      return false;
    }
    if (!current.valid || !SleepScheduler::isClockValid(current.marketTs)) {
      return true;
    }
    return candidate.marketTs >= current.marketTs;
  }

  static bool buildMarketSnapshot(double price,
                                  bool hasRegPct,
                                  double regPct,
                                  bool hasPrevClose,
                                  double prevClose,
                                  int64_t marketTs,
                                  MarketSnapshot& outSnap,
                                  double& outPrice) {
    if (!std::isfinite(price) || price <= 0.0 || !SleepScheduler::isClockValid(marketTs)) {
      return false;
    }
    double pct = 0.0;
    if (hasRegPct && std::isfinite(regPct)) {
      pct = regPct;
    } else if (hasPrevClose && std::isfinite(prevClose) && prevClose > 0.0) {
      pct = ((price - prevClose) / prevClose) * 100.0;
    } else {
      return false;
    }
    if (!std::isfinite(pct)) {
      return false;
    }
    const double roundedPrice = std::round(price * 100.0) / 100.0;
    double roundedPct = std::round(pct * 10000.0) / 10000.0;
    if (!std::isfinite(roundedPrice) || roundedPrice <= 0.0 || !std::isfinite(roundedPct)) {
      return false;
    }
    if (roundedPct == 0.0) {
      roundedPct = 0.0;
    }
    outPrice = roundedPrice;
    outSnap = MarketSnapshot{true, roundedPct, marketTs};
    return true;
  }

  static bool isNearMarketWindow(int64_t utcEpochSec,
                                 int16_t tzOffsetMins,
                                 const bulbcfg::LedStripConfig& cfg) {
    if (!cfg.enabled || !cfg.marketEnabled) {
      return false;
    }
    uint16_t minOfDay = 0;
    int64_t localDay = 0;
    if (!SleepScheduler::toLocalMinAndDay(utcEpochSec, tzOffsetMins, minOfDay, localDay)) {
      return false;
    }
    if (cfg.marketWeekdaysOnly && !isWeekday(localDay)) {
      return false;
    }
    auto inPadded = [minOfDay](uint16_t startMin, uint16_t endMin) -> bool {
      if (startMin >= endMin) {
        return isInTimeWindow(minOfDay, startMin, endMin);
      }
      const int32_t lo = static_cast<int32_t>(startMin) - 10;
      const int32_t hi = static_cast<int32_t>(endMin) + 5;
      return static_cast<int32_t>(minOfDay) >= (lo < 0 ? 0 : lo) &&
             static_cast<int32_t>(minOfDay) < (hi > 1440 ? 1440 : hi);
    };
    return inPadded(cfg.marketMorningStartMinOfDay, cfg.marketMorningEndMinOfDay) ||
           inPadded(cfg.marketEveningStartMinOfDay, cfg.marketEveningEndMinOfDay);
  }

  // Pure time-window schedule slot computed strictly from (utcEpochSec, tzOffsetMins, cfg),
  // completely independent of bulbStateKnown, bulbIsOn, and market quotes.
  static StripScheduleSlot evaluateSlot(int64_t utcEpochSec,
                                        int16_t tzOffsetMins,
                                        const bulbcfg::LedStripConfig& cfg) {
    if (!cfg.enabled) {
      return StripScheduleSlot::IdleOff;
    }
    uint16_t minOfDay = 0;
    int64_t localDay = 0;
    if (!SleepScheduler::toLocalMinAndDay(utcEpochSec, tzOffsetMins, minOfDay, localDay)) {
      return StripScheduleSlot::IdleOff;
    }
    if (cfg.marketEnabled && (!cfg.marketWeekdaysOnly || isWeekday(localDay))) {
      if (isInTimeWindow(minOfDay, cfg.marketMorningStartMinOfDay, cfg.marketMorningEndMinOfDay)) {
        return StripScheduleSlot::MarketMorning;
      }
      if (isInTimeWindow(minOfDay, cfg.marketEveningStartMinOfDay, cfg.marketEveningEndMinOfDay)) {
        return StripScheduleSlot::MarketEvening;
      }
    }
    if (cfg.partyEnabled && cfg.partyColorCount >= 2U &&
        isInTimeWindow(minOfDay, cfg.partyStartMinOfDay, cfg.partyEndMinOfDay)) {
      return StripScheduleSlot::Party;
    }
    if (cfg.nightSleepEnabled &&
        isInTimeWindow(minOfDay, cfg.nightStartMinOfDay, cfg.nightEndMinOfDay)) {
      return StripScheduleSlot::NightSleep;
    }
    return StripScheduleSlot::IdleOff;
  }

  static StripTarget evaluate(int64_t utcEpochSec,
                              int16_t tzOffsetMins,
                              bool bulbStateKnown,
                              bool bulbIsOn,
                              const MarketSnapshot& market,
                              const bulbcfg::LedStripConfig& cfg) {
    if (!cfg.enabled) {
      return StripTarget{};
    }
    uint16_t minOfDay = 0;
    int64_t localDay = 0;
    if (!SleepScheduler::toLocalMinAndDay(utcEpochSec, tzOffsetMins, minOfDay, localDay)) {
      return StripTarget{};
    }

    if (cfg.marketEnabled && (!cfg.marketWeekdaysOnly || isWeekday(localDay))) {
      const bool inMorning = isInTimeWindow(
          minOfDay, cfg.marketMorningStartMinOfDay, cfg.marketMorningEndMinOfDay);
      const bool inEvening = !inMorning && isInTimeWindow(
                                               minOfDay,
                                               cfg.marketEveningStartMinOfDay,
                                               cfg.marketEveningEndMinOfDay);
      if (inMorning || inEvening) {
        if (!isMarketFreshForLocalDay(market, tzOffsetMins, localDay)) {
          return StripTarget{};
        }
        const bool isRed = (market.changePct < cfg.marketRedThresholdPct);
        return StripTarget{
            inMorning ? StripMode::MarketMorning : StripMode::MarketEvening,
            true,
            isRed ? cfg.marketRedRgb : cfg.marketGreenRgb,
        };
      }
    }

    if (cfg.partyEnabled && cfg.partyColorCount >= 2U &&
        isInTimeWindow(minOfDay, cfg.partyStartMinOfDay, cfg.partyEndMinOfDay)) {
      return StripTarget{
          StripMode::Party,
          true,
          cfg.partyColors[0],
          true,
          static_cast<uint8_t>(cfg.partyTransition),
          cfg.partySpeedDelay,
      };
    }

    if (cfg.nightSleepEnabled &&
        isInTimeWindow(minOfDay, cfg.nightStartMinOfDay, cfg.nightEndMinOfDay)) {
      if (bulbStateKnown && !bulbIsOn) {
        return StripTarget{
            StripMode::NightSleep,
            true,
            cfg.nightRgb,
        };
      }
      return StripTarget{};
    }

    return StripTarget{};
  }
};

/**
 * Slot-aware manual override policy for Magic Home LED Strip:
 *  - Preserves an exact timed hold (`300s` default) for interactive CLI commands
 *    (`strip on|off|rgb|test`) regardless of schedule boundaries.
 *  - For bedside hover gestures & `strip_party` / `strip party|toggle`:
 *      1) Enforces a `>= 15m` minimum hold floor across near-boundary toggles so toggling
 *         at `23:55` or `08:25` is not undone minutes later at the adjacent boundary.
 *      2) Releases automatically when `currentSlot != latchedSlot` (e.g. `STRIP OFF` at
 *         `02:00` releases at `08:30` `IdleOff` so `09:15` SENSEX runs normally, and
 *         `STRIP OFF` at `15:35` releases at `19:00` `MarketEvening`).
 *      3) Guards unsynced boot clocks (`!isClockValid`): defers latching `latchedSlot`
 *         until the first valid clock sample so NTP/HTTPS sync never causes a false
 *         slot-mismatch release, while bounding hold time with a `4h` Party thermal cap
 *         or `8.5h` unsynced-clock fallback cap.
 */
class StripOverridePolicy {
 public:
  static constexpr uint32_t kCliTimedHoldMs = 300000UL;          // 300s (5m) CLI hold
  static constexpr uint32_t kMinSlotHoldMs = 900000UL;           // 15m min-hold floor
  static constexpr uint32_t kPartyThermalCapMs = 14400000UL;     // 4h Party thermal cap
  static constexpr uint32_t kUnsyncedFallbackCapMs = 30600000UL; // 8.5h unsynced-clock / OFF cap

  void reset() {
    active_ = false;
    slotAware_ = false;
    slotLatched_ = false;
    partyOn_ = false;
    latchedSlot_ = StripScheduleSlot::IdleOff;
    startMs_ = 0U;
    maxDurationMs_ = 0U;
  }

  void armTimed(uint32_t nowMs, uint32_t durationMs = kCliTimedHoldMs) {
    active_ = true;
    slotAware_ = false;
    slotLatched_ = false;
    partyOn_ = false;
    latchedSlot_ = StripScheduleSlot::IdleOff;
    startMs_ = nowMs;
    maxDurationMs_ = durationMs;
  }

  void armSlotAware(uint32_t nowMs,
                    bool partyOn,
                    int64_t utcEpochSec,
                    int16_t tzOffsetMins,
                    const bulbcfg::LedStripConfig& cfg) {
    active_ = true;
    slotAware_ = true;
    partyOn_ = partyOn;
    startMs_ = nowMs;
    maxDurationMs_ = partyOn ? kPartyThermalCapMs : kUnsyncedFallbackCapMs;
    if (SleepScheduler::isClockValid(utcEpochSec)) {
      slotLatched_ = true;
      latchedSlot_ = StripScheduler::evaluateSlot(utcEpochSec, tzOffsetMins, cfg);
    } else {
      slotLatched_ = false;
      latchedSlot_ = StripScheduleSlot::IdleOff;
    }
  }

  bool isActive() const { return active_; }
  bool isSlotAware() const { return active_ && slotAware_; }
  bool isSlotLatched() const { return active_ && slotAware_ && slotLatched_; }
  bool isPartyOn() const { return active_ && partyOn_; }
  StripScheduleSlot latchedSlot() const { return latchedSlot_; }
  uint32_t maxDurationMs() const { return active_ ? maxDurationMs_ : 0U; }

  // Updates boot clock latch if needed and checks whether the override should release now.
  // Returns true (and resets active state) when expired/released.
  bool pollRelease(uint32_t nowMs,
                   int64_t utcEpochSec,
                   int16_t tzOffsetMins,
                   const bulbcfg::LedStripConfig& cfg) {
    if (!active_) {
      return false;
    }
    const uint32_t elapsedMs = static_cast<uint32_t>(nowMs - startMs_);
    if (elapsedMs >= maxDurationMs_) {
      reset();
      return true;
    }
    if (!slotAware_) {
      return false;
    }
    if (!SleepScheduler::isClockValid(utcEpochSec)) {
      return false;
    }
    const StripScheduleSlot currentSlot =
        StripScheduler::evaluateSlot(utcEpochSec, tzOffsetMins, cfg);
    if (!slotLatched_) {
      slotLatched_ = true;
      latchedSlot_ = currentSlot;
      return false;
    }
    if (elapsedMs < kMinSlotHoldMs) {
      return false;
    }
    if (currentSlot != latchedSlot_) {
      reset();
      return true;
    }
    return false;
  }

  uint32_t remainingMaxCapSec(uint32_t nowMs) const {
    if (!active_) {
      return 0UL;
    }
    const uint32_t elapsed = static_cast<uint32_t>(nowMs - startMs_);
    if (elapsed >= maxDurationMs_) {
      return 0UL;
    }
    return (maxDurationMs_ - elapsed) / 1000UL;
  }

 private:
  bool active_ = false;
  bool slotAware_ = false;
  bool slotLatched_ = false;
  bool partyOn_ = false;
  StripScheduleSlot latchedSlot_ = StripScheduleSlot::IdleOff;
  uint32_t startMs_ = 0U;
  uint32_t maxDurationMs_ = 0U;
};
