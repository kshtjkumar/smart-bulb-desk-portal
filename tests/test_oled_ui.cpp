#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>

#include "oled_ssd1306.h"
#include "oled_ui.h"

namespace {

int g_passed = 0;

void check(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    std::exit(1);
  }
  ++g_passed;
}

void testCanvasPrimitivesAndBounds() {
  oledui::Canvas128x64 cv;
  check(cv.size() == 1024U, "canvas buffer is 1024 bytes");
  check(cv.litPixelCount() == 0U, "fresh canvas is blank");

  // Out-of-bounds writes must safely no-op
  cv.setPixel(-1, 0, true);
  cv.setPixel(128, 0, true);
  cv.setPixel(0, -1, true);
  cv.setPixel(0, 64, true);
  check(cv.litPixelCount() == 0U, "out-of-bounds setPixel ignored");
  check(!cv.getPixel(-5, 10) && !cv.getPixel(130, 10), "out-of-bounds getPixel returns false");

  // Single pixel toggle
  cv.setPixel(10, 15, true);
  check(cv.getPixel(10, 15), "pixel (10,15) set");
  check(cv.litPixelCount() == 1U, "exactly 1 lit pixel");
  cv.setPixel(10, 15, false);
  check(!cv.getPixel(10, 15) && cv.litPixelCount() == 0U, "pixel cleared");

  // Rect & line drawing
  cv.drawRect(4, 4, 10, 6, true);
  check(cv.getPixel(4, 4) && cv.getPixel(13, 9), "rect corners lit");
  check(!cv.getPixel(6, 6), "rect interior empty");
  cv.fillRect(6, 6, 4, 2, true);
  check(cv.getPixel(6, 6) && cv.getPixel(9, 7), "fillRect interior lit");

  // Text measurement & null-safety
  check(oledui::Canvas128x64::measureTextWidth(nullptr, 1) == 0, "null text width 0");
  check(oledui::Canvas128x64::measureTextWidth("", 2) == 0, "empty text width 0");
  check(oledui::Canvas128x64::measureTextWidth("AB", 1) == 11, "2 chars at scale 1 = 11px");
  check(oledui::Canvas128x64::measureTextWidth("AB", 2) == 22, "2 chars at scale 2 = 22px");
  cv.clear();
  check(cv.drawText(5, 5, nullptr, 1) == 5, "drawText null returns x");
  cv.drawText(5, 5, "HI!", 1);
  check(cv.litPixelCount() > 15U, "drawText renders glyph pixels");
}

void testHueNames() {
  check(std::strcmp(oledui::hueToColorName(0), "RED") == 0, "0 deg RED");
  check(std::strcmp(oledui::hueToColorName(355), "RED") == 0, "355 deg RED");
  check(std::strcmp(oledui::hueToColorName(-10), "RED") == 0, "negative hue wraps RED");
  check(std::strcmp(oledui::hueToColorName(30), "ORANGE") == 0, "30 deg ORANGE");
  check(std::strcmp(oledui::hueToColorName(55), "GOLD") == 0, "55 deg GOLD");
  check(std::strcmp(oledui::hueToColorName(120), "GREEN") == 0, "120 deg GREEN");
  check(std::strcmp(oledui::hueToColorName(180), "CYAN") == 0, "180 deg CYAN");
  check(std::strcmp(oledui::hueToColorName(220), "BLUE") == 0, "220 deg BLUE");
  check(std::strcmp(oledui::hueToColorName(275), "VIOLET") == 0, "275 deg VIOLET");
  check(std::strcmp(oledui::hueToColorName(320), "MAGENTA") == 0, "320 deg MAGENTA");
}

