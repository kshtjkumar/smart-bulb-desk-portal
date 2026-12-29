#include "tuya_bulb.h"
#include "net_eof_utils.h"

#include <WiFi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace {

struct AlertStep {
  double valPct;
  uint32_t holdMs;
};

constexpr const char* kRestorableDps[] = {
    "1", "2", "3", "4", "5", "20", "21", "22", "23", "24",
};

bool isRestorableKey(const char* key) {
  if (!key) {
    return false;
  }
  for (const char* k : kRestorableDps) {
    if (std::strcmp(key, k) == 0) {
      return true;
    }
  }
  return false;
}

bool isSwitchKey(const char* key) {
  return key && (std::strcmp(key, "1") == 0 || std::strcmp(key, "20") == 0);
}

int clampInt(int v, int lo, int hi) {
  return std::max(lo, std::min(hi, v));
}

bool jsonHasTuyaError(const JsonDocument& doc) {
  return doc["Error"].is<JsonVariantConst>() || doc["Err"].is<JsonVariantConst>();
}

JsonObjectConst extractDpsObject(const JsonDocument& doc) {
  if (doc["dps"].is<JsonObjectConst>()) {
    return doc["dps"].as<JsonObjectConst>();
  }
  if (doc["data"].is<JsonObjectConst>() && doc["data"]["dps"].is<JsonObjectConst>()) {
    return doc["data"]["dps"].as<JsonObjectConst>();
  }
  return JsonObjectConst();
}

}  // namespace

void TuyaBulbClient::configure(const String& ip,
                               const String& devId,
                               const String& localKey,
                               tuya::ProtocolVersion configuredVersion) {
  disconnect();
  ip_ = ip.length() > 0 ? ip : String("192.168.4.12");
  devId_ = devId;
  configuredVersion_ = configuredVersion;
  activeVersion_ = (configuredVersion == tuya::ProtocolVersion::Auto)
                       ? tuya::ProtocolVersion::Auto
                       : configuredVersion;
  bulbType_ = BulbType::Unknown;
  livePacer_.reset();
  discoveryGuard_.reset();

  if (localKey.length() == 16) {
    std::memcpy(localKey_, localKey.c_str(), 16);
    hasValidKey_ = true;
  } else {
    std::memset(localKey_, 0, sizeof(localKey_));
    hasValidKey_ = false;
  }
}

bool TuyaBulbClient::isConfigured() const {
  return ip_.length() > 0 && devId_.length() > 0 && hasValidKey_;
}

bool TuyaBulbClient::isConnected() {
  return !isTcpPeerClosed(client_);
}

bool TuyaBulbClient::hasReadySession() {
  return isConfigured() && activeVersion_ != tuya::ProtocolVersion::Auto &&
         !isTcpPeerClosed(client_) && session_.isSessionReady() &&
         session_.version() == activeVersion_ &&
         !livePacer_.shouldForceReconnect(millis());
}

void TuyaBulbClient::disconnect() {
  client_.stop();
  session_.resetSession();
  rxBuf_.clear();
  heartbeatPending_ = false;
  heartbeatSentMs_ = 0;
  unsolicitedStatusPending_ = false;
  unsolicitedPowerPending_ = false;
  unsolicitedVisualPending_ = false;
  unsolicitedVisual_ = ObservedBulbVisualState{};
  livePacer_.onDisconnect();
}

void TuyaBulbClient::disconnectPreservingUnsolicited() {
  const bool savedStatusPending = unsolicitedStatusPending_;
  const bool savedPowerPending = unsolicitedPowerPending_;
  const bool savedPowerIsOn = unsolicitedPowerIsOn_;
  const bool savedVisualPending = unsolicitedVisualPending_;
  const ObservedBulbVisualState savedVisual = unsolicitedVisual_;
  disconnect();
  unsolicitedStatusPending_ = savedStatusPending;
  unsolicitedPowerPending_ = savedPowerPending;
  unsolicitedPowerIsOn_ = savedPowerIsOn;
  unsolicitedVisualPending_ = savedVisualPending;
  unsolicitedVisual_ = savedVisual;
}

bool TuyaBulbClient::shouldAbort() {
  if (lastOpAborted_) {
    return true;
  }
  if (inAlertPlay_ && dismissRequested_.load(std::memory_order_relaxed)) {
    lastOpAborted_ = true;
    return true;
  }
  if (abortCb_ && abortCb_()) {
    lastOpAborted_ = true;
    return true;
  }
  return false;
}

void TuyaBulbClient::parseDpsSample(JsonObjectConst dps,
                                    bool& outHasPower,
                                    bool& outIsOn,
                                    BulbPowerBrightness& outState) {
  outHasPower = false;
  outIsOn = false;
  outState = BulbPowerBrightness{};
  if (dps.isNull()) {
    return;
  }
  inferBulbTypeFromDps(dps);

  if (dps["20"].is<bool>()) {
    outHasPower = true;
    outIsOn = dps["20"].as<bool>();
    outState.isOn = outIsOn;
  } else if (dps["1"].is<bool>()) {
    outHasPower = true;
    outIsOn = dps["1"].as<bool>();
    outState.isOn = outIsOn;
  }

  const bool hasTypeBDps =
      (bulbType_ == BulbType::TypeB) || dps["20"].is<JsonVariantConst>() ||
      dps["21"].is<JsonVariantConst>() || dps["22"].is<JsonVariantConst>() ||
      dps["23"].is<JsonVariantConst>() || dps["24"].is<JsonVariantConst>();
  const bool isTypeB = hasTypeBDps && bulbType_ != BulbType::TypeA && bulbType_ != BulbType::TypeC;

  if (!isTypeB && (bulbType_ == BulbType::TypeC ||
                   (bulbType_ == BulbType::Unknown && dps["2"].is<int>()))) {
    if (dps["2"].is<int>()) {
      const int raw2 = clampInt(dps["2"].as<int>(), 0, 255);
      const int pct = (raw2 * 100 + 127) / 255;
      outState.visual.hasMode = true;
      outState.visual.isWhiteMode = true;
      outState.visual.hasWhiteBrightness = true;
      outState.visual.whiteBrightnessPct = pct;
    }
  } else {
    const char* modeKey = isTypeB ? "21" : "2";
    const char* brKey = isTypeB ? "22" : "3";
    const char* tempKey = isTypeB ? "23" : "4";
    const char* hsvKey = isTypeB ? "24" : "5";
    auto scaleToPct = [isTypeB](int raw) -> int {
      const int r = clampInt(raw, 0, isTypeB ? 1000 : 255);
      return isTypeB ? (r + 5) / 10 : (r * 100 + 127) / 255;
    };

    if (dps[modeKey].is<const char*>()) {
      const char* mode = dps[modeKey].as<const char*>();
      if (mode && mode[0] != '\0') {
        outState.visual.hasMode = true;
        outState.visual.isWhiteMode = (std::strcmp(mode, "white") == 0);
        outState.visual.isColourMode = (std::strcmp(mode, "colour") == 0);
      }
    }
    if (dps[brKey].is<int>()) {
      outState.visual.hasWhiteBrightness = true;
      outState.visual.whiteBrightnessPct = scaleToPct(dps[brKey].as<int>());
    }
    if (dps[tempKey].is<int>()) {
      outState.visual.hasWhiteTemp = true;
      outState.visual.whiteTempPct = scaleToPct(dps[tempKey].as<int>());
    }
    if (dps[hsvKey].is<const char*>()) {
      const char* hex = dps[hsvKey].as<const char*>();
      int hDeg = 0;
      int sPct = 0;
      int vPct = 0;
      const bool parsed = isTypeB ? tuya::parseHsvHexV2(hex, hDeg, sPct, vPct)
                                  : tuya::parseHsvHexV1(hex, hDeg, sPct, vPct);
      if (parsed) {
        outState.visual.hasHsv = true;
        outState.visual.hueDeg = hDeg;
        outState.visual.satPct = sPct;
        outState.visual.hsvBrightnessPct = vPct;
        outState.colourHex = hex;
      }
    }
  }

  if (outState.visual.hasMode && outState.visual.isWhiteMode &&
      outState.visual.hasWhiteBrightness) {
    outState.isWhiteMode = true;
    outState.hasBrightness = true;
    outState.brightnessPct = static_cast<uint8_t>(outState.visual.whiteBrightnessPct);
  } else if (outState.visual.hasMode && outState.visual.isColourMode && outState.visual.hasHsv) {
    outState.isColourMode = true;
    outState.hasBrightness = true;
    outState.brightnessPct = static_cast<uint8_t>(outState.visual.hsvBrightnessPct);
  }
}

