#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

#if defined(ESP_PLATFORM)
#include <esp_attr.h>
#define NOTIFIER_ISR_ATTR IRAM_ATTR inline __attribute__((always_inline))
#else
#define NOTIFIER_ISR_ATTR inline __attribute__((always_inline))
#endif

/**
 * Closed-loop anti-flooding, adaptive two-gear bulb pacing, discovery cooldown,
 * and idempotent power-command retry state machines for ESP #2 (esp_notifier).
 *
 * Pure C++17 header (zero Arduino/lwIP headers) so all timing, rollover,
 * backpressure, and deduplication edge cases are host-verifiable under -Werror.
 */
namespace notifier {

/**
 * Two-gear coalesced pacer with closed-loop single-frame-in-flight backpressure:
 *  - While knob is actively spinning (`nowMs - lastInputMs < kSettleSpinIdleMs`),
 *    paces live `nowait` streaming to `kStreamIntervalMs` (160ms, ~6.25 Hz),
 *    matching Tuya bulb PWM crossfade speed without overflowing its RX queue.
 *  - Once finger rotation pauses (`>= kSettleSpinIdleMs`), flushes the final
 *    settled hue/brightness after `kSettleEmitIntervalMs` (85ms).
 *  - Explicit preset clicks (`forceFlush == true`) emit with zero artificial delay
 *    once any in-flight packet clears.
 *  - Holds off new `nowait` writes while `inFlightAckPending_` is true (up to
 *    `kMaxAckWaitMs` = 260ms) so at most ONE frame sits un-ACKed in the TCP pipe.
 *  - Detects silent half-open sockets when `>= kZombieUnackedThreshold` consecutive
 *    `nowait` writes go completely unanswered for `>= kZombieTimeoutMs`.
 */
class LiveBulbPacer {
 public:
  static constexpr uint32_t kStreamIntervalMs = 160UL;
  static constexpr uint32_t kSettleSpinIdleMs = 85UL;
  static constexpr uint32_t kSettleEmitIntervalMs = 85UL;
  static constexpr uint32_t kMaxAckWaitMs = 260UL;
  static constexpr uint8_t kZombieUnackedThreshold = 4U;
  static constexpr uint32_t kZombieTimeoutMs = 1200UL;

  void reset() {
    hasEmitted_ = false;
    inFlightAckPending_ = false;
    unackedStreak_ = 0U;
    lastEmitMs_ = 0U;
    lastNowaitSentMs_ = 0U;
    firstUnackedSentMs_ = 0U;
  }

  void onDisconnect() {
    inFlightAckPending_ = false;
    unackedStreak_ = 0U;
    firstUnackedSentMs_ = 0U;
  }

  void onNowaitSent(uint32_t nowMs) {
    hasEmitted_ = true;
    lastEmitMs_ = nowMs;
    lastNowaitSentMs_ = nowMs;
    if (unackedStreak_ == 0U) {
      firstUnackedSentMs_ = nowMs;
    }
    if (unackedStreak_ < 255U) {
      ++unackedStreak_;
    }
    inFlightAckPending_ = true;
  }

  void onReliableCompleted(uint32_t nowMs) {
    hasEmitted_ = true;
    lastEmitMs_ = nowMs;
    inFlightAckPending_ = false;
    unackedStreak_ = 0U;
    firstUnackedSentMs_ = 0U;
  }

  void onFrameReceived(uint32_t /*nowMs*/) {
    inFlightAckPending_ = false;
    unackedStreak_ = 0U;
    firstUnackedSentMs_ = 0U;
  }

  bool isAckPending() const { return inFlightAckPending_; }
  uint8_t unackedStreak() const { return unackedStreak_; }

  bool shouldForceReconnect(uint32_t nowMs) const {
    if (unackedStreak_ < kZombieUnackedThreshold) {
      return false;
    }
    return static_cast<uint32_t>(nowMs - firstUnackedSentMs_) >= kZombieTimeoutMs;
  }

  bool isPipeReady(uint32_t nowMs) const {
    if (!inFlightAckPending_) {
      return true;
    }
    return static_cast<uint32_t>(nowMs - lastNowaitSentMs_) >= kMaxAckWaitMs;
  }

