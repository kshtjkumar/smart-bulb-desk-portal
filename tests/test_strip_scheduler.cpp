#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <limits>
#include <string>
#include <vector>

#include "magichome_protocol.h"
#include "magichome_strip.h"
#include "strip_scheduler.h"

namespace {

int64_t makeUtcFromIst(int year, int mon, int day, int hour, int min, int sec = 0) {
  std::tm t{};
  t.tm_year = year - 1900;
  t.tm_mon = mon - 1;
  t.tm_mday = day;
  t.tm_hour = hour;
  t.tm_min = min;
  t.tm_sec = sec;
  t.tm_isdst = 0;
  // Convert broken-down UTC fields via timegm and subtract IST (+05:30 = 19800s).
  const time_t asUtc = timegm(&t);
  return static_cast<int64_t>(asUtc) - (330LL * 60LL);
}

void testMagicHomeProtocol() {
  uint8_t pkt[9]{};
  assert(magichome::checksum(nullptr, 4) == 0);
  const uint8_t sample[3] = {0x81, 0x8A, 0x8B};
  assert(magichome::checksum(sample, 3) == 0x96);

  assert(magichome::buildStatusQuery(pkt) == 4U);
  assert(pkt[0] == 0x81 && pkt[1] == 0x8A && pkt[2] == 0x8B && pkt[3] == 0x96);

  assert(magichome::buildPowerPacket(true, pkt) == 4U);
  assert(pkt[0] == 0x71 && pkt[1] == 0x23 && pkt[2] == 0x0F && pkt[3] == 0xA3);
  assert(magichome::buildPowerPacket(false, pkt) == 4U);
  assert(pkt[0] == 0x71 && pkt[1] == 0x24 && pkt[2] == 0x0F && pkt[3] == 0xA4);

  assert(magichome::buildWiringPacket(1, pkt) == 5U);
  assert(pkt[0] == 0x62 && pkt[1] == 0x00 && pkt[2] == 0x01 && pkt[3] == 0x0F && pkt[4] == 0x72);
  assert(magichome::buildWiringPacket(2, pkt) == 5U);
  assert(pkt[0] == 0x62 && pkt[1] == 0x00 && pkt[2] == 0x02 && pkt[3] == 0x0F && pkt[4] == 0x73);
  assert(magichome::buildWiringPacket(0, pkt) == 0U);
  assert(magichome::buildWiringPacket(4, pkt) == 0U);
  assert(std::strcmp(magichome::wiringToString(1), "RGB") == 0);
  assert(std::strcmp(magichome::wiringToString(2), "GRB") == 0);
  assert(std::strcmp(magichome::wiringToString(3), "BRG") == 0);
  assert(std::strcmp(magichome::wiringToString(9), "UNKNOWN") == 0);

  // 8-byte RGB (verified on AK001-ZJ21410)
  assert(magichome::buildRgbPacket(255, 65, 0, magichome::RgbFrameKind::Bytes8, pkt) == 8U);
  assert(pkt[0] == 0x31 && pkt[1] == 255 && pkt[2] == 65 && pkt[3] == 0);
  assert(pkt[4] == 0x00 && pkt[5] == 0xF0 && pkt[6] == 0x0F);
  assert(pkt[7] == magichome::checksum(pkt, 7));

  assert(magichome::buildRgbPacket(10, 20, 30, magichome::RgbFrameKind::Bytes7, pkt) == 7U);
  assert(pkt[5] == 0x0F && pkt[6] == magichome::checksum(pkt, 6));

  assert(magichome::buildRgbPacket(10, 20, 30, magichome::RgbFrameKind::Bytes9, pkt) == 9U);
  assert(pkt[5] == 0x00 && pkt[6] == 0xF0 && pkt[7] == 0x0F && pkt[8] == magichome::checksum(pkt, 8));

  // Exact captured live frame from AK001-ZJ21410
  const uint8_t liveFrame[14] = {0x81, 0x33, 0x23, 0x61, 0x23, 0x01, 0x00,
                                 0xFF, 0x00, 0x00, 0x0A, 0x00, 0xF0, 0x55};
  magichome::StripStatus st;
  assert(magichome::parseStatusResponse(liveFrame, sizeof(liveFrame), st));
  assert(st.valid && st.modelType == 0x33 && st.powerOn);
  assert(st.mode == 0x61 && st.wiringNum == 2 && st.r == 0 && st.g == 255 && st.b == 0 &&
         st.version == 10);

  // RGB wiring frame (byte4=0x13 -> wiringNum=1)
  const uint8_t rgbWiredFrame[14] = {0x81, 0x33, 0x23, 0x61, 0x13, 0x01, 0x00,
                                     0xFF, 0x00, 0x00, 0x0A, 0x00, 0xF0, 0x45};
  assert(magichome::parseStatusResponse(rgbWiredFrame, sizeof(rgbWiredFrame), st));
  assert(st.valid && st.wiringNum == 1);
  assert(st.mode == magichome::kModeStaticColor);
  assert(!magichome::isWiringTransitionActive(st));

  // Live captured 0x51 custom pattern status frame (mode=0x60, speed=5)
  const uint8_t customPatternStatus[14] = {0x81, 0x33, 0x23, 0x60, 0x23, 0x05, 0xFF,
                                           0x02, 0x3F, 0x00, 0x0A, 0x00, 0xF0, 0x99};
  assert(magichome::parseStatusResponse(
      customPatternStatus, sizeof(customPatternStatus), st));
  assert(st.valid && st.powerOn && st.mode == magichome::kModeCustomPattern &&
         st.wiringNum == 2 && st.speed == 5 && st.r == 255 && st.g == 2 && st.b == 63);

  // 70-byte 0x51 custom multi-color pattern frame builder & bounds checks
  const uint8_t twoColors[6] = {255, 0, 90, 0, 180, 255};
  uint8_t customPkt[magichome::kCustomPatternPacketLen]{};
  assert(magichome::buildCustomPatternPacket(
             twoColors, 2U, 5U, magichome::kTransitionGradual, customPkt) ==
         magichome::kCustomPatternPacketLen);
  assert(customPkt[0] == 0x51 && customPkt[1] == 255 && customPkt[2] == 0 && customPkt[3] == 90);
  assert(customPkt[4] == 0x00 && customPkt[5] == 0 && customPkt[6] == 180 && customPkt[7] == 255);
  assert(customPkt[8] == 0x00 && customPkt[9] == 0x01 && customPkt[10] == 0x02 && customPkt[11] == 0x03);
  assert(customPkt[64] == 0x00 && customPkt[65] == 5U && customPkt[66] == 0x3A &&
         customPkt[67] == 0xFF && customPkt[68] == 0x0F);
  assert(customPkt[69] == magichome::checksum(customPkt, 69U));
  assert(magichome::buildCustomPatternPacket(nullptr, 2U, 5U, 0x3A, customPkt) == 0U);
  assert(magichome::buildCustomPatternPacket(twoColors, 0U, 5U, 0x3A, customPkt) == 0U);
  assert(magichome::buildCustomPatternPacket(twoColors, 17U, 5U, 0x3A, customPkt) == 0U);
  assert(magichome::buildCustomPatternPacket(twoColors, 2U, 0U, 0x3A, customPkt) == 0U);
  assert(magichome::buildCustomPatternPacket(twoColors, 2U, 32U, 0x3A, customPkt) == 0U);
  assert(magichome::buildCustomPatternPacket(twoColors, 2U, 5U, 0x99, customPkt) == 0U);

  // Live captured 0x62 wiring transition frame (mode=0x5E, wiringNum=2)
  const uint8_t wiringTransitionFrame[14] = {0x81, 0x33, 0x23, 0x5E, 0x23, 0x01, 0x00,
                                             0x00, 0x00, 0x00, 0x0A, 0x00, 0x0F, 0x72};
  assert(magichome::parseStatusResponse(
      wiringTransitionFrame, sizeof(wiringTransitionFrame), st));
  assert(st.valid && st.mode == magichome::kModeWiringTransition && st.wiringNum == 2);
  assert(magichome::isWiringTransitionActive(st));
  assert(!magichome::isWiringTransitionActive(magichome::StripStatus{}));

  // Corrupt checksum, wrong header, wrong length, invalid power byte
  uint8_t badCsum[14];
  std::memcpy(badCsum, liveFrame, 14);
  badCsum[13] ^= 0x01;
  assert(!magichome::parseStatusResponse(badCsum, 14, st) && !st.valid);

  uint8_t badHdr[14];
  std::memcpy(badHdr, liveFrame, 14);
  badHdr[0] = 0x82;
  badHdr[13] = magichome::checksum(badHdr, 13);
  assert(!magichome::parseStatusResponse(badHdr, 14, st));

  uint8_t badPwr[14];
  std::memcpy(badPwr, liveFrame, 14);
  badPwr[2] = 0x99;
  badPwr[13] = magichome::checksum(badPwr, 13);
  assert(!magichome::parseStatusResponse(badPwr, 14, st));
  assert(!magichome::parseStatusResponse(liveFrame, 13, st));
  assert(!magichome::parseStatusResponse(nullptr, 14, st));

  // 64-byte sliding-window 0x81 stream resynchronization (ESP2-M3)
  {
    magichome::StripStatus resynced{};
    size_t foundOffset = 999U;

    // 1. Clean 14-byte frame at offset 0
    assert(magichome::findStatusResponseInStream(
        liveFrame, sizeof(liveFrame), resynced, &foundOffset));
    assert(foundOffset == 0U && resynced.valid && resynced.powerOn &&
           resynced.wiringNum == 2U && resynced.g == 255U);

    // 2. Leading garbage + echoed 4-byte status query (0x81 0x8A 0x8B 0x96) + false 0x81 bad-checksum
    //    prefix before valid 14-byte customPatternStatus frame
    uint8_t noisyStream[40]{};
    noisyStream[0] = 0xFFU;
    noisyStream[1] = 0x00U;
    // Echoed 4-byte query starting with 0x81 at offset 2
    noisyStream[2] = 0x81U;
    noisyStream[3] = 0x8AU;
    noisyStream[4] = 0x8BU;
    noisyStream[5] = 0x96U;
    // False 0x81 header with valid power byte 0x23 at offset 6..8, but invalid 14B checksum
    noisyStream[6] = 0x81U;
    noisyStream[7] = 0x33U;
    noisyStream[8] = 0x23U;
    noisyStream[9] = 0xEEU;
    // Real 14-byte customPatternStatus starting at offset 10
    std::memcpy(noisyStream + 10U, customPatternStatus, sizeof(customPatternStatus));
    assert(magichome::findStatusResponseInStream(
        noisyStream, 10U + sizeof(customPatternStatus), resynced, &foundOffset));
    assert(foundOffset == 10U && resynced.valid && resynced.powerOn &&
           resynced.mode == magichome::kModeCustomPattern && resynced.speed == 5U);

    // 3. Exact 64-byte window boundary: 50 leading garbage bytes + 14-byte frame (bytes [50..63])
    uint8_t boundary64[65]{};
    std::memset(boundary64, 0xAA, sizeof(boundary64));
    std::memcpy(boundary64 + 50U, liveFrame, sizeof(liveFrame));
    assert(magichome::findStatusResponseInStream(boundary64, 64U, resynced, &foundOffset));
    assert(foundOffset == 50U && resynced.valid && resynced.g == 255U);

    // 4. Frame spilling past 64-byte cap (51 leading garbage bytes + 14-byte frame = 65B) rejected
    std::memset(boundary64, 0xAA, sizeof(boundary64));
    std::memcpy(boundary64 + 51U, liveFrame, sizeof(liveFrame));
    assert(!magichome::findStatusResponseInStream(boundary64, 65U, resynced) && !resynced.valid);

    // 5. Null / short / all-garbage buffers rejected cleanly
    assert(!magichome::findStatusResponseInStream(nullptr, 14U, resynced));
    assert(!magichome::findStatusResponseInStream(liveFrame, 13U, resynced));
    std::memset(boundary64, 0x81, sizeof(boundary64));
    assert(!magichome::findStatusResponseInStream(boundary64, 64U, resynced) && !resynced.valid);
  }

  // Discovery reply parser
  char ip[16];
  char mac[13];
  assert(magichome::parseDiscoveryReply(
      "192.168.4.17,02aabbccdd04,AK001-ZJ21410\r\n", ip, sizeof(ip), mac, sizeof(mac)));
  assert(std::strcmp(ip, "192.168.4.17") == 0);
  assert(std::strcmp(mac, "02AABBCCDD04") == 0);

  assert(magichome::parseDiscoveryReply("10.10.123.3,AABBCCDDEEFF", ip, sizeof(ip), mac, sizeof(mac)));
  assert(std::strcmp(ip, "10.10.123.3") == 0);
  assert(std::strcmp(mac, "AABBCCDDEEFF") == 0);

  assert(!magichome::parseDiscoveryReply("999.168.4.17,021122334404,AK001", ip, sizeof(ip), mac, sizeof(mac)));
  assert(!magichome::parseDiscoveryReply("192.168.04.17,021122334404", ip, sizeof(ip), mac, sizeof(mac)));
  assert(!magichome::parseDiscoveryReply("192.168.4.17,02112233440,AK001", ip, sizeof(ip), mac, sizeof(mac)));
  assert(!magichome::parseDiscoveryReply("192.168.4.17,02112233440Z,AK001", ip, sizeof(ip), mac, sizeof(mac)));
  assert(!magichome::parseDiscoveryReply("192.168.4.17", ip, sizeof(ip), mac, sizeof(mac)));
  assert(!magichome::parseDiscoveryReply(nullptr, ip, sizeof(ip), mac, sizeof(mac)));
}

void testDayOfWeekAndWindows() {
  // Unix epoch 1970-01-01 = Thursday (4)
  assert(StripScheduler::dayOfWeekFromLocalDay(0) == 4U);
  assert(!StripScheduler::isWeekday(3));  // Sunday

  // Known calendar dates in Nov 2026:
  // 2026-11-20 = Friday (5), 21 = Sat (6), 22 = Sun (0), 23 = Mon (1)
  uint16_t m = 0;
  int64_t dFri = 0, dSat = 0, dSun = 0, dMon = 0;
  assert(SleepScheduler::toLocalMinAndDay(makeUtcFromIst(2026, 11, 20, 12, 0), 330, m, dFri));
  assert(SleepScheduler::toLocalMinAndDay(makeUtcFromIst(2026, 11, 21, 12, 0), 330, m, dSat));
  assert(SleepScheduler::toLocalMinAndDay(makeUtcFromIst(2026, 11, 22, 12, 0), 330, m, dSun));
  assert(SleepScheduler::toLocalMinAndDay(makeUtcFromIst(2026, 11, 23, 12, 0), 330, m, dMon));

  assert(StripScheduler::dayOfWeekFromLocalDay(dFri) == 5U && StripScheduler::isWeekday(dFri));
  assert(StripScheduler::dayOfWeekFromLocalDay(dSat) == 6U && !StripScheduler::isWeekday(dSat));
  assert(StripScheduler::dayOfWeekFromLocalDay(dSun) == 0U && !StripScheduler::isWeekday(dSun));
  assert(StripScheduler::dayOfWeekFromLocalDay(dMon) == 1U && StripScheduler::isWeekday(dMon));

  // Window boundary tests
  assert(StripScheduler::isInTimeWindow(0, 0, 510));
  assert(StripScheduler::isInTimeWindow(509, 0, 510));
  assert(!StripScheduler::isInTimeWindow(510, 0, 510));
  assert(!StripScheduler::isInTimeWindow(1439, 0, 510));

  // Midnight-wrapping window 23:30 (1410) -> 08:30 (510)
  assert(!StripScheduler::isInTimeWindow(1409, 1410, 510));
  assert(StripScheduler::isInTimeWindow(1410, 1410, 510));
  assert(StripScheduler::isInTimeWindow(0, 1410, 510));
  assert(StripScheduler::isInTimeWindow(509, 1410, 510));
  assert(!StripScheduler::isInTimeWindow(510, 1410, 510));
  assert(!StripScheduler::isInTimeWindow(100, 100, 100));
}

void testNightAndMarketSchedules() {
  const auto& cfg = bulbcfg::kLedStrip;
  assert(cfg.wiring == bulbcfg::StripWiring::Grb);
  const MarketSnapshot none{};

  // Invalid clock -> Off
  const StripTarget inv = StripScheduler::evaluate(1000LL, 330, true, false, none, cfg);
  assert(inv.mode == StripMode::Off && !inv.powerOn);

  // Night window 00:00-08:30 on Sunday 2026-11-22
  const int64_t t2359Sat = makeUtcFromIst(2026, 11, 21, 23, 59);
  const int64_t t0000Sun = makeUtcFromIst(2026, 11, 22, 0, 0);
  const int64_t t0829Sun = makeUtcFromIst(2026, 11, 22, 8, 29);
  const int64_t t0830Sun = makeUtcFromIst(2026, 11, 22, 8, 30);

  assert(StripScheduler::evaluate(t2359Sat, 330, true, false, none, cfg).mode == StripMode::Off);
  // Bulb unknown -> stay Off
  assert(StripScheduler::evaluate(t0000Sun, 330, false, false, none, cfg).mode == StripMode::Off);
  // Bulb ON -> stay Off
  assert(StripScheduler::evaluate(t0000Sun, 330, true, true, none, cfg).mode == StripMode::Off);
  // Bulb OFF at 00:00 -> NightSleep Warm Amber
  const StripTarget nightOn = StripScheduler::evaluate(t0000Sun, 330, true, false, none, cfg);
  assert(nightOn.mode == StripMode::NightSleep && nightOn.powerOn);
  assert(nightOn.rgb == cfg.nightRgb);
  // Still active at 08:29, Off at 08:30
  assert(StripScheduler::evaluate(t0829Sun, 330, true, false, none, cfg).mode == StripMode::NightSleep);
  assert(StripScheduler::evaluate(t0830Sun, 330, true, false, none, cfg).mode == StripMode::Off);

  // Midnight-wrapping night config check (23:30..08:30)
  bulbcfg::LedStripConfig wrapCfg = cfg;
  wrapCfg.nightStartMinOfDay = 23U * 60U + 30U;
  assert(StripScheduler::evaluate(t2359Sat, 330, true, false, none, wrapCfg).mode ==
         StripMode::NightSleep);

  // Weekday Monday 2026-11-23 morning (09:15..10:30) & evening (19:00..20:00)
  const int64_t monMarketTs = makeUtcFromIst(2026, 11, 23, 9, 16);
  const MarketSnapshot mktUp{true, 2.301, monMarketTs};
  const MarketSnapshot mktFlat{true, 0.0, monMarketTs};
  const MarketSnapshot mktDown{true, -0.004, monMarketTs};
  const MarketSnapshot mktStaleFri{true, -1.5, makeUtcFromIst(2026, 11, 20, 15, 30)};
  const MarketSnapshot mktNan{true, std::numeric_limits<double>::quiet_NaN(), monMarketTs};

  // Before 09:15 -> Off
  assert(StripScheduler::evaluate(makeUtcFromIst(2026, 11, 23, 9, 14), 330, true, false, mktUp, cfg)
             .mode == StripMode::Off);

  // Morning Green (>= 0)
  const StripTarget tMornUp =
      StripScheduler::evaluate(makeUtcFromIst(2026, 11, 23, 9, 15), 330, true, false, mktUp, cfg);
  assert(tMornUp.mode == StripMode::MarketMorning && tMornUp.powerOn &&
         tMornUp.rgb == cfg.marketGreenRgb);

  const StripTarget tMornFlat =
      StripScheduler::evaluate(makeUtcFromIst(2026, 11, 23, 9, 45), 330, true, true, mktFlat, cfg);
  assert(tMornFlat.mode == StripMode::MarketMorning && tMornFlat.powerOn &&
         tMornFlat.rgb == cfg.marketGreenRgb);

  // Morning Red (< 0) holds through 10:29 IST (10:30 exclusive -> full 60m despite 15m Yahoo delay)
  const StripTarget tMornDown =
      StripScheduler::evaluate(makeUtcFromIst(2026, 11, 23, 10, 29), 330, true, true, mktDown, cfg);
  assert(tMornDown.mode == StripMode::MarketMorning && tMornDown.powerOn &&
         tMornDown.rgb == cfg.marketRedRgb);

  // Off at 10:30 and 18:59
  assert(StripScheduler::evaluate(makeUtcFromIst(2026, 11, 23, 10, 30), 330, true, false, mktUp, cfg)
             .mode == StripMode::Off);
  assert(StripScheduler::evaluate(makeUtcFromIst(2026, 11, 23, 18, 59), 330, true, false, mktDown, cfg)
             .mode == StripMode::Off);

  // Evening Red 19:00..19:59, Off at 20:00
  const StripTarget tEveDown =
      StripScheduler::evaluate(makeUtcFromIst(2026, 11, 23, 19, 0), 330, true, false, mktDown, cfg);
  assert(tEveDown.mode == StripMode::MarketEvening && tEveDown.powerOn &&
         tEveDown.rgb == cfg.marketRedRgb);
  assert(StripScheduler::evaluate(makeUtcFromIst(2026, 11, 23, 19, 59), 330, true, true, mktDown, cfg)
             .mode == StripMode::MarketEvening);
  assert(StripScheduler::evaluate(makeUtcFromIst(2026, 11, 23, 20, 0), 330, true, false, mktDown, cfg)
             .mode == StripMode::Off);

  // Market holiday (stale Friday quote on Monday) -> stays Off!
  assert(StripScheduler::evaluate(
             makeUtcFromIst(2026, 11, 23, 9, 30), 330, true, false, mktStaleFri, cfg)
             .mode == StripMode::Off);
  assert(StripScheduler::evaluate(
             makeUtcFromIst(2026, 11, 23, 19, 30), 330, true, false, mktStaleFri, cfg)
             .mode == StripMode::Off);

  // Invalid / NaN market -> Off
  assert(StripScheduler::evaluate(makeUtcFromIst(2026, 11, 23, 9, 30), 330, true, false, none, cfg)
             .mode == StripMode::Off);
  assert(StripScheduler::evaluate(makeUtcFromIst(2026, 11, 23, 9, 30), 330, true, false, mktNan, cfg)
             .mode == StripMode::Off);

  // Weekend -> stays Off even if market quote happens to have Sunday ts unless marketWeekdaysOnly=false
  const int64_t sunMorn = makeUtcFromIst(2026, 11, 22, 9, 30);
  const MarketSnapshot mktSun{true, 1.0, sunMorn};
  assert(StripScheduler::evaluate(sunMorn, 330, true, false, mktSun, cfg).mode == StripMode::Off);
  bulbcfg::LedStripConfig allDaysCfg = cfg;
  allDaysCfg.marketWeekdaysOnly = false;
  assert(StripScheduler::evaluate(sunMorn, 330, true, false, mktSun, allDaysCfg).mode ==
         StripMode::MarketMorning);

  // Feature toggles
  bulbcfg::LedStripConfig disabledCfg = cfg;
  disabledCfg.enabled = false;
  assert(StripScheduler::evaluate(t0000Sun, 330, true, false, mktUp, disabledCfg).mode == StripMode::Off);
  assert(StripScheduler::evaluate(monMarketTs, 330, true, false, mktUp, disabledCfg).mode ==
         StripMode::Off);

  bulbcfg::LedStripConfig noNightCfg = cfg;
  noNightCfg.nightSleepEnabled = false;
  assert(StripScheduler::evaluate(t0000Sun, 330, true, false, mktUp, noNightCfg).mode == StripMode::Off);

  bulbcfg::LedStripConfig noMktCfg = cfg;
  noMktCfg.marketEnabled = false;
  assert(StripScheduler::evaluate(monMarketTs, 330, true, false, mktUp, noMktCfg).mode ==
         StripMode::Off);

  // Non-zero marketRedThresholdPct (-0.5%): -0.4% stays Green, -0.6% becomes Red
  bulbcfg::LedStripConfig threshCfg = cfg;
  threshCfg.marketRedThresholdPct = -0.5;
  const MarketSnapshot mktMildDown{true, -0.4, monMarketTs};
  const MarketSnapshot mktSharpDown{true, -0.6, monMarketTs};
  assert(StripScheduler::evaluate(
             makeUtcFromIst(2026, 11, 23, 9, 30), 330, true, false, mktMildDown, threshCfg)
             .rgb == cfg.marketGreenRgb);
  assert(StripScheduler::evaluate(
             makeUtcFromIst(2026, 11, 23, 9, 30), 330, true, false, mktSharpDown, threshCfg)
             .rgb == cfg.marketRedRgb);

  // Negative timezone offset (-300 = UTC-5) crossing UTC midnight cleanly
  const int64_t utc0500Mon = makeUtcFromIst(2026, 11, 23, 10, 30);  // 05:00 UTC Mon = 00:00 EST Mon
  assert(StripScheduler::evaluate(utc0500Mon, -300, true, false, none, cfg).mode ==
         StripMode::NightSleep);
  const int64_t utc1415Mon = makeUtcFromIst(2026, 11, 23, 19, 45);  // 14:15 UTC Mon = 09:15 EST Mon
  const MarketSnapshot mktEstSameDay{true, 1.2, utc1415Mon};
  assert(StripScheduler::evaluate(utc1415Mon, -300, true, false, mktEstSameDay, cfg).mode ==
         StripMode::MarketMorning);

  // buildMarketSnapshot() validation & calculation checks
  MarketSnapshot built;
  double builtPrice = 0.0;
  assert(StripScheduler::buildMarketSnapshot(
      83919.714, true, 2.301, true, 82031.8, monMarketTs, built, builtPrice));
  assert(built.valid && std::fabs(builtPrice - 83919.71) < 1e-6 &&
         std::fabs(built.changePct - 2.301) < 1e-6 && built.marketTs == monMarketTs);

  // Preserves small negative change (-0.004%) without zeroing out
  assert(StripScheduler::buildMarketSnapshot(
      80000.0, true, -0.004, false, 0.0, monMarketTs, built, builtPrice));
  assert(built.changePct < 0.0 && std::fabs(built.changePct - (-0.004)) < 1e-6);

  // Fallback to prevClose when regPct omitted
  assert(StripScheduler::buildMarketSnapshot(
      99.0, false, 0.0, true, 100.0, monMarketTs, built, builtPrice));
  assert(std::fabs(built.changePct - (-1.0)) < 1e-6);

  // Invalid price, NaN, or timestamp rejected
  assert(!StripScheduler::buildMarketSnapshot(
      0.0, true, 1.0, false, 0.0, monMarketTs, built, builtPrice));
  assert(!StripScheduler::buildMarketSnapshot(
      80000.0, true, std::numeric_limits<double>::quiet_NaN(), false, 0.0, monMarketTs, built,
      builtPrice));
  assert(!StripScheduler::buildMarketSnapshot(
      80000.0, true, 1.0, false, 0.0, 1600000000LL, built, builtPrice));

  // isNearMarketWindow() checks
  assert(!StripScheduler::isNearMarketWindow(
      makeUtcFromIst(2026, 11, 23, 9, 4), 330, cfg));
  assert(StripScheduler::isNearMarketWindow(
      makeUtcFromIst(2026, 11, 23, 9, 5), 330, cfg));
  assert(StripScheduler::isNearMarketWindow(
      makeUtcFromIst(2026, 11, 23, 10, 34), 330, cfg));
  assert(!StripScheduler::isNearMarketWindow(
      makeUtcFromIst(2026, 11, 23, 10, 35), 330, cfg));
  assert(StripScheduler::isNearMarketWindow(
      makeUtcFromIst(2026, 11, 23, 18, 50), 330, cfg));
  assert(StripScheduler::isNearMarketWindow(
      makeUtcFromIst(2026, 11, 23, 20, 4), 330, cfg));
  assert(!StripScheduler::isNearMarketWindow(
      makeUtcFromIst(2026, 11, 23, 20, 5), 330, cfg));
  assert(!StripScheduler::isNearMarketWindow(sunMorn, 330, cfg));

  // Monotonic market freshness: stale cached Friday snapshot never overwrites Monday snapshot
  assert(StripScheduler::shouldAcceptMarketUpdate(none, mktStaleFri, monMarketTs));
  assert(StripScheduler::shouldAcceptMarketUpdate(mktStaleFri, mktUp, monMarketTs));
  assert(!StripScheduler::shouldAcceptMarketUpdate(mktUp, mktStaleFri, monMarketTs));
  assert(StripScheduler::shouldAcceptMarketUpdate(mktUp, mktDown, monMarketTs));  // equal ts allowed
  assert(!StripScheduler::shouldAcceptMarketUpdate(mktUp, mktNan, monMarketTs));
  assert(!StripScheduler::shouldAcceptMarketUpdate(mktUp, MarketSnapshot{true, 1.0, 1000LL}, monMarketTs));
  // Future marketTs skew guard prevents permanent poison latch (> now + 300s rejected)
  assert(StripScheduler::shouldAcceptMarketUpdate(
      mktUp, MarketSnapshot{true, 1.5, monMarketTs + 300LL}, monMarketTs));
  assert(!StripScheduler::shouldAcceptMarketUpdate(
      mktUp, MarketSnapshot{true, 1.5, monMarketTs + 301LL}, monMarketTs));
  assert(!StripScheduler::shouldAcceptMarketUpdate(
      mktUp, MarketSnapshot{true, 1.5, 4000000000LL}, monMarketTs));

  // Daily 12-stop Graded Neon Party schedule (23:30..23:45 IST daily regardless of bulb state)
  assert(cfg.partyEnabled && cfg.partyStartMinOfDay == 23U * 60U + 30U &&
         cfg.partyEndMinOfDay == 23U * 60U + 45U && cfg.partySpeedDelay == 5U &&
         cfg.partyTransition == bulbcfg::StripTransition::Gradual && cfg.partyColorCount == 12U);
  assert(std::strcmp(StripScheduler::modeToString(StripMode::Party), "party") == 0);

  const int64_t t2329Mon = makeUtcFromIst(2026, 11, 23, 23, 29);
  const int64_t t2330Mon = makeUtcFromIst(2026, 11, 23, 23, 30);
  const int64_t t2344Sun = makeUtcFromIst(2026, 11, 22, 23, 44);
  const int64_t t2345Mon = makeUtcFromIst(2026, 11, 23, 23, 45);
  assert(StripScheduler::evaluate(t2329Mon, 330, true, false, none, cfg).mode == StripMode::Off);
  const StripTarget partyTargetOn =
      StripScheduler::evaluate(t2330Mon, 330, true, true, none, cfg);
  assert(partyTargetOn.mode == StripMode::Party && partyTargetOn.powerOn &&
         partyTargetOn.isCustomPattern &&
         partyTargetOn.patternTransition == magichome::kTransitionGradual &&
         partyTargetOn.patternSpeedDelay == 5U &&
         partyTargetOn.rgb == cfg.partyColors[0]);
  const StripTarget partySundayUnknownBulb =
      StripScheduler::evaluate(t2344Sun, 330, false, false, none, cfg);
  assert(partySundayUnknownBulb.mode == StripMode::Party && partySundayUnknownBulb.powerOn &&
         partySundayUnknownBulb.isCustomPattern);
  assert(StripScheduler::evaluate(t2345Mon, 330, true, false, none, cfg).mode == StripMode::Off);
  assert(StripScheduler::evaluate(t0000Sun, 330, true, false, none, cfg).mode ==
         StripMode::NightSleep);

  bulbcfg::LedStripConfig noPartyCfg = cfg;
  noPartyCfg.partyEnabled = false;
  assert(StripScheduler::evaluate(t2330Mon, 330, true, false, none, noPartyCfg).mode ==
         StripMode::Off);
  bulbcfg::LedStripConfig fewColorPartyCfg = cfg;
  fewColorPartyCfg.partyColorCount = 1U;
  assert(StripScheduler::evaluate(t2330Mon, 330, true, false, none, fewColorPartyCfg).mode ==
         StripMode::Off);
}

void testStripScheduleSlotsAndOverridePolicy() {
  const auto& cfg = bulbcfg::kLedStrip;
  assert(std::strcmp(StripScheduler::slotToString(StripScheduleSlot::IdleOff), "idle_off") == 0);
  assert(std::strcmp(StripScheduler::slotToString(StripScheduleSlot::MarketMorning), "market_morning") == 0);
  assert(std::strcmp(StripScheduler::slotToString(StripScheduleSlot::MarketEvening), "market_evening") == 0);
  assert(std::strcmp(StripScheduler::slotToString(StripScheduleSlot::Party), "party") == 0);
  assert(std::strcmp(StripScheduler::slotToString(StripScheduleSlot::NightSleep), "night_sleep") == 0);

  // 1. Pure time-window slot mapping across weekday & weekend (independent of bulbIsOn / market quotes!)
  assert(StripScheduler::evaluateSlot(100LL, 330, cfg) == StripScheduleSlot::IdleOff);
  bulbcfg::LedStripConfig disCfg = cfg;
  disCfg.enabled = false;
  assert(StripScheduler::evaluateSlot(makeUtcFromIst(2026, 11, 23, 2, 0), 330, disCfg) ==
         StripScheduleSlot::IdleOff);

  assert(StripScheduler::evaluateSlot(makeUtcFromIst(2026, 11, 23, 2, 0), 330, cfg) ==
         StripScheduleSlot::NightSleep);
  assert(StripScheduler::evaluateSlot(makeUtcFromIst(2026, 11, 23, 8, 29), 330, cfg) ==
         StripScheduleSlot::NightSleep);
  assert(StripScheduler::evaluateSlot(makeUtcFromIst(2026, 11, 23, 8, 30), 330, cfg) ==
         StripScheduleSlot::IdleOff);
  assert(StripScheduler::evaluateSlot(makeUtcFromIst(2026, 11, 23, 9, 15), 330, cfg) ==
         StripScheduleSlot::MarketMorning);
  assert(StripScheduler::evaluateSlot(makeUtcFromIst(2026, 11, 23, 10, 30), 330, cfg) ==
         StripScheduleSlot::IdleOff);
  assert(StripScheduler::evaluateSlot(makeUtcFromIst(2026, 11, 23, 19, 0), 330, cfg) ==
         StripScheduleSlot::MarketEvening);
  assert(StripScheduler::evaluateSlot(makeUtcFromIst(2026, 11, 23, 20, 0), 330, cfg) ==
         StripScheduleSlot::IdleOff);
  assert(StripScheduler::evaluateSlot(makeUtcFromIst(2026, 11, 23, 23, 30), 330, cfg) ==
         StripScheduleSlot::Party);
  assert(StripScheduler::evaluateSlot(makeUtcFromIst(2026, 11, 23, 23, 45), 330, cfg) ==
         StripScheduleSlot::IdleOff);
  // Weekend Sunday 09:30 -> IdleOff (no weekday market window)
  assert(StripScheduler::evaluateSlot(makeUtcFromIst(2026, 11, 22, 9, 30), 330, cfg) ==
         StripScheduleSlot::IdleOff);

  // 2. 02:00 AM STRIP OFF holds through 08:29 AM NightSleep, then releases at 08:30 AM IdleOff
  //    so 09:15-10:30 AM SENSEX runs unsuppressed!
  StripOverridePolicy ovr;
  const int64_t t0200Mon = makeUtcFromIst(2026, 11, 23, 2, 0);
  const uint32_t ms0200 = 100000UL;
  ovr.armSlotAware(ms0200, /*partyOn=*/false, t0200Mon, 330, cfg);
  assert(ovr.isActive() && ovr.isSlotAware() && ovr.isSlotLatched() && !ovr.isPartyOn());
  assert(ovr.latchedSlot() == StripScheduleSlot::NightSleep);
  assert(!ovr.pollRelease(
      ms0200 + (6UL * 3600UL + 29UL * 60UL) * 1000UL,
      makeUtcFromIst(2026, 11, 23, 8, 29),
      330,
      cfg));
  assert(ovr.isActive());
  assert(ovr.pollRelease(
      ms0200 + (6UL * 3600UL + 30UL * 60UL) * 1000UL,
      makeUtcFromIst(2026, 11, 23, 8, 30),
      330,
      cfg));
  assert(!ovr.isActive());

  // 3. 15:35 STRIP OFF (IdleOff) releases automatically at 19:00 MarketEvening!
  const int64_t t1535Mon = makeUtcFromIst(2026, 11, 23, 15, 35);
  const uint32_t ms1535 = 500000UL;
  ovr.armSlotAware(ms1535, /*partyOn=*/false, t1535Mon, 330, cfg);
  assert(ovr.latchedSlot() == StripScheduleSlot::IdleOff);
  assert(!ovr.pollRelease(
      ms1535 + (3UL * 3600UL + 24UL * 60UL) * 1000UL,
      makeUtcFromIst(2026, 11, 23, 18, 59),
      330,
      cfg));
  assert(ovr.pollRelease(
      ms1535 + (3UL * 3600UL + 25UL * 60UL) * 1000UL,
      makeUtcFromIst(2026, 11, 23, 19, 0),
      330,
      cfg));
  assert(!ovr.isActive());

  // 4. Waving Wipro Bulb ON/OFF during 00:00-08:30 NightSleep NEVER kills active Strip Party
  //    (holds up to 4h Party thermal cap)!
  const int64_t t0100Mon = makeUtcFromIst(2026, 11, 23, 1, 0);
  const uint32_t ms0100 = 1000UL;
  ovr.armSlotAware(ms0100, /*partyOn=*/true, t0100Mon, 330, cfg);
  assert(ovr.isPartyOn() && ovr.latchedSlot() == StripScheduleSlot::NightSleep);
  // Even though StripScheduler::evaluate flips Off <-> NightSleep when bulbIsOn toggles at 01:30,
  // StripOverridePolicy tracks StripScheduleSlot::NightSleep and stays active!
  assert(!ovr.pollRelease(
      ms0100 + 30UL * 60UL * 1000UL, makeUtcFromIst(2026, 11, 23, 1, 30), 330, cfg));
  assert(!ovr.pollRelease(
      ms0100 + StripOverridePolicy::kPartyThermalCapMs - 1UL,
      makeUtcFromIst(2026, 11, 23, 4, 59, 59),
      330,
      cfg));
  assert(ovr.pollRelease(
      ms0100 + StripOverridePolicy::kPartyThermalCapMs,
      makeUtcFromIst(2026, 11, 23, 5, 0),
      330,
      cfg));
  assert(!ovr.isActive());

  // 5. >= 15m min-hold floor across near-boundary toggles (23:55 PARTY ON across 00:00 NightSleep)
  const int64_t t2355Sun = makeUtcFromIst(2026, 11, 22, 23, 55);
  const uint32_t ms2355 = 20000UL;
  ovr.armSlotAware(ms2355, /*partyOn=*/true, t2355Sun, 330, cfg);
  assert(ovr.latchedSlot() == StripScheduleSlot::IdleOff);
  // At 00:00 (+5m) and 00:09:59 (+14m59s), min-hold floor keeps Party ON despite NightSleep slot!
  assert(!ovr.pollRelease(
      ms2355 + 5UL * 60UL * 1000UL, makeUtcFromIst(2026, 11, 23, 0, 0), 330, cfg));
  assert(!ovr.pollRelease(
      ms2355 + StripOverridePolicy::kMinSlotHoldMs - 1UL,
      makeUtcFromIst(2026, 11, 23, 0, 9, 59),
      330,
      cfg));
  // At 00:10:00 (+15m), floor satisfied and NightSleep != IdleOff -> releases!
  assert(ovr.pollRelease(
      ms2355 + StripOverridePolicy::kMinSlotHoldMs,
      makeUtcFromIst(2026, 11, 23, 0, 10),
      330,
      cfg));

  // 6. Invalid-clock boot latch guard + 8.5h unsynced-clock fallback cap + 32-bit millis() rollover
  const uint32_t msBoot = 0xFFFF0000U;  // Near 32-bit rollover
  ovr.armSlotAware(msBoot, /*partyOn=*/false, /*utcEpochSec=*/45LL, 330, cfg);
  assert(ovr.isActive() && !ovr.isSlotLatched());
  // 20 minutes later (>=15m!) clock syncs to 02:20 AM NightSleep -> latches NightSleep WITHOUT false release!
  const uint32_t msPlus20m = static_cast<uint32_t>(msBoot + 20UL * 60UL * 1000UL);
  assert(!ovr.pollRelease(msPlus20m, makeUtcFromIst(2026, 11, 23, 2, 20), 330, cfg));
  assert(ovr.isActive() && ovr.isSlotLatched() && ovr.latchedSlot() == StripScheduleSlot::NightSleep);
  // Releases cleanly at 08:30 AM!
  const uint32_t msAt0830 = static_cast<uint32_t>(msBoot + (6UL * 3600UL + 30UL * 60UL) * 1000UL);
  assert(ovr.pollRelease(msAt0830, makeUtcFromIst(2026, 11, 23, 8, 30), 330, cfg));

  // Unsynced clock all night -> bounded by 8.5h fallback cap
  ovr.armSlotAware(1000UL, /*partyOn=*/false, 50LL, 330, cfg);
  assert(!ovr.pollRelease(1000UL + StripOverridePolicy::kUnsyncedFallbackCapMs - 1UL, 500LL, 330, cfg));
  assert(ovr.pollRelease(1000UL + StripOverridePolicy::kUnsyncedFallbackCapMs, 500LL, 330, cfg));

  // 7. Timed 300s CLI hold (`strip on|off|rgb|test`) ignores slot boundaries and expires at 300s
  ovr.armTimed(5000UL, StripOverridePolicy::kCliTimedHoldMs);
  assert(ovr.isActive() && !ovr.isSlotAware());
  assert(ovr.remainingMaxCapSec(5000UL + 120000UL) == 180UL);
  // Crossing 09:14 -> 09:16 (IdleOff -> MarketMorning) does NOT cut short the 300s CLI test hold
  assert(!ovr.pollRelease(5000UL + 120000UL, makeUtcFromIst(2026, 11, 23, 9, 16), 330, cfg));
  assert(!ovr.pollRelease(5000UL + StripOverridePolicy::kCliTimedHoldMs - 1UL,
                          makeUtcFromIst(2026, 11, 23, 9, 19), 330, cfg));
  assert(ovr.pollRelease(5000UL + StripOverridePolicy::kCliTimedHoldMs,
                         makeUtcFromIst(2026, 11, 23, 9, 19), 330, cfg));
}

struct MockUdpPacket {
  std::array<uint8_t, 4> remoteIp{};
  std::string payload;
};

struct MockMagicHomeTransport {
  uint32_t nowMs = 10000U;
  bool wifiConnected = true;
  std::array<uint8_t, 4> localIp{192, 168, 4, 11};
  std::array<uint8_t, 4> bcastIp{192, 168, 4, 255};
  std::array<uint8_t, 4> stripActualIp{192, 168, 4, 17};
  std::string stripActualMac = "021122334404";