void TuyaBulbClient::recordIncomingDps(JsonObjectConst dps,
                                       bool& outHasPower,
                                       bool& outIsOn) {
  BulbPowerBrightness sample;
  parseDpsSample(dps, outHasPower, outIsOn, sample);
  if (outHasPower) {
    unsolicitedPowerIsOn_ = outIsOn;
    unsolicitedPowerPending_ = true;
  }
  if (!inAlertPlay_ && sample.visual.hasAny()) {
    if (!unsolicitedVisualPending_) {
      unsolicitedVisual_ = sample.visual;
      unsolicitedVisualPending_ = true;
    } else {
      unsolicitedVisual_.mergeFrom(sample.visual);
    }
  }
}

void TuyaBulbClient::observeIncomingStatusFrame(const tuya::DecodedMessage& msg) {
  if (msg.cmd != tuya::CMD_STATUS || msg.payload.empty()) {
    return;
  }
  unsolicitedStatusPending_ = true;
  std::string statusJson;
  if (!session_.decodeJsonPayload(msg, statusJson) || statusJson.empty()) {
    return;
  }
  JsonDocument doc;
  if (deserializeJson(doc, statusJson) != DeserializationError::Ok || jsonHasTuyaError(doc)) {
    return;
  }
  const JsonObjectConst dps = extractDpsObject(doc);
  if (dps.isNull()) {
    return;
  }
  bool hasPower = false;
  bool statusOn = false;
  recordIncomingDps(dps, hasPower, statusOn);
}

bool TuyaBulbClient::drainPendingRx(uint32_t nowMs) {
  if (!session_.isSessionReady()) {
    return false;
  }
  if (client_.available() <= 0 && rxBuf_.empty() &&
      (!client_.connected() || isTcpPeerClosed(client_))) {
    disconnectPreservingUnsolicited();
    return false;
  }
  constexpr size_t kMaxRxBuf = tuya::MAX_PAYLOAD_LENGTH * 2;
  size_t totalDrained = 0;
  while (client_.available() > 0) {
    if (totalDrained >= kMaxRxBuf || rxBuf_.size() >= kMaxRxBuf) {
      disconnectPreservingUnsolicited();
      return false;
    }
    uint8_t tmp[256];
    const size_t remainingCap = kMaxRxBuf - std::max(totalDrained, rxBuf_.size());
    const int toRead = static_cast<int>(std::min(sizeof(tmp), remainingCap));
    const int got = client_.read(tmp, toRead);
    if (got <= 0) {
      break;
    }
    totalDrained += static_cast<size_t>(got);
    if (rxBuf_.size() + static_cast<size_t>(got) > kMaxRxBuf) {
      disconnectPreservingUnsolicited();
      return false;
    }
    rxBuf_.insert(rxBuf_.end(), tmp, tmp + got);
  }
  if (totalDrained >= kMaxRxBuf && client_.available() > 0) {
    disconnectPreservingUnsolicited();
    return false;
  }
  while (!rxBuf_.empty()) {
    const tuya::ParseResult parsed = session_.unpackNextFrame(rxBuf_.data(), rxBuf_.size());
    if (parsed.consumedBytes > 0) {
      const size_t eraseCount = std::min(parsed.consumedBytes, rxBuf_.size());
      rxBuf_.erase(rxBuf_.begin(), rxBuf_.begin() + static_cast<std::ptrdiff_t>(eraseCount));
    }
    if (parsed.status == tuya::ParseResult::Status::Invalid) {
      disconnectPreservingUnsolicited();
      return false;
    }
    if (parsed.status != tuya::ParseResult::Status::Ok) {
      break;
    }
    heartbeatPending_ = false;
    livePacer_.onFrameReceived(nowMs);
    lastIoMs_ = nowMs;
    if (parsed.message.cmd == tuya::CMD_STATUS && !parsed.message.payload.empty()) {
      observeIncomingStatusFrame(parsed.message);
    }
  }
  if (client_.available() <= 0 && (!client_.connected() || isTcpPeerClosed(client_))) {
    disconnectPreservingUnsolicited();
    return false;
  }
  return true;
}

bool TuyaBulbClient::pollLivePipeReady(uint32_t nowMs) {
  if (session_.isSessionReady() &&
      (client_.available() > 0 || !rxBuf_.empty() || client_.connected())) {
    if (drainPendingRx(nowMs) && livePacer_.shouldForceReconnect(nowMs)) {
      disconnectPreservingUnsolicited();
      return true;
    }
  }
  return livePacer_.isPipeReady(nowMs);
}

const char* TuyaBulbClient::bulbTypeToString(BulbType t) {
  switch (t) {
    case BulbType::TypeA:
      return "A";
    case BulbType::TypeB:
      return "B";
    case BulbType::TypeC:
      return "C";
    case BulbType::Unknown:
    default:
      return "unknown";
  }
}

const char* TuyaBulbClient::alertKindToString(AlertKind k) {
  switch (k) {
    case AlertKind::Calendar:
      return "calendar";
    case AlertKind::Gmail:
      return "gmail";
    case AlertKind::Discord:
      return "discord";
    case AlertKind::Sleep:
      return "sleep";
    case AlertKind::Police:
      return "police";
  }
  return "calendar";
}

uint64_t TuyaBulbClient::currentTimestampSec() const {
  const time_t now = std::time(nullptr);
  if (now >= 1700000000) {
    return static_cast<uint64_t>(now);
  }
  return 1700000000ULL + static_cast<uint64_t>(millis() / 1000UL);
}

bool TuyaBulbClient::testTcpConnect(const char* host, uint32_t timeoutMs) {
  if (!host || host[0] == '\0') {
    return false;
  }
  IPAddress addr;
  if (!addr.fromString(host)) {
    return false;
  }
  const IPAddress local = WiFi.localIP();
  if (local[0] != 0U && addr == local) {
    return false;
  }
  WiFiClient probeClient;
  if (!probeClient.connect(addr, TUYA_TCP_PORT, static_cast<int32_t>(timeoutMs))) {
    return false;
  }
  probeClient.stop();
  return true;
}

