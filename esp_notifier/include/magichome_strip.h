#pragma once

#ifdef ARDUINO
#include <Arduino.h>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>

#include "bulb_pacing_policy.h"
#include "magichome_protocol.h"

struct MagicHomeWiringHealNotice {
  bool mismatchAttempted = false;
  bool enteredCooldown = false;
  uint8_t observedWiringNum = 0U;
  uint8_t expectedWiringNum = 0U;
};

namespace magichome_detail {

constexpr const char kDiscoveryToken[] = "HF-A11ASSISTHREAD";
constexpr size_t kDiscoveryTokenLen = sizeof(kDiscoveryToken) - 1U;

inline bool isValidMac12Str(const std::string& s) {
  if (s.size() != 12U) {
    return false;
  }
  for (unsigned char c : s) {
    if (!std::isxdigit(c)) {
      return false;
    }
  }
  return true;
}

inline std::string normalizeUpperMacStr(const char* raw) {
  if (!raw) {
    return "";
  }
  std::string out(raw);
  for (char& ch : out) {
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  }
  return out;
}

}  // namespace magichome_detail

/**
 * Host-testable Magic Home (`AK001-ZJ21410`, TCP :5577 + UDP :48899) client state machine:
 *  - Single-socket `TCP_NODELAY` transaction pipeline: reuses one TCP :5577 connection for
 *    optional `0x71 0x23` power-on + `160ms` settle + `0x51`/`0x31` payload + adaptive fast
 *    `0x81` readback (`70ms` initial Party check, `90ms` OFF check, `150ms` RGB check), with
 *    automatic fallback if the peer closes mid-session and automatic power-on self-heal if an
 *    optimistic `ensurePowerOn == false` write finds `powerOn == false`.
 *  - Filters self-IP (`ip_ == localIp`) in `0ms` without TCP self-connect timeouts or accepting
 *    spoofed/loopback discovery replies.
 *  - Single-socket pipelined UDP :48899 MAC discovery: `150ms` broadcast pass followed by two
 *    `< 10`-host ARP-table-safe micro-batches (`.10..16`, then `.17..20, .2..5`) with immediate
 *    early-exit on first matching MAC reply (`~15-200ms` typical, `~410ms` offline cap vs `2.02s`).
 *  - Gesture priority mode (`setGesturePriority(true)`): exempts user gestures from knob-active
 *    suppression and `2m..15m` background `DiscoveryCooldownGuard` lockouts while enforcing a
 *    `6s` anti-flood floor across consecutive failed scans, plus lock-free cross-core Wi-Fi
 *    reconnect cooldown resets (`requestDiscoveryCooldownReset()`).
 */
template <typename Transport>
class MagicHomeStripClientBase {
 public:
  using PollCallback = std::function<void()>;
  using AbortCallback = std::function<bool()>;
  using UserActivityCallback = std::function<bool()>;
  using WiringHealNotice = MagicHomeWiringHealNotice;

  static constexpr uint16_t kTcpPort = 5577;
  static constexpr uint16_t kUdpDiscoveryPort = 48899;
  static constexpr uint32_t kTcpConnectTimeoutMs = 650;
  static constexpr uint32_t kGestureFastConnectTimeoutMs = 300;
  static constexpr uint32_t kTcpReadTimeoutMs = 800;
  static constexpr uint32_t kSameSocketStatusTimeoutMs = 350;
  static constexpr uint32_t kPowerSettleMs = 280;
  static constexpr uint32_t kSameSocketPowerSettleMs = 160;
  static constexpr uint32_t kPartyInitialSettleMs = 70;
  static constexpr uint32_t kRgbInitialSettleMs = 150;
  static constexpr uint32_t kOffInitialSettleMs = 90;
  static constexpr uint32_t kColorSettleMs = 450;
  static constexpr uint32_t kOffSettleMs = 450;
  static constexpr uint32_t kFadeRetrySettleMs = 400;
  static constexpr uint32_t kUdpBroadcastWaitMs = 150;
  static constexpr uint32_t kUdpBatch1WaitMs = 90;
  static constexpr uint32_t kUdpBatch2WaitMs = 140;
  static constexpr uint32_t kWiringSettleTimeoutMs = 6000;
  static constexpr uint32_t kWiringPollIntervalMs = 250;
  static constexpr uint8_t kMaxWiringHealFailures = 2U;
  static constexpr uint32_t kWiringHealCooldownMs = 1800000UL;

  Transport& transport() { return transport_; }
  const Transport& transport() const { return transport_; }

  void configureCstr(const char* ip, const char* mac, uint8_t expectedWiringNum = 0U) {
    transport_.tcpClose();
    ip_ = ip ? ip : "";
    mac_ = magichome_detail::normalizeUpperMacStr(mac);
    expectedWiringNum_ = (expectedWiringNum <= 3U) ? expectedWiringNum : 0U;
    wiringHealFailures_ = 0U;
    wiringHealCooldownActive_ = false;
    wiringHealCooldownStartMs_ = 0UL;
    wiringNotice_ = WiringHealNotice{};
    pendingDiscoveryReset_.store(false, std::memory_order_relaxed);
    discoveryGuard_.reset();
  }