  // Simulated hardware registers
  bool hwReachable = true;
  bool hwReplyToBroadcast = true;
  bool hwCloseSocketAfterWrite = false;
  bool hwEchoBeforeCloseAfterWrite = false;
  bool hwDropFirstPayloadAfterPowerOn = false;
  bool pendingDropPayload_ = false;
  uint8_t hwOffSettlePollsBeforeFalse = 0U;
  bool hwPowerOn = false;
  uint8_t hwMode = magichome::kModeStaticColor;
  uint8_t hwWiring = 2U;  // GRB
  uint8_t hwSpeed = 1U;
  uint8_t hwR = 26U;
  uint8_t hwG = 7U;
  uint8_t hwB = 0U;

  // Instrumented transport telemetry
  bool tcpOpen = false;
  bool tcpNoDelaySet = false;
  uint32_t tcpConnectCalls = 0U;
  uint32_t tcpSelfConnectAttempts = 0U;
  uint32_t powerOnPacketsReceived = 0U;
  uint32_t powerOffPacketsReceived = 0U;
  uint32_t partyPacketsReceived = 0U;
  uint32_t statusQueriesReceived = 0U;
  uint32_t udpSessionsOpened = 0U;
  uint32_t udpBroadcastSends = 0U;
  uint32_t udpUnicastSends = 0U;
  std::vector<uint8_t> rxQueue;
  size_t rxReadPos = 0U;
  bool udpOpen = false;
  std::vector<MockUdpPacket> udpRxQueue;
  std::function<void(uint8_t)> onTcpCommandWritten;

