#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "wave_gesture.h"

namespace {

int g_passed = 0;

void check(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    std::exit(1);
  }
  ++g_passed;
}

struct Frame16 {
  std::array<int16_t, 16> dist{};
  std::array<uint8_t, 16> status{};
};

Frame16 makeClearFrame() {
  Frame16 f;
  f.dist.fill(1800);
  f.status.fill(5);
  return f;
}

Frame16 makeHandFrame(int16_t distMm, size_t validZones, uint8_t st = 5) {
  Frame16 f = makeClearFrame();
  for (size_t i = 0; i < validZones && i < 16U; ++i) {
    f.dist[i] = distMm;
    f.status[i] = st;
  }
  return f;
}

void testFrameEvaluation() {
  hotspot::WaveConfig cfg{};

  // Null / zero-count safe
  auto sNull = hotspot::WaveGestureDetector::evaluateFrame(nullptr, nullptr, 16, cfg);
  check(!sNull.handPresent && sNull.inRangeZones == 0, "null buffers return empty stats");

  // Valid hand with statuses 5, 6, 9, 10 across >=2 zones
  for (uint8_t goodSt : {uint8_t{5}, uint8_t{6}, uint8_t{9}, uint8_t{10}}) {
    Frame16 fg = makeHandFrame(150, 2, goodSt);
    auto sg = hotspot::WaveGestureDetector::evaluateFrame(fg.dist.data(), fg.status.data(), 16, cfg);
    check(sg.handPresent && sg.inRangeZones == 2 && sg.nearestMm == 150,
          "valid close-range ST ULD target_status accepted across 2 zones");
  }

  // Invalid statuses (0, 2, 4, 12, 255) rejected
  for (uint8_t badSt : {uint8_t{0}, uint8_t{2}, uint8_t{4}, uint8_t{12}, uint8_t{255}}) {
    Frame16 fb = makeHandFrame(120, 16, badSt);
    auto sb = hotspot::WaveGestureDetector::evaluateFrame(fb.dist.data(), fb.status.data(), 16, cfg);
    check(!sb.handPresent && sb.inRangeZones == 0, "invalid target_status rejected");
  }

  // Only 1 valid zone (< minValidZones=2) rejected
  Frame16 f1 = makeHandFrame(150, 1, 5);
  auto s1 = hotspot::WaveGestureDetector::evaluateFrame(f1.dist.data(), f1.status.data(), 16, cfg);
  check(!s1.handPresent && s1.inRangeZones == 1, "single-pixel noise (<2 zones) rejected");

  // Distance bounds: <25mm and >500mm ignored; 25mm and 500mm inclusive
  Frame16 fTooClose = makeHandFrame(24, 8, 5);
  Frame16 fTooFar = makeHandFrame(501, 8, 5);
  Frame16 fMinEdge = makeHandFrame(25, 2, 5);
  Frame16 fMaxEdge = makeHandFrame(500, 2, 5);
  check(!hotspot::WaveGestureDetector::evaluateFrame(fTooClose.dist.data(), fTooClose.status.data(), 16, cfg).handPresent,
        "<25mm dust/cover rejected");
  check(!hotspot::WaveGestureDetector::evaluateFrame(fTooFar.dist.data(), fTooFar.status.data(), 16, cfg).handPresent,
        ">500mm distant background rejected");
  check(hotspot::WaveGestureDetector::evaluateFrame(fMinEdge.dist.data(), fMinEdge.status.data(), 16, cfg).handPresent,
        "25mm lower edge inclusive");
  check(hotspot::WaveGestureDetector::evaluateFrame(fMaxEdge.dist.data(), fMaxEdge.status.data(), 16, cfg).handPresent,
        "500mm upper edge inclusive");

  // Per-zone baseline subtraction: d + 60 <= base required for foreground
  std::array<int16_t, 16> base{};
  base[0] = 180;
  base[1] = 180;
  Frame16 fMasked = makeHandFrame(130, 2, 5);  // 130 + 60 = 190 > 180 -> masked
  auto sMasked = hotspot::WaveGestureDetector::evaluateFrame(
      fMasked.dist.data(), fMasked.status.data(), 16, cfg, base.data());
  check(!sMasked.handPresent && sMasked.inRangeZones == 0 && sMasked.rawInRangeZones == 2 &&
            sMasked.maskedZones == 2,
        "clutter within <60mm of baseline is subtracted");

  Frame16 fCloser = makeHandFrame(120, 2, 5);  // 120 + 60 = 180 <= 180 -> foreground!
  auto sCloser = hotspot::WaveGestureDetector::evaluateFrame(
      fCloser.dist.data(), fCloser.status.data(), 16, cfg, base.data());
  check(sCloser.handPresent && sCloser.inRangeZones == 2 && sCloser.nearestMm == 120,
        "hand >=60mm closer than clutter baseline triggers foreground");

  // Near-field (<85mm) baseline non-dead-zoning: when static clutter sits at 75mm (where 75-60=15 < 25mm),
  // stationary jitter (+/-18mm -> 57..93mm) stays masked while a close hand pass at 25..35mm triggers!
  base[0] = 75;
  base[1] = 75;
  Frame16 fNearJitter = makeHandFrame(57, 2, 5);
  check(!hotspot::WaveGestureDetector::evaluateFrame(
            fNearJitter.dist.data(), fNearJitter.status.data(), 16, cfg, base.data())
             .handPresent,
        "<85mm near-field baseline still masks +/-18mm stationary clutter jitter");
  Frame16 fNearHand = makeHandFrame(32, 2, 5);  // 75 - 32 = 43mm >= 40mm minSep & <= 40mm nearFieldLimit
  auto sNearHand = hotspot::WaveGestureDetector::evaluateFrame(
      fNearHand.dist.data(), fNearHand.status.data(), 16, cfg, base.data());
  check(sNearHand.handPresent && sNearHand.inRangeZones == 2 && sNearHand.nearestMm == 32,
        "<85mm near-field baseline detects close 32mm hand pass without dead-zoning");
}

void testQuickWaveAndCooldown() {
  hotspot::WaveGestureDetector det;
  Frame16 clear = makeClearFrame();
  Frame16 hand = makeHandFrame(160, 4, 5);

  check(det.state() == hotspot::WaveState::Idle, "starts Idle");
  check(det.update(hand.dist.data(), hand.status.data(), 16, 1000) == hotspot::WaveEvent::None,
        "hand enter -> Present, no toggle yet");
  check(det.state() == hotspot::WaveState::Present, "state is Present");

  // Still present at +67ms (2nd 15Hz frame) and +150ms (3rd frame)
  check(det.update(hand.dist.data(), hand.status.data(), 16, 1067) == hotspot::WaveEvent::None,
        "2nd frame mid-wave does not toggle early");
  check(det.update(hand.dist.data(), hand.status.data(), 16, 1150) == hotspot::WaveEvent::None,
        "3rd frame mid-wave does not toggle early");

  // Leaves at +220ms -> Toggle + Cooldown
  check(det.update(clear.dist.data(), clear.status.data(), 16, 1220) == hotspot::WaveEvent::Toggle,
        "220ms wave triggers Toggle");
  check(det.state() == hotspot::WaveState::Cooldown, "enters Cooldown after Toggle");

  // Another wave during 750ms cooldown must NOT trigger
  check(det.update(hand.dist.data(), hand.status.data(), 16, 1500) == hotspot::WaveEvent::None,
        "hand during cooldown ignored");
  check(det.update(clear.dist.data(), clear.status.data(), 16, 1700) == hotspot::WaveEvent::None,
        "release during cooldown ignored");
  check(det.state() == hotspot::WaveState::Cooldown, "still in cooldown at +480ms");

  // After 750ms cooldown (1220 + 750 = 1970) with clear FOV -> Idle
  check(det.update(clear.dist.data(), clear.status.data(), 16, 1970) == hotspot::WaveEvent::None,
        "cooldown expires cleanly");
  check(det.state() == hotspot::WaveState::Idle, "returned to Idle");
}

void testShortNoiseSpikeIgnored() {
  hotspot::WaveGestureDetector det;
  Frame16 clear = makeClearFrame();
  Frame16 narrow3 = makeHandFrame(140, 3, 5);
  Frame16 narrow2 = makeHandFrame(140, 2, 5);
  Frame16 fullHand5 = makeHandFrame(160, 5, 5);

  // 1) Sub-threshold duration (30ms < 45ms, even with 5 zones across 2 samples) ignored
  check(det.update(fullHand5.dist.data(), fullHand5.status.data(), 16, 5000) == hotspot::WaveEvent::None,
        "spike start");
  check(det.update(fullHand5.dist.data(), fullHand5.status.data(), 16, 5015) == hotspot::WaveEvent::None,
        "15ms sample 2");
  check(det.update(clear.dist.data(), clear.status.data(), 16, 5030) == hotspot::WaveEvent::None,
        "30ms spike ignored (<45ms)");
  check(det.state() == hotspot::WaveState::Idle, "30ms spike returns directly to Idle");

  // 2) Single-frame 15Hz spike with <4 zones (2..3 zones) MUST be rejected!
  check(det.update(narrow3.dist.data(), narrow3.status.data(), 16, 6000) == hotspot::WaveEvent::None,
        "15Hz 1-frame 3-zone spike start");
  check(det.update(clear.dist.data(), clear.status.data(), 16, 6080) == hotspot::WaveEvent::None,
        "80ms 1-frame 3-zone spike rejected (needs >=4 zones for 1-frame or >=2 frames)");
  check(det.state() == hotspot::WaveState::Idle, "1-frame 80ms 3-zone spike returns to Idle");

  check(det.update(narrow2.dist.data(), narrow2.status.data(), 16, 7000) == hotspot::WaveEvent::None,
        "120ms 1-frame 2-zone spike start");
  check(det.update(clear.dist.data(), clear.status.data(), 16, 7120) == hotspot::WaveEvent::None,
        "120ms 1-frame 2-zone spike rejected");
  check(det.state() == hotspot::WaveState::Idle, "1-frame 120ms 2-zone spike returns to Idle");

  // 3) Fast 1-frame 15Hz full-hand flick (>=4 zones, 67ms transit) succeeds!
  check(det.update(fullHand5.dist.data(), fullHand5.status.data(), 16, 7500) == hotspot::WaveEvent::None,
        "1-frame fast full-hand flick enter");
  check(det.update(clear.dist.data(), clear.status.data(), 16, 7567) == hotspot::WaveEvent::Toggle,
        "1-frame 67ms >=4-zone fast flick triggers Toggle");
  check(det.state() == hotspot::WaveState::Cooldown, "1-frame fast flick enters Cooldown");
  det.update(clear.dist.data(), clear.status.data(), 16, 8400);
  check(det.state() == hotspot::WaveState::Idle, "cooldown clears before 2-frame test");

  // 4) Narrow 2-zone 2-frame swipe at 15Hz (enter 9000, frame2 9050, clear 9100 -> held 100ms) succeeds!
  check(det.update(narrow2.dist.data(), narrow2.status.data(), 16, 9000) == hotspot::WaveEvent::None,
        "2-frame 2-zone swipe frame 1");
  check(det.update(narrow2.dist.data(), narrow2.status.data(), 16, 9050) == hotspot::WaveEvent::None,
        "2-frame 2-zone swipe frame 2");
  check(det.update(clear.dist.data(), clear.status.data(), 16, 9100) == hotspot::WaveEvent::Toggle,
        "2-frame 100ms 2-zone swipe triggers Toggle");
  check(det.state() == hotspot::WaveState::Cooldown, "2-frame swipe enters Cooldown");
}

