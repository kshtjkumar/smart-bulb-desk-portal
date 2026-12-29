#pragma once

#include <array>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>

namespace httputil {

constexpr size_t kMaxHttpHeaderBytes = 2048U;
constexpr size_t kMaxHttpHeaderLines = 32U;
constexpr size_t kMaxHttpHeaderValueBytes = 256U;
constexpr size_t kMaxHttpPostBytes = 2048U;
constexpr uint32_t kHttpHeaderTimeoutMs = 500UL;
constexpr uint32_t kHttpBodyTimeoutMs = 500UL;
constexpr uint32_t kHttpRequestTimeoutMs = 1000UL;
constexpr size_t kMaxFeedHostBytes = 128U;
constexpr size_t kMaxFeedRequestUrlBytes = 512U;

struct ParsedHttpHead {
  std::string method;
  std::string path;
  std::string origin;
  std::string authToken;
  bool hasContentLength = false;
  size_t contentLength = 0;
  bool hasTransferEncoding = false;
};

enum class HttpHeadParseResult : uint8_t {
  Ok = 0,
  BadRequest,
  HeadersTooLarge,
  BadContentLength,
};

namespace detail {

inline bool asciiEqualsIgnoreCase(const char* a, size_t lenA, const char* b) {
  const size_t lenB = std::strlen(b);
  if (lenA != lenB) {
    return false;
  }
  for (size_t i = 0; i < lenA; ++i) {
    const unsigned char ca = static_cast<unsigned char>(a[i]);
    const unsigned char cb = static_cast<unsigned char>(b[i]);
    if (std::tolower(ca) != std::tolower(cb)) {
      return false;
    }
  }
  return true;
}

inline void trimOws(const char* s, size_t len, size_t& outStart, size_t& outEnd) {
  size_t a = 0;
  size_t b = len;
  while (a < b && (s[a] == ' ' || s[a] == '\t')) {
    ++a;
  }
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t')) {
    --b;
  }
  outStart = a;
  outEnd = b;
}

inline bool parseStrictSizeT(const char* s, size_t len, size_t& outVal) {
  if (!s || len == 0) {
    return false;
  }
  size_t acc = 0;
  constexpr size_t kMaxSize = std::numeric_limits<size_t>::max();
  for (size_t i = 0; i < len; ++i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < '0' || c > '9') {
      return false;
    }
    const size_t digit = static_cast<size_t>(c - '0');
    if (acc > (kMaxSize - digit) / 10U) {
      return false;
    }
    acc = acc * 10U + digit;
  }
  outVal = acc;
  return true;
}

}  // namespace detail

inline bool isAllowedCorsOrigin(const std::string& origin) {
  static constexpr const char kScheme[] = "http://";
  static constexpr size_t kSchemeLen = sizeof(kScheme) - 1U;
  if (origin.size() <= kSchemeLen || origin.compare(0, kSchemeLen, kScheme) != 0) {
    return false;
  }
  const std::string rest = origin.substr(kSchemeLen);
  std::string host;
  const size_t colonPos = rest.find(':');
  if (colonPos == std::string::npos) {
    host = rest;
  } else {
    host = rest.substr(0, colonPos);
    const std::string portStr = rest.substr(colonPos + 1U);
    if (portStr.empty() || portStr.size() > 5U) {
      return false;
    }
    for (unsigned char c : portStr) {
      if (!std::isdigit(c)) {
        return false;
      }
    }
    const long port = std::strtol(portStr.c_str(), nullptr, 10);
    if (port < 1L || port > 65535L) {
      return false;
    }
  }
  return host == "127.0.0.1" || host == "localhost";
}

/**
 * Validates that an HTTPS URL's authority matches an exact host allowlist
 * (optional :443 allowed; rejects userinfo '@', non-HTTPS, non-443 ports, and
 * control/whitespace characters).
 */
