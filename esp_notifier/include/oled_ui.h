#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "portal_fsm.h"

namespace oledui {

constexpr int kWidth = 128;
constexpr int kHeight = 64;
constexpr int kPages = kHeight / 8;
constexpr size_t kBufferSize = static_cast<size_t>(kWidth * kPages);

struct OledSnapshot {
  char localTime[8] = "--:--";
  bool wifiConnected = false;
  bool bulbConfigured = false;
  bool bulbConnected = false;
  bool bulbOn = false;
  PortalMode portalMode = PortalMode::STATUS_VIEW;
  int hueDeg = 200;
  int brightnessPct = 70;
  int tempPct = 50;
  bool warmWhite = false;
  bool alertActive = false;
  char alertName[16] = "";
  bool bedsideToastActive = false;
  bool bedsideTargetOn = false;
  bool stripToastActive = false;
  bool stripToastPartyOn = false;
  bool marketValid = false;
  double marketChangePct = 0.0;
  char stripMode[16] = "OFF";
};

// Minimal 5x7 uppercase/digit/symbol font (column-major, LSB = top row).
inline bool getGlyph5x7(char rawCh, uint8_t outCols[5]) {
  const char ch = static_cast<char>(std::toupper(static_cast<unsigned char>(rawCh)));
  auto set = [&](uint8_t c0, uint8_t c1, uint8_t c2, uint8_t c3, uint8_t c4) {
    outCols[0] = c0;
    outCols[1] = c1;
    outCols[2] = c2;
    outCols[3] = c3;
    outCols[4] = c4;
    return true;
  };
  switch (ch) {
    case ' ': return set(0x00, 0x00, 0x00, 0x00, 0x00);
    case '!': return set(0x00, 0x00, 0x5F, 0x00, 0x00);
    case '%': return set(0x23, 0x13, 0x08, 0x64, 0x62);
    case '+': return set(0x08, 0x08, 0x3E, 0x08, 0x08);
    case '-': return set(0x08, 0x08, 0x08, 0x08, 0x08);
    case '.': return set(0x00, 0x60, 0x60, 0x00, 0x00);
    case '/': return set(0x20, 0x10, 0x08, 0x04, 0x02);
    case ':': return set(0x00, 0x36, 0x36, 0x00, 0x00);
    case '>': return set(0x00, 0x41, 0x22, 0x14, 0x08);
    case '0': return set(0x3E, 0x51, 0x49, 0x45, 0x3E);
    case '1': return set(0x00, 0x42, 0x7F, 0x40, 0x00);
    case '2': return set(0x42, 0x61, 0x51, 0x49, 0x46);
    case '3': return set(0x21, 0x41, 0x45, 0x4B, 0x31);
    case '4': return set(0x18, 0x14, 0x12, 0x7F, 0x10);
    case '5': return set(0x27, 0x45, 0x45, 0x45, 0x39);
    case '6': return set(0x3C, 0x4A, 0x49, 0x49, 0x30);
    case '7': return set(0x01, 0x71, 0x09, 0x05, 0x03);
    case '8': return set(0x36, 0x49, 0x49, 0x49, 0x36);
    case '9': return set(0x06, 0x49, 0x49, 0x29, 0x1E);
    case 'A': return set(0x7E, 0x11, 0x11, 0x11, 0x7E);
    case 'B': return set(0x7F, 0x49, 0x49, 0x49, 0x36);
    case 'C': return set(0x3E, 0x41, 0x41, 0x41, 0x22);
    case 'D': return set(0x7F, 0x41, 0x41, 0x22, 0x1C);
    case 'E': return set(0x7F, 0x49, 0x49, 0x49, 0x41);
    case 'F': return set(0x7F, 0x09, 0x09, 0x09, 0x01);
    case 'G': return set(0x3E, 0x41, 0x49, 0x49, 0x7A);
    case 'H': return set(0x7F, 0x08, 0x08, 0x08, 0x7F);
    case 'I': return set(0x00, 0x41, 0x7F, 0x41, 0x00);
    case 'J': return set(0x20, 0x40, 0x41, 0x3F, 0x01);
    case 'K': return set(0x7F, 0x08, 0x14, 0x22, 0x41);
    case 'L': return set(0x7F, 0x40, 0x40, 0x40, 0x40);
    case 'M': return set(0x7F, 0x02, 0x0C, 0x02, 0x7F);
    case 'N': return set(0x7F, 0x04, 0x08, 0x10, 0x7F);
    case 'O': return set(0x3E, 0x41, 0x41, 0x41, 0x3E);
    case 'P': return set(0x7F, 0x09, 0x09, 0x09, 0x06);
    case 'Q': return set(0x3E, 0x41, 0x51, 0x21, 0x5E);
    case 'R': return set(0x7F, 0x09, 0x19, 0x29, 0x46);
    case 'S': return set(0x46, 0x49, 0x49, 0x49, 0x31);
    case 'T': return set(0x01, 0x01, 0x7F, 0x01, 0x01);
    case 'U': return set(0x3F, 0x40, 0x40, 0x40, 0x3F);
    case 'V': return set(0x1F, 0x20, 0x40, 0x20, 0x1F);
    case 'W': return set(0x3F, 0x40, 0x38, 0x40, 0x3F);
    case 'X': return set(0x63, 0x14, 0x08, 0x14, 0x63);
    case 'Y': return set(0x07, 0x08, 0x70, 0x08, 0x07);
    case 'Z': return set(0x61, 0x51, 0x49, 0x45, 0x43);
    case '_': return set(0x40, 0x40, 0x40, 0x40, 0x40);
    default:  return set(0x00, 0x00, 0x00, 0x00, 0x00);
  }
}

inline const char* hueToColorName(int hueDeg) {
  const int h = ((hueDeg % 360) + 360) % 360;
  if (h < 18 || h >= 342) return "RED";
  if (h < 45) return "ORANGE";
  if (h < 72) return "GOLD";
  if (h < 150) return "GREEN";
  if (h < 195) return "CYAN";
  if (h < 252) return "BLUE";
  if (h < 295) return "VIOLET";
  return "MAGENTA";
}

// Guaranteed <= 5 chars so "<NAME> 100%" (<= 10 chars = 118px) never clips on 128px hero line.
inline const char* hueToHeroColorName(int hueDeg) {
  const int h = ((hueDeg % 360) + 360) % 360;
  if (h < 18 || h >= 342) return "RED";
  if (h < 45) return "AMBER";
  if (h < 72) return "GOLD";
  if (h < 150) return "GREEN";
  if (h < 195) return "CYAN";
  if (h < 252) return "BLUE";
  if (h < 295) return "PURPL";
  return "PINK";
}

inline void formatCompactStripTag(const char* raw, char* out, size_t outCap) {
  if (!out || outCap == 0U) return;
  out[0] = '\0';
  if (!raw || raw[0] == '\0') return;

  auto eqIgnoreCase = [](const char* a, const char* b) -> bool {
    while (*a != '\0' && *b != '\0') {
      if (std::toupper(static_cast<unsigned char>(*a)) !=
          std::toupper(static_cast<unsigned char>(*b))) {
        return false;
      }
      ++a;
      ++b;
    }
    return *a == '\0' && *b == '\0';
  };

  if (eqIgnoreCase(raw, "night_sleep")) {
    std::snprintf(out, outCap, "NIGHT");
    return;
  }
  if (eqIgnoreCase(raw, "market_morning") || eqIgnoreCase(raw, "market_evening")) {
    std::snprintf(out, outCap, "MKT");
    return;
  }
  if (eqIgnoreCase(raw, "party")) {
    std::snprintf(out, outCap, "PARTY");
    return;
  }
  if (eqIgnoreCase(raw, "off")) {
    std::snprintf(out, outCap, "OFF");
    return;
  }
  // Truncate unknown custom labels to 5 chars so "LED XXXXX" never overlaps left footer.
  size_t i = 0U;
  while (i < 5U && (i + 1U) < outCap && raw[i] != '\0') {
    out[i] = raw[i];
    ++i;
  }
  out[i] = '\0';
}

class Canvas128x64 {
 public:
  Canvas128x64() { clear(); }