  void setAbortCallback(AbortCallback cb) { abortCb_ = std::move(cb); }
  void setUserActivityCallback(UserActivityCallback cb) { userActiveCb_ = std::move(cb); }
  void setGesturePriority(bool active) {
    gesturePriority_.store(active, std::memory_order_relaxed);
  }
  bool isGesturePriority() const {
    return gesturePriority_.load(std::memory_order_relaxed);
  }
  void requestDiscoveryCooldownReset() {
    pendingDiscoveryReset_.store(true, std::memory_order_relaxed);
  }
  void clearAborted() {
    lastOpAborted_ = false;
    lastOpFrameTransmitted_ = false;
  }
  bool wasAborted() const { return lastOpAborted_; }
  bool wasFrameTransmitted() const { return lastOpFrameTransmitted_; }

  WiringHealNotice consumeWiringHealNotice() {
    const WiringHealNotice out = wiringNotice_;
    wiringNotice_ = WiringHealNotice{};
    return out;
  }

  bool isConfigured() const {
    if (!mac_.empty() && !magichome_detail::isValidMac12Str(mac_)) {
      return false;
    }
    return !ip_.empty() || magichome_detail::isValidMac12Str(mac_);
  }

  const std::string& ipStr() const { return ip_; }
  const std::string& macStr() const { return mac_; }
  uint8_t expectedWiringNum() const { return expectedWiringNum_; }
  const notifier::DiscoveryCooldownGuard& discoveryGuard() const { return discoveryGuard_; }

  bool discoverIpByMac(const PollCallback& tick = nullptr, bool force = false) {
    OpScope scope(*this);
    consumePendingDiscoveryReset();
    const bool gesturePrio = isGesturePriority();
    if (!transport_.isWifiConnected() || (!force && shouldAbort())) {
      return false;
    }
    if (!mac_.empty() && !magichome_detail::isValidMac12Str(mac_)) {
      return false;
    }
    const bool interactiveBusy = shouldAbort() || (!gesturePrio && isUserActivityActive());
    if (!force &&
        !discoveryGuard_.canAttempt(transport_.millis(), interactiveBusy, false, gesturePrio)) {
      return false;
    }
    if (!transport_.udpBegin()) {
      return false;
    }
    UdpCloseGuard udpGuard(transport_);

    uint8_t localIp[4]{};
    const bool hasLocal = transport_.getLocalIp(localIp) && (localIp[0] != 0U);

    auto tryReceiveMatch = [&](std::string& outIp) -> bool {
      for (uint8_t drain = 0U; drain < 16U; ++drain) {
        uint8_t buf[128];
        uint8_t remoteIp[4]{};
        const int n = transport_.udpReadPacket(buf, sizeof(buf) - 1U, remoteIp);
        if (n <= 0) {
          break;
        }
        buf[n] = '\0';
        char foundIp[16];
        char foundMac[13];
        if (!magichome::parseDiscoveryReply(
                reinterpret_cast<const char*>(buf),
                foundIp,
                sizeof(foundIp),
                foundMac,
                sizeof(foundMac))) {
          continue;
        }
        uint8_t parsedOctets[4]{};
        if (!magichome::parseIpv4Octets(foundIp, parsedOctets) ||
            std::memcmp(parsedOctets, remoteIp, 4U) != 0) {
          continue;
        }
        if (hasLocal && std::memcmp(parsedOctets, localIp, 4U) == 0) {
          continue;
        }
        if (mac_.empty() || std::strcmp(foundMac, mac_.c_str()) == 0) {
          outIp.assign(foundIp);
          return true;
        }
      }
      return false;
    };

    auto pollWindow = [&](uint32_t waitMs, std::string& outIp) -> bool {
      const uint32_t startMs = transport_.millis();
      for (;;) {
        if (tick) {
          tick();
        }
        if (!force && (shouldAbort() || (!gesturePrio && isUserActivityActive()))) {
          return false;
        }
        if (tryReceiveMatch(outIp)) {
          return true;
        }
        const uint32_t elapsed = static_cast<uint32_t>(transport_.millis() - startMs);
        if (elapsed >= waitMs) {
          break;
        }
        const uint32_t step = std::min<uint32_t>(waitMs - elapsed, 4UL);
        transport_.delayMs(step);
      }
      return false;
    };

    std::string foundIp;
    uint8_t bcastIp[4] = {255U, 255U, 255U, 255U};
    (void)transport_.getBroadcastIp(bcastIp);
    if (transport_.udpSend(bcastIp,
                           kUdpDiscoveryPort,
                           reinterpret_cast<const uint8_t*>(magichome_detail::kDiscoveryToken),
                           magichome_detail::kDiscoveryTokenLen)) {
      if (pollWindow(kUdpBroadcastWaitMs, foundIp)) {
        ip_ = foundIp;
        discoveryGuard_.recordAttempt(transport_.millis(), true);
        return true;
      }
    }

    // ARP-table-safe micro-batched unicast fallback (< 10 hosts per batch prevents lwIP ARP
    // queue eviction while sharing one UDP receive socket for ~410ms worst-case offline scan).
    const uint8_t net0 = hasLocal ? localIp[0] : 192U;
    const uint8_t net1 = hasLocal ? localIp[1] : 168U;
    const uint8_t net2 = hasLocal ? localIp[2] : 4U;
    const uint8_t selfHost = hasLocal ? localIp[3] : 0U;

    auto sendUnicastBatch = [&](const uint8_t* hosts,
                                size_t hostCount,
                                uint32_t batchWaitMs) -> bool {
      for (size_t idx = 0U; idx < hostCount; ++idx) {
        if (tick) {
          tick();
        }
        if (!force && (shouldAbort() || (!gesturePrio && isUserActivityActive()))) {
          return false;
        }
        if (tryReceiveMatch(foundIp)) {
          return true;
        }
        const uint8_t h = hosts[idx];
        if (h == selfHost) {
          continue;
        }
        const uint8_t cand[4] = {net0, net1, net2, h};
        (void)transport_.udpSend(
            cand,
            kUdpDiscoveryPort,
            reinterpret_cast<const uint8_t*>(magichome_detail::kDiscoveryToken),
            magichome_detail::kDiscoveryTokenLen);
        transport_.delayMs(2UL);
        if (tryReceiveMatch(foundIp)) {
          return true;
        }
      }
      return pollWindow(batchWaitMs, foundIp);
    };

    static constexpr uint8_t kBatch1Hosts[] = {10, 11, 12, 13, 14, 15, 16};
    static constexpr uint8_t kBatch2Hosts[] = {17, 18, 19, 20, 2, 3, 4, 5};
    if (sendUnicastBatch(kBatch1Hosts, sizeof(kBatch1Hosts), kUdpBatch1WaitMs) ||
        sendUnicastBatch(kBatch2Hosts, sizeof(kBatch2Hosts), kUdpBatch2WaitMs)) {
      ip_ = foundIp;
      discoveryGuard_.recordAttempt(transport_.millis(), true);
      return true;
    }

    if (force || gesturePrio || (!shouldAbort() && !isUserActivityActive())) {
      discoveryGuard_.recordAttempt(transport_.millis(), false);
    }
    return false;
  }

