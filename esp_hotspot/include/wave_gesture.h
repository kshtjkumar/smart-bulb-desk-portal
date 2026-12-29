#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace hotspot {

enum class WaveState : uint8_t {
  Idle = 0,
  Present = 1,
  Blocked = 2,
  Cooldown = 3,
  HoldRelease = 4,
};

enum class WaveEvent : uint8_t {
  None = 0,
  Toggle = 1,       // Quick wave (35..480ms @ 30Hz, or <=650ms lateral swipe) -> Wipro Bulb ON/OFF (or dismiss alert)
  StripToggle = 2,  // Live 0.55s stationary palm hold (@ >=550ms in-place, or 481..549ms stationary exit) -> LED Strip PARTY <-> OFF
};

struct WaveConfig {
  int16_t minDistMm = 25;             // Ignore cover / dust < 2.5 cm (@15Hz; 70mm @30Hz open-air)
  int16_t maxDistMm = 500;            // Natural bedside / desk hand pass <= 50 cm
  int16_t minHoldDistMm = 50;         // Rejects direct-contact pillow/phone resting on pod lens (50mm @15Hz; 95mm @30Hz)
  int16_t foregroundDeltaMm = 60;     // Hand must be >= 6 cm closer than static clutter in a masked zone
  int16_t baselineJitterMm = 35;      // +/-3.5 cm tracking band for stationary clutter IIR
  int16_t maxHoverDeltaMm = 95;       // <= 9.5 cm/frame allows natural open-palm finger zone hops (@30Hz)
  int16_t maxHoverCentroidDrift100 = 85;  // <= 0.85 grid cells X/Y drift keeps hold stationary (re-anchors 3-col palm sweeps)
  int16_t minLateralSwipeDisp100 = 95;    // >= 0.95 grid cells X/Y travel classifies 481..650ms sweeps as Bulb Toggle
  uint8_t baselineClearFrames = 8;    // ~0.5s @ 15Hz open-air before clearing/shifting learned clutter
  uint8_t singleClutterFrames = 15;   // ~1.0s @ 15Hz to auto-mask a single stray wire/edge zone
  uint8_t minValidZones = 2;          // >= 2 of 16 (4x4) zones for >=2-frame waves, rejects 1-px noise
  uint8_t fastSwipeMinZones = 4;      // >= 4 of 16 zones allows fast 1-frame 15Hz flick (>=45ms); >16 disables @30Hz
  uint8_t minPresentFrames = 2;       // >= 2 consecutive frames required (@30Hz always; @15Hz for 2..3-zone passes)
  uint8_t minClutterLatchFrames = 15; // >= 15 observed frames (@15Hz; 90 @30Hz) before latching baselineMm_
  uint32_t minWaveMs = 45;            // Minimum hand presence duration (@15Hz; 35ms @30Hz with >=2 frames)
  uint32_t maxWaveMs = 1500;          // Quick-wave ceiling (1500ms legacy 15Hz; 480ms @30Hz stationary, 650ms lateral swipe)
  uint32_t maxLateralWaveMs = 1500;   // Lateral column/row swipe wave ceiling (650ms @30Hz prevents Strip cross-fire)
  bool holdGestureEnabled = false;    // Enables 2nd gesture tier (0.55s @30Hz Palm Hold -> Strip Party <-> OFF)
  bool holdFireInPlace = false;       // Fires StripToggle live at minHoldMs while palm is still hovering
  uint8_t minHoldFrames = 8;          // Observed hold-eligible frames required (7 @30Hz; blocks loop-stall spoofing)
  uint8_t minHoldSteadyFrames = 5;    // Steady hover transitions required (4 @30Hz; rejects wild multi-pass sweeps)
  uint32_t minHoldMs = 800;           // In-place palm hold trigger threshold (550ms @30Hz; 481..549ms stationary exit caught)
  uint32_t maxHoldMs = 1800;          // Upper window for non-firing obstructions before entering Blocked
  uint32_t holdReleaseClearMs = 250;  // Clear air after in-place hold before entering Cooldown (220ms @30Hz)
  uint32_t clutterLatchMs = 0;        // 0 = maxActiveGestureMs (@15Hz); 5000ms @30Hz so hands never latch as clutter
  uint32_t unblockClearMs = 350;      // 0.35s clear foreground to leave Blocked state
  uint32_t cooldownMs = 650;          // Post-toggle cooldown (350ms @30Hz; 750ms @15Hz)

  constexpr uint32_t maxActiveGestureMs() const {
    return holdGestureEnabled ? ((maxHoldMs > maxWaveMs) ? maxHoldMs : maxWaveMs) : maxWaveMs;
  }

  static constexpr WaveConfig forRangingHz(uint8_t hz) {
    WaveConfig cfg{};
    if (hz >= 24U) {
      // Scale frame-count clutter windows to 30Hz (33.3ms/frame) and enable instant
      // zero-lag dual-gesture classification immune to <70mm near-field desk/wire jitter:
      //  1) Quick Wave (35..480ms pass & exit, or <=650ms lateral c0<->c3 / r0<->r3 swipe)
      //     -> Wipro Bulb ON/OFF in 0ms on hand exit
      //  2) Live 0.55s Stationary Palm Hold (>=550ms in-place while holding, or 481..549ms
      //     stationary exit, >=7 hold-valid frames, >=4 steady <=95mm median-depth transitions,
      //     majority & >=2 foreground zones at valid hold height so 1 drooping finger never
      //     vetoes 5 palm zones, 1-frame <=45ms ToF dropout bridge) -> fires Strip PARTY <-> OFF
      //     immediately in 0.55s while hovering and waits cleanly in HoldRelease for release
      //  3) <95mm resting pillow/arm (including lift-off through >=95mm) or >95mm/frame wild
      //     waving >1800ms -> 0 false triggers (clutter baseline latches after >=5.0s / 90 frames)
      cfg.minDistMm = 70;
      cfg.baselineClearFrames = static_cast<uint8_t>((static_cast<uint16_t>(hz) + 1U) / 2U);
      cfg.singleClutterFrames = hz;
      cfg.minClutterLatchFrames = static_cast<uint8_t>(std::min<uint16_t>(255U, static_cast<uint16_t>(hz) * 3U));
      cfg.fastSwipeMinZones = 17U;
      cfg.minPresentFrames = 2U;
      cfg.minWaveMs = 35U;
      cfg.maxWaveMs = 480U;
      cfg.maxLateralWaveMs = 650U;
      cfg.holdGestureEnabled = true;
      cfg.holdFireInPlace = true;
      cfg.minHoldDistMm = 95;
      cfg.maxHoverDeltaMm = 95;
      cfg.maxHoverCentroidDrift100 = 85;
      cfg.minLateralSwipeDisp100 = 95;
      cfg.minHoldFrames = 7U;
      cfg.minHoldSteadyFrames = 4U;
      cfg.minHoldMs = 550U;
      cfg.maxHoldMs = 1800U;
      cfg.holdReleaseClearMs = 220U;
      cfg.clutterLatchMs = 5000U;
      cfg.cooldownMs = 350U;
    } else {
      cfg.cooldownMs = 750U;
    }
    return cfg;
  }
};