void testRenderModesAndGuards() {
  oledui::Canvas128x64 cv1;
  oledui::Canvas128x64 cv2;

  // 1. Live HUE mode with valid SENSEX
  oledui::OledSnapshot st{};
  std::snprintf(st.localTime, sizeof(st.localTime), "21:45");
  st.wifiConnected = true;
  st.bulbConfigured = true;
  st.bulbConnected = true;
  st.bulbOn = true;
  st.portalMode = PortalMode::COLOR_MODE;
  st.hueDeg = 200;
  st.brightnessPct = 80;
  st.marketValid = true;
  st.marketChangePct = 1.25;
  oledui::renderStatusScreen(cv1, st);
  check(cv1.litPixelCount() > 300U, "live hue screen draws header + hero + bar + footer");
  // Art Deco header divider at y = 10 & y = 12
  check(cv1.getPixel(0, 10) && cv1.getPixel(127, 10), "top Art Deco line full width");
  check(!cv1.getPixel(5, 12) && cv1.getPixel(64, 12), "inner Art Deco accent line centered");

  // 2. Brightness mode produces a distinct screen
  st.portalMode = PortalMode::BRIGHTNESS_MODE;
  st.brightnessPct = 100;
  oledui::renderStatusScreen(cv2, st);
  check(std::memcmp(cv1.data(), cv2.data(), cv1.size()) != 0,
        "brightness mode differs from hue mode");
  // At 100%, chamfered progress bar interior should be filled right up to x=121
  check(cv2.getPixel(6, 42) && cv2.getPixel(121, 42), "100% progress bar fully filled");

  // 3. Tube White (temp=100%) vs Warm Light (temp=0%) in STATUS_VIEW + NaN market guard
  st.portalMode = PortalMode::STATUS_VIEW;
  st.warmWhite = true;
  st.tempPct = 100;
  st.brightnessPct = 70;
  st.marketChangePct = std::numeric_limits<double>::quiet_NaN();
  oledui::renderStatusScreen(cv1, st);
  check(cv1.litPixelCount() > 250U, "tube white renders cleanly even with NaN market");
  st.tempPct = 0;
  oledui::renderStatusScreen(cv2, st);
  check(std::memcmp(cv1.data(), cv2.data(), cv1.size()) != 0,
        "tube white (temp=100) differs visually from warm light (temp=0)");

  // 4. Bulb OFF standby screen in STATUS_VIEW vs COLOR_MODE editor while bulb OFF
  st.bulbOn = false;
  st.warmWhite = false;
  st.marketValid = false;
  st.portalMode = PortalMode::STATUS_VIEW;
  std::snprintf(st.stripMode, sizeof(st.stripMode), "NIGHT");
  oledui::renderStatusScreen(cv1, st);
  check(cv1.litPixelCount() > 200U, "bulb OFF standby screen renders cleanly");
  st.portalMode = PortalMode::COLOR_MODE;
  oledui::renderStatusScreen(cv2, st);
  check(std::memcmp(cv1.data(), cv2.data(), cv1.size()) != 0,
        "pressing into COLOR_MODE while bulb OFF opens HUE editor immediately");
  st.portalMode = PortalMode::STATUS_VIEW;

  // 5. Bedside wave toast overrides bulb OFF screen
  st.bedsideToastActive = true;
  st.bedsideTargetOn = true;
  oledui::renderStatusScreen(cv2, st);
  check(std::memcmp(cv1.data(), cv2.data(), cv1.size()) != 0,
        "bedside toast overrides bulb OFF screen");

  // 6. Active alert has highest priority (overrides bedside toast)
  st.alertActive = true;
  std::snprintf(st.alertName, sizeof(st.alertName), "POLICE!");
  oledui::renderStatusScreen(cv1, st);
  check(std::memcmp(cv1.data(), cv2.data(), cv1.size()) != 0,
        "alert banner overrides bedside toast");
  // Alert box border at (2, 16)
  check(cv1.getPixel(2, 16) && cv1.getPixel(125, 45), "alert border box drawn");

  // 7. Empty strings fallback safely
  oledui::OledSnapshot empty{};
  empty.localTime[0] = '\0';
  empty.alertActive = true;
  empty.alertName[0] = '\0';
  empty.stripMode[0] = '\0';
  oledui::renderStatusScreen(cv2, empty);
  check(cv2.litPixelCount() > 150U, "empty string fallbacks render safely");

  // 8. Link labels (NO WIFI / NO CFG / RETRY / LIVE) all produce distinct headers
  oledui::OledSnapshot linkSt{};
  linkSt.bulbOn = false;
  linkSt.wifiConnected = false;
  oledui::renderStatusScreen(cv1, linkSt);  // NO WIFI
  linkSt.wifiConnected = true;
  linkSt.bulbConfigured = false;
  oledui::renderStatusScreen(cv2, linkSt);  // NO CFG
  check(std::memcmp(cv1.data(), cv2.data(), cv1.size()) != 0, "NO WIFI differs from NO CFG");
  linkSt.bulbConfigured = true;
  linkSt.bulbConnected = false;
  oledui::renderStatusScreen(cv1, linkSt);  // RETRY
  check(std::memcmp(cv1.data(), cv2.data(), cv1.size()) != 0, "NO CFG differs from RETRY");
  linkSt.bulbConnected = true;
  oledui::renderStatusScreen(cv2, linkSt);  // LIVE
  check(std::memcmp(cv1.data(), cv2.data(), cv1.size()) != 0, "RETRY differs from LIVE");

  // 9. Negative hueDeg & out-of-range brightnessPct clamp safely
  oledui::OledSnapshot clampSt{};
  clampSt.bulbOn = true;
  clampSt.portalMode = PortalMode::COLOR_MODE;
  clampSt.hueDeg = -30;
  clampSt.brightnessPct = 250;
  oledui::renderStatusScreen(cv1, clampSt);
  check(cv1.litPixelCount() > 250U, "negative hueDeg renders cleanly");
  clampSt.portalMode = PortalMode::BRIGHTNESS_MODE;
  clampSt.brightnessPct = -20;
  oledui::renderStatusScreen(cv2, clampSt);
  check(cv2.litPixelCount() > 250U, "negative brightnessPct clamps safely");

  // 10. Footer non-overlap on long stripMode ("market_morning" / "night_sleep") + "WARM WHITE"
  char tagBuf[8];
  oledui::formatCompactStripTag("night_sleep", tagBuf, sizeof(tagBuf));
  check(std::strcmp(tagBuf, "NIGHT") == 0, "night_sleep compacts to NIGHT");
  oledui::formatCompactStripTag("market_morning", tagBuf, sizeof(tagBuf));
  check(std::strcmp(tagBuf, "MKT") == 0, "market_morning compacts to MKT");
  oledui::formatCompactStripTag("party", tagBuf, sizeof(tagBuf));
  check(std::strcmp(tagBuf, "PARTY") == 0, "party compacts to PARTY");

  oledui::OledSnapshot footSt{};
  footSt.bulbOn = true;
  footSt.warmWhite = true;  // Longest left footer: "WARM WHITE" (x=2..60)
  footSt.brightnessPct = 70;
  footSt.marketValid = false;
  std::snprintf(footSt.stripMode, sizeof(footSt.stripMode), "night_sleep");  // "LED NIGHT" (x=73..125)
  oledui::renderStatusScreen(cv1, footSt);
  // Gap columns x=62..71 across footer rows y=54..60 MUST remain completely blank!
  bool gapBlank = true;
  for (int x = 62; x <= 71; ++x) {
    for (int y = 54; y <= 60; ++y) {
      if (cv1.getPixel(x, y)) {
        gapBlank = false;
      }
    }
  }
  check(gapBlank, "WARM WHITE + LED NIGHT footer has clean >=10px separation");

  // 11. Bedside Strip Hover Toast ("LED STRIP" / "PARTY ON" vs "STRIP OFF" / "1S PALM HOVER")
  oledui::OledSnapshot stripToastOn{};
  stripToastOn.wifiConnected = true;
  stripToastOn.bulbConfigured = true;
  stripToastOn.bulbConnected = true;
  stripToastOn.bulbOn = false;
  stripToastOn.stripToastActive = true;
  stripToastOn.stripToastPartyOn = true;
  oledui::renderStatusScreen(cv1, stripToastOn);
  check(cv1.litPixelCount() > 220U, "strip PARTY ON toast renders header + 3 centered lines");

  oledui::OledSnapshot stripToastOff = stripToastOn;
  stripToastOff.stripToastPartyOn = false;
  oledui::renderStatusScreen(cv2, stripToastOff);
  check(std::memcmp(cv1.data(), cv2.data(), cv1.size()) != 0,
        "strip PARTY ON toast differs visually from STRIP OFF toast");

  // Vertical spacing bands (y=13..17, y=32..37, y=52..55) must stay completely unlit (no line clash)
  bool rowsClean = true;
  for (int x = 0; x < oledui::kWidth; ++x) {
    for (int y : {14, 16, 33, 36, 53, 55}) {
      if (cv1.getPixel(x, y) || cv2.getPixel(x, y)) {
        rowsClean = false;
      }
    }
  }
  check(rowsClean, "strip toast text rows have clean vertical separation with zero overlap");

  // Active alert overrides strip toast
  stripToastOn.alertActive = true;
  std::snprintf(stripToastOn.alertName, sizeof(stripToastOn.alertName), "CALENDAR");
  oledui::renderStatusScreen(cv2, stripToastOn);
  check(std::memcmp(cv1.data(), cv2.data(), cv1.size()) != 0,
        "active alert banner overrides strip hover toast");

  // 12. STATUS_VIEW "STRIP PARTY" (Bulb OFF) & "LED PARTY" (Bulb ON) take priority over cached 24/7 SENSEX!
  {
    oledui::Canvas128x64 cvPartyWithMkt;
    oledui::Canvas128x64 cvPartyNoMkt;
    oledui::Canvas128x64 cvNightWithMkt;

    // 12a. Bulb OFF Standby Screen: stripMode="party" overrides marketValid=true ("STRIP PARTY")
    oledui::OledSnapshot offPartyMkt{};
    offPartyMkt.wifiConnected = true;
    offPartyMkt.bulbConfigured = true;
    offPartyMkt.bulbConnected = true;
    offPartyMkt.bulbOn = false;
    offPartyMkt.portalMode = PortalMode::STATUS_VIEW;
    offPartyMkt.marketValid = true;
    offPartyMkt.marketChangePct = 1.4;
    std::snprintf(offPartyMkt.stripMode, sizeof(offPartyMkt.stripMode), "party");
    oledui::renderStatusScreen(cvPartyWithMkt, offPartyMkt);

    oledui::OledSnapshot offPartyOnly = offPartyMkt;
    offPartyOnly.marketValid = false;
    oledui::renderStatusScreen(cvPartyNoMkt, offPartyOnly);
    check(std::memcmp(cvPartyWithMkt.data(), cvPartyNoMkt.data(), cvPartyWithMkt.size()) == 0,
          "Bulb OFF STATUS_VIEW renders STRIP PARTY even when cached SENSEX marketValid is true");

    oledui::OledSnapshot offNightMkt = offPartyMkt;
    std::snprintf(offNightMkt.stripMode, sizeof(offNightMkt.stripMode), "night_sleep");
    oledui::renderStatusScreen(cvNightWithMkt, offNightMkt);
    check(std::memcmp(cvPartyWithMkt.data(), cvNightWithMkt.data(), cvPartyWithMkt.size()) != 0,
          "Bulb OFF non-party stripMode still renders cached SENSEX");

    // 12b. Live STATUS_VIEW Screen: stripMode="party" overrides marketValid=true ("LED PARTY")
    //      with zero footer overlap against longest left footer ("TUBE WHITE" / "WARM LIGHT")
    oledui::OledSnapshot onPartyMkt = offPartyMkt;
    onPartyMkt.bulbOn = true;
    onPartyMkt.warmWhite = true;
    onPartyMkt.tempPct = 100;  // "TUBE WHITE" (10 chars, x=2..60)
    onPartyMkt.brightnessPct = 70;
    oledui::renderStatusScreen(cvPartyWithMkt, onPartyMkt);

    oledui::OledSnapshot onPartyOnly = onPartyMkt;
    onPartyOnly.marketValid = false;
    oledui::renderStatusScreen(cvPartyNoMkt, onPartyOnly);
    check(std::memcmp(cvPartyWithMkt.data(), cvPartyNoMkt.data(), cvPartyWithMkt.size()) == 0,
          "Live STATUS_VIEW right footer renders LED PARTY over cached SNX when stripMode is party");

    oledui::OledSnapshot onNightMkt = onPartyMkt;
    std::snprintf(onNightMkt.stripMode, sizeof(onNightMkt.stripMode), "night_sleep");
    oledui::renderStatusScreen(cvNightWithMkt, onNightMkt);
    check(std::memcmp(cvPartyWithMkt.data(), cvNightWithMkt.data(), cvPartyWithMkt.size()) != 0,
          "Live STATUS_VIEW non-party stripMode still renders cached SNX");

    bool partyGapBlank = true;
    for (int x = 62; x <= 71; ++x) {
      for (int y = 54; y <= 60; ++y) {
        if (cvPartyWithMkt.getPixel(x, y)) {
          partyGapBlank = false;
        }
      }
    }
    check(partyGapBlank, "TUBE WHITE + LED PARTY footer has clean >=10px separation");
  }

  // 13. COLOR_MODE while bulb is in White/Warm mode displays truthful WHITE / WARM + TURN:COLOR
  //     (instead of false HUE 0 >RED) with >=10px footer separation, then HUE once rotated!
  {
    oledui::Canvas128x64 cvWhiteColorMode;
    oledui::Canvas128x64 cvWarmColorMode;
    oledui::Canvas128x64 cvHue0ColorMode;

    oledui::OledSnapshot stWhite{};
    stWhite.wifiConnected = true;
    stWhite.bulbConfigured = true;
    stWhite.bulbConnected = true;
    stWhite.bulbOn = true;
    stWhite.portalMode = PortalMode::COLOR_MODE;
    stWhite.warmWhite = true;
    stWhite.tempPct = 100;
    stWhite.brightnessPct = 70;
    stWhite.hueDeg = 0;
    oledui::renderStatusScreen(cvWhiteColorMode, stWhite);

    oledui::OledSnapshot stWarm = stWhite;
    stWarm.tempPct = 0;
    oledui::renderStatusScreen(cvWarmColorMode, stWarm);

    oledui::OledSnapshot stHue0 = stWhite;
    stHue0.warmWhite = false;
    oledui::renderStatusScreen(cvHue0ColorMode, stHue0);

    check(std::memcmp(cvWhiteColorMode.data(), cvHue0ColorMode.data(), cvWhiteColorMode.size()) != 0,
          "COLOR_MODE while warmWhite=true renders WHITE instead of stale HUE 0 >RED");
    check(std::memcmp(cvWhiteColorMode.data(), cvWarmColorMode.data(), cvWhiteColorMode.size()) != 0,
          "COLOR_MODE distinguishes WHITE (temp>=50) from WARM (temp<50)");

    // "TURN:COLOR" (x=2..60) vs "1X:BRIGHT" (x=73..125) -> gap x=62..71 must stay completely blank!
    bool colorModeGapBlank = true;
    for (int x = 62; x <= 71; ++x) {
      for (int y = 54; y <= 60; ++y) {
        if (cvWhiteColorMode.getPixel(x, y)) {
          colorModeGapBlank = false;
        }
      }
    }
    check(colorModeGapBlank, "TURN:COLOR + 1X:BRIGHT footer has clean >=10px separation");
  }
}

