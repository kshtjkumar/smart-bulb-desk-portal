#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#ifdef ARDUINO
#include <Arduino.h>
#include <Wire.h>
#endif

#include "oled_ui.h"

namespace oledui {

enum class OledPinMode : uint8_t {
  InputPulldown = 0,
  InputPullup = 1,
  Output = 2,
  OutputOpenDrain = 3,
};

/**
 * Throttles OLED wake/sleep (0xAF / 0xAE) retries on loose/disconnected I2C buses
 * so failed power transitions back off >= 120ms per attempt instead of 0ms per-tick storms.
 */
struct OledPowerRetryGate {
  static constexpr uint32_t kMinRetryGapMs = 120UL;

  bool backoffActive = false;
  uint32_t lastAttemptMs = 0U;

  void reset() {
    backoffActive = false;
    lastAttemptMs = 0U;
  }

  bool canAttempt(uint32_t nowMs) const {
    if (!backoffActive) {
      return true;
    }
    return static_cast<uint32_t>(nowMs - lastAttemptMs) >= kMinRetryGapMs;
  }

  void recordSuccess() { backoffActive = false; }

  void recordFailure(uint32_t nowMs) {
    backoffActive = true;
    lastAttemptMs = nowMs;
  }
};

// Zero-dependency SSD1306 / SSD1315 / SH1106 128x64 I2C driver (0x3C / 0x3D auto-probe).
// Includes electrical pull-up sensing, open-drain 9-clock stuck-bus recovery verifying
// SDA==HIGH && SCL==HIGH, 5ms probe / 15ms transfer timeout caps, 400kHz Fast-Mode I2C with
// automatic 100kHz fallback & 60-frame self-restore, partial-page NACK cache invalidation,
// 10-strike bus detach, and automatic (SDA,SCL) swap fallback. Safe on unplugged hardware.
template <typename Bus>
class Ssd1306DriverBase {
 public:
  static constexpr uint8_t kMaxConsecutiveI2cFails = 10U;
  static constexpr uint16_t kProbeTimeoutMs = 5U;
  static constexpr uint16_t kTransferTimeoutMs = 15U;

  Bus& bus() { return bus_; }
  const Bus& bus() const { return bus_; }

  bool begin(int sdaPin, int sclPin, uint32_t clockHz = 400000UL) {
    available_ = false;
    asleep_ = false;
    degraded100k_ = false;
    targetClockHz_ = clockHz;
    cleanFrameStreak_ = 0U;
    clockStepdowns_ = 0U;
    addr_ = 0;
    isSh1106_ = false;
    statusReg_ = 0xFFU;
    activeSda_ = sdaPin;
    activeScl_ = sclPin;
    lastSentValid_ = false;
    failStreak_ = 0U;

    // 1. Electrical pull-up presence check (ESP32 ~45k pulldown vs OLED ~4.7k-10k pullup to 3V3)
    bus_.pinMode(sdaPin, OledPinMode::InputPulldown);
    bus_.pinMode(sclPin, OledPinMode::InputPulldown);
    bus_.delayUs(250U);
    sdaPullup_ = bus_.digitalRead(sdaPin);
    sclPullup_ = bus_.digitalRead(sclPin);

    // Skip Wire.begin / I2C driver probe entirely if neither line has an electrical pull-up
    if (!sdaPullup_ && !sclPullup_) {
      bus_.pinMode(sdaPin, OledPinMode::InputPullup);
      bus_.pinMode(sclPin, OledPinMode::InputPullup);
      return false;
    }

    // 2. Try primary (sdaPin, sclPin), then swapped (sclPin, sdaPin)
    if (!tryProbeBus(sdaPin, sclPin, clockHz)) {
      if (!tryProbeBus(sclPin, sdaPin, clockHz)) {
        activeSda_ = sdaPin;
        activeScl_ = sclPin;
        return false;
      }
    }

    // 3. Read controller status byte to auto-detect SH1106 (lower nibble 0x08) vs SSD1306/SSD1315
    uint8_t stByte = 0xFFU;
    if (bus_.wireReadStatusByte(addr_, stByte)) {
      statusReg_ = stByte;
      isSh1106_ = ((statusReg_ & 0x0FU) == 0x08U);
    }

    const uint8_t chargePumpCmd0 = isSh1106_ ? 0xADU : 0x8DU;
    const uint8_t chargePumpCmd1 = isSh1106_ ? 0x8BU : 0x14U;

    const uint8_t segRemapCmd = flipped180_ ? 0xA0U : 0xA1U;
    const uint8_t comScanCmd = flipped180_ ? 0xC0U : 0xC8U;

    const uint8_t initCmds[] = {
        0xAE,                            // Display OFF
        0xD5, 0x80,                      // Display clock divide
        0xA8, 0x3F,                      // Multiplex ratio = 64
        0xD3, 0x00,                      // Display offset = 0
        0x40,                            // Start line = 0
        chargePumpCmd0, chargePumpCmd1,  // Enable internal DC-DC charge pump
        0x20, 0x02,                      // Page addressing mode
        segRemapCmd,                     // Segment remap (180-deg flip aware)
        comScanCmd,                      // COM scan direction (180-deg flip aware)
        0xDA, 0x12,                      // COM pins hardware config (128x64)
        0x81, 0xFF,                      // Max crisp contrast
        0xD9, 0xF1,                      // Pre-charge period
        0xDB, 0x40,                      // VCOMH deselect level
        0xA4,                            // Resume to RAM content display
        0xA6,                            // Normal display (not inverted)
        0x2E,                            // Deactivate scroll
        0xAF,                            // Display ON
    };

    for (size_t i = 0; i < sizeof(initCmds); ++i) {
      if (!sendCommand(initCmds[i])) {
        addr_ = 0;
        bus_.wireEnd();
        return false;
      }
    }
    available_ = true;
    asleep_ = false;
    lastSentValid_ = false;
    failStreak_ = 0;
    return true;
  }