struct WaveFrameStats {
  uint8_t inRangeZones = 0;        // Active foreground zones (after static clutter subtraction)
  uint8_t rawInRangeZones = 0;     // Raw zones in [minDistMm, maxDistMm] before background subtraction
  uint8_t maskedZones = 0;         // Zones currently holding a learned static clutter baseline
  uint8_t holdValidZones = 0;      // Foreground zones at valid palm-hold height (drooping-finger tolerant)
  uint16_t fgZoneMask = 0U;        // Bitmask of active foreground zones [0..15]
  uint16_t invalidStatusMask = 0U; // Bitmask of zones with non-valid ULD status (e.g. status=255 dropout)
  int16_t nearestMm = 0;           // Nearest foreground distance (or nearest raw distance if none)
  int16_t palmDistMm = 0;          // Median foreground distance across active foreground zones
  int16_t centroidX100 = 0;        // 4x4 foreground column centroid in 1/100 cell units [0..300]
  int16_t centroidY100 = 0;        // 4x4 foreground row centroid in 1/100 cell units [0..300]
  bool handPresent = false;
  bool holdDistOk = false;
};

// Pure C++17 bedside stealth wave detector for ST VL53L5CX 4x4 (16-zone) ToF matrix.
// Includes per-zone adaptive static background subtraction so desk surfaces, wires, nightstands,
// or pillows sitting partially inside the 45-deg FoV are automatically calibrated out
// instead of permanently locking the detector in BLOCKED.
class WaveGestureDetector {
 public:
  static constexpr size_t kZones4x4 = 16U;
  static constexpr int16_t kNearClutterMinDistMm = 25;
  static constexpr uint32_t kMaxSingleDropoutGapMs = 45U;

  explicit WaveGestureDetector(const WaveConfig& cfg = WaveConfig{}) : cfg_(cfg) {}

  void reset() {
    state_ = WaveState::Idle;
    stateStartMs_ = 0U;
    obstructionStartMs_ = 0U;
    blockedFrames_ = 0U;
    clearTiming_ = false;
    clearStartMs_ = 0U;
    clearPresentTracking();
    lastStats_ = WaveFrameStats{};
    for (size_t i = 0; i < kZones4x4; ++i) {
      baselineMm_[i] = 0;
      fartherStreak_[i] = 0U;
      singleClutterStreak_[i] = 0U;
    }
  }

  WaveState state() const { return state_; }
  uint16_t steadyFrames() const { return steadyFrames_; }
  const WaveFrameStats& lastStats() const { return lastStats_; }
  const WaveConfig& config() const { return cfg_; }
  int16_t zoneBaselineMm(size_t idx) const {
    return (idx < kZones4x4) ? baselineMm_[idx] : 0;
  }

  static bool isValidTargetStatus(uint8_t st) {
    // ST VL53L5CX ULD valid close-range statuses:
    // 5 = 100% valid, 6 = first-frame wraparound unverified (valid <1.3m),
    // 9 = valid 2-target, 10 = phase consistency first-frame.
    return st == 5U || st == 6U || st == 9U || st == 10U;
  }

  static const char* stateToString(WaveState st) {
    switch (st) {
      case WaveState::Idle:        return "IDLE";
      case WaveState::Present:     return "PRESENT";
      case WaveState::Blocked:     return "BLOCKED";
      case WaveState::Cooldown:    return "COOLDOWN";
      case WaveState::HoldRelease: return "HOLD_REL";
      default:                     return "UNKNOWN";
    }
  }

  static const char* eventToString(WaveEvent ev) {
    switch (ev) {
      case WaveEvent::None:        return "NONE";
      case WaveEvent::Toggle:      return "BULB_TOGGLE";
      case WaveEvent::StripToggle: return "STRIP_TOGGLE";
      default:                     return "UNKNOWN";
    }
  }