struct MockOledBus {
  bool sdaPullup = true;
  bool sclPullup = true;
  bool sclStuckLow = false;
  int sdaReleaseAfterPulses = 0;
  bool totemPoleHighSpikeDetected = false;

  uint8_t responderAddr = 0x3CU;
  uint8_t statusByte = 0x00U;
  bool forceAllNack = false;
  int failOnDataPage = -1;

  uint32_t wireBeginCalls = 0U;
  uint32_t wireEndCalls = 0U;
  uint32_t currentClockHz = 0U;
  uint16_t probeTimeoutSeen = 0U;
  uint16_t currentTimeoutMs = 0U;

  // Per-pin simulated output latch (defaults to HIGH=true to catch pinMode(OUTPUT) before LOW!)
  bool pinLatchHigh[32];
  oledui::OledPinMode pinModes[32];
  int lastSclPin = -1;
  int sclLowPulses = 0;

  uint8_t txAddr = 0U;
  std::vector<uint8_t> txBuf;
  int activePage = 0;
  uint8_t gddram[oledui::kBufferSize]{};

  MockOledBus() {
    for (int i = 0; i < 32; ++i) {
      pinLatchHigh[i] = true;
      pinModes[i] = oledui::OledPinMode::InputPullup;
    }
  }

  void pinMode(int pin, oledui::OledPinMode mode) {
    if (pin >= 0 && pin < 32) {
      if ((mode == oledui::OledPinMode::Output || mode == oledui::OledPinMode::OutputOpenDrain) &&
          pinLatchHigh[pin]) {
        totemPoleHighSpikeDetected = true;
      }
      pinModes[pin] = mode;
      if (pin == lastSclPin &&
          (mode == oledui::OledPinMode::Output || mode == oledui::OledPinMode::OutputOpenDrain) &&
          !pinLatchHigh[pin]) {
        ++sclLowPulses;
      }
    }
  }