bool TuyaBulbClient::discoverBulbIp(const PollCallback& tick, bool force) {
  OpScope scope(*this);
  if (!isConfigured() || (!force && shouldAbort())) {
    return false;
  }
  if (!force && !discoveryGuard_.canAttempt(millis(), shouldAbort(), false)) {
    return false;
  }
  auto verifyCandidate = [&](const char* host) -> bool {
    if (!force && shouldAbort()) {
      return false;
    }
    if (!testTcpConnect(host, DISCOVERY_CONNECT_TIMEOUT_MS)) {
      return false;
    }
    pacedDelay(150, tick, false);
    if (!force && shouldAbort()) {
      return false;
    }
    const String origIp = ip_;
    ip_ = String(host);
    bool authed = false;
    if (activeVersion_ == tuya::ProtocolVersion::V34 ||
        activeVersion_ == tuya::ProtocolVersion::V35) {
      authed = connectAndHandshake(activeVersion_, tick, FAST_RETRY_CONNECT_TIMEOUT_MS);
    } else if (activeVersion_ == tuya::ProtocolVersion::V33) {
      JsonDocument doc;
      authed = queryStatusOnce(tuya::ProtocolVersion::V33, doc, tick);
    } else {
      const tuya::ProtocolVersion order[3] = {
          tuya::ProtocolVersion::V35,
          tuya::ProtocolVersion::V34,
          tuya::ProtocolVersion::V33,
      };
      for (size_t idx = 0; idx < 3U; ++idx) {
        if (!force && shouldAbort()) {
          break;
        }
        JsonDocument doc;
        if (queryStatusOnce(order[idx], doc, tick)) {
          activeVersion_ = order[idx];
          authed = true;
          break;
        }
        if (idx + 1U < 3U) {
          disconnect();
          pacedDelay(100, tick, false);
        }
      }
    }
    if (authed) {
      return true;
    }
    disconnect();
    ip_ = origIp;
    return false;
  };

  if (ip_.length() > 0 && verifyCandidate(ip_.c_str())) {
    discoveryGuard_.recordAttempt(millis(), true);
    return true;
  }

  IPAddress local = WiFi.localIP();
  const uint8_t b0 = (local[0] != 0) ? local[0] : 192;
  const uint8_t b1 = (local[0] != 0) ? local[1] : 168;
  const uint8_t b2 = (local[0] != 0) ? local[2] : 4;
  const uint8_t selfOctet = (local[0] != 0) ? local[3] : 0;

  // Scan SoftAP DHCP pool (.10..20, max 8 clients) + legacy (.2..5) to avoid ARP broadcast floods.
  static constexpr uint8_t kScanOrder[] = {
      10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 2, 3, 4, 5,
  };
  for (uint8_t octet : kScanOrder) {
    if (!force && shouldAbort()) {
      return false;
    }
    if (octet == selfOctet) {
      continue;
    }
    if (tick) {
      tick();
    }
    yield();
    char candidate[24];
    std::snprintf(candidate, sizeof(candidate), "%u.%u.%u.%u", b0, b1, b2, octet);
    if (ip_ == candidate) {
      continue;
    }
    if (verifyCandidate(candidate)) {
      discoveryGuard_.recordAttempt(millis(), true);
      Serial.printf("[bulb] Verified Tuya bulb at %s:%u\n",
                    ip_.c_str(), static_cast<unsigned>(TUYA_TCP_PORT));
      return true;
    }
  }
  if (force || !shouldAbort()) {
    discoveryGuard_.recordAttempt(millis(), false);
  }
  return false;
}

bool TuyaBulbClient::readNextFrame(tuya::DecodedMessage& outMsg,
                                   uint32_t timeoutMs,
                                   const PollCallback& tick) {
  const uint32_t start = millis();
  while (static_cast<uint32_t>(millis() - start) < timeoutMs) {
    if (!rxBuf_.empty()) {
      const tuya::ParseResult parsed = session_.unpackNextFrame(rxBuf_.data(), rxBuf_.size());
      if (parsed.consumedBytes > 0) {
        const size_t eraseCount = std::min(parsed.consumedBytes, rxBuf_.size());
        rxBuf_.erase(rxBuf_.begin(), rxBuf_.begin() + static_cast<std::ptrdiff_t>(eraseCount));
      }
      if (parsed.status == tuya::ParseResult::Status::Ok) {
        heartbeatPending_ = false;
        outMsg = parsed.message;
        return true;
      }
      if (parsed.status == tuya::ParseResult::Status::Invalid) {
        disconnect();
        return false;
      }
    }

    if (isTcpPeerClosed(client_)) {
      disconnect();
      return false;
    }

    const int avail = client_.available();
    if (avail > 0) {
      uint8_t tmp[512];
      const int toRead = std::min(avail, static_cast<int>(sizeof(tmp)));
      const int got = client_.read(tmp, toRead);
      if (got > 0) {
        if (rxBuf_.size() + static_cast<size_t>(got) > tuya::MAX_PAYLOAD_LENGTH * 2) {
          disconnect();
          return false;
        }
        rxBuf_.insert(rxBuf_.end(), tmp, tmp + got);
        continue;
      }
    }

    if (tick) {
      tick();
    }
    if (shouldAbort()) {
      return false;
    }
    delay(4);
  }
  return false;
}

bool TuyaBulbClient::connectAndHandshake(tuya::ProtocolVersion ver,
                                         const PollCallback& tick,
                                         uint32_t connectTimeoutMs,
                                         bool* outTcpConnected) {
  if (outTcpConnected != nullptr) {
    *outTcpConnected = false;
  }
  disconnect();
  if (!isConfigured() || ver == tuya::ProtocolVersion::Auto || shouldAbort()) {
    return false;
  }

  IPAddress addr;
  if (!addr.fromString(ip_)) {
    return false;
  }
  const IPAddress local = WiFi.localIP();
  if (local[0] != 0U && addr == local) {
    return false;
  }
  if (!client_.connect(addr, TUYA_TCP_PORT, static_cast<int32_t>(connectTimeoutMs))) {
    return false;
  }
  if (outTcpConnected != nullptr) {
    *outTcpConnected = true;
  }
  client_.setNoDelay(true);
  session_.init(ver, localKey_);
  rxBuf_.clear();

  if (ver == tuya::ProtocolVersion::V34 || ver == tuya::ProtocolVersion::V35) {
    std::vector<uint8_t> step1;
    if (!session_.buildHandshakeStep1(step1)) {
      disconnect();
      return false;
    }
    if (client_.write(step1.data(), step1.size()) != step1.size()) {
      disconnect();
      return false;
    }

    tuya::DecodedMessage step2Resp;
    bool gotStep2 = false;
    const uint32_t hsReadTimeoutMs =
        (connectTimeoutMs < TCP_CONNECT_TIMEOUT_MS) ? 600U : RESPONSE_TIMEOUT_MS;
    for (int attempt = 0; attempt < 2; ++attempt) {
      if (!readNextFrame(step2Resp, hsReadTimeoutMs, tick)) {
        break;
      }
      if (step2Resp.cmd == tuya::CMD_SESS_KEY_NEG_RESP && !step2Resp.payload.empty()) {
        gotStep2 = true;
        break;
      }
    }
    if (!gotStep2) {
      disconnect();
      return false;
    }

    std::vector<uint8_t> step3;
    if (!session_.handleHandshakeStep2(step2Resp, step3)) {
      disconnect();
      return false;
    }
    if (client_.write(step3.data(), step3.size()) != step3.size()) {
      disconnect();
      return false;
    }
    delay(15);
  }

  lastIoMs_ = millis();
  return true;
}