  static WaveFrameStats evaluateFrame(const int16_t* distMm,
                                      const uint8_t* targetStatus,
                                      size_t zoneCount,
                                      const WaveConfig& cfg,
                                      const int16_t* baselineMm = nullptr) {
    WaveFrameStats out{};
    if (!distMm || !targetStatus || zoneCount == 0U) {
      return out;
    }
    const size_t n = std::min<size_t>(zoneCount, kZones4x4);
    int16_t nearestFg = 0;
    int16_t nearestRaw = 0;
    int16_t fgDists[kZones4x4]{};
    int32_t sumCol100 = 0;
    int32_t sumRow100 = 0;

    for (size_t i = 0; i < n; ++i) {
      const int16_t base = baselineMm ? baselineMm[i] : 0;
      if (base > 0) {
        ++out.maskedZones;
      }
      if (!isValidTargetStatus(targetStatus[i])) {
        out.invalidStatusMask |= static_cast<uint16_t>(1U << i);
        continue;
      }
      const int16_t d = distMm[i];
      if (d >= cfg.minDistMm && d <= cfg.maxDistMm) {
        ++out.rawInRangeZones;
        if (nearestRaw == 0 || d < nearestRaw) {
          nearestRaw = d;
        }
      }

      bool isForeground = false;
      int16_t zoneHoldMinMm = cfg.minHoldDistMm;
      if (base <= 0) {
        isForeground = (d >= cfg.minDistMm && d <= cfg.maxDistMm);
      } else {
        // Avoid near-clutter dead-zoning across [70..154mm] latched baselines while still
        // requiring > baselineJitterMm (+5mm margin = 40mm) separation in front of clutter.
        const int16_t minSepMm = static_cast<int16_t>(cfg.baselineJitterMm + 5);
        const int16_t standardLimit = static_cast<int16_t>(base - cfg.foregroundDeltaMm);
        const int nearCapMm = cfg.holdGestureEnabled
                                  ? (std::max<int>(cfg.minDistMm, cfg.minHoldDistMm) + 20)
                                  : (static_cast<int>(cfg.minDistMm) + 15);
        const int16_t nearFieldLimit =
            static_cast<int16_t>(std::min<int>(static_cast<int>(base) - minSepMm, nearCapMm));
        const int16_t fgMaxDist = std::max<int16_t>(standardLimit, nearFieldLimit);
        const int16_t zoneMinMm =
            (fgMaxDist < static_cast<int16_t>(cfg.minDistMm + 45))
                ? std::min<int16_t>(cfg.minDistMm, kNearClutterMinDistMm)
                : cfg.minDistMm;
        isForeground = (d >= zoneMinMm && d <= cfg.maxDistMm && d <= fgMaxDist);
        zoneHoldMinMm = std::min<int16_t>(
            cfg.minHoldDistMm,
            std::max<int16_t>(kNearClutterMinDistMm, static_cast<int16_t>(fgMaxDist - 35)));
      }

      if (isForeground) {
        fgDists[out.inRangeZones] = d;
        ++out.inRangeZones;
        out.fgZoneMask |= static_cast<uint16_t>(1U << i);
        sumCol100 += static_cast<int32_t>((i % 4U) * 100U);
        sumRow100 += static_cast<int32_t>((i / 4U) * 100U);
        if (nearestFg == 0 || d < nearestFg) {
          nearestFg = d;
        }
        if (d >= zoneHoldMinMm) {
          ++out.holdValidZones;
        }
      }
    }

    out.nearestMm = (nearestFg > 0) ? nearestFg : nearestRaw;
    out.handPresent = (out.inRangeZones >= cfg.minValidZones);
    if (out.inRangeZones > 0U) {
      std::sort(fgDists, fgDists + out.inRangeZones);
      out.palmDistMm = fgDists[out.inRangeZones / 2U];
      out.centroidX100 = static_cast<int16_t>(sumCol100 / static_cast<int32_t>(out.inRangeZones));
      out.centroidY100 = static_cast<int16_t>(sumRow100 / static_cast<int32_t>(out.inRangeZones));
    }
    out.holdDistOk = out.handPresent && (out.holdValidZones >= cfg.minValidZones) &&
                     (static_cast<uint16_t>(out.holdValidZones) * 2U >= out.inRangeZones);
    return out;
  }

