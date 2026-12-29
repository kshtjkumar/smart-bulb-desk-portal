#include "bulb_pacing_policy.h"
#include "portal_fsm.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace {

int g_passed = 0;

void check(bool cond, const char* expr, int line) {
  if (!cond) {
    std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, line, expr);
    std::exit(1);
  }
  ++g_passed;
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void testLiveBulbPacerAntiFloodAndTwoGear() {
  notifier::LiveBulbPacer pacer;

  // 1. Initial frame is immediately eligible
  CHECK(pacer.isPipeReady(1000U));
  CHECK(pacer.canEmit(1000U, 1000U, false));
  CHECK(!pacer.isAckPending());

  // 2. Closed-loop single-frame-in-flight backpressure
  pacer.onNowaitSent(1000U);
  CHECK(pacer.isAckPending());
  CHECK(pacer.unackedStreak() == 1U);
  CHECK(!pacer.isPipeReady(1050U));
  // Even forceFlush waits briefly while in-flight frame is un-ACKed (<260ms)
  CHECK(!pacer.canEmit(1050U, 1050U, true));
  CHECK(!pacer.canEmit(1259U, 1050U, false));

  // Bulb ACK arrives at 1030ms -> pipe immediately ready!
  pacer.onFrameReceived(1030U);
  CHECK(!pacer.isAckPending());
  CHECK(pacer.unackedStreak() == 0U);
  CHECK(pacer.isPipeReady(1030U));

  // 3. Gear 1 (active continuous spin: sinceLastInput < 85ms) -> paces at 160ms (~6.25 Hz)
  CHECK(!pacer.canEmit(1159U, 1120U, false));  // 159ms since emit, 39ms since input -> hold
  CHECK(pacer.canEmit(1160U, 1120U, false));   // 160ms since emit -> stream!

  // 4. Gear 2 (finger stopped spinning: sinceLastInput >= 85ms) -> fast-settles at 85ms!
  pacer.onNowaitSent(2000U);
  pacer.onFrameReceived(2020U);
  // User rotated last at 2005ms; at 2089ms, sinceLastInput=84ms (<85) -> still streaming gear
  CHECK(!pacer.canEmit(2089U, 2005U, false));
  // At 2090ms: sinceLastInput=85ms (>=85) AND sinceLastEmit=90ms (>=85) -> settles immediately!
  CHECK(pacer.canEmit(2090U, 2005U, false));

  // If sinceLastInput >= 85ms but sinceLastEmit < 85ms, still respects 85ms minimum emit gap
  pacer.onNowaitSent(3000U);
  pacer.onFrameReceived(3015U);
  CHECK(!pacer.canEmit(3084U, 2950U, false));
  CHECK(pacer.canEmit(3085U, 2950U, false));

  // 5. Explicit preset click (forceFlush=true) emits with 0ms delay once pipe is ready
  pacer.onNowaitSent(4000U);
  pacer.onFrameReceived(4018U);
  CHECK(pacer.canEmit(4020U, 4020U, true));

  // 6. Soft ACK timeout (260ms) unblocks pipe if a single LAN ACK packet was dropped
  pacer.onNowaitSent(5000U);
  CHECK(!pacer.isPipeReady(5259U));
  CHECK(pacer.isPipeReady(5260U));
  CHECK(pacer.canEmit(5260U, 5200U, false));
}

void testLiveBulbPacerZombieSocketDetectionAndRollover() {
  notifier::LiveBulbPacer pacer;

  // 4 consecutive unacked nowait sends over >= 1200ms flags zombie half-open socket
  pacer.onNowaitSent(10000U);
  CHECK(!pacer.shouldForceReconnect(12000U));
  pacer.onNowaitSent(10300U);
  pacer.onNowaitSent(10600U);
  CHECK(pacer.unackedStreak() == 3U);
  CHECK(!pacer.shouldForceReconnect(12000U));
  pacer.onNowaitSent(10900U);
  CHECK(pacer.unackedStreak() == 4U);
  CHECK(!pacer.shouldForceReconnect(11199U));  // 1199ms < 1200ms
  CHECK(pacer.shouldForceReconnect(11200U));   // 1200ms -> force reconnect!

  // Disconnect resets zombie tracking cleanly
  pacer.onDisconnect();
  CHECK(!pacer.isAckPending());
  CHECK(pacer.unackedStreak() == 0U);
  CHECK(!pacer.shouldForceReconnect(12000U));

  // uint32_t millis() wraparound across 0xFFFFFFFF -> 0
  const uint32_t tWrap = 0xFFFFFFA0U;  // -96ms before wrap
  pacer.onNowaitSent(tWrap);
  pacer.onFrameReceived(static_cast<uint32_t>(tWrap + 20U));
  CHECK(!pacer.canEmit(static_cast<uint32_t>(tWrap + 159U), static_cast<uint32_t>(tWrap + 140U), false));
  CHECK(pacer.canEmit(static_cast<uint32_t>(tWrap + 160U), static_cast<uint32_t>(tWrap + 140U), false));
}