  bool canEmit(uint32_t nowMs, uint32_t lastInputMs, bool forceFlush) const {
    if (!isPipeReady(nowMs)) {
      return false;
    }
    if (!hasEmitted_ || forceFlush) {
      return true;
    }
    const uint32_t sinceLastEmit = static_cast<uint32_t>(nowMs - lastEmitMs_);
    const uint32_t sinceLastInput = static_cast<uint32_t>(nowMs - lastInputMs);
    const uint32_t requiredGap =
        (sinceLastInput >= kSettleSpinIdleMs) ? kSettleEmitIntervalMs : kStreamIntervalMs;
    return sinceLastEmit >= requiredGap;
  }

 private:
  bool hasEmitted_ = false;
  bool inFlightAckPending_ = false;
  uint8_t unackedStreak_ = 0U;
  uint32_t lastEmitMs_ = 0U;
  uint32_t lastNowaitSentMs_ = 0U;
  uint32_t firstUnackedSentMs_ = 0U;
};

/**
 * Rate-limits expensive LAN /24 TCP or UDP discovery scans so an unplugged bulb
 * or LED strip never floods the SoftAP with continuous ARP/SYN/UDP storms.
 * Progressively backs off consecutive failed discovery scans (2m -> 5m -> 15m).
 */
class DiscoveryCooldownGuard {
 public:
  static constexpr uint32_t kDefaultCooldownMs = 120000UL;
  static constexpr uint32_t kGestureMinGapMs = 6000UL;

  explicit DiscoveryCooldownGuard(uint32_t baseCooldownMs = kDefaultCooldownMs)
      : baseCooldownMs_(baseCooldownMs) {}

  void reset() {
    hasAttempted_ = false;
    discoveryNeeded_ = false;
    consecutiveFailures_ = 0U;
    lastAttemptMs_ = 0U;
  }

  void markDiscoveryNeeded() { discoveryNeeded_ = true; }
  void clearDiscoveryNeeded() {
    discoveryNeeded_ = false;
    consecutiveFailures_ = 0U;
  }
  bool isDiscoveryNeeded() const { return discoveryNeeded_; }
  uint8_t consecutiveFailures() const { return consecutiveFailures_; }

  uint32_t currentCooldownMs() const {
    if (consecutiveFailures_ <= 1U) {
      return baseCooldownMs_;
    }
    if (consecutiveFailures_ == 2U) {
      return static_cast<uint32_t>((static_cast<uint64_t>(baseCooldownMs_) * 5ULL) / 2ULL);
    }
    return static_cast<uint32_t>((static_cast<uint64_t>(baseCooldownMs_) * 15ULL) / 2ULL);
  }

  bool canAttempt(uint32_t nowMs,
                  bool userInteractiveActive,
                  bool force = false,
                  bool gesturePriority = false) const {
    if (force) {
      return true;
    }
    if (gesturePriority) {
      if (!hasAttempted_) {
        return true;
      }
      const uint32_t floorMs = std::min<uint32_t>(baseCooldownMs_, kGestureMinGapMs);
      return static_cast<uint32_t>(nowMs - lastAttemptMs_) >= floorMs;
    }
    if (userInteractiveActive) {
      return false;
    }
    if (!hasAttempted_) {
      return true;
    }
    return static_cast<uint32_t>(nowMs - lastAttemptMs_) >= currentCooldownMs();
  }

  void recordAttempt(uint32_t nowMs, bool succeeded) {
    hasAttempted_ = true;
    lastAttemptMs_ = nowMs;
    if (succeeded) {
      discoveryNeeded_ = false;
      consecutiveFailures_ = 0U;
    } else if (consecutiveFailures_ < 255U) {
      ++consecutiveFailures_;
    }
  }