bool TuyaBulbClient::ensureSession(const PollCallback& tick,
                                   bool allowDiscovery,
                                   uint32_t connectTimeoutMs) {
  if (!isConfigured() || shouldAbort()) {
    return false;
  }
  if (activeVersion_ == tuya::ProtocolVersion::Auto) {
    if (probing_) {
      return false;
    }
    // Fast-path: try direct v3.5 handshake on saved IP first before heavy multi-version/subnet probe
    bool v35TcpConnected = false;
    if (connectAndHandshake(
            tuya::ProtocolVersion::V35, tick, connectTimeoutMs, &v35TcpConnected)) {
      activeVersion_ = tuya::ProtocolVersion::V35;
      discoveryGuard_.clearDiscoveryNeeded();
      return true;
    }
    if (shouldAbort()) {
      return false;
    }
    // Only probe older v3.4/v3.3 on saved IP if TCP:6668 actually accepted V3.5's connect()
    // (skips redundant 500ms testTcpConnect timeout when bulb wall switch is OFF!)
    if (v35TcpConnected) {
      pacedDelay(150, tick, false);
      const tuya::ProtocolVersion fallbacks[2] = {
          tuya::ProtocolVersion::V34,
          tuya::ProtocolVersion::V33,
      };
      for (size_t idx = 0; idx < 2U; ++idx) {
        if (shouldAbort()) {
          return false;
        }
        JsonDocument doc;
        if (queryStatusOnce(fallbacks[idx], doc, tick)) {
          activeVersion_ = fallbacks[idx];
          discoveryGuard_.clearDiscoveryNeeded();
          return true;
        }
        if (idx == 0U) {
          disconnect();
          pacedDelay(100, tick, false);
        }
      }
      return false;
    }
    discoveryGuard_.markDiscoveryNeeded();
    if (!allowDiscovery || shouldAbort() ||
        !discoveryGuard_.canAttempt(millis(), shouldAbort(), false)) {
      return false;
    }
    if (discoverBulbIp(tick, false)) {
      if (!isTcpPeerClosed(client_) && session_.isSessionReady() &&
          session_.version() == activeVersion_) {
        return true;
      }
      return activeVersion_ != tuya::ProtocolVersion::Auto &&
             connectAndHandshake(activeVersion_, tick, connectTimeoutMs);
    }
    return false;
  }
  if (!isTcpPeerClosed(client_) && session_.isSessionReady() &&
      session_.version() == activeVersion_) {
    if (livePacer_.shouldForceReconnect(millis())) {
      disconnect();
    } else {
      return true;
    }
  }

  // Internal fast error-recovery loop on known IP (absorbs transient 2.4GHz Wi-Fi packet loss
  // without triggering 6.5s /24 ARP/SYN subnet floods).
  const int fastAttempts = (connectTimeoutMs <= FAST_CONNECT_TIMEOUT_MS) ? 1 : 2;
  for (int att = 0; att < fastAttempts; ++att) {
    if (shouldAbort()) {
      return false;
    }
    const uint32_t attTimeout =
        (fastAttempts == 1) ? connectTimeoutMs
                            : ((att == 0) ? FAST_RETRY_CONNECT_TIMEOUT_MS : connectTimeoutMs);
    if (connectAndHandshake(activeVersion_, tick, attTimeout)) {
      discoveryGuard_.clearDiscoveryNeeded();
      return true;
    }
    if (att + 1 < fastAttempts && !shouldAbort()) {
      pacedDelay(70UL, tick, false);
    }
  }

  discoveryGuard_.markDiscoveryNeeded();
  if (!allowDiscovery || shouldAbort() ||
      !discoveryGuard_.canAttempt(millis(), shouldAbort(), false)) {
    return false;
  }
  // Cooldown-gated authenticated LAN discovery (runs only when user is idle).
  if (discoverBulbIp(tick, false)) {
    if (!isTcpPeerClosed(client_) && session_.isSessionReady() &&
        session_.version() == activeVersion_) {
      return true;
    }
    return connectAndHandshake(activeVersion_, tick, connectTimeoutMs);
  }
  return false;
}

bool TuyaBulbClient::sendAndMaybeReceive(uint32_t cmd,
                                         const std::string& jsonPayload,
                                         bool waitForResponse,
                                         bool requireJson,
                                         std::string& outJson,
                                         const PollCallback& tick,
                                         bool autoEnsureSession,
                                         bool allowDiscovery,
                                         uint32_t connectTimeoutMs) {
  outJson.clear();
  if (autoEnsureSession) {
    if (!ensureSession(tick, allowDiscovery, connectTimeoutMs)) {
      return false;
    }
  } else if (!client_.connected() || !session_.isSessionReady()) {
    return false;
  }

  // Drain any stale unsolicited ACKs/status/heartbeat frames already waiting before sending
  if (!drainPendingRx(millis())) {
    if (!autoEnsureSession || !ensureSession(tick, allowDiscovery, connectTimeoutMs)) {
      return false;
    }
  }

  std::vector<uint8_t> frame;
  uint32_t sentSeq = session_.seqno();
  if (!session_.encodeCommand(cmd, jsonPayload, frame)) {
    return false;
  }

  if (client_.write(frame.data(), frame.size()) != frame.size()) {
    disconnect();
    if (!autoEnsureSession || !ensureSession(tick, allowDiscovery, connectTimeoutMs)) {
      return false;
    }
    sentSeq = session_.seqno();
    if (!session_.encodeCommand(cmd, jsonPayload, frame) ||
        client_.write(frame.data(), frame.size()) != frame.size()) {
      disconnect();
      return false;
    }
  }
  const uint32_t sentNow = millis();
  lastIoMs_ = sentNow;

  if (!waitForResponse) {
    // Closed-loop single-frame-in-flight tracking: drained asynchronously on ACK arrival.
    livePacer_.onNowaitSent(sentNow);
    return true;
  }

  // Up to 6 frames (skip heartbeats, stale seqno control ACKs, or trailing async updates)
  for (int i = 0; i < 6; ++i) {
    tuya::DecodedMessage msg;
    if (!readNextFrame(msg, RESPONSE_TIMEOUT_MS, tick)) {
      disconnect();
      return false;
    }
    const uint32_t rxNow = millis();
    lastIoMs_ = rxNow;
    livePacer_.onFrameReceived(rxNow);
    if (msg.cmd == tuya::CMD_HEART_BEAT) {
      continue;
    }
    const bool isControlAck =
        (msg.cmd == tuya::CMD_CONTROL || msg.cmd == tuya::CMD_CONTROL_NEW);
    if (isControlAck && msg.seqno != 0U && msg.seqno != sentSeq) {
      continue;
    }
    if (msg.hasRetcode && msg.retcode != 0U) {
      disconnect();
      return false;
    }
    if (msg.payload.empty()) {
      if (!requireJson) {
        if (msg.cmd == tuya::CMD_STATUS) {
          continue;
        }
        livePacer_.onReliableCompleted(rxNow);
        return true;
      }
      continue;
    }
    if (!requireJson && msg.cmd == tuya::CMD_STATUS) {
      observeIncomingStatusFrame(msg);
    }
    if (requireJson && msg.cmd != tuya::CMD_DP_QUERY && msg.cmd != tuya::CMD_DP_QUERY_NEW &&
        msg.cmd != tuya::CMD_STATUS && !(session_.isDevice22() && isControlAck)) {
      continue;
    }
    bool device22Detected = false;
    if (session_.decodeJsonPayload(msg, outJson, &device22Detected)) {
      livePacer_.onReliableCompleted(rxNow);
      return true;
    }
    if (device22Detected) {
      // Caller (queryStatusOnce / queryStatus) will rebuild payload for device22 on open session
      return false;
    }
  }
  disconnect();
  return false;
}

void TuyaBulbClient::inferBulbTypeFromDps(JsonObjectConst dps) {
  if (dps.isNull()) {
    return;
  }
  if (dps["20"].is<JsonVariantConst>() && dps["1"].is<JsonVariantConst>()) {
    return;
  }
  if (dps["20"].is<JsonVariantConst>() || dps["21"].is<const char*>() ||
      dps["22"].is<int>() || dps["23"].is<int>() || dps["24"].is<const char*>()) {
    bulbType_ = BulbType::TypeB;
    return;
  }
  if (dps["2"].is<const char*>() || dps["3"].is<int>() ||
      dps["4"].is<int>() || dps["5"].is<const char*>()) {
    bulbType_ = BulbType::TypeA;
    return;
  }
  if (dps["2"].is<int>()) {
    bulbType_ = BulbType::TypeC;
    return;
  }
  if (dps["1"].is<JsonVariantConst>() && bulbType_ == BulbType::Unknown) {
    bulbType_ = BulbType::TypeC;
  }
}

bool TuyaBulbClient::queryStatusOnce(tuya::ProtocolVersion ver,
                                     JsonDocument& outDoc,
                                     const PollCallback& tick) {
  outDoc.clear();
  if (!connectAndHandshake(ver, tick)) {
    return false;
  }

  for (int attempt = 0; attempt < 2; ++attempt) {
    uint32_t cmd = 0;
    const std::string payload =
        session_.buildStatusPayloadJson(devId_.c_str(), currentTimestampSec(), cmd);
    std::string respJson;
    if (!sendAndMaybeReceive(cmd, payload, true, true, respJson, tick, false)) {
      if (attempt == 0 && session_.isDevice22() && client_.connected()) {
        continue;
      }
      return false;
    }
    const DeserializationError err = deserializeJson(outDoc, respJson);
    if (err || jsonHasTuyaError(outDoc)) {
      outDoc.clear();
      return false;
    }
    const JsonObjectConst dps = extractDpsObject(outDoc);
    if (dps.isNull()) {
      outDoc.clear();
      return false;
    }
    inferBulbTypeFromDps(dps);
    return true;
  }
  return false;
}