  bool queryStatus(magichome::StripStatus& outStatus, const PollCallback& tick = nullptr) {
    OpScope scope(*this);
    TcpCloseGuard closeGuard(transport_);
    outStatus = magichome::StripStatus{};
    if (!connectTargetSocket(tick)) {
      return false;
    }
    return queryStatusOnOpenOrFreshSocket(outStatus, kTcpReadTimeoutMs, tick);
  }

  bool turnOn(const PollCallback& tick = nullptr) {
    OpScope scope(*this);
    TcpCloseGuard closeGuard(transport_);
    if (!connectTargetSocket(tick)) {
      return false;
    }
    uint8_t pkt[4];
    const size_t len = magichome::buildPowerPacket(true, pkt);
    if (!writeToOpenOrFreshSocket(pkt, len, tick)) {
      return false;
    }
    lastOpFrameTransmitted_ = true;
    return true;
  }

  bool turnOff(const PollCallback& tick = nullptr) {
    OpScope scope(*this);
    TcpCloseGuard closeGuard(transport_);
    return turnOffOnOpenSocket(tick);
  }

  bool setWiring(uint8_t wiringNum,
                 const PollCallback& tick = nullptr,
                 magichome::StripStatus* outSettledStatus = nullptr) {
    OpScope scope(*this);
    TcpCloseGuard closeGuard(transport_);
    if (outSettledStatus) {
      *outSettledStatus = magichome::StripStatus{};
    }
    if (!isConfigured() || !transport_.isWifiConnected() || wiringNum < 1U || wiringNum > 3U) {
      return false;
    }
    if (!connectTargetSocket(tick)) {
      return false;
    }
    uint8_t pkt[5];
    const size_t len = magichome::buildWiringPacket(wiringNum, pkt);
    if (len == 0U || !writeToOpenOrFreshSocket(pkt, len, tick)) {
      return false;
    }
    lastOpFrameTransmitted_ = true;
    transport_.tcpClose();
    pacedDelay(350UL, tick);
    magichome::StripStatus settled{};
    if (!waitForWiringTransitionToSettle(wiringNum, settled, tick)) {
      return false;
    }
    wiringHealFailures_ = 0U;
    wiringHealCooldownActive_ = false;
    wiringHealCooldownStartMs_ = 0UL;
    if (outSettledStatus) {
      *outSettledStatus = settled;
    }
    return true;
  }

