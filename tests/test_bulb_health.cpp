#include <cassert>
#include <cstdio>
#include <cstring>

#include "bulb_config.h"
#include "bulb_health.h"

namespace {

int g_assertions = 0;

#define CHECK(expr)                                                                    \
  do {                                                                                 \
    ++g_assertions;                                                                    \
    if (!(expr)) {                                                                     \
      std::fprintf(stderr, "FAIL (%s:%d): %s\n", __FILE__, __LINE__, #expr);          \
      return 1;                                                                        \
    }                                                                                  \
  } while (false)

constexpr int64_t kDayLocalBase = 20000LL * 86400LL;  // > kMinValidEpochSec (1.728e9)

int64_t makeUtcForLocal(int64_t dayOffset, int hh, int mm, int ss, int16_t tzOffsetMins) {
  const int64_t localSec =
      kDayLocalBase + dayOffset * 86400LL + static_cast<int64_t>(hh) * 3600LL +
      static_cast<int64_t>(mm) * 60LL + static_cast<int64_t>(ss);
  return localSec - static_cast<int64_t>(tzOffsetMins) * 60LL;
}

}  // namespace

int main() {
  // 1) Generated bulb_config.h kBulbHealth defaults (bulb_config.json)
  CHECK(bulbcfg::kBulbHealth.enabled);
  CHECK(bulbcfg::kBulbHealth.nightOffEnabled);
  CHECK(bulbcfg::kBulbHealth.nightOffMinOfDay == 90);      // 01:30
  CHECK(bulbcfg::kBulbHealth.morningOffEnabled);
  CHECK(bulbcfg::kBulbHealth.morningOffMinOfDay == 510);   // 08:30
  CHECK(bulbcfg::kBulbHealth.maxContinuousOnMins == 240);     // 4 hours
  CHECK(bulbcfg::kBulbHealth.pollIntervalSecs == 300);        // 5 minutes
  CHECK(bulbcfg::kBulbHealth.defaultMaxBrightnessPct == 70);  // 70% default cap

  CHECK(std::strcmp(BulbHealthPolicy::reasonToString(HealthOffReason::None), "none") == 0);
  CHECK(std::strcmp(BulbHealthPolicy::reasonToString(HealthOffReason::NightAutoOff),
                    "night_auto_off") == 0);
  CHECK(std::strcmp(BulbHealthPolicy::reasonToString(HealthOffReason::MorningAutoOff),
                    "morning_auto_off") == 0);
  CHECK(std::strcmp(BulbHealthPolicy::reasonToString(HealthOffReason::MaxContinuousOn),
                    "max_continuous_on") == 0);

  const auto& cfg = bulbcfg::kBulbHealth;
  const int16_t tz = bulbcfg::kSleepSchedule.tzOffsetMins;  // +330 IST

  // 2) Invalid / unsynced clock rejection
  BulbHealthPolicy sched;
  CHECK(sched.pollScheduledOff(0, tz, cfg) == HealthOffReason::None);
  CHECK(sched.pollScheduledOff(SleepScheduler::kMinValidEpochSec - 1, tz, cfg) ==
        HealthOffReason::None);
  CHECK(sched.pollScheduledOff(SleepScheduler::kMaxValidEpochSec + 1, tz, cfg) ==
        HealthOffReason::None);
  CHECK(sched.pollScheduledOff(1700000000000LL, tz, cfg) == HealthOffReason::None);
  CHECK(!sched.hasNightOffFiredToday(makeUtcForLocal(0, 1, 30, 0, tz), tz, cfg));
  CHECK(!sched.hasMorningOffFiredToday(makeUtcForLocal(0, 8, 30, 0, tz), tz, cfg));

  // 3) Night (01:30) and Morning (08:30) once-per-day triggers + next day re-fire
  CHECK(sched.pollScheduledOff(makeUtcForLocal(0, 1, 29, 59, tz), tz, cfg) ==
        HealthOffReason::None);
  CHECK(sched.pollScheduledOff(makeUtcForLocal(0, 1, 30, 0, tz), tz, cfg) ==
        HealthOffReason::NightAutoOff);
  CHECK(sched.hasNightOffFiredToday(makeUtcForLocal(0, 1, 30, 0, tz), tz, cfg));
  CHECK(sched.pollScheduledOff(makeUtcForLocal(0, 1, 30, 30, tz), tz, cfg) ==
        HealthOffReason::None);
  CHECK(sched.pollScheduledOff(makeUtcForLocal(0, 1, 31, 59, tz), tz, cfg) ==
        HealthOffReason::None);

  CHECK(sched.pollScheduledOff(makeUtcForLocal(0, 8, 29, 59, tz), tz, cfg) ==
        HealthOffReason::None);
  CHECK(sched.pollScheduledOff(makeUtcForLocal(0, 8, 30, 10, tz), tz, cfg) ==
        HealthOffReason::MorningAutoOff);
  CHECK(sched.hasMorningOffFiredToday(makeUtcForLocal(0, 8, 30, 10, tz), tz, cfg));
  CHECK(sched.pollScheduledOff(makeUtcForLocal(0, 8, 31, 0, tz), tz, cfg) ==
        HealthOffReason::None);

  // Day 1 resets independently and fires again
  CHECK(!sched.hasNightOffFiredToday(makeUtcForLocal(1, 1, 30, 0, tz), tz, cfg));
  CHECK(sched.pollScheduledOff(makeUtcForLocal(1, 1, 30, 5, tz), tz, cfg) ==
        HealthOffReason::NightAutoOff);
  CHECK(!sched.hasMorningOffFiredToday(makeUtcForLocal(1, 8, 30, 0, tz), tz, cfg));
  CHECK(sched.pollScheduledOff(makeUtcForLocal(1, 8, 30, 5, tz), tz, cfg) ==
        HealthOffReason::MorningAutoOff);

  // 4) Midnight-wrapping night_off at 23:59 -> 00:00 must NOT double-fire
  BulbHealthPolicy wrapSched;
  bulbcfg::BulbHealthConfig wrapCfg = cfg;
  wrapCfg.nightOffMinOfDay = 23 * 60 + 59;
  CHECK(wrapSched.pollScheduledOff(makeUtcForLocal(0, 23, 59, 20, tz), tz, wrapCfg) ==
        HealthOffReason::NightAutoOff);
  CHECK(wrapSched.pollScheduledOff(makeUtcForLocal(1, 0, 0, 10, tz), tz, wrapCfg) ==
        HealthOffReason::None);
  CHECK(wrapSched.pollScheduledOff(makeUtcForLocal(1, 23, 59, 5, tz), tz, wrapCfg) ==
        HealthOffReason::NightAutoOff);

  // 5) Disabled flags suppress scheduled triggers
  BulbHealthPolicy disSched;
  bulbcfg::BulbHealthConfig noNightCfg = cfg;
  noNightCfg.nightOffEnabled = false;
  CHECK(disSched.pollScheduledOff(makeUtcForLocal(0, 1, 30, 0, tz), tz, noNightCfg) ==
        HealthOffReason::None);
  CHECK(disSched.pollScheduledOff(makeUtcForLocal(0, 8, 30, 0, tz), tz, noNightCfg) ==
        HealthOffReason::MorningAutoOff);

  bulbcfg::BulbHealthConfig allDisCfg = cfg;
  allDisCfg.enabled = false;
  CHECK(disSched.pollScheduledOff(makeUtcForLocal(1, 1, 30, 0, tz), tz, allDisCfg) ==
        HealthOffReason::None);
  CHECK(disSched.pollScheduledOff(makeUtcForLocal(1, 8, 30, 0, tz), tz, allDisCfg) ==
        HealthOffReason::None);

  // 5b) Retry-safe peekScheduledOff() + commitScheduledOff() within 5-minute window
  BulbHealthPolicy retrySched;
  CHECK(retrySched.peekScheduledOff(makeUtcForLocal(0, 1, 30, 0, tz), tz, cfg) ==
        HealthOffReason::NightAutoOff);
  // Simulate turnOff failure: uncommitted peek stays due through +4m59s
  CHECK(!retrySched.hasNightOffFiredToday(makeUtcForLocal(0, 1, 30, 0, tz), tz, cfg));
  CHECK(retrySched.peekScheduledOff(makeUtcForLocal(0, 1, 34, 59, tz), tz, cfg) ==
        HealthOffReason::NightAutoOff);
  // Once confirmed succeeded, commitScheduledOff suppresses further triggers for today
  retrySched.commitScheduledOff(
      HealthOffReason::NightAutoOff, makeUtcForLocal(0, 1, 31, 0, tz), tz, cfg);
  CHECK(retrySched.hasNightOffFiredToday(makeUtcForLocal(0, 1, 31, 0, tz), tz, cfg));
  CHECK(retrySched.peekScheduledOff(makeUtcForLocal(0, 1, 32, 0, tz), tz, cfg) ==
        HealthOffReason::None);
  // Expired after 5-minute window (+5m00s)
  BulbHealthPolicy expiredSched;
  CHECK(expiredSched.peekScheduledOff(makeUtcForLocal(0, 1, 35, 0, tz), tz, cfg) ==
        HealthOffReason::None);

  // 6) Continuous-ON tracking: accumulates across 5m polls up to 239m, trips at 240m and resets
  BulbHealthPolicy tracker;
  uint32_t tMs = 60000UL;
  CHECK(tracker.onPowerSample(true, tMs, cfg) == HealthOffReason::None);
  CHECK(tracker.isTrackingOn());
  CHECK(tracker.continuousOnMins() == 0);

  for (int i = 1; i <= 47; ++i) {
    tMs += 300000UL;  // +5 mins each -> at i=47, elapsed = 235m
    CHECK(tracker.onPowerSample(true, tMs, cfg) == HealthOffReason::None);
    CHECK(tracker.continuousOnMins() == static_cast<uint32_t>(i * 5));
  }
  // +4m -> 239m: still under 240m
  tMs += 240000UL;
  CHECK(tracker.onPowerSample(true, tMs, cfg) == HealthOffReason::None);
  CHECK(tracker.continuousOnMins() == 239);
  // +1m -> 240m: trips MaxContinuousOn and stays armed until caller confirms turnOff succeeded
  tMs += 60000UL;
  CHECK(tracker.onPowerSample(true, tMs, cfg) == HealthOffReason::MaxContinuousOn);
  CHECK(tracker.isTrackingOn());
  CHECK(tracker.continuousOnMins() == 240);
  // If turnOff failed, onPollFailure + next ON poll retries MaxContinuousOn immediately
  tracker.onPollFailure(tMs + 1000UL);
  CHECK(tracker.onPowerSample(true, tMs + 301000UL, cfg) == HealthOffReason::MaxContinuousOn);
  // Once turnOff succeeds, resetContinuousOn clears state
  tracker.resetContinuousOn();
  CHECK(!tracker.isTrackingOn());
  CHECK(tracker.continuousOnMins() == 0);

  // 7) Bulb OFF sample clears tracking
  CHECK(tracker.onPowerSample(true, 100000UL, cfg) == HealthOffReason::None);
  CHECK(tracker.onPowerSample(true, 400000UL, cfg) == HealthOffReason::None);
  CHECK(tracker.continuousOnMins() == 5);
  CHECK(tracker.onPowerSample(false, 700000UL, cfg) == HealthOffReason::None);
  CHECK(!tracker.isTrackingOn());
  CHECK(tracker.continuousOnMins() == 0);

  // 8) Poll failure preserves accumulated duration without counting unreachable gap
  CHECK(tracker.onPowerSample(true, 1000000UL, cfg) == HealthOffReason::None);
  CHECK(tracker.onPowerSample(true, 1600000UL, cfg) == HealthOffReason::None);  // +10m (clamped maxStepMs)
  CHECK(tracker.continuousOnMins() == 10);
  tracker.onPollFailure(5000000UL);  // unreachable gap skipped
  CHECK(tracker.isTrackingOn());
  CHECK(tracker.continuousOnMins() == 10);
  CHECK(tracker.onPowerSample(true, 5300000UL, cfg) == HealthOffReason::None);  // +5m -> 15m
  CHECK(tracker.continuousOnMins() == 15);
  tracker.resetContinuousOn();
  CHECK(!tracker.isTrackingOn());
  CHECK(tracker.continuousOnMins() == 0);

  // 9) maxStepMs clamp prevents single huge stall from overflowing 240m
  CHECK(tracker.onPowerSample(true, 1000UL, cfg) == HealthOffReason::None);
  CHECK(tracker.onPowerSample(true, 1000UL + 36000000UL, cfg) == HealthOffReason::None);
  CHECK(tracker.continuousOnMins() == 10);  // clamped to 600000ms = 10m
  tracker.resetContinuousOn();

  // 10) 49-day uint32_t millis() rollover safety
  CHECK(tracker.onPowerSample(true, 0xFFFF0000U, cfg) == HealthOffReason::None);
  CHECK(tracker.onPowerSample(true, 0x00040000U, cfg) == HealthOffReason::None);  // dt = 0x50000 = 327680ms = 5m
  CHECK(tracker.continuousOnMins() == 5);
  tracker.resetContinuousOn();

  // 11) maxContinuousOnMins == 0 disables continuous guard without clearing brightness session
  BulbHealthPolicy brPol;
  uint8_t targetBr = 0;
  CHECK(brPol.evaluateDefaultBrightnessCap(true, true, 60, cfg, targetBr) == false);
  CHECK(brPol.isSessionBrightnessHandled());
  bulbcfg::BulbHealthConfig noCapCfg = cfg;
  noCapCfg.maxContinuousOnMins = 0;
  CHECK(brPol.onPowerSample(true, 10000UL, noCapCfg) == HealthOffReason::None);
  CHECK(!brPol.isTrackingOn());
  CHECK(brPol.isSessionBrightnessHandled());
  // Resetting for section 12
  brPol.resetOffSession();
  CHECK(!brPol.isSessionBrightnessHandled());

  // 12) Default brightness cap (70% once per ON session; manual overrides allowed until OFF)
  // 12a) OFF -> ON at 100%: triggers clamp to 70%, stays unarmed if clamp failed until marked
  CHECK(brPol.evaluateDefaultBrightnessCap(true, true, 100, cfg, targetBr) == true);
  CHECK(targetBr == 70);
  CHECK(!brPol.isSessionBrightnessHandled());
  // Retry while failed: still asks to clamp to 70%
  CHECK(brPol.evaluateDefaultBrightnessCap(true, true, 100, cfg, targetBr) == true);
  CHECK(targetBr == 70);
  // Mark succeeded -> manual raise to 100% is now allowed for rest of ON session
  brPol.markSessionBrightnessHandled();
  CHECK(brPol.isSessionBrightnessHandled());
  CHECK(brPol.evaluateDefaultBrightnessCap(true, true, 100, cfg, targetBr) == false);
  CHECK(targetBr == 0);

  // 12b) Turn OFF resets session flag -> next turn-ON at 100% clamps back to 70%
  CHECK(brPol.evaluateDefaultBrightnessCap(false, true, 100, cfg, targetBr) == false);
  CHECK(!brPol.isSessionBrightnessHandled());
  CHECK(brPol.evaluateDefaultBrightnessCap(true, true, 100, cfg, targetBr) == true);
  CHECK(targetBr == 70);
  brPol.markSessionBrightnessHandled();
  brPol.resetOffSession();
  CHECK(!brPol.isSessionBrightnessHandled());

  // 12c) Fresh turn-ON at <= 70% (e.g. 60%) skips clamp, marks handled -> manual raise to 100% allowed
  CHECK(brPol.evaluateDefaultBrightnessCap(true, true, 60, cfg, targetBr) == false);
  CHECK(brPol.isSessionBrightnessHandled());
  CHECK(brPol.evaluateDefaultBrightnessCap(true, true, 100, cfg, targetBr) == false);
  brPol.resetOffSession();

  // 12d) Missing brightness sample (scene mode / unknown) does not lock out next valid 100% sample
  CHECK(brPol.evaluateDefaultBrightnessCap(true, false, 0, cfg, targetBr) == false);
  CHECK(!brPol.isSessionBrightnessHandled());
  CHECK(brPol.evaluateDefaultBrightnessCap(true, true, 100, cfg, targetBr) == true);
  CHECK(targetBr == 70);
  brPol.resetOffSession();

  // 12e) Disabled flags (defaultMaxBrightnessPct=0, 100, or enabled=false) never clamp
  bulbcfg::BulbHealthConfig brOffCfg = cfg;
  brOffCfg.defaultMaxBrightnessPct = 0;
  CHECK(brPol.evaluateDefaultBrightnessCap(true, true, 100, brOffCfg, targetBr) == false);
  brOffCfg.defaultMaxBrightnessPct = 100;
  CHECK(brPol.evaluateDefaultBrightnessCap(true, true, 100, brOffCfg, targetBr) == false);
  bulbcfg::BulbHealthConfig healthDisCfg = cfg;
  healthDisCfg.enabled = false;
  CHECK(brPol.evaluateDefaultBrightnessCap(true, true, 100, healthDisCfg, targetBr) == false);

  std::printf("PASS: BulbHealthPolicy & bulb_config (%d/%d assertions passed)\n",
              g_assertions,
              g_assertions);
  return 0;
}