bool TuyaBulbClient::probeVersion(String& outSummary, const PollCallback& tick) {
  OpScope scope(*this);
  outSummary = "";
  if (!isConfigured()) {
    outSummary = "Bulb not configured (set IP, ID, and 16-char local key)";
    return false;
  }
  if (probing_) {
    outSummary = "Probe already in progress";
    return false;
  }

  struct ProbeGuard {
    bool& flag;
    explicit ProbeGuard(bool& f) : flag(f) { flag = true; }
    ~ProbeGuard() { flag = false; }
  } guard(probing_);

  const bool wasConnected = client_.connected();
  disconnect();
  if (wasConnected) {
    pacedDelay(100, tick, false);
  }

  if (!testTcpConnect(ip_.c_str(), FAST_RETRY_CONNECT_TIMEOUT_MS)) {
    if (!discoverBulbIp(tick, true)) {
      outSummary = "Bulb unreachable on saved IP and active /24 subnet:6668";
      return false;
    }
    if (client_.connected()) {
      disconnect();
      pacedDelay(150, tick, false);
    }
  }

  std::vector<tuya::ProtocolVersion> candidates;
  if (configuredVersion_ == tuya::ProtocolVersion::Auto) {
    candidates = {tuya::ProtocolVersion::V35, tuya::ProtocolVersion::V34,
                  tuya::ProtocolVersion::V33};
  } else {
    candidates = {configuredVersion_};
  }

  for (tuya::ProtocolVersion ver : candidates) {
    if (tick) {
      tick();
    }
    Serial.printf("[probe] Trying %s:%u v%s...\n",
                  ip_.c_str(),
                  static_cast<unsigned>(TUYA_TCP_PORT),
                  tuya::versionToString(ver));
    JsonDocument doc;
    if (queryStatusOnce(ver, doc, tick)) {
      activeVersion_ = ver;
      String dpsStr;
      serializeJson(extractDpsObject(doc), dpsStr);
      outSummary = String("ip=") + ip_ + " ver=" + tuya::versionToString(ver) +
                   " type=" + bulbTypeToString(bulbType_) + " dps=" + dpsStr;
      return true;
    }
    disconnect();
    pacedDelay(150, tick, false);
  }

  outSummary = String("Probe failed at ") + ip_ + " (check key/id/version)";
  return false;
}

bool TuyaBulbClient::queryStatus(JsonDocument& outDoc,
                                 const PollCallback& tick,
                                 bool allowDiscovery) {
  OpScope scope(*this);
  outDoc.clear();
  if (!ensureSession(tick, allowDiscovery)) {
    return false;
  }
  for (int attempt = 0; attempt < 2; ++attempt) {
    if (shouldAbort()) {
      return false;
    }
    uint32_t cmd = 0;
    const std::string payload =
        session_.buildStatusPayloadJson(devId_.c_str(), currentTimestampSec(), cmd);
    std::string respJson;
    if (sendAndMaybeReceive(cmd, payload, true, true, respJson, tick, true, false)) {
      if (deserializeJson(outDoc, respJson) == DeserializationError::Ok &&
          !jsonHasTuyaError(outDoc)) {
        const JsonObjectConst dps = extractDpsObject(outDoc);
        if (!dps.isNull()) {
          inferBulbTypeFromDps(dps);
          return true;
        }
      }
      outDoc.clear();
    }
    if (attempt == 0 && session_.isDevice22()) {
      continue;
    }
    disconnect();
    if (shouldAbort() || !ensureSession(tick, false)) {
      return false;
    }
  }
  return false;
}

bool TuyaBulbClient::queryPowerAndBrightness(BulbPowerBrightness& outState,
                                             const PollCallback& tick,
                                             bool allowDiscovery) {
  outState = BulbPowerBrightness{};
  JsonDocument doc;
  if (!queryStatus(doc, tick, allowDiscovery)) {
    return false;
  }
  const JsonObjectConst dps = extractDpsObject(doc);
  if (dps.isNull()) {
    return false;
  }
  bool hasPower = false;
  bool isOn = false;
  parseDpsSample(dps, hasPower, isOn, outState);
  return hasPower;
}

bool TuyaBulbClient::queryPowerState(bool& outIsOn,
                                     const PollCallback& tick,
                                     bool allowDiscovery) {
  BulbPowerBrightness state;
  if (!queryPowerAndBrightness(state, tick, allowDiscovery)) {
    return false;
  }
  outIsOn = state.isOn;
  return true;
}

bool TuyaBulbClient::clampBrightnessFromState(const BulbPowerBrightness& state,
                                              uint8_t targetPct,
                                              const PollCallback& tick) {
  if (!ensureSession(tick)) {
    return false;
  }
  const int pct = clampInt(static_cast<int>(targetPct), 10, 100);
  if (state.isWhiteMode) {
    char dpsBuf[48];
    if (bulbType_ == BulbType::TypeA) {
      const int b = clampInt((255 * pct) / 100, 25, 255);
      std::snprintf(dpsBuf, sizeof(dpsBuf), "{\"3\":%d}", b);
    } else if (bulbType_ == BulbType::TypeC) {
      const int b = clampInt((255 * pct) / 100, 25, 255);
      std::snprintf(dpsBuf, sizeof(dpsBuf), "{\"2\":%d}", b);
    } else {
      const int b = clampInt((1000 * pct) / 100, 10, 1000);
      std::snprintf(dpsBuf, sizeof(dpsBuf), "{\"22\":%d}", b);
    }
    return setMultipleDpsJson(dpsBuf, false, tick);
  }
  if (state.isColourMode) {
    if (bulbType_ != BulbType::TypeA && state.colourHex.size() == 12) {
      const int v = clampInt((1000 * pct) / 100, 10, 1000);
      char hexBuf[20];
      std::snprintf(hexBuf, sizeof(hexBuf), "%04x", v);
      const std::string newHex = state.colourHex.substr(0, 8) + std::string(hexBuf);
      return setMultipleDpsJson(std::string("{\"24\":\"") + newHex + "\"}", false, tick);
    }
    if (bulbType_ == BulbType::TypeA && state.colourHex.size() == 14) {
      uint32_t hhhh = 0;
      uint32_t ss = 0;
      if (!tuya::parseFixedHexSlice(state.colourHex.c_str(), 6, 4, hhhh) ||
          !tuya::parseFixedHexSlice(state.colourHex.c_str(), 10, 2, ss)) {
        return false;
      }
      const std::string newHex = tuya::hsvToHexV1(
          static_cast<double>(hhhh),
          (static_cast<double>(ss) * 100.0) / 255.0,
          static_cast<double>(pct));
      return setMultipleDpsJson(std::string("{\"5\":\"") + newHex + "\"}", false, tick);
    }
  }
  return false;
}

bool TuyaBulbClient::consumeUnsolicitedStatus() {
  const bool was = unsolicitedStatusPending_;
  unsolicitedStatusPending_ = false;
  return was;
}

bool TuyaBulbClient::consumeUnsolicitedPowerSample(bool& outIsOn) {
  if (!unsolicitedPowerPending_) {
    return false;
  }
  unsolicitedPowerPending_ = false;
  outIsOn = unsolicitedPowerIsOn_;
  return true;
}

bool TuyaBulbClient::consumeUnsolicitedVisualSample(ObservedBulbVisualState& outVisual) {
  if (!unsolicitedVisualPending_) {
    return false;
  }
  unsolicitedVisualPending_ = false;
  outVisual = unsolicitedVisual_;
  unsolicitedVisual_ = ObservedBulbVisualState{};
  return true;
}