  bool digitalRead(int pin) {
    if (pin < 0 || pin >= 32) {
      return false;
    }
    const oledui::OledPinMode m = pinModes[pin];
    if (m == oledui::OledPinMode::InputPulldown) {
      // Simulate pin 11 as SDA, pin 9 as SCL
      return (pin == 11) ? sdaPullup : sclPullup;
    }
    if (pin == 9 && sclStuckLow) {
      return false;
    }
    if (pin == 11 && sclLowPulses < sdaReleaseAfterPulses) {
      return false;
    }
    if ((m == oledui::OledPinMode::Output || m == oledui::OledPinMode::OutputOpenDrain) &&
        !pinLatchHigh[pin]) {
      return false;
    }
    return (pin == 11) ? (sdaPullup || m == oledui::OledPinMode::InputPullup)
                       : (sclPullup || m == oledui::OledPinMode::InputPullup);
  }

  void digitalWrite(int pin, bool high) {
    if (pin >= 0 && pin < 32) {
      pinLatchHigh[pin] = high;
      if (pin == 9) {
        lastSclPin = 9;
      }
    }
  }

  void delayUs(uint32_t) {}

  size_t wireSetBufferSize(size_t sz) { return sz; }

  bool wireBegin(int, int) {
    ++wireBeginCalls;
    return true;
  }