  bool isAvailable() const { return available_; }
  bool isAsleep() const { return asleep_; }
  bool isDegraded100k() const { return degraded100k_; }
  bool isLastSentValid() const { return lastSentValid_; }
  uint8_t address() const { return addr_; }
  uint8_t failStreak() const { return failStreak_; }
  bool sdaPullupDetected() const { return sdaPullup_; }
  bool sclPullupDetected() const { return sclPullup_; }
  int activeSda() const { return activeSda_; }
  int activeScl() const { return activeScl_; }
  bool isSh1106() const { return isSh1106_; }
  bool isFlipped180() const { return flipped180_; }
  uint8_t statusReg() const { return statusReg_; }

  void configureFlip180(bool flipped180) {
    flipped180_ = flipped180;
    lastSentValid_ = false;
  }

  bool applyFlip180(bool flipped180) {
    flipped180_ = flipped180;
    lastSentValid_ = false;
    if (!available_) {
      return true;
    }
    const uint8_t segRemapCmd = flipped180_ ? 0xA0U : 0xA1U;
    const uint8_t comScanCmd = flipped180_ ? 0xC0U : 0xC8U;
    if (!sendCommand(segRemapCmd) || !sendCommand(comScanCmd)) {
      recordI2cFailure();
      return false;
    }
    failStreak_ = 0;
    return true;
  }

  bool setEntireDisplayOn(bool allPixelsForcedOn) {
    if (!available_) return false;
    if (!sendCommand(allPixelsForcedOn ? 0xA5U : 0xA4U)) {
      recordI2cFailure();
      return false;
    }
    failStreak_ = 0;
    return true;
  }

  bool setSleep(bool sleep) {
    if (!available_) return false;
    if (asleep_ == sleep) return true;
    if (!sendCommand(sleep ? 0xAE : 0xAF)) {
      recordI2cFailure();
      return false;
    }
    failStreak_ = 0;
    asleep_ = sleep;
    return true;
  }

