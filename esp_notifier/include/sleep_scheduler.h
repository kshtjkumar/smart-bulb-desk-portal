#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>

#include "bulb_config.h"

class SleepScheduler {
 public:
  static constexpr int64_t kMinValidEpochSec = 1700000000LL;
  static constexpr int64_t kMaxValidEpochSec = 4102444800LL;  // 2100-01-01T00:00:00Z
  static constexpr uint16_t kDailyTriggerWindowMins = 5U;

  static bool isClockValid(int64_t utcEpochSec) {
    return utcEpochSec >= kMinValidEpochSec && utcEpochSec <= kMaxValidEpochSec;
  }

  static bool toLocalMinAndDay(int64_t utcEpochSec,
                               int16_t tzOffsetMins,
                               uint16_t& outMinOfDay,
                               int64_t& outLocalDay) {
    if (!isClockValid(utcEpochSec)) {
      return false;
    }
    const int64_t localSec = utcEpochSec + static_cast<int64_t>(tzOffsetMins) * 60LL;
    int64_t day = localSec / 86400LL;
    int64_t secOfDay = localSec % 86400LL;
    if (secOfDay < 0) {
      secOfDay += 86400LL;
      --day;
    }
    outMinOfDay = static_cast<uint16_t>(secOfDay / 60LL);
    outLocalDay = day;
    return true;
  }

  static bool isInQuietHours(int64_t utcEpochSec, const bulbcfg::SleepScheduleConfig& cfg) {
    if (!cfg.enabled || !cfg.muteAlertsInQuietHours) {
      return false;
    }
    uint16_t minOfDay = 0;
    int64_t localDay = 0;
    if (!toLocalMinAndDay(utcEpochSec, cfg.tzOffsetMins, minOfDay, localDay)) {
      return false;
    }
    const uint16_t startMin = cfg.quietStartMinOfDay;
    const uint16_t endMin = cfg.quietEndMinOfDay;
    if (startMin == endMin) {
      return false;
    }
    if (startMin < endMin) {
      return minOfDay >= startMin && minOfDay < endMin;
    }
    return minOfDay >= startMin || minOfDay < endMin;
  }

  static bool formatLocalHHMM(int64_t utcEpochSec,
                              int16_t tzOffsetMins,
                              char* buf,
                              size_t bufLen) {
    if (!buf || bufLen < 6) {
      return false;
    }
    uint16_t minOfDay = 0;
    int64_t localDay = 0;
    if (!toLocalMinAndDay(utcEpochSec, tzOffsetMins, minOfDay, localDay)) {
      std::snprintf(buf, bufLen, "--:--");
      return false;
    }
    const unsigned hh = static_cast<unsigned>(minOfDay / 60U);
    const unsigned mm = static_cast<unsigned>(minOfDay % 60U);
    std::snprintf(buf, bufLen, "%02u:%02u", hh, mm);
    return true;
  }

  static int64_t computeScheduleDay(int64_t utcEpochSec,
                                      int16_t tzOffsetMins,
                                      uint16_t targetMinOfDay) {
    const int64_t localSec = utcEpochSec + static_cast<int64_t>(tzOffsetMins) * 60LL;
    const int64_t shifted = localSec - static_cast<int64_t>(targetMinOfDay) * 60LL;
    int64_t scheduleDay = shifted / 86400LL;
    if (shifted < 0 && (shifted % 86400LL) != 0) {
      --scheduleDay;
    }
    return scheduleDay;
  }

  static bool isDailyTriggerDue(int64_t utcEpochSec,
                                int16_t tzOffsetMins,
                                uint16_t targetMinOfDay,
                                int64_t lastTriggeredDay,
                                int64_t& outScheduleDay) {
    outScheduleDay = -1LL;
    uint16_t minOfDay = 0;
    int64_t localDay = 0;
    if (!toLocalMinAndDay(utcEpochSec, tzOffsetMins, minOfDay, localDay)) {
      return false;
    }
    const uint16_t deltaMins =
        static_cast<uint16_t>((minOfDay + 1440U - targetMinOfDay) % 1440U);
    if (deltaMins >= kDailyTriggerWindowMins) {
      return false;
    }
    const int64_t scheduleDay = computeScheduleDay(utcEpochSec, tzOffsetMins, targetMinOfDay);
    if (scheduleDay == lastTriggeredDay) {
      return false;
    }
    outScheduleDay = scheduleDay;
    return true;
  }

