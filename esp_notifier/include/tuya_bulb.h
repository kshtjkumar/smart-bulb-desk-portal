#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include <WiFiClient.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "bulb_config.h"
#include "bulb_pacing_policy.h"
#include "portal_fsm.h"
#include "tuya_protocol.h"

enum class BulbType : uint8_t {
  Unknown = 0,
  TypeA = 1,
  TypeB = 2,
  TypeC = 3,
};

enum class AlertKind : uint8_t {
  Calendar = 0,
  Gmail = 1,
  Discord = 2,
  Sleep = 3,
  Police = 4,
};

struct BulbSnapshot {
  bool valid = false;
  bool wasOn = false;
  BulbType type = BulbType::Unknown;
  std::string fullDpsJson;
  std::string fallbackDpsJson;
  std::string nonSwitchDpsJson;
  std::string nonSwitchFallbackJson;
};

struct BulbPowerBrightness {
  bool isOn = false;
  bool hasBrightness = false;
  bool isWhiteMode = false;
  bool isColourMode = false;
  uint8_t brightnessPct = 0;
  std::string colourHex;
  ObservedBulbVisualState visual;
};

class TuyaBulbClient {
 public:
  using PollCallback = std::function<void()>;
  using AbortCallback = std::function<bool()>;

  static constexpr uint32_t MIN_ALERT_GAP_MS = 400;
  static constexpr uint32_t TCP_CONNECT_TIMEOUT_MS = 750;
  static constexpr uint32_t FAST_RETRY_CONNECT_TIMEOUT_MS = 500;
  static constexpr uint32_t FAST_CONNECT_TIMEOUT_MS = 250;
  static constexpr uint32_t FAST_POWER_RESPONSE_TIMEOUT_MS = 450;
  static constexpr uint32_t DISCOVERY_CONNECT_TIMEOUT_MS = 180;
  static constexpr uint32_t RESPONSE_TIMEOUT_MS = 1400;
  static constexpr uint16_t TUYA_TCP_PORT = 6668;

  void configure(const String& ip,
                 const String& devId,
                 const String& localKey,
                 tuya::ProtocolVersion configuredVersion);
  void setAbortCallback(AbortCallback cb) { abortCb_ = std::move(cb); }
  bool wasAborted() const { return lastOpAborted_; }

  bool isConfigured() const;
  bool isConnected();
  bool hasReadySession();
  void disconnect();

  const String& ip() const { return ip_; }
  const String& devId() const { return devId_; }
  tuya::ProtocolVersion configuredVersion() const { return configuredVersion_; }
  tuya::ProtocolVersion activeVersion() const { return activeVersion_; }
  BulbType bulbType() const { return bulbType_; }
  notifier::LiveBulbPacer& livePacer() { return livePacer_; }
  const notifier::LiveBulbPacer& livePacer() const { return livePacer_; }
  bool pollLivePipeReady(uint32_t nowMs);
  bool needsIpDiscovery() const { return discoveryGuard_.isDiscoveryNeeded(); }
  void resetDiscoveryCooldown() { discoveryGuard_.reset(); }
  bool canRunBackgroundDiscovery(uint32_t nowMs) const {
    return discoveryGuard_.canAttempt(nowMs, false, false);
  }

  static const char* bulbTypeToString(BulbType t);
  static const char* alertKindToString(AlertKind k);

  // Scans active SoftAP /24 DHCP pool (.10..20 then .2..5) and authenticates bulb before accepting IP.
  bool discoverBulbIp(const PollCallback& tick = nullptr, bool force = false);

  // Probes v3.5 -> v3.4 -> v3.3 when configuredVersion == Auto (or tests configured version).
  bool probeVersion(String& outSummary, const PollCallback& tick = nullptr);

  bool queryStatus(JsonDocument& outDoc,
                   const PollCallback& tick = nullptr,
                   bool allowDiscovery = true);
  bool queryPowerState(bool& outIsOn,
                       const PollCallback& tick = nullptr,
                       bool allowDiscovery = true);
  bool queryPowerAndBrightness(BulbPowerBrightness& outState,
                               const PollCallback& tick = nullptr,
                               bool allowDiscovery = true);
  bool clampBrightnessFromState(const BulbPowerBrightness& state,
                                uint8_t targetPct,
                                const PollCallback& tick = nullptr);
  bool consumeUnsolicitedStatus();
  bool consumeUnsolicitedPowerSample(bool& outIsOn);
  bool consumeUnsolicitedVisualSample(ObservedBulbVisualState& outVisual);
  bool setHsv(double hueDeg,
              double satPct,
              double valPct,
              bool nowait = false,
              const PollCallback& tick = nullptr);
  bool setWhite(int brightnessPct,
                int tempPct,
                bool nowait = false,
                const PollCallback& tick = nullptr);
  bool turnOn(bool nowait = false, const PollCallback& tick = nullptr);
  bool turnOff(bool nowait = false, const PollCallback& tick = nullptr);
  bool setPowerFastConnected(bool on,
                             uint32_t responseTimeoutMs = FAST_POWER_RESPONSE_TIMEOUT_MS,
                             const PollCallback& tick = nullptr);
  bool setMultipleDpsJson(const std::string& dpsJsonObject,
                          bool nowait = false,
                          const PollCallback& tick = nullptr);