  template <typename TickFn>
  bool flush(const Canvas128x64& canvas, TickFn&& tickFn, bool force = false) {
    if (!available_ || asleep_) {
      return false;
    }
    const uint8_t* src = canvas.data();
    if (!force && lastSentValid_ && std::memcmp(lastSent_, src, kBufferSize) == 0) {
      return true;
    }

    bool transmittedAnyPage = false;
    for (int page = 0; page < kPages; ++page) {
      const uint8_t* pagePtr = src + (page * kWidth);
      if (!force && lastSentValid_ &&
          std::memcmp(lastSent_ + (page * kWidth), pagePtr, kWidth) == 0) {
        continue;
      }
      const uint8_t colOffset = isSh1106_ ? 2U : 0U;
      // 1 transaction for all 3 page-addressing command bytes (instead of 3 separate transactions)
      bus_.wireBeginTransmission(addr_);
      bus_.wireWriteByte(0x00U);  // Co = 0, D/C# = 0 (command stream)
      bus_.wireWriteByte(static_cast<uint8_t>(0xB0 + page));
      bus_.wireWriteByte(static_cast<uint8_t>(0x00U | (colOffset & 0x0FU)));
      bus_.wireWriteByte(static_cast<uint8_t>(0x10U | ((colOffset >> 4) & 0x0FU)));
      if (bus_.wireEndTransmission(true) != 0) {
        recordI2cFailure();
        return false;
      }
      // 1 single 129-byte transaction for the entire 128-column page (Wire.setBufferSize(256))
      bus_.wireBeginTransmission(addr_);
      bus_.wireWriteByte(0x40U);  // Co = 0, D/C# = 1 (data stream)
      bus_.wireWriteBytes(pagePtr, static_cast<size_t>(kWidth));
      if (bus_.wireEndTransmission(true) != 0) {
        recordI2cFailure();
        return false;
      }
      transmittedAnyPage = true;
      tickFn();
    }
    std::memcpy(lastSent_, src, kBufferSize);
    lastSentValid_ = true;
    failStreak_ = 0;
    if (transmittedAnyPage && degraded100k_ && targetClockHz_ > 100000UL &&
        clockStepdowns_ <= kMaxFastClockPromotions) {
      if (++cleanFrameStreak_ >= kRestoreFastClockCleanFrames) {
        cleanFrameStreak_ = 0U;
        degraded100k_ = false;
        bus_.wireSetClock(targetClockHz_);
      }
    }
    return true;
  }

 private:
  static constexpr uint16_t kRestoreFastClockCleanFrames = 60U;
  static constexpr uint8_t kMaxFastClockPromotions = 3U;

  void recordI2cFailure() {
    // Invalidate cached shadow framebuffer so partial-page NACKs never leave permanent torn GDDRAM
    lastSentValid_ = false;
    cleanFrameStreak_ = 0U;
    if (failStreak_ < 255U) {
      ++failStreak_;
    }
    if (failStreak_ >= 3U && !degraded100k_) {
      degraded100k_ = true;
      if (clockStepdowns_ < 255U) {
        ++clockStepdowns_;
      }
      bus_.wireSetClock(100000UL);
    }
    if (failStreak_ >= kMaxConsecutiveI2cFails) {
      available_ = false;
      asleep_ = false;
      bus_.wireEnd();
    }
  }

  bool recoverI2cBus(int sdaPin, int sclPin) {
    bus_.pinMode(sdaPin, OledPinMode::InputPullup);
    bus_.pinMode(sclPin, OledPinMode::InputPullup);
    bus_.delayUs(50U);
    // Clock up to 9 SCL pulses if a slave is holding SDA low across soft-reset.
    // Pre-latch LOW before switching to open-drain output to prevent totem-pole HIGH spikes.
    for (int i = 0; i < 9 && !bus_.digitalRead(sdaPin); ++i) {
      bus_.digitalWrite(sclPin, false);
      bus_.pinMode(sclPin, OledPinMode::OutputOpenDrain);
      bus_.delayUs(10U);
      bus_.pinMode(sclPin, OledPinMode::InputPullup);
      bus_.delayUs(10U);
    }
    // Generate clean I2C STOP condition (SDA LOW -> SCL HIGH -> SDA HIGH)
    bus_.digitalWrite(sdaPin, false);
    bus_.pinMode(sdaPin, OledPinMode::OutputOpenDrain);
    bus_.delayUs(10U);
    bus_.pinMode(sclPin, OledPinMode::InputPullup);
    bus_.delayUs(10U);
    bus_.pinMode(sdaPin, OledPinMode::InputPullup);
    bus_.delayUs(20U);
    return bus_.digitalRead(sdaPin) && bus_.digitalRead(sclPin);
  }