void testStaticObstructionBlockedAndRecovery() {
  hotspot::WaveGestureDetector det;
  Frame16 clear = makeClearFrame();
  Frame16 pillow = makeHandFrame(120, 12, 5);
  Frame16 closerThanPillow = makeHandFrame(45, 12, 5);  // 45 + 60 <= 120

  // 1) Loop stall mid-wave (only 2 observed frames across 1550ms > maxWaveMs) enters Blocked
  // safely WITHOUT toggling and WITHOUT poisoning baselineMm_!
  det.update(pillow.dist.data(), pillow.status.data(), 16, 5000);
  check(det.update(pillow.dist.data(), pillow.status.data(), 16, 6550) == hotspot::WaveEvent::None,
        "loop stall mid-wave does not false-toggle");
  check(det.state() == hotspot::WaveState::Blocked, "loop stall >1500ms enters Blocked");
  check(det.zoneBaselineMm(0) == 0, "2-frame loop stall NEVER poisons static clutter baselineMm_");
  det.reset();

  // 2) Genuine sustained static obstruction (>=15 frames across >1500ms) -> Blocked + latches baseline=120!
  for (uint32_t step = 0; step < 15U; ++step) {
    check(det.update(pillow.dist.data(), pillow.status.data(), 16, 10000U + step * 100U) ==
              hotspot::WaveEvent::None,
          "sustained pillow frames pre-1500ms do not toggle");
  }
  check(det.update(pillow.dist.data(), pillow.status.data(), 16, 11550) == hotspot::WaveEvent::None,
        ">1500ms obstruction (>=15 frames) does not toggle");
  check(det.state() == hotspot::WaveState::Blocked, "enters Blocked on static object");
  check(det.zoneBaselineMm(0) == 120, "static obstruction distance latched into baseline after >=15 frames");

  // Brief clear (200ms < 350ms) followed by closer foreground object stays Blocked
  det.update(clear.dist.data(), clear.status.data(), 16, 11600);
  det.update(clear.dist.data(), clear.status.data(), 16, 11800);
  check(det.state() == hotspot::WaveState::Blocked, "200ms clear not enough to unblock");
  det.update(closerThanPillow.dist.data(), closerThanPillow.status.data(), 16, 11850);
  check(det.state() == hotspot::WaveState::Blocked, "foreground intrusion resets unblock timer");
  check(det.zoneBaselineMm(0) == 120,
        "1-frame closer hand during Blocked never overwrites latched 120mm pillow baseline");

  // Clear continuously for 350ms -> back to Idle (still no Toggle!)
  check(det.update(clear.dist.data(), clear.status.data(), 16, 12000) == hotspot::WaveEvent::None,
        "clear start");
  check(det.update(clear.dist.data(), clear.status.data(), 16, 12349) == hotspot::WaveEvent::None,
        "349ms clear still Blocked");
  check(det.state() == hotspot::WaveState::Blocked, "still Blocked at 349ms");
  check(det.update(clear.dist.data(), clear.status.data(), 16, 12350) == hotspot::WaveEvent::None,
        "350ms clear unblocks without toggling");
  check(det.state() == hotspot::WaveState::Idle, "unblocked to Idle");
}

void testAdaptiveDeskClutterCalibrationAndWaveOverDesk() {
  hotspot::WaveGestureDetector det;

  // Exact bench scenario: bare VL53L5CX sitting on desk sees static desk & Duponts in 9 of 16 zones!
  const std::array<int16_t, 9> kDeskDists = {42, 55, 80, 110, 140, 180, 210, 240, 280};
  auto makeDeskClutterFrame = [&](int16_t jitterMm = 0) {
    Frame16 f = makeClearFrame();
    for (size_t i = 0; i < kDeskDists.size(); ++i) {
      f.dist[i] = static_cast<int16_t>(kDeskDists[i] + jitterMm);
      f.status[i] = 5;
    }
    return f;
  };

  uint32_t t = 1000;
  // 1) Boot on cluttered desk: over ~2.0s (32 frames @ 15Hz), must auto-calibrate into IDLE with 0 toggles!
  for (int step = 0; step < 32; ++step) {
    Frame16 desk = makeDeskClutterFrame(0);
    const auto ev = det.update(desk.dist.data(), desk.status.data(), 16, t);
    check(ev == hotspot::WaveEvent::None, "desk clutter auto-calibration never false-toggles");
    t += 67;
  }
  check(det.state() == hotspot::WaveState::Idle, "desk clutter auto-recovers from BLOCKED to IDLE");
  check(det.lastStats().maskedZones == 9 && det.lastStats().rawInRangeZones == 9 &&
            det.lastStats().inRangeZones == 0,
        "all 9 static desk zones masked, 0 foreground zones active");

  // 2) +/-20mm stationary ToF noise on desk never triggers Present or Toggle
  for (int step = 0; step < 16; ++step) {
    const int16_t jit = (step % 2 == 0) ? 18 : -18;
    Frame16 deskJit = makeDeskClutterFrame(jit);
    check(det.update(deskJit.dist.data(), deskJit.status.data(), 16, t) == hotspot::WaveEvent::None,
          "stationary desk ToF jitter ignored");
    check(det.state() == hotspot::WaveState::Idle, "remains Idle during desk jitter");
    t += 67;
  }

  // 3) Wave A: Hand waves through open upper FoV zones 10..12 at 220mm while desk stays in 0..8!
  for (int step = 0; step < 3; ++step) {
    Frame16 waveOpen = makeDeskClutterFrame(0);
    waveOpen.dist[10] = 220;
    waveOpen.dist[11] = 210;
    waveOpen.dist[12] = 230;
    waveOpen.status[10] = 6;  // First-frame status 6 also valid!
    check(det.update(waveOpen.dist.data(), waveOpen.status.data(), 16, t) == hotspot::WaveEvent::None,
          "open-zone hand wave mid-pass");
    t += 67;
  }
  Frame16 backToDesk = makeDeskClutterFrame(0);
  check(det.update(backToDesk.dist.data(), backToDesk.status.data(), 16, t) == hotspot::WaveEvent::Toggle,
        "hand wave in open FoV triggers Toggle despite 9 cluttered desk zones");
  check(det.state() == hotspot::WaveState::Cooldown, "enters Cooldown after desk wave A");

  // Cooldown expires back to Idle EVEN WITH desk clutter still sitting at 42..280mm!
  t += 1050;
  check(det.update(backToDesk.dist.data(), backToDesk.status.data(), 16, t) == hotspot::WaveEvent::None,
        "cooldown expiry with static desk clutter");
  check(det.state() == hotspot::WaveState::Idle, "returns to Idle (not Blocked) with masked desk clutter");
  t += 67;

  // 4) Wave B: Hand waves CLOSER (95mm) directly over desk-masked zones 5..8 (baselines ~180..280mm)!
  for (int step = 0; step < 3; ++step) {
    Frame16 waveOverDesk = makeDeskClutterFrame(0);
    for (size_t z = 5; z <= 8; ++z) {
      waveOverDesk.dist[z] = 95;  // >= 85mm closer than 180..280mm desk baseline
    }
    check(det.update(waveOverDesk.dist.data(), waveOverDesk.status.data(), 16, t) ==
              hotspot::WaveEvent::None,
          "hand closer than desk baseline enters Present");
    check(det.state() == hotspot::WaveState::Present, "state is Present during over-desk wave");
    t += 67;
  }
  check(det.update(backToDesk.dist.data(), backToDesk.status.data(), 16, t) == hotspot::WaveEvent::Toggle,
        "hand withdrawal back to desk distance triggers Toggle");

  // Advance past cooldown, then lift sensor off desk into open room (1800mm): baselines clear, 0 false toggles!
  t += 1050;
  Frame16 openRoom = makeClearFrame();
  for (int step = 0; step < 10; ++step) {
    check(det.update(openRoom.dist.data(), openRoom.status.data(), 16, t) == hotspot::WaveEvent::None,
          "removing desk clutter never false-toggles");
    t += 67;
  }
  check(det.state() == hotspot::WaveState::Idle, "Idle after lifting sensor into open room");
  for (size_t i = 0; i < 16U; ++i) {
    check(det.zoneBaselineMm(i) == 0, "all per-zone baselines cleared after open-air streak");
  }
}

void testSingleWireMaskAndDeadzoneFreeClear() {
  hotspot::WaveGestureDetector det;
  Frame16 singleWire = makeClearFrame();
  singleWire.dist[0] = 90;  // Only 1 zone (< minValidZones=2)

  uint32_t t = 30000;
  for (int i = 0; i < 15; ++i) {
    check(det.update(singleWire.dist.data(), singleWire.status.data(), 16, t) == hotspot::WaveEvent::None,
          "single stray wire stays Idle");
    t += 67;
  }
  check(det.zoneBaselineMm(0) == 90 && det.lastStats().maskedZones == 1,
        "single stray wire auto-masked after 15 Idle frames");

  // Wire shifts closer in that 1 zone (90 -> 35mm): re-masks downward after 15 Idle frames
  singleWire.dist[0] = 35;
  for (int i = 0; i < 15; ++i) {
    check(det.update(singleWire.dist.data(), singleWire.status.data(), 16, t) == hotspot::WaveEvent::None,
          "closer single wire stays Idle");
    t += 67;
  }
  check(det.zoneBaselineMm(0) == 35, "single shifted wire updates baseline downward");

  // Wire near upper edge (490mm) moving just outside maxDistMm (515mm, within +35mm of 490):
  // still clears to 0 after 8 frames with zero upper-window dead zone!
  singleWire.dist[0] = 490;
  for (int i = 0; i < 15; ++i) {
    det.update(singleWire.dist.data(), singleWire.status.data(), 16, t);
    t += 67;
  }
  check(det.zoneBaselineMm(0) == 490, "490mm boundary clutter masked");
  singleWire.dist[0] = 515;
  for (int i = 0; i < 8; ++i) {
    det.update(singleWire.dist.data(), singleWire.status.data(), 16, t);
    t += 67;
  }
  check(det.zoneBaselineMm(0) == 0 && det.lastStats().maskedZones == 0,
        "490mm -> 515mm out-of-window target clears baseline with zero dead zone");
}

void testMillisWraparoundSafety() {
  hotspot::WaveGestureDetector det;
  Frame16 clear = makeClearFrame();
  Frame16 hand = makeHandFrame(150, 4, 5);

  // Wave straddling 0xFFFFFFFF -> 0x00000000 wraparound (2 present frames, held 200ms)
  const uint32_t t0 = 0xFFFFFF9CU;  // -100ms before wrap
  const uint32_t tMid = 0xFFFFFFE0U;
  const uint32_t t1 = 100U;         // +100ms after wrap (elapsed = 200ms)
  check(det.update(hand.dist.data(), hand.status.data(), 16, t0) == hotspot::WaveEvent::None,
        "wrap wave frame 1");
  check(det.update(hand.dist.data(), hand.status.data(), 16, tMid) == hotspot::WaveEvent::None,
        "wrap wave frame 2");
  check(det.update(clear.dist.data(), clear.status.data(), 16, t1) == hotspot::WaveEvent::Toggle,
        "wrap wave toggles accurately");

  // Blocked transition across wraparound; clear starts at exact t = 0U!
  const uint32_t tBlockStart = 0xFFFFF9C0U;  // ~1599ms before 0xFFFFFFFF
  det.reset();
  det.update(hand.dist.data(), hand.status.data(), 16, tBlockStart);
  det.update(hand.dist.data(), hand.status.data(), 16, 0xFFFFFFFFU);  // >1500ms -> Blocked
  check(det.state() == hotspot::WaveState::Blocked, "wraparound enters Blocked");
  det.update(clear.dist.data(), clear.status.data(), 16, 0U);         // clear starts at exact 0U!
  det.update(clear.dist.data(), clear.status.data(), 16, 349U);
  check(det.state() == hotspot::WaveState::Blocked, "t=0 clear timer tracks 349ms");
  det.update(clear.dist.data(), clear.status.data(), 16, 350U);
  check(det.state() == hotspot::WaveState::Idle, "t=0 clear timer unblocks at 350ms");
}

