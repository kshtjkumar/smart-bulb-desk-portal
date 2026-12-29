#pragma once

#include <algorithm>
#include <cstdint>

enum class PortalMode : uint8_t {
  STATUS_VIEW = 0,
  COLOR_MODE = 1,
  BRIGHTNESS_MODE = 2,
  ALERT_ACTIVE = 3,
};

/**
 * Live or partial visual state decoded from Tuya DP_QUERY / unsolicited CMD_STATUS frames.
 */
struct ObservedBulbVisualState {
  bool hasMode = false;
  bool isWhiteMode = false;
  bool isColourMode = false;
  bool hasWhiteBrightness = false;
  int whiteBrightnessPct = 70;
  bool hasWhiteTemp = false;
  int whiteTempPct = 50;
  bool hasHsv = false;
  int hueDeg = 0;
  int satPct = 100;
  int hsvBrightnessPct = 70;

  bool hasAny() const {
    return hasMode || hasWhiteBrightness || hasWhiteTemp || hasHsv;
  }

  void mergeFrom(const ObservedBulbVisualState& newer) {
    if (newer.hasMode) {
      hasMode = true;
      isWhiteMode = newer.isWhiteMode;
      isColourMode = newer.isColourMode;
    } else if (newer.hasHsv != (newer.hasWhiteBrightness || newer.hasWhiteTemp)) {
      if (hasMode) {
        isColourMode = newer.hasHsv;
        isWhiteMode = !newer.hasHsv;
      }
      if (newer.hasHsv) {
        hasWhiteBrightness = false;
        hasWhiteTemp = false;
      } else {
        hasHsv = false;
      }
    }
    if (newer.hasWhiteBrightness) {
      hasWhiteBrightness = true;
      whiteBrightnessPct = newer.whiteBrightnessPct;
    }
    if (newer.hasWhiteTemp) {
      hasWhiteTemp = true;
      whiteTempPct = newer.whiteTempPct;
    }
    if (newer.hasHsv) {
      hasHsv = true;
      hueDeg = newer.hueDeg;
      satPct = newer.satPct;
      hsvBrightnessPct = newer.hsvBrightnessPct;
    }
  }
};

/**
 * Self-contained Desk Portal knob & button state machine.
 *
 * - Screen asleep -> 1st press wakes OLED into STATUS_VIEW ("see whats on") without altering bulb.
 * - STATUS_VIEW: view-only status screen (knob rotation locked against accidental bumps).
 *   Short press enters COLOR_MODE.
 * - COLOR_MODE: rotation steps Hue 0..359 deg (step 6 deg, wrapping).
 *   Short press selects/locks Color and enters BRIGHTNESS_MODE.
 * - BRIGHTNESS_MODE: rotation steps Brightness 10..100% (step 5%, clamped) for Color or White.
 *   Short press locks Brightness and returns to STATUS_VIEW.
 * - ALERT_ACTIVE: any press sets dismiss flag and exits alert mode immediately.
 * - Double click (2 taps): Cool Daylight White / "Tube Light" (70% brightness, 100% cool temp ~6500K).
 * - Triple click (3 taps): Warm Cozy Light (70% brightness, 0% warm temp ~2700K).
 * - Physical long press (>= 1500ms hold): sets powerToggleRequested_ to toggle Bulb ON/OFF.
 * - Rate limiter enforces >= 80ms between emitted bulb updates while coalescing
 *   rapid rotations via a pending dirty flag (or immediate emission via forceFlush).
 */
class PortalStateMachine {
 public:
  static constexpr int kHueStepDeg = 6;
  static constexpr int kBrightnessStepPct = 5;
  static constexpr int kMinBrightnessPct = 10;
  static constexpr int kMaxBrightnessPct = 100;
  static constexpr int kResetBrightnessPct = 70;
  static constexpr int kTubeWhiteTempPct = 100;
  static constexpr int kWarmLightTempPct = 0;
  static constexpr int kResetTempPct = 50;
  static constexpr uint32_t kLongPressMs = 1500;
  static constexpr uint32_t kMultiClickWindowMs = 350;
  static constexpr uint32_t kDebounceMs = 30;
  static constexpr uint32_t kMinEmitIntervalMs = 80;