  void wireEnd() { ++wireEndCalls; }

  void wireSetClock(uint32_t hz) { currentClockHz = hz; }

  void wireSetTimeOut(uint16_t ms) {
    if (probeTimeoutSeen == 0U) {
      probeTimeoutSeen = ms;
    }
    currentTimeoutMs = ms;
  }

  void wireBeginTransmission(uint8_t addr) {
    txAddr = addr;
    txBuf.clear();
  }

  size_t wireWriteByte(uint8_t b) {
    txBuf.push_back(b);
    return 1U;
  }

  size_t wireWriteBytes(const uint8_t* data, size_t len) {
    txBuf.insert(txBuf.end(), data, data + len);
    return len;
  }

  uint8_t wireEndTransmission(bool) {
    if (forceAllNack || txAddr != responderAddr) {
      return 2U;  // NACK
    }
    if (txBuf.size() == 4U && txBuf[0] == 0x00U && (txBuf[1] & 0xF8U) == 0xB0U) {
      activePage = static_cast<int>(txBuf[1] & 0x07U);
      return 0U;
    }
    if (txBuf.size() == static_cast<size_t>(oledui::kWidth + 1) && txBuf[0] == 0x40U) {
      if (activePage == failOnDataPage) {
        return 3U;  // Simulated mid-frame data NACK on page K!
      }
      std::memcpy(gddram + (activePage * oledui::kWidth), txBuf.data() + 1, oledui::kWidth);
      return 0U;
    }
    return 0U;
  }