void testCooldownBaselineClearAndDeliveryLoop() {
  // 1) Cooldown frames without hand (!present) continue clearing temporary clutter baselines
  hotspot::WaveGestureDetector det;
  Frame16 clear = makeClearFrame();
  Frame16 singleWire = makeClearFrame();
  singleWire.dist[0] = 100;
  uint32_t t = 1000U;
  for (int i = 0; i < 15; ++i) {
    det.update(singleWire.dist.data(), singleWire.status.data(), 16, t);
    t += 33U;
  }
  check(det.zoneBaselineMm(0) == 100, "wire baseline 100mm armed");

  // Trigger a clean 2-frame wave in zones 4..7 while wire in zone 0 is removed!
  Frame16 wave = makeClearFrame();
  for (size_t z = 4; z < 8; ++z) {
    wave.dist[z] = 180;
  }
  det.update(wave.dist.data(), wave.status.data(), 16, t);
  t += 34U;
  det.update(wave.dist.data(), wave.status.data(), 16, t);
  t += 34U;
  check(det.update(clear.dist.data(), clear.status.data(), 16, t) == hotspot::WaveEvent::Toggle,
        "wave toggles into Cooldown");
  check(det.state() == hotspot::WaveState::Cooldown, "in Cooldown");

  // Feed 8 clear frames DURING the 750ms cooldown -> zone 0 baseline clears before Cooldown ends!
  for (int i = 0; i < 8; ++i) {
    t += 34U;
    det.update(clear.dist.data(), clear.status.data(), 16, t);
  }
  check(det.state() == hotspot::WaveState::Cooldown, "still in Cooldown while clearing baseline");
  check(det.zoneBaselineMm(0) == 0, "stale baseline cleared during Cooldown !present frames");

  // 2) BedsideToggleDeliveryLoop: 3-attempt internal retry, seq coalescing, LAN probe & cooldown
  hotspot::BedsideToggleDeliveryLoop loop;
  check(!loop.hasPending() && !loop.isAttemptDue(1000U), "delivery loop starts empty");

  check(loop.enqueueWave(1000U), "enqueue wave #1");
  check(loop.hasPending() && loop.pendingSeq() == 1U, "seq=1 assigned");
  check(loop.isAttemptDue(1000U) && !loop.shouldProbeLanOnAttempt(),
        "attempt 1 due immediately without LAN scan");

  // Attempt 1 fails at 1050ms -> retry #1 scheduled in 280ms, LAN scan armed!
  check(loop.onAttemptResult(false, 1050U), "retry #1 scheduled");
  check(loop.attemptsDone() == 1U && loop.shouldProbeLanOnAttempt(),
        "attempt 2 enables SoftAP LAN port-80 auto-locator");
  check(!loop.isAttemptDue(1329U), "not due at +279ms");
  check(loop.isAttemptDue(1330U), "due at +280ms");

  // Attempt 2 fails at 1400ms -> retry #2 scheduled in 650ms
  check(loop.onAttemptResult(false, 1400U), "retry #2 scheduled");
  check(loop.attemptsDone() == 2U, "2 attempts done");
  check(!loop.isAttemptDue(2049U), "not due at +649ms");
  check(loop.isAttemptDue(2050U), "due at +650ms");

  // Frustrated second wave while still pending coalesces onto SAME seq=1 (no double-toggle!)
  check(loop.enqueueWave(1900U), "mid-flight wave coalesced");
  check(loop.pendingSeq() == 1U && loop.attemptsDone() == 1U,
        "coalesced wave preserves seq=1 and refreshes retry budget");

  // Succeeds -> clears pending, enforces 350ms post-success minimum gap, then next wave gets seq=2
  check(!loop.onAttemptResult(true, 1950U), "success clears loop");
  check(!loop.hasPending(), "no longer pending");
  check(loop.isInPostSuccessCooldown(2299U), "in 350ms post-success minimum toggle interval");
  check(!loop.enqueueWave(2299U), "wave at +349ms rejected by post-success minimum interval");
  check(!loop.isInPostSuccessCooldown(2300U), "350ms post-success floor expires at +350ms");
  check(loop.enqueueWave(2350U) && loop.pendingSeq() == 2U, "next wave at +400ms gets seq=2");

  // Exhaust all 3 attempts -> enters 2000ms failure cooldown, bypassCooldown overrides
  check(loop.onAttemptResult(false, 3100U), "fail 1/3");
  check(loop.onAttemptResult(false, 3400U), "fail 2/3");
  check(!loop.onAttemptResult(false, 4100U), "fail 3/3 exhausts retries");
  check(!loop.hasPending() && loop.isInFailureCooldown(5000U), "in 2s failure cooldown");
  check(!loop.enqueueWave(6099U, false), "wave rejected at 1999ms of failure cooldown");
  check(loop.enqueueWave(5500U, true) && loop.pendingSeq() == 3U,
        "CLI bypassCooldown overrides failure cooldown with seq=3");
  check(!loop.onAttemptResult(true, 5520U), "CLI test wave completes");

  // Rolling flutter burst-breaker: >8 toggles within 8s triggers gentle 1.5s flutter pause (never an 8s freeze!)
  hotspot::BedsideToggleDeliveryLoop flutterLoop;
  uint32_t tf = 10000U;
  for (int k = 0; k < 8; ++k) {
    check(flutterLoop.enqueueWave(tf), "flutter window wave 1..8 accepted");
    check(!flutterLoop.onAttemptResult(true, tf + 20U), "flutter window wave 1..8 delivered");
    tf += 800U;  // 8 rapid toggles in 5.6s (< 8s window, >= 350ms apart) — all 8 succeed smoothly!
  }
  // 9th toggle at t=16400 (within 8s of 10020) trips short 1.5s flutter pause!
  check(!flutterLoop.enqueueWave(16400U), "9th toggle within 8s blocked by flutter burst-breaker");
  check(flutterLoop.isInFlutterPause(16400U), "flutter pause active");
  check(!flutterLoop.enqueueWave(17899U), "flutter pause blocks waves until +1500ms");
  check(flutterLoop.enqueueWave(17000U, true), "CLI bypassCooldown still permitted during flutter pause");
  check(!flutterLoop.onAttemptResult(true, 20010U), "CLI bypass wave completes without resetting flutter pause");
  check(!flutterLoop.isInFlutterPause(17900U), "1.5s flutter pause expires promptly at +1500ms");
  check(flutterLoop.enqueueWave(17900U), "normal wave resumes cleanly after 1.5s flutter pause");
  check(!flutterLoop.onAttemptResult(true, 17920U), "post-pause wave succeeds");

  // 32-bit millis() wraparound on retry backoff
  const uint32_t w = 0xFFFFFF50U;
  check(loop.enqueueWave(w) && loop.pendingSeq() == 4U, "wraparound wave seq=4");
  check(loop.onAttemptResult(false, w), "wraparound fail 1/3");
  check(!loop.isAttemptDue(static_cast<uint32_t>(w + 279U)), "wraparound +279ms not due");
  check(loop.isAttemptDue(static_cast<uint32_t>(w + 280U)), "wraparound +280ms due");

  // Permanent HTTP rejection (e.g. 401/429/503 from ESP #2) aborts retries & LAN probe immediately
  loop.abortPermanent(static_cast<uint32_t>(w + 300U));
  check(!loop.hasPending() && !loop.shouldProbeLanOnAttempt(),
        "abortPermanent cancels remaining retries and LAN probe");
  check(loop.isInFailureCooldown(static_cast<uint32_t>(w + 2299U)),
        "abortPermanent enters 2s failure cooldown");
  check(!loop.isInFailureCooldown(static_cast<uint32_t>(w + 2300U)),
        "abortPermanent 2s failure cooldown expires cleanly");
}

void test30HzFastFlickAndScaledClutterWindows() {
  const hotspot::WaveConfig cfg30 = hotspot::WaveConfig::forRangingHz(30U);
  check(cfg30.minWaveMs == 35U, "30Hz config sets minWaveMs=35ms for >=2-frame (66.7ms) flicks");
  check(cfg30.minPresentFrames == 2U && cfg30.fastSwipeMinZones > 16U,
        "30Hz config requires >=2 consecutive frames and disables 1-frame crosstalk triggers");
  check(cfg30.baselineClearFrames == 15U, "30Hz config preserves ~0.5s (15-frame) baseline clear");
  check(cfg30.singleClutterFrames == 30U, "30Hz config preserves ~1.0s (30-frame) wire mask");

  hotspot::WaveGestureDetector det(cfg30);
  Frame16 clear = makeClearFrame();
  Frame16 fullHand5 = makeHandFrame(160, 5, 5);
  Frame16 crosstalk16 = makeHandFrame(140, 16, 5);
  Frame16 narrow2 = makeHandFrame(150, 2, 5);

  // 1) Sub-threshold 2-sample glitch (<35ms, e.g. 30ms) rejected at 30Hz
  check(det.update(fullHand5.dist.data(), fullHand5.status.data(), 16, 1000U) ==
            hotspot::WaveEvent::None,
        "30Hz sub-frame spike enter");
  check(det.update(fullHand5.dist.data(), fullHand5.status.data(), 16, 1015U) ==
            hotspot::WaveEvent::None,
        "30Hz 15ms sample 2");
  check(det.update(clear.dist.data(), clear.status.data(), 16, 1030U) ==
            hotspot::WaveEvent::None,
        "30Hz 30ms glitch rejected (<35ms)");
  check(det.state() == hotspot::WaveState::Idle, "30Hz glitch returns to Idle");

  // 2) Single-frame 30Hz crosstalk spike (33ms, even across 5 or 16 zones!) MUST be rejected!
  check(det.update(fullHand5.dist.data(), fullHand5.status.data(), 16, 2000U) ==
            hotspot::WaveEvent::None,
        "30Hz 1-frame 5-zone crosstalk spike enter");
  check(det.update(clear.dist.data(), clear.status.data(), 16, 2034U) ==
            hotspot::WaveEvent::None,
        "30Hz 1-frame 34ms 5-zone crosstalk spike rejected (requires >=2 frames)");
  check(det.state() == hotspot::WaveState::Idle, "30Hz 1-frame spike returns to Idle");

  check(det.update(crosstalk16.dist.data(), crosstalk16.status.data(), 16, 2500U) ==
            hotspot::WaveEvent::None,
        "30Hz 1-frame 16-zone EMI/crosstalk flash enter");
  check(det.update(clear.dist.data(), clear.status.data(), 16, 2540U) ==
            hotspot::WaveEvent::None,
        "30Hz 1-frame 40ms 16-zone crosstalk flash rejected");

  // 3) Real 2-frame 30Hz quick hand flick (67ms across 2 consecutive frames) triggers Toggle!
  check(det.update(fullHand5.dist.data(), fullHand5.status.data(), 16, 3000U) ==
            hotspot::WaveEvent::None,
        "30Hz 2-frame quick flick frame 1");
  check(det.update(narrow2.dist.data(), narrow2.status.data(), 16, 3033U) ==
            hotspot::WaveEvent::None,
        "30Hz 2-frame quick flick frame 2");
  check(det.update(clear.dist.data(), clear.status.data(), 16, 3067U) ==
            hotspot::WaveEvent::Toggle,
        "30Hz 67ms 2-frame quick hand flick triggers Toggle");
  det.update(clear.dist.data(), clear.status.data(), 16, 4000U);
  check(det.state() == hotspot::WaveState::Idle, "30Hz cooldown clears");

  // 4) Single stray wire at 30Hz is NOT prematurely masked at 15 frames (0.5s); masks at 30 (1.0s)
  Frame16 singleWire = makeClearFrame();
  singleWire.dist[0] = 95;
  uint32_t t = 5000U;
  for (int i = 0; i < 29; ++i) {
    det.update(singleWire.dist.data(), singleWire.status.data(), 16, t);
    t += 33U;
  }
  check(det.zoneBaselineMm(0) == 0, "30Hz single wire not yet masked at 29 frames (~0.96s)");
  det.update(singleWire.dist.data(), singleWire.status.data(), 16, t);
  check(det.zoneBaselineMm(0) == 95, "30Hz single wire masked at 30 frames (~1.0s)");
}