  WaveEvent update(const int16_t* distMm,
                   const uint8_t* targetStatus,
                   size_t zoneCount,
                   uint32_t nowMs) {
    lastStats_ = evaluateFrame(distMm, targetStatus, zoneCount, cfg_, baselineMm_);
    const bool present = lastStats_.handPresent;
    const size_t n = (distMm && targetStatus) ? std::min<size_t>(zoneCount, kZones4x4) : 0U;

    switch (state_) {
      case WaveState::Idle:
        if (present) {
          state_ = WaveState::Present;
          stateStartMs_ = nowMs;
          lastPresentMs_ = nowMs;
          obstructionStartMs_ = nowMs;
          presentFrames_ = 1U;
          peakFgZones_ = lastStats_.inRangeZones;
          prevFgMask_ = lastStats_.fgZoneMask;
          dropoutFrames_ = 0U;
          contactObstruction_ = false;
          minCentroidX100_ = lastStats_.centroidX100;
          maxCentroidX100_ = lastStats_.centroidX100;
          minCentroidY100_ = lastStats_.centroidY100;
          maxCentroidY100_ = lastStats_.centroidY100;
          if (lastStats_.holdDistOk) {
            holdActive_ = true;
            holdStartMs_ = nowMs;
            holdFrames_ = 1U;
            steadyFrames_ = 0U;
            prevHoldDistMm_ = lastStats_.palmDistMm;
            holdAnchorDistMm_ = lastStats_.palmDistMm;
            holdAnchorX100_ = lastStats_.centroidX100;
            holdAnchorY100_ = lastStats_.centroidY100;
            lastFrameHoldOk_ = true;
          } else {
            resetHoldTracking();
          }
          for (size_t i = 0; i < kZones4x4; ++i) {
            singleClutterStreak_[i] = 0U;
          }
          return WaveEvent::None;
        }
        if (updateIdleBaselines(distMm, targetStatus, n)) {
          lastStats_ = evaluateFrame(distMm, targetStatus, zoneCount, cfg_, baselineMm_);
        }
        return WaveEvent::None;

      case WaveState::Present: {
        const uint32_t heldMs = static_cast<uint32_t>(nowMs - stateStartMs_);
        const uint32_t maxActiveMs = cfg_.maxActiveGestureMs();
        const uint32_t latchLimitMs =
            (cfg_.clutterLatchMs > 0U) ? cfg_.clutterLatchMs : maxActiveMs;
        if (present) {
          dropoutFrames_ = 0U;
          lastPresentMs_ = nowMs;
          prevFgMask_ = lastStats_.fgZoneMask;
          if (presentFrames_ < 0xFFFFU) {
            ++presentFrames_;
          }
          peakFgZones_ = std::max<uint8_t>(peakFgZones_, lastStats_.inRangeZones);
          minCentroidX100_ = std::min<int16_t>(minCentroidX100_, lastStats_.centroidX100);
          maxCentroidX100_ = std::max<int16_t>(maxCentroidX100_, lastStats_.centroidX100);
          minCentroidY100_ = std::min<int16_t>(minCentroidY100_, lastStats_.centroidY100);
          maxCentroidY100_ = std::max<int16_t>(maxCentroidY100_, lastStats_.centroidY100);

          if (!lastStats_.holdDistOk) {
            // Obstruction resting < minHoldDistMm (e.g. pillow/arm near pod lens): never
            // accumulate hold frames or steady transitions, and once resting > maxWaveMs
            // without an active hold, latch contactObstruction_ so slow/paused lift-offs
            // through >= minHoldDistMm never false-fire StripToggle!
            if (!holdActive_ && heldMs > cfg_.maxWaveMs) {
              contactObstruction_ = true;
            }
            resetHoldTracking();
          } else if (contactObstruction_) {
            resetHoldTracking();
          } else {
            const int16_t palmDist = lastStats_.palmDistMm;
            const int16_t cx = lastStats_.centroidX100;
            const int16_t cy = lastStats_.centroidY100;
            if (!holdActive_) {
              holdActive_ = true;
              holdStartMs_ = nowMs;
              holdFrames_ = 1U;
              steadyFrames_ = 0U;
              holdAnchorDistMm_ = palmDist;
              holdAnchorX100_ = cx;
              holdAnchorY100_ = cy;
            } else {
              const int32_t driftX =
                  std::abs(static_cast<int32_t>(cx) - static_cast<int32_t>(holdAnchorX100_));
              const int32_t driftY =
                  std::abs(static_cast<int32_t>(cy) - static_cast<int32_t>(holdAnchorY100_));
              const bool lateralMoved =
                  std::max<int32_t>(driftX, driftY) >
                  static_cast<int32_t>(cfg_.maxHoverCentroidDrift100);
              const bool recedingLiftOff =
                  (static_cast<int32_t>(palmDist) - static_cast<int32_t>(holdAnchorDistMm_)) >
                  static_cast<int32_t>(cfg_.maxHoverDeltaMm);
              if (lateralMoved || recedingLiftOff) {
                holdStartMs_ = nowMs;
                holdFrames_ = 1U;
                steadyFrames_ = 0U;
                holdAnchorDistMm_ = palmDist;
                holdAnchorX100_ = cx;
                holdAnchorY100_ = cy;
              } else {
                if (holdFrames_ < 0xFFFFU) {
                  ++holdFrames_;
                }
                if ((static_cast<int32_t>(holdAnchorDistMm_) - static_cast<int32_t>(palmDist)) >
                    static_cast<int32_t>(cfg_.maxHoverDeltaMm)) {
                  holdAnchorDistMm_ = palmDist;
                }
                if (prevHoldDistMm_ > 0 &&
                    std::abs(static_cast<int32_t>(palmDist) -
                             static_cast<int32_t>(prevHoldDistMm_)) <=
                        static_cast<int32_t>(cfg_.maxHoverDeltaMm)) {
                  if (steadyFrames_ < 0xFFFFU) {
                    ++steadyFrames_;
                  }
                }
              }
            }
            prevHoldDistMm_ = palmDist;
            lastFrameHoldOk_ = true;
          }

          // Live In-Place Stationary Palm Hold: fire StripToggle immediately at minHoldMs
          // while hovering so the room LED strip itself signals completion.
          const uint32_t holdElapsedMs =
              holdActive_ ? static_cast<uint32_t>(nowMs - holdStartMs_) : 0U;
          if (cfg_.holdGestureEnabled && cfg_.holdFireInPlace && holdActive_ &&
              holdElapsedMs >= cfg_.minHoldMs && heldMs <= maxActiveMs &&
              holdFrames_ >= cfg_.minHoldFrames &&
              steadyFrames_ >= cfg_.minHoldSteadyFrames) {
            state_ = WaveState::HoldRelease;
            stateStartMs_ = nowMs;
            blockedFrames_ = presentFrames_;
            clearPresentTracking();
            clearTiming_ = false;
            clearStartMs_ = 0U;
            return WaveEvent::StripToggle;
          }

          if (heldMs > maxActiveMs) {
            if (heldMs > latchLimitMs) {
              if (presentFrames_ >= cfg_.minClutterLatchFrames) {
                latchStaticClutterBaseline(distMm, targetStatus, n);
                lastStats_ = evaluateFrame(distMm, targetStatus, zoneCount, cfg_, baselineMm_);
              }
              obstructionStartMs_ = nowMs;
              blockedFrames_ = 1U;
            } else {
              blockedFrames_ = presentFrames_;
            }
            state_ = WaveState::Blocked;
            stateStartMs_ = nowMs;
            clearPresentTracking();
            clearTiming_ = false;
            clearStartMs_ = 0U;
          }
          return WaveEvent::None;
        }

        // Tolerate 1-frame (<= 45ms) partial / status=255 ToF flicker during off-axis 2-zone
        // holds without delaying clean 0-foreground full-FoV exits!
        const uint32_t sinceLastPresentMs = static_cast<uint32_t>(nowMs - lastPresentMs_);
        const bool partialOrStatusDropout =
            (lastStats_.inRangeZones > 0U) ||
            (prevFgMask_ != 0U && (lastStats_.invalidStatusMask & prevFgMask_) != 0U);
        if (cfg_.holdGestureEnabled && dropoutFrames_ == 0U &&
            presentFrames_ >= 1U && heldMs <= maxActiveMs &&
            sinceLastPresentMs <= kMaxSingleDropoutGapMs && partialOrStatusDropout) {
          dropoutFrames_ = 1U;
          return WaveEvent::None;
        }

        // Foreground hand just left sensor FOV -> classify immediately in 0ms!
        const uint16_t frames = presentFrames_;
        const uint16_t hFrames = holdFrames_;
        const uint16_t steady = steadyFrames_;
        const uint8_t peakZones = peakFgZones_;
        const bool wasHoldActive = holdActive_;
        const bool lastHoldOk = lastFrameHoldOk_;
        const bool wasContactObstruction = contactObstruction_;
        const uint32_t endMs = (dropoutFrames_ > 0U) ? lastPresentMs_ : nowMs;
        const uint32_t effectiveHeldMs = static_cast<uint32_t>(endMs - stateStartMs_);
        const uint32_t effectiveHoldElapsedMs =
            wasHoldActive ? static_cast<uint32_t>(endMs - holdStartMs_) : 0U;
        const int16_t spanX = static_cast<int16_t>(maxCentroidX100_ - minCentroidX100_);
        const int16_t spanY = static_cast<int16_t>(maxCentroidY100_ - minCentroidY100_);
        const bool isLateralSwipe =
            cfg_.holdGestureEnabled && !wasContactObstruction &&
            (std::max<int16_t>(spanX, spanY) >= cfg_.minLateralSwipeDisp100);
        clearPresentTracking();

        if (heldMs > maxActiveMs) {
          if (updateIdleBaselines(distMm, targetStatus, n)) {
            lastStats_ = evaluateFrame(distMm, targetStatus, zoneCount, cfg_, baselineMm_);
          }
          state_ = WaveState::Blocked;
          stateStartMs_ = nowMs;
          if (heldMs > latchLimitMs) {
            obstructionStartMs_ = nowMs;
            blockedFrames_ = 0U;
          } else {
            blockedFrames_ = frames;
          }
          clearTiming_ = true;
          clearStartMs_ = nowMs;
          return WaveEvent::None;
        }
        const bool enoughFrames =
            (frames >= cfg_.minPresentFrames) || (peakZones >= cfg_.fastSwipeMinZones);
        if (enoughFrames && effectiveHeldMs >= cfg_.minWaveMs &&
            effectiveHeldMs <= cfg_.maxWaveMs) {
          state_ = WaveState::Cooldown;
          stateStartMs_ = nowMs;
          return WaveEvent::Toggle;
        }
        const uint32_t exitHoldFloorMs =
            cfg_.holdFireInPlace ? (cfg_.maxWaveMs + 1U) : cfg_.minHoldMs;
        if (cfg_.holdGestureEnabled && !wasContactObstruction && wasHoldActive && lastHoldOk &&
            effectiveHeldMs > cfg_.maxWaveMs &&
            effectiveHoldElapsedMs >= exitHoldFloorMs &&
            effectiveHeldMs <= cfg_.maxHoldMs &&
            hFrames >= cfg_.minHoldFrames && steady >= cfg_.minHoldSteadyFrames) {
          state_ = WaveState::Cooldown;
          stateStartMs_ = nowMs;
          return WaveEvent::StripToggle;
        }
        const uint32_t lateralWaveCeilingMs =
            std::max<uint32_t>(cfg_.maxWaveMs, cfg_.maxLateralWaveMs);
        if (isLateralSwipe && enoughFrames && effectiveHeldMs >= cfg_.minWaveMs &&
            effectiveHeldMs <= lateralWaveCeilingMs) {
          state_ = WaveState::Cooldown;
          stateStartMs_ = nowMs;
          return WaveEvent::Toggle;
        }
        state_ = WaveState::Idle;
        return WaveEvent::None;
      }

      case WaveState::HoldRelease: {
        const uint32_t latchLimitMs =
            (cfg_.clutterLatchMs > 0U) ? cfg_.clutterLatchMs : cfg_.maxActiveGestureMs();
        if (present) {
          clearTiming_ = false;
          clearStartMs_ = 0U;
          if (blockedFrames_ < 0xFFFFU) {
            ++blockedFrames_;
          }
          if (static_cast<uint32_t>(nowMs - obstructionStartMs_) > latchLimitMs) {
            if (blockedFrames_ >= cfg_.minClutterLatchFrames) {
              latchStaticClutterBaseline(distMm, targetStatus, n);
              lastStats_ = evaluateFrame(distMm, targetStatus, zoneCount, cfg_, baselineMm_);
            }
            state_ = WaveState::Blocked;
            stateStartMs_ = nowMs;
            obstructionStartMs_ = nowMs;
            blockedFrames_ = 1U;
          }
          return WaveEvent::None;
        }
        if (updateIdleBaselines(distMm, targetStatus, n)) {
          lastStats_ = evaluateFrame(distMm, targetStatus, zoneCount, cfg_, baselineMm_);
        }
        if (!clearTiming_) {
          clearTiming_ = true;
          clearStartMs_ = nowMs;
          return WaveEvent::None;
        }
        if (static_cast<uint32_t>(nowMs - clearStartMs_) >= cfg_.holdReleaseClearMs) {
          state_ = WaveState::Cooldown;
          stateStartMs_ = nowMs;
          blockedFrames_ = 0U;
          clearTiming_ = false;
          clearStartMs_ = 0U;
        }
        return WaveEvent::None;
      }

      case WaveState::Blocked: {
        const uint32_t latchLimitMs =
            (cfg_.clutterLatchMs > 0U) ? cfg_.clutterLatchMs : cfg_.maxActiveGestureMs();
        if (present) {
          clearTiming_ = false;
          clearStartMs_ = 0U;
          if (blockedFrames_ < 0xFFFFU) {
            ++blockedFrames_;
          }
          if (static_cast<uint32_t>(nowMs - obstructionStartMs_) > latchLimitMs) {
            if (blockedFrames_ >= cfg_.minClutterLatchFrames) {
              latchStaticClutterBaseline(distMm, targetStatus, n);
              lastStats_ = evaluateFrame(distMm, targetStatus, zoneCount, cfg_, baselineMm_);
            }
            stateStartMs_ = nowMs;
            obstructionStartMs_ = nowMs;
            blockedFrames_ = 1U;
          }
          return WaveEvent::None;
        }
        if (updateIdleBaselines(distMm, targetStatus, n)) {
          lastStats_ = evaluateFrame(distMm, targetStatus, zoneCount, cfg_, baselineMm_);
        }
        if (!clearTiming_) {
          clearTiming_ = true;
          clearStartMs_ = nowMs;
          return WaveEvent::None;
        }
        if (static_cast<uint32_t>(nowMs - clearStartMs_) >= cfg_.unblockClearMs) {
          state_ = WaveState::Idle;
          blockedFrames_ = 0U;
          clearTiming_ = false;
          clearStartMs_ = 0U;
        }
        return WaveEvent::None;
      }

      case WaveState::Cooldown:
        if (static_cast<uint32_t>(nowMs - stateStartMs_) >= cfg_.cooldownMs) {
          if (present) {
            state_ = WaveState::Blocked;
            stateStartMs_ = nowMs;
            obstructionStartMs_ = nowMs;
            blockedFrames_ = 1U;
            clearTiming_ = false;
            clearStartMs_ = 0U;
          } else {
            state_ = WaveState::Idle;
            if (updateIdleBaselines(distMm, targetStatus, n)) {
              lastStats_ = evaluateFrame(distMm, targetStatus, zoneCount, cfg_, baselineMm_);
            }
          }
        } else if (!present) {
          if (updateIdleBaselines(distMm, targetStatus, n)) {
            lastStats_ = evaluateFrame(distMm, targetStatus, zoneCount, cfg_, baselineMm_);
          }
        }
        return WaveEvent::None;
    }
    return WaveEvent::None;
  }