  bool setRgb(uint8_t r,
              uint8_t g,
              uint8_t b,
              bool ensurePowerOn = true,
              const PollCallback& tick = nullptr) {
    OpScope scope(*this);
    TcpCloseGuard closeGuard(transport_);
    uint8_t rgbPkt[9];
    const size_t rgbLen =
        magichome::buildRgbPacket(r, g, b, magichome::RgbFrameKind::Bytes8, rgbPkt);
    magichome::StripStatus st{};
    bool wiringHealInCooldown = false;
    if (!applyFrameWithReconcile(
            rgbPkt, rgbLen, ensurePowerOn, kRgbInitialSettleMs, st, wiringHealInCooldown, tick)) {
      return false;
    }
    static constexpr uint32_t kRgbFollowupMs[2] = {220UL, 320UL};
    bool powerOnRetried = false;
    for (size_t idx = 0U;
         idx < 2U && st.powerOn && !magichome::isWiringTransitionActive(st) &&
         (st.mode != magichome::kModeStaticColor || st.r != r || st.g != g || st.b != b);
         ++idx) {
      pacedDelay(kRgbFollowupMs[idx], tick);
      if (shouldAbort()) {
        return false;
      }
      if (!powerOnRetried && ensurePowerOn &&
          (st.mode != magichome::kModeStaticColor || idx == 1U)) {
        // Self-heal on the same socket if controller ignored 0x31 during 160ms power-on boot.
        powerOnRetried = true;
        if (!writeToOpenOrFreshSocket(rgbPkt, rgbLen, tick)) {
          return false;
        }
        lastOpFrameTransmitted_ = true;
        pacedDelay(kRgbInitialSettleMs, tick);
        if (shouldAbort()) {
          return false;
        }
      }
      if (!queryStatusOnOpenOrFreshSocket(st, kSameSocketStatusTimeoutMs, tick)) {
        return false;
      }
    }
    return st.powerOn && !magichome::isWiringTransitionActive(st) &&
           st.r == r && st.g == g && st.b == b &&
           (expectedWiringNum_ == 0U || wiringHealInCooldown ||
            st.wiringNum == expectedWiringNum_);
  }

  bool setCustomPattern(const uint8_t* rgbTriplets,
                        size_t colorCount,
                        uint8_t speedDelay,
                        uint8_t transitionCode,
                        bool ensurePowerOn = true,
                        const PollCallback& tick = nullptr) {
    OpScope scope(*this);
    TcpCloseGuard closeGuard(transport_);
    return setCustomPatternOnOpenSocket(
        rgbTriplets, colorCount, speedDelay, transitionCode, ensurePowerOn, tick);
  }

  bool toggleCustomPattern(const uint8_t* rgbTriplets,
                           size_t colorCount,
                           uint8_t speedDelay,
                           uint8_t transitionCode,
                           bool& outTargetResolved,
                           bool& outResolvedPartyOn,
                           const std::function<void(bool)>& onTargetResolved = nullptr,
                           const PollCallback& tick = nullptr) {
    OpScope scope(*this);
    TcpCloseGuard closeGuard(transport_);
    outTargetResolved = false;
    outResolvedPartyOn = false;
    if (!connectTargetSocket(tick)) {
      return false;
    }
    magichome::StripStatus hw{};
    if (!queryStatusOnOpenOrFreshSocket(hw, kTcpReadTimeoutMs, tick) || !hw.valid) {
      return false;
    }
    const bool hwIsParty = hw.powerOn && (hw.mode == magichome::kModeCustomPattern);
    const bool wantParty = !hwIsParty;
    const bool alreadyConfirmedOn = hw.powerOn && !magichome::isWiringTransitionActive(hw);
    outTargetResolved = true;
    outResolvedPartyOn = wantParty;
    if (onTargetResolved) {
      onTargetResolved(wantParty);
    }
    if (shouldAbort()) {
      return false;
    }
    if (wantParty) {
      return setCustomPatternOnOpenSocket(
          rgbTriplets, colorCount, speedDelay, transitionCode, !alreadyConfirmedOn, tick);
    }
    return turnOffOnOpenSocket(tick);
  }

 private:
  struct OpScope {
    MagicHomeStripClientBase& self;
    explicit OpScope(MagicHomeStripClientBase& s) : self(s) {
      if (self.opDepth_++ == 0U) {
        self.lastOpAborted_ = false;
        self.lastOpFrameTransmitted_ = false;
      }
    }
    ~OpScope() { --self.opDepth_; }
  };

  struct TcpCloseGuard {
    Transport& t;
    explicit TcpCloseGuard(Transport& tr) : t(tr) {}
    ~TcpCloseGuard() { t.tcpClose(); }
  };

  struct UdpCloseGuard {
    Transport& t;
    explicit UdpCloseGuard(Transport& tr) : t(tr) {}
    ~UdpCloseGuard() { t.udpStop(); }
  };

  void consumePendingDiscoveryReset() {
    if (pendingDiscoveryReset_.exchange(false, std::memory_order_relaxed)) {
      discoveryGuard_.reset();
    }
  }

  bool isSelfIpv4Octets(const uint8_t cand[4]) const {
    uint8_t local[4]{};
    if (!transport_.getLocalIp(local) || local[0] == 0U) {
      return false;
    }
    return std::memcmp(cand, local, 4U) == 0;
  }