  static bool matchDailyTrigger(int64_t utcEpochSec,
                                int16_t tzOffsetMins,
                                uint16_t targetMinOfDay,
                                int64_t& lastTriggeredDay) {
    int64_t scheduleDay = -1LL;
    if (!isDailyTriggerDue(
            utcEpochSec, tzOffsetMins, targetMinOfDay, lastTriggeredDay, scheduleDay)) {
      return false;
    }
    lastTriggeredDay = scheduleDay;
    return true;
  }

  static bool hasTriggeredForCurrentDay(int64_t utcEpochSec,
                                        int16_t tzOffsetMins,
                                        uint16_t targetMinOfDay,
                                        int64_t lastTriggeredDay) {
    if (!isClockValid(utcEpochSec) || lastTriggeredDay < 0) {
      return false;
    }
    return computeScheduleDay(utcEpochSec, tzOffsetMins, targetMinOfDay) == lastTriggeredDay;
  }

  // Parses RFC 7231 IMF-fixdate ("Mon, 23 Nov 2026 06:27:10 GMT") into UTC epoch seconds.
  static bool parseHttpDateUtc(const char* dateStr, int64_t& outEpochSec) {
    outEpochSec = 0;
    if (!dateStr) {
      return false;
    }
    const size_t len = std::strlen(dateStr);
    if (len != 29U) {
      return false;
    }
    if (dateStr[3] != ',' || dateStr[4] != ' ' || dateStr[7] != ' ' ||
        dateStr[11] != ' ' || dateStr[16] != ' ' || dateStr[19] != ':' ||
        dateStr[22] != ':' || std::strcmp(dateStr + 25, " GMT") != 0) {
      return false;
    }
    auto parseDigits = [&](size_t start, size_t count, int& outVal) -> bool {
      int acc = 0;
      for (size_t i = 0; i < count; ++i) {
        const char c = dateStr[start + i];
        if (c < '0' || c > '9') {
          return false;
        }
        acc = acc * 10 + (c - '0');
      }
      outVal = acc;
      return true;
    };
    int day = 0;
    int year = 0;
    int hh = 0;
    int mm = 0;
    int ss = 0;
    if (!parseDigits(5U, 2U, day) || !parseDigits(12U, 4U, year) ||
        !parseDigits(17U, 2U, hh) || !parseDigits(20U, 2U, mm) ||
        !parseDigits(23U, 2U, ss)) {
      return false;
    }
    static constexpr const char* kMonths[12] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
    };
    int month = 0;
    for (int i = 0; i < 12; ++i) {
      if (std::memcmp(dateStr + 8, kMonths[i], 3U) == 0) {
        month = i + 1;
        break;
      }
    }
    if (month == 0 || year < 2023 || year > 2099 || hh < 0 || hh > 23 ||
        mm < 0 || mm > 59 || ss < 0 || ss > 59) {
      return false;
    }
    static constexpr int kDaysInMonth[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool isLeap = (year % 4 == 0) && ((year % 100 != 0) || (year % 400 == 0));
    const int maxDay = kDaysInMonth[month - 1] + ((month == 2 && isLeap) ? 1 : 0);
    if (day < 1 || day > maxDay) {
      return false;
    }
    // Howard Hinnant days_from_civil (exact proleptic Gregorian -> Unix days)
    int64_t y = static_cast<int64_t>(year) - ((month <= 2) ? 1LL : 0LL);
    const unsigned m = static_cast<unsigned>(month);
    const unsigned d = static_cast<unsigned>(day);
    const int64_t era = (y >= 0 ? y : y - 399LL) / 400LL;
    const unsigned yoe = static_cast<unsigned>(y - era * 400LL);
    const unsigned doy = (153U * (m + (m > 2U ? -3U : 9U)) + 2U) / 5U + d - 1U;
    const unsigned doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;
    const int64_t unixDays = era * 146097LL + static_cast<int64_t>(doe) - 719468LL;
    const int64_t epoch =
        unixDays * 86400LL + static_cast<int64_t>(hh) * 3600LL +
        static_cast<int64_t>(mm) * 60LL + static_cast<int64_t>(ss);
    if (!isClockValid(epoch)) {
      return false;
    }
    outEpochSec = epoch;
    return true;
  }

