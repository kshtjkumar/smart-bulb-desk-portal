#pragma once

#include <algorithm>
#include <cstdint>

#if defined(ESP_PLATFORM)
#include <esp_attr.h>
#define ROTARY_ISR_ATTR IRAM_ATTR inline __attribute__((always_inline))
#else
#define ROTARY_ISR_ATTR inline
#endif

/**
 * Pure C++17 Gray-code quadrature decoder for M274 / KY-040 / EC11 rotary encoders
 * (4 transitions per mechanical detent) + compact HSV -> 8-bit RGB preview mapper.
 */
class RotaryDecoder {
 public:
  static constexpr int8_t kTicksPerDetent = 4;

  explicit RotaryDecoder(int8_t ticksPerDetent = kTicksPerDetent)
      : ticksPerDetent_(ticksPerDetent > 0 ? ticksPerDetent : kTicksPerDetent) {}

  void reset(uint8_t clkLevel, uint8_t dtLevel) {
    prevState_ = static_cast<uint8_t>(((clkLevel ? 1U : 0U) << 1U) | (dtLevel ? 1U : 0U));
    accum_ = 0;
  }

  /**
   * Feed current CLK/DT logic levels (0 or 1).
   * Returns -1, 0, or +1 completed detent step.
   * Uses register bitmasks only (zero .rodata table access) so it is safe inside IRAM ISRs.
   */
  ROTARY_ISR_ATTR int8_t update(uint8_t clkLevel, uint8_t dtLevel) {
    constexpr uint16_t kCwMask = (1U << 2) | (1U << 4) | (1U << 11) | (1U << 13);
    constexpr uint16_t kCcwMask = (1U << 1) | (1U << 7) | (1U << 8) | (1U << 14);
    const uint8_t cur = static_cast<uint8_t>(((clkLevel ? 1U : 0U) << 1U) | (dtLevel ? 1U : 0U));
    const uint8_t idx = static_cast<uint8_t>((prevState_ << 2U) | cur);
    prevState_ = cur;
    const uint16_t bit = static_cast<uint16_t>(1U << idx);
    const int8_t delta = (kCwMask & bit) ? 1 : ((kCcwMask & bit) ? -1 : 0);
    if (delta == 0) {
      return 0;
    }
    accum_ = static_cast<int8_t>(accum_ + delta);
    if (accum_ >= ticksPerDetent_) {
      accum_ = 0;
      return 1;
    }
    if (accum_ <= -ticksPerDetent_) {
      accum_ = 0;
      return -1;
    }
    return 0;
  }

 private:
  int8_t ticksPerDetent_ = kTicksPerDetent;
  uint8_t prevState_ = 3U;  // Idle HIGH/HIGH on pull-up encoder
  int8_t accum_ = 0;
};

struct PreviewRgb {
  uint8_t r;
  uint8_t g;
  uint8_t b;
};

inline PreviewRgb hsvToPreviewRgb(int hueDeg, int satPct, int brightnessPct, uint8_t maxChannel = 64U) {
  const int h = ((hueDeg % 360) + 360) % 360;
  const int s = std::max(0, std::min(100, satPct));
  const int v = std::max(0, std::min(100, brightnessPct));
  const uint32_t vScaled = (static_cast<uint32_t>(v) * static_cast<uint32_t>(maxChannel) + 50U) / 100U;
  if (vScaled == 0U) {
    return {0U, 0U, 0U};
  }
  const uint32_t c = (vScaled * static_cast<uint32_t>(s) + 50U) / 100U;
  const uint32_t m = (vScaled >= c) ? (vScaled - c) : 0U;
  const int sector = h / 60;
  const int rem = h % 60;
  const uint32_t x = (sector % 2 == 0)
                         ? ((c * static_cast<uint32_t>(rem) + 30U) / 60U)
                         : ((c * static_cast<uint32_t>(60 - rem) + 30U) / 60U);

  uint32_t r1 = 0, g1 = 0, b1 = 0;
  switch (sector) {
    case 0: r1 = c; g1 = x; b1 = 0; break;
    case 1: r1 = x; g1 = c; b1 = 0; break;
    case 2: r1 = 0; g1 = c; b1 = x; break;
    case 3: r1 = 0; g1 = x; b1 = c; break;
    case 4: r1 = x; g1 = 0; b1 = c; break;
    default: r1 = c; g1 = 0; b1 = x; break;
  }
  return {
      static_cast<uint8_t>(std::min<uint32_t>(255U, r1 + m)),
      static_cast<uint8_t>(std::min<uint32_t>(255U, g1 + m)),
      static_cast<uint8_t>(std::min<uint32_t>(255U, b1 + m)),
  };
}