 private:
  void resetHoldTracking() {
    holdActive_ = false;
    lastFrameHoldOk_ = false;
    holdStartMs_ = 0U;
    holdFrames_ = 0U;
    steadyFrames_ = 0U;
    prevHoldDistMm_ = 0;
    holdAnchorDistMm_ = 0;
    holdAnchorX100_ = 0;
    holdAnchorY100_ = 0;
  }

  void clearPresentTracking() {
    lastPresentMs_ = 0U;
    presentFrames_ = 0U;
    peakFgZones_ = 0U;
    prevFgMask_ = 0U;
    dropoutFrames_ = 0U;
    contactObstruction_ = false;
    minCentroidX100_ = 0;
    maxCentroidX100_ = 0;
    minCentroidY100_ = 0;
    maxCentroidY100_ = 0;
    resetHoldTracking();
  }

  void latchStaticClutterBaseline(const int16_t* distMm,
                                  const uint8_t* targetStatus,
                                  size_t n) {
    for (size_t i = 0; i < n; ++i) {
      if (!isValidTargetStatus(targetStatus[i])) {
        continue;
      }
      const int16_t d = distMm[i];
      const int16_t minAllowed =
          (baselineMm_[i] > 0) ? std::min<int16_t>(cfg_.minDistMm, kNearClutterMinDistMm)
                               : cfg_.minDistMm;
      if (d >= minAllowed && d <= cfg_.maxDistMm) {
        if (baselineMm_[i] <= 0 || d < baselineMm_[i]) {
          baselineMm_[i] = d;
        }
        fartherStreak_[i] = 0U;
        singleClutterStreak_[i] = 0U;
      }
    }
  }