inline bool isAllowedHttpsUrl(const std::string& url,
                              const char* const* allowedHosts,
                              size_t allowedHostCount) {
  static constexpr const char kScheme[] = "https://";
  static constexpr size_t kSchemeLen = sizeof(kScheme) - 1U;
  if (!allowedHosts || allowedHostCount == 0U || url.size() <= kSchemeLen ||
      url.compare(0, kSchemeLen, kScheme) != 0) {
    return false;
  }
  size_t authEnd = kSchemeLen;
  while (authEnd < url.size()) {
    const unsigned char c = static_cast<unsigned char>(url[authEnd]);
    if (c == '/' || c == '?' || c == '#') {
      break;
    }
    if (c <= 0x20U || c >= 0x7FU || c == '@' || c == '\\') {
      return false;
    }
    ++authEnd;
  }
  const size_t authLen = authEnd - kSchemeLen;
  if (authLen == 0U) {
    return false;
  }
  const std::string authority = url.substr(kSchemeLen, authLen);
  std::string host = authority;
  const size_t colonPos = authority.find(':');
  if (colonPos != std::string::npos) {
    if (authority.substr(colonPos + 1U) != "443") {
      return false;
    }
    host = authority.substr(0, colonPos);
  }
  if (host.empty()) {
    return false;
  }
  for (size_t i = 0; i < allowedHostCount; ++i) {
    if (allowedHosts[i] &&
        detail::asciiEqualsIgnoreCase(host.c_str(), host.size(), allowedHosts[i])) {
      return true;
    }
  }
  return false;
}

enum class FeedUrlValidationResult : uint8_t {
  Ok = 0,
  EmptyUrl,
  InvalidHttpsUrl,
  HostTooLong,
  RequestUrlTooLong,
};

inline std::string urlEncodeQueryComponent(const std::string& value) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(value.size() * 3U);
  for (unsigned char c : value) {
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(kHex[(c >> 4) & 0x0FU]);
      out.push_back(kHex[c & 0x0FU]);
    }
  }
  return out;
}

inline std::string extractHttpsHost(const std::string& url) {
  static constexpr const char kScheme[] = "https://";
  static constexpr size_t kSchemeLen = sizeof(kScheme) - 1U;
  if (url.size() <= kSchemeLen || url.compare(0, kSchemeLen, kScheme) != 0) {
    return "";
  }
  size_t end = kSchemeLen;
  while (end < url.size() && url[end] != '/' && url[end] != '?' && url[end] != '#' &&
         url[end] != ':') {
    ++end;
  }
  return url.substr(kSchemeLen, end - kSchemeLen);
}

inline std::string buildFeedRequestUrl(const std::string& feedUrl,
                                       const std::string& feedToken) {
  if (feedToken.empty() || feedUrl.find("token=") != std::string::npos) {
    return feedUrl;
  }
  const char sep = (feedUrl.find('?') != std::string::npos) ? '&' : '?';
  std::string out;
  out.reserve(feedUrl.size() + 7U + feedToken.size() * 3U);
  out.append(feedUrl);
  out.push_back(sep);
  out.append("token=");
  out.append(urlEncodeQueryComponent(feedToken));
  return out;
}

/**
 * Pure host-testable validator for `setfeed` & `startAsyncFeedPoll`:
 *  - Verifies strict `https://` authority syntax (`isAllowedHttpsUrl`, optional `:443`,
 *    rejects `@` userinfo, `\`, non-443 ports, and whitespace/control characters).
 *  - Verifies `extractHttpsHost(feedUrl).size() < kMaxFeedHostBytes` (128).
 *  - Verifies URL-encoded full request URL (`buildFeedRequestUrl`, accounting for 3x `%XX`
 *    token expansion) fits strictly `< kMaxFeedRequestUrlBytes` (512).
 */
inline FeedUrlValidationResult validateFeedUrlAndToken(const std::string& feedUrl,
                                                       const std::string& feedToken,
                                                       std::string* outFullUrl = nullptr,
                                                       std::string* outHost = nullptr) {
  if (outFullUrl != nullptr) {
    outFullUrl->clear();
  }
  if (outHost != nullptr) {
    outHost->clear();
  }
  if (feedUrl.empty()) {
    return FeedUrlValidationResult::EmptyUrl;
  }
  for (unsigned char c : feedUrl) {
    if (c <= 0x20U || c >= 0x7FU) {
      return FeedUrlValidationResult::InvalidHttpsUrl;
    }
  }
  const std::string host = extractHttpsHost(feedUrl);
  if (host.empty()) {
    return FeedUrlValidationResult::InvalidHttpsUrl;
  }
  const char* allowedHosts[3] = {
      host.c_str(),
      "script.google.com",
      "script.googleusercontent.com",
  };
  if (!isAllowedHttpsUrl(feedUrl, allowedHosts, 3U)) {
    return FeedUrlValidationResult::InvalidHttpsUrl;
  }
  if (host.size() >= kMaxFeedHostBytes) {
    return FeedUrlValidationResult::HostTooLong;
  }
  const std::string fullUrl = buildFeedRequestUrl(feedUrl, feedToken);
  if (fullUrl.empty() || fullUrl.size() >= kMaxFeedRequestUrlBytes) {
    return FeedUrlValidationResult::RequestUrlTooLong;
  }
  for (unsigned char c : fullUrl) {
    if (c <= 0x20U || c >= 0x7FU) {
      return FeedUrlValidationResult::InvalidHttpsUrl;
    }
  }
  if (!isAllowedHttpsUrl(fullUrl, allowedHosts, 3U)) {
    return FeedUrlValidationResult::InvalidHttpsUrl;
  }
  if (outFullUrl != nullptr) {
    *outFullUrl = fullUrl;
  }
  if (outHost != nullptr) {
    *outHost = host;
  }
  return FeedUrlValidationResult::Ok;
}