  bool isDue(int64_t utcEpochSec, const bulbcfg::SleepScheduleConfig& cfg) const {
    if (!cfg.enabled) {
      return false;
    }
    int64_t unusedDay = -1LL;
    return isDailyTriggerDue(
        utcEpochSec, cfg.tzOffsetMins, cfg.reminderMinOfDay, lastTriggeredDay_, unusedDay);
  }

  void markTriggered(int64_t utcEpochSec, const bulbcfg::SleepScheduleConfig& cfg) {
    if (!cfg.enabled || !isClockValid(utcEpochSec)) {
      return;
    }
    lastTriggeredDay_ = computeScheduleDay(utcEpochSec, cfg.tzOffsetMins, cfg.reminderMinOfDay);
  }

  bool poll(int64_t utcEpochSec, const bulbcfg::SleepScheduleConfig& cfg) {
    if (!isDue(utcEpochSec, cfg)) {
      return false;
    }
    markTriggered(utcEpochSec, cfg);
    return true;
  }

  int64_t lastTriggeredDay() const { return lastTriggeredDay_; }

  bool hasFiredForCurrentDay(int64_t utcEpochSec, const bulbcfg::SleepScheduleConfig& cfg) const {
    return hasTriggeredForCurrentDay(
        utcEpochSec, cfg.tzOffsetMins, cfg.reminderMinOfDay, lastTriggeredDay_);
  }

 private:
  int64_t lastTriggeredDay_ = -1LL;
};

/**
 * Exact second-level daily trigger for the Midnight Police Siren window
 * (default 23:59:00..23:59:59 IST -> stops cleanly at 00:00:00).
 * Supports arbitrary durationSecs (including midnight-wrapping windows) and
 * returns the exact remaining seconds so late triggers never spill past end time.
 */
class MidnightSirenScheduler {
 public:
  bool peekDue(int64_t utcEpochSec,
               int16_t tzOffsetMins,
               const bulbcfg::MidnightSirenConfig& cfg,
               uint16_t& outRemainingSecs,
               int64_t& outTriggerDay) const {
    outRemainingSecs = 0U;
    outTriggerDay = -1LL;
    if (!cfg.enabled || cfg.durationSecs == 0U || !SleepScheduler::isClockValid(utcEpochSec)) {
      return false;
    }
    const int64_t localSec = utcEpochSec + static_cast<int64_t>(tzOffsetMins) * 60LL;
    int64_t localDay = localSec / 86400LL;
    int64_t secOfDay = localSec % 86400LL;
    if (secOfDay < 0LL) {
      secOfDay += 86400LL;
      --localDay;
    }
    const int64_t startSec = static_cast<int64_t>(cfg.startMinOfDay) * 60LL;
    const int64_t durSec = static_cast<int64_t>(cfg.durationSecs);

    int64_t triggerDay = -1LL;
    int64_t remSec = 0LL;
    if (secOfDay >= startSec && secOfDay < startSec + durSec) {
      triggerDay = localDay;
      remSec = (startSec + durSec) - secOfDay;
    } else if (startSec + durSec > 86400LL && secOfDay < (startSec + durSec - 86400LL)) {
      triggerDay = localDay - 1LL;
      remSec = (startSec + durSec - 86400LL) - secOfDay;
    } else {
      return false;
    }

    if (remSec <= 0LL || triggerDay == lastTriggeredDay_) {
      return false;
    }
    outRemainingSecs = static_cast<uint16_t>(remSec);
    outTriggerDay = triggerDay;
    return true;
  }

  void markTriggered(int64_t triggerDay) {
    if (triggerDay >= 0LL) {
      lastTriggeredDay_ = triggerDay;
    }
  }

  int64_t lastTriggeredDay() const { return lastTriggeredDay_; }

 private:
  int64_t lastTriggeredDay_ = -1LL;
};