 private:
  uint32_t baseCooldownMs_ = kDefaultCooldownMs;
  bool hasAttempted_ = false;
  bool discoveryNeeded_ = false;
  uint8_t consecutiveFailures_ = 0U;
  uint32_t lastAttemptMs_ = 0U;
};

enum class PowerActionKind : uint8_t {
  None = 0,
  Toggle = 1,
  SetOn = 2,
  SetOff = 3,
};

enum class PowerActionOrigin : uint8_t {
  LocalKnob = 0,
  BedsideWave = 1,
  HttpPower = 2,
};

struct PendingPowerCommand {
  PowerActionKind kind = PowerActionKind::None;
  PowerActionOrigin origin = PowerActionOrigin::LocalKnob;
  uint32_t seq = 0U;
  uint8_t attemptsDone = 0U;
};

/**
 * Internal error-recovery retry loop (up to 3 attempts: 0ms, +250ms, +600ms)
 * for local/bedside/HTTP power commands, paired with an 8-entry sequence ring
 * buffer so retried ESP #1 bedside wave webhooks (`seq != 0`) are strictly
 * idempotent (never double-toggle ON -> OFF on lost HTTP ACKs).
 */
class IdempotentPowerRetryQueue {
 public:
  static constexpr uint8_t kMaxAttempts = 3U;
  static constexpr size_t kSeqHistoryCap = 8U;

  void reset() {
    active_ = false;
    cmd_ = PendingPowerCommand{};
    lastAttemptMs_ = 0U;
    retryDelayMs_ = 0U;
    seqWriteIdx_ = 0U;
    seqCount_ = 0U;
    seqHistory_.fill(0U);
  }

  bool isDuplicateSeq(uint32_t seq) const {
    if (seq == 0U) {
      return false;
    }
    if (active_ && cmd_.seq == seq) {
      return true;
    }
    for (size_t i = 0U; i < seqCount_; ++i) {
      if (seqHistory_[i] == seq) {
        return true;
      }
    }
    return false;
  }

  void recordCompletedSeq(uint32_t seq) {
    if (seq == 0U || isInHistoryOnly(seq)) {
      return;
    }
    seqHistory_[seqWriteIdx_] = seq;
    seqWriteIdx_ = (seqWriteIdx_ + 1U) % kSeqHistoryCap;
    if (seqCount_ < kSeqHistoryCap) {
      ++seqCount_;
    }
  }

  // Enqueues or coalesces a power action; returns false only if `seq` was already handled.
  bool enqueue(PowerActionKind kind,
               PowerActionOrigin origin,
               uint32_t seq,
               uint32_t /*nowMs*/) {
    if (kind == PowerActionKind::None) {
      return false;
    }
    if (seq != 0U && isDuplicateSeq(seq)) {
      return false;
    }
    if (seq != 0U) {
      // Record immediately upon acceptance so HTTP retries while queued are deduplicated
      recordCompletedSeq(seq);
    }
    // Latest explicit command wins and gets a fresh 3-attempt retry budget.
    // If a new Toggle arrives (different seq or local long-press) while an already-resolved
    // SetOn/SetOff is still retrying, invert that resolved target so rapid intent flips stay exact.
    PowerActionKind nextKind = kind;
    if (kind == PowerActionKind::Toggle && active_ &&
        (cmd_.kind == PowerActionKind::SetOn || cmd_.kind == PowerActionKind::SetOff)) {
      nextKind = (cmd_.kind == PowerActionKind::SetOn) ? PowerActionKind::SetOff
                                                       : PowerActionKind::SetOn;
    }
    active_ = true;
    cmd_.kind = nextKind;
    cmd_.origin = origin;
    cmd_.seq = seq;
    cmd_.attemptsDone = 0U;
    lastAttemptMs_ = 0U;
    retryDelayMs_ = 0U;
    return true;
  }

  // Locks a queued Toggle to its concrete SetOn/SetOff target before transmitting TCP bytes so
  // subsequent retries remain strictly idempotent even if Attempt 1's packet took effect and only
  // its ACK was delayed or lost.
  void resolveToggleTarget(bool targetOn) {
    if (active_ && cmd_.kind == PowerActionKind::Toggle) {
      cmd_.kind = targetOn ? PowerActionKind::SetOn : PowerActionKind::SetOff;
    }
  }

  // Schedules remaining internal retries (+250ms, +600ms) after an immediate 1st attempt failed.
  bool enqueueAfterInitialFailure(PowerActionKind kind,
                                  PowerActionOrigin origin,
                                  uint32_t seq,
                                  uint32_t nowMs) {
    if (kind == PowerActionKind::None) {
      return false;
    }
    if (seq != 0U && isDuplicateSeq(seq)) {
      return false;
    }
    if (seq != 0U) {
      recordCompletedSeq(seq);
    }
    active_ = true;
    cmd_.kind = kind;
    cmd_.origin = origin;
    cmd_.seq = seq;
    cmd_.attemptsDone = 1U;
    lastAttemptMs_ = nowMs;
    retryDelayMs_ = 250UL;
    return true;
  }