/**
 * Parses an HTTP/1.x request head (everything up to and excluding the blank
 * header-terminator line) into bounded fields without dynamic unbounded growth.
 */
inline HttpHeadParseResult parseHttpHead(const char* rawHead, size_t len, ParsedHttpHead& out) {
  out = ParsedHttpHead{};
  if (!rawHead || len == 0U) {
    return HttpHeadParseResult::BadRequest;
  }
  if (len > kMaxHttpHeaderBytes) {
    return HttpHeadParseResult::HeadersTooLarge;
  }

  size_t pos = 0;
  auto nextLine = [&](size_t& lineStart, size_t& lineEnd) -> bool {
    if (pos >= len) {
      return false;
    }
    lineStart = pos;
    size_t p = pos;
    while (p < len && rawHead[p] != '\n') {
      ++p;
    }
    lineEnd = p;
    pos = (p < len) ? (p + 1U) : p;
    if (lineEnd > lineStart && rawHead[lineEnd - 1U] == '\r') {
      --lineEnd;
    }
    return true;
  };

  size_t reqStart = 0;
  size_t reqEnd = 0;
  if (!nextLine(reqStart, reqEnd) || reqEnd <= reqStart) {
    return HttpHeadParseResult::BadRequest;
  }

  // Request line: METHOD SP TARGET SP HTTP/1.x
  const char* reqPtr = rawHead + reqStart;
  const size_t reqLen = reqEnd - reqStart;
  size_t sp1 = 0;
  while (sp1 < reqLen && reqPtr[sp1] != ' ') {
    ++sp1;
  }
  if (sp1 == 0U || sp1 >= reqLen || sp1 > 16U) {
    return HttpHeadParseResult::BadRequest;
  }
  for (size_t i = 0; i < sp1; ++i) {
    const unsigned char c = static_cast<unsigned char>(reqPtr[i]);
    if (!std::isupper(c) && !std::isdigit(c) && c != '-' && c != '_') {
      return HttpHeadParseResult::BadRequest;
    }
  }
  size_t targetStart = sp1 + 1U;
  if (targetStart >= reqLen || reqPtr[targetStart] == ' ') {
    return HttpHeadParseResult::BadRequest;
  }
  size_t sp2 = targetStart;
  while (sp2 < reqLen && reqPtr[sp2] != ' ') {
    ++sp2;
  }
  if (sp2 <= targetStart || sp2 >= reqLen) {
    return HttpHeadParseResult::BadRequest;
  }
  const size_t verStart = sp2 + 1U;
  const size_t verLen = reqLen - verStart;
  const bool validVer = (verLen == 8U) &&
                        (std::memcmp(reqPtr + verStart, "HTTP/1.1", 8U) == 0 ||
                         std::memcmp(reqPtr + verStart, "HTTP/1.0", 8U) == 0);
  if (!validVer) {
    return HttpHeadParseResult::BadRequest;
  }

  const size_t targetLen = sp2 - targetStart;
  if (reqPtr[targetStart] != '/') {
    return HttpHeadParseResult::BadRequest;
  }
  size_t pathLen = 0;
  while (pathLen < targetLen && reqPtr[targetStart + pathLen] != '?') {
    ++pathLen;
  }
  if (pathLen == 0U || pathLen > kMaxHttpHeaderValueBytes) {
    return HttpHeadParseResult::BadRequest;
  }
  out.method.assign(reqPtr, sp1);
  out.path.assign(reqPtr + targetStart, pathLen);

  size_t headerCount = 0;
  size_t lineStart = 0;
  size_t lineEnd = 0;
  while (nextLine(lineStart, lineEnd)) {
    if (lineEnd == lineStart) {
      break;
    }
    ++headerCount;
    if (headerCount > kMaxHttpHeaderLines) {
      return HttpHeadParseResult::HeadersTooLarge;
    }
    const char* linePtr = rawHead + lineStart;
    const size_t lineLen = lineEnd - lineStart;
    size_t colon = 0;
    while (colon < lineLen && linePtr[colon] != ':') {
      ++colon;
    }
    if (colon == 0U || colon >= lineLen) {
      return HttpHeadParseResult::BadRequest;
    }
    for (size_t i = 0; i < colon; ++i) {
      if (linePtr[i] == ' ' || linePtr[i] == '\t') {
        return HttpHeadParseResult::BadRequest;
      }
    }
    size_t valA = 0;
    size_t valB = 0;
    detail::trimOws(linePtr + colon + 1U, lineLen - colon - 1U, valA, valB);
    const char* valPtr = linePtr + colon + 1U + valA;
    const size_t valLen = valB - valA;

    if (detail::asciiEqualsIgnoreCase(linePtr, colon, "Content-Length")) {
      size_t parsedLen = 0;
      if (valLen == 0U || valLen > kMaxHttpHeaderValueBytes ||
          !detail::parseStrictSizeT(valPtr, valLen, parsedLen)) {
        return HttpHeadParseResult::BadContentLength;
      }
      if (out.hasContentLength && out.contentLength != parsedLen) {
        return HttpHeadParseResult::BadContentLength;
      }
      out.hasContentLength = true;
      out.contentLength = parsedLen;
    } else if (detail::asciiEqualsIgnoreCase(linePtr, colon, "Transfer-Encoding")) {
      if (valLen > 0U) {
        out.hasTransferEncoding = true;
      }
    } else if (detail::asciiEqualsIgnoreCase(linePtr, colon, "X-Auth-Token")) {
      if (valLen > kMaxHttpHeaderValueBytes) {
        return HttpHeadParseResult::HeadersTooLarge;
      }
      out.authToken.assign(valPtr, valLen);
    } else if (detail::asciiEqualsIgnoreCase(linePtr, colon, "Origin")) {
      if (valLen > kMaxHttpHeaderValueBytes) {
        return HttpHeadParseResult::HeadersTooLarge;
      }
      out.origin.assign(valPtr, valLen);
    }
  }

  return HttpHeadParseResult::Ok;
}