void testDualGestureBoundariesHoverStripAndZeroCrossLag() {
  const hotspot::WaveConfig cfg30 = hotspot::WaveConfig::forRangingHz(30U);
  check(cfg30.minDistMm == 70 && cfg30.maxWaveMs == 480U && cfg30.holdGestureEnabled &&
            cfg30.holdFireInPlace && cfg30.minHoldMs == 550U && cfg30.maxHoldMs == 1800U &&
            cfg30.minHoldDistMm == 95 && cfg30.minHoldFrames == 7U &&
            cfg30.minHoldSteadyFrames == 4U && cfg30.maxHoverDeltaMm == 95 &&
            cfg30.cooldownMs == 350U && cfg30.holdReleaseClearMs == 220U &&
            cfg30.clutterLatchMs == 5000U && cfg30.minClutterLatchFrames == 90U &&
            cfg30.maxActiveGestureMs() == 1800U,
        "30Hz dual-gesture profile sets >=70mm near-field guard, 35..480ms wave, 550ms live hold, 350ms cooldown");
  check(std::strcmp(hotspot::WaveGestureDetector::eventToString(hotspot::WaveEvent::None), "NONE") == 0 &&
            std::strcmp(hotspot::WaveGestureDetector::eventToString(hotspot::WaveEvent::Toggle), "BULB_TOGGLE") == 0 &&
            std::strcmp(hotspot::WaveGestureDetector::eventToString(hotspot::WaveEvent::StripToggle), "STRIP_TOGGLE") == 0 &&
            std::strcmp(hotspot::WaveGestureDetector::stateToString(hotspot::WaveState::HoldRelease), "HOLD_REL") == 0,
        "WaveEvent/WaveState strings cover NONE, BULB_TOGGLE, STRIP_TOGGLE, HOLD_REL");

  Frame16 clear = makeClearFrame();
  Frame16 palm = makeHandFrame(170, 6, 5);
  Frame16 pillowContact = makeHandFrame(78, 10, 5);  // 70..94mm (< 95mm minHoldDistMm resting near pod lens)
  Frame16 deskFaceDown = makeHandFrame(45, 12, 5);   // 1..69mm (< 70mm minDistMm near-field desk/wire noise)

  // 0) Near-field desk/wire jitter (1..69mm) produces ZERO phantom waves and never clears valid baselines!
  {
    hotspot::WaveGestureDetector detNear(cfg30);
    for (uint32_t k = 0; k < 40; ++k) {
      Frame16 jitter = (k % 3U == 0U) ? clear : deskFaceDown;
      check(detNear.update(jitter.dist.data(), jitter.status.data(), 16, 1000U + k * 50U) ==
                hotspot::WaveEvent::None,
            "1..69mm near-field desk/wire noise never fires phantom Bulb or Strip waves");
      check(detNear.state() == hotspot::WaveState::Idle, "1..69mm noise stays Idle");
    }
    // Single wire at 85mm masks after 30 frames, then dipping to 45mm (<70mm) NEVER wipes baselineMm_=85!
    Frame16 wire85 = makeClearFrame();
    wire85.dist[0] = 85;
    uint32_t tw = 5000U;
    for (int i = 0; i < 30; ++i) {
      detNear.update(wire85.dist.data(), wire85.status.data(), 16, tw);
      tw += 33U;
    }
    check(detNear.zoneBaselineMm(0) == 85, "85mm wire baseline latched");
    Frame16 dip45 = makeClearFrame();
    dip45.dist[0] = 45;
    for (int i = 0; i < 20; ++i) {
      detNear.update(dip45.dist.data(), dip45.status.data(), 16, tw);
      tw += 33U;
    }
    check(detNear.zoneBaselineMm(0) == 85,
          "near-field dip (<minDistMm=70) NEVER falsely clears baselineMm_ as open air!");
  }

  auto runWaveExitDuration = [&](uint32_t durationMs, uint32_t frameStepMs) -> hotspot::WaveEvent {
    hotspot::WaveGestureDetector det(cfg30);
    uint32_t t = 10000U;
    check(det.update(palm.dist.data(), palm.status.data(), 16, t) == hotspot::WaveEvent::None,
          "gesture enter -> Present");
    uint32_t elapsed = frameStepMs;
    while (elapsed < durationMs) {
      const auto midEv = det.update(palm.dist.data(), palm.status.data(), 16, t + elapsed);
      if (midEv != hotspot::WaveEvent::None) {
        return midEv;
      }
      elapsed += frameStepMs;
    }
    return det.update(clear.dist.data(), clear.status.data(), 16, t + durationMs);
  };

  // 1) Exact Quick-Wave lower & upper boundaries (35ms .. 480ms -> WaveEvent::Toggle in 0ms on exit)
  check(runWaveExitDuration(34U, 17U) == hotspot::WaveEvent::None, "34ms (<35ms) rejected");
  check(runWaveExitDuration(35U, 18U) == hotspot::WaveEvent::Toggle, "35ms lower boundary -> Bulb Toggle");
  check(runWaveExitDuration(220U, 33U) == hotspot::WaveEvent::Toggle, "220ms natural swipe -> Bulb Toggle");
  check(runWaveExitDuration(480U, 30U) == hotspot::WaveEvent::Toggle, "480ms upper wave boundary -> Bulb Toggle");

  // 2) Zero deadband + Live In-Place 550ms Palm Hold:
  //    - 481..549ms early exit (>=7 frames, >=4 steady) catches StripToggle on exit!
  //    - >=550ms palm hold fires StripToggle LIVE IN-PLACE at ~0.55s while hand is still hovering!
  check(runWaveExitDuration(510U, 33U) == hotspot::WaveEvent::StripToggle,
        "510ms early pull-away (481..549ms zero deadband) -> Strip Party/Off Toggle");
  {
    hotspot::WaveGestureDetector det(cfg30);
    uint32_t t = 15000U;
    bool firedInPlace = false;
    uint32_t fireAtElapsed = 0U;
    for (uint32_t elapsed = 0U; elapsed <= 2800U; elapsed += 33U) {
      Frame16 fingerHop = makeHandFrame((elapsed % 66U == 0U) ? 170 : 245, 6, 5);
      const auto ev = det.update(fingerHop.dist.data(), fingerHop.status.data(), 16, t + elapsed);
      if (ev == hotspot::WaveEvent::StripToggle) {
        check(!firedInPlace, "StripToggle fires AT MOST ONCE during continuous 2.8s hold");
        firedInPlace = true;
        fireAtElapsed = elapsed;
        check(det.state() == hotspot::WaveState::HoldRelease,
              "in-place StripToggle transitions immediately to HoldRelease");
      } else {
        check(ev == hotspot::WaveEvent::None, "no spurious Toggle events while holding hand");
      }
    }
    check(firedInPlace && fireAtElapsed >= 550U && fireAtElapsed <= 600U,
          "open-palm hold with 75mm finger-zone hops fires StripToggle LIVE in-place right at ~550ms!");
    check(det.zoneBaselineMm(0) == 0,
          "holding hand for 2.8s after trigger NEVER latches hand distance into clutter baselineMm_!");

    // User sees LED strip change and pulls hand away at 2.85s -> zero extra Bulb or Strip toggle!
    check(det.update(clear.dist.data(), clear.status.data(), 16, t + 2850U) == hotspot::WaveEvent::None,
          "pulling hand away after in-place StripToggle never fires Bulb Toggle");
    check(det.update(clear.dist.data(), clear.status.data(), 16, t + 3080U) == hotspot::WaveEvent::None,
          "220ms clear air transitions HoldRelease -> Cooldown");
    check(det.state() == hotspot::WaveState::Cooldown, "entered Cooldown after HoldRelease clear");
    check(det.update(clear.dist.data(), clear.status.data(), 16, t + 3450U) == hotspot::WaveEvent::None &&
              det.state() == hotspot::WaveState::Idle,
          "350ms Cooldown finishes cleanly back to Idle");
  }

  // 3) Loop-stall anti-spoofing: 900ms elapsed with only 3 sampled frames (< minHoldFrames=7) -> None!
  check(runWaveExitDuration(900U, 300U) == hotspot::WaveEvent::None,
        "900ms stall with only 3 frames (<7) rejected against false strip toggle");

  // 4) Hover spatial steadiness:
  // 4a) 1.0s wild sweeping multi-pass wave (120mm/frame > 95mm maxHoverDeltaMm) returns WaveEvent::None
  {
    hotspot::WaveGestureDetector det(cfg30);
    const std::array<int16_t, 30> sweepDepths = {
        470, 350, 230, 110, 230, 350, 470, 350, 230, 110,
        230, 350, 470, 350, 230, 110, 230, 350, 470, 350,
        230, 110, 230, 350, 470, 350, 230, 110, 230, 350,
    };
    uint32_t t = 25000U;
    for (int16_t d : sweepDepths) {
      Frame16 sweep = makeHandFrame(d, 5, 5);
      check(det.update(sweep.dist.data(), sweep.status.data(), 16, t) == hotspot::WaveEvent::None,
            "wild 120mm/frame sweeping 1.0s wave mid-pass returns None");
      t += 34U;
    }
    check(det.steadyFrames() == 0U, "120mm/frame wild sweep accumulates 0 steady frames");
    check(det.update(clear.dist.data(), clear.status.data(), 16, t) == hotspot::WaveEvent::None,
          "1.02s wild sweep returns None without cross-firing Strip or Bulb");
    check(det.state() == hotspot::WaveState::Idle, "wild sweep exits cleanly to Idle");
  }

  // 4b) Realistic 460 -> 185..195mm entry ramp + steady palm hold fires StripToggle LIVE at ~816ms,
  //     and subsequent pull-away ramp (280 -> 370 -> 450 -> clear) produces 0 extra events!
  {
    hotspot::WaveGestureDetector det(cfg30);
    const std::array<int16_t, 28> hoverProfile = {
        460, 330, 220,
        190, 186, 192, 188, 195, 185, 191, 189, 194, 187,
        190, 193, 186, 192, 188, 195, 189, 191, 187, 193,
        190, 188, 280, 370, 450,
    };
    uint32_t t = 30000U;
    int stripFires = 0;
    for (size_t i = 0U; i < hoverProfile.size(); ++i) {
      Frame16 f = makeHandFrame(hoverProfile[i], 6, 5);
      const auto ev = det.update(f.dist.data(), f.status.data(), 16, t);
      if (ev == hotspot::WaveEvent::StripToggle) {
        ++stripFires;
      } else {
        check(ev == hotspot::WaveEvent::None, "no Bulb cross-fire during hover or pull-away");
      }
      t += 34U;
    }
    check(stripFires == 1, "entry ramp + hover plateau fires StripToggle exactly once in-place");
    check(det.update(clear.dist.data(), clear.status.data(), 16, t) == hotspot::WaveEvent::None,
          "pull-away to clear air produces zero duplicate event");
  }

  // 4c) 820ms steady hover tolerant of ONE 350ms TCP connect gap -> fires StripToggle!
  {
    hotspot::WaveGestureDetector det(cfg30);
    uint32_t t = 35000U;
    int fires = 0;
    const int16_t preStall[] = {455, 190, 188, 192, 187};
    for (int16_t d : preStall) {
      Frame16 f = makeHandFrame(d, 5, 5);
      if (det.update(f.dist.data(), f.status.data(), 16, t) == hotspot::WaveEvent::StripToggle) ++fires;
      t += 33U;
    }
    t += (350U - 33U);
    const int16_t postStall[] = {191, 186, 193, 189, 194, 188};
    for (int16_t d : postStall) {
      Frame16 f = makeHandFrame(d, 5, 5);
      if (det.update(f.dist.data(), f.status.data(), 16, t) == hotspot::WaveEvent::StripToggle) ++fires;
      t += 33U;
    }
    if (fires == 0 && det.update(clear.dist.data(), clear.status.data(), 16, t) == hotspot::WaveEvent::StripToggle) {
      ++fires;
    }
    check(fires == 1, "hover survives one 350ms gap and fires StripToggle once");
  }

  // 5) Direct-contact pillow / phone (< 95mm resting near pod lens) NEVER triggers StripToggle or BulbToggle,
  //    enters BLOCKED at >1800ms, and latches static clutter baseline after >5000ms (>=90 frames)!
  {
    hotspot::WaveGestureDetector det(cfg30);
    uint32_t t = 50000U;
    for (uint32_t elapsed = 0U; elapsed <= 5100U; elapsed += 33U) {
      check(det.update(pillowContact.dist.data(), pillowContact.status.data(), 16, t + elapsed) ==
                hotspot::WaveEvent::None,
            "<95mm pillow resting on pod lens NEVER fires StripToggle or BulbToggle");
    }
    check(det.state() == hotspot::WaveState::Blocked, "<95mm pillow enters BLOCKED");
    check(det.zoneBaselineMm(0) == 78, ">5.0s (>=90 frames) static pillow latches clutter baseline");
    check(det.update(clear.dist.data(), clear.status.data(), 16, t + 5150U) ==
              hotspot::WaveEvent::None,
          "removing pillow never triggers StripToggle or BulbToggle");
    check(det.update(clear.dist.data(), clear.status.data(), 16, t + 5500U) ==
              hotspot::WaveEvent::None &&
              det.state() == hotspot::WaveState::Idle,
          "350ms clear recovers cleanly to Idle");
  }

  // 5a-2) > 1800ms contact-pillow edge !present flicker transitions to WaveState::Blocked (NOT Idle!)
  {
    hotspot::WaveGestureDetector det(cfg30);
    uint32_t t = 55000U;
    for (uint32_t elapsed = 0U; elapsed <= 1782U; elapsed += 33U) {
      check(det.update(pillowContact.dist.data(), pillowContact.status.data(), 16, t + elapsed) ==
                hotspot::WaveEvent::None,
            "contact pillow pre-1800ms returns None");
    }
    Frame16 oneZoneFlicker = makeHandFrame(78, 1, 5);
    check(det.update(oneZoneFlicker.dist.data(), oneZoneFlicker.status.data(), 16, t + 1815U) ==
              hotspot::WaveEvent::None &&
              det.state() == hotspot::WaveState::Blocked,
          "1815ms !present pillow-edge flicker transitions to BLOCKED instead of Idle");
    check(det.update(palm.dist.data(), palm.status.data(), 16, t + 1915U) == hotspot::WaveEvent::None &&
              det.update(clear.dist.data(), clear.status.data(), 16, t + 2065U) == hotspot::WaveEvent::None,
          "150ms post-flicker shift NEVER false-toggles bulb!");
    det.update(clear.dist.data(), clear.status.data(), 16, t + 2415U);
    check(det.state() == hotspot::WaveState::Idle, "unblocks cleanly to Idle after 350ms clear");
  }

  // 5b) 30Hz clutterLatchMs=5000ms (90 frames): a 2-second hand gesture NEVER poisons baselineMm_!
  {
    hotspot::WaveGestureDetector det(cfg30);
    uint32_t t = 60000U;
    for (uint32_t f = 0U; f < 17U; ++f) {
      (void)det.update(pillowContact.dist.data(), pillowContact.status.data(), 16, t + f * 33U);
    }
    check(det.update(pillowContact.dist.data(), pillowContact.status.data(), 16, t + 1850U) ==
              hotspot::WaveEvent::None &&
              det.state() == hotspot::WaveState::Blocked &&
              det.zoneBaselineMm(0) == 0,
          "<5.0s / <90-frame brief obstruction NEVER poisons static clutter baselineMm_");
  }

  // 6) 32-bit millis() wraparound (0xFFFFFFFF -> 0x00000000) during live 0.55s Strip Hold + release
  {
    hotspot::WaveGestureDetector det(cfg30);
    uint32_t t = 0xFFFFFE00U;  // -512ms before 32-bit rollover
    int fires = 0;
    for (int i = 0; i < 31; ++i) {
      if (det.update(palm.dist.data(), palm.status.data(), 16, t) == hotspot::WaveEvent::StripToggle) {
        ++fires;
      }
      t = static_cast<uint32_t>(t + 34U);  // straddles 0xFFFFFFFF -> 0
    }
    check(fires == 1 && det.state() == hotspot::WaveState::HoldRelease,
          "live 0.55s hold straddling 32-bit millis() wraparound fires StripToggle once in-place");
    check(det.update(clear.dist.data(), clear.status.data(), 16, t) == hotspot::WaveEvent::None &&
              det.update(clear.dist.data(), clear.status.data(), 16, static_cast<uint32_t>(t + 260U)) ==
                  hotspot::WaveEvent::None &&
              det.state() == hotspot::WaveState::Cooldown,
          "wraparound HoldRelease clears cleanly to Cooldown");

    // 6b) HoldRelease pull-away !present -> present -> !present flicker + <95mm dip recovery +
    //     >5000ms pillow Present->Blocked straddling 32-bit millis() rollover
    {
      hotspot::WaveGestureDetector detFlicker(cfg30);
      uint32_t tf = 70000U;
      for (int i = 0; i < 26; ++i) {
        (void)detFlicker.update(palm.dist.data(), palm.status.data(), 16, tf + static_cast<uint32_t>(i * 33));
      }
      check(detFlicker.state() == hotspot::WaveState::HoldRelease, "in HoldRelease after 550ms hold");
      check(detFlicker.update(clear.dist.data(), clear.status.data(), 16, tf + 900U) == hotspot::WaveEvent::None &&
                detFlicker.update(palm.dist.data(), palm.status.data(), 16, tf + 1020U) == hotspot::WaveEvent::None &&
                detFlicker.update(clear.dist.data(), clear.status.data(), 16, tf + 1100U) == hotspot::WaveEvent::None,
            "HoldRelease pull-away !present->present->!present flicker never triggers Bulb or duplicate Strip");
      check(detFlicker.state() == hotspot::WaveState::HoldRelease, "flicker restarted 220ms clear window");
      detFlicker.update(clear.dist.data(), clear.status.data(), 16, tf + 1355U);
      check(detFlicker.state() == hotspot::WaveState::Cooldown, "220ms post-flicker clear enters Cooldown");

      // Brief <95mm fingertip dip at entry rising to 170mm hover fires StripToggle cleanly once held >=550ms
      hotspot::WaveGestureDetector detDip(cfg30);
      uint32_t td = 75000U;
      for (int i = 0; i < 6; ++i) {
        check(detDip.update(pillowContact.dist.data(), pillowContact.status.data(), 16, td + static_cast<uint32_t>(i * 33)) ==
                  hotspot::WaveEvent::None,
              "initial <95mm fingertip dip does not fire");
      }
      int dipFires = 0;
      for (int i = 6; i < 30; ++i) {
        if (detDip.update(palm.dist.data(), palm.status.data(), 16, td + static_cast<uint32_t>(i * 33)) ==
            hotspot::WaveEvent::StripToggle) {
          ++dipFires;
        }
      }
      check(dipFires == 1, "rising from brief <95mm dip to 170mm hover fires StripToggle once");

      // >5000ms <95mm pillow straddling 0xFFFFFFFF -> 0x00000000 rollover latches baseline=78 with 0 triggers
      hotspot::WaveGestureDetector detWrapPillow(cfg30);
      uint32_t tw = 0xFFFFF400U;  // ~-3072ms before 32-bit wrap
      for (int i = 0; i < 160; ++i) {
        check(detWrapPillow.update(pillowContact.dist.data(), pillowContact.status.data(), 16, tw) ==
                  hotspot::WaveEvent::None,
              "wraparound >5s pillow never triggers");
        tw = static_cast<uint32_t>(tw + 33U);
      }
      check(detWrapPillow.state() == hotspot::WaveState::Blocked &&
                detWrapPillow.zoneBaselineMm(0) == 78,
            ">5s pillow across 32-bit millis() wraparound latches baselineMm_=78 cleanly");
    }
  }

  // 7) Back-to-back Strip Hold -> immediate Bulb Quick Wave: independent delivery channels
  //    ensure Strip's 350ms post-success gap & 1.5s flutter pause NEVER delay or drop a Bulb Quick Wave!
  {
    hotspot::WaveGestureDetector det(cfg30);
    hotspot::BedsideToggleDeliveryLoop bulbChannel;
    hotspot::BedsideToggleDeliveryLoop stripChannel;

    uint32_t t = 80000U;
    bool fired = false;
    uint32_t fireTs = 0U;
    for (int i = 0; i < 26; ++i) {
      if (det.update(palm.dist.data(), palm.status.data(), 16, t) == hotspot::WaveEvent::StripToggle) {
        fired = true;
        fireTs = t;
        t += 34U;
        break;
      }
      t += 34U;
    }
    check(fired, "0.55s hold fires StripToggle live in-place");
    check(stripChannel.enqueueWave(fireTs), "strip channel accepts StripToggle");

    // User immediately pulls hand out (220ms HoldRelease -> 350ms Cooldown -> Idle), while
    // ESP #2's delayed HTTP 202 ACK arrives 120ms before the subsequent Bulb wave (< 350ms gap!)
    det.update(clear.dist.data(), clear.status.data(), 16, t);
    det.update(clear.dist.data(), clear.status.data(), 16, t + 225U);
    t += 225U + 355U;
    det.update(clear.dist.data(), clear.status.data(), 16, t);
    check(det.state() == hotspot::WaveState::Idle, "sensor ready after 220ms release + 350ms cooldown");

    const uint32_t bulbWaveExitTs = t + 105U;
    check(!stripChannel.onAttemptResult(true, bulbWaveExitTs - 120U),
          "late ESP #2 HTTP 202 ACK arrives 120ms before Bulb quick wave");
    check(stripChannel.isInPostSuccessCooldown(bulbWaveExitTs) &&
              !stripChannel.enqueueWave(bulbWaveExitTs),
          "stripChannel is ACTIVELY inside its 350ms post-success cooldown at bulbWaveExitTs");

    det.update(palm.dist.data(), palm.status.data(), 16, t + 10U);
    det.update(palm.dist.data(), palm.status.data(), 16, t + 44U);
    det.update(palm.dist.data(), palm.status.data(), 16, t + 78U);
    check(det.update(clear.dist.data(), clear.status.data(), 16, bulbWaveExitTs) ==
              hotspot::WaveEvent::Toggle,
          "immediate quick wave after strip hold fires Bulb Toggle");
    check(bulbChannel.enqueueWave(bulbWaveExitTs),
          "independent bulb channel accepts Bulb Toggle while stripChannel is in 350ms cooldown!");
    check(!bulbChannel.onAttemptResult(true, bulbWaveExitTs + 5U), "bulb wave ACKed");

    // Even when stripChannel is actively in 1.5s flutter pause, bulbChannel still delivers in 0ms!
    uint32_t ts = 90000U;
    stripChannel.reset();
    for (int k = 0; k < 8; ++k) {
      check(stripChannel.enqueueWave(ts), "strip flutter setup");
      check(!stripChannel.onAttemptResult(true, ts + 5U), "strip flutter setup ack");
      ts += 800U;
    }
    check(!stripChannel.enqueueWave(ts) && stripChannel.isInFlutterPause(ts),
          "stripChannel actively in 1.5s flutter pause");
    check(bulbChannel.enqueueWave(ts),
          "bulbChannel completely unaffected while stripChannel is in 1.5s flutter pause");
  }

  // 8) Shared monotonic non-zero nextSeq_ across bulb & strip channels + re-entrant seq guard
  //    on onAttemptResult / abortPermanent
  {
    uint32_t sharedSeq = 0U;
    hotspot::BedsideToggleDeliveryLoop bulbLoop(&sharedSeq);
    hotspot::BedsideToggleDeliveryLoop stripLoop(&sharedSeq);

    check(bulbLoop.enqueueWave(90000U) && bulbLoop.pendingSeq() == 1U, "shared seq=1 on bulb");
    check(!bulbLoop.onAttemptResult(true, 90010U, 1U), "bulb seq=1 completes");
    check(stripLoop.enqueueWave(90020U) && stripLoop.pendingSeq() == 2U, "shared seq=2 on strip");
    check(!stripLoop.onAttemptResult(true, 90025U, 2U), "strip seq=2 completes");
    check(bulbLoop.enqueueWave(92000U) && bulbLoop.pendingSeq() == 3U, "shared seq=3 on bulb");

    // Simulate mid-HTTP re-entrant bypassCooldown advancing pendingSeq_ from 3 -> 4 while seq=3 was in-flight!
    check(bulbLoop.enqueueWave(92050U, true) && bulbLoop.pendingSeq() == 4U,
          "re-entrant bypass advances pendingSeq_ to 4");
    check(bulbLoop.onAttemptResult(true, 92060U, 3U),
          "stale onAttemptResult(true, seq=3) returns true (still active) and NEVER clears newer seq=4");
    check(bulbLoop.hasPending() && bulbLoop.pendingSeq() == 4U && bulbLoop.attemptsDone() == 0U,
          "seq=4 remains untouched after stale success");
    check(bulbLoop.onAttemptResult(false, 92065U, 3U),
          "stale onAttemptResult(false, seq=3) does not burn seq=4 retry budget");
    check(bulbLoop.attemptsDone() == 0U, "seq=4 still has 0 attemptsDone");
    bulbLoop.abortPermanent(92070U, 3U);
    check(bulbLoop.hasPending() && bulbLoop.pendingSeq() == 4U &&
              !bulbLoop.isInFailureCooldown(92070U),
          "stale abortPermanent(seq=3) does not cancel seq=4 or enter failure cooldown");
    check(!bulbLoop.onAttemptResult(true, 92080U, 4U) && !bulbLoop.hasPending(),
          "matching onAttemptResult(true, seq=4) completes cleanly");

    // 32-bit sequence counter wraparound skips 0 across shared channels
    sharedSeq = 0xFFFFFFFFU;
    check(stripLoop.enqueueWave(95000U) && stripLoop.pendingSeq() == 1U,
          "shared sequence counter skips 0 on 32-bit wraparound");
  }
}

