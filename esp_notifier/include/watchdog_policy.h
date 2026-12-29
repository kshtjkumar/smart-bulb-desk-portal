#pragma once

#include <cstdint>

enum class WatchdogAction : uint8_t {
  None = 0,
  ReconnectWifi = 1,
  Reboot = 2,
};

enum class WatchdogReason : uint8_t {
  None = 0,
  WifiDownTimeout = 1,
  FeedReconnect = 2,
  FeedFailTimeout = 3,
  LowHeapTimeout = 4,
};

class WatchdogPolicy {
 public:
  static constexpr uint32_t kWifiDownRebootMs = 300000UL;
  static constexpr uint32_t kLowHeapBytes = 24576U;
  static constexpr uint32_t kLowMaxAllocHeapBytes = 32768U;
  static constexpr uint32_t kLowHeapRebootMs = 30000UL;
  static constexpr uint32_t kMaxFeedBackoffMs = 300000UL;

  static const char* reasonToString(WatchdogReason reason) {
    switch (reason) {
      case WatchdogReason::WifiDownTimeout:
        return "wifi_down_timeout";
      case WatchdogReason::FeedReconnect:
        return "feed_fail_reconnect";
      case WatchdogReason::FeedFailTimeout:
        return "feed_fail_timeout";
      case WatchdogReason::LowHeapTimeout:
        return "low_heap_timeout";
      case WatchdogReason::None:
      default:
        return "none";
    }
  }

  WatchdogAction onWifiState(bool connected,
                             uint32_t nowMs,
                             WatchdogReason* outReason = nullptr) {
    if (outReason) {
      *outReason = WatchdogReason::None;
    }
    if (connected) {
      wifiDownActive_ = false;
      return WatchdogAction::None;
    }
    if (!wifiDownActive_) {
      wifiDownActive_ = true;
      wifiDownStartMs_ = nowMs;
      return WatchdogAction::None;
    }
    if (static_cast<uint32_t>(nowMs - wifiDownStartMs_) >= kWifiDownRebootMs) {
      if (outReason) {
        *outReason = WatchdogReason::WifiDownTimeout;
      }
      return WatchdogAction::Reboot;
    }
    return WatchdogAction::None;
  }

  // Cloud feed failures back off exponentially without dropping healthy local Wi-Fi or rebooting
  // (rebooting on cloud/Apps Script outage would wipe RAM-only bulb thermal safety timers).
  WatchdogAction onFeedResult(bool ok, WatchdogReason* outReason = nullptr) {
    if (outReason) {
      *outReason = WatchdogReason::None;
    }
    if (ok) {
      consecutiveFeedFails_ = 0U;
      return WatchdogAction::None;
    }
    if (consecutiveFeedFails_ < UINT16_MAX) {
      ++consecutiveFeedFails_;
    }
    return WatchdogAction::None;
  }

  void resetFeedFails() { consecutiveFeedFails_ = 0U; }

  uint32_t feedPollIntervalMs(uint32_t baseIntervalMs,
                              uint32_t maxIntervalMs = kMaxFeedBackoffMs) const {
    if (baseIntervalMs == 0UL) {
      return 0UL;
    }
    const uint32_t cap = (maxIntervalMs < baseIntervalMs) ? baseIntervalMs : maxIntervalMs;
    if (consecutiveFeedFails_ <= 1U) {
      return baseIntervalMs;
    }
    uint32_t interval = baseIntervalMs;
    const uint16_t shifts =
        (consecutiveFeedFails_ - 1U > 10U) ? 10U : static_cast<uint16_t>(consecutiveFeedFails_ - 1U);
    for (uint16_t i = 0; i < shifts; ++i) {
      if (interval >= cap / 2UL) {
        return cap;
      }
      interval *= 2UL;
    }
    return (interval > cap) ? cap : interval;
  }

  WatchdogAction onHeapSample(uint32_t freeHeapBytes,
                              uint32_t nowMs,
                              WatchdogReason* outReason = nullptr) {
    return onHeapSample(freeHeapBytes, kLowMaxAllocHeapBytes, nowMs, outReason);
  }

  WatchdogAction onHeapSample(uint32_t freeHeapBytes,
                              uint32_t maxAllocHeapBytes,
                              uint32_t nowMs,
                              WatchdogReason* outReason = nullptr) {
    if (outReason) {
      *outReason = WatchdogReason::None;
    }
    if (freeHeapBytes >= kLowHeapBytes && maxAllocHeapBytes >= kLowMaxAllocHeapBytes) {
      lowHeapActive_ = false;
      return WatchdogAction::None;
    }
    if (!lowHeapActive_) {
      lowHeapActive_ = true;
      lowHeapStartMs_ = nowMs;
      return WatchdogAction::None;
    }
    if (static_cast<uint32_t>(nowMs - lowHeapStartMs_) >= kLowHeapRebootMs) {
      if (outReason) {
        *outReason = WatchdogReason::LowHeapTimeout;
      }
      return WatchdogAction::Reboot;
    }
    return WatchdogAction::None;
  }

  uint16_t consecutiveFeedFails() const { return consecutiveFeedFails_; }

 private:
  bool wifiDownActive_ = false;
  uint32_t wifiDownStartMs_ = 0U;
  uint16_t consecutiveFeedFails_ = 0U;
  bool lowHeapActive_ = false;
  uint32_t lowHeapStartMs_ = 0U;
};
