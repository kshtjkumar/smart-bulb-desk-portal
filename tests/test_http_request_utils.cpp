#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

#include "http_request_utils.h"

namespace {

int g_assertions = 0;

#define CHECK(expr)                                                                    \
  do {                                                                                 \
    ++g_assertions;                                                                    \
    if (!(expr)) {                                                                     \
      std::fprintf(stderr, "FAIL (%s:%d): %s\n", __FILE__, __LINE__, #expr);          \
      return 1;                                                                        \
    }                                                                                  \
  } while (false)

}  // namespace

int main() {
  using namespace httputil;

  // 1) Valid GET with query string & allowed Origin
  {
    const char* raw =
        "GET /health?verbose=1 HTTP/1.1\r\n"
        "Host: 192.168.4.2\r\n"
        "Origin: http://127.0.0.1:8765\r\n";
    ParsedHttpHead head;
    CHECK(parseHttpHead(raw, std::strlen(raw), head) == HttpHeadParseResult::Ok);
    CHECK(head.method == "GET");
    CHECK(head.path == "/health");
    CHECK(head.origin == "http://127.0.0.1:8765");
    CHECK(!head.hasContentLength && head.contentLength == 0U);
    CHECK(!head.hasTransferEncoding);
  }

  // 2) Valid POST with case-insensitive headers & trimmed OWS
  {
    const char* raw =
        "POST /alert HTTP/1.1\r\n"
        "x-auth-token:\t  my_secret_tok  \r\n"
        "content-length: 42 \r\n"
        "Origin: http://localhost:3000\r\n";
    ParsedHttpHead head;
    CHECK(parseHttpHead(raw, std::strlen(raw), head) == HttpHeadParseResult::Ok);
    CHECK(head.method == "POST");
    CHECK(head.path == "/alert");
    CHECK(head.authToken == "my_secret_tok");
    CHECK(head.hasContentLength && head.contentLength == 42U);
    CHECK(head.origin == "http://localhost:3000");
  }

  // 3) Bad request lines & missing colons rejected
  {
    ParsedHttpHead head;
    CHECK(parseHttpHead(nullptr, 0, head) == HttpHeadParseResult::BadRequest);
    CHECK(parseHttpHead("", 0, head) == HttpHeadParseResult::BadRequest);
    const char* noProto = "GET /health\r\nHost: x\r\n";
    CHECK(parseHttpHead(noProto, std::strlen(noProto), head) == HttpHeadParseResult::BadRequest);
    const char* relUri = "GET health HTTP/1.1\r\nHost: x\r\n";
    CHECK(parseHttpHead(relUri, std::strlen(relUri), head) == HttpHeadParseResult::BadRequest);
    const char* badHdr = "GET /health HTTP/1.1\r\nInvalidHeaderLine\r\n";
    CHECK(parseHttpHead(badHdr, std::strlen(badHdr), head) == HttpHeadParseResult::BadRequest);
    const char* spaceBeforeColon = "GET /health HTTP/1.1\r\nContent-Length : 5\r\n";
    CHECK(parseHttpHead(spaceBeforeColon, std::strlen(spaceBeforeColon), head) ==
          HttpHeadParseResult::BadRequest);
  }

  // 4) Content-Length validation (huge / negative / non-digit / conflicting)
  {
    ParsedHttpHead head;
    const char* bigCl = "POST /alert HTTP/1.1\r\nContent-Length: 500000\r\n";
    CHECK(parseHttpHead(bigCl, std::strlen(bigCl), head) == HttpHeadParseResult::Ok);
    CHECK(head.hasContentLength && head.contentLength == 500000U);

    const char* negCl = "POST /alert HTTP/1.1\r\nContent-Length: -1\r\n";
    CHECK(parseHttpHead(negCl, std::strlen(negCl), head) == HttpHeadParseResult::BadContentLength);

    const char* alphaCl = "POST /alert HTTP/1.1\r\nContent-Length: 12abc\r\n";
    CHECK(parseHttpHead(alphaCl, std::strlen(alphaCl), head) ==
          HttpHeadParseResult::BadContentLength);

    const char* overflowCl = "POST /alert HTTP/1.1\r\nContent-Length: 99999999999999999999999999\r\n";
    CHECK(parseHttpHead(overflowCl, std::strlen(overflowCl), head) ==
          HttpHeadParseResult::BadContentLength);

    const char* conflictCl =
        "POST /alert HTTP/1.1\r\nContent-Length: 10\r\nContent-Length: 20\r\n";
    CHECK(parseHttpHead(conflictCl, std::strlen(conflictCl), head) ==
          HttpHeadParseResult::BadContentLength);
  }

  // 5) Header byte cap & header line count cap (> 32)
  {
    ParsedHttpHead head;
    const std::string oversized(kMaxHttpHeaderBytes + 1U, 'a');
    CHECK(parseHttpHead(oversized.c_str(), oversized.size(), head) ==
          HttpHeadParseResult::HeadersTooLarge);

    std::string tooMany = "GET /health HTTP/1.1\r\n";
    for (size_t i = 0; i <= kMaxHttpHeaderLines; ++i) {
      tooMany += "X-Pad: 1\r\n";
    }
    CHECK(parseHttpHead(tooMany.c_str(), tooMany.size(), head) ==
          HttpHeadParseResult::HeadersTooLarge);
  }

  // 6) Transfer-Encoding detection
  {
    ParsedHttpHead head;
    const char* chunked = "POST /alert HTTP/1.1\r\nTransfer-Encoding: chunked\r\n";
    CHECK(parseHttpHead(chunked, std::strlen(chunked), head) == HttpHeadParseResult::Ok);
    CHECK(head.hasTransferEncoding);
  }

  // 7) Strict CORS Origin allowlist (explicitly rejects "null", subdomains, HTTPS, bad ports)
  CHECK(isAllowedCorsOrigin("http://127.0.0.1"));
  CHECK(isAllowedCorsOrigin("http://127.0.0.1:8765"));
  CHECK(isAllowedCorsOrigin("http://localhost"));
  CHECK(isAllowedCorsOrigin("http://localhost:65535"));
  CHECK(!isAllowedCorsOrigin("null"));
  CHECK(!isAllowedCorsOrigin(""));
  CHECK(!isAllowedCorsOrigin("http://127.0.0.1.evil.com"));
  CHECK(!isAllowedCorsOrigin("http://localhost.attacker.com:80"));
  CHECK(!isAllowedCorsOrigin("https://127.0.0.1"));
  CHECK(!isAllowedCorsOrigin("http://127.0.0.1:0"));
  CHECK(!isAllowedCorsOrigin("http://127.0.0.1:65536"));
  CHECK(!isAllowedCorsOrigin("http://127.0.0.1:80/foo"));

  // 8) HTTPS redirect host allowlist validation
  static constexpr const char* kFeedHosts[2] = {
      "script.google.com",
      "script.googleusercontent.com",
  };
  CHECK(isAllowedHttpsUrl("https://script.google.com/macros/s/abc/exec", kFeedHosts, 2U));
  CHECK(isAllowedHttpsUrl("https://SCRIPT.GOOGLEUSERCONTENT.COM:443/macros/echo?a=1", kFeedHosts, 2U));
  CHECK(!isAllowedHttpsUrl("http://script.google.com/macros/s/abc/exec", kFeedHosts, 2U));
  CHECK(!isAllowedHttpsUrl("https://evil.com/macros/s/abc/exec", kFeedHosts, 2U));
  CHECK(!isAllowedHttpsUrl("https://script.google.com.evil.com/x", kFeedHosts, 2U));
  CHECK(!isAllowedHttpsUrl("https://script.google.com@evil.com/x", kFeedHosts, 2U));
  CHECK(!isAllowedHttpsUrl("https://script.google.com:8443/x", kFeedHosts, 2U));
  CHECK(!isAllowedHttpsUrl("https://script.google.com\\@evil.com/x", kFeedHosts, 2U));

  // 9) Pre-auth header deadline (<= 600ms), tightened body/request deadlines & HttpAuthBackoffTable
  CHECK(kHttpHeaderTimeoutMs == 500UL && kHttpHeaderTimeoutMs <= 600UL);
  CHECK(kHttpBodyTimeoutMs == 500UL && kHttpRequestTimeoutMs == 1000UL);
  {
    HttpAuthBackoffTable authGuard;
    constexpr uint32_t kAttackerIp = 0x0E04A8C0U;  // 192.168.4.14
    constexpr uint32_t kEsp1Ip = 0x0104A8C0U;      // 192.168.4.1 (bedside ToF pod)

    CHECK(!authGuard.isLockedOut(kAttackerIp, 1000U));
    authGuard.recordAuthFailure(kAttackerIp, 1000U);  // Fail 1 (<3)
    CHECK(!authGuard.isLockedOut(kAttackerIp, 1000U));
    authGuard.recordAuthFailure(kAttackerIp, 1100U);  // Fail 2 (<3)
    CHECK(!authGuard.isLockedOut(kAttackerIp, 1100U));
    authGuard.recordAuthFailure(kAttackerIp, 1200U);  // Fail 3 -> 2000ms lockout!
    CHECK(authGuard.isLockedOut(kAttackerIp, 1200U));
    CHECK(authGuard.remainingLockoutMs(kAttackerIp, 1500U) == 1700UL);
    // Cross-IP isolation: attacker lockout NEVER blocks ESP #1 bedside webhook
    CHECK(!authGuard.isLockedOut(kEsp1Ip, 1500U));
    CHECK(authGuard.isLockedOut(kAttackerIp, 3199U));
    CHECK(!authGuard.isLockedOut(kAttackerIp, 3200U));

    // Progressive backoff: 2s -> 5s -> 15s -> 30s
    authGuard.recordAuthFailure(kAttackerIp, 3200U);  // Fail 4 -> 5000ms
    CHECK(authGuard.isLockedOut(kAttackerIp, 8199U));
    CHECK(!authGuard.isLockedOut(kAttackerIp, 8200U));

    authGuard.recordAuthFailure(kAttackerIp, 8200U);  // Fail 5 -> 15000ms
    CHECK(authGuard.isLockedOut(kAttackerIp, 23199U));
    CHECK(!authGuard.isLockedOut(kAttackerIp, 23200U));

    authGuard.recordAuthFailure(kAttackerIp, 23200U);  // Fail 6 -> 30000ms
    CHECK(authGuard.isLockedOut(kAttackerIp, 53199U));
    CHECK(!authGuard.isLockedOut(kAttackerIp, 53200U));

    authGuard.recordAuthFailure(kAttackerIp, 53200U);  // Fail 7+ caps at 30000ms
    CHECK(authGuard.remainingLockoutMs(kAttackerIp, 53200U) == 30000UL);

    // Valid token resets streak & lockout immediately
    authGuard.recordAuthSuccess(kAttackerIp);
    CHECK(!authGuard.isLockedOut(kAttackerIp, 53250U));
    authGuard.recordAuthFailure(kAttackerIp, 53300U);
    CHECK(!authGuard.isLockedOut(kAttackerIp, 53300U));

    // LRU prefers evicting unlocked/expired slots over actively locked-out attackers
    authGuard.reset();
    constexpr uint32_t kIp1 = 0x1104A8C0U;
    constexpr uint32_t kIp2 = 0x1204A8C0U;
    constexpr uint32_t kIp3 = 0x1304A8C0U;
    constexpr uint32_t kIp4 = 0x1404A8C0U;
    constexpr uint32_t kIp5 = 0x1504A8C0U;
    // Lock out kIp1 and kIp2 at t=10000 (locked until 12000)
    for (int i = 0; i < 3; ++i) authGuard.recordAuthFailure(kIp1, 10000U);
    for (int i = 0; i < 3; ++i) authGuard.recordAuthFailure(kIp2, 10000U);
    // Single failures on kIp3 and kIp4 (unlocked)
    authGuard.recordAuthFailure(kIp3, 10100U);
    authGuard.recordAuthFailure(kIp4, 10200U);
    // 5th IP failure at t=10300 must evict unlocked kIp3, keeping kIp1 & kIp2 locked out!
    authGuard.recordAuthFailure(kIp5, 10300U);
    CHECK(authGuard.isLockedOut(kIp1, 10500U));
    CHECK(authGuard.isLockedOut(kIp2, 10500U));

    // 32-bit millis() wraparound across 0xFFFFFFFF -> 0
    authGuard.reset();
    const uint32_t tWrap = 0xFFFFFC00U;  // -1024ms before wrap
    for (int i = 0; i < 3; ++i) authGuard.recordAuthFailure(kAttackerIp, tWrap);
    CHECK(authGuard.isLockedOut(kAttackerIp, 0U));
    CHECK(authGuard.isLockedOut(kAttackerIp, 975U));
    CHECK(!authGuard.isLockedOut(kAttackerIp, 976U));

    // Stale unlocked single-failure streak decays after 10 minutes (never accumulates over days)
    authGuard.reset();
    authGuard.recordAuthFailure(kEsp1Ip, 1000U);
    authGuard.recordAuthFailure(kEsp1Ip, 2000U);  // 2 misses (<3)
    CHECK(!authGuard.isLockedOut(kEsp1Ip, 2000U));
    authGuard.recordAuthFailure(kEsp1Ip, 2000U + HttpAuthBackoffTable::kFailStreakExpireMs);
    CHECK(!authGuard.isLockedOut(kEsp1Ip, 2000U + HttpAuthBackoffTable::kFailStreakExpireMs));

    // touchSeq_ 32-bit wraparound across 0xFFFFFFFF still evicts true oldest LRU unlocked slot
    authGuard.reset();
    authGuard.setTouchSeqForTest(0xFFFFFFFEU);
    authGuard.recordAuthFailure(kIp1, 20000U);  // seq = 0xFFFFFFFF (oldest)
    authGuard.recordAuthFailure(kIp2, 20010U);  // seq = 0
    authGuard.recordAuthFailure(kIp3, 20020U);  // seq = 1
    authGuard.recordAuthFailure(kIp4, 20030U);  // seq = 2
    authGuard.recordAuthFailure(kIp5, 20040U);  // evicts kIp1 (0xFFFFFFFF), preserves kIp2..kIp4!
    authGuard.recordAuthFailure(kIp2, 20050U);
    authGuard.recordAuthFailure(kIp2, 20060U);  // 3rd failure on kIp2 -> locks out (proves not evicted)
    CHECK(authGuard.isLockedOut(kIp2, 20100U));
  }

#if __has_include(<ArduinoJson.h>)
  // 10) POST /portal strip_party / toggle_strip_party / strip_auto + GET /health strip_party_active
  {
    auto evalJson = [](const char* rawJson,
                       const bulbcfg::LedStripConfig& cfg,
                       bool configured,
                       bool workerOk,
                       bool appliedValid,
                       const StripTarget& lastApplied,
                       bool ovrActive,
                       uint32_t nowMs,
                       notifier::StripControlLoop& loop) -> StripPortalEvalResult {
      JsonDocument doc;
      if (deserializeJson(doc, rawJson) != DeserializationError::Ok ||
          !doc.is<JsonObjectConst>()) {
        StripPortalEvalResult bad{};
        bad.httpStatus = 400;
        bad.errorCode = "invalid_json";
        return bad;
      }
      const JsonObjectConst obj = doc.as<JsonObjectConst>();
      const char* actionStr = obj["action"].is<const char*>() ? obj["action"].as<const char*>() : "";
      return evaluateStripPortalAction(
          obj, actionStr, cfg, configured, workerOk, appliedValid, lastApplied, ovrActive, nowMs, loop);
    };

    // 10a) extractOptionalUint32Field strict validation
    {
      uint32_t seqOut = 99U;
      JsonDocument d;
      deserializeJson(d, "{\"action\":\"strip_party\",\"on\":true}");
      CHECK(extractOptionalUint32Field(d.as<JsonObjectConst>(), "seq", seqOut) && seqOut == 0U);
      deserializeJson(d, "{\"seq\":0}");
      CHECK(extractOptionalUint32Field(d.as<JsonObjectConst>(), "seq", seqOut) && seqOut == 0U);
      deserializeJson(d, "{\"seq\":4294967295}");
      CHECK(extractOptionalUint32Field(d.as<JsonObjectConst>(), "seq", seqOut) &&
            seqOut == 0xFFFFFFFFU);

      static constexpr const char* kBadSeqPayloads[] = {
          "{\"seq\":-1}",
          "{\"seq\":4294967296}",
          "{\"seq\":\"42\"}",
          "{\"seq\":true}",
          "{\"seq\":false}",
          "{\"seq\":1.5}",
          "{\"seq\":null}",
          "{\"seq\":[]}",
          "{\"seq\":{}}",
      };
      for (const char* bad : kBadSeqPayloads) {
        deserializeJson(d, bad);
        CHECK(!extractOptionalUint32Field(d.as<JsonObjectConst>(), "seq", seqOut));
      }
    }

    // 10b) Non-object JSON & strip_party "on" / "seq" negative validation
    notifier::StripControlLoop loop;
    const bulbcfg::LedStripConfig& baseCfg = bulbcfg::kLedStrip;
    const StripTarget offApplied{StripMode::Off, false, {0, 0, 0}};
    const StripTarget nightApplied{StripMode::NightSleep, true, baseCfg.nightRgb};
    const StripTarget partyApplied{
        StripMode::Party, true, baseCfg.partyColors[0], true,
        static_cast<uint8_t>(baseCfg.partyTransition), baseCfg.partySpeedDelay};

    CHECK(!computeStripPartyActive(baseCfg, false, partyApplied));
    CHECK(!computeStripPartyActive(baseCfg, true, offApplied));
    CHECK(!computeStripPartyActive(baseCfg, true, nightApplied));
    CHECK(computeStripPartyActive(baseCfg, true, partyApplied));
    bulbcfg::LedStripConfig disabledCfg = baseCfg;
    disabledCfg.enabled = false;
    CHECK(!computeStripPartyActive(disabledCfg, true, partyApplied));

    const auto rArr = evalJson("[]", baseCfg, true, true, true, offApplied, false, 1000U, loop);
    CHECK(rArr.httpStatus == 400 && std::strcmp(rArr.errorCode, "invalid_json") == 0);

    static constexpr const char* kBadOnPayloads[] = {
        "{\"action\":\"strip_party\"}",
        "{\"action\":\"strip_party\",\"on\":1}",
        "{\"action\":\"strip_party\",\"on\":0}",
        "{\"action\":\"strip_party\",\"on\":\"true\"}",
        "{\"action\":\"strip_party\",\"on\":null}",
        "{\"action\":\"strip_party\",\"on\":[]}",
    };
    for (const char* badOn : kBadOnPayloads) {
      const auto r = evalJson(badOn, baseCfg, true, true, true, offApplied, false, 1000U, loop);
      CHECK(r.handled && r.httpStatus == 400 &&
            std::strcmp(r.errorCode, "invalid_on_field") == 0);
      CHECK(!loop.hasPending());
    }

    static constexpr const char* kBadActionSeqPayloads[] = {
        "{\"action\":\"strip_party\",\"on\":true,\"seq\":\"7\"}",
        "{\"action\":\"strip_party\",\"on\":false,\"seq\":-5}",
        "{\"action\":\"strip_party\",\"on\":true,\"seq\":true}",
        "{\"action\":\"strip_party\",\"on\":true,\"seq\":1.25}",
        "{\"action\":\"strip_party\",\"on\":true,\"seq\":5000000000}",
        "{\"action\":\"strip_party\",\"on\":true,\"seq\":null}",
        "{\"action\":\"toggle_strip_party\",\"seq\":\"99\"}",
        "{\"action\":\"toggle_strip_party\",\"seq\":-1}",
    };
    for (const char* badSeq : kBadActionSeqPayloads) {
      const auto r = evalJson(badSeq, baseCfg, true, true, true, offApplied, false, 1000U, loop);
      CHECK(r.handled && r.httpStatus == 400 &&
            std::strcmp(r.errorCode, "invalid_seq_field") == 0);
      CHECK(!loop.hasPending());
    }

    // 10c) partyColorCount < 2 rejects "on":true and toggle_strip_party (503), but ALLOWS "on":false!
    bulbcfg::LedStripConfig oneColorCfg = baseCfg;
    oneColorCfg.partyColorCount = 1U;
    const auto rOneOn = evalJson(
        "{\"action\":\"strip_party\",\"on\":true}",
        oneColorCfg, true, true, true, offApplied, false, 1000U, loop);
    CHECK(rOneOn.httpStatus == 503 && std::strcmp(rOneOn.errorCode, "strip_not_configured") == 0);
    const auto rOneTog = evalJson(
        "{\"action\":\"toggle_strip_party\"}",
        oneColorCfg, true, true, true, offApplied, false, 1000U, loop);
    CHECK(rOneTog.httpStatus == 503 && std::strcmp(rOneTog.errorCode, "strip_not_configured") == 0);
    const auto rOneOff = evalJson(
        "{\"action\":\"strip_party\",\"on\":false,\"seq\":10}",
        oneColorCfg, true, true, true, nightApplied, false, 1000U, loop);
    CHECK(rOneOff.httpStatus == 202 && rOneOff.queued && !rOneOff.stripPartyActive &&
          std::strcmp(rOneOff.stripMode, "off") == 0);
    loop.reset();

    // Unconfigured / disabled / missing worker -> 503
    CHECK(evalJson("{\"action\":\"strip_party\",\"on\":false}",
                   disabledCfg, true, true, true, offApplied, false, 1000U, loop).httpStatus == 503);
    CHECK(evalJson("{\"action\":\"strip_party\",\"on\":false}",
                   baseCfg, false, true, true, offApplied, false, 1000U, loop).httpStatus == 503);
    CHECK(evalJson("{\"action\":\"strip_party\",\"on\":false}",
                   baseCfg, true, false, true, offApplied, false, 1000U, loop).httpStatus == 503);

    // 10d) seq=UINT32_MAX, duplicate dedup, seq=0 non-dedup, in-flight same-target non-preemption
    //      vs opposite-target preemption, and strip_auto cancellation
    const auto rParty1 = evalJson(
        "{\"action\":\"strip_party\",\"on\":true,\"seq\":4294967295}",
        baseCfg, true, true, true, nightApplied, false, 2000U, loop);
    CHECK(rParty1.httpStatus == 202 && rParty1.queued && !rParty1.preemptInFlightGesture &&
          rParty1.stripPartyActive && rParty1.stripPower &&
          std::strcmp(rParty1.stripMode, "party") == 0);
    (void)loop.markDispatched();

    // Duplicate UINT32_MAX while in-flight returns 200 dedup
    const auto rDup = evalJson(
        "{\"action\":\"strip_party\",\"on\":true,\"seq\":4294967295}",
        baseCfg, true, true, true, nightApplied, false, 2050U, loop);
    CHECK(rDup.httpStatus == 200 && rDup.dedup && rDup.stripPartyActive &&
          rDup.stripOverrideActive && std::strcmp(rDup.stripMode, "party") == 0);

    // seq=0 explicit "on":true while SetParty is ALREADY in-flight -> 202 WITHOUT preempting worker!
    const auto rCoalesce = evalJson(
        "{\"action\":\"strip_party\",\"on\":true,\"seq\":0}",
        baseCfg, true, true, true, nightApplied, false, 2100U, loop);
    CHECK(rCoalesce.httpStatus == 202 && rCoalesce.queued && !rCoalesce.preemptInFlightGesture &&
          loop.isInFlight());

    // Opposite explicit "on":false while SetParty is in-flight -> 202 WITH preemptInFlightGesture=true!
    const auto rPreemptOff = evalJson(
        "{\"action\":\"strip_party\",\"on\":false,\"seq\":1}",
        baseCfg, true, true, true, partyApplied, true, 2200U, loop);
    CHECK(rPreemptOff.httpStatus == 202 && rPreemptOff.queued && rPreemptOff.preemptInFlightGesture &&
          !rPreemptOff.stripPartyActive && std::strcmp(rPreemptOff.stripMode, "off") == 0);

    // strip_auto cancels pending gesture loop and clears override flags
    const auto rAuto = evalJson(
        "{\"action\":\"strip_auto\"}",
        baseCfg, true, true, true, partyApplied, true, 2300U, loop);
    CHECK(rAuto.httpStatus == 200 && rAuto.isStripAuto && !rAuto.stripPartyActive &&
          !rAuto.stripOverrideActive && !loop.hasPending());
  }
#endif

  // 11) setfeed / startAsyncFeedPoll validator (host < 128, 3x %XX token expansion < 512, ESP2-H2)
  {
    std::string fullUrl;
    std::string host;

    // Valid standard Apps Script URL + token
    CHECK(validateFeedUrlAndToken(
              "https://script.google.com/macros/s/AKfycbx123/exec",
              "sec_tok-1.2~3",
              &fullUrl,
              &host) == FeedUrlValidationResult::Ok);
    CHECK(host == "script.google.com");
    CHECK(fullUrl == "https://script.google.com/macros/s/AKfycbx123/exec?token=sec_tok-1.2~3");

    // Existing query param uses '&' separator; existing token= is preserved without duplication
    CHECK(validateFeedUrlAndToken(
              "https://script.google.com:443/macros/s/abc/exec?v=1",
              "a+b",
              &fullUrl,
              &host) == FeedUrlValidationResult::Ok);
    CHECK(host == "script.google.com");
    CHECK(fullUrl == "https://script.google.com:443/macros/s/abc/exec?v=1&token=a%2Bb");

    CHECK(validateFeedUrlAndToken(
              "https://script.google.com/macros/s/abc/exec?token=inline",
              "ignored",
              &fullUrl,
              &host) == FeedUrlValidationResult::Ok);
    CHECK(fullUrl == "https://script.google.com/macros/s/abc/exec?token=inline");

    // Empty / non-HTTPS / userinfo '@' / non-443 port / whitespace rejected
    CHECK(validateFeedUrlAndToken("", "tok") == FeedUrlValidationResult::EmptyUrl);
    CHECK(validateFeedUrlAndToken("http://script.google.com/exec", "tok") ==
          FeedUrlValidationResult::InvalidHttpsUrl);
    CHECK(validateFeedUrlAndToken("https://", "tok") ==
          FeedUrlValidationResult::InvalidHttpsUrl);
    CHECK(validateFeedUrlAndToken("https:///exec", "tok") ==
          FeedUrlValidationResult::InvalidHttpsUrl);
    CHECK(validateFeedUrlAndToken("https://user:pass@script.google.com/exec", "tok") ==
          FeedUrlValidationResult::InvalidHttpsUrl);
    CHECK(validateFeedUrlAndToken("https://script.google.com:8443/exec", "tok") ==
          FeedUrlValidationResult::InvalidHttpsUrl);
    CHECK(validateFeedUrlAndToken("https://script.google.com/my exec", "tok") ==
          FeedUrlValidationResult::InvalidHttpsUrl);

    // Host length boundary: 127 chars (< 128) OK, 128 chars (>= 128) HostTooLong
    const std::string host127 = std::string(123U, 'a') + ".com";  // 127 chars
    const std::string host128 = std::string(124U, 'a') + ".com";  // 128 chars
    CHECK(host127.size() == 127U && host128.size() == 128U);
    CHECK(validateFeedUrlAndToken("https://" + host127 + "/exec", "t", &fullUrl, &host) ==
          FeedUrlValidationResult::Ok);
    CHECK(host == host127);
    CHECK(validateFeedUrlAndToken("https://" + host128 + "/exec", "t") ==
          FeedUrlValidationResult::HostTooLong);

    // 3x %XX URL-encode expansion boundary against 512-byte HttpsJobRequest::url buffer:
    // Base "https://script.google.com/macros/s/exec" (39B) + "?token=" (7B) = 46B prefix.
    // 155 '+' chars (<= 255B CLI line!) expand 3x to 465B -> 46 + 465 = 511B (< 512B) => Ok!
    // 156 '+' chars (<= 255B CLI line!) expand 3x to 468B -> 46 + 468 = 514B (>= 512B) => RequestUrlTooLong!
    const std::string base39 = "https://script.google.com/macros/s/exec";
    CHECK(base39.size() == 39U);
    const std::string plus155(155U, '+');
    const std::string plus156(156U, '+');
    CHECK(validateFeedUrlAndToken(base39, plus155, &fullUrl, nullptr) ==
          FeedUrlValidationResult::Ok);
    CHECK(fullUrl.size() == 511U);
    CHECK(validateFeedUrlAndToken(base39, plus156) ==
          FeedUrlValidationResult::RequestUrlTooLong);

    // Exact 511B vs 512B boundary with unreserved ASCII token
    CHECK(validateFeedUrlAndToken(base39, std::string(465U, 'x'), &fullUrl, nullptr) ==
          FeedUrlValidationResult::Ok);
    CHECK(fullUrl.size() == 511U);
    CHECK(validateFeedUrlAndToken(base39, std::string(466U, 'x')) ==
          FeedUrlValidationResult::RequestUrlTooLong);
  }

  std::printf("PASS: HttpRequestUtils (%d/%d assertions passed)\n", g_assertions, g_assertions);
  return 0;
}