  void resetTelemetry() {
    tcpConnectCalls = 0U;
    tcpSelfConnectAttempts = 0U;
    powerOnPacketsReceived = 0U;
    powerOffPacketsReceived = 0U;
    partyPacketsReceived = 0U;
    statusQueriesReceived = 0U;
    udpSessionsOpened = 0U;
    udpBroadcastSends = 0U;
    udpUnicastSends = 0U;
  }

  uint32_t millis() const { return nowMs; }
  void delayMs(uint32_t ms) { nowMs += ms; }
  bool isWifiConnected() const { return wifiConnected; }

  bool getLocalIp(uint8_t outOctets[4]) const {
    std::memcpy(outOctets, localIp.data(), 4U);
    return localIp[0] != 0U;
  }

  bool getBroadcastIp(uint8_t outOctets[4]) const {
    std::memcpy(outOctets, bcastIp.data(), 4U);
    return bcastIp[0] != 0U;
  }

  bool tcpConnect(const uint8_t ip[4], uint16_t port, uint32_t timeoutMs) {
    ++tcpConnectCalls;
    if (std::memcmp(ip, localIp.data(), 4U) == 0) {
      ++tcpSelfConnectAttempts;
      return false;
    }
    if (!hwReachable || port != 5577U || std::memcmp(ip, stripActualIp.data(), 4U) != 0) {
      nowMs += timeoutMs;
      tcpOpen = false;
      return false;
    }
    tcpOpen = true;
    tcpNoDelaySet = true;
    rxQueue.clear();
    rxReadPos = 0U;
    return true;
  }