void test49DayIdleRolloverAndPriorityPreemption() {
  // 1) Non-vacuous 49.71-day (2^32 ms) idle rollover after 8 toggles in <8s:
  //    - Feeds all 8 toggles (kFlutterMaxTogglesInWindow = 8) within 5.6s (< 8000ms kFlutterWindowMs).
  //    - Tests at exact wrapped timestamp (T_last + 2^32 + 120ms), which is BOTH < 350ms
  //      (kMinPostSuccessGapMs) AND < 8000ms from all 8 prior timestamps mod 2^32!
  //    - Verifies negative control: WITHOUT periodic expireStaleTimers(), that exact wrapped
  //      timestamp IS rejected by aliased 350ms post-success cooldown AND 8-in-8s flutter!
  //    - Verifies WITH periodic expireStaleTimers(), both hasSucceededOnce_ and all 8
  //      successHistoryMs_ slots are cleared so the wave succeeds immediately!
  {
    hotspot::BedsideToggleDeliveryLoop loop;
    hotspot::BedsideToggleDeliveryLoop unexpiredControl;
    uint32_t t = 10000U;
    uint32_t lastDeliveredMs = 0U;
    for (int k = 0; k < 8; ++k) {
      check(loop.enqueueWave(t) && unexpiredControl.enqueueWave(t), "pre-idle toggle 1..8 accepted");
      lastDeliveredMs = t + 15U;
      check(!loop.onAttemptResult(true, lastDeliveredMs) &&
                !unexpiredControl.onAttemptResult(true, lastDeliveredMs),
            "pre-idle toggle 1..8 delivered");
      t += 800U;  // 10015 .. 15615 (8 toggles in 5.6s < 8s flutter window!)
    }

    const uint32_t aliasedAfter49Days =
        static_cast<uint32_t>(static_cast<uint64_t>(lastDeliveredMs) + 0x100000000ULL + 120ULL);
    const uint32_t aliasedFlutterOnly =
        static_cast<uint32_t>(static_cast<uint64_t>(lastDeliveredMs) + 0x100000000ULL + 450ULL);

    // Negative control proves test is non-vacuous: without expireStaleTimers(), +120ms aliases
    // 350ms post-success cooldown and +450ms aliases 8-in-8s flutter burst-breaker!
    check(unexpiredControl.isInPostSuccessCooldown(aliasedAfter49Days) &&
              !unexpiredControl.enqueueWave(aliasedAfter49Days),
          "non-vacuous negative control: +120ms mod 2^32 blocks without expireStaleTimers()");
    check(!unexpiredControl.enqueueWave(aliasedFlutterOnly) &&
              unexpiredControl.isInFlutterPause(aliasedFlutterOnly),
          "non-vacuous negative control: 8 old toggles mod 2^32 trip flutter without expireStaleTimers()");

    // Periodic idle loop() tick expires stale timers at +12s (> 8s flutter window)
    loop.expireStaleTimers(lastDeliveredMs + 12000U);

    check(!loop.isInPostSuccessCooldown(aliasedAfter49Days),
          "49.71-day wrapped +120ms (<350ms) timestamp does not alias post-success cooldown");
    check(!loop.isInFlutterPause(aliasedAfter49Days),
          "49.71-day wrapped timestamp does not alias 1.5s flutter pause");
    check(loop.enqueueWave(aliasedAfter49Days),
          "first wave after 49.71-day idle rollover at +120ms mod 2^32 succeeds cleanly");
    check(!loop.isInFlutterPause(aliasedAfter49Days),
          "49.71-day post-idle wave after 8 prior toggles does not trip 8-in-8s flutter pause");
    check(!loop.onAttemptResult(true, aliasedAfter49Days + 10U),
          "post-49.71-day wave completes cleanly");
  }

  // 2) 49.71-day idle rollover after 2s failure cooldown and 8s flutter pause
  {
    hotspot::BedsideToggleDeliveryLoop failLoop;
    check(failLoop.enqueueWave(50000U), "enqueue before 3 failures");
    check(failLoop.onAttemptResult(false, 50100U), "fail 1/3");
    check(failLoop.onAttemptResult(false, 50400U), "fail 2/3");
    check(!failLoop.onAttemptResult(false, 51100U), "fail 3/3 enters 2s failure cooldown");
    check(failLoop.isInFailureCooldown(51500U), "failure cooldown active at +400ms");
    failLoop.expireStaleTimers(54000U);  // +2.9s > 2.0s failure cooldown
    const uint32_t aliasedFailWindow =
        static_cast<uint32_t>(51100ULL + 0x100000000ULL + 500ULL);
    check(!failLoop.isInFailureCooldown(aliasedFailWindow),
          "expired failure cooldown does not re-alias after 49.71-day wrap");
    check(failLoop.enqueueWave(aliasedFailWindow),
          "wave accepted at 49.71-day aliased failure-cooldown timestamp");

    hotspot::BedsideToggleDeliveryLoop flutLoop;
    uint32_t tf = 80000U;
    for (int k = 0; k < 8; ++k) {
      check(flutLoop.enqueueWave(tf), "flutter setup wave");
      check(!flutLoop.onAttemptResult(true, tf + 10U), "flutter setup ok");
      tf += 800U;
    }
    check(!flutLoop.enqueueWave(86500U) && flutLoop.isInFlutterPause(86500U),
          "9th wave in 8s trips 1.5s flutter pause at 86500ms");
    flutLoop.expireStaleTimers(89000U);  // +2.5s > 1.5s flutter pause
    const uint32_t aliasedFlutterWindow =
        static_cast<uint32_t>(86500ULL + 0x100000000ULL + 400ULL);
    check(!flutLoop.isInFlutterPause(aliasedFlutterWindow),
          "expired flutter pause does not re-alias after 49.71-day wrap");
    check(flutLoop.enqueueWave(aliasedFlutterWindow),
          "wave accepted at 49.71-day aliased flutter-pause timestamp");
  }

  // 3) Priority-1 preemption (Strip -> Bulb): onAttemptPreempted schedules fast 280ms retry,
  //    preserves idempotent seq, and never exhausts kMaxAttempts even on repeated preemption.
  {
    uint32_t sharedSeq = 10U;
    hotspot::BedsideToggleDeliveryLoop stripLoop(&sharedSeq);
    check(stripLoop.enqueueWave(120000U) && stripLoop.pendingSeq() == 11U,
          "strip hover enqueued seq=11");
    // Attempt 1 fails normally, advancing attemptsDone_ to 2 after attempt 2 fails
    check(stripLoop.onAttemptResult(false, 120100U, 11U), "strip attempt 1 transient miss");
    check(stripLoop.onAttemptResult(false, 120400U, 11U), "strip attempt 2 transient miss");
    check(stripLoop.attemptsDone() == 2U, "strip on final attempt (attemptsDone=2)");

    // Preempted twice on final attempt by back-to-back Bulb waves -> NEVER drops seq=11!
    check(stripLoop.onAttemptPreempted(121100U, 11U), "preemption #1 keeps strip pending");
    check(stripLoop.hasPending() && stripLoop.pendingSeq() == 11U && stripLoop.attemptsDone() == 2U,
          "preemption #1 preserves seq=11 and final retry budget");
    check(!stripLoop.isAttemptDue(121379U) && stripLoop.isAttemptDue(121380U),
          "preempted strip retries promptly after 280ms");
    check(stripLoop.onAttemptPreempted(121390U, 11U), "preemption #2 still keeps strip pending");
    check(stripLoop.hasPending() && stripLoop.pendingSeq() == 11U,
          "repeated preemption never exhausts kMaxAttempts");
    check(!stripLoop.onAttemptResult(true, 121700U, 11U) && !stripLoop.hasPending(),
          "strip seq=11 delivers cleanly once Priority-1 bulb finishes");
  }
}