  PortalMode mode() const { return mode_; }
  int hueDeg() const { return hueDeg_; }
  int satPct() const { return satPct_; }
  int brightnessPct() const { return brightnessPct_; }
  int tempPct() const { return tempPct_; }
  bool isHueLocked() const { return hueLocked_; }
  bool isWarmWhite() const { return warmWhite_; }
  bool isTubeWhite() const { return warmWhite_ && tempPct_ >= 50; }
  bool isCozyWarmLight() const { return warmWhite_ && tempPct_ < 50; }
  bool isScreenAwake() const { return screenAwake_; }
  bool isDirty() const { return dirty_; }
  bool isForceFlushPending() const { return forceFlushPending_; }
  uint32_t stateRev() const { return stateRev_; }
  uint32_t uiRev() const { return uiRev_; }
  bool isDismissRequested() const { return dismissRequested_; }
  bool isPowerToggleRequested() const { return powerToggleRequested_; }

  void setScreenAwake(bool awake) {
    if (screenAwake_ != awake) {
      screenAwake_ = awake;
      ++uiRev_;
    }
    if (!awake && mode_ != PortalMode::ALERT_ACTIVE) {
      hueLocked_ = false;
      mode_ = PortalMode::STATUS_VIEW;
    }
  }

  bool consumeDismissRequested() {
    bool was = dismissRequested_;
    dismissRequested_ = false;
    return was;
  }

  bool consumePowerToggleRequested() {
    bool was = powerToggleRequested_;
    powerToggleRequested_ = false;
    return was;
  }

  void clearPendingEmit() {
    dirty_ = false;
    forceFlushPending_ = false;
  }

  void enterAlert() {
    if (mode_ != PortalMode::ALERT_ACTIVE) {
      preAlertMode_ = mode_;
      mode_ = PortalMode::ALERT_ACTIVE;
    }
    dismissRequested_ = false;
    clickCount_ = 0U;
    pressStartedWhileAsleep_ = false;
    ++uiRev_;
  }

  void exitAlert() {
    if (mode_ == PortalMode::ALERT_ACTIVE) {
      mode_ = preAlertMode_;
    }
    dismissRequested_ = false;
    ++uiRev_;
  }

  void onRotate(int steps, uint32_t nowMs) {
    if (steps == 0 || mode_ == PortalMode::ALERT_ACTIVE || mode_ == PortalMode::STATUS_VIEW) {
      return;
    }
    if (mode_ == PortalMode::COLOR_MODE) {
      warmWhite_ = false;
      hueLocked_ = false;
      const int64_t delta = static_cast<int64_t>(steps) * static_cast<int64_t>(kHueStepDeg);
      const int64_t wrapped =
          ((static_cast<int64_t>(hueDeg_) + delta) % 360LL + 360LL) % 360LL;
      hueDeg_ = static_cast<int>(wrapped);
    } else if (mode_ == PortalMode::BRIGHTNESS_MODE) {
      const int64_t nextBr =
          static_cast<int64_t>(brightnessPct_) +
          static_cast<int64_t>(steps) * static_cast<int64_t>(kBrightnessStepPct);
      brightnessPct_ = static_cast<int>(
          std::max<int64_t>(kMinBrightnessPct, std::min<int64_t>(kMaxBrightnessPct, nextBr)));
    }
    dirty_ = true;
    ++stateRev_;
    ++uiRev_;
    lastInputMs_ = nowMs;
  }