  bool tcpConnectOnceToIpStr(const char* hostIp,
                             const PollCallback& tick,
                             uint32_t timeoutMs = kTcpConnectTimeoutMs) {
    if (!hostIp || hostIp[0] == '\0' || shouldAbort()) {
      return false;
    }
    uint8_t octets[4]{};
    if (!magichome::parseIpv4Octets(hostIp, octets) || isSelfIpv4Octets(octets)) {
      return false;
    }
    transport_.tcpClose();
    if (tick) {
      tick();
    }
    if (!transport_.tcpConnect(octets, kTcpPort, timeoutMs)) {
      transport_.tcpClose();
      return false;
    }
    if (shouldAbort()) {
      transport_.tcpClose();
      return false;
    }
    return true;
  }

  bool connectTargetSocket(const PollCallback& tick) {
    consumePendingDiscoveryReset();
    if (!isConfigured() || !transport_.isWifiConnected() || shouldAbort()) {
      return false;
    }
    if (transport_.tcpIsOpen() && !ip_.empty()) {
      uint8_t cur[4]{};
      if (magichome::parseIpv4Octets(ip_.c_str(), cur) && !isSelfIpv4Octets(cur)) {
        return true;
      }
      transport_.tcpClose();
    }

    const bool gesturePrio = isGesturePriority();
    uint8_t savedOctets[4]{};
    const bool hasUsableSavedIp =
        !ip_.empty() && magichome::parseIpv4Octets(ip_.c_str(), savedOctets) &&
        !isSelfIpv4Octets(savedOctets);
    if (hasUsableSavedIp) {
      if (gesturePrio) {
        // Fast 300ms LAN probe on saved IP: if DHCP shifted the strip IP, launch UDP MAC
        // discovery immediately instead of stalling 2 x 650ms + 90ms (1.39s) on a dead IP!
        if (tcpConnectOnceToIpStr(ip_.c_str(), tick, kGestureFastConnectTimeoutMs)) {
          discoveryGuard_.clearDiscoveryNeeded();
          return true;
        }
        if (shouldAbort()) {
          return false;
        }
        discoveryGuard_.markDiscoveryNeeded();
        if (!mac_.empty() &&
            discoveryGuard_.canAttempt(transport_.millis(), shouldAbort(), false, true)) {
          const std::string prevIp = ip_;
          if (discoverIpByMac(tick, false)) {
            return tcpConnectOnceToIpStr(ip_.c_str(), tick, kTcpConnectTimeoutMs);
          }
          if (shouldAbort()) {
            return false;
          }
          return tcpConnectOnceToIpStr(prevIp.c_str(), tick, kGestureFastConnectTimeoutMs);
        }
        pacedDelay(60UL, tick);
        if (shouldAbort()) {
          return false;
        }
        if (tcpConnectOnceToIpStr(ip_.c_str(), tick, kGestureFastConnectTimeoutMs)) {
          discoveryGuard_.clearDiscoveryNeeded();
          return true;
        }
        return false;
      }

      for (int att = 0; att < 2; ++att) {
        if (shouldAbort()) {
          return false;
        }
        if (tcpConnectOnceToIpStr(ip_.c_str(), tick, kTcpConnectTimeoutMs)) {
          discoveryGuard_.clearDiscoveryNeeded();
          return true;
        }
        if (att == 0 && !shouldAbort()) {
          pacedDelay(90UL, tick);
        }
      }
    }

    discoveryGuard_.markDiscoveryNeeded();
    const bool interactiveBusy = shouldAbort() || (!gesturePrio && isUserActivityActive());
    if (shouldAbort() ||
        !discoveryGuard_.canAttempt(transport_.millis(), interactiveBusy, false, gesturePrio)) {
      return false;
    }
    if (!discoverIpByMac(tick, false)) {
      return false;
    }
    return tcpConnectOnceToIpStr(ip_.c_str(), tick, kTcpConnectTimeoutMs);
  }

  bool writeToOpenOrFreshSocket(const uint8_t* frame, size_t len, const PollCallback& tick) {
    if (!frame || len == 0U || shouldAbort()) {
      return false;
    }
    if (!transport_.tcpIsOpen() && !connectTargetSocket(tick)) {
      return false;
    }
    if (transport_.tcpWrite(frame, len) == len) {
      if (tick) {
        tick();
      }
      return true;
    }
    transport_.tcpClose();
    if (shouldAbort() || !connectTargetSocket(tick)) {
      return false;
    }
    if (transport_.tcpWrite(frame, len) != len) {
      transport_.tcpClose();
      return false;
    }
    if (tick) {
      tick();
    }
    return true;
  }

  void drainPendingTcpBytes(size_t maxBytes = magichome::kMaxStatusStreamScanBytes) {
    size_t drained = 0U;
    while (drained < maxBytes && transport_.tcpAvailable() > 0) {
      if (transport_.tcpReadByte() < 0) {
        break;
      }
      ++drained;
    }
  }