/**
 * Per-client-IP port-80 failed-auth / pre-auth timeout brute-force guard (4-slot LRU).
 * Prevents unauthenticated scanners or wrong-token loops from stalling loopTask while
 * never allowing one misbehaving LAN IP to DoS legitimate ESP #1 bedside webhooks.
 */
class HttpAuthBackoffTable {
 public:
  static constexpr size_t kSlots = 4U;
  static constexpr uint8_t kLockoutThreshold = 3U;
  static constexpr uint32_t kFailStreakExpireMs = 600000UL;

  void reset() {
    slots_ = {};
    touchSeq_ = 0U;
  }

  bool isLockedOut(uint32_t remoteIpRaw, uint32_t nowMs) const {
    const Slot* s = findSlot(remoteIpRaw);
    if (!s || s->lockoutDurationMs == 0U) {
      return false;
    }
    return static_cast<uint32_t>(nowMs - s->lastFailMs) < s->lockoutDurationMs;
  }

  uint32_t remainingLockoutMs(uint32_t remoteIpRaw, uint32_t nowMs) const {
    const Slot* s = findSlot(remoteIpRaw);
    if (!s || s->lockoutDurationMs == 0U) {
      return 0U;
    }
    const uint32_t elapsed = static_cast<uint32_t>(nowMs - s->lastFailMs);
    return (elapsed < s->lockoutDurationMs) ? (s->lockoutDurationMs - elapsed) : 0U;
  }

  void recordAuthFailure(uint32_t remoteIpRaw, uint32_t nowMs) {
    Slot& s = getOrAllocSlot(remoteIpRaw, nowMs);
    if (s.failStreak > 0U &&
        static_cast<uint32_t>(nowMs - s.lastFailMs) >= kFailStreakExpireMs) {
      s.failStreak = 0U;
      s.lockoutDurationMs = 0U;
    }
    if (s.failStreak < 255U) {
      ++s.failStreak;
    }
    s.lastFailMs = nowMs;
    s.lastTouchedSeq = ++touchSeq_;
    if (s.failStreak < kLockoutThreshold) {
      s.lockoutDurationMs = 0U;
      return;
    }
    const uint8_t step = static_cast<uint8_t>(s.failStreak - kLockoutThreshold);
    static constexpr uint32_t kScheduleMs[4] = {2000UL, 5000UL, 15000UL, 30000UL};
    s.lockoutDurationMs = kScheduleMs[(step < 3U) ? step : 3U];
  }