  void clear() { std::memset(buf_, 0, sizeof(buf_)); }

  const uint8_t* data() const { return buf_; }
  size_t size() const { return sizeof(buf_); }

  void setPixel(int x, int y, bool on = true) {
    if (x < 0 || x >= kWidth || y < 0 || y >= kHeight) {
      return;
    }
    const size_t idx = static_cast<size_t>((y >> 3) * kWidth + x);
    const uint8_t mask = static_cast<uint8_t>(1U << (y & 7));
    if (on) {
      buf_[idx] |= mask;
    } else {
      buf_[idx] &= static_cast<uint8_t>(~mask);
    }
  }

  bool getPixel(int x, int y) const {
    if (x < 0 || x >= kWidth || y < 0 || y >= kHeight) {
      return false;
    }
    const size_t idx = static_cast<size_t>((y >> 3) * kWidth + x);
    return (buf_[idx] & static_cast<uint8_t>(1U << (y & 7))) != 0U;
  }

  void drawHLine(int x0, int x1, int y, bool on = true) {
    if (x0 > x1) std::swap(x0, x1);
    for (int x = x0; x <= x1; ++x) setPixel(x, y, on);
  }

  void drawVLine(int x, int y0, int y1, bool on = true) {
    if (y0 > y1) std::swap(y0, y1);
    for (int y = y0; y <= y1; ++y) setPixel(x, y, on);
  }