void testDiscoveryCooldownGuard() {
  notifier::DiscoveryCooldownGuard guard(120000UL);

  CHECK(!guard.isDiscoveryNeeded());
  CHECK(guard.canAttempt(1000U, false, false));
  // Never run auto-discovery during active user knob/gesture interaction
  CHECK(!guard.canAttempt(1000U, true, false));
  // Forced CLI probe/scan overrides user-active and cooldown
  CHECK(guard.canAttempt(1000U, true, true));

  guard.markDiscoveryNeeded();
  CHECK(guard.isDiscoveryNeeded());
  guard.recordAttempt(5000U, false);
  CHECK(guard.isDiscoveryNeeded());  // Still needed after failed scan
  CHECK(guard.consecutiveFailures() == 1U);
  CHECK(guard.currentCooldownMs() == 120000UL);  // 1st miss -> 2m
  CHECK(!guard.canAttempt(5000U + 119999UL, false, false));
  CHECK(guard.canAttempt(5000U + 120000UL, false, false));
  CHECK(guard.canAttempt(5000U + 100UL, false, true));  // Forced CLI still allowed

  // Progressive consecutive-failure backoff: 2m -> 5m -> 15m (prevents all-night scan storms)
  guard.recordAttempt(130000U, false);  // 2nd miss -> 5m (300s)
  CHECK(guard.consecutiveFailures() == 2U);
  CHECK(guard.currentCooldownMs() == 300000UL);
  CHECK(!guard.canAttempt(130000U + 299999UL, false, false));
  CHECK(guard.canAttempt(130000U + 300000UL, false, false));

  guard.recordAttempt(435000U, false);  // 3rd miss -> 15m (900s)
  CHECK(guard.consecutiveFailures() == 3U);
  CHECK(guard.currentCooldownMs() == 900000UL);
  CHECK(!guard.canAttempt(435000U + 899999UL, false, false));
  CHECK(guard.canAttempt(435000U + 900000UL, false, false));

  guard.recordAttempt(1400000U, false);  // 4th+ miss caps at 15m
  CHECK(guard.currentCooldownMs() == 900000UL);

  // Successful discovery clears discoveryNeeded and resets backoff to 2m
  guard.recordAttempt(2350000U, true);
  CHECK(!guard.isDiscoveryNeeded());
  CHECK(guard.consecutiveFailures() == 0U);
  CHECK(guard.currentCooldownMs() == 120000UL);

  // clearDiscoveryNeeded() also resets progressive backoff
  guard.markDiscoveryNeeded();
  guard.recordAttempt(2400000U, false);
  guard.recordAttempt(2530000U, false);
  CHECK(guard.currentCooldownMs() == 300000UL);
  guard.clearDiscoveryNeeded();
  CHECK(!guard.isDiscoveryNeeded());
  CHECK(guard.consecutiveFailures() == 0U);
  CHECK(guard.currentCooldownMs() == 120000UL);

  // 32-bit wraparound safety
  const uint32_t w = 0xFFFF0000U;
  guard.recordAttempt(w, false);
  CHECK(!guard.canAttempt(static_cast<uint32_t>(w + 119999UL), false, false));
  CHECK(guard.canAttempt(static_cast<uint32_t>(w + 120000UL), false, false));

  // Gesture priority mode: overrides userInteractiveActive & 2m..15m background lockout after
  // kGestureMinGapMs (6000ms), while blocking back-to-back scan floods within < 6000ms!
  guard.reset();
  guard.recordAttempt(10000U, false);
  guard.recordAttempt(140000U, false);
  guard.recordAttempt(450000U, false);  // 15m (900s) background lockout active!
  CHECK(guard.currentCooldownMs() == 900000UL);
  CHECK(!guard.canAttempt(457000U, false, false, /*gesturePriority=*/false));
  CHECK(!guard.canAttempt(450350U, true, false, /*gesturePriority=*/true));   // +350ms < 6s blocked
  CHECK(!guard.canAttempt(455999U, true, false, /*gesturePriority=*/true));   // +5999ms < 6s blocked
  CHECK(guard.canAttempt(456000U, true, false, /*gesturePriority=*/true));    // +6000ms >= 6s allowed!
}