  void setTouchSeqForTest(uint32_t seq) { touchSeq_ = seq; }

  void recordAuthSuccess(uint32_t remoteIpRaw) {
    for (Slot& s : slots_) {
      if (s.inUse && s.ipRaw == remoteIpRaw) {
        s = Slot{};
        return;
      }
    }
  }

 private:
  struct Slot {
    bool inUse = false;
    uint32_t ipRaw = 0U;
    uint8_t failStreak = 0U;
    uint32_t lastFailMs = 0U;
    uint32_t lockoutDurationMs = 0U;
    uint32_t lastTouchedSeq = 0U;
  };

  const Slot* findSlot(uint32_t ipRaw) const {
    for (const Slot& s : slots_) {
      if (s.inUse && s.ipRaw == ipRaw) {
        return &s;
      }
    }
    return nullptr;
  }

  Slot& getOrAllocSlot(uint32_t ipRaw, uint32_t nowMs) {
    for (Slot& s : slots_) {
      if (s.inUse && s.ipRaw == ipRaw) {
        return s;
      }
    }
    for (Slot& s : slots_) {
      if (!s.inUse) {
        s = Slot{};
        s.inUse = true;
        s.ipRaw = ipRaw;
        return s;
      }
    }
    // Prefer evicting an unlocked/expired slot first, otherwise oldest LRU slot
    size_t victim = 0U;
    bool foundUnlocked = false;
    for (size_t i = 0U; i < kSlots; ++i) {
      const bool locked =
          (slots_[i].lockoutDurationMs > 0U) &&
          (static_cast<uint32_t>(nowMs - slots_[i].lastFailMs) < slots_[i].lockoutDurationMs);
      if (!locked) {
        if (!foundUnlocked ||
            static_cast<int32_t>(slots_[i].lastTouchedSeq - slots_[victim].lastTouchedSeq) < 0) {
          victim = i;
          foundUnlocked = true;
        }
      } else if (!foundUnlocked &&
                 static_cast<int32_t>(slots_[i].lastTouchedSeq - slots_[victim].lastTouchedSeq) <
                     0) {
        victim = i;
      }
    }
    slots_[victim] = Slot{};
    slots_[victim].inUse = true;
    slots_[victim].ipRaw = ipRaw;
    return slots_[victim];
  }

  std::array<Slot, kSlots> slots_{};
  uint32_t touchSeq_ = 0U;
};

}  // namespace httputil

#if __has_include(<ArduinoJson.h>)
#include <ArduinoJson.h>

#include "bulb_config.h"
#include "bulb_pacing_policy.h"
#include "strip_scheduler.h"