bool TuyaBulbClient::setMultipleDpsJson(const std::string& dpsJsonObject,
                                        bool nowait,
                                        const PollCallback& tick) {
  OpScope scope(*this);
  const uint32_t connectMs = nowait ? FAST_CONNECT_TIMEOUT_MS : TCP_CONNECT_TIMEOUT_MS;
  if (!ensureSession(tick, false, connectMs)) {
    return false;
  }
  const int maxAttempts = nowait ? 1 : 2;
  for (int attempt = 0; attempt < maxAttempts; ++attempt) {
    uint32_t cmd = 0;
    const std::string payload =
        session_.buildControlPayloadJson(devId_.c_str(), currentTimestampSec(), dpsJsonObject, cmd);
    std::string respJson;
    if (sendAndMaybeReceive(
            cmd, payload, !nowait, false, respJson, tick, true, false, connectMs)) {
      if (respJson.empty()) {
        return true;
      }
      JsonDocument doc;
      if (deserializeJson(doc, respJson) != DeserializationError::Ok || !jsonHasTuyaError(doc)) {
        return true;
      }
      return false;
    }
    if (attempt + 1 < maxAttempts && !shouldAbort()) {
      disconnect();
      pacedDelay(80, tick, false);
      if (!ensureSession(tick, false, connectMs)) {
        return false;
      }
    }
  }
  return false;
}

bool TuyaBulbClient::turnOn(bool nowait, const PollCallback& tick) {
  const uint32_t connectMs = nowait ? FAST_CONNECT_TIMEOUT_MS : TCP_CONNECT_TIMEOUT_MS;
  if (!ensureSession(tick, false, connectMs)) {
    return false;
  }
  if (!nowait && bulbType_ == BulbType::Unknown) {
    JsonDocument doc;
    queryStatus(doc, tick, false);
  }
  const bool useDp1 = (bulbType_ == BulbType::TypeA || bulbType_ == BulbType::TypeC);
  const std::string dps = useDp1 ? "{\"1\":true}" : "{\"20\":true}";
  return setMultipleDpsJson(dps, nowait, tick);
}

bool TuyaBulbClient::turnOff(bool nowait, const PollCallback& tick) {
  const uint32_t connectMs = nowait ? FAST_CONNECT_TIMEOUT_MS : TCP_CONNECT_TIMEOUT_MS;
  if (!ensureSession(tick, false, connectMs)) {
    return false;
  }
  if (!nowait && bulbType_ == BulbType::Unknown) {
    JsonDocument doc;
    queryStatus(doc, tick, false);
  }
  const bool useDp1 = (bulbType_ == BulbType::TypeA || bulbType_ == BulbType::TypeC);
  const std::string dps = useDp1 ? "{\"1\":false}" : "{\"20\":false}";
  return setMultipleDpsJson(dps, nowait, tick);
}

bool TuyaBulbClient::setPowerFastConnected(bool on,
                                           uint32_t responseTimeoutMs,
                                           const PollCallback& tick) {
  OpScope scope(*this);
  if (!hasReadySession() || bulbType_ == BulbType::Unknown) {
    return false;
  }
  if (!drainPendingRx(millis())) {
    return false;
  }
  const bool useDp1 = (bulbType_ == BulbType::TypeA || bulbType_ == BulbType::TypeC);
  const char* dps = useDp1 ? (on ? "{\"1\":true}" : "{\"1\":false}")
                           : (on ? "{\"20\":true}" : "{\"20\":false}");
  uint32_t cmd = 0;
  const std::string payload =
      session_.buildControlPayloadJson(devId_.c_str(), currentTimestampSec(), dps, cmd);
  const uint32_t sentSeq = session_.seqno();
  std::vector<uint8_t> frame;
  if (!session_.encodeCommand(cmd, payload, frame) ||
      client_.write(frame.data(), frame.size()) != frame.size()) {
    disconnect();
    return false;
  }
  const uint32_t sentMs = millis();
  lastIoMs_ = sentMs;

  for (int i = 0; i < 8; ++i) {
    const uint32_t elapsed = static_cast<uint32_t>(millis() - sentMs);
    if (elapsed >= responseTimeoutMs) {
      break;
    }
    tuya::DecodedMessage msg;
    if (!readNextFrame(msg, responseTimeoutMs - elapsed, tick)) {
      break;
    }
    const uint32_t rxNow = millis();
    lastIoMs_ = rxNow;
    livePacer_.onFrameReceived(rxNow);
    if (msg.cmd == tuya::CMD_HEART_BEAT) {
      continue;
    }
    if (msg.cmd == tuya::CMD_CONTROL || msg.cmd == tuya::CMD_CONTROL_NEW) {
      if (msg.seqno != 0U && msg.seqno != sentSeq) {
        continue;
      }
      if (msg.hasRetcode && msg.retcode != 0U) {
        disconnect();
        return false;
      }
      if (msg.payload.empty()) {
        livePacer_.onReliableCompleted(rxNow);
        return true;
      }
      std::string respJson;
      if (session_.decodeJsonPayload(msg, respJson)) {
        if (respJson.empty()) {
          livePacer_.onReliableCompleted(rxNow);
          return true;
        }
        JsonDocument doc;
        if (deserializeJson(doc, respJson) != DeserializationError::Ok || !jsonHasTuyaError(doc)) {
          livePacer_.onReliableCompleted(rxNow);
          return true;
        }
      }
      disconnect();
      return false;
    }
    if (msg.cmd == tuya::CMD_STATUS) {
      if ((msg.hasRetcode && msg.retcode != 0U) || msg.payload.empty()) {
        continue;
      }
      std::string statusJson;
      if (!session_.decodeJsonPayload(msg, statusJson) || statusJson.empty()) {
        continue;
      }
      JsonDocument doc;
      if (deserializeJson(doc, statusJson) != DeserializationError::Ok || jsonHasTuyaError(doc)) {
        continue;
      }
      const JsonObjectConst statusDps = extractDpsObject(doc);
      if (statusDps.isNull()) {
        continue;
      }
      bool hasPowerDps = false;
      bool statusOn = false;
      BulbPowerBrightness statusSample;
      parseDpsSample(statusDps, hasPowerDps, statusOn, statusSample);
      if (hasPowerDps && statusOn != on) {
        // Stale pre-command CMD_STATUS already in flight before toggle: do not latch opposite power!
        continue;
      }
      unsolicitedStatusPending_ = true;
      recordIncomingDps(statusDps, hasPowerDps, statusOn);
      if (hasPowerDps && statusOn == on) {
        livePacer_.onReliableCompleted(rxNow);
        return true;
      }
      // In-flight CMD_STATUS from before command (!on) or non-power DPS update: keep waiting
      continue;
    }
  }
  disconnect();
  return false;
}

bool TuyaBulbClient::setHsv(double hueDeg,
                            double satPct,
                            double valPct,
                            bool nowait,
                            const PollCallback& tick) {
  const uint32_t connectMs = nowait ? FAST_CONNECT_TIMEOUT_MS : TCP_CONNECT_TIMEOUT_MS;
  if (!ensureSession(tick, false, connectMs)) {
    return false;
  }
  if (!nowait && bulbType_ == BulbType::Unknown) {
    JsonDocument doc;
    queryStatus(doc, tick, false);
  }
  if (bulbType_ == BulbType::TypeC) {
    const double clampedVal =
        std::isfinite(valPct) ? std::max(10.0, std::min(100.0, valPct)) : 70.0;
    return setWhite(static_cast<int>(std::llround(clampedVal)), 50, nowait, tick);
  }
  if (bulbType_ == BulbType::TypeA) {
    const std::string hex = tuya::hsvToHexV1(hueDeg, satPct, valPct);
    const std::string dps =
        std::string("{\"1\":true,\"2\":\"colour\",\"5\":\"") + hex + "\"}";
    return setMultipleDpsJson(dps, nowait, tick);
  }
  // Default to Type B (DP 20/21/24), standard for modern Wipro RGB+CCT bulbs
  const std::string hex = tuya::hsvToHexV2(hueDeg, satPct, valPct);
  const std::string dps =
      std::string("{\"20\":true,\"21\":\"colour\",\"24\":\"") + hex + "\"}";
  return setMultipleDpsJson(dps, nowait, tick);
}