  void onShortPress(uint32_t nowMs) {
    lastInputMs_ = nowMs;
    screenAwake_ = true;
    ++uiRev_;
    if (mode_ == PortalMode::ALERT_ACTIVE) {
      dismissRequested_ = true;
      mode_ = preAlertMode_;
      return;
    }
    if (mode_ == PortalMode::STATUS_VIEW) {
      hueLocked_ = false;
      mode_ = PortalMode::COLOR_MODE;
    } else if (mode_ == PortalMode::COLOR_MODE) {
      hueLocked_ = true;
      mode_ = PortalMode::BRIGHTNESS_MODE;
    } else {
      hueLocked_ = false;
      mode_ = PortalMode::STATUS_VIEW;
    }
  }

  // Cool Daylight White ("Tube Light", 70% brightness, 100% cool temp ~6500K)
  void onDoublePress(uint32_t nowMs) {
    applyWhitePreset(kResetBrightnessPct, kTubeWhiteTempPct, nowMs);
  }

  // Warm Cozy Light (70% brightness, 0% warm temp ~2700K)
  void onTriplePress(uint32_t nowMs) {
    applyWhitePreset(kResetBrightnessPct, kWarmLightTempPct, nowMs);
  }

  // HTTP / legacy reset alias (neutral warm white 70% brightness, 50% temp)
  void onLongPress(uint32_t nowMs) {
    applyWhitePreset(kResetBrightnessPct, kResetTempPct, nowMs);
  }

  // Physical knob long press (>= 1500ms): request bulb ON/OFF toggle (or dismiss active alert)
  void onPowerToggle(uint32_t nowMs) {
    lastInputMs_ = nowMs;
    screenAwake_ = true;
    ++uiRev_;
    if (mode_ == PortalMode::ALERT_ACTIVE) {
      dismissRequested_ = true;
      mode_ = preAlertMode_;
      return;
    }
    powerToggleRequested_ = true;
  }

  void setHsv(int hueDeg, int satPct, int brightnessPct, uint32_t nowMs) {
    if (mode_ == PortalMode::ALERT_ACTIVE) {
      return;
    }
    screenAwake_ = true;
    warmWhite_ = false;
    hueDeg_ = wrapHue(hueDeg);
    satPct_ = clampInt(satPct, 0, 100);
    brightnessPct_ = clampInt(brightnessPct, kMinBrightnessPct, kMaxBrightnessPct);
    dirty_ = true;
    forceFlushPending_ = true;
    ++stateRev_;
    ++uiRev_;
    forceFlushRev_ = stateRev_;
    lastInputMs_ = nowMs;
  }

  void setWhite(int brightnessPct, int tempPct, uint32_t nowMs) {
    applyWhitePreset(brightnessPct, tempPct, nowMs, false);
  }

  /**
   * Passively syncs observed bulb visual state (from DP_QUERY or unsolicited CMD_STATUS)
   * without setting dirty_/forceFlushPending_, waking a sleeping OLED, or interrupting
   * active ALERT_ACTIVE / pending user edits. Returns true if visible state changed.
   */
  bool syncFromObservedBulb(const ObservedBulbVisualState& obs) {
    if (!obs.hasAny() || dirty_ || forceFlushPending_ || mode_ == PortalMode::ALERT_ACTIVE) {
      return false;
    }
    bool nextWarmWhite = warmWhite_;
    int nextHue = hueDeg_;
    int nextSat = satPct_;
    int nextBr = brightnessPct_;
    int nextTemp = tempPct_;

    if (obs.hasHsv) {
      nextHue = wrapHue(obs.hueDeg);
      nextSat = clampInt(obs.satPct, 0, 100);
    }
    if (obs.hasWhiteTemp) {
      nextTemp = clampInt(obs.whiteTempPct, 0, 100);
    }

    if (obs.hasMode) {
      if (obs.isWhiteMode) {
        nextWarmWhite = true;
      } else if (obs.isColourMode) {
        nextWarmWhite = false;
      }
    } else if (obs.hasHsv != (obs.hasWhiteBrightness || obs.hasWhiteTemp)) {
      nextWarmWhite = !obs.hasHsv;
    }

    if (!obs.hasMode || obs.isWhiteMode || obs.isColourMode) {
      if (nextWarmWhite && obs.hasWhiteBrightness) {
        nextBr = clampInt(obs.whiteBrightnessPct, kMinBrightnessPct, kMaxBrightnessPct);
      } else if (!nextWarmWhite && obs.hasHsv) {
        nextBr = clampInt(obs.hsvBrightnessPct, kMinBrightnessPct, kMaxBrightnessPct);
      }
    }

    const bool changed = (nextWarmWhite != warmWhite_) || (nextHue != hueDeg_) ||
                         (nextSat != satPct_) || (nextBr != brightnessPct_) ||
                         (nextTemp != tempPct_);
    if (!changed) {
      return false;
    }
    warmWhite_ = nextWarmWhite;
    hueDeg_ = nextHue;
    satPct_ = nextSat;
    brightnessPct_ = nextBr;
    tempPct_ = nextTemp;
    ++uiRev_;
    return true;
  }