void testIdempotentPowerRetryQueue() {
  notifier::IdempotentPowerRetryQueue q;

  CHECK(!q.hasPending());
  CHECK(!q.isAttemptDue(100U));
  CHECK(!q.enqueue(notifier::PowerActionKind::None, notifier::PowerActionOrigin::LocalKnob, 0U, 100U));

  // 1. Enqueue bedside wave seq=1 -> due immediately, retries at +250ms and +600ms
  CHECK(q.enqueue(notifier::PowerActionKind::Toggle, notifier::PowerActionOrigin::BedsideWave, 1U, 1000U));
  CHECK(q.hasPending());
  CHECK(q.isAttemptDue(1000U));
  // Duplicate seq=1 while queued is rejected idempotently!
  CHECK(q.isDuplicateSeq(1U));
  CHECK(!q.enqueue(notifier::PowerActionKind::Toggle, notifier::PowerActionOrigin::BedsideWave, 1U, 1050U));

  // Attempt 1 fails at 1100ms -> schedules retry #1 in 250ms
  CHECK(q.onAttemptResult(false, 1100U));
  CHECK(q.hasPending());
  CHECK(q.current().attemptsDone == 1U);
  CHECK(!q.isAttemptDue(1349U));
  CHECK(q.isAttemptDue(1350U));

  // Attempt 2 fails at 1400ms -> schedules retry #2 in 600ms
  CHECK(q.onAttemptResult(false, 1400U));
  CHECK(q.hasPending());
  CHECK(q.current().attemptsDone == 2U);
  CHECK(!q.isAttemptDue(1999U));
  CHECK(q.isAttemptDue(2000U));

  // Attempt 3 succeeds at 2050ms -> queue clears, seq=1 remains in completed history!
  CHECK(!q.onAttemptResult(true, 2050U));
  CHECK(!q.hasPending());
  CHECK(q.isDuplicateSeq(1U));
  CHECK(!q.enqueue(notifier::PowerActionKind::Toggle, notifier::PowerActionOrigin::BedsideWave, 1U, 2100U));

  // 2. seq=0 (local knob long-press / legacy curl) NEVER false-deduplicates
  CHECK(!q.isDuplicateSeq(0U));
  CHECK(q.enqueue(notifier::PowerActionKind::Toggle, notifier::PowerActionOrigin::LocalKnob, 0U, 3000U));
  CHECK(!q.onAttemptResult(true, 3020U));
  CHECK(q.enqueue(notifier::PowerActionKind::Toggle, notifier::PowerActionOrigin::LocalKnob, 0U, 3500U));
  // Exhaust all 3 attempts on failure -> clears cleanly
  CHECK(q.onAttemptResult(false, 3510U));
  CHECK(q.onAttemptResult(false, 3800U));
  CHECK(!q.onAttemptResult(false, 4500U));
  CHECK(!q.hasPending());

  // 3. Ring-buffer eviction after 8 unique sequence IDs (seq 2..9 evicts seq 1)
  for (uint32_t s = 2U; s <= 9U; ++s) {
    q.recordCompletedSeq(s);
  }
  CHECK(!q.isDuplicateSeq(1U));  // Evicted oldest
  for (uint32_t s = 2U; s <= 9U; ++s) {
    CHECK(q.isDuplicateSeq(s));
  }

  // 4. 32-bit millis() wraparound on retry timer
  const uint32_t w = 0xFFFFFF80U;
  CHECK(q.enqueue(notifier::PowerActionKind::SetOn, notifier::PowerActionOrigin::HttpPower, 0U, w));
  CHECK(q.onAttemptResult(false, w));
  CHECK(!q.isAttemptDue(static_cast<uint32_t>(w + 249U)));
  CHECK(q.isAttemptDue(static_cast<uint32_t>(w + 250U)));

  // 5. enqueueAfterInitialFailure schedules remaining 2 retries (+250ms, +600ms) & deduplicates seq
  q.reset();
  CHECK(q.enqueueAfterInitialFailure(
      notifier::PowerActionKind::Toggle, notifier::PowerActionOrigin::BedsideWave, 42U, 5000U));
  CHECK(q.hasPending());
  CHECK(q.current().attemptsDone == 1U);
  CHECK(q.isDuplicateSeq(42U));
  CHECK(!q.enqueue(notifier::PowerActionKind::Toggle, notifier::PowerActionOrigin::BedsideWave, 42U, 5050U));
  CHECK(!q.isAttemptDue(5249U));
  CHECK(q.isAttemptDue(5250U));
  CHECK(q.onAttemptResult(false, 5260U));  // Attempt 2 fails -> schedules Attempt 3 at +600ms
  CHECK(q.current().attemptsDone == 2U);
  CHECK(!q.isAttemptDue(5859U));
  CHECK(q.isAttemptDue(5860U));
  CHECK(!q.onAttemptResult(false, 5870U));  // Attempt 3 fails -> exhausted cleanly
  CHECK(!q.hasPending());
  CHECK(q.isDuplicateSeq(42U));  // seq=42 still remembered against late HTTP retry

  // 6. resolveToggleTarget locks concrete SetOn/SetOff across retries (prevents double-toggle
  //    when Attempt 1 packet took effect on bulb and only the ACK was delayed/dropped), while
  //    a subsequent distinct Toggle inverts the pending resolved target cleanly.
  q.reset();
  CHECK(q.enqueue(
      notifier::PowerActionKind::Toggle, notifier::PowerActionOrigin::BedsideWave, 77U, 6000U));
  CHECK(q.current().kind == notifier::PowerActionKind::Toggle);
  q.resolveToggleTarget(true);
  CHECK(q.current().kind == notifier::PowerActionKind::SetOn);
  CHECK(q.onAttemptResult(false, 6100U));  // ACK dropped on Attempt 1
  CHECK(q.current().kind == notifier::PowerActionKind::SetOn);  // Remains SetOn for Retry #1!
  // Distinct new wave seq=78 arriving while SetOn is pending flips target to SetOff
  CHECK(q.enqueue(
      notifier::PowerActionKind::Toggle, notifier::PowerActionOrigin::BedsideWave, 78U, 6200U));
  CHECK(q.current().kind == notifier::PowerActionKind::SetOff);
  CHECK(q.current().attemptsDone == 0U);
}