  bool updateIdleBaselines(const int16_t* distMm,
                           const uint8_t* targetStatus,
                           size_t n) {
    bool changed = false;
    const int16_t minMaskedMm = std::min<int16_t>(cfg_.minDistMm, kNearClutterMinDistMm);
    for (size_t i = 0; i < n; ++i) {
      const bool valid = isValidTargetStatus(targetStatus[i]);
      const int16_t d = valid ? distMm[i] : 0;
      const bool inWindow = valid && (d >= cfg_.minDistMm && d <= cfg_.maxDistMm);

      if (baselineMm_[i] > 0) {
        const bool inMaskedWindow = valid && (d >= minMaskedMm && d <= cfg_.maxDistMm);
        if (inMaskedWindow && std::abs(static_cast<int>(d) - static_cast<int>(baselineMm_[i])) <=
                                  cfg_.baselineJitterMm) {
          const int16_t nextBase =
              static_cast<int16_t>((static_cast<int>(baselineMm_[i]) * 7 + d + 4) / 8);
          changed = changed || (nextBase != baselineMm_[i]);
          baselineMm_[i] = nextBase;
          fartherStreak_[i] = 0U;
          singleClutterStreak_[i] = 0U;
        } else if (!valid || d > cfg_.maxDistMm || d > baselineMm_[i] + cfg_.baselineJitterMm) {
          singleClutterStreak_[i] = 0U;
          if (++fartherStreak_[i] >= cfg_.baselineClearFrames) {
            const int16_t nextBase = inWindow ? d : 0;
            changed = changed || (nextBase != baselineMm_[i]);
            baselineMm_[i] = nextBase;
            fartherStreak_[i] = 0U;
          }
        } else if (d < minMaskedMm) {
          // Cover/dust dip below kNearClutterMinDistMm is NOT open air; preserve existing baseline!
          fartherStreak_[i] = 0U;
          singleClutterStreak_[i] = 0U;
        } else {
          // Zone shifted closer (including 25..69mm in front of [70..114mm] near clutter) while
          // overall frame has no multi-zone hand (!present): preserve baseline across brief dips
          // and re-mask after singleClutterFrames (~1s) so 1 shifted wire does not stay armed.
          fartherStreak_[i] = 0U;
          if (++singleClutterStreak_[i] >= cfg_.singleClutterFrames) {
            changed = changed || (d != baselineMm_[i]);
            baselineMm_[i] = d;
            singleClutterStreak_[i] = 0U;
          }
        }
      } else {
        fartherStreak_[i] = 0U;
        if (inWindow) {
          if (++singleClutterStreak_[i] >= cfg_.singleClutterFrames) {
            baselineMm_[i] = d;
            singleClutterStreak_[i] = 0U;
            changed = true;
          }
        } else {
          singleClutterStreak_[i] = 0U;
        }
      }
    }
    return changed;
  }