  void clear() {
    active_ = false;
    cmd_ = PendingPowerCommand{};
    lastAttemptMs_ = 0U;
    retryDelayMs_ = 0U;
  }

  bool hasPending() const { return active_; }
  const PendingPowerCommand& current() const { return cmd_; }

  bool isAttemptDue(uint32_t nowMs) const {
    if (!active_) {
      return false;
    }
    if (cmd_.attemptsDone == 0U) {
      return true;
    }
    return static_cast<uint32_t>(nowMs - lastAttemptMs_) >= retryDelayMs_;
  }

  // Call after executing one attempt; returns true if more retries remain on failure.
  bool onAttemptResult(bool succeeded, uint32_t nowMs) {
    if (!active_) {
      return false;
    }
    if (succeeded) {
      if (cmd_.seq != 0U) {
        recordCompletedSeq(cmd_.seq);
      }
      clear();
      return false;
    }
    ++cmd_.attemptsDone;
    if (cmd_.attemptsDone >= kMaxAttempts) {
      clear();
      return false;
    }
    lastAttemptMs_ = nowMs;
    retryDelayMs_ = (cmd_.attemptsDone == 1U) ? 250UL : 600UL;
    return true;
  }

 private:
  bool isInHistoryOnly(uint32_t seq) const {
    for (size_t i = 0U; i < seqCount_; ++i) {
      if (seqHistory_[i] == seq) {
        return true;
      }
    }
    return false;
  }

  bool active_ = false;
  PendingPowerCommand cmd_{};
  uint32_t lastAttemptMs_ = 0U;
  uint32_t retryDelayMs_ = 0U;
  std::array<uint32_t, kSeqHistoryCap> seqHistory_{};
  size_t seqWriteIdx_ = 0U;
  size_t seqCount_ = 0U;
};

enum class StripActionKind : uint8_t {
  None = 0,
  ToggleParty = 1,  // Cold-boot hardware-inspected PARTY <-> OFF toggle
  SetParty = 2,
  SetOff = 3,
};

struct PendingStripCommand {
  StripActionKind kind = StripActionKind::None;
  uint32_t seq = 0U;
  uint32_t epoch = 0U;
  uint8_t attemptsDone = 0U;
};

/**
 * Closed-loop non-blocking internal retry, coalescing & idempotency controller
 * for Magic Home LED Strip (`PARTY MODE <-> STRIP OFF`) gesture webhooks.
 *
 *  - Deduplicates retried ESP #1 HTTP webhooks (`seq != 0`) via an 8-slot ring
 *    buffer so lost HTTP ACKs never double-toggle PARTY -> OFF.
 *  - Coalesces rapid back-to-back distinct gestures onto a single latest-intent
 *    slot (inverting pending PARTY <-> OFF, bumping `epoch`, and signaling worker
 *    preemption) so TCP `:5577` never builds up a multi-second queue or packet flood.
 *  - Loops internally up to 3 attempts (`0ms`, `+350ms`, `+900ms`) with a `120ms`
 *    post-burst TCP settle guard until `0x81` hardware readback confirms delivery.
 */
class StripControlLoop {
 public:
  static constexpr uint8_t kMaxAttempts = 3U;
  static constexpr uint32_t kRetry1DelayMs = 350UL;
  static constexpr uint32_t kRetry2DelayMs = 900UL;
  static constexpr uint32_t kMinDispatchGapMs = 120UL;
  static constexpr size_t kSeqHistoryCap = 8U;
  static constexpr uint32_t kMinSlotOverrideHoldMs = 900000UL;  // 15m near-boundary min-hold floor
  static constexpr uint32_t kPartyOverrideHoldMs = 14400000UL;  // 4h Party thermal cap
  static constexpr uint32_t kOffOverrideHoldMs = 30600000UL;    // 8.5h unsynced-clock fallback cap