bool TuyaBulbClient::setWhite(int brightnessPct,
                              int tempPct,
                              bool nowait,
                              const PollCallback& tick) {
  const uint32_t connectMs = nowait ? FAST_CONNECT_TIMEOUT_MS : TCP_CONNECT_TIMEOUT_MS;
  if (!ensureSession(tick, false, connectMs)) {
    return false;
  }
  if (!nowait && bulbType_ == BulbType::Unknown) {
    JsonDocument doc;
    queryStatus(doc, tick, false);
  }

  const int bPct = clampInt(brightnessPct, 10, 100);
  const int tPct = clampInt(tempPct, 0, 100);
  char dpsBuf[96];

  if (bulbType_ == BulbType::TypeA) {
    const int b = clampInt((255 * bPct) / 100, 25, 255);
    const int c = clampInt((255 * tPct) / 100, 0, 255);
    std::snprintf(dpsBuf, sizeof(dpsBuf), "{\"1\":true,\"2\":\"white\",\"3\":%d,\"4\":%d}", b, c);
    return setMultipleDpsJson(dpsBuf, nowait, tick);
  }
  if (bulbType_ == BulbType::TypeC) {
    const int b = clampInt((255 * bPct) / 100, 25, 255);
    std::snprintf(dpsBuf, sizeof(dpsBuf), "{\"1\":true,\"2\":%d}", b);
    return setMultipleDpsJson(dpsBuf, nowait, tick);
  }

  const int b = clampInt((1000 * bPct) / 100, 10, 1000);
  const int c = clampInt((1000 * tPct) / 100, 0, 1000);
  std::snprintf(dpsBuf, sizeof(dpsBuf),
                "{\"20\":true,\"21\":\"white\",\"22\":%d,\"23\":%d}", b, c);
  return setMultipleDpsJson(dpsBuf, nowait, tick);
}

bool TuyaBulbClient::buildSnapshot(const JsonDocument& statusDoc, BulbSnapshot& outSnap) {
  outSnap = BulbSnapshot{};
  const JsonObjectConst dps = extractDpsObject(statusDoc);
  if (dps.isNull()) {
    return false;
  }

  outSnap.valid = true;
  outSnap.type = bulbType_;
  if (dps["20"].is<bool>()) {
    outSnap.wasOn = dps["20"].as<bool>();
  } else if (dps["1"].is<bool>()) {
    outSnap.wasOn = dps["1"].as<bool>();
  } else {
    outSnap.wasOn = false;
  }

  const bool whiteModeB = dps["21"].is<const char*>() &&
                          std::strcmp(dps["21"].as<const char*>(), "white") == 0;
  const bool whiteModeA = dps["2"].is<const char*>() &&
                          std::strcmp(dps["2"].as<const char*>(), "white") == 0;

  JsonDocument fullDoc;
  JsonObject fullObj = fullDoc.to<JsonObject>();
  JsonDocument fbDoc;
  JsonObject fbObj = fbDoc.to<JsonObject>();
  JsonDocument nsDoc;
  JsonObject nsObj = nsDoc.to<JsonObject>();
  JsonDocument nsfDoc;
  JsonObject nsfObj = nsfDoc.to<JsonObject>();

  for (JsonPairConst kv : dps) {
    const char* key = kv.key().c_str();
    if (!key || key[0] == '\0' || kv.value().isNull()) {
      continue;
    }
    if (whiteModeB && std::strcmp(key, "24") == 0) {
      continue;
    }
    if (whiteModeA && std::strcmp(key, "5") == 0) {
      continue;
    }
    fullObj[key] = kv.value();
    const bool restorable = isRestorableKey(key);
    if (restorable) {
      fbObj[key] = kv.value();
    }
    if (!isSwitchKey(key)) {
      nsObj[key] = kv.value();
      if (restorable) {
        nsfObj[key] = kv.value();
      }
    }
  }

  serializeJson(fullDoc, outSnap.fullDpsJson);
  serializeJson(fbDoc, outSnap.fallbackDpsJson);
  serializeJson(nsDoc, outSnap.nonSwitchDpsJson);
  serializeJson(nsfDoc, outSnap.nonSwitchFallbackJson);
  return true;
}

bool TuyaBulbClient::restoreSnapshot(const BulbSnapshot& snap, const PollCallback& tick) {
  if (!snap.valid) {
    return true;
  }

  auto sendWithFallback = [&](const std::string& primary, const std::string& fallback) -> bool {
    if (primary.empty() || primary == "{}") {
      return true;
    }
    if (setMultipleDpsJson(primary, false, tick)) {
      return true;
    }
    if (fallback.empty() || fallback == "{}" || fallback == primary) {
      return false;
    }
    pacedDelay(MIN_ALERT_GAP_MS, tick, false);
    return setMultipleDpsJson(fallback, false, tick);
  };

  if (snap.wasOn) {
    return sendWithFallback(snap.fullDpsJson, snap.fallbackDpsJson);
  }

  bool okAttrs = true;
  if (!snap.nonSwitchDpsJson.empty() && snap.nonSwitchDpsJson != "{}") {
    okAttrs = sendWithFallback(snap.nonSwitchDpsJson, snap.nonSwitchFallbackJson);
    pacedDelay(MIN_ALERT_GAP_MS, tick, false);
  }
  const bool okOff = turnOff(false, tick);
  return okAttrs && okOff;
}

bool TuyaBulbClient::pacedDelay(uint32_t delayMs, const PollCallback& tick, bool honorDismiss) {
  const uint32_t start = millis();
  while (static_cast<uint32_t>(millis() - start) < delayMs) {
    if (honorDismiss && dismissRequested_.load()) {
      return false;
    }
    if (tick) {
      tick();
    }
    if (honorDismiss && dismissRequested_.load()) {
      return false;
    }
    const uint32_t elapsed = static_cast<uint32_t>(millis() - start);
    const uint32_t remaining = (elapsed < delayMs) ? (delayMs - elapsed) : 0;
    delay(std::min<uint32_t>(remaining, 20));
  }
  return !(honorDismiss && dismissRequested_.load());
}

void TuyaBulbClient::requestDismiss() {
  dismissRequested_.store(true);
}

void TuyaBulbClient::clearDismiss() {
  dismissRequested_.store(false);
}