namespace httputil {

/**
 * Extracts an optional JSON uint32_t field (such as idempotency `"seq"`):
 *  - If `key` is omitted (`isUnbound()`), sets `outValue = 0U` and returns true.
 *  - If `key` is present and fits in `uint32_t` (`0..4294967295`, non-bool/non-float/non-string),
 *    sets `outValue` and returns true.
 *  - If `key` is present with null, negative, >UINT32_MAX, float, bool, string, array, or object,
 *    returns false so the endpoint rejects with HTTP 400 (`invalid_seq_field`) instead of silently
 *    falling back to `0U` and disabling sequence deduplication.
 */
inline bool extractOptionalUint32Field(JsonObjectConst obj,
                                       const char* key,
                                       uint32_t& outValue) {
  outValue = 0U;
  if (obj.isNull() || !key) {
    return false;
  }
  const JsonVariantConst v = obj[key];
  if (v.isUnbound()) {
    return true;
  }
  if (!v.is<uint32_t>()) {
    return false;
  }
  outValue = v.as<uint32_t>();
  return true;
}

inline bool computeStripPartyActive(const bulbcfg::LedStripConfig& cfg,
                                    bool stripAppliedValid,
                                    const StripTarget& stripLastApplied) {
  return cfg.enabled && stripAppliedValid && stripLastApplied.powerOn &&
         (stripLastApplied.mode == StripMode::Party);
}

struct StripPortalEvalResult {
  bool handled = false;
  int httpStatus = 400;
  const char* errorCode = nullptr;
  const char* action = "";
  bool isStripAuto = false;
  bool dedup = false;
  bool queued = false;
  bool preemptInFlightGesture = false;
  const char* stripMode = "off";
  bool stripPower = false;
  bool stripPartyActive = false;
  bool stripOverrideActive = false;
};

/**
 * Pure host-testable evaluator for `POST /portal` strip actions:
 *   - `{"action":"toggle_strip_party","seq":optional}`
 *   - `{"action":"strip_party","on":bool,"seq":optional}`
 *   - `{"action":"strip_auto"}`
 */
inline StripPortalEvalResult evaluateStripPortalAction(
    JsonObjectConst obj,
    const char* actionStr,
    const bulbcfg::LedStripConfig& stripCfg,
    bool stripConfigured,
    bool workerAvailable,
    bool stripAppliedValid,
    const StripTarget& stripLastApplied,
    bool overrideActive,
    uint32_t nowMs,
    notifier::StripControlLoop& gestureLoop) {
  StripPortalEvalResult out{};
  if (!actionStr) {
    return out;
  }
  if (std::strcmp(actionStr, "strip_auto") == 0) {
    out.handled = true;
    out.httpStatus = 200;
    out.action = "strip_auto";
    out.isStripAuto = true;
    out.preemptInFlightGesture = true;
    out.stripMode = "off";
    out.stripPower = false;
    out.stripPartyActive = false;
    out.stripOverrideActive = false;
    gestureLoop.cancel();
    return out;
  }

  const bool isToggle = (std::strcmp(actionStr, "toggle_strip_party") == 0);
  const bool isExplicitParty = (std::strcmp(actionStr, "strip_party") == 0);
  if (!isToggle && !isExplicitParty) {
    return out;
  }
  out.handled = true;
  out.action = isToggle ? "toggle_strip_party" : "strip_party";

  bool wantParty = false;
  if (!isToggle) {
    if (!obj["on"].is<bool>()) {
      out.httpStatus = 400;
      out.errorCode = "invalid_on_field";
      return out;
    }
    wantParty = obj["on"].as<bool>();
  }

  uint32_t seq = 0U;
  if (!extractOptionalUint32Field(obj, "seq", seq)) {
    out.httpStatus = 400;
    out.errorCode = "invalid_seq_field";
    return out;
  }

  if (seq != 0U && gestureLoop.isDuplicateSeq(seq)) {
    const bool pending = gestureLoop.hasPending();
    const bool curParty =
        pending ? gestureLoop.optimisticPartyOn()
                : computeStripPartyActive(stripCfg, stripAppliedValid, stripLastApplied);
    out.httpStatus = 200;
    out.dedup = true;
    out.stripMode =
        pending ? (curParty ? "party" : "off")
                : ((stripAppliedValid && stripLastApplied.powerOn)
                       ? StripScheduler::modeToString(stripLastApplied.mode)
                       : "off");
    out.stripPower = pending ? curParty : (stripAppliedValid && stripLastApplied.powerOn);
    out.stripPartyActive = curParty;
    out.stripOverrideActive = overrideActive || pending;
    return out;
  }

  const bool needPartyColors = isToggle || wantParty;
  if (!stripCfg.enabled || !stripConfigured ||
      (needPartyColors && stripCfg.partyColorCount < 2U) || !workerAvailable) {
    out.httpStatus = 503;
    out.errorCode = "strip_not_configured";
    return out;
  }

  bool optimisticPartyOn = wantParty;
  bool preemptGesture = false;
  if (isToggle) {
    const bool currentlyParty =
        stripAppliedValid && stripLastApplied.powerOn &&
        (stripLastApplied.mode == StripMode::Party);
    (void)gestureLoop.enqueueGestureToggle(
        stripAppliedValid, currentlyParty, seq, nowMs, optimisticPartyOn, preemptGesture);
  } else {
    (void)gestureLoop.enqueueExplicitParty(wantParty, seq, nowMs, preemptGesture);
  }

  out.httpStatus = 202;
  out.queued = true;
  out.preemptInFlightGesture = preemptGesture;
  out.stripMode = optimisticPartyOn ? "party" : "off";
  out.stripPower = optimisticPartyOn;
  out.stripPartyActive = optimisticPartyOn;
  out.stripOverrideActive = true;
  return out;
}

}  // namespace httputil
#endif