void testPhysicalGestureRegressions3ATo3E() {
  const hotspot::WaveConfig cfg30 = hotspot::WaveConfig::forRangingHz(30U);
  const Frame16 clear = makeClearFrame();

  // 3A) 1 drooping thumb/finger at 85mm (< 95mm minHoldDistMm) MUST NOT veto 5 palm zones
  //     hovering at 135mm (including thumb flickering in/out), while an 8-zone 78mm pillow
  //     with 2 angled 115mm edge pixels MUST still be rejected!
  {
    hotspot::WaveGestureDetector det(cfg30);
    uint32_t t = 10000U;
    int stripFires = 0;
    for (int f = 0; f < 22; ++f) {
      Frame16 palmWithDroopThumb = makeClearFrame();
      // 5 palm zones in center (r1..r2, c1..c2 + r1c3) at 135mm
      for (size_t z : {size_t{5}, size_t{6}, size_t{7}, size_t{9}, size_t{10}}) {
        palmWithDroopThumb.dist[z] = 135;
      }
      // 1 drooping thumb zone (r3c1 = 13) at 85mm, flickering every 3rd frame
      if (f % 3 != 2) {
        palmWithDroopThumb.dist[13] = 85;
      }
      const auto ev = det.update(
          palmWithDroopThumb.dist.data(), palmWithDroopThumb.status.data(), 16, t);
      if (ev == hotspot::WaveEvent::StripToggle) {
        ++stripFires;
      } else {
        check(ev == hotspot::WaveEvent::None, "3A: no premature Bulb toggle during drooping-thumb hold");
      }
      t += 33U;
    }
    check(stripFires == 1 && det.state() == hotspot::WaveState::HoldRelease,
          "3A: 5 palm zones @135mm + 1 drooping thumb @85mm fires StripToggle live in-place");

    // Negative control: 8-zone pillow @78mm + 2 edge flare pixels @115mm (2/10 < 50%) -> 0 triggers
    hotspot::WaveGestureDetector detPillowEdge(cfg30);
    Frame16 angledPillow = makeClearFrame();
    for (size_t z = 0; z < 8U; ++z) {
      angledPillow.dist[z] = 78;
    }
    angledPillow.dist[8] = 115;
    angledPillow.dist[9] = 115;
    for (uint32_t elapsed = 0U; elapsed <= 1900U; elapsed += 33U) {
      check(detPillowEdge.update(
                angledPillow.dist.data(), angledPillow.status.data(), 16, 20000U + elapsed) ==
                hotspot::WaveEvent::None,
            "3A negative control: 8-zone 78mm pillow with 2 edge pixels @115mm never false-fires");
    }
    check(detPillowEdge.state() == hotspot::WaveState::Blocked,
          "3A negative control: angled pillow enters Blocked cleanly");
  }

  // 3B) 481..650ms casual lateral swipes across columns c0 -> c3 (or c3 -> c0, r0 -> r3,
  //     or quick c0 -> c3 -> c0 double-pass) at constant Z=160mm MUST fire WaveEvent::Toggle
  //     (Bulb) on exit and NEVER cross-fire StripToggle, while lateral entry + 550ms stationary
  //     center hold MUST fire StripToggle!
  {
    auto makeColFrame = [&](int colA, int colB, int16_t distMm) {
      Frame16 f = makeClearFrame();
      for (int r = 1; r <= 2; ++r) {
        f.dist[static_cast<size_t>(r * 4 + colA)] = distMm;
        if (colB >= 0 && colB < 4) {
          f.dist[static_cast<size_t>(r * 4 + colB)] = distMm;
        }
      }
      return f;
    };
    auto makeRowFrame = [&](int rowA, int rowB, int16_t distMm) {
      Frame16 f = makeClearFrame();
      for (int c = 1; c <= 2; ++c) {
        f.dist[static_cast<size_t>(rowA * 4 + c)] = distMm;
        if (rowB >= 0 && rowB < 4) {
          f.dist[static_cast<size_t>(rowB * 4 + c)] = distMm;
        }
      }
      return f;
    };

    // Test 528ms (16f), 561ms (17f, past 550ms minHoldMs!), and 627ms (19f) horizontal c0 -> c3 swipes
    for (uint32_t totalFrames : {16U, 17U, 19U}) {
      hotspot::WaveGestureDetector detSwipe(cfg30);
      uint32_t t = 30000U;
      for (uint32_t f = 0U; f < totalFrames; ++f) {
        const uint32_t phase = (f * 5U) / totalFrames;
        Frame16 fr = (phase == 0U)   ? makeColFrame(0, -1, 160)
                     : (phase == 1U) ? makeColFrame(0, 1, 162)
                     : (phase == 2U) ? makeColFrame(1, 2, 159)
                     : (phase == 3U) ? makeColFrame(2, 3, 161)
                                     : makeColFrame(3, -1, 160);
        check(detSwipe.update(fr.dist.data(), fr.status.data(), 16, t) == hotspot::WaveEvent::None,
              "3B: c0->c3 horizontal swipe never cross-fires StripToggle in-place");
        t += 33U;
      }
      check(detSwipe.update(clear.dist.data(), clear.status.data(), 16, t) ==
                hotspot::WaveEvent::Toggle,
            "3B: 481..650ms c0->c3 horizontal swipe fires Bulb Toggle on exit");
    }

    // Slow >650ms lateral meander (22f = 726ms > maxLateralWaveMs) returns None (neither Toggle nor StripToggle)
    {
      hotspot::WaveGestureDetector detSlowMeander(cfg30);
      uint32_t t = 35000U;
      for (uint32_t f = 0U; f < 22U; ++f) {
        const int col = static_cast<int>((f * 4U) / 22U);
        Frame16 fr = makeColFrame(col, -1, 160);
        check(detSlowMeander.update(fr.dist.data(), fr.status.data(), 16, t) == hotspot::WaveEvent::None,
              "3B negative control: slow lateral meander never fires StripToggle");
        t += 33U;
      }
      check(detSlowMeander.update(clear.dist.data(), clear.status.data(), 16, t) ==
                hotspot::WaveEvent::None,
            "3B negative control: >650ms slow lateral meander does not fire Bulb Toggle");
    }

    // Reverse c3 -> c0 (561ms) and vertical r0 -> r3 (561ms) also fire Bulb Toggle!
    {
      hotspot::WaveGestureDetector detRev(cfg30);
      hotspot::WaveGestureDetector detVert(cfg30);
      uint32_t t = 40000U;
      for (uint32_t f = 0U; f < 17U; ++f) {
        const int stage = static_cast<int>((f * 4U) / 17U);
        Frame16 fCol = makeColFrame(3 - stage, -1, 165);
        Frame16 fRow = makeRowFrame(stage, -1, 165);
        check(detRev.update(fCol.dist.data(), fCol.status.data(), 16, t) == hotspot::WaveEvent::None &&
                  detVert.update(fRow.dist.data(), fRow.status.data(), 16, t) == hotspot::WaveEvent::None,
              "3B: reverse/vertical swipe mid-pass returns None");
        t += 33U;
      }
      check(detRev.update(clear.dist.data(), clear.status.data(), 16, t) == hotspot::WaveEvent::Toggle &&
                detVert.update(clear.dist.data(), clear.status.data(), 16, t) == hotspot::WaveEvent::Toggle,
            "3B: 561ms reverse c3->c0 and vertical r0->r3 swipes fire Bulb Toggle");
    }

    // Lateral entry from c0 (66ms) followed by 560ms stationary center hold (c1..c2) -> StripToggle!
    {
      hotspot::WaveGestureDetector detEnterHold(cfg30);
      uint32_t t = 45000U;
      const Frame16 c0 = makeColFrame(0, -1, 165);
      const Frame16 c01 = makeColFrame(0, 1, 160);
      const Frame16 center = makeColFrame(1, 2, 155);
      check(detEnterHold.update(c0.dist.data(), c0.status.data(), 16, t) == hotspot::WaveEvent::None,
            "3B entry frame 1");
      t += 33U;
      check(detEnterHold.update(c01.dist.data(), c01.status.data(), 16, t) == hotspot::WaveEvent::None,
            "3B entry frame 2");
      t += 33U;
      int stripFires = 0;
      for (int f = 0; f < 20; ++f) {
        if (detEnterHold.update(center.dist.data(), center.status.data(), 16, t) ==
            hotspot::WaveEvent::StripToggle) {
          ++stripFires;
        }
        t += 33U;
      }
      check(stripFires == 1 && detEnterHold.state() == hotspot::WaveState::HoldRelease,
            "3B: lateral c0 entry + stationary center hover re-anchors and fires StripToggle once");
    }

    // Lateral entry from c0 (66ms) + 495ms stationary center hold (exiting at 561ms in 481..549ms
    // early-exit window, <= 650ms) MUST fire StripToggle (NOT Bulb Toggle)!
    {
      hotspot::WaveGestureDetector detEnterEarlyExit(cfg30);
      uint32_t t = 46000U;
      const Frame16 c0 = makeColFrame(0, -1, 165);
      const Frame16 c01 = makeColFrame(0, 1, 160);
      const Frame16 center = makeColFrame(1, 2, 155);
      (void)detEnterEarlyExit.update(c0.dist.data(), c0.status.data(), 16, t);
      t += 33U;
      (void)detEnterEarlyExit.update(c01.dist.data(), c01.status.data(), 16, t);
      t += 33U;  // t=46066: settles at center on next frame (t=46066, holdStartMs_=46066)
      for (int f = 0; f < 15; ++f) {
        check(detEnterEarlyExit.update(center.dist.data(), center.status.data(), 16, t) ==
                  hotspot::WaveEvent::None,
              "3B early-exit stationary center frame");
        t += 33U;  // after 15 frames, t = 46066 + 495 = 46561 (holdElapsed=495ms, heldMs=561ms)
      }
      check(detEnterEarlyExit.update(clear.dist.data(), clear.status.data(), 16, t) ==
                hotspot::WaveEvent::StripToggle,
            "3B: lateral c0 entry + 495ms stationary hold exiting at 561ms fires StripToggle (never Bulb)");
    }

    // Wide 3-column open palm (~9cm wide covering c0,c1,c2 -> c1,c2,c3, centroid 100 -> 200)
    // sweeping horizontally in 561ms MUST fire Bulb Toggle and NEVER cross-fire StripToggle!
    {
      auto make3ColFrame = [&](int startCol, int16_t distMm) {
        Frame16 f = makeClearFrame();
        for (int r = 1; r <= 2; ++r) {
          for (int dc = 0; dc < 3; ++dc) {
            f.dist[static_cast<size_t>(r * 4 + startCol + dc)] = distMm;
          }
        }
        return f;
      };
      hotspot::WaveGestureDetector detWideSwipe(cfg30);
      uint32_t t = 47000U;
      const Frame16 left3 = make3ColFrame(0, 155);   // c0,c1,c2 -> cx = 100
      const Frame16 right3 = make3ColFrame(1, 155);  // c1,c2,c3 -> cx = 200
      for (uint32_t f = 0U; f < 17U; ++f) {
        const Frame16& cur = (f < 8U) ? left3 : right3;
        check(detWideSwipe.update(cur.dist.data(), cur.status.data(), 16, t) ==
                  hotspot::WaveEvent::None,
              "3B: 3-column wide palm horizontal sweep never fires StripToggle in-place");
        t += 33U;
      }
      check(detWideSwipe.update(clear.dist.data(), clear.status.data(), 16, t) ==
                hotspot::WaveEvent::Toggle,
            "3B: 561ms 3-column wide palm sweep (cx 100->200) fires Bulb Toggle on exit");
    }
  }

  // 3C) Off-axis 2-zone hold tolerant of 1-frame (<= 40ms) status=255 dropouts (both 1-of-2
  //     partial dropout and 2-of-2 simultaneous status=255 dropout) without firing Toggle or Blocked!
  {
    Frame16 offAxis2 = makeClearFrame();
    offAxis2.dist[3] = 150;
    offAxis2.dist[7] = 152;

    Frame16 oneDropout = offAxis2;
    oneDropout.status[7] = 255U;  // 1 of 2 zones drops out (inRangeZones == 1 -> !present)

    Frame16 bothDropout = offAxis2;
    bothDropout.status[3] = 255U;  // Both off-axis zones flicker status=255 for 1 frame (inRangeZones == 0)
    bothDropout.status[7] = 255U;

    hotspot::WaveGestureDetector det(cfg30);
    uint32_t t = 50000U;
    int stripFires = 0;
    int bulbFires = 0;
    for (int f = 0; f < 22; ++f) {
      const Frame16& cur = (f == 6) ? oneDropout : ((f == 12) ? bothDropout : offAxis2);
      const auto ev = det.update(cur.dist.data(), cur.status.data(), 16, t);
      if (ev == hotspot::WaveEvent::StripToggle) {
        ++stripFires;
      } else if (ev == hotspot::WaveEvent::Toggle) {
        ++bulbFires;
      }
      t += 33U;
    }
    check(bulbFires == 0 && stripFires == 1 && det.state() == hotspot::WaveState::HoldRelease,
          "3C: off-axis 2-zone hold survives isolated 1-frame status=255 dropouts and fires StripToggle");

    // 2 consecutive dropout/exit frames after a 200ms 2-zone wave still fire Bulb Toggle cleanly!
    hotspot::WaveGestureDetector detWaveExit(cfg30);
    uint32_t tw = 55000U;
    for (int f = 0; f < 6; ++f) {
      check(detWaveExit.update(offAxis2.dist.data(), offAxis2.status.data(), 16, tw) ==
                hotspot::WaveEvent::None,
            "3C: 2-zone wave mid-pass");
      tw += 33U;
    }
    check(detWaveExit.update(oneDropout.dist.data(), oneDropout.status.data(), 16, tw) ==
              hotspot::WaveEvent::None,
          "3C: 1st trailing 1-zone exit frame bridges <=40ms");
    check(detWaveExit.update(clear.dist.data(), clear.status.data(), 16, tw + 33U) ==
              hotspot::WaveEvent::Toggle,
          "3C: 2nd consecutive !present frame classifies pre-dropout wave as Bulb Toggle");

    // Frame-1 (presentFrames_ == 1) status=255 dropout on 2-zone hold bridges seamlessly without
    // wiping stateStartMs_, while 1-frame noise + 1-frame status=255 + clear still returns None!
    hotspot::WaveGestureDetector detFrame1Drop(cfg30);
    uint32_t tf1 = 56000U;
    int f1Strip = 0;
    for (int f = 0; f < 18; ++f) {
      const Frame16& cur = (f == 1) ? oneDropout : offAxis2;
      if (detFrame1Drop.update(cur.dist.data(), cur.status.data(), 16, tf1) ==
          hotspot::WaveEvent::StripToggle) {
        ++f1Strip;
      }
      tf1 += 33U;
    }
    check(f1Strip == 1, "3C: Frame-1 status=255 dropout bridges without delaying 550ms StripToggle");

    hotspot::WaveGestureDetector detNoiseDrop(cfg30);
    check(detNoiseDrop.update(offAxis2.dist.data(), offAxis2.status.data(), 16, 57000U) ==
              hotspot::WaveEvent::None &&
              detNoiseDrop.update(oneDropout.dist.data(), oneDropout.status.data(), 16, 57033U) ==
                  hotspot::WaveEvent::None &&
              detNoiseDrop.update(clear.dist.data(), clear.status.data(), 16, 57066U) ==
                  hotspot::WaveEvent::None &&
              detNoiseDrop.state() == hotspot::WaveState::Idle,
          "3C negative control: 1-frame spike + 1-frame dropout + clear produces None");
  }

  // 3D) Latched static clutter across [70..154mm] (78mm, 100mm, 125mm, 148mm) MUST NEVER
  //     dead-zone foreground Bulb waves OR make StripToggle palm holds impossible!
  {
    struct ClutterCase {
      int16_t clutterMm;
      int16_t handMm;
    };
    static constexpr ClutterCase kCases[] = {
        {78, 32},   // [70..94mm] near-lens latched clutter -> hand @32mm (46mm separation)
        {100, 50},  // [95..109mm] latched clutter -> hand @50mm (50mm separation)
        {125, 72},  // [110..134mm] latched clutter -> hand @72mm (53mm separation)
        {148, 98},  // [135..154mm] latched clutter -> hand @98mm (50mm separation, >=95mm)
    };
    for (const auto& tc : kCases) {
      hotspot::WaveGestureDetector det(cfg30);
      const Frame16 clutter = makeHandFrame(tc.clutterMm, 8, 5);
      uint32_t t = 60000U;
      // Latch static clutter (>5.0s / >=90 frames) + unblock to Idle with clutter still present
      int stripDuringLatch = 0;
      int bulbDuringLatch = 0;
      for (int f = 0; f < 165; ++f) {
        const auto ev = det.update(clutter.dist.data(), clutter.status.data(), 16, t);
        if (ev == hotspot::WaveEvent::StripToggle) {
          ++stripDuringLatch;
        } else if (ev == hotspot::WaveEvent::Toggle) {
          ++bulbDuringLatch;
        }
        t += 33U;
      }
      const int expectedLatchHolds = (tc.clutterMm >= cfg30.minHoldDistMm) ? 1 : 0;
      check(bulbDuringLatch == 0 && stripDuringLatch == expectedLatchHolds,
            "3D: clutter latch never fires BulbToggle (<95mm 0 holds; >=95mm 1 initial HoldRelease -> latch)");
      check(det.state() == hotspot::WaveState::Idle && det.zoneBaselineMm(0) == tc.clutterMm,
            "3D: clutter baseline latched and returned to Idle");

      // Stationary +/-18mm clutter jitter stays 100% masked
      for (int f = 0; f < 10; ++f) {
        Frame16 jit = makeHandFrame(
            static_cast<int16_t>(tc.clutterMm + ((f % 2 == 0) ? 18 : -18)), 8, 5);
        check(det.update(jit.dist.data(), jit.status.data(), 16, t) == hotspot::WaveEvent::None &&
                  det.state() == hotspot::WaveState::Idle,
              "3D: +/-18mm stationary clutter jitter ignored");
        t += 33U;
      }

      // 1) Quick Wave in front of [70..154mm] clutter -> fires Bulb Toggle!
      Frame16 handInFront = clutter;
      for (size_t z = 0; z < 6U; ++z) {
        handInFront.dist[z] = tc.handMm;
      }
      for (int f = 0; f < 4; ++f) {
        check(det.update(handInFront.dist.data(), handInFront.status.data(), 16, t) ==
                  hotspot::WaveEvent::None,
              "3D: quick wave in front of clutter enters Present");
        t += 33U;
      }
      check(det.update(clutter.dist.data(), clutter.status.data(), 16, t) ==
                hotspot::WaveEvent::Toggle,
            "3D: quick wave in front of [70..154mm] clutter fires Bulb Toggle!");
      t += 450U;
      (void)det.update(clutter.dist.data(), clutter.status.data(), 16, t);
      check(det.state() == hotspot::WaveState::Idle, "3D: cooldown clears back to Idle over clutter");
      t += 33U;

      // 2) 0.55s Palm Hold in front of [70..154mm] clutter -> fires StripToggle live in-place!
      int stripFires = 0;
      for (int f = 0; f < 22; ++f) {
        const auto ev = det.update(handInFront.dist.data(), handInFront.status.data(), 16, t);
        if (ev == hotspot::WaveEvent::StripToggle) {
          ++stripFires;
        } else {
          check(ev == hotspot::WaveEvent::None, "3D: no premature Bulb toggle during clutter hold");
        }
        t += 33U;
      }
      check(stripFires == 1 && det.state() == hotspot::WaveState::HoldRelease,
            "3D: 0.55s palm hold in front of [70..154mm] clutter fires StripToggle live in-place!");
    }
  }

  // 3E) Obstruction (pillow/arm/phone) resting < minHoldDistMm (70..94mm) and then lifted off
  //     through >= 95mm within 481..1800ms (fast, medium, OR slow monotonic +20mm/frame lift-off)
  //     MUST NEVER false-fire StripToggle!
  {
    const Frame16 restArm = makeHandFrame(78, 8, 5);
    for (uint32_t restFrames : {15U, 21U, 36U}) {  // ~495ms, ~693ms, ~1188ms resting at 78mm
      hotspot::WaveGestureDetector detLift(cfg30);
      uint32_t t = 80000U;
      for (uint32_t f = 0U; f < restFrames; ++f) {
        check(detLift.update(restArm.dist.data(), restArm.status.data(), 16, t) ==
                  hotspot::WaveEvent::None,
              "3E: resting <95mm arm never triggers");
        t += 33U;
      }
      for (int16_t liftDist : {int16_t{115}, int16_t{185}, int16_t{290}}) {
        const Frame16 lift = makeHandFrame(liftDist, 8, 5);
        check(detLift.update(lift.dist.data(), lift.status.data(), 16, t) ==
                  hotspot::WaveEvent::None,
              "3E: lifting resting arm through >=95mm NEVER false-fires StripToggle in-place!");
        t += 33U;
      }
      check(detLift.update(clear.dist.data(), clear.status.data(), 16, t) ==
                hotspot::WaveEvent::None,
            "3E: resting arm exit after lift-off NEVER false-fires StripToggle or BulbToggle!");
    }

    // Slow monotonic +20mm/frame lift-off from 78mm across 95..455mm over ~600ms -> 0 triggers!
    hotspot::WaveGestureDetector detSlowLift(cfg30);
    uint32_t ts = 90000U;
    for (int f = 0; f < 12; ++f) {
      check(detSlowLift.update(restArm.dist.data(), restArm.status.data(), 16, ts) ==
                hotspot::WaveEvent::None,
            "3E: pre-lift 78mm rest");
      ts += 33U;
    }
    for (int16_t d = 95; d <= 455; d = static_cast<int16_t>(d + 20)) {
      const Frame16 slow = makeHandFrame(d, 8, 5);
      check(detSlowLift.update(slow.dist.data(), slow.status.data(), 16, ts) ==
                hotspot::WaveEvent::None,
            "3E: slow monotonic +20mm/frame lift-off resets receding Z anchor with 0 triggers");
      ts += 33U;
    }
    check(detSlowLift.update(clear.dist.data(), clear.status.data(), 16, ts) ==
              hotspot::WaveEvent::None,
          "3E: slow lift-off exit produces 0 triggers");

    // Sleeping arm resting at 78mm (<95mm) for >480ms (528ms) then lifting ONLY +35..65mm
    // (115..145mm, delta < 95mm maxHoverDeltaMm!) and pausing for 600ms before sliding sideways
    // MUST produce 0 StripToggle and 0 BulbToggle triggers!
    hotspot::WaveGestureDetector detPausedLift(cfg30);
    uint32_t tp = 95000U;
    for (int f = 0; f < 17; ++f) {  // 16 * 33 = 528ms > 480ms resting at 78mm
      check(detPausedLift.update(restArm.dist.data(), restArm.status.data(), 16, tp) ==
                hotspot::WaveEvent::None,
            "3E: >480ms resting 78mm arm");
      tp += 33U;
    }
    for (int f = 0; f < 20; ++f) {  // 660ms slow hover/pause at 120..145mm (<95mm Z excursion!)
      Frame16 pausedLift = makeClearFrame();
      const size_t colOff = (f >= 15) ? 2U : 0U;  // lateral slide near exit
      for (size_t z = 0; z < 6U; ++z) {
        pausedLift.dist[(z + colOff) % 16U] = static_cast<int16_t>(120 + (f % 6) * 4);
      }
      check(detPausedLift.update(pausedLift.dist.data(), pausedLift.status.data(), 16, tp) ==
                hotspot::WaveEvent::None,
            "3E: paused 120..145mm lift-off after >480ms <95mm rest NEVER false-fires StripToggle!");
      tp += 33U;
    }
    check(detPausedLift.update(clear.dist.data(), clear.status.data(), 16, tp) ==
              hotspot::WaveEvent::None,
          "3E: paused lift-off exit produces 0 triggers");

    // Single already-masked wire (baseline=85mm) shifting permanently to 48mm (25..69mm):
    // preserves baseline=85 at 20 frames (<30 brief dip), then re-masks to 48 at 30 frames (1s)
    // so inRangeZones disarms from 1 -> 0!
    hotspot::WaveGestureDetector detShiftedWire(cfg30);
    Frame16 wire85 = makeClearFrame();
    wire85.dist[0] = 85;
    uint32_t tw = 110000U;
    for (int f = 0; f < 30; ++f) {
      (void)detShiftedWire.update(wire85.dist.data(), wire85.status.data(), 16, tw);
      tw += 33U;
    }
    check(detShiftedWire.zoneBaselineMm(0) == 85, "3D/wire: 85mm baseline established");
    Frame16 wire48 = makeClearFrame();
    wire48.dist[0] = 48;
    for (int f = 0; f < 20; ++f) {
      (void)detShiftedWire.update(wire48.dist.data(), wire48.status.data(), 16, tw);
      tw += 33U;
    }
    check(detShiftedWire.zoneBaselineMm(0) == 85, "3D/wire: brief 20-frame dip preserves 85mm");
    for (int f = 20; f < 30; ++f) {
      (void)detShiftedWire.update(wire48.dist.data(), wire48.status.data(), 16, tw);
      tw += 33U;
    }
    check(detShiftedWire.zoneBaselineMm(0) == 48 &&
              detShiftedWire.lastStats().inRangeZones == 0U,
          "3D/wire: sustained 1s 48mm shifted wire re-masks and disarms inRangeZones to 0");
  }
}

}  // namespace

int main() {
  testFrameEvaluation();
  testQuickWaveAndCooldown();
  testShortNoiseSpikeIgnored();
  testStaticObstructionBlockedAndRecovery();
  testAdaptiveDeskClutterCalibrationAndWaveOverDesk();
  testSingleWireMaskAndDeadzoneFreeClear();
  testMillisWraparoundSafety();
  testCooldownBaselineClearAndDeliveryLoop();
  test30HzFastFlickAndScaledClutterWindows();
  testDualGestureBoundariesHoverStripAndZeroCrossLag();
  test49DayIdleRolloverAndPriorityPreemption();
  testPhysicalGestureRegressions3ATo3E();
  std::printf("PASS: wave_gesture unit tests (%d/%d checks passed)\n", g_passed, g_passed);
  return 0;
}