  bool tcpIsOpen() const { return tcpOpen; }

  size_t tcpWrite(const uint8_t* data, size_t len) {
    if (!tcpOpen || !data || len == 0U) {
      return 0U;
    }
    const uint8_t cmd = data[0];
    if (cmd == 0x71U && len == 4U) {
      if (data[1] == 0x23U) {
        ++powerOnPacketsReceived;
        hwPowerOn = true;
        if (hwDropFirstPayloadAfterPowerOn) {
          pendingDropPayload_ = true;
          hwDropFirstPayloadAfterPowerOn = false;
        }
      } else if (data[1] == 0x24U) {
        ++powerOffPacketsReceived;
        if (hwOffSettlePollsBeforeFalse == 0U) {
          hwPowerOn = false;
        }
      }
    } else if (cmd == 0x51U && len == magichome::kCustomPatternPacketLen) {
      ++partyPacketsReceived;
      if (pendingDropPayload_) {
        pendingDropPayload_ = false;
      } else if (hwPowerOn) {
        hwMode = magichome::kModeCustomPattern;
        hwSpeed = data[65];
        hwR = data[1];
        hwG = data[2];
        hwB = data[3];
      }
    } else if (cmd == 0x31U && len == 8U) {
      if (pendingDropPayload_) {
        pendingDropPayload_ = false;
      } else if (hwPowerOn) {
        hwMode = magichome::kModeStaticColor;
        hwR = data[1];
        hwG = data[2];
        hwB = data[3];
      }
    } else if (cmd == 0x81U && len == 4U) {
      ++statusQueriesReceived;
      if (hwOffSettlePollsBeforeFalse > 0U) {
        --hwOffSettlePollsBeforeFalse;
        if (hwOffSettlePollsBeforeFalse == 0U) {
          hwPowerOn = false;
        }
      }
      uint8_t frame[14] = {
          0x81U,
          0x33U,
          static_cast<uint8_t>(hwPowerOn ? 0x23U : 0x24U),
          hwMode,
          static_cast<uint8_t>((hwWiring << 4U) | 0x03U),
          hwSpeed,
          hwR,
          hwG,
          hwB,
          0x00U,
          0x0AU,
          0x00U,
          0xF0U,
          0x00U,
      };
      frame[13] = magichome::checksum(frame, 13U);
      rxQueue.insert(rxQueue.end(), frame, frame + sizeof(frame));
    }
    if (onTcpCommandWritten) {
      onTcpCommandWritten(cmd);
    }
    if (cmd != 0x81U && hwCloseSocketAfterWrite) {
      if (hwEchoBeforeCloseAfterWrite) {
        const uint8_t echoBytes[3] = {0x71U, 0x00U, 0xAAU};
        rxQueue.insert(rxQueue.end(), echoBytes, echoBytes + sizeof(echoBytes));
      }
      tcpOpen = false;
    }
    return len;
  }