void testButtonEdgeReplayBufferPreservesMultiClicksAcrossStalls() {
  // 1. Double-click occurring entirely inside a 500ms TCP connect() stall -> Tube White 70%!
  PortalStateMachine fsm;
  notifier::ButtonEdgeReplayBuffer buf;
  fsm.pollButton(false, 10U);
  CHECK(!fsm.isWarmWhite());

  CHECK(buf.pushFromIsr(true, 50U));
  CHECK(buf.pushFromIsr(false, 130U));
  CHECK(buf.pushFromIsr(true, 240U));
  CHECK(buf.pushFromIsr(false, 320U));

  // Main loop wakes at t=500ms with button already released (false)
  CHECK(buf.drainToFsm(fsm, false, 500U, PortalStateMachine::kDebounceMs));
  // Advance past 350ms multi-click window from 2nd release (350 + 350 = 700ms)
  CHECK(!buf.drainToFsm(fsm, false, 720U, PortalStateMachine::kDebounceMs));
  CHECK(fsm.isWarmWhite() && fsm.isTubeWhite());
  CHECK(fsm.brightnessPct() == 70 && fsm.tempPct() == 100);

  // 2. Triple-click WITH mechanical contact bounce during a 450ms stall -> Warm Cozy Light 70%!
  PortalStateMachine fsm3;
  buf.reset();
  fsm3.pollButton(false, 900U);
  // Tap 1 with <10ms contact bounce
  CHECK(buf.pushFromIsr(true, 1000U));
  CHECK(buf.pushFromIsr(false, 1004U));
  CHECK(buf.pushFromIsr(true, 1007U));
  CHECK(buf.pushFromIsr(false, 1080U));
  // Tap 2
  CHECK(buf.pushFromIsr(true, 1170U));
  CHECK(buf.pushFromIsr(false, 1245U));
  // Tap 3
  CHECK(buf.pushFromIsr(true, 1330U));
  CHECK(buf.pushFromIsr(false, 1405U));

  CHECK(buf.drainToFsm(fsm3, false, 1450U, PortalStateMachine::kDebounceMs));
  CHECK(fsm3.isWarmWhite() && fsm3.isCozyWarmLight());
  CHECK(fsm3.brightnessPct() == 70 && fsm3.tempPct() == 0);

  // 3. Extreme bounce ring saturation (>16 edges ending in pressed=true) preserves final polarity
  // without mutating already-published [tail..head) slots.
  PortalStateMachine fsmHold;
  buf.reset();
  fsmHold.pollButton(false, 2000U);
  for (uint32_t i = 0U; i < 20U; ++i) {
    const bool ok = buf.pushFromIsr((i % 2U) == 0U, 2100U + i);
    if (i < 15U) {
      CHECK(ok);
    } else {
      CHECK(!ok);
    }
  }
  CHECK(!buf.pushFromIsr(true, 2125U));  // Final settled press captured in SPSC overflow seqlock cell
  CHECK(buf.droppedCount() == 6U);
  CHECK(buf.drainToFsm(fsmHold, true, 3700U, PortalStateMachine::kDebounceMs));
  CHECK(fsmHold.consumePowerToggleRequested());

  // 4. Saturation ending in release (pressed=false) after valid double-click neither loses the
  // published double-click slots in [0..14) nor leaves the FSM stuck thinking button is held!
  PortalStateMachine fsmSatRel;
  buf.reset();
  fsmSatRel.pollButton(false, 4000U);
  // Valid double-click occupies first 4 slots:
  CHECK(buf.pushFromIsr(true, 4050U));
  CHECK(buf.pushFromIsr(false, 4120U));
  CHECK(buf.pushFromIsr(true, 4220U));
  CHECK(buf.pushFromIsr(false, 4290U));
  // Followed by 18 rapid <5ms sub-debounce contact noise glitches ending in released (false) at 4340ms:
  for (uint32_t i = 0U; i < 18U; ++i) {
    buf.pushFromIsr((i % 2U) == 0U, 4310U + i);
  }
  CHECK(!buf.pushFromIsr(false, 4340U));
  // 2nd release debounces at 4340 + 30 = 4370ms; 350ms multi-click window finalizes at >= 4720ms:
  CHECK(buf.drainToFsm(fsmSatRel, false, 4730U, PortalStateMachine::kDebounceMs));
  CHECK(fsmSatRel.isWarmWhite() && fsmSatRel.isTubeWhite());
  // Advance 2 full seconds: because final settled overflow state was false, NO phantom long-press fires!
  CHECK(!buf.drainToFsm(fsmSatRel, false, 6800U, PortalStateMachine::kDebounceMs));
  CHECK(!fsmSatRel.consumePowerToggleRequested());

  // 5. drainToFsmWithLiveRead samples GPIO AFTER snapshotting ring (prevents backwards time-travel
  //    clobber when ISR pushes a release edge right as pollPortalInputsFast runs)
  PortalStateMachine fsmLive;
  buf.reset();
  fsmLive.pollButton(false, 7000U);
  // Tap 1 press already debounced before poll
  fsmLive.pollButton(true, 7050U);
  fsmLive.pollButton(true, 7090U);
  // ISR fires Tap 1 release right before snapshot; live GPIO read returns false (post-release)
  CHECK(buf.pushFromIsr(false, 7120U));
  bool sampledPressed = true;
  CHECK(buf.drainToFsmWithLiveRead(
      fsmLive,
      [&]() {
        // Simulate another ISR edge (Tap 2 press) arriving AFTER snapshot but BEFORE digitalRead!
        (void)buf.pushFromIsr(true, 7220U);
        return true;
      },
      []() { return 7220U; },
      sampledPressed,
      PortalStateMachine::kDebounceMs));
  CHECK(sampledPressed);
  // Tap 2 release arrives during 500ms TCP connect stall
  CHECK(buf.pushFromIsr(false, 7300U));
  CHECK(buf.drainToFsmWithLiveRead(
      fsmLive,
      []() { return false; },
      []() { return 7700U; },
      sampledPressed,
      PortalStateMachine::kDebounceMs));
  CHECK(!sampledPressed);
  CHECK(fsmLive.isWarmWhite() && fsmLive.isTubeWhite());

  // 6. Concurrent dual-thread SPSC producer/consumer stress test (10,000 ISR edges + bursts)
  //    verifying final settled polarity is NEVER lost across arbitrary ring saturation/preemption!
  notifier::ButtonEdgeReplayBuffer concurrentBuf;
  PortalStateMachine concurrentFsm;
  concurrentFsm.pollButton(false, 10U);
  std::atomic<bool> livePin{false};
  std::atomic<uint32_t> simClockMs{100U};
  std::atomic<bool> producerDone{false};

  std::thread isrThread([&]() {
    uint32_t t = 100U;
    for (int i = 0; i < 10000; ++i) {
      const bool level = ((i % 2) == 0);  // Ends on i=9999 -> level=false (released)
      t += 1U;
      simClockMs.store(t, std::memory_order_relaxed);
      livePin.store(level, std::memory_order_release);
      (void)concurrentBuf.pushFromIsr(level, t);
    }
    producerDone.store(true, std::memory_order_release);
  });

  while (!producerDone.load(std::memory_order_acquire)) {
    bool obs = false;
    (void)concurrentBuf.drainToFsmWithLiveRead(
        concurrentFsm,
        [&]() { return livePin.load(std::memory_order_acquire); },
        [&]() { return simClockMs.load(std::memory_order_relaxed); },
        obs,
        PortalStateMachine::kDebounceMs);
  }
  isrThread.join();

  // Final drain + 2000ms idle advance: button ended released (false), so NO stuck long-press!
  bool finalObs = true;
  const uint32_t endMs = simClockMs.load(std::memory_order_relaxed);
  (void)concurrentBuf.drainToFsmWithLiveRead(
      concurrentFsm,
      [&]() { return livePin.load(std::memory_order_acquire); },
      [&]() { return endMs + 50U; },
      finalObs,
      PortalStateMachine::kDebounceMs);
  CHECK(!finalObs);
  (void)concurrentFsm.consumePowerToggleRequested();
  (void)concurrentBuf.drainToFsm(
      concurrentFsm, false, endMs + 2200U, PortalStateMachine::kDebounceMs);
  CHECK(!concurrentFsm.consumePowerToggleRequested());
}