  bool tryProbeBus(int sdaPin, int sclPin, uint32_t clockHz) {
    if (!sdaPullup_ && !sclPullup_) {
      bus_.pinMode(sdaPin, OledPinMode::InputPullup);
      bus_.pinMode(sclPin, OledPinMode::InputPullup);
      return false;
    }
    bus_.wireEnd();
    if (!recoverI2cBus(sdaPin, sclPin)) {
      return false;
    }
    bus_.pinMode(sdaPin, OledPinMode::InputPullup);
    bus_.pinMode(sclPin, OledPinMode::InputPullup);
    if (bus_.wireSetBufferSize(256U) < 256U) {
      return false;
    }
    if (!bus_.wireBegin(sdaPin, sclPin)) {
      return false;
    }
    bus_.wireSetClock(clockHz);
    bus_.wireSetTimeOut(kProbeTimeoutMs);
    if (probeAddress(0x3C)) {
      addr_ = 0x3C;
      activeSda_ = sdaPin;
      activeScl_ = sclPin;
      bus_.wireSetTimeOut(kTransferTimeoutMs);
      return true;
    }
    if (probeAddress(0x3D)) {
      addr_ = 0x3D;
      activeSda_ = sdaPin;
      activeScl_ = sclPin;
      bus_.wireSetTimeOut(kTransferTimeoutMs);
      return true;
    }
    bus_.wireEnd();
    return false;
  }

  bool probeAddress(uint8_t candidate) {
    bus_.wireBeginTransmission(candidate);
    return bus_.wireEndTransmission(true) == 0;
  }

  bool sendCommand(uint8_t cmd) {
    bus_.wireBeginTransmission(addr_);
    bus_.wireWriteByte(0x00U);  // Co = 0, D/C# = 0 (command)
    bus_.wireWriteByte(cmd);
    return bus_.wireEndTransmission(true) == 0;
  }

  Bus bus_{};
  bool available_ = false;
  bool asleep_ = false;
  bool degraded100k_ = false;
  bool isSh1106_ = false;
  bool flipped180_ = true;  // Default 180-deg reversed (0xA0/0xC0) matching user's GoldenMorning mount
  bool sdaPullup_ = false;
  bool sclPullup_ = false;
  uint32_t targetClockHz_ = 400000UL;
  uint16_t cleanFrameStreak_ = 0U;
  uint8_t clockStepdowns_ = 0U;
  int activeSda_ = -1;
  int activeScl_ = -1;
  uint8_t addr_ = 0;
  uint8_t statusReg_ = 0xFFU;
  uint8_t failStreak_ = 0;
  bool lastSentValid_ = false;
  uint8_t lastSent_[kBufferSize]{};
};

#ifdef ARDUINO

struct ArduinoOledBus {
  void pinMode(int pin, OledPinMode mode) {
    switch (mode) {
      case OledPinMode::InputPulldown:
        ::pinMode(pin, INPUT_PULLDOWN);
        break;
      case OledPinMode::InputPullup:
        ::pinMode(pin, INPUT_PULLUP);
        break;
      case OledPinMode::OutputOpenDrain:
#ifdef OUTPUT_OPEN_DRAIN
        ::pinMode(pin, OUTPUT_OPEN_DRAIN);
#else
        ::pinMode(pin, OUTPUT);
#endif
        break;
      case OledPinMode::Output:
      default:
        ::pinMode(pin, OUTPUT);
        break;
    }
  }

  bool digitalRead(int pin) { return ::digitalRead(pin) == HIGH; }

  void digitalWrite(int pin, bool high) { ::digitalWrite(pin, high ? HIGH : LOW); }

  void delayUs(uint32_t us) { ::delayMicroseconds(us); }

  size_t wireSetBufferSize(size_t sz) { return Wire.setBufferSize(sz); }

  bool wireBegin(int sda, int scl) { return Wire.begin(sda, scl); }

  void wireEnd() { Wire.end(); }

  void wireSetClock(uint32_t hz) { Wire.setClock(hz); }

  void wireSetTimeOut(uint16_t ms) { Wire.setTimeOut(ms); }

  void wireBeginTransmission(uint8_t addr) { Wire.beginTransmission(addr); }

  size_t wireWriteByte(uint8_t b) { return Wire.write(b); }

  size_t wireWriteBytes(const uint8_t* data, size_t len) { return Wire.write(data, len); }

  uint8_t wireEndTransmission(bool sendStop) { return Wire.endTransmission(sendStop); }

  bool wireReadStatusByte(uint8_t addr, uint8_t& outByte) {
    if (Wire.requestFrom(addr, static_cast<uint8_t>(1U)) == 1U && Wire.available() >= 1) {
      outByte = static_cast<uint8_t>(Wire.read());
      return true;
    }
    return false;
  }
};

using Ssd1306Driver = Ssd1306DriverBase<ArduinoOledBus>;

#endif  // ARDUINO

}  // namespace oledui