  int tcpAvailable() const {
    return static_cast<int>(rxQueue.size() - rxReadPos);
  }

  int tcpReadByte() {
    if (rxReadPos >= rxQueue.size()) {
      return -1;
    }
    return static_cast<int>(rxQueue[rxReadPos++]);
  }

  void tcpClose() {
    tcpOpen = false;
    rxQueue.clear();
    rxReadPos = 0U;
  }

  bool udpBegin() {
    ++udpSessionsOpened;
    udpOpen = true;
    udpRxQueue.clear();
    return true;
  }

  bool udpSend(const uint8_t destIp[4], uint16_t port, const uint8_t* data, size_t len) {
    if (!udpOpen || port != 48899U || !data || len == 0U) {
      return false;
    }
    const bool isBcast =
        (std::memcmp(destIp, bcastIp.data(), 4U) == 0) ||
        (destIp[0] == 255U && destIp[1] == 255U && destIp[2] == 255U && destIp[3] == 255U);
    if (isBcast) {
      ++udpBroadcastSends;
      // Inject spoofed self-IP reply & wrong-MAC reply to verify strict filtering!
      char spoofSelf[64];
      std::snprintf(spoofSelf,
                    sizeof(spoofSelf),
                    "%u.%u.%u.%u,%s,AK001",
                    localIp[0],
                    localIp[1],
                    localIp[2],
                    localIp[3],
                    stripActualMac.c_str());
      udpRxQueue.push_back(MockUdpPacket{localIp, spoofSelf});
      udpRxQueue.push_back(
          MockUdpPacket{{192, 168, 4, 15}, "192.168.4.15,112233445566,AK001"});
      if (hwReachable && hwReplyToBroadcast) {
        char okLine[64];
        std::snprintf(okLine,
                      sizeof(okLine),
                      "%u.%u.%u.%u,%s,AK001-ZJ21410",
                      stripActualIp[0],
                      stripActualIp[1],
                      stripActualIp[2],
                      stripActualIp[3],
                      stripActualMac.c_str());
        udpRxQueue.push_back(MockUdpPacket{stripActualIp, okLine});
      }
      return true;
    }
    ++udpUnicastSends;
    if (hwReachable && std::memcmp(destIp, stripActualIp.data(), 4U) == 0) {
      char okLine[64];
      std::snprintf(okLine,
                    sizeof(okLine),
                    "%u.%u.%u.%u,%s,AK001-ZJ21410",
                    stripActualIp[0],
                    stripActualIp[1],
                    stripActualIp[2],
                    stripActualIp[3],
                    stripActualMac.c_str());
      udpRxQueue.push_back(MockUdpPacket{stripActualIp, okLine});
    }
    return true;
  }