  static constexpr uint32_t overrideHoldMsForParty(bool partyOn) {
    return partyOn ? kPartyOverrideHoldMs : kOffOverrideHoldMs;
  }

  void reset() {
    active_ = false;
    inFlight_ = false;
    hasDispatchedOnce_ = false;
    cmd_ = PendingStripCommand{};
    epoch_ = 0U;
    lastAttemptDoneMs_ = 0U;
    retryDelayMs_ = 0U;
    lastDispatchEndMs_ = 0U;
    seqWriteIdx_ = 0U;
    seqCount_ = 0U;
    seqHistory_.fill(0U);
  }

  bool isDuplicateSeq(uint32_t seq) const {
    if (seq == 0U) {
      return false;
    }
    if (active_ && cmd_.seq == seq) {
      return true;
    }
    for (size_t i = 0U; i < seqCount_; ++i) {
      if (seqHistory_[i] == seq) {
        return true;
      }
    }
    return false;
  }

  void recordCompletedSeq(uint32_t seq) {
    if (seq == 0U || isInHistoryOnly(seq)) {
      return;
    }
    seqHistory_[seqWriteIdx_] = seq;
    seqWriteIdx_ = (seqWriteIdx_ + 1U) % kSeqHistoryCap;
    if (seqCount_ < kSeqHistoryCap) {
      ++seqCount_;
    }
  }

  // Enqueues or coalesces a PARTY <-> OFF toggle; returns false only on duplicate `seq`.
  bool enqueueGestureToggle(bool stateKnown,
                            bool currentlyPartyOn,
                            uint32_t seq,
                            uint32_t /*nowMs*/,
                            bool& outOptimisticPartyOn,
                            bool& outPreemptInFlight) {
    outPreemptInFlight = false;
    if (seq != 0U && isDuplicateSeq(seq)) {
      outOptimisticPartyOn = active_ ? optimisticPartyOn() : currentlyPartyOn;
      return false;
    }
    if (seq != 0U) {
      recordCompletedSeq(seq);
    }
    StripActionKind nextKind = StripActionKind::SetParty;
    if (active_) {
      const bool pendingParty = optimisticPartyOn();
      nextKind = pendingParty ? StripActionKind::SetOff : StripActionKind::SetParty;
      outOptimisticPartyOn = !pendingParty;
    } else if (stateKnown) {
      nextKind = currentlyPartyOn ? StripActionKind::SetOff : StripActionKind::SetParty;
      outOptimisticPartyOn = !currentlyPartyOn;
    } else {
      nextKind = StripActionKind::ToggleParty;
      outOptimisticPartyOn = true;
    }

    outPreemptInFlight = inFlight_;
    advanceEpoch();
    active_ = true;
    inFlight_ = false;
    cmd_.kind = nextKind;
    cmd_.seq = seq;
    cmd_.epoch = epoch_;
    cmd_.attemptsDone = 0U;
    lastAttemptDoneMs_ = 0U;
    retryDelayMs_ = 0U;
    return true;
  }

  // Enqueues an explicit SetParty or SetOff target (`POST /portal` `strip_party` / CLI `strip party`);
  // coalesces idempotently without aborting an already-in-flight identical SetParty/SetOff worker;
  // returns false only on duplicate non-zero `seq`.
  bool enqueueExplicitParty(bool targetPartyOn,
                            uint32_t seq,
                            uint32_t /*nowMs*/,
                            bool& outPreemptInFlight) {
    outPreemptInFlight = false;
    if (seq != 0U && isDuplicateSeq(seq)) {
      return false;
    }
    if (seq != 0U) {
      recordCompletedSeq(seq);
    }
    const StripActionKind desiredKind =
        targetPartyOn ? StripActionKind::SetParty : StripActionKind::SetOff;
    if (active_ && cmd_.kind == desiredKind) {
      if (seq != 0U) {
        cmd_.seq = seq;
      }
      cmd_.attemptsDone = 0U;
      if (!inFlight_) {
        lastAttemptDoneMs_ = 0U;
        retryDelayMs_ = 0U;
      }
      return true;
    }
    outPreemptInFlight = inFlight_;
    advanceEpoch();
    active_ = true;
    inFlight_ = false;
    cmd_.kind = desiredKind;
    cmd_.seq = seq;
    cmd_.epoch = epoch_;
    cmd_.attemptsDone = 0U;
    lastAttemptDoneMs_ = 0U;
    retryDelayMs_ = 0U;
    return true;
  }