  void drawRect(int x, int y, int w, int h, bool on = true) {
    if (w <= 0 || h <= 0) return;
    drawHLine(x, x + w - 1, y, on);
    drawHLine(x, x + w - 1, y + h - 1, on);
    drawVLine(x, y, y + h - 1, on);
    drawVLine(x + w - 1, y, y + h - 1, on);
  }

  void fillRect(int x, int y, int w, int h, bool on = true) {
    for (int yy = y; yy < y + h; ++yy) {
      drawHLine(x, x + w - 1, yy, on);
    }
  }

  void drawChar(int x, int y, char ch, int scale = 1, bool on = true) {
    if (scale < 1) scale = 1;
    uint8_t cols[5];
    getGlyph5x7(ch, cols);
    for (int cx = 0; cx < 5; ++cx) {
      const uint8_t bits = cols[cx];
      for (int cy = 0; cy < 7; ++cy) {
        if ((bits & (1U << cy)) != 0U) {
          for (int sx = 0; sx < scale; ++sx) {
            for (int sy = 0; sy < scale; ++sy) {
              setPixel(x + cx * scale + sx, y + cy * scale + sy, on);
            }
          }
        }
      }
    }
  }

  int drawText(int x, int y, const char* text, int scale = 1, bool on = true) {
    if (!text) return x;
    if (scale < 1) scale = 1;
    const int step = 6 * scale;
    int curX = x;
    for (size_t i = 0; text[i] != '\0'; ++i) {
      drawChar(curX, y, text[i], scale, on);
      curX += step;
    }
    return curX;
  }

  static int measureTextWidth(const char* text, int scale = 1) {
    if (!text || text[0] == '\0') return 0;
    if (scale < 1) scale = 1;
    const size_t n = std::strlen(text);
    return static_cast<int>(n) * (6 * scale) - scale;
  }

  void drawCenteredText(int y, const char* text, int scale = 1, bool on = true) {
    const int w = measureTextWidth(text, scale);
    const int x = std::max(0, (kWidth - w) / 2);
    drawText(x, y, text, scale, on);
  }