  int udpReadPacket(uint8_t* buf, size_t maxLen, uint8_t outRemoteIp[4]) {
    if (!udpOpen || udpRxQueue.empty()) {
      return 0;
    }
    const MockUdpPacket pkt = udpRxQueue.front();
    udpRxQueue.erase(udpRxQueue.begin());
    std::memcpy(outRemoteIp, pkt.remoteIp.data(), 4U);
    const size_t n = (pkt.payload.size() < maxLen) ? pkt.payload.size() : maxLen;
    std::memcpy(buf, pkt.payload.data(), n);
    return static_cast<int>(n);
  }

  void udpStop() {
    udpOpen = false;
    udpRxQueue.clear();
  }
};

void testMagicHomeStripClientFastPathAndDiscovery() {
  static constexpr uint8_t kSamplePartyColors[6] = {255, 0, 90, 0, 220, 255};

  // 1) SetParty fast-path when strip is ALREADY ON (`ensurePowerOn = false`):
  //    1 single TCP :5577 connection, TCP_NODELAY set, 0 power-on packets, 0ms pre-light delay,
  //    same-socket 0x81 readback in ~70ms!
  {
    MagicHomeStripClientBase<MockMagicHomeTransport> client;
    client.configureCstr("192.168.4.17", "021122334404", 2U);
    auto& tr = client.transport();
    tr.hwPowerOn = true;
    const uint32_t t0 = tr.nowMs;
    assert(client.setCustomPattern(
        kSamplePartyColors, 2U, 5U, magichome::kTransitionGradual, /*ensurePowerOn=*/false));
    assert(tr.tcpConnectCalls == 1U && tr.tcpNoDelaySet);
    assert(tr.powerOnPacketsReceived == 0U);
    assert(tr.partyPacketsReceived == 1U && tr.statusQueriesReceived == 1U);
    assert((tr.nowMs - t0) < 120U);
    assert(client.wasFrameTransmitted() && !client.wasAborted());
  }

  // 2) Cold SetParty (`ensurePowerOn = true`) & external-OFF self-heal (`ensurePowerOn = false`):
  {
    MagicHomeStripClientBase<MockMagicHomeTransport> client;
    client.configureCstr("192.168.4.17", "021122334404", 2U);
    auto& tr = client.transport();
    tr.hwPowerOn = false;
    const uint32_t t0 = tr.nowMs;
    assert(client.setCustomPattern(
        kSamplePartyColors, 2U, 5U, magichome::kTransitionGradual, /*ensurePowerOn=*/true));
    assert(tr.tcpConnectCalls == 1U);
    assert(tr.powerOnPacketsReceived == 1U && tr.partyPacketsReceived == 1U &&
           tr.statusQueriesReceived == 1U);
    assert((tr.nowMs - t0) < 280U);

    // External IR remote turned strip OFF while ESP #2 thought it was ON (`ensurePowerOn = false`):
    // 70ms 0x81 check detects !powerOn and immediately self-heals on the same socket!
    tr.resetTelemetry();
    tr.hwPowerOn = false;
    tr.hwMode = magichome::kModeStaticColor;
    assert(client.setCustomPattern(
        kSamplePartyColors, 2U, 5U, magichome::kTransitionGradual, /*ensurePowerOn=*/false));
    assert(tr.powerOnPacketsReceived == 1U && tr.partyPacketsReceived == 2U);
    assert(tr.hwPowerOn && tr.hwMode == magichome::kModeCustomPattern);
  }

  // 3) Single-socket fast turnOff() + fade-out follow-up + peer-close mid-session fallback:
  {
    MagicHomeStripClientBase<MockMagicHomeTransport> client;
    client.configureCstr("192.168.4.17", "021122334404", 2U);
    auto& tr = client.transport();
    tr.hwPowerOn = true;
    const uint32_t t0 = tr.nowMs;
    assert(client.turnOff());
    assert(tr.tcpConnectCalls == 1U && tr.powerOffPacketsReceived == 1U &&
           tr.statusQueriesReceived == 1U);
    assert((tr.nowMs - t0) < 120U && !tr.hwPowerOn);

    // Controller takes 1 fade-out poll before reporting powerOn=false
    tr.resetTelemetry();
    tr.hwPowerOn = true;
    tr.hwOffSettlePollsBeforeFalse = 2U;
    assert(client.turnOff());
    assert(tr.tcpConnectCalls == 1U && tr.statusQueriesReceived == 2U && !tr.hwPowerOn);

    // Controller closes TCP socket after every non-0x81 write -> transparent fresh-socket 0x81 fallback
    tr.resetTelemetry();
    tr.hwCloseSocketAfterWrite = true;
    tr.hwPowerOn = true;
    assert(client.setCustomPattern(
        kSamplePartyColors, 2U, 5U, magichome::kTransitionGradual, /*ensurePowerOn=*/false));
    assert(tr.tcpConnectCalls == 2U && tr.statusQueriesReceived == 1U);
  }

  // 4) Gesture discovery lockout exemption, localIp self-filter, ARP-safe micro-batched UDP scan,
  //    4s unplugged anti-flood floor, and Wi-Fi reconnect cooldown reset:
  {
    MagicHomeStripClientBase<MockMagicHomeTransport> client;
    // Saved IP 192.168.4.11 now collides with ESP #2's own WiFi.localIP() after SoftAP reboot,
    // while strip moved to 192.168.4.18 and broadcast UDP is dropped!
    client.configureCstr("192.168.4.11", "021122334404", 2U);
    bool knobActive = false;
    client.setUserActivityCallback([&]() { return knobActive; });
    auto& tr = client.transport();
    tr.localIp = {192, 168, 4, 11};
    tr.stripActualIp = {192, 168, 4, 18};
    tr.hwReplyToBroadcast = false;

    // Simulate 3 failed background AutoSchedule scans when strip was unplugged -> 15m lockout!
    tr.hwReachable = false;
    for (int miss = 0; miss < 3; ++miss) {
      const uint32_t scanT0 = tr.nowMs;
      assert(!client.turnOff());
      // Worst-case offline UDP scan finishes in < 500ms (vs old 2,020ms!) and NEVER connects to self
      assert((tr.nowMs - scanT0) < 500U);
      assert(tr.tcpSelfConnectAttempts == 0U);
      tr.nowMs += 905000U;
    }
    // Re-trigger 3rd failure right now so 15m background lockout is actively armed
    tr.nowMs -= 905000U;
    tr.nowMs += 900000U;
    assert(!client.turnOff());
    assert(client.discoveryGuard().currentCooldownMs() == 900000UL);

    // Strip plugs back in at .18, AND user just turned rotary knob (knobActive = true) 6.5s later:
    // Background AutoSchedule (`gesturePriority = false`) stays suppressed during 15m cooldown.
    tr.hwReachable = true;
    knobActive = true;
    tr.nowMs += 6500U;
    tr.resetTelemetry();
    assert(!client.turnOff());
    assert(tr.udpSessionsOpened == 0U && tr.tcpConnectCalls == 0U);

    // User performs bedside palm-hold Gesture (`gesturePriority = true`) -> IMMEDIATELY skips
    // localIp (.11) in 0ms, bypasses knobActive & 15m lockout, finds .18 in Batch 2 via 1 UDP
    // socket (stopping before probing .19/.20/.2..5!), and lights Party Mode!
    client.setGesturePriority(true);
    assert(client.setCustomPattern(
        kSamplePartyColors, 2U, 5U, magichome::kTransitionGradual, /*ensurePowerOn=*/true));
    assert(tr.tcpSelfConnectAttempts == 0U);
    assert(tr.udpSessionsOpened == 1U && tr.udpBroadcastSends == 1U);
    // Batch 1 sent 6 unicasts (.10..16 skipping self .11), Batch 2 sent .17 then .18 -> stopped early (<= 9 < 14!)
    assert(tr.udpUnicastSends <= 9U);
    assert(client.ipStr() == "192.168.4.18");

    // Unplugged gesture anti-flood: if strip unplugs, Attempt 1 scans once, while Retry #1
    // (+350ms + 2x650ms TCP) and Retry #2 (+900ms + 2x650ms TCP = ~4.03s < 6s floor) skip UDP scans!
    tr.hwReachable = false;
    tr.resetTelemetry();
    tr.nowMs += 6500U;
    assert(!client.turnOff());
    assert(tr.udpSessionsOpened == 1U);
    tr.resetTelemetry();
    tr.nowMs += 350U;
    assert(!client.turnOff());
    tr.nowMs += 900U;
    assert(!client.turnOff());
    assert(tr.udpSessionsOpened == 0U);

    // Wi-Fi reconnect (`requestDiscoveryCooldownReset()`) clears lockout even for AutoSchedule!
    client.setGesturePriority(false);
    knobActive = false;
    client.requestDiscoveryCooldownReset();
    tr.hwReachable = true;
    tr.stripActualIp = {192, 168, 4, 14};
    tr.hwReplyToBroadcast = true;
    tr.resetTelemetry();
    assert(client.turnOff());
    assert(tr.udpSessionsOpened == 1U && client.ipStr() == "192.168.4.14");
  }

  // 5) Mid-settle preemption `wasFrameTransmitted()` accuracy (prevents ToggleParty polarity desync):
  {
    MagicHomeStripClientBase<MockMagicHomeTransport> client;
    client.configureCstr("192.168.4.17", "021122334404", 2U);
    bool abortNow = true;
    client.setAbortCallback([&]() { return abortNow; });
    assert(!client.setCustomPattern(
        kSamplePartyColors, 2U, 5U, magichome::kTransitionGradual, /*ensurePowerOn=*/false));
    assert(client.wasAborted() && !client.wasFrameTransmitted());

    // Now trigger preemption AFTER 0x51 bytes hit TCP :5577 (during 70ms post-write settle):
    abortNow = false;
    client.transport().hwPowerOn = true;
    client.transport().onTcpCommandWritten = [&](uint8_t cmd) {
      if (cmd == 0x51U) {
        abortNow = true;
      }
    };
    assert(!client.setCustomPattern(
        kSamplePartyColors, 2U, 5U, magichome::kTransitionGradual, /*ensurePowerOn=*/false));
    assert(client.wasAborted() && client.wasFrameTransmitted());

    // Preemption AFTER 0x71 0x23 power-ON bytes hit TCP :5577 (during 160ms power settle, BEFORE
    // 0x51 is written!) MUST ALSO set wasFrameTransmitted() = true so cached OFF state is invalidated!
    abortNow = false;
    client.transport().resetTelemetry();
    client.transport().hwPowerOn = false;
    client.transport().onTcpCommandWritten = [&](uint8_t cmd) {
      if (cmd == 0x71U) {
        abortNow = true;
      }
    };
    assert(!client.setCustomPattern(
        kSamplePartyColors, 2U, 5U, magichome::kTransitionGradual, /*ensurePowerOn=*/true));
    assert(client.transport().powerOnPacketsReceived == 1U &&
           client.transport().partyPacketsReceived == 0U);
    assert(client.wasAborted() && client.wasFrameTransmitted());
  }

  // 6) Single-socket `toggleCustomPattern()` (0x81 + Party/OFF + 0x81 on ONE TCP :5577 socket),
  //    same-socket 0x51/0x31 power-on drop self-heal, echoed-bytes + FIN reconnect, and <500ms
  //    fast gesture dead-IP DHCP recovery:
  {
    MagicHomeStripClientBase<MockMagicHomeTransport> client;
    client.configureCstr("192.168.4.17", "021122334404", 2U);
    auto& tr = client.transport();

    // 6a) Cold ToggleParty when strip is already ON in NightSleep (0x61):
    //     1 single TCP :5577 socket, 0 redundant 0x71 0x23 power-on packets!
    tr.hwPowerOn = true;
    tr.hwMode = magichome::kModeStaticColor;
    bool resolved = false;
    bool wantParty = false;
    bool cbFired = false;
    bool cbParty = false;
    assert(client.toggleCustomPattern(
        kSamplePartyColors,
        2U,
        5U,
        magichome::kTransitionGradual,
        resolved,
        wantParty,
        [&](bool p) {
          cbFired = true;
          cbParty = p;
        }));
    assert(resolved && wantParty && cbFired && cbParty);
    assert(tr.tcpConnectCalls == 1U && tr.powerOnPacketsReceived == 0U &&
           tr.partyPacketsReceived == 1U && tr.statusQueriesReceived == 2U);

    // Next cold ToggleParty when strip is already in Party Mode (0x60) -> turns OFF on ONE socket!
    tr.resetTelemetry();
    resolved = false;
    cbFired = false;
    assert(client.toggleCustomPattern(
        kSamplePartyColors,
        2U,
        5U,
        magichome::kTransitionGradual,
        resolved,
        wantParty,
        [&](bool p) {
          cbFired = true;
          cbParty = p;
        }));
    assert(resolved && !wantParty && cbFired && !cbParty && !tr.hwPowerOn);
    assert(tr.tcpConnectCalls == 1U && tr.powerOffPacketsReceived == 1U &&
           tr.statusQueriesReceived == 2U);

    // 6b) Controller ignores initial 0x51 (and 0x31) during 160ms power-on boot -> self-heals
    //     on the SAME open socket in Attempt 1 without failing into 350ms / 30s outer retry!
    tr.resetTelemetry();
    tr.hwPowerOn = false;
    tr.hwMode = magichome::kModeStaticColor;
    tr.hwDropFirstPayloadAfterPowerOn = true;
    assert(client.setCustomPattern(
        kSamplePartyColors, 2U, 5U, magichome::kTransitionGradual, /*ensurePowerOn=*/true));
    assert(tr.tcpConnectCalls == 1U && tr.powerOnPacketsReceived == 1U &&
           tr.partyPacketsReceived == 2U && tr.hwMode == magichome::kModeCustomPattern);

    tr.resetTelemetry();
    tr.hwPowerOn = false;
    tr.hwMode = magichome::kModeCustomPattern;
    tr.hwDropFirstPayloadAfterPowerOn = true;
    assert(client.setRgb(0U, 255U, 0U, /*ensurePowerOn=*/true));
    assert(tr.tcpConnectCalls == 1U && tr.hwMode == magichome::kModeStaticColor &&
           tr.hwG == 255U);

    // 6c) Peer echoes 3 non-0x81 bytes and closes TCP socket (FIN) right after 0x51 write ->
    //     queryStatusOnOpenOrFreshSocket avoids writing 0x81 to CLOSE_WAIT and reconnects cleanly!
    tr.resetTelemetry();
    tr.hwPowerOn = true;
    tr.hwCloseSocketAfterWrite = true;
    tr.hwEchoBeforeCloseAfterWrite = true;
    assert(client.setCustomPattern(
        kSamplePartyColors, 2U, 5U, magichome::kTransitionGradual, /*ensurePowerOn=*/false));
    assert(tr.tcpConnectCalls == 2U && tr.statusQueriesReceived == 1U);
    tr.hwCloseSocketAfterWrite = false;
    tr.hwEchoBeforeCloseAfterWrite = false;

    // 6d) Fast gesture DHCP dead-IP shift (.17 dead -> strip moved to .19, broadcast enabled):
    //     recovers in < 550ms (300ms fast connect + instant UDP broadcast + 0x51 + 70ms 0x81)
    //     instead of stalling 2 x 650ms + 90ms (1.39s) on dead .17 first!
    client.configureCstr("192.168.4.17", "021122334404", 2U);
    client.setGesturePriority(true);
    tr.stripActualIp = {192, 168, 4, 19};
    tr.hwReplyToBroadcast = true;
    tr.hwPowerOn = true;
    tr.resetTelemetry();
    const uint32_t shiftT0 = tr.nowMs;
    assert(client.setCustomPattern(
        kSamplePartyColors, 2U, 5U, magichome::kTransitionGradual, /*ensurePowerOn=*/false));
    assert(client.ipStr() == "192.168.4.19");
    assert((tr.nowMs - shiftT0) < 550U);
  }
}

}  // namespace

int main() {
  testMagicHomeProtocol();
  testDayOfWeekAndWindows();
  testNightAndMarketSchedules();
  testStripScheduleSlotsAndOverridePolicy();
  testMagicHomeStripClientFastPathAndDiscovery();
  std::printf("PASS: test_strip_scheduler all assertions passed.\n");
  return 0;
}