  void cancel() {
    advanceEpoch();
    clear();
  }

  void clear() {
    active_ = false;
    inFlight_ = false;
    cmd_ = PendingStripCommand{};
    lastAttemptDoneMs_ = 0U;
    retryDelayMs_ = 0U;
  }

  bool hasPending() const { return active_; }
  bool isInFlight() const { return active_ && inFlight_; }
  const PendingStripCommand& current() const { return cmd_; }

  bool optimisticPartyOn() const {
    return active_ && (cmd_.kind != StripActionKind::SetOff);
  }

  bool isDispatchDue(uint32_t nowMs) const {
    if (!active_ || inFlight_) {
      return false;
    }
    if (hasDispatchedOnce_ &&
        static_cast<uint32_t>(nowMs - lastDispatchEndMs_) < kMinDispatchGapMs) {
      return false;
    }
    if (cmd_.attemptsDone == 0U) {
      return true;
    }
    return static_cast<uint32_t>(nowMs - lastAttemptDoneMs_) >= retryDelayMs_;
  }

  PendingStripCommand markDispatched() {
    if (!active_) {
      return PendingStripCommand{};
    }
    inFlight_ = true;
    return cmd_;
  }

  void resolveToggleTarget(uint32_t epoch, bool targetPartyOn) {
    if (active_ && cmd_.epoch == epoch && cmd_.kind == StripActionKind::ToggleParty) {
      cmd_.kind = targetPartyOn ? StripActionKind::SetParty : StripActionKind::SetOff;
    }
  }

  void noteWorkerIdleTimestamp(uint32_t nowMs) {
    hasDispatchedOnce_ = true;
    lastDispatchEndMs_ = nowMs;
  }

  // Processes worker completion; returns true if internal retry loop remains active.
  bool onAttemptCompleted(uint32_t epoch,
                          bool succeeded,
                          bool resolvedPartyOn,
                          uint32_t nowMs,
                          bool targetResolved,
                          bool& outExhaustedFailure) {
    outExhaustedFailure = false;
    noteWorkerIdleTimestamp(nowMs);
    if (!active_ || cmd_.epoch != epoch) {
      return false;
    }
    inFlight_ = false;
    if (targetResolved && cmd_.kind == StripActionKind::ToggleParty) {
      cmd_.kind = resolvedPartyOn ? StripActionKind::SetParty : StripActionKind::SetOff;
    }
    if (succeeded) {
      if (cmd_.seq != 0U) {
        recordCompletedSeq(cmd_.seq);
      }
      clear();
      return false;
    }
    ++cmd_.attemptsDone;
    if (cmd_.attemptsDone >= kMaxAttempts) {
      outExhaustedFailure = true;
      clear();
      return false;
    }
    lastAttemptDoneMs_ = nowMs;
    retryDelayMs_ = (cmd_.attemptsDone == 1U) ? kRetry1DelayMs : kRetry2DelayMs;
    return true;
  }

 private:
  void advanceEpoch() {
    ++epoch_;
    if (epoch_ == 0U) {
      epoch_ = 1U;
    }
  }

  bool isInHistoryOnly(uint32_t seq) const {
    for (size_t i = 0U; i < seqCount_; ++i) {
      if (seqHistory_[i] == seq) {
        return true;
      }
    }
    return false;
  }

  bool active_ = false;
  bool inFlight_ = false;
  bool hasDispatchedOnce_ = false;
  PendingStripCommand cmd_{};
  uint32_t epoch_ = 0U;
  uint32_t lastAttemptDoneMs_ = 0U;
  uint32_t retryDelayMs_ = 0U;
  uint32_t lastDispatchEndMs_ = 0U;
  std::array<uint32_t, kSeqHistoryCap> seqHistory_{};
  size_t seqWriteIdx_ = 0U;
  size_t seqCount_ = 0U;
};

struct ButtonIsrEdge {
  uint32_t ms = 0U;
  bool pressed = false;
};

/**
 * Lock-free single-producer (GPIO ISR) / single-consumer (loopTask) switch edge
 * replay buffer. Preserves fast single, double, and triple clicks even if a LAN
 * TCP connect() blocks loopTask polling for 250-650ms.
 */
class ButtonEdgeReplayBuffer {
 public:
  static constexpr uint8_t kCap = 16U;