  WaveConfig cfg_;
  WaveState state_ = WaveState::Idle;
  uint32_t stateStartMs_ = 0U;
  uint32_t lastPresentMs_ = 0U;
  uint32_t obstructionStartMs_ = 0U;
  uint32_t holdStartMs_ = 0U;
  uint16_t presentFrames_ = 0U;
  uint16_t holdFrames_ = 0U;
  uint16_t steadyFrames_ = 0U;
  uint16_t prevFgMask_ = 0U;
  int16_t prevHoldDistMm_ = 0;
  int16_t holdAnchorDistMm_ = 0;
  int16_t holdAnchorX100_ = 0;
  int16_t holdAnchorY100_ = 0;
  int16_t minCentroidX100_ = 0;
  int16_t maxCentroidX100_ = 0;
  int16_t minCentroidY100_ = 0;
  int16_t maxCentroidY100_ = 0;
  uint16_t blockedFrames_ = 0U;
  uint8_t peakFgZones_ = 0U;
  uint8_t dropoutFrames_ = 0U;
  bool holdActive_ = false;
  bool lastFrameHoldOk_ = false;
  bool contactObstruction_ = false;
  bool clearTiming_ = false;
  uint32_t clearStartMs_ = 0U;
  WaveFrameStats lastStats_{};
  int16_t baselineMm_[kZones4x4]{};
  uint8_t fartherStreak_[kZones4x4]{};
  uint8_t singleClutterStreak_[kZones4x4]{};
};

/**
 * Non-blocking internal retry & idempotency sequence state machine for delivering
 * bedside wave toggles from ESP #1 (SoftAP) -> ESP #2 (`POST /portal`).
 *
 *  - Up to 3 attempts per wave (`0ms`, `+280ms`, `+650ms`) so transient Wi-Fi
 *    collisions or ESP #2 TLS handshakes never drop a wave.
 *  - Monotonic non-zero `seq` (`1..0xFFFFFFFF`, skipping `0` on wrap) paired with
 *    ESP #2's 8-slot `IdempotentPowerRetryQueue` prevents double-toggles when an
 *    HTTP 200 ACK is lost.
 *  - Coalesces extra waves arriving while an unconfirmed toggle is still in-flight
 *    onto the same `seq` so frustrated repeat waves during a brief lag never cause
 *    an ON -> OFF double-bounce.
 */
class BedsideToggleDeliveryLoop {
 public:
  static constexpr uint8_t kMaxAttempts = 3U;
  static constexpr uint32_t kRetry1DelayMs = 280UL;
  static constexpr uint32_t kRetry2DelayMs = 650UL;
  static constexpr uint32_t kExhaustedCooldownMs = 2000UL;
  static constexpr uint32_t kMinPostSuccessGapMs = 350UL;
  static constexpr size_t kFlutterMaxTogglesInWindow = 8U;
  static constexpr uint32_t kFlutterWindowMs = 8000UL;
  static constexpr uint32_t kFlutterPauseMs = 1500UL;

  explicit BedsideToggleDeliveryLoop(uint32_t* sharedSeqCounter = nullptr)
      : externalSeqCounter_(sharedSeqCounter) {}

  void setSharedSeqCounter(uint32_t* sharedSeqCounter) {
    externalSeqCounter_ = sharedSeqCounter;
  }

  static uint32_t advanceMonotonicSeq(uint32_t& counter) {
    ++counter;
    if (counter == 0U) {
      counter = 1U;
    }
    return counter;
  }

  void reset() {
    active_ = false;
    manualBypassActive_ = false;
    inFailureCooldown_ = false;
    hasSucceededOnce_ = false;
    inFlutterPause_ = false;
    attemptsDone_ = 0U;
    pendingSeq_ = 0U;
    lastAttemptMs_ = 0U;
    retryDelayMs_ = 0U;
    lastFailureCooldownMs_ = 0U;
    lastSuccessMs_ = 0U;
    flutterPauseStartMs_ = 0U;
    successHistWriteIdx_ = 0U;
    successHistCount_ = 0U;
    for (size_t i = 0; i < kFlutterMaxTogglesInWindow; ++i) {
      successHistoryMs_[i] = 0U;
    }
  }

  void expireStaleTimers(uint32_t nowMs) {
    if (inFlutterPause_ &&
        static_cast<uint32_t>(nowMs - flutterPauseStartMs_) >= kFlutterPauseMs) {
      inFlutterPause_ = false;
      successHistCount_ = 0U;
      successHistWriteIdx_ = 0U;
      for (size_t i = 0U; i < kFlutterMaxTogglesInWindow; ++i) {
        successHistoryMs_[i] = 0U;
      }
    }
    if (hasSucceededOnce_ &&
        static_cast<uint32_t>(nowMs - lastSuccessMs_) >= kMinPostSuccessGapMs) {
      hasSucceededOnce_ = false;
    }
    if (inFailureCooldown_ &&
        static_cast<uint32_t>(nowMs - lastFailureCooldownMs_) >= kExhaustedCooldownMs) {
      inFailureCooldown_ = false;
    }
    if (!inFlutterPause_ && successHistCount_ > 0U) {
      uint32_t kept[kFlutterMaxTogglesInWindow]{};
      size_t keptCount = 0U;
      for (size_t i = 0U; i < successHistCount_; ++i) {
        if (static_cast<uint32_t>(nowMs - successHistoryMs_[i]) < kFlutterWindowMs) {
          kept[keptCount++] = successHistoryMs_[i];
        }
      }
      if (keptCount != successHistCount_) {
        for (size_t i = 0U; i < kFlutterMaxTogglesInWindow; ++i) {
          successHistoryMs_[i] = (i < keptCount) ? kept[i] : 0U;
        }
        successHistCount_ = keptCount;
        successHistWriteIdx_ = keptCount % kFlutterMaxTogglesInWindow;
      }
    }
  }

  bool enqueueWave(uint32_t nowMs, bool bypassCooldown = false) {
    if (active_) {
      if (bypassCooldown) {
        // Explicit CLI `tof test` forces a fresh sequence & immediate attempt
        pendingSeq_ = advanceSeq();
        manualBypassActive_ = true;
        attemptsDone_ = 0U;
        lastAttemptMs_ = 0U;
        retryDelayMs_ = 0U;
      } else if (attemptsDone_ > 0U) {
        // Coalesce onto active seq so bulb toggles once, and refresh retry budget
        attemptsDone_ = 1U;
        retryDelayMs_ = std::min<uint32_t>(retryDelayMs_, kRetry1DelayMs);
      }
      return true;
    }
    if (!bypassCooldown) {
      expireStaleTimers(nowMs);
      if (inFlutterPause_) {
        return false;
      }
      if (isInPostSuccessCooldown(nowMs)) {
        return false;
      }
      if (inFailureCooldown_) {
        return false;
      }
      size_t recentToggles = 0U;
      for (size_t i = 0U; i < successHistCount_; ++i) {
        if (static_cast<uint32_t>(nowMs - successHistoryMs_[i]) < kFlutterWindowMs) {
          ++recentToggles;
        }
      }
      if (recentToggles >= kFlutterMaxTogglesInWindow) {
        inFlutterPause_ = true;
        flutterPauseStartMs_ = nowMs;
        return false;
      }
    }
    inFailureCooldown_ = false;
    pendingSeq_ = advanceSeq();
    active_ = true;
    manualBypassActive_ = bypassCooldown;
    attemptsDone_ = 0U;
    lastAttemptMs_ = 0U;
    retryDelayMs_ = 0U;
    return true;
  }