  bool wireReadStatusByte(uint8_t addr, uint8_t& outByte) {
    if (forceAllNack || addr != responderAddr) {
      return false;
    }
    outByte = statusByte;
    return true;
  }
};

void testSsd1306DriverFailCasesAndBackoff() {
  using TestDriver = oledui::Ssd1306DriverBase<MockOledBus>;

  // 1) Unplugged OLED (!sdaPullup && !sclPullup) skips Wire.begin completely (ESP2-M1)
  {
    TestDriver drv;
    drv.bus().sdaPullup = false;
    drv.bus().sclPullup = false;
    check(!drv.begin(11, 9), "unplugged bus with zero pullups returns false");
    check(drv.bus().wireBeginCalls == 0U, "Wire.begin skipped when !sdaPullup && !sclPullup");
    check(!drv.isAvailable(), "driver remains unavailable");
  }

  // 2) Stuck-LOW SCL aborts before Wire.begin; stuck-LOW SDA clocks open-drain pulses safely
  {
    TestDriver stuckScl;
    stuckScl.bus().sclStuckLow = true;
    check(!stuckScl.begin(11, 9), "stuck-LOW SCL rejected by recoverI2cBus");
    check(stuckScl.bus().wireBeginCalls == 0U, "stuck-LOW SCL skips Wire.begin");
    check(!stuckScl.bus().totemPoleHighSpikeDetected,
          "recoverI2cBus pre-latches LOW before OutputOpenDrain (no HIGH spike)");

    TestDriver stuckSda;
    stuckSda.bus().sdaReleaseAfterPulses = 4;
    check(stuckSda.begin(11, 9), "4-pulse stuck-SDA recovered and initialized at 0x3C");
    check(!stuckSda.bus().totemPoleHighSpikeDetected,
          "9-clock recovery never drives totem-pole HIGH before open-drain LOW");
    check(stuckSda.bus().probeTimeoutSeen == 5U && stuckSda.bus().currentTimeoutMs == 15U,
          "Wire.setTimeOut(5) used during probeAddress and Wire.setTimeOut(15) post-probe");
  }

  // 3) Partial-page NACK invalidates lastSentValid_ so reverted canvas self-heals torn GDDRAM (ESP2-M4)
  {
    TestDriver drv;
    check(drv.begin(11, 9), "driver initializes cleanly at 400kHz");

    oledui::Canvas128x64 frameA;
    oledui::OledSnapshot snapA{};
    snapA.wifiConnected = true;
    snapA.bulbConfigured = true;
    snapA.bulbConnected = true;
    snapA.bulbOn = true;
    snapA.portalMode = PortalMode::COLOR_MODE;
    snapA.hueDeg = 120;
    snapA.brightnessPct = 70;
    oledui::renderStatusScreen(frameA, snapA);

    int ticks = 0;
    check(drv.flush(frameA, [&]() { ++ticks; }, true), "initial frameA flush succeeds");
    check(drv.isLastSentValid(), "lastSentValid_ latched after clean full flush");
    check(std::memcmp(drv.bus().gddram, frameA.data(), oledui::kBufferSize) == 0,
          "mock GDDRAM matches frameA");

    // Prepare distinct frameB (alert banner changes middle pages 2..5)
    oledui::Canvas128x64 frameB;
    oledui::OledSnapshot snapB = snapA;
    snapB.alertActive = true;
    std::snprintf(snapB.alertName, sizeof(snapB.alertName), "POLICE!");
    oledui::renderStatusScreen(frameB, snapB);
    check(std::memcmp(frameA.data(), frameB.data(), oledui::kBufferSize) != 0,
          "frameB differs from frameA");

    // Inject NACK on page 4 after earlier dirty pages already wrote frameB into physical GDDRAM!
    drv.bus().failOnDataPage = 4;
    check(!drv.flush(frameB, [&]() { ++ticks; }, false), "partial-page NACK fails flush()");
    check(!drv.isLastSentValid(), "recordI2cFailure() invalidates lastSentValid_ (ESP2-M4)");
    check(drv.failStreak() == 1U, "failStreak incremented to 1");
    check(std::memcmp(drv.bus().gddram, frameA.data(), oledui::kBufferSize) != 0,
          "physical GDDRAM is torn half-frameB / half-frameA right after partial-page NACK");

    // UI immediately reverts to frameA (e.g., alert dismissed / knob +1-1 detent)
    drv.bus().failOnDataPage = -1;
    check(drv.flush(frameA, [&]() { ++ticks; }, /*force=*/false),
          "unforced flush(frameA) re-transmits all pages instead of skipping on stale lastSent_");
    check(drv.isLastSentValid() && drv.failStreak() == 0U,
          "lastSentValid_ restored and failStreak cleared");
    check(std::memcmp(drv.bus().gddram, frameA.data(), oledui::kBufferSize) == 0,
          "torn physical GDDRAM completely healed back to exact frameA");
  }

  // 4) 3-strike 100kHz stepdown, 10-strike detach on wake/sleep/flush NACKs, & >=120ms retry gate (ESP2-H1)
  {
    TestDriver drv;
    check(drv.begin(11, 9), "driver initializes at 400kHz");
    check(drv.bus().currentClockHz == 400000UL && !drv.isDegraded100k(), "starts at 400kHz");

    drv.bus().forceAllNack = true;
    for (uint8_t strike = 1U; strike <= 9U; ++strike) {
      check(!drv.setSleep(true), "setSleep(true) NACKs while bus disconnected");
      check(drv.isAvailable(), "driver stays available through strike 9");
      check(drv.failStreak() == strike, "failStreak tracks consecutive NACKs");
      if (strike < 3U) {
        check(!drv.isDegraded100k() && drv.bus().currentClockHz == 400000UL,
              "stays at 400kHz before 3rd consecutive failure");
      } else {
        check(drv.isDegraded100k() && drv.bus().currentClockHz == 100000UL,
              "steps down to 100kHz on 3rd consecutive I2C failure");
      }
    }
    const uint32_t endBefore10 = drv.bus().wireEndCalls;
    check(!drv.setSleep(true), "10th consecutive NACK fails setSleep(true)");
    check(!drv.isAvailable() && !drv.isAsleep() && drv.failStreak() == 10U,
          "10th consecutive NACK detaches OLED cleanly");
    check(drv.bus().wireEndCalls == endBefore10 + 1U, "10th strike calls Wire.end()");

    // Verify OledPowerRetryGate >= 120ms backoff & 32-bit millis() wraparound safety
    oledui::OledPowerRetryGate gate;
    check(gate.canAttempt(0U), "fresh gate allows immediate first wake/sleep");
    gate.recordFailure(1000U);
    check(!gate.canAttempt(1000U), "0ms retry blocked after wake/sleep failure");
    check(!gate.canAttempt(1033U), "33ms retry blocked (< 120ms power retry floor)");
    check(!gate.canAttempt(1119U), "119ms retry blocked");
    check(gate.canAttempt(1120U), "120ms retry allowed (>= 100ms requirement)");
    gate.recordSuccess();
    check(gate.canAttempt(1121U), "recordSuccess clears power retry backoff immediately");

    // 32-bit rollover across 0xFFFFFFC0 -> 0x00000038 (120ms elapsed)
    gate.recordFailure(0xFFFFFFC0U);
    check(!gate.canAttempt(0xFFFFFFFFU), "pre-wrap 63ms blocked");
    check(!gate.canAttempt(0x00000037U), "post-wrap 119ms blocked");
    check(gate.canAttempt(0x00000038U), "post-wrap 120ms allowed");
  }
}

}  // namespace

int main() {
  testCanvasPrimitivesAndBounds();
  testHueNames();
  testRenderModesAndGuards();
  testSsd1306DriverFailCasesAndBackoff();
  std::printf("PASS: oled_ui unit tests (%d/%d checks passed)\n", g_passed, g_passed);
  return 0;
}