  void reset() {
    head_.store(0U, std::memory_order_relaxed);
    tail_.store(0U, std::memory_order_relaxed);
    overflowSeq_.store(0U, std::memory_order_relaxed);
    consumedOverflowSeq_.store(0U, std::memory_order_relaxed);
    overflowMs_.store(0U, std::memory_order_relaxed);
    overflowPressed_.store(0U, std::memory_order_relaxed);
    droppedCount_.store(0U, std::memory_order_relaxed);
  }

  uint32_t droppedCount() const {
    return droppedCount_.load(std::memory_order_relaxed);
  }

  NOTIFIER_ISR_ATTR bool pushFromIsr(bool pressed, uint32_t nowMs) {
    uint8_t h = head_.load(std::memory_order_relaxed);
    const uint8_t t = tail_.load(std::memory_order_acquire);
    uint8_t next = static_cast<uint8_t>((h + 1U) % kCap);
    const uint32_t s = overflowSeq_.load(std::memory_order_relaxed);
    const uint32_t c = consumedOverflowSeq_.load(std::memory_order_acquire);
    if (next != t && c != s) {
      uint32_t expected = c;
      if (consumedOverflowSeq_.compare_exchange_strong(
              expected, s, std::memory_order_acq_rel, std::memory_order_relaxed)) {
        ringMs_[h].store(overflowMs_.load(std::memory_order_relaxed), std::memory_order_relaxed);
        ringPressed_[h].store(
            overflowPressed_.load(std::memory_order_relaxed), std::memory_order_relaxed);
        h = next;
        next = static_cast<uint8_t>((h + 1U) % kCap);
        head_.store(h, std::memory_order_release);
      }
    }
    if (next == t) {
      // Ring full: NEVER mutate published [tail..head) slots concurrently read by drainToFsm().
      // Publish latest settled switch edge in a lock-free SPSC atomic seqlock cell keyed by s+2.
      const uint32_t nextEven = s + 2U;
      if (nextEven == c) {
        consumedOverflowSeq_.store(s, std::memory_order_relaxed);
      }
      overflowSeq_.store(s + 1U, std::memory_order_release);
      overflowMs_.store(nowMs, std::memory_order_relaxed);
      overflowPressed_.store(pressed ? 1U : 0U, std::memory_order_relaxed);
      overflowSeq_.store(nextEven, std::memory_order_release);
      droppedCount_.fetch_add(1U, std::memory_order_relaxed);
      return false;
    }
    ringMs_[h].store(nowMs, std::memory_order_relaxed);
    ringPressed_[h].store(pressed ? 1U : 0U, std::memory_order_relaxed);
    head_.store(next, std::memory_order_release);
    return true;
  }

  template <typename Fsm, typename LiveReadFn, typename NowFn>
  bool drainToFsmWithLiveRead(Fsm& fsm,
                              LiveReadFn&& readLiveFn,
                              NowFn&& readNowFn,
                              bool& outLivePressed,
                              uint32_t debounceMs = 30U) {
    ButtonIsrEdge snapped[kCap + 1U]{};
    const uint8_t count = snapshotPendingEdges(snapped);
    const bool moreQueued = hasPendingEdges();
    const bool sampledLive = readLiveFn();
    const uint32_t nowMs = readNowFn();
    outLivePressed = sampledLive;
    const bool effectiveLive =
        (count > 0U && moreQueued) ? snapped[count - 1U].pressed : sampledLive;
    replaySnappedToFsm(fsm, snapped, count, effectiveLive, nowMs, debounceMs);
    return count > 0U;
  }

  template <typename Fsm>
  bool drainToFsm(Fsm& fsm, bool livePressed, uint32_t nowMs, uint32_t debounceMs = 30U) {
    ButtonIsrEdge snapped[kCap + 1U]{};
    const uint8_t count = snapshotPendingEdges(snapped);
    const bool moreQueued = hasPendingEdges();
    const bool effectiveLive =
        (count > 0U && moreQueued) ? snapped[count - 1U].pressed : livePressed;
    replaySnappedToFsm(fsm, snapped, count, effectiveLive, nowMs, debounceMs);
    return count > 0U;
  }