void testStripControlLoopIdempotencyCoalescingAndRetries() {
  notifier::StripControlLoop loop;

  CHECK(!loop.hasPending());
  CHECK(!loop.isInFlight());
  CHECK(!loop.isDispatchDue(1000U));
  CHECK(notifier::StripControlLoop::overrideHoldMsForParty(true) == 14400000UL);
  CHECK(notifier::StripControlLoop::overrideHoldMsForParty(false) == 30600000UL);

  // 1. Known OFF -> enqueueGestureToggle resolves SetParty immediately (0ms dispatch delay)
  bool optParty = false;
  bool preempt = true;
  CHECK(loop.enqueueGestureToggle(true, false, 101U, 1000U, optParty, preempt));
  CHECK(optParty);
  CHECK(!preempt);
  CHECK(loop.hasPending() && !loop.isInFlight());
  CHECK(loop.current().kind == notifier::StripActionKind::SetParty);
  CHECK(loop.current().seq == 101U && loop.current().epoch == 1U);
  CHECK(loop.isDispatchDue(1000U));

  // Duplicate seq=101 while queued is rejected idempotently
  CHECK(loop.isDuplicateSeq(101U));
  CHECK(!loop.enqueueGestureToggle(true, false, 101U, 1020U, optParty, preempt));
  CHECK(optParty);
  CHECK(!preempt);

  // Mark dispatched -> inFlight blocks duplicate dispatch
  const auto dispatched1 = loop.markDispatched();
  CHECK(dispatched1.epoch == 1U && loop.isInFlight());
  CHECK(!loop.isDispatchDue(1050U));

  // Attempt 1 fails at 2100ms -> schedules Retry #1 in 350ms (2450ms)
  bool exhausted = true;
  CHECK(loop.onAttemptCompleted(1U, false, true, 2100U, true, exhausted));
  CHECK(!exhausted);
  CHECK(loop.hasPending() && !loop.isInFlight());
  CHECK(loop.current().attemptsDone == 1U);
  CHECK(!loop.isDispatchDue(2449U));
  CHECK(loop.isDispatchDue(2450U));

  // Attempt 2 fails at 3200ms -> schedules Retry #2 in 900ms (4100ms)
  (void)loop.markDispatched();
  CHECK(loop.onAttemptCompleted(1U, false, true, 3200U, true, exhausted));
  CHECK(!exhausted && loop.current().attemptsDone == 2U);
  CHECK(!loop.isDispatchDue(4099U));
  CHECK(loop.isDispatchDue(4100U));

  // Attempt 3 succeeds at 5000ms -> loop stops cleanly, seq=101 stays in dedup ring!
  (void)loop.markDispatched();
  CHECK(!loop.onAttemptCompleted(1U, true, true, 5000U, true, exhausted));
  CHECK(!exhausted && !loop.hasPending());
  CHECK(loop.isDuplicateSeq(101U));
  CHECK(!loop.enqueueGestureToggle(true, true, 101U, 5050U, optParty, preempt));

  // 2. Mid-flight preemption & latest-intent coalescing + 120ms post-burst socket settle guard:
  //    Known Party ON -> seq=102 starts SetOff (epoch=2), then mid-flight seq=103 flips back to
  //    SetParty (epoch=3) and preempts epoch=2!
  CHECK(loop.enqueueGestureToggle(true, true, 102U, 5060U, optParty, preempt));
  CHECK(!optParty && !preempt);
  CHECK(loop.current().kind == notifier::StripActionKind::SetOff && loop.current().epoch == 2U);
  // Respects 120ms socket settle gap after 5000ms completion (5000..5119ms held, 5120ms ready)
  CHECK(!loop.isDispatchDue(5119U));
  CHECK(loop.isDispatchDue(5120U));
  (void)loop.markDispatched();

  // New distinct gesture seq=103 arrives at 5300ms while epoch=2 is inFlight!
  CHECK(loop.enqueueGestureToggle(true, true, 103U, 5300U, optParty, preempt));
  CHECK(optParty && preempt);
  CHECK(loop.current().kind == notifier::StripActionKind::SetParty);
  CHECK(loop.current().epoch == 3U && loop.current().attemptsDone == 0U);

  // Aborted epoch=2 finishes at 5312ms -> ignored for epoch=3's retry count, stamps 120ms socket gap
  CHECK(!loop.onAttemptCompleted(2U, false, false, 5312U, true, exhausted));
  CHECK(!exhausted);
  CHECK(loop.hasPending() && loop.current().epoch == 3U && loop.current().attemptsDone == 0U);
  CHECK(!loop.isDispatchDue(5431U));  // 5312 + 119 < 120ms
  CHECK(loop.isDispatchDue(5432U));   // 5312 + 120ms -> dispatches epoch=3 cleanly!
  (void)loop.markDispatched();
  CHECK(!loop.onAttemptCompleted(3U, true, true, 6300U, true, exhausted));
  CHECK(!loop.hasPending());

  // 3. Cold-boot (!stateKnown) ToggleParty hardware-readback resolution & 3-attempt exhaustion
  CHECK(loop.enqueueGestureToggle(false, false, 104U, 7000U, optParty, preempt));
  CHECK(optParty);
  CHECK(loop.current().kind == notifier::StripActionKind::ToggleParty);
  const uint32_t coldEpoch = loop.markDispatched().epoch;
  // Attempt 1 fails BEFORE 0x81 status could be read (targetResolved=false) -> stays ToggleParty!
  CHECK(loop.onAttemptCompleted(coldEpoch, false, true, 7600U, false, exhausted));
  CHECK(!exhausted && loop.current().kind == notifier::StripActionKind::ToggleParty);
  // Attempt 2 reads 0x81 (strip was already Party -> targetResolved=true, resolvedPartyOn=false=Off)
  // and fails transiently during turnOff -> locks concrete SetOff for Attempt 3!
  (void)loop.markDispatched();
  CHECK(loop.onAttemptCompleted(coldEpoch, false, false, 8400U, true, exhausted));
  CHECK(!exhausted && loop.current().kind == notifier::StripActionKind::SetOff);
  // Attempt 3 fails -> exhausts cleanly with outExhaustedFailure=true
  (void)loop.markDispatched();
  CHECK(!loop.onAttemptCompleted(coldEpoch, false, false, 9500U, true, exhausted));
  CHECK(exhausted && !loop.hasPending());
  CHECK(loop.isDuplicateSeq(104U));

  // 3b. Cold-boot ToggleParty mid-settle live resolution + 2nd gesture inversion:
  //     When hardware was already Party ON, worker's 0x81 query locks resolveToggleTarget(false)
  //     immediately so a 2nd gesture arriving during turnOff()'s 450ms settle flips OFF -> PARTY!
  CHECK(loop.enqueueGestureToggle(false, false, 105U, 10000U, optParty, preempt));
  const uint32_t midSettleEpoch = loop.markDispatched().epoch;
  loop.resolveToggleTarget(midSettleEpoch, false);
  CHECK(loop.current().kind == notifier::StripActionKind::SetOff);
  CHECK(!loop.optimisticPartyOn());
  // Stale epoch resolveToggleTarget must be a strict no-op
  loop.resolveToggleTarget(midSettleEpoch - 1U, true);
  CHECK(!loop.optimisticPartyOn());
  // 2nd distinct gesture arriving mid-settle preempts SetOff and flips target back to SetParty!
  CHECK(loop.enqueueGestureToggle(false, false, 106U, 10250U, optParty, preempt));
  CHECK(optParty && preempt);
  CHECK(loop.current().kind == notifier::StripActionKind::SetParty);
  loop.cancel();

  // 4. seq=0 never deduplicates; 8-slot ring evicts oldest after 8 newer IDs; 32-bit wraparound safe
  CHECK(!loop.isDuplicateSeq(0U));
  for (uint32_t s = 200U; s < 208U; ++s) {
    loop.recordCompletedSeq(s);
  }
  CHECK(!loop.isDuplicateSeq(101U) && !loop.isDuplicateSeq(104U));
  for (uint32_t s = 200U; s < 208U; ++s) {
    CHECK(loop.isDuplicateSeq(s));
  }

  const uint32_t w = 0xFFFFFF90U;
  CHECK(loop.enqueueGestureToggle(true, false, 0U, w, optParty, preempt));
  const uint32_t wrapEpoch = loop.markDispatched().epoch;
  CHECK(loop.onAttemptCompleted(wrapEpoch, false, true, w, true, exhausted));
  CHECK(!loop.isDispatchDue(static_cast<uint32_t>(w + 349U)));
  CHECK(loop.isDispatchDue(static_cast<uint32_t>(w + 350U)));
  loop.cancel();
  CHECK(!loop.hasPending());

  // 5. Explicit SetParty / SetOff (`POST /portal` `strip_party` / CLI `strip party`)
  loop.reset();
  CHECK(loop.enqueueExplicitParty(true, 301U, 12000U, preempt));
  CHECK(!preempt && loop.hasPending() && loop.optimisticPartyOn());
  CHECK(loop.current().kind == notifier::StripActionKind::SetParty);
  CHECK(!loop.enqueueExplicitParty(true, 301U, 12010U, preempt));  // Duplicate seq rejected
  const uint32_t partyInFlightEpoch = loop.markDispatched().epoch;

  // Same-polarity explicit SetParty while already inFlight coalesces WITHOUT aborting worker!
  CHECK(loop.enqueueExplicitParty(true, 302U, 12050U, preempt));
  CHECK(!preempt && loop.isInFlight() && loop.current().epoch == partyInFlightEpoch);
  CHECK(loop.current().seq == 302U && loop.isDuplicateSeq(302U));

  // Explicit OFF with seq=303U (opposite target) DOES preempt in-flight SetParty
  CHECK(loop.enqueueExplicitParty(false, 303U, 12100U, preempt));
  CHECK(preempt && loop.hasPending() && !loop.isInFlight() && !loop.optimisticPartyOn());
  CHECK(loop.current().kind == notifier::StripActionKind::SetOff);
  CHECK(loop.current().epoch != partyInFlightEpoch);

  // If SetOff failed once and is waiting in 350ms retry sleep, fresh explicit OFF wakes immediately
  const uint32_t offRetryEpoch = loop.markDispatched().epoch;
  CHECK(loop.onAttemptCompleted(offRetryEpoch, false, false, 12500U, true, exhausted));
  CHECK(!loop.isDispatchDue(12700U));  // 200ms < 350ms retry backoff
  CHECK(loop.enqueueExplicitParty(false, 0U, 12700U, preempt));
  CHECK(!preempt && loop.current().epoch == offRetryEpoch && loop.current().attemptsDone == 0U);
  CHECK(loop.isDispatchDue(12700U));   // 200ms >= 120ms socket settle gap -> immediate retry!

  // Cold-boot unresolved ToggleParty in-flight IS preempted by deterministic explicit SetOff/SetParty
  loop.cancel();
  CHECK(loop.enqueueGestureToggle(false, false, 304U, 13000U, optParty, preempt));
  (void)loop.markDispatched();
  CHECK(loop.enqueueExplicitParty(false, 305U, 13050U, preempt));
  CHECK(preempt && !loop.isInFlight() && loop.current().kind == notifier::StripActionKind::SetOff);

  // Subsequent bedside toggle inverts pending SetOff -> SetParty
  CHECK(loop.enqueueGestureToggle(false, false, 306U, 13150U, optParty, preempt));
  CHECK(optParty && !preempt);
  CHECK(loop.current().kind == notifier::StripActionKind::SetParty);
  loop.cancel();
  CHECK(!loop.hasPending());
}

}  // namespace

int main() {
  testLiveBulbPacerAntiFloodAndTwoGear();
  testLiveBulbPacerZombieSocketDetectionAndRollover();
  testDiscoveryCooldownGuard();
  testIdempotentPowerRetryQueue();
  testButtonEdgeReplayBufferPreservesMultiClicksAcrossStalls();
  testStripControlLoopIdempotencyCoalescingAndRetries();
  std::printf("PASS: bulb_pacing_policy unit tests (%d/%d checks passed)\n", g_passed, g_passed);
  return 0;
}