  uint32_t packPersistentVisualState() const {
    const uint32_t h = static_cast<uint32_t>(wrapHue(hueDeg_)) & 0x1FFU;
    const uint32_t s = static_cast<uint32_t>(clampInt(satPct_, 0, 100)) & 0x7FU;
    const uint32_t b =
        static_cast<uint32_t>(clampInt(brightnessPct_, kMinBrightnessPct, kMaxBrightnessPct)) &
        0x7FU;
    const uint32_t t = static_cast<uint32_t>(clampInt(tempPct_, 0, 100)) & 0x7FU;
    const uint32_t w = warmWhite_ ? 1U : 0U;
    return (1U << 31U) | (w << 30U) | (t << 23U) | (b << 16U) | (s << 9U) | h;
  }

  bool restorePersistentVisualState(uint32_t packed) {
    if (((packed >> 31U) & 1U) == 0U || dirty_ || forceFlushPending_ ||
        mode_ == PortalMode::ALERT_ACTIVE) {
      return false;
    }
    const uint32_t h = packed & 0x1FFU;
    const uint32_t s = (packed >> 9U) & 0x7FU;
    const uint32_t b = (packed >> 16U) & 0x7FU;
    const uint32_t t = (packed >> 23U) & 0x7FU;
    const bool w = ((packed >> 30U) & 1U) != 0U;
    if (h >= 360U || s > 100U || b < static_cast<uint32_t>(kMinBrightnessPct) ||
        b > static_cast<uint32_t>(kMaxBrightnessPct) || t > 100U) {
      return false;
    }
    warmWhite_ = w;
    hueDeg_ = static_cast<int>(h);
    satPct_ = static_cast<int>(s);
    brightnessPct_ = static_cast<int>(b);
    tempPct_ = static_cast<int>(t);
    ++uiRev_;
    return true;
  }

  /**
   * Non-mutating check whether a pending bulb update is eligible to transmit now.
   * Call markBulbUpdateEmitted(nowMs) only after the bulb write succeeds so failed
   * transmits are preserved for retry instead of silently dropped.
   */
  bool canEmitBulbUpdate(uint32_t nowMs, bool forceFlush = false) const {
    if (!dirty_) {
      return false;
    }
    const bool intervalElapsed =
        !hasEmittedOnce_ ||
        static_cast<uint32_t>(nowMs - lastEmitMs_) >= kMinEmitIntervalMs;
    return forceFlush || forceFlushPending_ || intervalElapsed;
  }

  void markBulbUpdateEmitted(uint32_t nowMs) {
    dirty_ = false;
    forceFlushPending_ = false;
    hasEmittedOnce_ = true;
    lastEmitMs_ = nowMs;
  }

