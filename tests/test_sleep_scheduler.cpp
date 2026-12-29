#include <cassert>
#include <cstdio>
#include <cstring>

#include "bulb_config.h"
#include "sleep_scheduler.h"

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
  // 1) Generated bulb_config.h invariants (bulb_config.json defaults)
  CHECK(bulbcfg::kCalendar.enabled);
  CHECK(bulbcfg::kCalendar.hueDeg == 225.0);
  CHECK(bulbcfg::kCalendar.blinks == 3);
  CHECK(bulbcfg::kGmail.enabled);
  CHECK(bulbcfg::kGmail.hueDeg == 0.0);
  CHECK(bulbcfg::kGmail.blinks == 3);
  CHECK(!bulbcfg::kDiscord.enabled);
  CHECK(bulbcfg::kSleep.enabled);
  CHECK(bulbcfg::kSleep.hueDeg == 25.0);
  CHECK(bulbcfg::kSleep.blinks == 3);

  for (uint8_t idx = 0; idx <= 4; ++idx) {
    const bulbcfg::AlertPatternConfig& p = bulbcfg::patternByIndex(idx);
    CHECK(p.onMs >= 400);
    CHECK(p.offMs >= 400);
    CHECK(p.pauseMs >= 400);
    CHECK(p.blinks >= 1);
  }

  CHECK(bulbcfg::kSleepSchedule.enabled);
  CHECK(bulbcfg::kSleepSchedule.tzOffsetMins == 330);
  CHECK(bulbcfg::kSleepSchedule.reminderMinOfDay == 60);    // 01:00
  CHECK(bulbcfg::kSleepSchedule.quietStartMinOfDay == 90);  // 01:30
  CHECK(bulbcfg::kSleepSchedule.quietEndMinOfDay == 510);   // 08:30
  CHECK(!bulbcfg::kSleepSchedule.muteAlertsInQuietHours);
  CHECK(bulbcfg::kSleepSchedule.postAction == bulbcfg::SleepPostAction::Dim);
  CHECK(bulbcfg::kSleepSchedule.warmBrightnessPct == 15);
  CHECK(bulbcfg::kSleepSchedule.warmTempPct == 10);

  // 2) Unsynced & out-of-range clock safety
  SleepScheduler sched;
  CHECK(!SleepScheduler::isClockValid(0));
  CHECK(!SleepScheduler::isClockValid(SleepScheduler::kMinValidEpochSec - 1));
  CHECK(SleepScheduler::isClockValid(SleepScheduler::kMinValidEpochSec));
  CHECK(SleepScheduler::isClockValid(SleepScheduler::kMaxValidEpochSec));
  CHECK(!SleepScheduler::isClockValid(SleepScheduler::kMaxValidEpochSec + 1));
  CHECK(!SleepScheduler::isClockValid(1700000000000LL));  // reject milliseconds
  CHECK(!SleepScheduler::isInQuietHours(1700000000000LL, bulbcfg::kSleepSchedule));
  CHECK(!sched.poll(1700000000000LL, bulbcfg::kSleepSchedule));
  CHECK(!SleepScheduler::isInQuietHours(3600, bulbcfg::kSleepSchedule));
  CHECK(!sched.poll(3600, bulbcfg::kSleepSchedule));
  CHECK(sched.lastTriggeredDay() == -1);

  char hhmm[8];
  CHECK(!SleepScheduler::formatLocalHHMM(3600, 330, hhmm, sizeof(hhmm)));
  CHECK(std::strcmp(hhmm, "--:--") == 0);
  CHECK(!SleepScheduler::formatLocalHHMM(makeUtcForLocal(0, 1, 0, 0, 330), 330, hhmm, 5));

  // 3) Same-day quiet window: 01:30 .. 08:30 IST (default mute=false stays unmuted; enabled when mute=true)
  const auto& cfg = bulbcfg::kSleepSchedule;
  CHECK(!SleepScheduler::isInQuietHours(makeUtcForLocal(0, 2, 0, 0, 330), cfg));
  bulbcfg::SleepScheduleConfig muteCfg = cfg;
  muteCfg.muteAlertsInQuietHours = true;
  CHECK(!SleepScheduler::isInQuietHours(makeUtcForLocal(0, 1, 29, 59, 330), muteCfg));
  CHECK(SleepScheduler::isInQuietHours(makeUtcForLocal(0, 1, 30, 0, 330), muteCfg));
  CHECK(SleepScheduler::isInQuietHours(makeUtcForLocal(0, 5, 0, 0, 330), muteCfg));
  CHECK(SleepScheduler::isInQuietHours(makeUtcForLocal(0, 8, 29, 59, 330), muteCfg));
  CHECK(!SleepScheduler::isInQuietHours(makeUtcForLocal(0, 8, 30, 0, 330), muteCfg));
  CHECK(!SleepScheduler::isInQuietHours(makeUtcForLocal(0, 23, 59, 0, 330), muteCfg));

  // 4) Midnight-wrapping quiet window: 23:30 .. 07:00 IST
  bulbcfg::SleepScheduleConfig wrapCfg = muteCfg;
  wrapCfg.quietStartMinOfDay = 23 * 60 + 30;
  wrapCfg.quietEndMinOfDay = 7 * 60;
  CHECK(!SleepScheduler::isInQuietHours(makeUtcForLocal(0, 23, 29, 59, 330), wrapCfg));
  CHECK(SleepScheduler::isInQuietHours(makeUtcForLocal(0, 23, 30, 0, 330), wrapCfg));
  CHECK(SleepScheduler::isInQuietHours(makeUtcForLocal(1, 0, 15, 0, 330), wrapCfg));
  CHECK(SleepScheduler::isInQuietHours(makeUtcForLocal(1, 6, 59, 59, 330), wrapCfg));
  CHECK(!SleepScheduler::isInQuietHours(makeUtcForLocal(1, 7, 0, 0, 330), wrapCfg));

  // 5) Equal start/end or disabled mute disables quiet hours
  bulbcfg::SleepScheduleConfig eqCfg = muteCfg;
  eqCfg.quietEndMinOfDay = eqCfg.quietStartMinOfDay;
  CHECK(!SleepScheduler::isInQuietHours(makeUtcForLocal(0, 1, 30, 0, 330), eqCfg));

  bulbcfg::SleepScheduleConfig noMuteCfg = muteCfg;
  noMuteCfg.muteAlertsInQuietHours = false;
  CHECK(!SleepScheduler::isInQuietHours(makeUtcForLocal(0, 2, 0, 0, 330), noMuteCfg));

  bulbcfg::SleepScheduleConfig disabledCfg = muteCfg;
  disabledCfg.enabled = false;
  CHECK(!SleepScheduler::isInQuietHours(makeUtcForLocal(0, 2, 0, 0, 330), disabledCfg));
  CHECK(!sched.poll(makeUtcForLocal(0, 1, 0, 0, 330), disabledCfg));

  // 6) Once-per-day reminder trigger + formatLocalHHMM + next-day trigger
  CHECK(SleepScheduler::formatLocalHHMM(makeUtcForLocal(0, 1, 0, 0, 330), 330, hhmm, sizeof(hhmm)));
  CHECK(std::strcmp(hhmm, "01:00") == 0);
  CHECK(!sched.poll(makeUtcForLocal(0, 0, 59, 59, 330), cfg));
  CHECK(sched.poll(makeUtcForLocal(0, 1, 0, 0, 330), cfg));
  CHECK(sched.hasFiredForCurrentDay(makeUtcForLocal(0, 1, 0, 0, 330), cfg));
  CHECK(!sched.poll(makeUtcForLocal(0, 1, 0, 30, 330), cfg));
  CHECK(!sched.poll(makeUtcForLocal(0, 1, 1, 15, 330), cfg));
  CHECK(!sched.poll(makeUtcForLocal(0, 1, 2, 0, 330), cfg));
  // Next day 01:00 fires again
  CHECK(!sched.hasFiredForCurrentDay(makeUtcForLocal(1, 1, 0, 0, 330), cfg));
  CHECK(sched.poll(makeUtcForLocal(1, 1, 0, 5, 330), cfg));
  CHECK(!sched.poll(makeUtcForLocal(1, 1, 0, 45, 330), cfg));

  // 7) Midnight-wrapping reminder (23:59 -> 00:00 next calendar day must NOT double-fire)
  SleepScheduler wrapSched;
  bulbcfg::SleepScheduleConfig midnightRemCfg = cfg;
  midnightRemCfg.reminderMinOfDay = 23 * 60 + 59;
  CHECK(wrapSched.poll(makeUtcForLocal(0, 23, 59, 30, 330), midnightRemCfg));
  CHECK(wrapSched.hasFiredForCurrentDay(makeUtcForLocal(1, 0, 0, 15, 330), midnightRemCfg));
  CHECK(!wrapSched.poll(makeUtcForLocal(1, 0, 0, 15, 330), midnightRemCfg));
  CHECK(!wrapSched.poll(makeUtcForLocal(1, 0, 1, 0, 330), midnightRemCfg));
  CHECK(wrapSched.poll(makeUtcForLocal(1, 23, 59, 10, 330), midnightRemCfg));

  // 8) Negative timezone offset (-300 UTC-5)
  SleepScheduler estSched;
  bulbcfg::SleepScheduleConfig estCfg = cfg;
  estCfg.tzOffsetMins = -300;
  CHECK(SleepScheduler::formatLocalHHMM(
      makeUtcForLocal(0, 23, 45, 0, -300), -300, hhmm, sizeof(hhmm)));
  CHECK(std::strcmp(hhmm, "23:45") == 0);
  CHECK(estSched.poll(makeUtcForLocal(0, 1, 0, 0, -300), estCfg));
  CHECK(!estSched.poll(makeUtcForLocal(0, 1, 0, 30, -300), estCfg));

  // 9) Retry-safe isDue() + markTriggered() within 5-minute trigger window
  SleepScheduler retrySleep;
  CHECK(retrySleep.isDue(makeUtcForLocal(0, 1, 0, 0, 330), cfg));
  CHECK(!retrySleep.hasFiredForCurrentDay(makeUtcForLocal(0, 1, 0, 0, 330), cfg));
  CHECK(retrySleep.isDue(makeUtcForLocal(0, 1, 4, 59, 330), cfg));
  retrySleep.markTriggered(makeUtcForLocal(0, 1, 2, 0, 330), cfg);
  CHECK(retrySleep.hasFiredForCurrentDay(makeUtcForLocal(0, 1, 2, 0, 330), cfg));
  CHECK(!retrySleep.isDue(makeUtcForLocal(0, 1, 2, 30, 330), cfg));
  SleepScheduler expiredSleep;
  CHECK(!expiredSleep.isDue(makeUtcForLocal(0, 1, 5, 0, 330), cfg));

  // 10) RFC 7231 IMF-fixdate HTTP Date parser (UTC wall-clock fallback)
  int64_t parsedEpoch = 0;
  CHECK(SleepScheduler::parseHttpDateUtc("Mon, 23 Nov 2026 06:27:10 GMT", parsedEpoch));
  CHECK(SleepScheduler::formatLocalHHMM(parsedEpoch, 330, hhmm, sizeof(hhmm)));
  CHECK(std::strcmp(hhmm, "11:57") == 0);
  // Leap year Feb 29 2024 valid, non-leap Feb 29 2026 rejected
  CHECK(SleepScheduler::parseHttpDateUtc("Thu, 29 Feb 2024 12:00:00 GMT", parsedEpoch));
  CHECK(!SleepScheduler::parseHttpDateUtc("Sun, 29 Feb 2026 12:00:00 GMT", parsedEpoch));
  CHECK(!SleepScheduler::parseHttpDateUtc("Mon, 23 Nov 2026 24:00:00 GMT", parsedEpoch));
  CHECK(!SleepScheduler::parseHttpDateUtc("Mon, 23 Foo 2026 06:27:10 GMT", parsedEpoch));
  CHECK(!SleepScheduler::parseHttpDateUtc("Mon, 23 Nov 2026 06:27:10 UTC", parsedEpoch));
  CHECK(!SleepScheduler::parseHttpDateUtc("bad-date", parsedEpoch));
  CHECK(!SleepScheduler::parseHttpDateUtc(nullptr, parsedEpoch));

  // 11) Midnight Police Siren config & exact second-level scheduler (23:59:00..23:59:59 -> 00:00:00)
  const auto& sirenCfg = bulbcfg::kMidnightSiren;
  CHECK(sirenCfg.enabled);
  CHECK(sirenCfg.startMinOfDay == 23U * 60U + 59U);  // 23:59
  CHECK(sirenCfg.durationSecs == 60U);
  CHECK(sirenCfg.stepMs == 400U);
  CHECK(sirenCfg.primaryHueDeg == 0U);
  CHECK(sirenCfg.secondaryHueDeg == 240U);
  CHECK(sirenCfg.satPct == 100U);
  CHECK(sirenCfg.brightnessPct == 100U);
  CHECK(!sirenCfg.skipIfOff);

  MidnightSirenScheduler sirenSched;
  uint16_t remSecs = 0U;
  int64_t trigDay = -1LL;
  // Unsynced clock rejected
  CHECK(!sirenSched.peekDue(3600, 330, sirenCfg, remSecs, trigDay));
  // 23:58:59 -> not due
  CHECK(!sirenSched.peekDue(makeUtcForLocal(0, 23, 58, 59, 330), 330, sirenCfg, remSecs, trigDay));
  // 23:59:00 -> due with exact 60s remaining
  CHECK(sirenSched.peekDue(makeUtcForLocal(0, 23, 59, 0, 330), 330, sirenCfg, remSecs, trigDay));
  CHECK(remSecs == 60U);
  const int64_t day0Trig = trigDay;
  // 23:59:15 (uncommitted retry) -> due with exact 45s remaining (never spills past 00:00:00)
  CHECK(sirenSched.peekDue(makeUtcForLocal(0, 23, 59, 15, 330), 330, sirenCfg, remSecs, trigDay));
  CHECK(remSecs == 45U && trigDay == day0Trig);
  // 23:59:59 -> due with 1s remaining; 00:00:00 -> not due
  CHECK(sirenSched.peekDue(makeUtcForLocal(0, 23, 59, 59, 330), 330, sirenCfg, remSecs, trigDay));
  CHECK(remSecs == 1U);
  CHECK(!sirenSched.peekDue(makeUtcForLocal(1, 0, 0, 0, 330), 330, sirenCfg, remSecs, trigDay));
  // Mark triggered -> suppressed for rest of day0 23:59 window (even if dismissed early)
  sirenSched.markTriggered(day0Trig);
  CHECK(!sirenSched.peekDue(makeUtcForLocal(0, 23, 59, 20, 330), 330, sirenCfg, remSecs, trigDay));
  // Next day 23:59:00 fires again
  CHECK(sirenSched.peekDue(makeUtcForLocal(1, 23, 59, 0, 330), 330, sirenCfg, remSecs, trigDay));
  CHECK(remSecs == 60U && trigDay == day0Trig + 1LL);

  // Midnight-crossing duration (23:59 + 120s -> 00:01) maps 00:00:30 to day0Trig with 30s left
  bulbcfg::MidnightSirenConfig wrapSirenCfg = sirenCfg;
  wrapSirenCfg.durationSecs = 120U;
  MidnightSirenScheduler wrapSiren;
  CHECK(wrapSiren.peekDue(makeUtcForLocal(1, 0, 0, 30, 330), 330, wrapSirenCfg, remSecs, trigDay));
  CHECK(remSecs == 30U && trigDay == day0Trig);
  wrapSiren.markTriggered(trigDay);
  CHECK(!wrapSiren.peekDue(makeUtcForLocal(1, 0, 0, 45, 330), 330, wrapSirenCfg, remSecs, trigDay));
  CHECK(!wrapSiren.peekDue(makeUtcForLocal(1, 0, 1, 0, 330), 330, wrapSirenCfg, remSecs, trigDay));

  // Disabled config never fires
  bulbcfg::MidnightSirenConfig disSirenCfg = sirenCfg;
  disSirenCfg.enabled = false;
  CHECK(!wrapSiren.peekDue(makeUtcForLocal(2, 23, 59, 0, 330), 330, disSirenCfg, remSecs, trigDay));

  std::printf("PASS: SleepScheduler & bulb_config (%d/%d assertions passed)\n",
              g_assertions,
              g_assertions);
  return 0;
}