  bool readStatusReplyFromOpenSocket(magichome::StripStatus& outStatus,
                                     uint32_t timeoutMs,
                                     const PollCallback& tick,
                                     bool& outPeerClosed) {
    outStatus = magichome::StripStatus{};
    outPeerClosed = false;
    uint8_t rx[magichome::kMaxStatusStreamScanBytes]{};
    size_t rxLen = 0U;
    magichome::StripStatus parsed{};
    const uint32_t startMs = transport_.millis();

    while (rxLen < sizeof(rx) &&
           static_cast<uint32_t>(transport_.millis() - startMs) < timeoutMs) {
      if (tick) {
        tick();
      }
      if (shouldAbort()) {
        return false;
      }
      bool readAny = false;
      while (transport_.tcpAvailable() > 0 && rxLen < sizeof(rx)) {
        const int b = transport_.tcpReadByte();
        if (b < 0) {
          break;
        }
        rx[rxLen++] = static_cast<uint8_t>(b);
        readAny = true;
        if (rxLen >= magichome::kStatusFrameLen &&
            magichome::findStatusResponseInStream(rx, rxLen, parsed)) {
          outStatus = parsed;
          return true;
        }
      }
      if (rxLen >= sizeof(rx)) {
        break;
      }
      if (!transport_.tcpIsOpen() && transport_.tcpAvailable() <= 0) {
        outPeerClosed = true;
        break;
      }
      if (!readAny) {
        const uint32_t elapsed = static_cast<uint32_t>(transport_.millis() - startMs);
        if (elapsed >= timeoutMs) {
          break;
        }
        transport_.delayMs(std::min<uint32_t>(timeoutMs - elapsed, 4UL));
      }
    }
    return false;
  }

  bool queryStatusOnOpenOrFreshSocket(magichome::StripStatus& outStatus,
                                      uint32_t openWaitMs,
                                      const PollCallback& tick) {
    outStatus = magichome::StripStatus{};
    uint8_t qPkt[4];
    const size_t qLen = magichome::buildStatusQuery(qPkt);

    if (transport_.tcpIsOpen()) {
      drainPendingTcpBytes();
      if (transport_.tcpIsOpen() && transport_.tcpWrite(qPkt, qLen) == qLen) {
        bool peerClosed = false;
        if (readStatusReplyFromOpenSocket(outStatus, openWaitMs, tick, peerClosed)) {
          return true;
        }
        transport_.tcpClose();
        if (shouldAbort() || !peerClosed) {
          return false;
        }
      } else {
        transport_.tcpClose();
      }
    }

    if (shouldAbort() || !connectTargetSocket(tick)) {
      return false;
    }
    if (transport_.tcpWrite(qPkt, qLen) != qLen) {
      transport_.tcpClose();
      return false;
    }
    bool unusedClosed = false;
    return readStatusReplyFromOpenSocket(outStatus, kTcpReadTimeoutMs, tick, unusedClosed);
  }

  bool waitForWiringTransitionToSettle(uint8_t requiredWiringNum,
                                       magichome::StripStatus& outStatus,
                                       const PollCallback& tick) {
    outStatus = magichome::StripStatus{};
    const uint32_t startMs = transport_.millis();
    while (!shouldAbort()) {
      magichome::StripStatus st{};
      if (queryStatus(st, tick)) {
        const bool wiringOk = (requiredWiringNum == 0U) || (st.wiringNum == requiredWiringNum);
        if (wiringOk && !magichome::isWiringTransitionActive(st)) {
          outStatus = st;
          return true;
        }
      }
      if (shouldAbort() ||
          static_cast<uint32_t>(transport_.millis() - startMs) >= kWiringSettleTimeoutMs) {
        return false;
      }
      pacedDelay(kWiringPollIntervalMs, tick);
    }
    return false;
  }

  bool reconcileWiringAndTransition(magichome::StripStatus& st,
                                    bool& outWiringHealInCooldown,
                                    bool& outNeedsReapply,
                                    bool& outSettledPowerOn,
                                    const PollCallback& tick) {
    outWiringHealInCooldown = false;
    outNeedsReapply = false;
    outSettledPowerOn = st.powerOn;
    magichome::StripStatus settled{};
    if (expectedWiringNum_ >= 1U && expectedWiringNum_ <= 3U) {
      if (st.wiringNum == expectedWiringNum_) {
        wiringHealFailures_ = 0U;
        wiringHealCooldownActive_ = false;
        wiringHealCooldownStartMs_ = 0UL;
      } else {
        const uint32_t nowMs = transport_.millis();
        if (wiringHealCooldownActive_ &&
            static_cast<uint32_t>(nowMs - wiringHealCooldownStartMs_) >= kWiringHealCooldownMs) {
          wiringHealCooldownActive_ = false;
          wiringHealFailures_ = 0U;
        }
        outWiringHealInCooldown = wiringHealCooldownActive_;
        if (!outWiringHealInCooldown) {
          wiringNotice_.mismatchAttempted = true;
          wiringNotice_.observedWiringNum = st.wiringNum;
          wiringNotice_.expectedWiringNum = expectedWiringNum_;
          transport_.tcpClose();
          if (!setWiring(expectedWiringNum_, tick, &settled)) {
            if (!shouldAbort()) {
              if (wiringHealFailures_ < 255U) {
                ++wiringHealFailures_;
              }
              if (wiringHealFailures_ >= kMaxWiringHealFailures) {
                wiringHealCooldownActive_ = true;
                wiringHealCooldownStartMs_ = transport_.millis();
                wiringNotice_.enteredCooldown = true;
              }
            }
            return false;
          }
          outNeedsReapply = true;
          outSettledPowerOn = settled.powerOn;
        }
      }
    }
    if (!outNeedsReapply && magichome::isWiringTransitionActive(st)) {
      // 0x62 triggers an internal ~3.7s mode=0x5E flash ending in static white; wait before re-applying.
      transport_.tcpClose();
      const uint8_t waitWiring = outWiringHealInCooldown ? 0U : expectedWiringNum_;
      if (!waitForWiringTransitionToSettle(waitWiring, settled, tick)) {
        return false;
      }
      outNeedsReapply = true;
      outSettledPowerOn = settled.powerOn;
    }
    return true;
  }

