#pragma once

#include <algorithm>
#include <cstdint>

#include "bulb_config.h"
#include "sleep_scheduler.h"

enum class HealthOffReason : uint8_t {
  None = 0,
  NightAutoOff = 1,
  MorningAutoOff = 2,
  MaxContinuousOn = 3,
};

/**
 * Pure C++17 bulb longevity and thermal-cooloff state machine.
 * Enforces scheduled night/morning soft-OFF and caps continuous-ON burn time.
 */
class BulbHealthPolicy {
 public:
  static const char* reasonToString(HealthOffReason reason) {
    switch (reason) {
      case HealthOffReason::NightAutoOff:
        return "night_auto_off";
      case HealthOffReason::MorningAutoOff:
        return "morning_auto_off";
      case HealthOffReason::MaxContinuousOn:
        return "max_continuous_on";
      case HealthOffReason::None:
      default:
        return "none";
    }
  }

  HealthOffReason peekScheduledOff(int64_t utcEpochSec,
                                   int16_t tzOffsetMins,
                                   const bulbcfg::BulbHealthConfig& cfg) const {
    if (!cfg.enabled || !SleepScheduler::isClockValid(utcEpochSec)) {
      return HealthOffReason::None;
    }
    int64_t scheduleDay = -1LL;
    if (cfg.nightOffEnabled &&
        SleepScheduler::isDailyTriggerDue(
            utcEpochSec, tzOffsetMins, cfg.nightOffMinOfDay, lastNightOffDay_, scheduleDay)) {
      return HealthOffReason::NightAutoOff;
    }
    if (cfg.morningOffEnabled &&
        SleepScheduler::isDailyTriggerDue(
            utcEpochSec, tzOffsetMins, cfg.morningOffMinOfDay, lastMorningOffDay_, scheduleDay)) {
      return HealthOffReason::MorningAutoOff;
    }
    return HealthOffReason::None;
  }

  void commitScheduledOff(HealthOffReason reason,
                          int64_t utcEpochSec,
                          int16_t tzOffsetMins,
                          const bulbcfg::BulbHealthConfig& cfg) {
    if (!cfg.enabled || !SleepScheduler::isClockValid(utcEpochSec)) {
      return;
    }
    if (reason == HealthOffReason::NightAutoOff && cfg.nightOffEnabled) {
      lastNightOffDay_ =
          SleepScheduler::computeScheduleDay(utcEpochSec, tzOffsetMins, cfg.nightOffMinOfDay);
    } else if (reason == HealthOffReason::MorningAutoOff && cfg.morningOffEnabled) {
      lastMorningOffDay_ =
          SleepScheduler::computeScheduleDay(utcEpochSec, tzOffsetMins, cfg.morningOffMinOfDay);
    }
  }

  HealthOffReason pollScheduledOff(int64_t utcEpochSec,
                                   int16_t tzOffsetMins,
                                   const bulbcfg::BulbHealthConfig& cfg) {
    const HealthOffReason due = peekScheduledOff(utcEpochSec, tzOffsetMins, cfg);
    if (due != HealthOffReason::None) {
      commitScheduledOff(due, utcEpochSec, tzOffsetMins, cfg);
    }
    return due;
  }

  HealthOffReason onPowerSample(bool isOn,
                                uint32_t nowMs,
                                const bulbcfg::BulbHealthConfig& cfg) {
    if (!cfg.enabled || cfg.maxContinuousOnMins == 0U || !isOn) {
      resetContinuousOn();
      return HealthOffReason::None;
    }
    if (!hasOnSample_) {
      hasOnSample_ = true;
      lastOnSampleMs_ = nowMs;
      onDurationMs_ = 0;
      return HealthOffReason::None;
    }
    uint32_t dtMs = static_cast<uint32_t>(nowMs - lastOnSampleMs_);
    lastOnSampleMs_ = nowMs;
    const uint32_t maxStepMs =
        std::max<uint32_t>(static_cast<uint32_t>(cfg.pollIntervalSecs) * 2000UL, 600000UL);
    if (dtMs > maxStepMs) {
      dtMs = maxStepMs;
    }
    onDurationMs_ += static_cast<uint64_t>(dtMs);
    const uint64_t limitMs = static_cast<uint64_t>(cfg.maxContinuousOnMins) * 60000ULL;
    if (onDurationMs_ >= limitMs) {
      // Keep tracking state at limitMs so caller only resets after turnOff() succeeds;
      // if turnOff() fails, onPollFailure() preserves accumulated time and next poll retries.
      onDurationMs_ = limitMs;
      return HealthOffReason::MaxContinuousOn;
    }
    return HealthOffReason::None;
  }

  void onPollFailure(uint32_t nowMs) {
    if (hasOnSample_) {
      lastOnSampleMs_ = nowMs;
    }
  }

  void resetContinuousOn() {
    hasOnSample_ = false;
    onDurationMs_ = 0;
    lastOnSampleMs_ = 0;
  }

  void resetOffSession() {
    resetContinuousOn();
    sessionBrightnessHandled_ = false;
  }

  void markSessionBrightnessHandled() { sessionBrightnessHandled_ = true; }

  bool isSessionBrightnessHandled() const { return sessionBrightnessHandled_; }

  bool evaluateDefaultBrightnessCap(bool isOn,
                                    bool hasBrightness,
                                    uint8_t currentBrightnessPct,
                                    const bulbcfg::BulbHealthConfig& cfg,
                                    uint8_t& outTargetPct) {
    outTargetPct = 0;
    if (!isOn) {
      sessionBrightnessHandled_ = false;
      return false;
    }
    if (!cfg.enabled || cfg.defaultMaxBrightnessPct == 0U ||
        cfg.defaultMaxBrightnessPct >= 100U) {
      return false;
    }
    if (sessionBrightnessHandled_ || !hasBrightness) {
      return false;
    }
    if (currentBrightnessPct > cfg.defaultMaxBrightnessPct) {
      // Do NOT mark handled until caller confirms clamp succeeded (retry-safe).
      outTargetPct = cfg.defaultMaxBrightnessPct;
      return true;
    }
    sessionBrightnessHandled_ = true;
    return false;
  }

  uint32_t continuousOnMins() const { return static_cast<uint32_t>(onDurationMs_ / 60000ULL); }

  bool isTrackingOn() const { return hasOnSample_; }

  bool hasNightOffFiredToday(int64_t utcEpochSec,
                             int16_t tzOffsetMins,
                             const bulbcfg::BulbHealthConfig& cfg) const {
    return cfg.enabled && cfg.nightOffEnabled &&
           SleepScheduler::hasTriggeredForCurrentDay(
               utcEpochSec, tzOffsetMins, cfg.nightOffMinOfDay, lastNightOffDay_);
  }

  bool hasMorningOffFiredToday(int64_t utcEpochSec,
                               int16_t tzOffsetMins,
                               const bulbcfg::BulbHealthConfig& cfg) const {
    return cfg.enabled && cfg.morningOffEnabled &&
           SleepScheduler::hasTriggeredForCurrentDay(
               utcEpochSec, tzOffsetMins, cfg.morningOffMinOfDay, lastMorningOffDay_);
  }

 private:
  int64_t lastNightOffDay_ = -1LL;
  int64_t lastMorningOffDay_ = -1LL;
  bool hasOnSample_ = false;
  bool sessionBrightnessHandled_ = false;
  uint32_t lastOnSampleMs_ = 0;
  uint64_t onDurationMs_ = 0;
};