 private:
  bool hasPendingEdges() const {
    if (tail_.load(std::memory_order_relaxed) != head_.load(std::memory_order_acquire)) {
      return true;
    }
    return overflowSeq_.load(std::memory_order_acquire) !=
           consumedOverflowSeq_.load(std::memory_order_acquire);
  }

  uint8_t snapshotPendingEdges(ButtonIsrEdge (&snapped)[kCap + 1U]) {
    uint8_t count = 0U;
    uint8_t t = tail_.load(std::memory_order_relaxed);
    const uint8_t origTail = t;
    const uint8_t h = head_.load(std::memory_order_acquire);
    while (t != h && count < kCap) {
      snapped[count++] = ButtonIsrEdge{
          ringMs_[t].load(std::memory_order_relaxed),
          ringPressed_[t].load(std::memory_order_relaxed) != 0U};
      t = static_cast<uint8_t>((t + 1U) % kCap);
    }
    const bool reachedEnd =
        (static_cast<uint8_t>((t + 1U) % kCap) == origTail) ||
        (t == head_.load(std::memory_order_acquire));
    if (reachedEnd) {
      for (uint8_t spin = 0U; spin < 4U; ++spin) {
        const uint32_t c = consumedOverflowSeq_.load(std::memory_order_acquire);
        const uint32_t s1 = overflowSeq_.load(std::memory_order_acquire);
        if (s1 == c) {
          break;
        }
        if ((s1 & 1U) != 0U) {
          continue;
        }
        const uint32_t ovMs = overflowMs_.load(std::memory_order_relaxed);
        const bool ovPressed = (overflowPressed_.load(std::memory_order_relaxed) != 0U);
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint32_t s2 = overflowSeq_.load(std::memory_order_acquire);
        if (s1 == s2) {
          uint32_t expected = c;
          if (consumedOverflowSeq_.compare_exchange_strong(
                  expected, s1, std::memory_order_acq_rel, std::memory_order_relaxed)) {
            snapped[count++] = ButtonIsrEdge{ovMs, ovPressed};
          }
          break;
        }
      }
    }
    if (t != origTail) {
      tail_.store(t, std::memory_order_release);
    }
    return count;
  }

  template <typename Fsm>
  static void replaySnappedToFsm(Fsm& fsm,
                                 const ButtonIsrEdge (&snapped)[kCap + 1U],
                                 uint8_t count,
                                 bool livePressed,
                                 uint32_t nowMs,
                                 uint32_t debounceMs) {
    uint32_t monotonicNow = nowMs;
    if (count > 0U &&
        static_cast<int32_t>(monotonicNow - snapped[count - 1U].ms) < 0) {
      monotonicNow = snapped[count - 1U].ms;
    }

    for (uint8_t i = 0U; i < count; ++i) {
      const uint32_t edgeMs = snapped[i].ms;
      uint32_t nextMs = (i + 1U < count) ? snapped[i + 1U].ms : monotonicNow;
      if (static_cast<int32_t>(nextMs - edgeMs) < 0) {
        nextMs = edgeMs;
      }
      fsm.pollButton(snapped[i].pressed, edgeMs);
      const uint32_t spanMs = static_cast<uint32_t>(nextMs - edgeMs);
      if (spanMs >= debounceMs) {
        fsm.pollButton(snapped[i].pressed, static_cast<uint32_t>(edgeMs + debounceMs));
      }
    }
    fsm.pollButton(livePressed, monotonicNow);
  }

  std::atomic<uint32_t> ringMs_[kCap]{};
  std::atomic<uint8_t> ringPressed_[kCap]{};
  std::atomic<uint8_t> head_{0U};
  std::atomic<uint8_t> tail_{0U};
  std::atomic<uint32_t> overflowSeq_{0U};
  std::atomic<uint32_t> consumedOverflowSeq_{0U};
  std::atomic<uint32_t> overflowMs_{0U};
  std::atomic<uint8_t> overflowPressed_{0U};
  std::atomic<uint32_t> droppedCount_{0U};
};

}  // namespace notifier