bool TuyaBulbClient::playAlert(AlertKind kind,
                               const PollCallback& tick,
                               bool* outDismissed,
                               bool skipIfOff,
                               uint32_t durationOverrideMs,
                               const AbortCallback& skipRestoreOnDismissCb) {
  OpScope scope(*this);
  struct AlertPlayGuard {
    bool& flag;
    explicit AlertPlayGuard(bool& f) : flag(f) { flag = true; }
    ~AlertPlayGuard() { flag = false; }
  } alertGuard(inAlertPlay_);

  clearDismiss();
  if (outDismissed) {
    *outDismissed = false;
  }

  auto finishPreSnapshotDismiss = [&]() -> bool {
    const bool abortedMidIo = lastOpAborted_;
    inAlertPlay_ = false;
    lastOpAborted_ = false;
    if (outDismissed) {
      *outDismissed = true;
    }
    if (abortedMidIo) {
      disconnect();
    }
    clearDismiss();
    return false;
  };

  if (!ensureSession(tick, true)) {
    if (dismissRequested_.load()) {
      return finishPreSnapshotDismiss();
    }
    return false;
  }
  if (dismissRequested_.load()) {
    return finishPreSnapshotDismiss();
  }

  JsonDocument statusDoc;
  BulbSnapshot snap;
  if (queryStatus(statusDoc, tick) && !dismissRequested_.load()) {
    buildSnapshot(statusDoc, snap);
  }
  if (dismissRequested_.load()) {
    return finishPreSnapshotDismiss();
  }
  if (!snap.valid) {
    if (!pacedDelay(250UL, tick, true)) {
      return finishPreSnapshotDismiss();
    }
    statusDoc.clear();
    if (ensureSession(tick) && queryStatus(statusDoc, tick) && !dismissRequested_.load()) {
      buildSnapshot(statusDoc, snap);
    }
    if (dismissRequested_.load()) {
      return finishPreSnapshotDismiss();
    }
  }
  if (skipIfOff && (!snap.valid || !snap.wasOn)) {
    Serial.printf("[%s] Bulb already OFF or unreachable; skipping scheduled pattern.\n",
                  alertKindToString(kind));
    clearDismiss();
    return snap.valid;
  }
  if (!snap.valid) {
    Serial.println("[alert] Unable to snapshot prior bulb state; aborting alert.");
    clearDismiss();
    return false;
  }

  bool ok = true;
  bool bulbModified = false;
  if (kind == AlertKind::Police) {
    const uint32_t stepMs =
        std::max<uint32_t>(bulbcfg::kMidnightSiren.stepMs, MIN_ALERT_GAP_MS);
    const uint32_t configuredMs =
        static_cast<uint32_t>(bulbcfg::kMidnightSiren.durationSecs) * 1000UL;
    const uint32_t rawDurationMs =
        (durationOverrideMs > 0UL) ? durationOverrideMs : configuredMs;
    const uint32_t totalDurationMs =
        std::max<uint32_t>(stepMs, std::min<uint32_t>(rawDurationMs, 300000UL));
    const double primaryHue = static_cast<double>(bulbcfg::kMidnightSiren.primaryHueDeg);
    const double secondaryHue = static_cast<double>(bulbcfg::kMidnightSiren.secondaryHueDeg);
    const double satPct = static_cast<double>(bulbcfg::kMidnightSiren.satPct);
    const double valPct = static_cast<double>(bulbcfg::kMidnightSiren.brightnessPct);

    const uint32_t sirenStartMs = millis();
    if (snap.valid && !snap.wasOn && !dismissRequested_.load()) {
      bulbModified = true;
      ok = turnOn(false, tick);
      if (ok) {
        pacedDelay(MIN_ALERT_GAP_MS, tick, true);
      }
    }

    bool usePrimary = true;
    while (ok && !dismissRequested_.load() &&
           static_cast<uint32_t>(millis() - sirenStartMs) < totalDurationMs) {
      const double hue = usePrimary ? primaryHue : secondaryHue;
      usePrimary = !usePrimary;
      bulbModified = true;
      if (!setHsv(hue, satPct, valPct, false, tick)) {
        ok = false;
        break;
      }
      const uint32_t elapsed = static_cast<uint32_t>(millis() - sirenStartMs);
      if (elapsed >= totalDurationMs) {
        break;
      }
      const uint32_t remaining = totalDurationMs - elapsed;
      const uint32_t holdMs = std::min<uint32_t>(stepMs, remaining);
      if (!pacedDelay(holdMs, tick, true)) {
        break;
      }
    }
  } else {
    const bulbcfg::AlertPatternConfig& pat =
        bulbcfg::patternByIndex(static_cast<uint8_t>(kind));
    const double hueDeg = pat.hueDeg;
    const double satPct = pat.satPct;
    std::vector<AlertStep> steps;
    steps.reserve(static_cast<size_t>(pat.blinks) * (pat.doubleTap ? 4U : 2U));

    for (uint8_t i = 0; i < pat.blinks; ++i) {
      if (pat.doubleTap) {
        steps.push_back({pat.highPct, pat.onMs});
        steps.push_back({pat.lowPct, pat.offMs});
        steps.push_back({pat.highPct, pat.onMs});
        steps.push_back({pat.lowPct, pat.pauseMs});
      } else {
        steps.push_back({pat.highPct, pat.onMs});
        steps.push_back({pat.lowPct, pat.offMs});
      }
    }

    if (snap.valid && !snap.wasOn && !dismissRequested_.load()) {
      bulbModified = true;
      ok = turnOn(false, tick);
      if (ok) {
        pacedDelay(MIN_ALERT_GAP_MS, tick, true);
      }
    }

    if (ok) {
      for (const AlertStep& step : steps) {
        if (dismissRequested_.load()) {
          break;
        }
        bulbModified = true;
        if (!setHsv(hueDeg, satPct, step.valPct, false, tick)) {
          ok = false;
          break;
        }
        if (!pacedDelay(std::max<uint32_t>(step.holdMs, MIN_ALERT_GAP_MS), tick, true)) {
          break;
        }
      }
    }
  }

  const bool dismissed = dismissRequested_.load();
  const bool abortedMidIo = lastOpAborted_;
  inAlertPlay_ = false;
  lastOpAborted_ = false;
  if (outDismissed) {
    *outDismissed = dismissed;
  }

  const bool skipRestore =
      dismissed && (!bulbModified || (skipRestoreOnDismissCb && skipRestoreOnDismissCb()));
  if (skipRestore) {
    if (abortedMidIo || !ok) {
      disconnect();
    }
    clearDismiss();
    unsolicitedStatusPending_ = false;
    unsolicitedPowerPending_ = false;
    unsolicitedVisualPending_ = false;
    unsolicitedVisual_ = ObservedBulbVisualState{};
    return ok || dismissed;
  }

  // Close & allow clean reconnect before post-action if aborted or failed mid-frame
  if (dismissed || !ok) {
    disconnect();
  }
  pacedDelay(MIN_ALERT_GAP_MS, tick, false);

  bool postOk = true;
  if (kind == AlertKind::Sleep && !dismissed && ok &&
      bulbcfg::kSleepSchedule.postAction == bulbcfg::SleepPostAction::Dim) {
    postOk = setWhite(bulbcfg::kSleepSchedule.warmBrightnessPct,
                      bulbcfg::kSleepSchedule.warmTempPct,
                      false,
                      tick);
  } else if (kind == AlertKind::Sleep && !dismissed && ok &&
             bulbcfg::kSleepSchedule.postAction == bulbcfg::SleepPostAction::Off) {
    postOk = turnOff(false, tick);
  } else {
    postOk = restoreSnapshot(snap, tick);
  }
  clearDismiss();
  unsolicitedStatusPending_ = false;
  unsolicitedPowerPending_ = false;
  unsolicitedVisualPending_ = false;
  unsolicitedVisual_ = ObservedBulbVisualState{};
  return (ok || dismissed) && postOk;
}

void TuyaBulbClient::serviceKeepAlive(uint32_t nowMs) {
  if (!drainPendingRx(nowMs)) {
    return;
  }
  if (livePacer_.shouldForceReconnect(nowMs)) {
    disconnect();
    return;
  }

  // Tear down half-open socket if prior heartbeat went unanswered for >= 10s
  if (heartbeatPending_ && static_cast<int32_t>(nowMs - heartbeatSentMs_) >= 10000L) {
    disconnect();
    return;
  }

  // Send periodic Tuya heartbeat every 20s to prevent bulb idle TCP disconnect
  if (!heartbeatPending_ && static_cast<int32_t>(nowMs - lastIoMs_) >= 20000L) {
    uint32_t cmd = 0;
    const std::string hb = session_.buildHeartbeatPayloadJson(devId_.c_str(), cmd);
    std::vector<uint8_t> frame;
    if (session_.encodeCommand(cmd, hb, frame) &&
        client_.write(frame.data(), frame.size()) == frame.size()) {
      lastIoMs_ = nowMs;
      heartbeatPending_ = true;
      heartbeatSentMs_ = nowMs;
    } else {
      disconnect();
    }
  }
}