  void recordBulbEmitTimestampOnly(uint32_t nowMs, uint32_t sentRev) {
    if (forceFlushPending_ &&
        static_cast<int32_t>(sentRev - forceFlushRev_) >= 0) {
      forceFlushPending_ = false;
    }
    hasEmittedOnce_ = true;
    lastEmitMs_ = nowMs;
  }

  /**
   * Returns true if a pending bulb update should be transmitted right now and
   * marks it emitted. Prefer canEmitBulbUpdate() + markBulbUpdateEmitted() when
   * transport failure should retain the pending update for retry.
   */
  bool shouldEmitBulbUpdate(uint32_t nowMs, bool forceFlush = false) {
    if (!canEmitBulbUpdate(nowMs, forceFlush)) {
      return false;
    }
    markBulbUpdateEmitted(nowMs);
    return true;
  }

  /**
   * Debounced physical switch tracker for M274 / KY-040 / EC11 hardware integration:
   * - 1st press when screen asleep: wakes OLED into STATUS_VIEW ("see whats on") without mode jump
   * - Single click when screen awake (after 350ms multi-click window, or instant in ALERT_ACTIVE):
   *   cycles STATUS_VIEW -> COLOR_MODE -> BRIGHTNESS_MODE -> STATUS_VIEW
   * - Double click (2 taps within 350ms gap): onDoublePress() -> Cool Tube White (70%, temp=100%)
   * - Triple click (3 taps within 350ms gaps): onTriplePress() -> Warm Cozy Light (70%, temp=0%)
   * - Long press (>= 1500ms hold): onPowerToggle() -> Bulb ON/OFF (or dismiss alert)
   * Call on every loop tick with active-high `pressed` state.
   */
  void pollButton(bool pressed, uint32_t nowMs) {
    if (pressed != rawButtonState_) {
      rawButtonState_ = pressed;
      lastRawChangeMs_ = nowMs;
    }
    if (static_cast<uint32_t>(nowMs - lastRawChangeMs_) >= kDebounceMs &&
        pressed != debouncedPressed_) {
      debouncedPressed_ = pressed;
      if (debouncedPressed_) {
        pressStartMs_ = nowMs;
        longPressTriggered_ = false;
        if (clickCount_ > 0U &&
            static_cast<uint32_t>(pressStartMs_ - lastClickReleaseMs_) > kMultiClickWindowMs) {
          dispatchPendingClicks(pressStartMs_);
        }
        if (clickCount_ == 0U) {
          pressStartedWhileAsleep_ = !screenAwake_;
        }
        if (!screenAwake_) {
          screenAwake_ = true;
          if (mode_ != PortalMode::ALERT_ACTIVE) {
            hueLocked_ = false;
            mode_ = PortalMode::STATUS_VIEW;
          }
        }
        lastInputMs_ = nowMs;
        ++uiRev_;
      } else if (!longPressTriggered_) {
        if (mode_ == PortalMode::ALERT_ACTIVE) {
          clickCount_ = 0U;
          pressStartedWhileAsleep_ = false;
          onShortPress(nowMs);
        } else {
          ++clickCount_;
          lastClickReleaseMs_ = nowMs;
          if (clickCount_ >= 3U) {
            clickCount_ = 0U;
            pressStartedWhileAsleep_ = false;
            onTriplePress(nowMs);
          }
        }
      }
    }
    if (debouncedPressed_ && rawButtonState_ && !longPressTriggered_ &&
        static_cast<uint32_t>(nowMs - pressStartMs_) >= kLongPressMs) {
      longPressTriggered_ = true;
      clickCount_ = 0U;
      pressStartedWhileAsleep_ = false;
      onPowerToggle(nowMs);
    }
    const uint32_t sinceRelease = static_cast<uint32_t>(nowMs - lastClickReleaseMs_);
    if (!debouncedPressed_ && clickCount_ > 0U &&
        ((!rawButtonState_ && sinceRelease >= kMultiClickWindowMs) ||
         sinceRelease >= (kMultiClickWindowMs + kDebounceMs * 2U))) {
      dispatchPendingClicks(nowMs);
    }
  }