  bool playAlert(AlertKind kind,
                 const PollCallback& tick = nullptr,
                 bool* outDismissed = nullptr,
                 bool skipIfOff = false,
                 uint32_t durationOverrideMs = 0,
                 const AbortCallback& skipRestoreOnDismissCb = nullptr);
  void requestDismiss();
  void clearDismiss();

  void serviceKeepAlive(uint32_t nowMs);

 private:
  struct OpScope {
    TuyaBulbClient& self;
    explicit OpScope(TuyaBulbClient& s) : self(s) {
      if (self.opDepth_++ == 0U) {
        self.lastOpAborted_ = false;
      }
    }
    ~OpScope() { --self.opDepth_; }
  };

  bool shouldAbort();
  void disconnectPreservingUnsolicited();
  bool drainPendingRx(uint32_t nowMs);
  void parseDpsSample(JsonObjectConst dps,
                      bool& outHasPower,
                      bool& outIsOn,
                      BulbPowerBrightness& outState);
  void recordIncomingDps(JsonObjectConst dps, bool& outHasPower, bool& outIsOn);
  void observeIncomingStatusFrame(const tuya::DecodedMessage& msg);
  bool ensureSession(const PollCallback& tick,
                     bool allowDiscovery = false,
                     uint32_t connectTimeoutMs = TCP_CONNECT_TIMEOUT_MS);
  bool connectAndHandshake(tuya::ProtocolVersion ver,
                           const PollCallback& tick,
                           uint32_t connectTimeoutMs = TCP_CONNECT_TIMEOUT_MS,
                           bool* outTcpConnected = nullptr);
  bool testTcpConnect(const char* host, uint32_t timeoutMs);

  bool sendAndMaybeReceive(uint32_t cmd,
                           const std::string& jsonPayload,
                           bool waitForResponse,
                           bool requireJson,
                           std::string& outJson,
                           const PollCallback& tick,
                           bool autoEnsureSession = true,
                           bool allowDiscovery = false,
                           uint32_t connectTimeoutMs = TCP_CONNECT_TIMEOUT_MS);
  bool readNextFrame(tuya::DecodedMessage& outMsg,
                     uint32_t timeoutMs,
                     const PollCallback& tick);
  bool queryStatusOnce(tuya::ProtocolVersion ver,
                       JsonDocument& outDoc,
                       const PollCallback& tick);

  bool buildSnapshot(const JsonDocument& statusDoc, BulbSnapshot& outSnap);
  bool restoreSnapshot(const BulbSnapshot& snap, const PollCallback& tick);
  bool pacedDelay(uint32_t delayMs, const PollCallback& tick, bool honorDismiss);
  uint64_t currentTimestampSec() const;
  void inferBulbTypeFromDps(JsonObjectConst dps);

  String ip_ = "192.168.4.12";
  String devId_;
  uint8_t localKey_[16]{};
  bool hasValidKey_ = false;
  bool probing_ = false;
  tuya::ProtocolVersion configuredVersion_ = tuya::ProtocolVersion::Auto;
  tuya::ProtocolVersion activeVersion_ = tuya::ProtocolVersion::Auto;
  BulbType bulbType_ = BulbType::Unknown;

  WiFiClient client_;
  tuya::TuyaSession session_;
  std::vector<uint8_t> rxBuf_;
  uint32_t lastIoMs_ = 0;
  bool heartbeatPending_ = false;
  uint32_t heartbeatSentMs_ = 0;
  bool unsolicitedStatusPending_ = false;
  bool unsolicitedPowerPending_ = false;
  bool unsolicitedPowerIsOn_ = false;
  bool unsolicitedVisualPending_ = false;
  ObservedBulbVisualState unsolicitedVisual_{};
  std::atomic<bool> dismissRequested_{false};
  notifier::LiveBulbPacer livePacer_;
  notifier::DiscoveryCooldownGuard discoveryGuard_;
  AbortCallback abortCb_ = nullptr;
  uint8_t opDepth_ = 0U;
  bool inAlertPlay_ = false;
  bool lastOpAborted_ = false;
};