  bool sendPowerAndPayloadOnOpenSocket(const uint8_t* pkt,
                                       size_t pktLen,
                                       bool sendPowerOnFirst,
                                       const PollCallback& tick) {
    if (!connectTargetSocket(tick)) {
      return false;
    }
    if (sendPowerOnFirst) {
      uint8_t onPkt[4];
      const size_t onLen = magichome::buildPowerPacket(true, onPkt);
      if (!writeToOpenOrFreshSocket(onPkt, onLen, tick)) {
        return false;
      }
      lastOpFrameTransmitted_ = true;
      pacedDelay(kSameSocketPowerSettleMs, tick);
      if (shouldAbort()) {
        return false;
      }
    }
    if (!writeToOpenOrFreshSocket(pkt, pktLen, tick)) {
      return false;
    }
    lastOpFrameTransmitted_ = true;
    return true;
  }

  bool turnOffOnOpenSocket(const PollCallback& tick) {
    if (!connectTargetSocket(tick)) {
      return false;
    }
    uint8_t pkt[4];
    const size_t len = magichome::buildPowerPacket(false, pkt);
    if (!writeToOpenOrFreshSocket(pkt, len, tick)) {
      return false;
    }
    lastOpFrameTransmitted_ = true;

    static constexpr uint32_t kOffSettlesMs[3] = {kOffInitialSettleMs, 160UL, 250UL};
    magichome::StripStatus st{};
    for (size_t pollIdx = 0U; pollIdx < 3U; ++pollIdx) {
      pacedDelay(kOffSettlesMs[pollIdx], tick);
      if (shouldAbort()) {
        return false;
      }
      if (!queryStatusOnOpenOrFreshSocket(st, kSameSocketStatusTimeoutMs, tick)) {
        return false;
      }
      if (!st.powerOn) {
        return true;
      }
    }
    return !st.powerOn;
  }

  bool setCustomPatternOnOpenSocket(const uint8_t* rgbTriplets,
                                    size_t colorCount,
                                    uint8_t speedDelay,
                                    uint8_t transitionCode,
                                    bool ensurePowerOn,
                                    const PollCallback& tick) {
    uint8_t patPkt[magichome::kCustomPatternPacketLen];
    const size_t patLen = magichome::buildCustomPatternPacket(
        rgbTriplets, colorCount, speedDelay, transitionCode, patPkt);
    if (patLen == 0U) {
      return false;
    }
    magichome::StripStatus st{};
    bool wiringHealInCooldown = false;
    if (!applyFrameWithReconcile(
            patPkt, patLen, ensurePowerOn, kPartyInitialSettleMs, st, wiringHealInCooldown, tick)) {
      return false;
    }
    static constexpr uint32_t kPartyFollowupMs[2] = {140UL, 240UL};
    bool powerOnRetried = false;
    for (size_t idx = 0U;
         idx < 2U && st.powerOn && !magichome::isWiringTransitionActive(st) &&
         (st.mode != magichome::kModeCustomPattern || st.speed != speedDelay);
         ++idx) {
      pacedDelay(kPartyFollowupMs[idx], tick);
      if (shouldAbort()) {
        return false;
      }
      if (!powerOnRetried && ensurePowerOn) {
        // Self-heal in-place on the open socket if controller ignored 0x51 during 160ms power-on boot.
        powerOnRetried = true;
        if (!writeToOpenOrFreshSocket(patPkt, patLen, tick)) {
          return false;
        }
        lastOpFrameTransmitted_ = true;
        pacedDelay(kPartyInitialSettleMs, tick);
        if (shouldAbort()) {
          return false;
        }
      }
      if (!queryStatusOnOpenOrFreshSocket(st, kSameSocketStatusTimeoutMs, tick)) {
        return false;
      }
    }
    return st.powerOn && !magichome::isWiringTransitionActive(st) &&
           st.mode == magichome::kModeCustomPattern && st.speed == speedDelay &&
           (expectedWiringNum_ == 0U || wiringHealInCooldown ||
            st.wiringNum == expectedWiringNum_);
  }