  uint32_t lastInputMs() const { return lastInputMs_; }

  static const char* modeToString(PortalMode m) {
    switch (m) {
      case PortalMode::STATUS_VIEW:
        return "STATUS_VIEW";
      case PortalMode::COLOR_MODE:
        return "COLOR_MODE";
      case PortalMode::BRIGHTNESS_MODE:
        return "BRIGHTNESS_MODE";
      case PortalMode::ALERT_ACTIVE:
        return "ALERT_ACTIVE";
    }
    return "STATUS_VIEW";
  }

 private:
  void applyWhitePreset(int brightnessPct, int tempPct, uint32_t nowMs, bool dismissAlert = true) {
    if (mode_ == PortalMode::ALERT_ACTIVE) {
      if (dismissAlert) {
        lastInputMs_ = nowMs;
        screenAwake_ = true;
        dismissRequested_ = true;
        mode_ = preAlertMode_;
        ++uiRev_;
      }
      return;
    }
    lastInputMs_ = nowMs;
    screenAwake_ = true;
    warmWhite_ = true;
    brightnessPct_ = clampInt(brightnessPct, kMinBrightnessPct, kMaxBrightnessPct);
    tempPct_ = clampInt(tempPct, 0, 100);
    hueLocked_ = false;
    mode_ = PortalMode::STATUS_VIEW;
    dirty_ = true;
    forceFlushPending_ = true;
    ++stateRev_;
    ++uiRev_;
    forceFlushRev_ = stateRev_;
  }

  void dispatchPendingClicks(uint32_t nowMs) {
    const uint8_t count = clickCount_;
    const bool wokeFromSleep = pressStartedWhileAsleep_;
    clickCount_ = 0U;
    pressStartedWhileAsleep_ = false;
    if (count == 1U) {
      if (wokeFromSleep && mode_ != PortalMode::ALERT_ACTIVE) {
        // 1st press from dark OLED only lights up STATUS_VIEW to inspect current state
        hueLocked_ = false;
        mode_ = PortalMode::STATUS_VIEW;
        lastInputMs_ = nowMs;
        ++uiRev_;
      } else {
        onShortPress(nowMs);
      }
    } else if (count >= 2U) {
      onDoublePress(nowMs);
    }
  }

  static int wrapHue(int deg) {
    int r = deg % 360;
    return r < 0 ? r + 360 : r;
  }

  static int clampInt(int v, int lo, int hi) {
    return std::max(lo, std::min(hi, v));
  }

  PortalMode mode_ = PortalMode::STATUS_VIEW;
  PortalMode preAlertMode_ = PortalMode::STATUS_VIEW;
  int hueDeg_ = 0;
  int satPct_ = 100;
  int brightnessPct_ = kResetBrightnessPct;
  int tempPct_ = kResetTempPct;
  bool hueLocked_ = false;
  bool warmWhite_ = false;
  bool screenAwake_ = true;
  bool dirty_ = false;
  bool forceFlushPending_ = false;
  bool dismissRequested_ = false;
  bool powerToggleRequested_ = false;
  bool hasEmittedOnce_ = false;
  uint32_t stateRev_ = 0;
  uint32_t uiRev_ = 0;
  uint32_t forceFlushRev_ = 0;
  uint32_t lastEmitMs_ = 0;
  uint32_t lastInputMs_ = 0;

  bool rawButtonState_ = false;
  bool debouncedPressed_ = false;
  bool longPressTriggered_ = false;
  bool pressStartedWhileAsleep_ = false;
  uint8_t clickCount_ = 0U;
  uint32_t lastRawChangeMs_ = 0;
  uint32_t pressStartMs_ = 0;
  uint32_t lastClickReleaseMs_ = 0;
};