  bool hasPending() const { return active_; }
  uint32_t pendingSeq() const { return pendingSeq_; }
  uint8_t attemptsDone() const { return attemptsDone_; }

  bool isInFailureCooldown(uint32_t nowMs) const {
    if (!inFailureCooldown_) {
      return false;
    }
    return static_cast<uint32_t>(nowMs - lastFailureCooldownMs_) < kExhaustedCooldownMs;
  }

  bool isInPostSuccessCooldown(uint32_t nowMs) const {
    if (!hasSucceededOnce_) {
      return false;
    }
    return static_cast<uint32_t>(nowMs - lastSuccessMs_) < kMinPostSuccessGapMs;
  }

  bool isInFlutterPause(uint32_t nowMs) const {
    if (!inFlutterPause_) {
      return false;
    }
    return static_cast<uint32_t>(nowMs - flutterPauseStartMs_) < kFlutterPauseMs;
  }

  bool isAttemptDue(uint32_t nowMs) const {
    if (!active_) {
      return false;
    }
    if (attemptsDone_ == 0U) {
      return true;
    }
    return static_cast<uint32_t>(nowMs - lastAttemptMs_) >= retryDelayMs_;
  }

  // After primary/cached IP fails once, allow fast SoftAP .10..20 port-80 probe
  bool shouldProbeLanOnAttempt() const {
    return active_ && attemptsDone_ >= 1U;
  }

  // Immediately aborts remaining retries when ESP #2 explicitly rejected the request
  // (e.g. HTTP 401/429/503), entering 2s failure cooldown without triggering LAN scans.
  // Guarded by `attemptedSeq` so stale completion cannot clear a newer re-entrant wave.
  void abortPermanent(uint32_t nowMs, uint32_t attemptedSeq = 0U) {
    if (!active_) {
      return;
    }
    if (attemptedSeq != 0U && pendingSeq_ != attemptedSeq) {
      return;
    }
    active_ = false;
    manualBypassActive_ = false;
    attemptsDone_ = 0U;
    inFailureCooldown_ = true;
    lastFailureCooldownMs_ = nowMs;
  }

  // Reschedules a lower-priority attempt preempted mid-wait by a higher-priority channel
  // without exhausting kMaxAttempts if preempted on the final retry.
  bool onAttemptPreempted(uint32_t nowMs, uint32_t attemptedSeq = 0U) {
    if (!active_) {
      return false;
    }
    if (attemptedSeq != 0U && pendingSeq_ != attemptedSeq) {
      return true;
    }
    if (attemptsDone_ == 0U) {
      attemptsDone_ = 1U;
    }
    lastAttemptMs_ = nowMs;
    retryDelayMs_ = kRetry1DelayMs;
    return true;
  }

  // Returns true if another retry remains scheduled after a failed attempt.
  // Guarded by `attemptedSeq` so stale completion cannot clear a newer re-entrant wave.
  bool onAttemptResult(bool succeeded, uint32_t nowMs, uint32_t attemptedSeq = 0U) {
    if (!active_) {
      return false;
    }
    if (attemptedSeq != 0U && pendingSeq_ != attemptedSeq) {
      return true;
    }
    if (succeeded) {
      const bool wasManual = manualBypassActive_;
      active_ = false;
      manualBypassActive_ = false;
      attemptsDone_ = 0U;
      inFailureCooldown_ = false;
      if (!wasManual) {
        hasSucceededOnce_ = true;
        lastSuccessMs_ = nowMs;
        successHistoryMs_[successHistWriteIdx_] = nowMs;
        successHistWriteIdx_ = (successHistWriteIdx_ + 1U) % kFlutterMaxTogglesInWindow;
        if (successHistCount_ < kFlutterMaxTogglesInWindow) {
          ++successHistCount_;
        }
      }
      return false;
    }
    ++attemptsDone_;
    if (attemptsDone_ >= kMaxAttempts) {
      active_ = false;
      manualBypassActive_ = false;
      attemptsDone_ = 0U;
      inFailureCooldown_ = true;
      lastFailureCooldownMs_ = nowMs;
      return false;
    }
    lastAttemptMs_ = nowMs;
    retryDelayMs_ = (attemptsDone_ == 1U) ? kRetry1DelayMs : kRetry2DelayMs;
    return true;
  }

 private:
  uint32_t advanceSeq() {
    uint32_t& ctr = (externalSeqCounter_ != nullptr) ? *externalSeqCounter_ : nextSeq_;
    return advanceMonotonicSeq(ctr);
  }

  uint32_t* externalSeqCounter_ = nullptr;
  bool active_ = false;
  bool manualBypassActive_ = false;
  bool inFailureCooldown_ = false;
  bool hasSucceededOnce_ = false;
  bool inFlutterPause_ = false;
  uint8_t attemptsDone_ = 0U;
  uint32_t nextSeq_ = 0U;
  uint32_t pendingSeq_ = 0U;
  uint32_t lastAttemptMs_ = 0U;
  uint32_t retryDelayMs_ = 0U;
  uint32_t lastFailureCooldownMs_ = 0U;
  uint32_t lastSuccessMs_ = 0U;
  uint32_t flutterPauseStartMs_ = 0U;
  uint32_t successHistoryMs_[kFlutterMaxTogglesInWindow]{};
  size_t successHistWriteIdx_ = 0U;
  size_t successHistCount_ = 0U;
};

}  // namespace hotspot