  bool applyFrameWithReconcile(const uint8_t* pkt,
                               size_t pktLen,
                               bool ensurePowerOn,
                               uint32_t initialSettleMs,
                               magichome::StripStatus& outStatus,
                               bool& outWiringHealInCooldown,
                               const PollCallback& tick) {
    outStatus = magichome::StripStatus{};
    outWiringHealInCooldown = false;
    if (!isConfigured() || !transport_.isWifiConnected() || !pkt || pktLen == 0U) {
      return false;
    }
    if (!sendPowerAndPayloadOnOpenSocket(pkt, pktLen, ensurePowerOn, tick)) {
      return false;
    }
    pacedDelay(initialSettleMs, tick);
    if (shouldAbort() ||
        !queryStatusOnOpenOrFreshSocket(outStatus, kSameSocketStatusTimeoutMs, tick)) {
      return false;
    }
    bool needsReapply = false;
    bool settledPowerOn = outStatus.powerOn;
    if (!reconcileWiringAndTransition(
            outStatus, outWiringHealInCooldown, needsReapply, settledPowerOn, tick)) {
      return false;
    }
    if (!needsReapply && !ensurePowerOn && outStatus.valid && !outStatus.powerOn) {
      // External IR remote / wall switch turned strip OFF behind our cached state: self-heal!
      needsReapply = true;
      settledPowerOn = false;
    }
    if (needsReapply) {
      if (!sendPowerAndPayloadOnOpenSocket(pkt, pktLen, !settledPowerOn, tick)) {
        return false;
      }
      pacedDelay(initialSettleMs, tick);
      if (shouldAbort() ||
          !queryStatusOnOpenOrFreshSocket(outStatus, kSameSocketStatusTimeoutMs, tick)) {
        return false;
      }
    }
    return true;
  }

  void pacedDelay(uint32_t ms, const PollCallback& tick) {
    const uint32_t start = transport_.millis();
    while (static_cast<uint32_t>(transport_.millis() - start) < ms) {
      if (tick) {
        tick();
      }
      if (shouldAbort()) {
        return;
      }
      const uint32_t elapsed = static_cast<uint32_t>(transport_.millis() - start);
      if (elapsed >= ms) {
        break;
      }
      const uint32_t rem = ms - elapsed;
      transport_.delayMs(std::min<uint32_t>(rem, 15UL));
    }
    if (tick) {
      tick();
    }
    (void)shouldAbort();
  }

  bool shouldAbort() {
    if (lastOpAborted_) {
      return true;
    }
    if (abortCb_ && abortCb_()) {
      lastOpAborted_ = true;
      return true;
    }
    return false;
  }

  bool isUserActivityActive() const { return userActiveCb_ && userActiveCb_(); }

  Transport transport_{};
  std::string ip_;
  std::string mac_;
  uint8_t expectedWiringNum_ = 0U;
  uint8_t wiringHealFailures_ = 0U;
  bool wiringHealCooldownActive_ = false;
  uint32_t wiringHealCooldownStartMs_ = 0UL;
  notifier::DiscoveryCooldownGuard discoveryGuard_;
  std::atomic<bool> gesturePriority_{false};
  std::atomic<bool> pendingDiscoveryReset_{false};
  AbortCallback abortCb_ = nullptr;
  UserActivityCallback userActiveCb_ = nullptr;
  WiringHealNotice wiringNotice_{};
  uint8_t opDepth_ = 0U;
  bool lastOpAborted_ = false;
  bool lastOpFrameTransmitted_ = false;
};

#ifdef ARDUINO
#include <WiFi.h>
#include <WiFiClient.h>
#include <WiFiUdp.h>

class Esp32MagicHomeTransport {
 public:
  uint32_t millis() const;
  void delayMs(uint32_t ms);
  bool isWifiConnected() const;
  bool getLocalIp(uint8_t outOctets[4]) const;
  bool getBroadcastIp(uint8_t outOctets[4]) const;

  bool tcpConnect(const uint8_t ip[4], uint16_t port, uint32_t timeoutMs);
  bool tcpIsOpen();
  size_t tcpWrite(const uint8_t* data, size_t len);
  int tcpAvailable();
  int tcpReadByte();
  void tcpClose();

  bool udpBegin();
  bool udpSend(const uint8_t destIp[4], uint16_t port, const uint8_t* data, size_t len);
  int udpReadPacket(uint8_t* buf, size_t maxLen, uint8_t outRemoteIp[4]);
  void udpStop();

 private:
  WiFiClient client_;
  WiFiUDP udp_;
  bool udpOpen_ = false;
};

class MagicHomeStripClient : public MagicHomeStripClientBase<Esp32MagicHomeTransport> {
 public:
  void configure(const String& ip, const String& mac, uint8_t expectedWiringNum = 0U) {
    configureCstr(ip.c_str(), mac.c_str(), expectedWiringNum);
  }
  String ip() const { return String(ipStr().c_str()); }
  String mac() const { return String(macStr().c_str()); }
};
#endif