  size_t litPixelCount() const {
    size_t count = 0;
    for (size_t i = 0; i < sizeof(buf_); ++i) {
      uint8_t v = buf_[i];
      while (v != 0U) {
        count += static_cast<size_t>(v & 1U);
        v >>= 1;
      }
    }
    return count;
  }

 private:
  uint8_t buf_[kBufferSize];
};

inline void renderStatusScreen(Canvas128x64& cv, const OledSnapshot& st) {
  cv.clear();

  // Top Art Deco status bar (y = 0..12)
  const char* clockStr = (st.localTime[0] != '\0') ? st.localTime : "--:--";
  cv.drawText(2, 1, clockStr, 1);

  const char* linkStr = !st.wifiConnected ? "NO WIFI"
                      : (!st.bulbConfigured ? "NO CFG"
                      : (st.bulbConnected ? "LIVE" : "RETRY"));
  cv.drawCenteredText(1, linkStr, 1);

  const char* pwrStr = st.bulbOn ? "ON" : "OFF";
  const int pwrW = Canvas128x64::measureTextWidth(pwrStr, 1);
  cv.drawText(kWidth - pwrW - 2, 1, pwrStr, 1);

  // Double-step Art Deco divider
  cv.drawHLine(0, kWidth - 1, 10, true);
  cv.drawHLine(20, kWidth - 21, 12, true);

  // 1. Active Alert Screen (highest priority)
  if (st.alertActive) {
    const char* name = (st.alertName[0] != '\0') ? st.alertName : "ALERT";
    cv.drawRect(2, 16, kWidth - 4, 30, true);
    cv.drawCenteredText(24, name, 2);
    cv.drawCenteredText(54, "CLICK KNOB TO STOP", 1);
    return;
  }

  // 2. Bedside Wave Toggle Toast
  if (st.bedsideToastActive) {
    cv.drawCenteredText(18, "BEDSIDE", 2);
    cv.drawCenteredText(38, st.bedsideTargetOn ? "LIGHT ON" : "LIGHT OFF", 2);
    cv.drawCenteredText(56, "VL53L5CX WAVE", 1);
    return;
  }

  // 2b. Bedside Steady-Hover Strip Party <-> Off Toast
  if (st.stripToastActive) {
    cv.drawCenteredText(18, "LED STRIP", 2);
    cv.drawCenteredText(38, st.stripToastPartyOn ? "PARTY ON" : "STRIP OFF", 2);
    cv.drawCenteredText(56, "1S PALM HOVER", 1);
    return;
  }

  // 3. Bulb OFF Standby Screen (shown in STATUS_VIEW; pressing into COLOR/BRIGHTNESS opens editor)
  if (!st.bulbOn && st.portalMode == PortalMode::STATUS_VIEW) {
    cv.drawCenteredText(20, "BULB OFF", 2);
    cv.drawCenteredText(43, "1X:COLOR  HOLD:ON", 1);
    char stripTag[8] = "";
    if (st.stripMode[0] != '\0') {
      formatCompactStripTag(st.stripMode, stripTag, sizeof(stripTag));
    }
    if (std::strcmp(stripTag, "PARTY") == 0) {
      cv.drawCenteredText(55, "STRIP PARTY", 1);
    } else if (st.marketValid && std::isfinite(st.marketChangePct)) {
      char mBuf[24];
      std::snprintf(mBuf, sizeof(mBuf), "SENSEX %+.1f%%", st.marketChangePct);
      cv.drawCenteredText(55, mBuf, 1);
    } else if (stripTag[0] != '\0') {
      char sBuf[24];
      std::snprintf(sBuf, sizeof(sBuf), "STRIP %s", stripTag);
      cv.drawCenteredText(55, sBuf, 1);
    } else {
      cv.drawCenteredText(55, "2X:WHITE  3X:WARM", 1);
    }
    return;
  }

  // 4. Live Portal Screen (STATUS_VIEW / COLOR_MODE / BRIGHTNESS_MODE)
  char hero[24];
  char leftFootBuf[16];
  char rightFoot[20] = "";
  int barPct = 0;
  const int br = std::max(1, std::min(100, st.brightnessPct));
  const int h = ((st.hueDeg % 360) + 360) % 360;
  const bool isTubeWhite = st.warmWhite && (st.tempPct >= 50);

  if (st.portalMode == PortalMode::COLOR_MODE) {
    if (st.warmWhite) {
      std::snprintf(hero, sizeof(hero), "%s", isTubeWhite ? "WHITE" : "WARM");
      barPct = br;
      std::snprintf(leftFootBuf, sizeof(leftFootBuf), "TURN:COLOR");
    } else {
      std::snprintf(hero, sizeof(hero), "HUE %d", h);
      barPct = (h * 100) / 360;
      std::snprintf(leftFootBuf, sizeof(leftFootBuf), ">%s", hueToColorName(h));
    }
    std::snprintf(rightFoot, sizeof(rightFoot), "1X:BRIGHT");
  } else if (st.portalMode == PortalMode::BRIGHTNESS_MODE) {
    std::snprintf(hero, sizeof(hero), "BRI %d%%", br);
    barPct = br;
    if (st.warmWhite) {
      std::snprintf(leftFootBuf, sizeof(leftFootBuf), "%s", isTubeWhite ? ">TUBE WHT" : ">WARM LGT");
    } else {
      std::snprintf(leftFootBuf, sizeof(leftFootBuf), ">%s", hueToColorName(h));
    }
    std::snprintf(rightFoot, sizeof(rightFoot), "1X:DONE");
  } else {
    // STATUS_VIEW ("whats on")
    barPct = br;
    if (st.warmWhite) {
      std::snprintf(hero, sizeof(hero), "%s %d%%", isTubeWhite ? "WHITE" : "WARM", br);
      std::snprintf(leftFootBuf, sizeof(leftFootBuf), "%s",
                    isTubeWhite ? "TUBE WHITE" : "WARM LIGHT");
    } else {
      std::snprintf(hero, sizeof(hero), "%s %d%%", hueToHeroColorName(h), br);
      std::snprintf(leftFootBuf, sizeof(leftFootBuf), "1X:COLOR");
    }
    char stripTag[8] = "";
    if (st.stripMode[0] != '\0') {
      formatCompactStripTag(st.stripMode, stripTag, sizeof(stripTag));
    }
    if (std::strcmp(stripTag, "PARTY") == 0) {
      std::snprintf(rightFoot, sizeof(rightFoot), "LED PARTY");
    } else if (st.marketValid && std::isfinite(st.marketChangePct)) {
      std::snprintf(rightFoot, sizeof(rightFoot), "SNX %+.1f%%", st.marketChangePct);
    } else if (stripTag[0] != '\0') {
      std::snprintf(rightFoot, sizeof(rightFoot), "LED %s", stripTag);
    }
  }
  cv.drawCenteredText(17, hero, 2);

  // Art Deco chamfered progress bar (x = 4..123, y = 37..47)
  cv.drawHLine(6, 121, 37, true);
  cv.drawHLine(6, 121, 47, true);
  cv.drawVLine(4, 39, 45, true);
  cv.drawVLine(123, 39, 45, true);
  cv.setPixel(5, 38, true);
  cv.setPixel(122, 38, true);
  cv.setPixel(5, 46, true);
  cv.setPixel(122, 46, true);
  const int fillW = std::max(0, std::min(116, (barPct * 116) / 100));
  if (fillW > 0) {
    cv.fillRect(6, 39, fillW, 7, true);
  }

  // Footer (y = 54) — guaranteed non-overlapping left/right layout
  const int leftEndX = cv.drawText(2, 54, leftFootBuf, 1);
  if (rightFoot[0] != '\0') {
    const int rw = Canvas128x64::measureTextWidth(rightFoot, 1);
    const int rightX = kWidth - rw - 2;
    if (rightX >= leftEndX + 2) {
      cv.drawText(rightX, 54, rightFoot, 1);
    }
  }
}

}  // namespace oledui
