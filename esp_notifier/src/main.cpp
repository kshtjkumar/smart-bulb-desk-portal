#include <Arduino.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <NetworkServer.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_random.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <soc/gpio_reg.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <sys/time.h>

#include "bulb_config.h"
#include "bulb_health.h"
#include "bulb_pacing_policy.h"
#include "http_request_utils.h"
#include "magichome_strip.h"
#include "net_eof_utils.h"
#include "oled_ssd1306.h"
#include "oled_ui.h"
#include "portal_fsm.h"
#include "rotary_decoder.h"
#include "serial_auth.h"
#include "sleep_scheduler.h"
#include "strip_scheduler.h"
#include "tuya_bulb.h"
#include "tuya_protocol.h"
#include "watchdog_policy.h"

#if __has_include("secrets.h")
#include "secrets.h"
#endif

#ifndef WIFI_SSID
#define WIFI_SSID "esp_iot_ap"
#endif
#ifndef WIFI_PASS
#define WIFI_PASS ""
#endif
#ifndef BULB_IP
#define BULB_IP "192.168.4.12"
#endif
#ifndef BULB_ID
#define BULB_ID ""
#endif
#ifndef BULB_LOCAL_KEY
#define BULB_LOCAL_KEY ""
#endif
#ifndef BULB_VERSION
#define BULB_VERSION 0
#endif
#ifndef FEED_URL
#define FEED_URL ""
#endif
#ifndef FEED_TOKEN
#define FEED_TOKEN ""
#endif
#ifndef WEBHOOK_TOKEN
#define WEBHOOK_TOKEN ""
#endif
#ifndef MASTER_PASS
#define MASTER_PASS ""
#endif
#ifndef STRIP_MAC
#define STRIP_MAC ""
#endif

// Phase 2 hardware: M274 rotary (CLK=4, DT=5, SW=6) + 0.96" I2C Blue OLED (SDA=11, SCL=9) + onboard RGB LED on ESP32-S3
#define ENABLE_PORTAL_HW 1

namespace {

const char* effectiveStripMac() {
  return (STRIP_MAC[0] != '\0') ? STRIP_MAC : bulbcfg::kLedStrip.mac;
}

constexpr const char* kNvsNamespace = "notifier";
constexpr uint32_t kWifiReconnectMs = 10000;
constexpr uint32_t kFeedPollIntervalMs = 60000;
constexpr uint32_t kTaskWatchdogTimeoutMs = 60000;
constexpr size_t kMaxCliLine = 256;
constexpr size_t kMaxFeedBodyBytes = 4096;
constexpr size_t kMaxMarketBodyBytes = 8192;
constexpr uint8_t kHttpsHandshakeTimeoutSec = 5;
constexpr int32_t kHttpsConnectTimeoutMs = 2500;
constexpr uint16_t kHttpsReadTimeoutMs = 4500;
constexpr uint32_t kHttpsBodyDeadlineMs = 6000;
constexpr uint32_t kScheduleRetryIntervalMs = 30000;
constexpr uint32_t kSirenRetryIntervalMs = 5000;
constexpr uint32_t kStripRetryBackoffMs = 30000;
constexpr uint32_t kStripMaxRetryBackoffMs = 300000;
constexpr uint32_t kStripRefreshIntervalMs = 300000;
constexpr uint32_t kStripOffHealIntervalMs = 900000;
constexpr uint32_t kStripManualOverrideMs = 300000;
constexpr uint32_t kNightBulbPollIntervalMs = 30000;
constexpr const char* kMarketUrlPrimary =
    "https://query1.finance.yahoo.com/v8/finance/chart/%5EBSESN?interval=1d&range=1d";
constexpr const char* kMarketUrlFallback =
    "https://query2.finance.yahoo.com/v8/finance/chart/%5EBSESN?interval=1d&range=1d";
constexpr uint32_t kMarketPollActiveMs = 60000;
constexpr uint32_t kMarketRetryActiveBackoffMs = 60000;
constexpr uint32_t kMarketPollIdleMs = 1800000;
constexpr uint32_t kMarketRetryIdleBackoffMs = 300000;
constexpr uint8_t kMaxScheduledOfflineAttempts = 2U;
constexpr uint32_t kMinUnsolicitedHealthPollGapMs = 5000UL;
constexpr uint32_t kHttpAlertCooldownMs = 5000UL;
constexpr uint8_t kMaxPortalDirtyOfflineRetries = 4U;

struct ScopedBoolGuard {
  bool& flag;
  explicit ScopedBoolGuard(bool& f) : flag(f) { flag = true; }
  ~ScopedBoolGuard() { flag = false; }
};

inline uint32_t nonZeroMs(uint32_t ts) {
  return (ts != 0U) ? ts : 0xFFFFFFFFU;
}

Preferences g_prefs;
hotspot::SerialAuth g_serialAuth;
NetworkServer g_httpServer(80);
PortalStateMachine g_portal;
TuyaBulbClient g_bulb;
MagicHomeStripClient g_strip;

String g_wifiSsid;
String g_wifiPass;
String g_bulbIp;
String g_bulbId;
String g_bulbKey;
int g_bulbVerInt = 0;  // 0 = auto, 33, 34, 35
String g_stripIp;
String g_feedUrl;
String g_feedToken;
String g_webhookToken;

String g_lastMeetingId;
String g_lastGmailId;
bool g_gmailSeeded = false;

bool g_wifiConnecting = false;
bool g_wasWifiConnected = false;
bool g_ntpConfigured = false;
bool g_clockSynced = false;
bool g_wdtEnabled = false;
esp_reset_reason_t g_resetReason = ESP_RST_UNKNOWN;
uint32_t g_lastWifiAttemptMs = 0;
uint32_t g_lastFeedPollMs = 0;
uint32_t g_lastSleepCheckMs = 0;
uint32_t g_lastSleepAttemptMs = 0;
uint32_t g_lastSirenCheckMs = 0;
uint32_t g_lastSirenAttemptMs = 0;
uint32_t g_healthBootAnchorMs = 0;
uint32_t g_lastHealthScheduleCheckMs = 0;
uint32_t g_lastHealthOffAttemptMs = 0;
uint32_t g_lastHealthPowerPollMs = 0;
uint32_t g_unsolicitedStatusMs = 0;
bool g_firstFeedPollDone = false;
bool g_firstHealthPowerPollDone = false;
bool g_unsolicitedStatusSeen = false;

WatchdogPolicy g_watchdog;
SleepScheduler g_sleepScheduler;
MidnightSirenScheduler g_sirenScheduler;
BulbHealthPolicy g_bulbHealth;
bool g_alertRunning = false;
bool g_bulbBusy = false;
bool g_stripConfigured = false;
bool g_stripCliBusy = false;

struct QueuedAlert {
  AlertKind kind = AlertKind::Calendar;
  bool skipIfOff = false;
};
constexpr size_t kAlertQueueCap = 4U;
QueuedAlert g_alertQueue[kAlertQueueCap];
size_t g_alertQueueLen = 0U;

MarketSnapshot g_market;
double g_marketPrice = 0.0;
bool g_bulbStateKnown = false;
bool g_bulbIsOn = false;
uint8_t g_bulbPollFailStreak = 0;
bool g_stripAppliedValid = false;
StripTarget g_stripLastApplied;
bool g_stripAttemptTargetValid = false;
StripTarget g_stripLastAttemptTarget;
bool g_stripAutoPrevAttemptValid = false;
StripTarget g_stripAutoPrevAttemptTarget;
uint32_t g_lastStripCheckMs = 0;
uint32_t g_lastStripAttemptMs = 0;
uint32_t g_lastStripApplyMs = 0;
uint8_t g_stripFailStreak = 0;
StripOverridePolicy g_stripOverride;
bool g_hasStripGestureFailed = false;
uint32_t g_lastStripGestureFailMs = 0;
notifier::StripControlLoop g_stripGestureLoop;
bool g_firstMarketPollDone = false;
uint32_t g_lastMarketPollMs = 0;
bool g_lastMarketPollOk = false;
uint8_t g_marketFailStreak = 0;
uint32_t g_lastAlertFinishedMs = 0;
int64_t g_sirenFailDay = -1LL;
uint8_t g_sirenFailAttempts = 0U;
int64_t g_sleepFailDay = -1LL;
uint8_t g_sleepFailAttempts = 0U;
int64_t g_healthOffFailDay = -1LL;
HealthOffReason g_healthOffFailReason = HealthOffReason::None;
uint8_t g_healthOffFailAttempts = 0U;
httputil::HttpAuthBackoffTable g_httpAuthBackoff;

uint32_t currentMarketActiveRetryBackoffMs() {
  if (g_marketFailStreak <= 1U) {
    return kMarketRetryActiveBackoffMs;
  }
  if (g_marketFailStreak == 2U) {
    return 120000UL;
  }
  return 300000UL;
}

uint32_t currentBulbHealthPollBackoffMs(uint32_t basePollMs) {
  if (g_bulbPollFailStreak <= 1U) {
    return basePollMs;
  }
  if (g_bulbPollFailStreak == 2U) {
    return std::max<uint32_t>(basePollMs, 60000UL);
  }
  if (g_bulbPollFailStreak == 3U) {
    return std::max<uint32_t>(basePollMs, 120000UL);
  }
  return std::max<uint32_t>(basePollMs, 300000UL);
}

char g_cliBuf[kMaxCliLine];
size_t g_cliLen = 0;
bool g_cliOverflow = false;

String readPrefOrDefault(const char* key, const char* fallback) {
  if (g_prefs.getType(key) == PT_STR) {
    return g_prefs.getString(key, "");
  }
  return String(fallback);
}

int readPrefIntOrDefault(const char* key, int fallback) {
  if (g_prefs.getType(key) == PT_I32) {
    return g_prefs.getInt(key, fallback);
  }
  return fallback;
}

bool writeNvsString(const char* key, const String& value) {
  if (value.length() == 0) {
    g_prefs.putString(key, "");
    return g_prefs.getType(key) == PT_STR && g_prefs.getString(key, "x").length() == 0;
  }
  return g_prefs.putString(key, value) == value.length();
}

int normalizeVersionCode(double v) {
  if (v == 33.0 || (v > 3.25 && v < 3.35)) {
    return 33;
  }
  if (v == 34.0 || (v > 3.35 && v < 3.45)) {
    return 34;
  }
  if (v == 35.0 || (v > 3.45 && v < 3.55)) {
    return 35;
  }
  return 0;
}

int parseVersionArg(const String& raw, bool& valid) {
  valid = true;
  if (raw == "0" || raw == "auto") {
    return 0;
  }
  if (raw == "33" || raw == "3.3") {
    return 33;
  }
  if (raw == "34" || raw == "3.4") {
    return 34;
  }
  if (raw == "35" || raw == "3.5") {
    return 35;
  }
  valid = false;
  return 0;
}

tuya::ProtocolVersion codeToProtocolVersion(int code) {
  switch (code) {
    case 33:
      return tuya::ProtocolVersion::V33;
    case 34:
      return tuya::ProtocolVersion::V34;
    case 35:
      return tuya::ProtocolVersion::V35;
    case 0:
    default:
      return tuya::ProtocolVersion::Auto;
  }
}

bool constantTimeTokenMatch(const String& provided, const String& expected) {
  const size_t lenA = provided.length();
  const size_t lenB = expected.length();
  if (lenB == 0 || lenA == 0) {
    return false;
  }
  const size_t maxLen = std::max(lenA, lenB);
  volatile uint8_t diff = static_cast<uint8_t>((lenA ^ lenB) & 0xFFu);
  if (lenA != lenB) {
    diff = 1;
  }
  for (size_t i = 0; i < maxLen; ++i) {
    const uint8_t chA = i < lenA ? static_cast<uint8_t>(provided[i]) : 0;
    const uint8_t chB = i < lenB ? static_cast<uint8_t>(expected[i]) : 0;
    diff = static_cast<uint8_t>(diff | static_cast<uint8_t>(chA ^ chB));
  }
  return diff == 0;
}

const char* httpReasonPhrase(int code) {
  switch (code) {
    case 200:
      return "OK";
    case 202:
      return "Accepted";
    case 204:
      return "No Content";
    case 400:
      return "Bad Request";
    case 401:
      return "Unauthorized";
    case 404:
      return "Not Found";
    case 405:
      return "Method Not Allowed";
    case 408:
      return "Request Timeout";
    case 409:
      return "Conflict";
    case 413:
      return "Payload Too Large";
    case 429:
      return "Too Many Requests";
    case 431:
      return "Request Header Fields Too Large";
    case 502:
      return "Bad Gateway";
    case 503:
      return "Service Unavailable";
    default:
      return "Error";
  }
}

void sendHttpResponse(NetworkClient& client,
                      int code,
                      const char* contentType,
                      const std::string& origin,
                      const String& body) {
  String hdr;
  hdr.reserve(256U + body.length());
  hdr += "HTTP/1.1 ";
  hdr += String(code);
  hdr += ' ';
  hdr += httpReasonPhrase(code);
  hdr += "\r\nContent-Type: ";
  hdr += contentType;
  hdr += "\r\nContent-Length: ";
  hdr += String(body.length());
  hdr += "\r\nConnection: close\r\n";
  if (httputil::isAllowedCorsOrigin(origin)) {
    hdr += "Access-Control-Allow-Origin: ";
    hdr += origin.c_str();
    hdr += "\r\nVary: Origin\r\nAccess-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
           "Access-Control-Allow-Headers: Content-Type, X-Auth-Token\r\n";
  }
  hdr += "\r\n";
  if (body.length() > 0) {
    hdr += body;
  }
  client.write(reinterpret_cast<const uint8_t*>(hdr.c_str()), hdr.length());
  client.flush();
}

void sendHttpJson(NetworkClient& client,
                  int code,
                  const std::string& origin,
                  const JsonDocument& doc) {
  String body;
  serializeJson(doc, body);
  sendHttpResponse(client, code, "application/json", origin, body);
}

void sendHttpJsonError(NetworkClient& client,
                       int code,
                       const std::string& origin,
                       const char* msg) {
  JsonDocument doc;
  doc["ok"] = false;
  doc["error"] = msg;
  sendHttpJson(client, code, origin, doc);
}

bool parseAlertKindString(const String& raw, AlertKind& outKind) {
  String s = raw;
  s.toLowerCase();
  if (s == "calendar") {
    outKind = AlertKind::Calendar;
    return true;
  }
  if (s == "gmail") {
    outKind = AlertKind::Gmail;
    return true;
  }
  if (s == "discord") {
    outKind = AlertKind::Discord;
    return true;
  }
  if (s == "sleep") {
    outKind = AlertKind::Sleep;
    return true;
  }
  if (s == "police" || s == "siren") {
    outKind = AlertKind::Police;
    return true;
  }
  return false;
}

const char* sleepActionToString(bulbcfg::SleepPostAction action) {
  switch (action) {
    case bulbcfg::SleepPostAction::Dim:
      return "dim";
    case bulbcfg::SleepPostAction::Off:
      return "off";
    case bulbcfg::SleepPostAction::Remind:
    default:
      return "remind";
  }
}

void configureBulbClient() {
  g_bulb.configure(g_bulbIp, g_bulbId, g_bulbKey, codeToProtocolVersion(g_bulbVerInt));
}

void connectWifi(bool force = false) {
  if (g_wifiSsid.length() == 0) {
    return;
  }
  const uint32_t now = millis();
  if (!force && g_wifiConnecting &&
      static_cast<uint32_t>(now - g_lastWifiAttemptMs) < kWifiReconnectMs) {
    return;
  }
  g_lastWifiAttemptMs = now;
  g_wifiConnecting = true;
  Serial.printf("[wifi] Connecting to '%s'...\n", g_wifiSsid.c_str());
  WiFi.disconnect(false, false);
  WiFi.setAutoReconnect(false);
  if (g_wifiPass.length() > 0) {
    WiFi.begin(g_wifiSsid.c_str(), g_wifiPass.c_str());
  } else {
    WiFi.begin(g_wifiSsid.c_str());
  }
  WiFi.setAutoReconnect(false);
}

void feedWatchdog();

constexpr uint32_t kPortalBulbMinBackoffMs = 1500UL;
constexpr uint32_t kPortalBulbMaxBackoffMs = 15000UL;
constexpr uint32_t kPortalUserQuietBgMs = 6000UL;          // Defer background polls for 6s after user input
constexpr uint32_t kPortalSelfEchoSuppressMs = 5000UL;     // Ignore self-triggered bulb CMD_STATUS echoes
constexpr uint32_t kInitialFeedPollDelayMs = 12000UL;      // Stagger boot TLS/TCP polls to prevent boot freeze
constexpr uint32_t kFastBootBulbSyncDelayMs = 1500UL;      // Fast non-discovery live bulb DPS->OLED sync post-Wi-Fi
constexpr uint32_t kInitialHealthPollDelayMs = 20000UL;
constexpr uint32_t kInitialMarketPollDelayMs = 28000UL;
constexpr uint32_t kPortalNvsSaveDebounceMs = 3000UL;      // Coalesce NVS visual saves >=3s after activity settles

bool g_portalBulbInBackoff = false;
uint8_t g_portalBulbFailStreak = 0;
uint32_t g_portalBulbFailMs = 0;
uint32_t g_portalDirtyTrackedRev = 0;
uint8_t g_portalDirtyFailCount = 0;
uint32_t g_lastPortalUserActiveMs = 0;
uint32_t g_lastPortalBulbWriteMs = 0;
bool g_portalLocalPowerOn = false;
bool g_inBackgroundBulbPoll = false;
bool g_fastBootBulbSyncAttempted = false;
uint32_t g_wifiConnectedSinceMs = 0;
uint32_t g_savedPortalPackedNvs = 0;
uint32_t g_pendingPortalPackedNvs = 0;
uint32_t g_pendingPortalPackedChangeMs = 0;
std::atomic<bool> g_portalUserActiveFlag{false};
notifier::IdempotentPowerRetryQueue g_powerQueue;
bool g_stripForceOffOnUnsyncedRelease = false;

static_assert(StripOverridePolicy::kMinSlotHoldMs ==
                  notifier::StripControlLoop::kMinSlotOverrideHoldMs,
              "StripOverridePolicy min-hold must match StripControlLoop");
static_assert(StripOverridePolicy::kPartyThermalCapMs ==
                  notifier::StripControlLoop::kPartyOverrideHoldMs,
              "StripOverridePolicy party thermal cap must match StripControlLoop");
static_assert(StripOverridePolicy::kUnsyncedFallbackCapMs ==
                  notifier::StripControlLoop::kOffOverrideHoldMs,
              "StripOverridePolicy unsynced fallback cap must match StripControlLoop");

void armStripManualOverride(uint32_t nowMs, uint32_t durationMs) {
  g_stripForceOffOnUnsyncedRelease = false;
  g_stripOverride.armTimed(nowMs, durationMs);
}

void armStripSlotManualOverride(uint32_t nowMs, bool partyOn) {
  g_stripForceOffOnUnsyncedRelease = false;
  const int64_t nowSec = static_cast<int64_t>(std::time(nullptr));
  g_stripOverride.armSlotAware(
      nowMs, partyOn, nowSec, bulbcfg::kSleepSchedule.tzOffsetMins, bulbcfg::kLedStrip);
}

void clearStripManualOverride() {
  const bool wasActive = g_stripOverride.isActive();
  g_stripOverride.reset();
  if (wasActive &&
      !SleepScheduler::isClockValid(static_cast<int64_t>(std::time(nullptr))) &&
      (!g_stripAppliedValid || g_stripLastApplied.powerOn)) {
    g_stripForceOffOnUnsyncedRelease = true;
  }
}

bool pollStripManualOverrideExpired(uint32_t nowMs) {
  const int64_t nowSec = static_cast<int64_t>(std::time(nullptr));
  if (!g_stripOverride.pollRelease(
          nowMs, nowSec, bulbcfg::kSleepSchedule.tzOffsetMins, bulbcfg::kLedStrip)) {
    return false;
  }
  if (!SleepScheduler::isClockValid(nowSec) &&
      (!g_stripAppliedValid || g_stripLastApplied.powerOn)) {
    g_stripForceOffOnUnsyncedRelease = true;
  }
  return true;
}

uint32_t remainingStripManualOverrideSec(uint32_t nowMs) {
  return g_stripOverride.remainingMaxCapSec(nowMs);
}

uint32_t currentPortalBulbBackoffMs() {
  if (g_portalBulbFailStreak <= 1U) {
    return kPortalBulbMinBackoffMs;
  }
  const uint8_t shift =
      std::min<uint8_t>(static_cast<uint8_t>(g_portalBulbFailStreak - 1U), 4U);
  return std::min<uint32_t>(kPortalBulbMinBackoffMs << shift, kPortalBulbMaxBackoffMs);
}

bool isPortalBulbInBackoff(uint32_t nowMs) {
  if (!g_portalBulbInBackoff) {
    return false;
  }
  if (static_cast<uint32_t>(nowMs - g_portalBulbFailMs) >= currentPortalBulbBackoffMs()) {
    g_portalBulbInBackoff = false;
    return false;
  }
  return true;
}

void resetPortalBulbBackoff() {
  g_portalBulbInBackoff = false;
  g_portalBulbFailStreak = 0;
  g_portalDirtyFailCount = 0;
}

void notePortalBulbFailure(uint32_t nowMs) {
  if (g_portalBulbFailStreak < 255U) {
    ++g_portalBulbFailStreak;
  }
  g_portalBulbInBackoff = true;
  g_portalBulbFailMs = nowMs;
}

void notePortalUserActivity(uint32_t nowMs) {
  g_lastPortalUserActiveMs = nonZeroMs(nowMs);
  g_portalUserActiveFlag.store(true, std::memory_order_relaxed);
}

void clearPendingBulbUnsolicitedPowerAndStatus() {
  g_bulb.consumeUnsolicitedStatus();
  bool unusedPower = false;
  (void)g_bulb.consumeUnsolicitedPowerSample(unusedPower);
  g_unsolicitedStatusSeen = false;
}

void notePortalLocalBulbWrite(uint32_t nowMs) {
  g_lastPortalBulbWriteMs = nonZeroMs(nowMs);
  clearPendingBulbUnsolicitedPowerAndStatus();
  ObservedBulbVisualState unusedVis;
  (void)g_bulb.consumeUnsolicitedVisualSample(unusedVis);
}

bool isPortalUserActive(uint32_t nowMs) {
  if (g_lastPortalUserActiveMs == 0U) {
    g_portalUserActiveFlag.store(false, std::memory_order_relaxed);
    return false;
  }
  if (static_cast<uint32_t>(nowMs - g_lastPortalUserActiveMs) < kPortalUserQuietBgMs) {
    return true;
  }
  g_lastPortalUserActiveMs = 0U;
  g_portalUserActiveFlag.store(false, std::memory_order_relaxed);
  return false;
}

bool hasUrgentPortalWork(uint32_t nowMs) {
  const bool liveDirtyReady = g_portal.isDirty() && !isPortalBulbInBackoff(nowMs);
  return isPortalUserActive(nowMs) || g_powerQueue.hasPending() ||
         g_portal.isPowerToggleRequested() || liveDirtyReady;
}

bool isPortalBulbSelfEchoWindow(uint32_t nowMs) {
  if (g_lastPortalBulbWriteMs == 0U) {
    return false;
  }
  if (static_cast<uint32_t>(nowMs - g_lastPortalBulbWriteMs) < kPortalSelfEchoSuppressMs) {
    return true;
  }
  g_lastPortalBulbWriteMs = 0U;
  return false;
}

struct PortalEmittedTuple {
  bool valid = false;
  bool warmWhite = false;
  int hueDeg = -1;
  int satPct = -1;
  int brightnessPct = -1;
  int tempPct = -1;
};
PortalEmittedTuple g_lastPortalEmitted;

void invalidatePortalEmittedTuple() {
  g_lastPortalEmitted.valid = false;
}

void recordPortalEmittedTuple(const PortalEmittedTuple& sent) {
  g_lastPortalEmitted = sent;
  g_lastPortalEmitted.valid = true;
}

PortalEmittedTuple snapshotPortalTuple(const PortalStateMachine& fsm) {
  PortalEmittedTuple t;
  t.valid = true;
  t.warmWhite = fsm.isWarmWhite();
  t.hueDeg = fsm.hueDeg();
  t.satPct = fsm.satPct();
  t.brightnessPct = fsm.brightnessPct();
  t.tempPct = fsm.tempPct();
  return t;
}

bool matchesPortalEmittedTuple(const PortalStateMachine& fsm) {
  if (!g_lastPortalEmitted.valid || !g_bulbStateKnown || !g_bulbIsOn) {
    return false;
  }
  if (g_lastPortalEmitted.warmWhite != fsm.isWarmWhite()) {
    return false;
  }
  if (fsm.isWarmWhite()) {
    return g_lastPortalEmitted.brightnessPct == fsm.brightnessPct() &&
           g_lastPortalEmitted.tempPct == fsm.tempPct();
  }
  return g_lastPortalEmitted.hueDeg == fsm.hueDeg() &&
         g_lastPortalEmitted.satPct == fsm.satPct() &&
         g_lastPortalEmitted.brightnessPct == fsm.brightnessPct();
}

void persistDiscoveredBulbIpIfChanged();
void pollPortalInputsFast();
void servicePortalInteractiveTick();
void serviceWatchdogTick();
void servicePendingPowerQueue(uint32_t now);
bool isPortalOledAwake();
void syncPortalPowerState(bool on, uint32_t nowMs, bool refreshOled = true);

void notePortalDirtyEmitFailure(uint32_t sentRev, uint32_t failNow) {
  notePortalBulbFailure(failNow);
  if (g_portal.stateRev() != sentRev) {
    g_portalDirtyTrackedRev = g_portal.stateRev();
    g_portalDirtyFailCount = 0;
    return;
  }
  if (g_portalDirtyTrackedRev != sentRev) {
    g_portalDirtyTrackedRev = sentRev;
    g_portalDirtyFailCount = 1U;
  } else if (g_portalDirtyFailCount < 255U) {
    ++g_portalDirtyFailCount;
  }
  if (g_portalDirtyFailCount >= kMaxPortalDirtyOfflineRetries) {
    g_portalDirtyFailCount = 0;
    g_portal.clearPendingEmit();
    g_bulbStateKnown = true;
    g_bulbIsOn = false;
    syncPortalPowerState(false, failNow, isPortalOledAwake());
    Serial.println("[portal] Bulb unreachable after 4 live retries; cleared pending dirty state.");
  }
}

void recordPortalBulbEmitSuccess(const PortalEmittedTuple& sentTuple,
                                 uint32_t sentRev,
                                 uint32_t doneNow) {
  resetPortalBulbBackoff();
  notePortalLocalBulbWrite(doneNow);
  recordPortalEmittedTuple(sentTuple);
  if (g_portal.stateRev() == sentRev) {
    g_portal.markBulbUpdateEmitted(doneNow);
  } else {
    // User spun/clicked knob while TCP send was in flight: keep dirty_ = true for next 90ms slot!
    g_portal.recordBulbEmitTimestampOnly(doneNow, sentRev);
  }
  g_bulbStateKnown = true;
  g_bulbIsOn = true;
  g_portalLocalPowerOn = true;
  g_bulbPollFailStreak = 0;
  (void)g_bulbHealth.onPowerSample(true, doneNow, bulbcfg::kBulbHealth);
  g_bulbHealth.markSessionBrightnessHandled();
}

bool emitPortalUpdateToBulb(PortalEmittedTuple& outSent, uint32_t& outSentRev) {
  if (!g_bulb.isConfigured() || g_alertRunning || g_bulbBusy) {
    return false;
  }
  outSent = snapshotPortalTuple(g_portal);
  outSentRev = g_portal.stateRev();
  g_bulbBusy = true;
  bool ok = false;
  if (outSent.warmWhite) {
    ok = g_bulb.setWhite(outSent.brightnessPct, outSent.tempPct, true, serviceWatchdogTick);
  } else {
    ok = g_bulb.setHsv(static_cast<double>(outSent.hueDeg),
                       static_cast<double>(outSent.satPct),
                       static_cast<double>(outSent.brightnessPct),
                       true,
                       serviceWatchdogTick);
  }
  persistDiscoveredBulbIpIfChanged();
  g_bulbBusy = false;
  return ok;
}

void flushPortalBulbUpdateIfReady(uint32_t now) {
  // Never block bulb updates on g_stripBusy or background cloud HTTPS (independent sockets/tasks)
  if (isPortalBulbInBackoff(now) || g_alertRunning || g_bulbBusy ||
      g_powerQueue.hasPending() || WiFi.status() != WL_CONNECTED || !g_bulb.isConfigured()) {
    return;
  }
  if (!g_portal.canEmitBulbUpdate(now)) {
    return;
  }
  // Closed-loop single-frame-in-flight backpressure + two-gear (160ms stream / 85ms settle) pacer
  (void)g_bulb.pollLivePipeReady(now);
  if (!g_bulb.livePacer().canEmit(now, g_portal.lastInputMs(), g_portal.isForceFlushPending())) {
    return;
  }
  if (matchesPortalEmittedTuple(g_portal)) {
    g_portal.markBulbUpdateEmitted(now);
    return;
  }
  PortalEmittedTuple sentTuple;
  uint32_t sentRev = 0U;
  if (emitPortalUpdateToBulb(sentTuple, sentRev)) {
    recordPortalBulbEmitSuccess(sentTuple, sentRev, millis());
  } else {
    notePortalDirtyEmitFailure(sentRev, millis());
  }
}

#if ENABLE_PORTAL_HW && defined(CONFIG_IDF_TARGET_ESP32S3)
constexpr uint8_t kPortalPinClk = 4;
constexpr uint8_t kPortalPinDt = 5;
constexpr uint8_t kPortalPinSw = 6;
constexpr int kPortalPinOledSda = 11;
constexpr int kPortalPinOledScl = 9;
constexpr uint32_t kPortalLedIdleMs = 15000UL;
constexpr uint32_t kPortalOledIdleMs = 25000UL;
constexpr uint32_t kPortalOledMinFrameMs = 33UL;     // 30 FPS coalesced 400kHz I2C frame cap
constexpr uint32_t kPortalOledRefreshMs = 1000UL;
constexpr uint32_t kPortalOledReprobeMs = 5000UL;
constexpr uint32_t kPortalSerialLogMinMs = 250UL;    // Max 4 serial lines/s during rapid spins
constexpr uint32_t kBedsideToastMs = 3500UL;
static_assert(kPortalPinClk < 32U && kPortalPinDt < 32U && kPortalPinSw < 32U,
              "GPIO_IN_REG bitmask read requires GPIO pins < 32");

RotaryDecoder g_rotary(2);
notifier::ButtonEdgeReplayBuffer g_swEdgeBuffer;
std::atomic<int32_t> g_encoderSteps{0};
std::atomic<uint32_t> g_encoderIsrHits{0};
std::atomic<uint32_t> g_swIsrHits{0};
std::atomic<uint32_t> g_clkLowHits{0};
std::atomic<uint32_t> g_dtLowHits{0};
bool g_portalLedActive = false;
uint32_t g_portalLedStartMs = 0;

oledui::Ssd1306Driver g_oled;
oledui::Canvas128x64 g_oledCanvas;
bool g_oledAwake = false;
bool g_oledDirty = false;
bool g_oledWakeRequested = false;
bool g_oledReprobeRequested = false;
uint32_t g_oledWakeMs = 0;
uint32_t g_oledLastFlushMs = 0;
uint32_t g_oledLastProbeMs = 0;
oledui::OledPowerRetryGate g_oledPowerRetryGate;
bool g_portalLogPending = false;
int32_t g_portalLogPendingSteps = 0;
uint32_t g_portalLastLogMs = 0;
AlertKind g_activeAlertKind = AlertKind::Calendar;
bool g_bedsideToastActive = false;
uint32_t g_bedsideToastStartMs = 0;
bool g_bedsideToastTargetOn = false;
bool g_stripToastActive = false;
uint32_t g_stripToastStartMs = 0;
bool g_stripToastPartyOn = false;

void setPortalActiveAlertKind(AlertKind kind) {
  g_activeAlertKind = kind;
}

const char* alertKindToOledBanner(AlertKind kind) {
  switch (kind) {
    case AlertKind::Calendar: return "CALENDAR";
    case AlertKind::Gmail:    return "GMAIL";
    case AlertKind::Discord:  return "DISCORD";
    case AlertKind::Sleep:    return "SLEEP";
    case AlertKind::Police:   return "POLICE!";
    default:                  return "ALERT";
  }
}

void buildOledSnapshot(uint32_t nowMs, oledui::OledSnapshot& out) {
  const int64_t nowSec = static_cast<int64_t>(std::time(nullptr));
  SleepScheduler::formatLocalHHMM(
      nowSec, bulbcfg::kSleepSchedule.tzOffsetMins, out.localTime, sizeof(out.localTime));
  out.wifiConnected = (WiFi.status() == WL_CONNECTED);
  out.bulbConfigured = g_bulb.isConfigured();
  out.bulbConnected = g_bulb.isConnected();
  out.bulbOn = g_bulbStateKnown ? g_bulbIsOn : g_portalLocalPowerOn;
  out.portalMode = g_portal.mode();
  out.hueDeg = g_portal.hueDeg();
  out.brightnessPct = g_portal.brightnessPct();
  out.tempPct = g_portal.tempPct();
  out.warmWhite = g_portal.isWarmWhite();
  out.alertActive = g_alertRunning;
  std::snprintf(out.alertName, sizeof(out.alertName), "%s",
                alertKindToOledBanner(g_activeAlertKind));
  if (g_bedsideToastActive &&
      static_cast<uint32_t>(nowMs - g_bedsideToastStartMs) >= kBedsideToastMs) {
    g_bedsideToastActive = false;
  }
  if (g_stripToastActive &&
      static_cast<uint32_t>(nowMs - g_stripToastStartMs) >= kBedsideToastMs) {
    g_stripToastActive = false;
  }
  out.bedsideToastActive = g_bedsideToastActive;
  out.bedsideTargetOn = g_bedsideToastTargetOn;
  out.stripToastActive = g_stripToastActive;
  out.stripToastPartyOn = g_stripToastPartyOn;
  out.marketValid = g_market.valid;
  out.marketChangePct = g_market.changePct;
  const char* stripStr =
      (bulbcfg::kLedStrip.enabled && g_stripAppliedValid && g_stripLastApplied.powerOn)
          ? StripScheduler::modeToString(g_stripLastApplied.mode)
          : "OFF";
  std::snprintf(out.stripMode, sizeof(out.stripMode), "%s", stripStr);
}

void handlePortalOledDetached() {
  g_oledAwake = false;
  g_oledDirty = false;
  g_oledWakeRequested = false;
  g_oledPowerRetryGate.reset();
  g_portal.setScreenAwake(false);
}

void refreshPortalOled(uint32_t nowMs, bool forceWake = false, bool forceFlush = false) {
  if (forceWake) {
    g_oledWakeMs = nowMs;
  }
  if (!g_oled.isAvailable()) {
    g_oledAwake = false;
    return;
  }
  if (forceWake) {
    if (!g_oledAwake) {
      if (!g_oledPowerRetryGate.canAttempt(nowMs)) {
        g_oledWakeRequested = true;
        return;
      }
      if (!g_oled.setSleep(false)) {
        const uint32_t failNow = millis();
        g_oledLastFlushMs = failNow;
        if (!g_oled.isAvailable()) {
          handlePortalOledDetached();
        } else {
          g_oledPowerRetryGate.recordFailure(failNow);
          g_oledWakeRequested = true;
        }
        return;
      }
      g_oledPowerRetryGate.recordSuccess();
      g_oledAwake = true;
      forceFlush = true;
    }
    g_portal.setScreenAwake(true);
  }
  if (!g_oledAwake) {
    return;
  }
  // Clear dirty/wake BEFORE snapshotting so re-entrant pollPortalInputsFast() during flush()
  // can safely re-set g_oledDirty = true without having its update overwritten!
  g_oledDirty = false;
  g_oledWakeRequested = false;
  oledui::OledSnapshot snap;
  buildOledSnapshot(nowMs, snap);
  oledui::renderStatusScreen(g_oledCanvas, snap);
  const bool flushed = g_oled.flush(g_oledCanvas, []() {
    feedWatchdog();
    pollPortalInputsFast();
  }, forceFlush);
  g_oledLastFlushMs = millis();
  if (!flushed) {
    if (!g_oled.isAvailable()) {
      handlePortalOledDetached();
    } else {
      g_oledDirty = true;
    }
  }
}

void sleepPortalOled() {
  if (!g_oled.isAvailable()) {
    handlePortalOledDetached();
    return;
  }
  if (!g_oledAwake) {
    return;
  }
  const uint32_t nowMs = millis();
  if (!g_oledPowerRetryGate.canAttempt(nowMs)) {
    return;
  }
  if (g_oled.setSleep(true)) {
    g_oledPowerRetryGate.recordSuccess();
    g_oledAwake = false;
    g_portal.setScreenAwake(false);
  } else {
    const uint32_t failNow = millis();
    g_oledLastFlushMs = failNow;
    if (!g_oled.isAvailable()) {
      handlePortalOledDetached();
    } else {
      g_oledPowerRetryGate.recordFailure(failNow);
    }
  }
}

bool reinitPortalOled(uint32_t nowMs) {
  g_oledPowerRetryGate.reset();
  const bool ok = g_oled.begin(kPortalPinOledSda, kPortalPinOledScl);
  g_oledAwake = ok;
  if (ok) {
    g_oledWakeMs = nowMs;
    g_portal.setScreenAwake(true);
    refreshPortalOled(nowMs, true, true);
  } else if (!hasUrgentPortalWork(nowMs)) {
    g_portal.setScreenAwake(false);
  }
  return ok;
}

void showBedsideWaveToast(bool targetOn, uint32_t nowMs) {
  g_stripToastActive = false;
  g_bedsideToastActive = true;
  g_bedsideToastStartMs = nowMs;
  g_bedsideToastTargetOn = targetOn;
  refreshPortalOled(nowMs, true, true);
}

void clearBedsideWaveToast(uint32_t nowMs) {
  if (g_bedsideToastActive) {
    g_bedsideToastActive = false;
    if (isPortalOledAwake()) {
      refreshPortalOled(nowMs, false, false);
    }
  }
}

void showBedsideStripToast(bool partyOn, uint32_t nowMs) {
  g_bedsideToastActive = false;
  g_stripToastActive = true;
  g_stripToastStartMs = nowMs;
  g_stripToastPartyOn = partyOn;
  refreshPortalOled(nowMs, true, true);
}

void clearBedsideStripToast(uint32_t nowMs) {
  if (g_stripToastActive) {
    g_stripToastActive = false;
    if (isPortalOledAwake()) {
      refreshPortalOled(nowMs, false, false);
    }
  }
}

bool togglePortalOledFlip(uint32_t nowMs) {
  const bool nextFlip = !g_oled.isFlipped180();
  if (g_prefs.putBool("oled_flip", nextFlip) != 1U) {
    return false;
  }
  if (!g_oled.applyFlip180(nextFlip)) {
    if (!g_oled.isAvailable()) {
      handlePortalOledDetached();
    }
    return false;
  }
  if (g_oled.isAvailable()) {
    refreshPortalOled(nowMs, true, true);
  }
  return true;
}

bool isPortalOledFlipped() { return g_oled.isFlipped180(); }
bool isPortalOledAvailable() { return g_oled.isAvailable(); }
bool isPortalOledAwake() { return g_oled.isAvailable() && g_oledAwake; }

void IRAM_ATTR onPortalEncoderIsr() {
  g_encoderIsrHits.fetch_add(1U, std::memory_order_relaxed);
  const uint32_t gpioIn = REG_READ(GPIO_IN_REG);
  const uint8_t clk = static_cast<uint8_t>((gpioIn >> kPortalPinClk) & 1U);
  const uint8_t dt = static_cast<uint8_t>((gpioIn >> kPortalPinDt) & 1U);
  if (clk == 0U) {
    g_clkLowHits.fetch_add(1U, std::memory_order_relaxed);
  }
  if (dt == 0U) {
    g_dtLowHits.fetch_add(1U, std::memory_order_relaxed);
  }
  const int8_t step = g_rotary.update(clk, dt);
  if (step != 0) {
    g_encoderSteps.fetch_add(static_cast<int32_t>(step), std::memory_order_relaxed);
  }
}

void IRAM_ATTR onPortalSwitchIsr() {
  g_swIsrHits.fetch_add(1U, std::memory_order_relaxed);
  const uint32_t gpioIn = REG_READ(GPIO_IN_REG);
  const bool pressed = (((gpioIn >> kPortalPinSw) & 1U) == 0U);
  const uint32_t nowMs =
      static_cast<uint32_t>(static_cast<uint64_t>(esp_timer_get_time()) / 1000ULL);
  (void)g_swEdgeBuffer.pushFromIsr(pressed, nowMs);
}

void printPortalDiag() {
  Serial.printf(
      "[portal] clk=%d dt=%d sw=%d isr=%lu sw_isr=%lu clk0=%lu dt0=%lu mode=%s hue=%d br=%d temp=%d white=%s "
      "oled=%s(0x%02X,ic=%s,st=0x%02X,sda=%d[pu=%d],scl=%d[pu=%d],awake=%s,fails=%u)\n",
      digitalRead(kPortalPinClk),
      digitalRead(kPortalPinDt),
      digitalRead(kPortalPinSw),
      static_cast<unsigned long>(g_encoderIsrHits.load(std::memory_order_relaxed)),
      static_cast<unsigned long>(g_swIsrHits.load(std::memory_order_relaxed)),
      static_cast<unsigned long>(g_clkLowHits.load(std::memory_order_relaxed)),
      static_cast<unsigned long>(g_dtLowHits.load(std::memory_order_relaxed)),
      PortalStateMachine::modeToString(g_portal.mode()),
      g_portal.hueDeg(),
      g_portal.brightnessPct(),
      g_portal.tempPct(),
      g_portal.isWarmWhite() ? (g_portal.isTubeWhite() ? "TUBE" : "WARM") : "NO",
      g_oled.isAvailable() ? "OK" : "OFF",
      static_cast<unsigned>(g_oled.address()),
      g_oled.isSh1106() ? "SH1106" : "SSD1306",
      static_cast<unsigned>(g_oled.statusReg()),
      g_oled.activeSda(),
      g_oled.sdaPullupDetected() ? 1 : 0,
      g_oled.activeScl(),
      g_oled.sclPullupDetected() ? 1 : 0,
      g_oledAwake ? "YES" : "NO",
      static_cast<unsigned>(g_oled.failStreak()));
}

void writePortalPreviewLed(uint8_t r, uint8_t g, uint8_t b) {
#ifdef RGB_BUILTIN
  rgbLedWrite(RGB_BUILTIN, r, g, b);
#else
  (void)r;
  (void)g;
  (void)b;
#endif
}

void renderPortalDisplay(const PortalStateMachine& fsm) {
  if (!g_portalLedActive) {
    writePortalPreviewLed(0, 0, 0);
    return;
  }
  if (fsm.mode() == PortalMode::ALERT_ACTIVE) {
    writePortalPreviewLed(32, 32, 32);
    return;
  }
  if (fsm.isWarmWhite()) {
    const uint8_t scale = static_cast<uint8_t>(
        std::max(6, std::min(56, (fsm.brightnessPct() * 56) / 100)));
    if (fsm.isTubeWhite()) {
      writePortalPreviewLed(scale, scale, scale);
    } else {
      writePortalPreviewLed(scale, static_cast<uint8_t>((scale * 72U) / 100U),
                            static_cast<uint8_t>((scale * 30U) / 100U));
    }
    return;
  }
  const PreviewRgb rgb =
      hsvToPreviewRgb(fsm.hueDeg(), fsm.satPct(), fsm.brightnessPct(), 64U);
  writePortalPreviewLed(rgb.r, rgb.g, rgb.b);
}

void wakePortalPreviewLed(uint32_t nowMs) {
  g_portalLedActive = true;
  g_portalLedStartMs = nowMs;
  renderPortalDisplay(g_portal);
  refreshPortalOled(nowMs, true, false);
}

void syncPortalPowerState(bool on, uint32_t nowMs, bool refreshOled) {
  g_portalLocalPowerOn = on;
  if (!on) {
    invalidatePortalEmittedTuple();
    g_portal.clearPendingEmit();
    g_portalLedActive = false;
    writePortalPreviewLed(0, 0, 0);
  } else {
    g_portalLedActive = true;
    g_portalLedStartMs = nowMs;
    renderPortalDisplay(g_portal);
  }
  if (refreshOled) {
    refreshPortalOled(nowMs, true, false);
  }
}

void initPortalHardware() {
  pinMode(kPortalPinClk, INPUT_PULLUP);
  pinMode(kPortalPinDt, INPUT_PULLUP);
  pinMode(kPortalPinSw, INPUT_PULLUP);
  g_rotary.reset(static_cast<uint8_t>(digitalRead(kPortalPinClk)),
                 static_cast<uint8_t>(digitalRead(kPortalPinDt)));
  g_swEdgeBuffer.reset();
  g_encoderSteps.store(0, std::memory_order_relaxed);
  attachInterrupt(digitalPinToInterrupt(kPortalPinClk), onPortalEncoderIsr, CHANGE);
  attachInterrupt(digitalPinToInterrupt(kPortalPinDt), onPortalEncoderIsr, CHANGE);
  attachInterrupt(digitalPinToInterrupt(kPortalPinSw), onPortalSwitchIsr, CHANGE);
  g_portalLedActive = false;
  writePortalPreviewLed(0, 0, 0);
  delay(80);  // Allow OLED internal RC reset / charge-pump rail to stabilize after power-on

  g_oled.configureFlip180(g_prefs.getBool("oled_flip", true));
  const bool oledOk = g_oled.begin(kPortalPinOledSda, kPortalPinOledScl);
  g_oledLastProbeMs = millis();
  g_oledPowerRetryGate.reset();
  if (oledOk) {
    g_oledAwake = true;
    g_oledWakeMs = g_oledLastProbeMs;
    g_portal.setScreenAwake(true);
    refreshPortalOled(g_oledWakeMs, true, true);
  } else {
    g_oledAwake = false;
    g_portal.setScreenAwake(false);
  }
  Serial.printf(
      "[portal] Hardware active: M274 (CLK=%u DT=%u SW=%u) + OLED=%s "
      "(SDA=%d[pullup=%d] SCL=%d[pullup=%d] addr=0x%02X ic=%s st=0x%02X)\n",
      kPortalPinClk, kPortalPinDt, kPortalPinSw,
      oledOk ? "OK" : "NOT_FOUND",
      g_oled.activeSda(),
      g_oled.sdaPullupDetected() ? 1 : 0,
      g_oled.activeScl(),
      g_oled.sclPullupDetected() ? 1 : 0,
      static_cast<unsigned>(g_oled.address()),
      g_oled.isSh1106() ? "SH1106" : "SSD1306",
      static_cast<unsigned>(g_oled.statusReg()));
}

// Ultra-fast (<50 us) non-blocking input + RGB preview LED fast-path.
// Safe inside nested I2C, TCP, HTTP, and HTTPS TLS wait loops (never touches I2C or TCP).
void pollPortalInputsFast() {
  static bool inFastPoll = false;
  if (inFastPoll) {
    return;
  }
  inFastPoll = true;
  const uint32_t now = millis();
  const PortalMode prevMode = g_portal.mode();
  const int prevHue = g_portal.hueDeg();
  const int prevBr = g_portal.brightnessPct();
  const int prevTemp = g_portal.tempPct();
  const bool prevWhite = g_portal.isWarmWhite();
  const uint32_t prevStateRev = g_portal.stateRev();
  const uint32_t prevUiRev = g_portal.uiRev();

  const int32_t steps = g_encoderSteps.exchange(0, std::memory_order_acq_rel);
  if (steps != 0) {
    const int clamped = static_cast<int>(std::max<int32_t>(-60, std::min<int32_t>(60, steps)));
    g_portal.onRotate(clamped, now);
  }
  bool pressed = false;
  static bool prevSwPressed = false;
  const bool hadBufferedSw = g_swEdgeBuffer.drainToFsmWithLiveRead(
      g_portal,
      []() { return digitalRead(kPortalPinSw) == LOW; },
      []() { return millis(); },
      pressed,
      PortalStateMachine::kDebounceMs);
  const bool swEdge = (pressed != prevSwPressed) || hadBufferedSw;
  prevSwPressed = pressed;

  if (g_portal.consumeDismissRequested()) {
    g_bulb.requestDismiss();
    Serial.println("[portal] Physical button dismissed active alert.");
  }
  if (g_portal.stateRev() != prevStateRev && g_portal.isDirty() && g_powerQueue.hasPending()) {
    g_powerQueue.clear();
    g_bedsideToastActive = false;
  }

  const bool effectiveRotate =
      (steps != 0 && prevMode != PortalMode::ALERT_ACTIVE && prevMode != PortalMode::STATUS_VIEW);
  const bool uiChanged = (g_portal.uiRev() != prevUiRev);
  const bool userActivity = uiChanged || (steps != 0) || swEdge;
  const bool wakeBulbFromInput = uiChanged && (effectiveRotate || g_portal.isDirty());
  const bool changed = (g_portal.mode() != prevMode) || (g_portal.hueDeg() != prevHue) ||
                       (g_portal.brightnessPct() != prevBr) || (g_portal.tempPct() != prevTemp) ||
                       (g_portal.isWarmWhite() != prevWhite);
  if (userActivity) {
    notePortalUserActivity(now);
    if (uiChanged && !g_oled.isAvailable()) {
      g_oledReprobeRequested = true;
    }
    if ((g_oledAwake || g_portal.isScreenAwake()) && (steps != 0 || pressed)) {
      g_oledWakeMs = now;
    }
  }
  if (wakeBulbFromInput) {
    g_portalLocalPowerOn = true;
  }
  if (uiChanged) {
    g_bedsideToastActive = false;
    g_stripToastActive = false;
    g_oledDirty = true;
    g_oledWakeRequested = true;
    g_oledWakeMs = now;
    if ((changed && g_portalLocalPowerOn) || wakeBulbFromInput) {
      g_portalLedActive = true;
      g_portalLedStartMs = now;
      renderPortalDisplay(g_portal);
      g_portalLogPending = true;
      g_portalLogPendingSteps += effectiveRotate ? steps : 0;
    }
  } else if (g_portalLedActive &&
             static_cast<uint32_t>(now - g_portalLedStartMs) >= kPortalLedIdleMs) {
    g_portalLedActive = false;
    writePortalPreviewLed(0, 0, 0);
  }
  inFastPoll = false;
}

void servicePortalOledFrame(uint32_t now) {
  static bool inOledService = false;
  if (inOledService) {
    return;
  }
  inOledService = true;

  if (g_oledReprobeRequested) {
    if (g_oled.isAvailable()) {
      g_oledReprobeRequested = false;
    } else if (!hasUrgentPortalWork(now) &&
               static_cast<uint32_t>(now - g_oledLastProbeMs) >= kPortalOledReprobeMs) {
      g_oledReprobeRequested = false;
      g_oledLastProbeMs = now;
      if (reinitPortalOled(now)) {
        Serial.printf("[oled] Hot-plug recovered at 0x%02X (SDA=%d SCL=%d ic=%s)\n",
                      static_cast<unsigned>(g_oled.address()),
                      g_oled.activeSda(),
                      g_oled.activeScl(),
                      g_oled.isSh1106() ? "SH1106" : "SSD1306");
      }
    }
  }

  if (g_oled.isAvailable()) {
    if (g_oledWakeRequested) {
      g_oledWakeMs = now;
      if (!g_oledAwake) {
        if (g_oledPowerRetryGate.canAttempt(now)) {
          refreshPortalOled(now, true, true);
        }
      } else if (static_cast<uint32_t>(now - g_oledLastFlushMs) >= kPortalOledMinFrameMs) {
        refreshPortalOled(now, false, false);
      }
    } else if (g_oledAwake) {
      if (!g_alertRunning &&
          static_cast<uint32_t>(now - g_oledWakeMs) >= kPortalOledIdleMs) {
        if (g_oledPowerRetryGate.canAttempt(now)) {
          sleepPortalOled();
        }
      } else if ((g_oledDirty &&
                  static_cast<uint32_t>(now - g_oledLastFlushMs) >= kPortalOledMinFrameMs) ||
                 static_cast<uint32_t>(now - g_oledLastFlushMs) >= kPortalOledRefreshMs) {
        refreshPortalOled(now, false, false);
      }
    }
  } else {
    g_oledAwake = false;
    g_oledWakeRequested = false;
    g_oledDirty = false;
    g_oledPowerRetryGate.reset();
    if (g_portal.isScreenAwake() && !g_alertRunning &&
        static_cast<uint32_t>(now - g_oledWakeMs) >= kPortalOledIdleMs) {
      g_portal.setScreenAwake(false);
    }
  }

  if (g_portalLogPending &&
      static_cast<uint32_t>(now - g_portalLastLogMs) >= kPortalSerialLogMinMs) {
    g_portalLogPending = false;
    const int32_t loggedSteps = g_portalLogPendingSteps;
    g_portalLogPendingSteps = 0;
    g_portalLastLogMs = now;
    Serial.printf("[portal] mode=%s hue=%d br=%d temp=%d white=%s (steps=%ld)\n",
                  PortalStateMachine::modeToString(g_portal.mode()),
                  g_portal.hueDeg(),
                  g_portal.brightnessPct(),
                  g_portal.tempPct(),
                  g_portal.isWarmWhite() ? (g_portal.isTubeWhite() ? "TUBE" : "WARM") : "NO",
                  static_cast<long>(loggedSteps));
  }

  inOledService = false;
}

void servicePortalInteractiveTick() {
  pollPortalInputsFast();
  servicePortalOledFrame(millis());
}

void pollPortalHardware() {
  static bool inPortalPoll = false;
  if (inPortalPoll) {
    return;
  }
  inPortalPoll = true;

  pollPortalInputsFast();
  const uint32_t now = millis();

  if (g_portal.isPowerToggleRequested()) {
    g_portal.consumePowerToggleRequested();
    if (!g_bulb.isConfigured()) {
      const bool currentOn = g_bulbStateKnown ? g_bulbIsOn : g_portalLocalPowerOn;
      const bool targetOn = !currentOn;
      syncPortalPowerState(targetOn, now);
      Serial.printf("[portal] Long press (offline bench) -> power %s\n", targetOn ? "ON" : "OFF");
    } else {
      resetPortalBulbBackoff();
      notePortalUserActivity(now);
      g_powerQueue.enqueue(
          notifier::PowerActionKind::Toggle, notifier::PowerActionOrigin::LocalKnob, 0U, now);
    }
  }

  servicePendingPowerQueue(millis());
  servicePortalOledFrame(millis());
  flushPortalBulbUpdateIfReady(millis());
  inPortalPoll = false;
}
#else
inline void initPortalHardware() {}
inline void pollPortalInputsFast() {}
inline void servicePortalOledFrame(uint32_t) {}
inline void servicePortalInteractiveTick() {}
inline void pollPortalHardware() {}
inline void renderPortalDisplay(const PortalStateMachine&) {}
inline void wakePortalPreviewLed(uint32_t) {}
inline void refreshPortalOled(uint32_t, bool = false, bool = false) {}
inline void sleepPortalOled() {}
inline bool reinitPortalOled(uint32_t) { return false; }
inline bool togglePortalOledFlip(uint32_t) { return false; }
inline bool isPortalOledFlipped() { return true; }
inline void setPortalActiveAlertKind(AlertKind) {}
inline void showBedsideWaveToast(bool, uint32_t) {}
inline void clearBedsideWaveToast(uint32_t) {}
inline void showBedsideStripToast(bool, uint32_t) {}
inline void clearBedsideStripToast(uint32_t) {}
inline bool isPortalOledAvailable() { return false; }
inline bool isPortalOledAwake() { return false; }
inline void syncPortalPowerState(bool on, uint32_t, bool) {
  g_portalLocalPowerOn = on;
  if (!on) {
    invalidatePortalEmittedTuple();
    g_portal.clearPendingEmit();
  }
}
inline void printPortalDiag() {
  Serial.printf("[portal] hw=OFF mode=%s hue=%d br=%d white=%s\n",
                PortalStateMachine::modeToString(g_portal.mode()),
                g_portal.hueDeg(),
                g_portal.brightnessPct(),
                g_portal.isWarmWhite() ? "YES" : "NO");
}
#endif

bool maybeSyncPortalVisualFromBulb(const ObservedBulbVisualState& vis,
                                   bool bulbIsOn,
                                   bool userMovedDuringPoll,
                                   uint32_t nowMs,
                                   bool refreshUiIfChanged = true) {
  if (!vis.hasAny() || userMovedDuringPoll || g_alertRunning ||
      g_portal.mode() != PortalMode::STATUS_VIEW || g_portal.isDirty() ||
      g_portal.isForceFlushPending() || !g_bulb.livePacer().isPipeReady(nowMs) ||
      isPortalUserActive(nowMs) || isPortalBulbSelfEchoWindow(nowMs)) {
    return false;
  }
  const bool visualChanged = g_portal.syncFromObservedBulb(vis);
  const bool standardMode = vis.hasMode
                                ? (vis.isWhiteMode || vis.isColourMode)
                                : (vis.hasHsv != (vis.hasWhiteBrightness || vis.hasWhiteTemp));
  const bool hasCompleteWhiteTuple =
      vis.hasWhiteBrightness &&
      vis.whiteBrightnessPct >= PortalStateMachine::kMinBrightnessPct &&
      (vis.hasWhiteTemp || g_bulb.bulbType() == BulbType::TypeC);
  const bool hasCompleteColourTuple =
      vis.hasHsv && vis.hsvBrightnessPct >= PortalStateMachine::kMinBrightnessPct;
  const bool exactHardwareTuple =
      standardMode && (g_portal.isWarmWhite() ? hasCompleteWhiteTuple : hasCompleteColourTuple);
  if (bulbIsOn && exactHardwareTuple) {
    recordPortalEmittedTuple(snapshotPortalTuple(g_portal));
  } else {
    invalidatePortalEmittedTuple();
  }
  if (visualChanged && refreshUiIfChanged) {
    renderPortalDisplay(g_portal);
    if (isPortalOledAwake()) {
      refreshPortalOled(nowMs, false, false);
    }
  }
  return visualChanged;
}

void servicePortalVisualNvsSave(uint32_t nowMs) {
  const uint32_t curPacked = g_portal.packPersistentVisualState();
  if (curPacked == g_savedPortalPackedNvs) {
    g_pendingPortalPackedChangeMs = 0U;
    return;
  }
  if (curPacked != g_pendingPortalPackedNvs || g_pendingPortalPackedChangeMs == 0U) {
    g_pendingPortalPackedNvs = curPacked;
    g_pendingPortalPackedChangeMs = nonZeroMs(nowMs);
    return;
  }
  if (g_portal.isDirty() || g_portal.isForceFlushPending() || g_alertRunning ||
      g_portal.mode() == PortalMode::ALERT_ACTIVE ||
      static_cast<uint32_t>(nowMs - g_pendingPortalPackedChangeMs) < kPortalNvsSaveDebounceMs) {
    return;
  }
  (void)g_prefs.putUInt("portal_st", curPacked);
  g_savedPortalPackedNvs = curPacked;
  g_pendingPortalPackedChangeMs = 0U;
}

void syncObservedBulbPowerFromRx(uint32_t nowMs) {
  if (!g_alertRunning && !g_bulbBusy && WiFi.status() == WL_CONNECTED && g_bulb.isConfigured()) {
    (void)g_bulb.pollLivePipeReady(nowMs);
  }
  bool observedOn = false;
  const bool hasPower = g_bulb.consumeUnsolicitedPowerSample(observedOn);
  ObservedBulbVisualState observedVis;
  const bool hasVisual = g_bulb.consumeUnsolicitedVisualSample(observedVis);
  if (!hasPower && !hasVisual) {
    return;
  }
  const bool inSelfEcho = g_bulbStateKnown && isPortalBulbSelfEchoWindow(nowMs);
  bool powerChanged = false;
  if (hasPower && (!inSelfEcho || g_bulbIsOn != observedOn)) {
    powerChanged = (!g_bulbStateKnown || g_bulbIsOn != observedOn);
    g_bulbStateKnown = true;
    g_bulbIsOn = observedOn;
    g_bulbPollFailStreak = 0;
  }
  const bool effectiveIsOn = g_bulbStateKnown ? g_bulbIsOn : g_portalLocalPowerOn;
  bool visualChanged = false;
  if (hasVisual && !inSelfEcho) {
    visualChanged = maybeSyncPortalVisualFromBulb(
        observedVis, effectiveIsOn, false, nowMs, !powerChanged);
  }
  if (powerChanged) {
    if (!visualChanged || !effectiveIsOn) {
      invalidatePortalEmittedTuple();
    }
    if (!hasUrgentPortalWork(nowMs)) {
      syncPortalPowerState(observedOn, nowMs, isPortalOledAwake());
    } else {
      g_portalLocalPowerOn = observedOn;
      renderPortalDisplay(g_portal);
      if (isPortalOledAwake()) {
        refreshPortalOled(nowMs, false, false);
      }
    }
    if (!observedOn) {
      g_bulbHealth.resetOffSession();
    } else {
      (void)g_bulbHealth.onPowerSample(true, nowMs, bulbcfg::kBulbHealth);
    }
  }
}

bool executeBulbPowerActionOnce(notifier::PowerActionKind kind,
                                notifier::PowerActionOrigin origin,
                                bool& outTargetOn,
                                bool fastConnectedOnly = false,
                                notifier::IdempotentPowerRetryQueue* retryQueue = nullptr) {
  if (kind == notifier::PowerActionKind::None || g_alertRunning || g_bulbBusy ||
      WiFi.status() != WL_CONNECTED || !g_bulb.isConfigured()) {
    return false;
  }
  if (fastConnectedOnly) {
    if (!g_bulb.hasReadySession() || g_bulb.bulbType() == BulbType::Unknown ||
        (kind == notifier::PowerActionKind::Toggle && !g_bulbStateKnown)) {
      return false;
    }
  }
  // Drain any pending unsolicited CMD_STATUS push (e.g. phone app / Alexa toggle) first
  syncObservedBulbPowerFromRx(millis());
  bool targetOn = false;
  if (kind == notifier::PowerActionKind::Toggle) {
    bool currentOn = g_bulbIsOn;
    if (!g_bulbStateKnown) {
      if (fastConnectedOnly) {
        return false;
      }
      bool queriedOn = false;
      bool queryOk = false;
      {
        ScopedBoolGuard queryGuard(g_bulbBusy);
        queryOk = g_bulb.queryPowerState(queriedOn, serviceWatchdogTick, false);
        persistDiscoveredBulbIpIfChanged();
      }
      if (!queryOk) {
        return false;
      }
      currentOn = queriedOn;
      g_bulbStateKnown = true;
      g_bulbIsOn = queriedOn;
      g_portalLocalPowerOn = queriedOn;
    }
    targetOn = !currentOn;
  } else {
    targetOn = (kind == notifier::PowerActionKind::SetOn);
  }
  if (retryQueue != nullptr) {
    retryQueue->resolveToggleTarget(targetOn);
  }
  outTargetOn = targetOn;

  bool cmdOk = false;
  {
    ScopedBoolGuard bulbGuard(g_bulbBusy);
    if (fastConnectedOnly) {
      cmdOk = g_bulb.setPowerFastConnected(
          targetOn, TuyaBulbClient::FAST_POWER_RESPONSE_TIMEOUT_MS, serviceWatchdogTick);
    } else {
      cmdOk = targetOn ? g_bulb.turnOn(false, serviceWatchdogTick)
                       : g_bulb.turnOff(false, serviceWatchdogTick);
      persistDiscoveredBulbIpIfChanged();
    }
  }
  if (!cmdOk) {
    return false;
  }

  const uint32_t doneNow = millis();
  resetPortalBulbBackoff();
  g_bulbPollFailStreak = 0;
  g_bulbStateKnown = true;
  g_bulbIsOn = targetOn;
  const bool isBedside = (origin == notifier::PowerActionOrigin::BedsideWave);
  syncPortalPowerState(targetOn, doneNow, !isBedside);
  if (isBedside) {
    showBedsideWaveToast(targetOn, doneNow);
    Serial.printf("[portal] Bedside wave toggle -> Bulb power %s\n", targetOn ? "ON" : "OFF");
  } else if (origin == notifier::PowerActionOrigin::LocalKnob) {
    Serial.printf("[portal] Long press -> Bulb power %s\n", targetOn ? "ON" : "OFF");
  }
  if (!targetOn) {
    g_bulbHealth.resetOffSession();
    notePortalLocalBulbWrite(doneNow);
  } else {
    (void)g_bulbHealth.onPowerSample(true, doneNow, bulbcfg::kBulbHealth);
    clearPendingBulbUnsolicitedPowerAndStatus();
    g_unsolicitedStatusSeen = true;
    g_unsolicitedStatusMs = nonZeroMs(doneNow);
  }
  return true;
}

void servicePendingPowerQueue(uint32_t now) {
  if (!g_powerQueue.hasPending()) {
    return;
  }
  if (g_alertRunning) {
    if (g_powerQueue.current().kind == notifier::PowerActionKind::Toggle) {
      g_bulb.requestDismiss();
      refreshPortalOled(now, true, false);
    }
    g_powerQueue.clear();
    return;
  }
  if (g_bulbBusy) {
    return;
  }
  if (!g_powerQueue.isAttemptDue(now)) {
    return;
  }
  if (WiFi.status() != WL_CONNECTED || !g_bulb.isConfigured()) {
    const notifier::PowerActionOrigin droppedOrigin = g_powerQueue.current().origin;
    const bool willRetry = g_powerQueue.onAttemptResult(false, now);
    if (!willRetry) {
      if (droppedOrigin == notifier::PowerActionOrigin::BedsideWave) {
        clearBedsideWaveToast(now);
      }
      refreshPortalOled(now, true, false);
      Serial.println("[portal] Power command skipped: Wi-Fi down.");
    }
    return;
  }
  const notifier::PendingPowerCommand cmd = g_powerQueue.current();
  bool resolvedOn = false;
  const bool ok =
      executeBulbPowerActionOnce(cmd.kind, cmd.origin, resolvedOn, false, &g_powerQueue);
  const uint32_t doneNow = millis();
  const bool willRetry = g_powerQueue.onAttemptResult(ok, doneNow);
  if (!ok && !willRetry) {
    if (cmd.origin == notifier::PowerActionOrigin::BedsideWave) {
      clearBedsideWaveToast(doneNow);
    }
    notePortalBulbFailure(doneNow);
    refreshPortalOled(doneNow, true, false);
    Serial.println("[portal] Power command failed after 3 attempts (bulb unreachable).");
  }
}

const char* resetReasonToString(esp_reset_reason_t reason) {
  switch (reason) {
    case ESP_RST_POWERON:
      return "POWERON";
    case ESP_RST_EXT:
      return "EXT";
    case ESP_RST_SW:
      return "SW";
    case ESP_RST_PANIC:
      return "PANIC";
    case ESP_RST_INT_WDT:
      return "INT_WDT";
    case ESP_RST_TASK_WDT:
      return "TASK_WDT";
    case ESP_RST_WDT:
      return "WDT";
    case ESP_RST_DEEPSLEEP:
      return "DEEPSLEEP";
    case ESP_RST_BROWNOUT:
      return "BROWNOUT";
    case ESP_RST_SDIO:
      return "SDIO";
    case ESP_RST_USB:
      return "USB";
    case ESP_RST_JTAG:
      return "JTAG";
    case ESP_RST_EFUSE:
      return "EFUSE";
    case ESP_RST_PWR_GLITCH:
      return "PWR_GLITCH";
    case ESP_RST_CPU_LOCKUP:
      return "CPU_LOCKUP";
    case ESP_RST_UNKNOWN:
    default:
      return "UNKNOWN";
  }
}

void feedWatchdog() {
  if (g_wdtEnabled) {
    esp_task_wdt_reset();
  }
}

void initTaskWatchdog(uint32_t timeoutMs) {
#if defined(CONFIG_FREERTOS_NUMBER_OF_CORES) && (CONFIG_FREERTOS_NUMBER_OF_CORES > 1)
  constexpr uint32_t kIdleCoreMask = (1U << 0);  // Preserve Core 0 IDLE TWDT (Wi-Fi/lwIP/USB)
#else
  constexpr uint32_t kIdleCoreMask = 0U;
#endif
  const esp_task_wdt_config_t cfg = {
      timeoutMs,
      kIdleCoreMask,
      true,
  };
  esp_err_t err = esp_task_wdt_status(nullptr);
  if (err == ESP_ERR_INVALID_STATE) {
    err = esp_task_wdt_init(&cfg);
    if (err == ESP_OK) {
      err = esp_task_wdt_add(nullptr);
    }
  } else {
    err = esp_task_wdt_reconfigure(&cfg);
    if (err == ESP_OK && esp_task_wdt_status(nullptr) == ESP_ERR_NOT_FOUND) {
      err = esp_task_wdt_add(nullptr);
    }
  }
  g_wdtEnabled = (err == ESP_OK);
  if (g_wdtEnabled) {
    esp_task_wdt_reset();
    Serial.printf("[wdt] Task watchdog active (%lus)\n",
                  static_cast<unsigned long>(timeoutMs / 1000UL));
  } else {
    Serial.printf("[wdt] Task watchdog init skipped (err=%d)\n", static_cast<int>(err));
  }
}

[[noreturn]] void triggerWatchdogReboot(WatchdogReason reason);

void pollSerialCli();
void serviceHttpServer();
void serviceStripSubsystemTick();
void requestAbortStripWorker();

void serviceBackgroundDuringAlert() {
  feedWatchdog();
  pollSerialCli();
  servicePortalInteractiveTick();
  serviceHttpServer();
  serviceStripSubsystemTick();
}

[[noreturn]] void triggerWatchdogReboot(WatchdogReason reason) {
  requestAbortStripWorker();
  g_bulb.disconnect();
  Serial.printf("[watchdog] Rebooting (%s)...\n", WatchdogPolicy::reasonToString(reason));
  Serial.flush();
  delay(100);
  esp_restart();
}

void persistDiscoveredBulbIpIfChanged() {
  if (g_bulb.ip().length() > 0 && g_bulb.ip() != g_bulbIp) {
    g_bulbIp = g_bulb.ip();
    writeNvsString("bulb_ip", g_bulbIp);
    Serial.printf("[nvs] Saved discovered bulb IP=%s\n", g_bulbIp.c_str());
  }
}

void serviceWatchdogTick() {
  feedWatchdog();
  servicePortalInteractiveTick();
}

void serviceHttpAndWatchdogTick() {
  feedWatchdog();
  servicePortalInteractiveTick();
  serviceHttpServer();
  serviceStripSubsystemTick();
}

void persistDiscoveredStripIpIfChanged() {
  if (g_strip.ip().length() > 0 && g_strip.ip() != g_stripIp) {
    g_stripIp = g_strip.ip();
    writeNvsString("strip_ip", g_stripIp);
    Serial.printf("[nvs] Saved discovered strip IP=%s\n", g_stripIp.c_str());
  }
}

bool isNightSleepWindowNow() {
  if (!bulbcfg::kLedStrip.enabled || !bulbcfg::kLedStrip.nightSleepEnabled) {
    return false;
  }
  const int64_t nowSec = static_cast<int64_t>(std::time(nullptr));
  uint16_t minOfDay = 0;
  int64_t localDay = 0;
  if (!SleepScheduler::toLocalMinAndDay(
          nowSec, bulbcfg::kSleepSchedule.tzOffsetMins, minOfDay, localDay)) {
    return false;
  }
  return StripScheduler::isInTimeWindow(
      minOfDay, bulbcfg::kLedStrip.nightStartMinOfDay, bulbcfg::kLedStrip.nightEndMinOfDay);
}

bool applyConfiguredPartyPattern(const MagicHomeStripClient::PollCallback& tick,
                                 uint8_t speedDelay,
                                 uint8_t transitionCode,
                                 bool ensurePowerOn = true) {
  const size_t colorCount =
      std::min<size_t>(bulbcfg::kLedStrip.partyColorCount, bulbcfg::kMaxPartyColors);
  if (colorCount == 0U) {
    return false;
  }
  uint8_t flat[bulbcfg::kMaxPartyColors * 3U];
  for (size_t i = 0U; i < colorCount; ++i) {
    flat[i * 3U] = bulbcfg::kLedStrip.partyColors[i].r;
    flat[i * 3U + 1U] = bulbcfg::kLedStrip.partyColors[i].g;
    flat[i * 3U + 2U] = bulbcfg::kLedStrip.partyColors[i].b;
  }
  return g_strip.setCustomPattern(flat, colorCount, speedDelay, transitionCode, ensurePowerOn, tick);
}

bool applyConfiguredTogglePartyPattern(uint8_t speedDelay,
                                       uint8_t transitionCode,
                                       bool& outTargetResolved,
                                       bool& outResolvedPartyOn,
                                       const std::function<void(bool)>& onTargetResolved,
                                       const MagicHomeStripClient::PollCallback& tick = nullptr) {
  const size_t colorCount =
      std::min<size_t>(bulbcfg::kLedStrip.partyColorCount, bulbcfg::kMaxPartyColors);
  if (colorCount == 0U) {
    outTargetResolved = false;
    outResolvedPartyOn = false;
    return false;
  }
  uint8_t flat[bulbcfg::kMaxPartyColors * 3U];
  for (size_t i = 0U; i < colorCount; ++i) {
    flat[i * 3U] = bulbcfg::kLedStrip.partyColors[i].r;
    flat[i * 3U + 1U] = bulbcfg::kLedStrip.partyColors[i].g;
    flat[i * 3U + 2U] = bulbcfg::kLedStrip.partyColors[i].b;
  }
  return g_strip.toggleCustomPattern(
      flat, colorCount, speedDelay, transitionCode, outTargetResolved, outResolvedPartyOn, onTargetResolved, tick);
}

void logStripWiringNoticeOnLoopTask(const MagicHomeStripClient::WiringHealNotice& notice) {
  if (notice.mismatchAttempted) {
    Serial.printf("[strip] Wiring mismatch hw=%s expected=%s; updating...\n",
                  magichome::wiringToString(notice.observedWiringNum),
                  magichome::wiringToString(notice.expectedWiringNum));
  }
  if (notice.enteredCooldown) {
    Serial.println("[strip] Wiring self-heal failed twice; backing off for 30m.");
  }
}

enum class StripWorkerJobKind : uint8_t {
  None = 0,
  Gesture = 1,
  AutoSchedule = 2,
};

struct StripWorkerRequest {
  StripWorkerJobKind jobKind = StripWorkerJobKind::None;
  notifier::StripActionKind gestureKind = notifier::StripActionKind::None;
  uint32_t gestureEpoch = 0U;
  uint32_t configEpoch = 0U;
  StripTarget scheduleTarget{};
  bool knownPowerOn = false;
  bool periodicOffHeal = false;
};

struct StripWorkerResult {
  bool ready = false;
  StripWorkerJobKind jobKind = StripWorkerJobKind::None;
  uint32_t gestureEpoch = 0U;
  uint32_t configEpoch = 0U;
  bool ok = false;
  bool aborted = false;
  bool frameTransmitted = false;
  bool targetResolved = false;
  bool resolvedPartyOn = false;
  StripTarget appliedTarget{};
  bool periodicOffHeal = false;
  MagicHomeStripClient::WiringHealNotice wiringNotice{};
  char discoveredIp[16]{};
};

constexpr uint32_t kStripWorkerStackBytes = 8192U;
SemaphoreHandle_t g_stripStateMutex = nullptr;
SemaphoreHandle_t g_stripIoMutex = nullptr;
SemaphoreHandle_t g_stripWakeSem = nullptr;
TaskHandle_t g_stripWorkerTask = nullptr;
std::atomic<bool> g_stripWorkerAbortRequested{false};
std::atomic<bool> g_stripWorkerPreemptedByActivity{false};
std::atomic<bool> g_stripWorkerInIo{false};
std::atomic<bool> g_stripWorkerActiveIsGesture{false};
uint32_t g_stripConfigEpoch = 1U;
bool g_stripJobRunning = false;
uint32_t g_stripLiveResolvedEpoch = 0U;
bool g_stripLiveResolvedPartyOn = false;
StripWorkerRequest g_stripPendingReq{};
StripWorkerResult g_stripCompletedRes{};

void requestAbortStripWorker() {
  g_stripWorkerAbortRequested.store(true, std::memory_order_relaxed);
}

bool isStripWorkerBusy() {
  if (g_stripStateMutex == nullptr ||
      xSemaphoreTake(g_stripStateMutex, portMAX_DELAY) != pdTRUE) {
    return false;
  }
  const bool busy = g_stripJobRunning || g_stripCompletedRes.ready;
  xSemaphoreGive(g_stripStateMutex);
  return busy;
}

bool isStripSubsystemBusy() {
  return g_stripCliBusy || isStripWorkerBusy();
}

bool isStripAutoJobInFlight() {
  if (g_stripStateMutex == nullptr ||
      xSemaphoreTake(g_stripStateMutex, portMAX_DELAY) != pdTRUE) {
    return false;
  }
  const bool autoRunning =
      g_stripJobRunning && !g_stripWorkerActiveIsGesture.load(std::memory_order_relaxed);
  xSemaphoreGive(g_stripStateMutex);
  return autoRunning;
}

void preemptActiveStripWorkerIfRunning() {
  if (g_stripStateMutex == nullptr ||
      xSemaphoreTake(g_stripStateMutex, portMAX_DELAY) != pdTRUE) {
    return;
  }
  if (g_stripJobRunning) {
    g_stripWorkerAbortRequested.store(true, std::memory_order_relaxed);
  }
  xSemaphoreGive(g_stripStateMutex);
}

void preemptActiveStripWorkerForGesture(bool preemptInFlightGesture) {
  if (preemptInFlightGesture ||
      !g_stripWorkerActiveIsGesture.load(std::memory_order_relaxed)) {
    preemptActiveStripWorkerIfRunning();
  }
}

void invalidateStripScheduleState() {
  g_stripAppliedValid = false;
  g_stripAttemptTargetValid = false;
  g_lastStripAttemptMs = 0;
  g_lastStripCheckMs = 0;
  g_stripFailStreak = 0;
  g_hasStripGestureFailed = false;
  g_lastStripGestureFailMs = 0;
}

void stripWorkerTaskMain(void*) {
  for (;;) {
    if (xSemaphoreTake(g_stripWakeSem, portMAX_DELAY) != pdTRUE) {
      continue;
    }
    StripWorkerRequest req{};
    bool hasJob = false;
    if (xSemaphoreTake(g_stripStateMutex, portMAX_DELAY) == pdTRUE) {
      if (g_stripJobRunning && g_stripPendingReq.jobKind != StripWorkerJobKind::None) {
        req = g_stripPendingReq;
        g_stripPendingReq = StripWorkerRequest{};
        hasJob = true;
      }
      xSemaphoreGive(g_stripStateMutex);
    }
    if (!hasJob) {
      continue;
    }

    StripWorkerResult res{};
    res.jobKind = req.jobKind;
    res.gestureEpoch = req.gestureEpoch;
    res.configEpoch = req.configEpoch;
    res.periodicOffHeal = req.periodicOffHeal;

    if (xSemaphoreTake(g_stripIoMutex, portMAX_DELAY) == pdTRUE) {
      g_strip.clearAborted();
      (void)g_strip.consumeWiringHealNotice();
      g_stripWorkerPreemptedByActivity.store(false, std::memory_order_relaxed);
      const bool isGestureJob = (req.jobKind == StripWorkerJobKind::Gesture);
      g_stripWorkerActiveIsGesture.store(isGestureJob, std::memory_order_relaxed);
      g_strip.setGesturePriority(isGestureJob);
      g_stripWorkerInIo.store(true, std::memory_order_release);

      if (!g_stripWorkerAbortRequested.load(std::memory_order_relaxed) &&
          WiFi.status() == WL_CONNECTED && g_strip.isConfigured()) {
        if (req.jobKind == StripWorkerJobKind::Gesture) {
          const uint8_t trans = static_cast<uint8_t>(bulbcfg::kLedStrip.partyTransition);
          const uint8_t spd = bulbcfg::kLedStrip.partySpeedDelay;
          if (req.gestureKind == notifier::StripActionKind::ToggleParty) {
            res.ok = applyConfiguredTogglePartyPattern(
                spd,
                trans,
                res.targetResolved,
                res.resolvedPartyOn,
                [&](bool wantPartyNow) {
                  if (xSemaphoreTake(g_stripStateMutex, portMAX_DELAY) == pdTRUE) {
                    g_stripLiveResolvedEpoch = req.gestureEpoch;
                    g_stripLiveResolvedPartyOn = wantPartyNow;
                    xSemaphoreGive(g_stripStateMutex);
                  }
                },
                nullptr);
            if (res.targetResolved) {
              res.appliedTarget =
                  res.resolvedPartyOn
                      ? StripTarget{
                            StripMode::Party, true, bulbcfg::kLedStrip.partyColors[0], true, trans, spd}
                      : StripTarget{StripMode::Off, false, {0, 0, 0}};
            }
          } else {
            const bool wantParty = (req.gestureKind == notifier::StripActionKind::SetParty);
            res.targetResolved = true;
            res.resolvedPartyOn = wantParty;
            if (!g_stripWorkerAbortRequested.load(std::memory_order_relaxed)) {
              if (wantParty) {
                res.appliedTarget = StripTarget{
                    StripMode::Party, true, bulbcfg::kLedStrip.partyColors[0], true, trans, spd};
                res.ok = applyConfiguredPartyPattern(nullptr, spd, trans, !req.knownPowerOn);
              } else {
                res.appliedTarget = StripTarget{StripMode::Off, false, {0, 0, 0}};
                res.ok = g_strip.turnOff(nullptr);
              }
            }
          }
        } else if (req.jobKind == StripWorkerJobKind::AutoSchedule) {
          res.appliedTarget = req.scheduleTarget;
          if (!req.scheduleTarget.powerOn) {
            res.ok = g_strip.turnOff(nullptr);
          } else if (req.scheduleTarget.isCustomPattern) {
            res.ok = applyConfiguredPartyPattern(nullptr,
                                                 req.scheduleTarget.patternSpeedDelay,
                                                 req.scheduleTarget.patternTransition,
                                                 !req.knownPowerOn);
          } else {
            res.ok = g_strip.setRgb(req.scheduleTarget.rgb.r,
                                    req.scheduleTarget.rgb.g,
                                    req.scheduleTarget.rgb.b,
                                    !req.knownPowerOn,
                                    nullptr);
          }
        }
      }

      res.frameTransmitted = g_strip.wasFrameTransmitted();
      res.wiringNotice = g_strip.consumeWiringHealNotice();
      res.aborted = g_strip.wasAborted() ||
                    g_stripWorkerPreemptedByActivity.load(std::memory_order_relaxed) ||
                    g_stripWorkerAbortRequested.load(std::memory_order_relaxed) ||
                    (!res.ok && WiFi.status() != WL_CONNECTED);
      std::snprintf(res.discoveredIp, sizeof(res.discoveredIp), "%s", g_strip.ip().c_str());
      g_strip.setGesturePriority(false);
      g_stripWorkerInIo.store(false, std::memory_order_release);

      res.ready = true;
      if (xSemaphoreTake(g_stripStateMutex, portMAX_DELAY) == pdTRUE) {
        g_stripCompletedRes = res;
        g_stripJobRunning = false;
        xSemaphoreGive(g_stripStateMutex);
      }
      xSemaphoreGive(g_stripIoMutex);
    } else {
      res.ready = true;
      if (xSemaphoreTake(g_stripStateMutex, portMAX_DELAY) == pdTRUE) {
        g_stripCompletedRes = res;
        g_stripJobRunning = false;
        xSemaphoreGive(g_stripStateMutex);
      }
    }
  }
}

void initStripWorkerTask() {
  if (g_stripWorkerTask != nullptr) {
    return;
  }
  if (g_stripStateMutex == nullptr) {
    g_stripStateMutex = xSemaphoreCreateMutex();
  }
  if (g_stripIoMutex == nullptr) {
    g_stripIoMutex = xSemaphoreCreateMutex();
  }
  if (g_stripWakeSem == nullptr) {
    g_stripWakeSem = xSemaphoreCreateBinary();
  }
  if (g_stripStateMutex == nullptr || g_stripIoMutex == nullptr || g_stripWakeSem == nullptr) {
    Serial.println("[strip] Failed to create worker synchronization primitives.");
    return;
  }
#if defined(CONFIG_FREERTOS_NUMBER_OF_CORES) && (CONFIG_FREERTOS_NUMBER_OF_CORES > 1)
  const BaseType_t created = xTaskCreatePinnedToCore(
      stripWorkerTaskMain,
      "strip_ctrl",
      kStripWorkerStackBytes,
      nullptr,
      tskIDLE_PRIORITY + 1,
      &g_stripWorkerTask,
      0);
#else
  const BaseType_t created = xTaskCreate(
      stripWorkerTaskMain,
      "strip_ctrl",
      kStripWorkerStackBytes,
      nullptr,
      tskIDLE_PRIORITY + 1,
      &g_stripWorkerTask);
#endif
  if (created != pdPASS) {
    g_stripWorkerTask = nullptr;
    Serial.println("[strip] Failed to spawn background strip worker.");
  }
}

bool startAsyncStripJob(const StripWorkerRequest& req) {
  if (g_stripWorkerTask == nullptr || g_stripStateMutex == nullptr ||
      g_stripCliBusy || WiFi.status() != WL_CONNECTED || !g_stripConfigured) {
    return false;
  }
  bool scheduled = false;
  if (xSemaphoreTake(g_stripStateMutex, portMAX_DELAY) == pdTRUE) {
    if (!g_stripJobRunning && !g_stripCompletedRes.ready) {
      g_stripWorkerAbortRequested.store(false, std::memory_order_relaxed);
      g_stripWorkerActiveIsGesture.store(
          req.jobKind == StripWorkerJobKind::Gesture, std::memory_order_relaxed);
      g_stripLiveResolvedEpoch = 0U;
      g_stripPendingReq = req;
      g_stripJobRunning = true;
      scheduled = true;
    }
    xSemaphoreGive(g_stripStateMutex);
  }
  if (scheduled) {
    xSemaphoreGive(g_stripWakeSem);
  }
  return scheduled;
}

void reapCompletedStripJobs() {
  if (g_stripStateMutex == nullptr) {
    return;
  }
  StripWorkerResult res{};
  bool hasResult = false;
  uint32_t liveEpoch = 0U;
  bool livePartyOn = false;
  if (xSemaphoreTake(g_stripStateMutex, portMAX_DELAY) == pdTRUE) {
    if (g_stripLiveResolvedEpoch != 0U) {
      liveEpoch = g_stripLiveResolvedEpoch;
      livePartyOn = g_stripLiveResolvedPartyOn;
      g_stripLiveResolvedEpoch = 0U;
    }
    if (g_stripCompletedRes.ready) {
      res = g_stripCompletedRes;
      g_stripCompletedRes = StripWorkerResult{};
      hasResult = true;
    }
    xSemaphoreGive(g_stripStateMutex);
  }
  if (liveEpoch != 0U) {
    g_stripGestureLoop.resolveToggleTarget(liveEpoch, livePartyOn);
  }
  if (!hasResult) {
    return;
  }
  logStripWiringNoticeOnLoopTask(res.wiringNotice);

  if (res.configEpoch == g_stripConfigEpoch && res.discoveredIp[0] != '\0' &&
      g_stripIp != res.discoveredIp) {
    g_stripIp = String(res.discoveredIp);
    writeNvsString("strip_ip", g_stripIp);
    Serial.printf("[nvs] Saved discovered strip IP=%s\n", g_stripIp.c_str());
  }

  const uint32_t doneNow = millis();
  if (res.jobKind == StripWorkerJobKind::Gesture) {
    if (res.targetResolved) {
      g_stripGestureLoop.resolveToggleTarget(res.gestureEpoch, res.resolvedPartyOn);
    }
    const bool epochStillCurrent =
        g_stripGestureLoop.hasPending() &&
        (g_stripGestureLoop.current().epoch == res.gestureEpoch);
    const uint8_t attemptNum = epochStillCurrent
                                   ? static_cast<uint8_t>(
                                         g_stripGestureLoop.current().attemptsDone + 1U)
                                   : 0U;
    bool exhaustedFailure = false;
    const bool succeeded = res.ok && !res.aborted && (res.configEpoch == g_stripConfigEpoch);
    const bool willRetry = g_stripGestureLoop.onAttemptCompleted(
        res.gestureEpoch,
        succeeded,
        res.resolvedPartyOn,
        doneNow,
        res.targetResolved,
        exhaustedFailure);
    if (!epochStillCurrent) {
      if (res.frameTransmitted && res.configEpoch == g_stripConfigEpoch) {
        g_stripAppliedValid = false;
      }
      return;
    }
    if (succeeded) {
      invalidateStripScheduleState();
      g_stripAppliedValid = true;
      g_stripLastApplied = res.appliedTarget;
      g_lastStripApplyMs = doneNow;
      armStripSlotManualOverride(doneNow, res.resolvedPartyOn);
      showBedsideStripToast(res.resolvedPartyOn, doneNow);
      const char* slotLabel = g_stripOverride.isSlotLatched()
                                  ? StripScheduler::slotToString(g_stripOverride.latchedSlot())
                                  : "unsynced";
      Serial.printf("[strip] Strip party control -> %s (slot=%s min=15m cap=%lum) OK\n",
                    res.resolvedPartyOn ? "PARTY ON" : "STRIP OFF",
                    slotLabel,
                    static_cast<unsigned long>(g_stripOverride.maxDurationMs() / 60000UL));
    } else {
      if (res.frameTransmitted && res.configEpoch == g_stripConfigEpoch) {
        g_stripAppliedValid = false;
      }
      if (willRetry) {
        Serial.printf("[strip] Strip party attempt %u missed; retrying internally...\n",
                      static_cast<unsigned>(attemptNum));
      } else if (exhaustedFailure) {
        g_stripAppliedValid = false;
        g_hasStripGestureFailed = true;
        g_lastStripGestureFailMs = doneNow;
        clearBedsideStripToast(doneNow);
        if (isPortalOledAwake()) {
          refreshPortalOled(doneNow, false, false);
        }
        Serial.println("[strip] Strip party control failed after 3 attempts (strip unreachable).");
      }
    }
    return;
  }

  if (res.jobKind == StripWorkerJobKind::AutoSchedule) {
    g_stripGestureLoop.noteWorkerIdleTimestamp(doneNow);
    if (res.configEpoch != g_stripConfigEpoch) {
      return;
    }
    if (g_stripOverride.isActive() || g_stripGestureLoop.hasPending()) {
      if (res.frameTransmitted) {
        g_stripAppliedValid = false;
      }
      return;
    }
    if (!res.ok && res.aborted) {
      if (res.frameTransmitted) {
        g_stripAppliedValid = false;
      }
      g_stripAttemptTargetValid = g_stripAutoPrevAttemptValid;
      g_stripLastAttemptTarget = g_stripAutoPrevAttemptTarget;
      Serial.println("[strip] Deferred automatic update (user activity / gesture preemption).");
      return;
    }
    g_lastStripAttemptMs = nonZeroMs(doneNow);
    if (res.ok) {
      g_stripFailStreak = 0;
      g_hasStripGestureFailed = false;
      g_lastStripGestureFailMs = 0;
      if (!res.appliedTarget.powerOn) {
        g_stripForceOffOnUnsyncedRelease = false;
      }
      g_stripAppliedValid = true;
      g_stripLastApplied = res.appliedTarget;
      g_lastStripApplyMs = doneNow;
      if (isPortalOledAwake()) {
        refreshPortalOled(doneNow, false, false);
      }
      Serial.printf("[strip] Applied mode=%s power=%s rgb=(%u,%u,%u)\n",
                    StripScheduler::modeToString(res.appliedTarget.mode),
                    res.appliedTarget.powerOn ? "ON" : "OFF",
                    res.appliedTarget.rgb.r,
                    res.appliedTarget.rgb.g,
                    res.appliedTarget.rgb.b);
    } else {
      if (!res.periodicOffHeal) {
        g_stripAppliedValid = false;
      }
      if (g_stripFailStreak < 255U) {
        ++g_stripFailStreak;
      }
      const uint8_t nextShift = (g_stripFailStreak > 4U) ? 4U : g_stripFailStreak;
      const uint32_t nextRetrySec =
          std::min<uint32_t>(kStripRetryBackoffMs << nextShift, kStripMaxRetryBackoffMs) / 1000UL;
      Serial.printf("[strip] Apply mode=%s FAILED (retry in %lus).\n",
                    StripScheduler::modeToString(res.appliedTarget.mode),
                    static_cast<unsigned long>(nextRetrySec));
    }
  }
}

void dispatchPendingStripGestureIfReady(uint32_t nowMs) {
  if (!g_stripGestureLoop.hasPending() || g_stripCliBusy || isStripWorkerBusy()) {
    return;
  }
  if (!g_stripGestureLoop.isDispatchDue(nowMs)) {
    return;
  }
  if (WiFi.status() != WL_CONNECTED || !g_stripConfigured || g_stripWorkerTask == nullptr) {
    bool exhausted = false;
    const uint32_t cmdEpoch = g_stripGestureLoop.current().epoch;
    const bool partyEst = g_stripGestureLoop.optimisticPartyOn();
    const bool willRetry = g_stripGestureLoop.onAttemptCompleted(
        cmdEpoch, false, partyEst, nowMs, false, exhausted);
    if (!willRetry && exhausted) {
      g_hasStripGestureFailed = true;
      g_lastStripGestureFailMs = nowMs;
      clearBedsideStripToast(nowMs);
      Serial.println("[strip] Gesture skipped: Wi-Fi down or strip unconfigured.");
    }
    return;
  }

  StripWorkerRequest req{};
  req.jobKind = StripWorkerJobKind::Gesture;
  req.gestureKind = g_stripGestureLoop.current().kind;
  req.gestureEpoch = g_stripGestureLoop.current().epoch;
  req.configEpoch = g_stripConfigEpoch;
  req.knownPowerOn = (g_stripGestureLoop.current().attemptsDone == 0U) &&
                     g_stripAppliedValid && g_stripLastApplied.powerOn;
  if (startAsyncStripJob(req)) {
    (void)g_stripGestureLoop.markDispatched();
  }
}

void serviceStripSubsystemTick() {
  static bool inStripTick = false;
  if (inStripTick) {
    return;
  }
  ScopedBoolGuard guard(inStripTick);
  reapCompletedStripJobs();
  const uint32_t nowMs = millis();
  if (!g_stripGestureLoop.hasPending() && pollStripManualOverrideExpired(nowMs)) {
    invalidateStripScheduleState();
    Serial.println("[strip] Manual override released; resuming automatic schedule.");
  }
  dispatchPendingStripGestureIfReady(nowMs);
}

bool performHealthSoftOff(HealthOffReason reason, bool knownOn) {
  if (g_alertRunning || g_bulbBusy || !g_bulb.isConfigured()) {
    return false;
  }
  g_bulbBusy = true;
  if (!knownOn) {
    bool isOn = false;
    const bool gotState =
        g_bulb.queryPowerState(isOn, serviceBackgroundDuringAlert, g_bulbPollFailStreak < 2U);
    persistDiscoveredBulbIpIfChanged();
    if (!gotState) {
      Serial.printf("[health] Scheduled %s: bulb unreachable; skipping.\n",
                    BulbHealthPolicy::reasonToString(reason));
      g_bulbBusy = false;
      return false;
    }
    if (!isOn) {
      Serial.printf("[health] Scheduled %s: bulb already OFF.\n",
                    BulbHealthPolicy::reasonToString(reason));
      g_bulbPollFailStreak = 0;
      g_bulbStateKnown = true;
      g_bulbIsOn = false;
      g_bulbHealth.resetOffSession();
      clearPendingBulbUnsolicitedPowerAndStatus();
      g_bulbBusy = false;
      return true;
    }
  }
  const bool offOk = g_bulb.turnOff(false, serviceBackgroundDuringAlert);
  persistDiscoveredBulbIpIfChanged();
  if (offOk) {
    g_bulbPollFailStreak = 0;
    g_bulbStateKnown = true;
    g_bulbIsOn = false;
    g_bulbHealth.resetOffSession();
    syncPortalPowerState(false, millis());
  } else {
    g_bulbHealth.onPollFailure(millis());
  }
  clearPendingBulbUnsolicitedPowerAndStatus();
  g_bulbBusy = false;
  Serial.printf("[health] Auto soft-OFF (%s) ok=%s\n",
                BulbHealthPolicy::reasonToString(reason),
                offOk ? "YES" : "NO");
  return offOk;
}

bool pollBulbHealthPower(bool allowDiscovery = true, bool isFastBootSync = false) {
  if (g_alertRunning || g_bulbBusy || !g_bulb.isConfigured()) {
    return false;
  }
  const uint32_t prePollRev = g_portal.stateRev();
  bool ok = false;
  BulbPowerBrightness state;
  {
    ScopedBoolGuard bgBulbGuard(g_inBackgroundBulbPoll);
    ScopedBoolGuard busyGuard(g_bulbBusy);
    ok = g_bulb.queryPowerAndBrightness(state, serviceBackgroundDuringAlert, allowDiscovery);
    persistDiscoveredBulbIpIfChanged();
  }
  if (!ok && g_bulb.wasAborted()) {
    return false;
  }
  const uint32_t sampleNow = millis();
  const bool userMovedDuringPoll = (g_portal.stateRev() != prePollRev) && g_portal.isDirty();
  if (!ok) {
    if (isFastBootSync) {
      return false;
    }
    g_bulbHealth.onPollFailure(sampleNow);
    if (g_bulbPollFailStreak < 255U) {
      ++g_bulbPollFailStreak;
    }
    const bool inNight = isNightSleepWindowNow();
    // Night polls run every 30s: wait 3 misses (90s) before resetting thermal session,
    // while updating strip/power visibility after 2 misses. Daytime polls run every 300s.
    const uint8_t healthResetMisses = inNight ? 3U : 2U;
    if (g_bulbPollFailStreak >= 2U) {
      if (!g_bulbStateKnown || g_bulbIsOn) {
        Serial.println("[health] Bulb unreachable twice; treating bulb as OFF.");
      }
      g_bulbStateKnown = true;
      g_bulbIsOn = false;
      if (!userMovedDuringPoll) {
        syncPortalPowerState(false, sampleNow);
      } else {
        invalidatePortalEmittedTuple();
      }
    }
    if (g_bulbPollFailStreak >= healthResetMisses) {
      g_bulbHealth.resetOffSession();
    }
    clearPendingBulbUnsolicitedPowerAndStatus();
    return false;
  }
  // Drain stale unsolicited samples already superseded by this fresh DP_QUERY snapshot
  clearPendingBulbUnsolicitedPowerAndStatus();
  {
    ObservedBulbVisualState supersededVis;
    (void)g_bulb.consumeUnsolicitedVisualSample(supersededVis);
  }
  g_bulbPollFailStreak = 0;
  resetPortalBulbBackoff();
  const bool powerChanged = (!g_bulbStateKnown || g_bulbIsOn != state.isOn);
  g_bulbStateKnown = true;
  g_bulbIsOn = state.isOn;
  invalidatePortalEmittedTuple();
  if (state.isOn) {
    g_portalLocalPowerOn = true;
  } else if (!userMovedDuringPoll) {
    g_portalLocalPowerOn = false;
    g_portal.clearPendingEmit();
  }
  const bool visualChanged =
      maybeSyncPortalVisualFromBulb(state.visual, state.isOn, userMovedDuringPoll, sampleNow, false);
  if (visualChanged) {
    renderPortalDisplay(g_portal);
  }
  if ((powerChanged || visualChanged) && isPortalOledAwake()) {
    refreshPortalOled(sampleNow, false, false);
  }
  const HealthOffReason reason =
      g_bulbHealth.onPowerSample(state.isOn, sampleNow, bulbcfg::kBulbHealth);
  if (reason == HealthOffReason::MaxContinuousOn) {
    Serial.printf("[health] Max continuous-ON reached (%um); turning bulb soft-OFF to cool.\n",
                  static_cast<unsigned>(bulbcfg::kBulbHealth.maxContinuousOnMins));
    performHealthSoftOff(reason, true);
    return true;
  }
  const uint32_t preClampNow = millis();
  const bool userActiveBeforeClamp =
      userMovedDuringPoll || ((g_portal.stateRev() != prePollRev) && g_portal.isDirty()) ||
      hasUrgentPortalWork(preClampNow) || g_portal.mode() != PortalMode::STATUS_VIEW;
  uint8_t targetBr = 0;
  if (!userActiveBeforeClamp &&
      g_bulbHealth.evaluateDefaultBrightnessCap(
          state.isOn, state.hasBrightness, state.brightnessPct, bulbcfg::kBulbHealth, targetBr)) {
    bool clampOk = false;
    {
      ScopedBoolGuard bgBulbGuard(g_inBackgroundBulbPoll);
      ScopedBoolGuard busyGuard(g_bulbBusy);
      clampOk = g_bulb.clampBrightnessFromState(state, targetBr, serviceBackgroundDuringAlert);
      persistDiscoveredBulbIpIfChanged();
    }
    if (clampOk) {
      g_bulbHealth.markSessionBrightnessHandled();
      clearPendingBulbUnsolicitedPowerAndStatus();
      ObservedBulbVisualState selfClampEcho;
      (void)g_bulb.consumeUnsolicitedVisualSample(selfClampEcho);
      ObservedBulbVisualState clampedVis = state.visual;
      if (clampedVis.hasWhiteBrightness || state.isWhiteMode) {
        clampedVis.hasWhiteBrightness = true;
        clampedVis.whiteBrightnessPct = static_cast<int>(targetBr);
      }
      if (clampedVis.hasHsv || state.isColourMode) {
        clampedVis.hsvBrightnessPct = static_cast<int>(targetBr);
      }
      const uint32_t clampNow = millis();
      const bool postClampUserMoved = (g_portal.stateRev() != prePollRev) && g_portal.isDirty();
      (void)maybeSyncPortalVisualFromBulb(clampedVis, true, postClampUserMoved, clampNow, true);
      Serial.printf(
          "[health] Default brightness cap applied (%u%% -> %u%%; manual changes allowed until OFF).\n",
          static_cast<unsigned>(state.brightnessPct),
          static_cast<unsigned>(targetBr));
    } else if (!g_bulb.wasAborted()) {
      Serial.println("[health] Default brightness cap failed; will retry on next poll.");
    }
  }
  return true;
}

bool executeAlert(AlertKind kind,
                  bool skipIfOff = false,
                  uint32_t durationOverrideMs = 0,
                  bool* outDismissed = nullptr) {
  if (outDismissed) {
    *outDismissed = false;
  }
  if (g_alertRunning || g_bulbBusy) {
    return false;
  }
  if (!g_bulb.isConfigured()) {
    Serial.printf("[alert] Skipped '%s': bulb not configured.\n",
                  TuyaBulbClient::alertKindToString(kind));
    return false;
  }

  g_bulbBusy = true;
  g_alertRunning = true;
  setPortalActiveAlertKind(kind);
  g_portal.enterAlert();
  if (!skipIfOff || !g_bulbStateKnown || g_bulbIsOn) {
    wakePortalPreviewLed(millis());
  }
  const uint32_t preAlertStateRev = g_portal.stateRev();

  Serial.printf("[alert] Playing '%s' pattern...\n", TuyaBulbClient::alertKindToString(kind));
  bool dismissed = false;
  const bool ok = g_bulb.playAlert(
      kind,
      serviceBackgroundDuringAlert,
      &dismissed,
      skipIfOff,
      durationOverrideMs,
      [preAlertStateRev]() {
        return g_portal.stateRev() != preAlertStateRev || g_portal.isDirty();
      });
  if (outDismissed) {
    *outDismissed = dismissed;
  }

  persistDiscoveredBulbIpIfChanged();

  clearPendingBulbUnsolicitedPowerAndStatus();
  const uint32_t finishMs = millis();
  g_lastAlertFinishedMs = nonZeroMs(finishMs);
  const bool sleepOffApplied =
      (kind == AlertKind::Sleep && ok && !dismissed &&
       bulbcfg::kSleepSchedule.postAction == bulbcfg::SleepPostAction::Off);
  const bool sleepDimApplied =
      (kind == AlertKind::Sleep && ok && !dismissed &&
       bulbcfg::kSleepSchedule.postAction == bulbcfg::SleepPostAction::Dim);
  if (sleepOffApplied) {
    g_bulbPollFailStreak = 0;
    g_bulbStateKnown = true;
    g_bulbIsOn = false;
    g_bulbHealth.resetOffSession();
    syncPortalPowerState(false, finishMs);
  } else if (ok) {
    g_unsolicitedStatusSeen = true;
    g_unsolicitedStatusMs = nonZeroMs(finishMs);
  }
  g_portal.exitAlert();
  g_alertRunning = false;
  g_bulbBusy = false;
  invalidatePortalEmittedTuple();
  if (sleepDimApplied) {
    g_bulbPollFailStreak = 0;
    g_bulbStateKnown = true;
    g_bulbIsOn = true;
    g_portalLocalPowerOn = true;
    (void)g_bulbHealth.onPowerSample(true, finishMs, bulbcfg::kBulbHealth);
    ObservedBulbVisualState dimVis{};
    dimVis.hasMode = true;
    dimVis.isWhiteMode = true;
    dimVis.hasWhiteBrightness = true;
    dimVis.whiteBrightnessPct = bulbcfg::kSleepSchedule.warmBrightnessPct;
    dimVis.hasWhiteTemp = true;
    dimVis.whiteTempPct = bulbcfg::kSleepSchedule.warmTempPct;
    if (!g_portal.isDirty() && g_portal.stateRev() == preAlertStateRev) {
      (void)g_portal.syncFromObservedBulb(dimVis);
      recordPortalEmittedTuple(snapshotPortalTuple(g_portal));
    }
  }
  renderPortalDisplay(g_portal);
  if (isPortalOledAwake() || ok || dismissed) {
    refreshPortalOled(millis(), ok || dismissed, false);
  }

  Serial.printf("[alert] Finished '%s' ok=%s dismissed=%s\n",
                TuyaBulbClient::alertKindToString(kind),
                ok ? "YES" : "NO",
                dismissed ? "YES" : "NO");
  return ok;
}

bool hasQueuedAlerts() {
  return g_alertQueueLen > 0U;
}

bool enqueueAlert(AlertKind kind, bool skipIfOff = false) {
  for (size_t i = 0; i < g_alertQueueLen; ++i) {
    if (g_alertQueue[i].kind == kind) {
      g_alertQueue[i].skipIfOff = g_alertQueue[i].skipIfOff && skipIfOff;
      return true;
    }
  }
  if (g_alertQueueLen >= kAlertQueueCap) {
    return false;
  }
  g_alertQueue[g_alertQueueLen++] = QueuedAlert{kind, skipIfOff};
  return true;
}

bool popQueuedAlert(QueuedAlert& out) {
  if (g_alertQueueLen == 0U) {
    return false;
  }
  out = g_alertQueue[0];
  for (size_t i = 1U; i < g_alertQueueLen; ++i) {
    g_alertQueue[i - 1U] = g_alertQueue[i];
  }
  --g_alertQueueLen;
  return true;
}

void fillPortalStateJson(JsonDocument& doc) {
  doc["ok"] = true;
  doc["mode"] = PortalStateMachine::modeToString(g_portal.mode());
  doc["hue_deg"] = g_portal.hueDeg();
  doc["sat_pct"] = g_portal.satPct();
  doc["brightness_pct"] = g_portal.brightnessPct();
  doc["temp_pct"] = g_portal.tempPct();
  doc["warm_white"] = g_portal.isWarmWhite();
  doc["hue_locked"] = g_portal.isHueLocked();
  doc["alert_active"] = g_alertRunning;
}

bool checkWebhookAuth(NetworkClient& client,
                      const httputil::ParsedHttpHead& head,
                      uint32_t remoteIpRaw,
                      bool recordSuccessNow = true) {
  if (g_webhookToken.length() == 0) {
    g_httpAuthBackoff.recordAuthFailure(remoteIpRaw, millis());
    sendHttpJsonError(client, 401, head.origin, "webhook_token_not_configured");
    return false;
  }
  const String provided(head.authToken.c_str());
  if (!constantTimeTokenMatch(provided, g_webhookToken)) {
    g_httpAuthBackoff.recordAuthFailure(remoteIpRaw, millis());
    sendHttpJsonError(client, 401, head.origin, "unauthorized");
    return false;
  }
  if (recordSuccessNow) {
    g_httpAuthBackoff.recordAuthSuccess(remoteIpRaw);
  }
  return true;
}

void handleHttpOptions(NetworkClient& client, const std::string& origin) {
  sendHttpResponse(client, 204, "text/plain", origin, "");
}

void handleHttpHealth(NetworkClient& client, const std::string& origin) {
  reapCompletedStripJobs();
  JsonDocument doc;
  doc["ok"] = true;
  doc["wifi_connected"] = (WiFi.status() == WL_CONNECTED);
  doc["ip"] = (WiFi.status() == WL_CONNECTED) ? WiFi.localIP().toString() : "0.0.0.0";
  doc["rssi"] = (WiFi.status() == WL_CONNECTED) ? WiFi.RSSI() : 0;
  doc["bulb_configured"] = g_bulb.isConfigured();
  doc["bulb_connected"] = g_bulb.isConnected();
  doc["bulb_ip"] = g_bulb.ip();
  doc["bulb_version"] = tuya::versionToString(g_bulb.activeVersion());
  doc["bulb_type"] = TuyaBulbClient::bulbTypeToString(g_bulb.bulbType());
  doc["portal_mode"] = PortalStateMachine::modeToString(g_portal.mode());
  doc["hue_deg"] = g_portal.hueDeg();
  doc["brightness_pct"] = g_portal.brightnessPct();
  doc["warm_white"] = g_portal.isWarmWhite();
  doc["oled_ok"] = isPortalOledAvailable();
  doc["oled_awake"] = isPortalOledAwake();
  doc["alert_active"] = g_alertRunning;
  doc["webhook_configured"] = (g_webhookToken.length() > 0);
  doc["feed_configured"] = (g_feedUrl.length() > 0);
  const int64_t nowSec = static_cast<int64_t>(std::time(nullptr));
  char hhmm[8];
  SleepScheduler::formatLocalHHMM(nowSec, bulbcfg::kSleepSchedule.tzOffsetMins, hhmm, sizeof(hhmm));
  doc["local_time"] = hhmm;
  doc["clock_synced"] = g_clockSynced || SleepScheduler::isClockValid(nowSec);
  doc["quiet_hours"] = SleepScheduler::isInQuietHours(nowSec, bulbcfg::kSleepSchedule);
  doc["reset_reason"] = resetReasonToString(g_resetReason);
  doc["wdt_active"] = g_wdtEnabled;
  doc["feed_fails"] = g_watchdog.consecutiveFeedFails();
  doc["health_enabled"] = bulbcfg::kBulbHealth.enabled;
  doc["bulb_tracking_on"] = g_bulbHealth.isTrackingOn();
  doc["bulb_on_mins"] = static_cast<unsigned long>(g_bulbHealth.continuousOnMins());
  doc["max_on_mins"] = bulbcfg::kBulbHealth.maxContinuousOnMins;
  doc["default_max_brightness_pct"] = bulbcfg::kBulbHealth.defaultMaxBrightnessPct;
  doc["brightness_session_handled"] = g_bulbHealth.isSessionBrightnessHandled();
  doc["bulb_state_known"] = g_bulbStateKnown;
  doc["bulb_is_on"] = g_bulbIsOn;
  doc["strip_enabled"] = bulbcfg::kLedStrip.enabled;
  doc["strip_ip"] = g_stripIp;
  doc["strip_mode"] =
      (g_stripAppliedValid && g_stripLastApplied.powerOn)
          ? StripScheduler::modeToString(g_stripLastApplied.mode)
          : "off";
  doc["strip_power"] = g_stripAppliedValid && g_stripLastApplied.powerOn;
  doc["strip_party_active"] = httputil::computeStripPartyActive(
      bulbcfg::kLedStrip, g_stripAppliedValid, g_stripLastApplied);
  doc["strip_override_active"] = g_stripOverride.isActive();
  doc["strip_gesture_pending"] = g_stripGestureLoop.hasPending();
  doc["market_ok"] = g_market.valid;
  doc["market_price"] = g_marketPrice;
  doc["market_change_pct"] = g_market.changePct;
  doc["market_ts"] = g_market.marketTs;
  doc["free_heap"] = static_cast<unsigned long>(ESP.getFreeHeap());
  doc["max_alloc_heap"] = static_cast<unsigned long>(ESP.getMaxAllocHeap());
  doc["uptime_s"] = static_cast<unsigned long>(millis() / 1000UL);
  sendHttpJson(client, 200, origin, doc);
}

int extractIntField(JsonObjectConst obj,
                    const char* const* keys,
                    size_t keyCount,
                    int fallback) {
  for (size_t i = 0; i < keyCount; ++i) {
    const JsonVariantConst v = obj[keys[i]];
    if (v.is<int>()) {
      return v.as<int>();
    }
    if (v.is<double>()) {
      return static_cast<int>(std::llround(v.as<double>()));
    }
  }
  return fallback;
}

void handleHttpAlert(NetworkClient& client, const std::string& origin, const std::string& body) {
  JsonDocument bodyDoc;
  if (deserializeJson(bodyDoc, body) != DeserializationError::Ok ||
      !bodyDoc.is<JsonObjectConst>()) {
    sendHttpJsonError(client, 400, origin, "invalid_json");
    return;
  }
  const char* rawPattern = bodyDoc["pattern"].as<const char*>();
  if (!rawPattern) {
    rawPattern = bodyDoc["type"].as<const char*>();
  }
  AlertKind kind = AlertKind::Calendar;
  if (!rawPattern || !parseAlertKindString(String(rawPattern), kind)) {
    sendHttpJsonError(client, 400, origin, "invalid_pattern");
    return;
  }
  if (!g_bulb.isConfigured()) {
    sendHttpJsonError(client, 503, origin, "bulb_not_configured");
    return;
  }
  if (!enqueueAlert(kind, false)) {
    sendHttpJsonError(client, 429, origin, "alert_queue_full");
    return;
  }
  JsonDocument resp;
  resp["ok"] = true;
  resp["queued"] = true;
  resp["pattern"] = TuyaBulbClient::alertKindToString(kind);
  sendHttpJson(client, 202, origin, resp);
}

void handleHttpPortal(NetworkClient& client, const std::string& origin, const std::string& body) {
  JsonDocument bodyDoc;
  if (deserializeJson(bodyDoc, body) != DeserializationError::Ok ||
      !bodyDoc.is<JsonObjectConst>()) {
    sendHttpJsonError(client, 400, origin, "invalid_json");
    return;
  }
  const JsonObjectConst obj = bodyDoc.as<JsonObjectConst>();

  const String action = bodyDoc["action"] | "";
  const uint32_t now = millis();
  const uint32_t prevStateRev = g_portal.stateRev();
  bool immediateForce = false;

  if (action == "rotate") {
    notePortalUserActivity(now);
    const int steps = bodyDoc["steps"] | 0;
    if (steps != 0 && g_portal.mode() == PortalMode::STATUS_VIEW) {
      g_portal.onShortPress(now);
    }
    g_portal.onRotate(steps, now);
  } else if (action == "short_press" || action == "double_press" || action == "tube_white" ||
             action == "triple_press" || action == "warm_white" || action == "long_press") {
    notePortalUserActivity(now);
    if (action == "short_press") {
      g_portal.onShortPress(now);
    } else if (action == "double_press" || action == "tube_white") {
      g_portal.onDoublePress(now);
      immediateForce = true;
    } else if (action == "triple_press" || action == "warm_white") {
      g_portal.onTriplePress(now);
      immediateForce = true;
    } else {
      g_portal.onLongPress(now);
      immediateForce = true;
    }
    if (g_portal.consumeDismissRequested()) {
      g_bulb.requestDismiss();
    }
  } else if (action == "set_hsv") {
    notePortalUserActivity(now);
    static constexpr const char* kHueKeys[] = {"hue", "h", "hue_deg"};
    static constexpr const char* kSatKeys[] = {"sat", "s", "sat_pct"};
    static constexpr const char* kValKeys[] = {"val", "v", "val_pct", "brightness"};
    const int hue = extractIntField(obj, kHueKeys, 3, g_portal.hueDeg());
    const int sat = extractIntField(obj, kSatKeys, 3, 100);
    const int val = extractIntField(obj, kValKeys, 4, g_portal.brightnessPct());
    g_portal.setHsv(hue, sat, val, now);
    immediateForce = true;
  } else if (action == "set_white") {
    notePortalUserActivity(now);
    static constexpr const char* kBrKeys[] = {"brightness", "v", "val_pct"};
    static constexpr const char* kTmpKeys[] = {"temp", "colourtemp"};
    const int br = extractIntField(obj, kBrKeys, 3, PortalStateMachine::kResetBrightnessPct);
    const int tmp = extractIntField(obj, kTmpKeys, 2, 50);
    g_portal.setWhite(br, tmp, now);
    immediateForce = true;
  } else if (action == "power" || action == "toggle_power") {
    const bool isToggle = (action == "toggle_power");
    if (!isToggle && !bodyDoc["on"].is<bool>()) {
      sendHttpJsonError(client, 400, origin, "invalid_on_field");
      return;
    }
    uint32_t seq = 0U;
    if (!httputil::extractOptionalUint32Field(obj, "seq", seq)) {
      sendHttpJsonError(client, 400, origin, "invalid_seq_field");
      return;
    }
    if (isToggle && g_alertRunning) {
      if (seq != 0U) {
        g_powerQueue.recordCompletedSeq(seq);
      }
      g_bulb.requestDismiss();
      refreshPortalOled(millis(), true, false);
      JsonDocument resp;
      fillPortalStateJson(resp);
      resp["action"] = "toggle_power";
      resp["dismissed"] = true;
      sendHttpJson(client, 200, origin, resp);
      return;
    }
    if (g_alertRunning) {
      sendHttpJsonError(client, 409, origin, "alert_active");
      return;
    }
    if (seq != 0U && g_powerQueue.isDuplicateSeq(seq)) {
      JsonDocument resp;
      fillPortalStateJson(resp);
      resp["action"] = isToggle ? "toggle_power" : "power";
      resp["dedup"] = true;
      resp["bulb_on"] = (g_bulbStateKnown ? g_bulbIsOn : g_portalLocalPowerOn);
      sendHttpJson(client, 200, origin, resp);
      return;
    }
    if (!g_bulb.isConfigured()) {
      sendHttpJsonError(client, 503, origin, "bulb_not_configured");
      return;
    }
    const notifier::PowerActionKind pKind =
        isToggle ? notifier::PowerActionKind::Toggle
                 : (bodyDoc["on"].as<bool>() ? notifier::PowerActionKind::SetOn
                                             : notifier::PowerActionKind::SetOff);
    const notifier::PowerActionOrigin pOrigin =
        isToggle ? notifier::PowerActionOrigin::BedsideWave : notifier::PowerActionOrigin::HttpPower;
    const bool currentEst = g_bulbStateKnown ? g_bulbIsOn : g_portalLocalPowerOn;
    const bool optimisticOn = isToggle ? !currentEst : (pKind == notifier::PowerActionKind::SetOn);

    if (isToggle) {
      // Fast-path only when Tuya session is already open + DP type & power state known;
      // otherwise enqueue immediately (0ms due) so ESP #2 responds to ESP #1 in < 5ms (<< 1.6s)
      // and only displays the "BEDSIDE LIGHT ON/OFF" toast once hardware delivery is confirmed.
      const bool canFastToggle =
          !g_bulbBusy && !isPortalBulbInBackoff(now) && g_bulb.hasReadySession() &&
          g_bulb.bulbType() != BulbType::Unknown && g_bulbStateKnown;
      if (!canFastToggle) {
        resetPortalBulbBackoff();
        notePortalUserActivity(now);
        g_powerQueue.enqueue(pKind, pOrigin, seq, now);
        JsonDocument resp;
        fillPortalStateJson(resp);
        resp["action"] = "toggle_power";
        resp["queued"] = true;
        resp["bulb_on"] = optimisticOn;
        sendHttpJson(client, 202, origin, resp);
        return;
      }

      bool confirmedOn = optimisticOn;
      if (!executeBulbPowerActionOnce(pKind, pOrigin, confirmedOn, true)) {
        const uint32_t failNow = millis();
        notePortalUserActivity(failNow);
        const notifier::PowerActionKind retryKind =
            confirmedOn ? notifier::PowerActionKind::SetOn : notifier::PowerActionKind::SetOff;
        g_powerQueue.enqueueAfterInitialFailure(retryKind, pOrigin, seq, failNow);
        JsonDocument resp;
        fillPortalStateJson(resp);
        resp["action"] = "toggle_power";
        resp["queued"] = true;
        resp["retrying"] = true;
        resp["bulb_on"] = confirmedOn;
        sendHttpJson(client, 202, origin, resp);
        return;
      }
      if (seq != 0U) {
        g_powerQueue.recordCompletedSeq(seq);
      }
      JsonDocument resp;
      fillPortalStateJson(resp);
      resp["action"] = "toggle_power";
      resp["bulb_on"] = confirmedOn;
      sendHttpJson(client, 200, origin, resp);
      return;
    }

    // Explicit HTTP `power` (SetOn / SetOff): queue if nested inside a background bulb callback
    if (g_bulbBusy) {
      resetPortalBulbBackoff();
      notePortalUserActivity(now);
      g_powerQueue.enqueue(pKind, pOrigin, seq, now);
      JsonDocument resp;
      fillPortalStateJson(resp);
      resp["queued"] = true;
      resp["bulb_on"] = optimisticOn;
      sendHttpJson(client, 202, origin, resp);
      return;
    }

    bool on = false;
    if (!executeBulbPowerActionOnce(pKind, pOrigin, on)) {
      const uint32_t failNow = millis();
      notePortalUserActivity(failNow);
      g_powerQueue.enqueueAfterInitialFailure(pKind, pOrigin, seq, failNow);
      notePortalBulbFailure(failNow);
      sendHttpJsonError(client, 502, origin, "bulb_unreachable");
      return;
    }
    if (seq != 0U) {
      g_powerQueue.recordCompletedSeq(seq);
    }
    JsonDocument resp;
    fillPortalStateJson(resp);
    resp["bulb_on"] = on;
    sendHttpJson(client, 200, origin, resp);
    return;
  } else if (action == "toggle_strip_party" || action == "strip_party" ||
             action == "strip_auto") {
    // Reap any just-completed worker result (and any mid-settle cold-boot 0x81 ToggleParty
    // resolution) first so target inversion and g_stripLastApplied are strictly up-to-date.
    reapCompletedStripJobs();
    const bool effectiveStripAppliedValid = g_stripAppliedValid && !isStripAutoJobInFlight();
    const httputil::StripPortalEvalResult eval = httputil::evaluateStripPortalAction(
        obj,
        action.c_str(),
        bulbcfg::kLedStrip,
        g_stripConfigured,
        g_stripWorkerTask != nullptr,
        effectiveStripAppliedValid,
        g_stripLastApplied,
        g_stripOverride.isActive(),
        now,
        g_stripGestureLoop);
    if (eval.errorCode != nullptr) {
      sendHttpJsonError(client, eval.httpStatus, origin, eval.errorCode);
      return;
    }
    if (eval.isStripAuto) {
      preemptActiveStripWorkerIfRunning();
      clearStripManualOverride();
      invalidateStripScheduleState();
      clearBedsideStripToast(now);
      if (isPortalOledAwake()) {
        refreshPortalOled(now, false, false);
      }
      JsonDocument resp;
      fillPortalStateJson(resp);
      resp["action"] = eval.action;
      resp["strip_party_active"] = eval.stripPartyActive;
      resp["strip_override_active"] = eval.stripOverrideActive;
      sendHttpJson(client, eval.httpStatus, origin, resp);
      return;
    }
    if (eval.dedup) {
      JsonDocument resp;
      fillPortalStateJson(resp);
      resp["action"] = eval.action;
      resp["dedup"] = true;
      resp["strip_mode"] = eval.stripMode;
      resp["strip_power"] = eval.stripPower;
      resp["strip_party_active"] = eval.stripPartyActive;
      resp["strip_override_active"] = eval.stripOverrideActive;
      sendHttpJson(client, eval.httpStatus, origin, resp);
      return;
    }

    // g_stripGestureLoop.hasPending() immediately blocks StripScheduler; slot-aware manual
    // override is armed in reapCompletedStripJobs() upon confirmed hardware delivery so cancelled
    // or unreachable gestures never leak a multi-hour schedule freeze. Only preempt strip_ctrl
    // when an AutoSchedule job or an opposite-polarity gesture is running (coalescing identical
    // SetParty/SetOff targets without aborting an already-in-flight transaction).
    preemptActiveStripWorkerForGesture(eval.preemptInFlightGesture);
    serviceStripSubsystemTick();

    JsonDocument resp;
    fillPortalStateJson(resp);
    resp["action"] = eval.action;
    resp["queued"] = true;
    resp["strip_mode"] = eval.stripMode;
    resp["strip_power"] = eval.stripPower;
    resp["strip_party_active"] = eval.stripPartyActive;
    resp["strip_override_active"] = eval.stripOverrideActive;
    sendHttpJson(client, eval.httpStatus, origin, resp);
    return;
  } else {
    sendHttpJsonError(client, 400, origin, "unknown_action");
    return;
  }

  if (g_portal.stateRev() != prevStateRev && g_portal.isDirty() && g_powerQueue.hasPending()) {
    g_powerQueue.clear();
    clearBedsideWaveToast(now);
  }

  // Respect offline bulb backoff & LiveBulbPacer single-frame-in-flight pacing on HTTP /portal too:
  // leave g_portal dirty so flushPortalBulbUpdateIfReady() emits coalesced updates without flooding.
  const bool forceFlush = immediateForce || g_portal.isForceFlushPending();
  bool pacerReady = false;
  if (!g_alertRunning && !g_bulbBusy && !g_powerQueue.hasPending() &&
      WiFi.status() == WL_CONNECTED && g_bulb.isConfigured() &&
      !isPortalBulbInBackoff(now) && g_portal.canEmitBulbUpdate(now, immediateForce)) {
    (void)g_bulb.pollLivePipeReady(now);
    pacerReady = g_bulb.livePacer().canEmit(now, g_portal.lastInputMs(), forceFlush);
  }
  if (pacerReady) {
    if (matchesPortalEmittedTuple(g_portal)) {
      g_portal.markBulbUpdateEmitted(now);
    } else {
      PortalEmittedTuple sentTuple;
      uint32_t sentRev = 0U;
      if (!emitPortalUpdateToBulb(sentTuple, sentRev)) {
        const uint32_t failNow = millis();
        notePortalDirtyEmitFailure(sentRev, failNow);
        wakePortalPreviewLed(failNow);
        sendHttpJsonError(client, 502, origin, "bulb_unreachable");
        return;
      }
      recordPortalBulbEmitSuccess(sentTuple, sentRev, millis());
    }
  }
  wakePortalPreviewLed(millis());

  JsonDocument resp;
  fillPortalStateJson(resp);
  if (g_portal.isDirty()) {
    resp["deferred"] = true;
  }
  sendHttpJson(client, 200, origin, resp);
}

void serviceHttpServer() {
  static bool inHttp = false;
  if (inHttp) {
    return;
  }
  NetworkClient client = g_httpServer.accept();
  if (!client) {
    return;
  }
  ScopedBoolGuard guard(inHttp);
  client.setTimeout(250);
  const uint32_t acceptNow = millis();
  const uint32_t remoteIpRaw = static_cast<uint32_t>(client.remoteIP());
  if (g_httpAuthBackoff.isLockedOut(remoteIpRaw, acceptNow)) {
    sendHttpJsonError(client, 429, "", "auth_backoff");
    client.stop();
    return;
  }
  const uint32_t headerDeadline = acceptNow + httputil::kHttpHeaderTimeoutMs;

  static char headBuf[httputil::kMaxHttpHeaderBytes + 1];
  size_t headBytes = 0;
  size_t headerParseLen = 0;
  size_t headerTermEnd = 0;
  bool foundTerm = false;
  bool headersTooLarge = false;
  bool timedOut = false;

  while (!foundTerm) {
    feedWatchdog();
    servicePortalInteractiveTick();
    if (static_cast<int32_t>(millis() - headerDeadline) >= 0) {
      timedOut = true;
      break;
    }
    const int avail = client.available();
    if (avail > 0) {
      const size_t space = httputil::kMaxHttpHeaderBytes - headBytes;
      if (space == 0U) {
        headersTooLarge = true;
        break;
      }
      const size_t scanStart = (headBytes >= 3U) ? (headBytes - 3U) : 0U;
      const size_t toRead = std::min<size_t>(static_cast<size_t>(avail), space);
      const int got = client.read(reinterpret_cast<uint8_t*>(headBuf + headBytes), toRead);
      if (got > 0) {
        headBytes += static_cast<size_t>(got);
        for (size_t i = scanStart; i + 3U < headBytes; ++i) {
          if (headBuf[i] == '\r' && headBuf[i + 1U] == '\n' &&
              headBuf[i + 2U] == '\r' && headBuf[i + 3U] == '\n') {
            headerParseLen = i + 2U;
            headerTermEnd = i + 4U;
            foundTerm = true;
            break;
          }
        }
        if (!foundTerm && headBytes >= httputil::kMaxHttpHeaderBytes) {
          headersTooLarge = true;
          break;
        }
      }
      continue;
    }
    if (isTcpPeerClosed(client)) {
      break;
    }
    delay(2);
  }

  if (headersTooLarge) {
    hotspot::secureZero(headBuf, headBytes);
    sendHttpJsonError(client, 431, "", "headers_too_large");
    client.stop();
    return;
  }
  if (timedOut) {
    hotspot::secureZero(headBuf, headBytes);
    g_httpAuthBackoff.recordAuthFailure(remoteIpRaw, millis());
    sendHttpJsonError(client, 408, "", "request_timeout");
    client.stop();
    return;
  }
  if (!foundTerm) {
    hotspot::secureZero(headBuf, headBytes);
    client.stop();
    return;
  }

  httputil::ParsedHttpHead head;
  const httputil::HttpHeadParseResult parseRes =
      httputil::parseHttpHead(headBuf, headerParseLen, head);
  std::string preReadBody;
  if (headBytes > headerTermEnd) {
    const size_t preReadLen =
        std::min<size_t>(headBytes - headerTermEnd, httputil::kMaxHttpPostBytes);
    preReadBody.assign(headBuf + headerTermEnd, preReadLen);
  }
  hotspot::secureZero(headBuf, headBytes);
  if (parseRes == httputil::HttpHeadParseResult::HeadersTooLarge) {
    sendHttpJsonError(client, 431, "", "headers_too_large");
    client.stop();
    return;
  }
  if (parseRes == httputil::HttpHeadParseResult::BadContentLength) {
    sendHttpJsonError(client, 400, head.origin, "bad_content_length");
    client.stop();
    return;
  }
  if (parseRes != httputil::HttpHeadParseResult::Ok) {
    sendHttpJsonError(client, 400, head.origin, "bad_request");
    client.stop();
    return;
  }

  const bool knownRoute =
      (head.path == "/health" || head.path == "/alert" || head.path == "/portal");
  if (!knownRoute) {
    sendHttpJsonError(client, 404, head.origin, "not_found");
    client.stop();
    return;
  }

  if (head.method == "OPTIONS") {
    handleHttpOptions(client, head.origin);
    client.stop();
    return;
  }

  if (head.path == "/health") {
    if (head.method != "GET") {
      sendHttpJsonError(client, 405, head.origin, "method_not_allowed");
      client.stop();
      return;
    }
    if (!checkWebhookAuth(client, head, remoteIpRaw)) {
      client.stop();
      return;
    }
    handleHttpHealth(client, head.origin);
    client.stop();
    return;
  }

  // Only POST /alert and POST /portal remain
  if (head.method != "POST") {
    sendHttpJsonError(client, 405, head.origin, "method_not_allowed");
    client.stop();
    return;
  }
  if (!checkWebhookAuth(client, head, remoteIpRaw, false)) {
    client.stop();
    return;
  }
  if (head.hasTransferEncoding) {
    sendHttpJsonError(client, 400, head.origin, "unsupported_transfer_encoding");
    client.stop();
    return;
  }
  if (head.contentLength > httputil::kMaxHttpPostBytes) {
    sendHttpJsonError(client, 413, head.origin, "payload_too_large");
    client.stop();
    return;
  }
  if (head.path == "/alert") {
    if (g_alertRunning || hasQueuedAlerts()) {
      sendHttpJsonError(client, 409, head.origin, "alert_already_active");
      client.stop();
      return;
    }
    if (g_lastAlertFinishedMs != 0U) {
      if (static_cast<uint32_t>(millis() - g_lastAlertFinishedMs) < kHttpAlertCooldownMs) {
        sendHttpJsonError(client, 429, head.origin, "alert_cooldown_active");
        client.stop();
        return;
      }
      g_lastAlertFinishedMs = 0U;
    }
  }

  const uint32_t bodyStartNow = millis();
  const uint32_t bodyDeadline = bodyStartNow + httputil::kHttpBodyTimeoutMs;
  const uint32_t totalDeadline = acceptNow + httputil::kHttpRequestTimeoutMs;
  const uint32_t deadline =
      (static_cast<int32_t>(bodyDeadline - totalDeadline) <= 0) ? bodyDeadline : totalDeadline;

  std::string body;
  body.reserve(head.contentLength);
  const size_t initialCopy = std::min(preReadBody.size(), head.contentLength);
  if (initialCopy > 0U) {
    body.assign(preReadBody.data(), initialCopy);
  }
  if (!preReadBody.empty()) {
    hotspot::secureZero(&preReadBody[0], preReadBody.size());
    preReadBody.clear();
  }
  while (body.size() < head.contentLength) {
    feedWatchdog();
    servicePortalInteractiveTick();
    if (static_cast<int32_t>(millis() - deadline) >= 0) {
      sendHttpJsonError(client, 408, head.origin, "request_timeout");
      client.stop();
      return;
    }
    const int avail = client.available();
    if (avail > 0) {
      static char chunk[256];
      const size_t want = std::min<size_t>(
          head.contentLength - body.size(),
          std::min<size_t>(sizeof(chunk), static_cast<size_t>(avail)));
      const int got = client.read(reinterpret_cast<uint8_t*>(chunk), want);
      if (got > 0) {
        body.append(chunk, static_cast<size_t>(got));
        hotspot::secureZero(chunk, static_cast<size_t>(got));
      }
      continue;
    }
    if (isTcpPeerClosed(client)) {
      sendHttpJsonError(client, 400, head.origin, "incomplete_body");
      client.stop();
      return;
    }
    delay(2);
  }
  g_httpAuthBackoff.recordAuthSuccess(remoteIpRaw);

  if (head.path == "/alert") {
    handleHttpAlert(client, head.origin, body);
  } else {
    handleHttpPortal(client, head.origin, body);
  }
  client.stop();
}

void setupHttpServer() {
  g_httpServer.begin();
  g_httpServer.setNoDelay(true);
}

void connectWifi(bool force);

void handleFeedWatchdogResult(bool ok) {
  WatchdogReason reason = WatchdogReason::None;
  (void)g_watchdog.onFeedResult(ok, &reason);
}

enum class HttpsJobKind : uint8_t {
  None = 0,
  Feed = 1,
  Market = 2,
};

struct HttpsJobRequest {
  HttpsJobKind kind = HttpsJobKind::None;
  uint32_t epoch = 0U;
  bool wasInitialPoll = false;
  const char* rootCaOrNull = nullptr;
  char url[512]{};
  char configuredHost[128]{};
};
static_assert(sizeof(HttpsJobRequest::url) == httputil::kMaxFeedRequestUrlBytes,
              "HttpsJobRequest::url must match httputil::kMaxFeedRequestUrlBytes");
static_assert(sizeof(HttpsJobRequest::configuredHost) == httputil::kMaxFeedHostBytes,
              "HttpsJobRequest::configuredHost must match httputil::kMaxFeedHostBytes");

struct HttpsJobResult {
  bool ready = false;
  HttpsJobKind kind = HttpsJobKind::None;
  uint32_t epoch = 0U;
  bool wasInitialPoll = false;
  bool aborted = false;
  int httpStatus = 0;
  bool transportAndJsonOk = false;
  bool feedOk = false;
  char feedError[48]{};
  int64_t feedTs = 0;
  bool hasDateHdrTs = false;
  int64_t dateHdrTs = 0;
  bool hasMarket = false;
  MarketSnapshot market{};
  double marketPrice = 0.0;
  bool hasMeeting = false;
  bool meetingAlert = false;
  char meetingId[96]{};
  bool hasGmail = false;
  char gmailLatestId[64]{};
};

constexpr uint32_t kHttpsWorkerStackBytes = 12288U;
SemaphoreHandle_t g_httpsMutex = nullptr;
SemaphoreHandle_t g_httpsWakeSem = nullptr;
TaskHandle_t g_httpsWorkerTask = nullptr;
std::atomic<bool> g_httpsAbortRequested{false};
uint32_t g_httpsConfigEpoch = 1U;
bool g_httpsJobRunning = false;
HttpsJobRequest g_httpsPendingReq{};
HttpsJobResult g_httpsCompletedRes{};

bool isHttpsWorkerBusy() {
  if (g_httpsMutex == nullptr || xSemaphoreTake(g_httpsMutex, portMAX_DELAY) != pdTRUE) {
    return false;
  }
  const bool busy = g_httpsJobRunning || g_httpsCompletedRes.ready;
  xSemaphoreGive(g_httpsMutex);
  return busy;
}

bool shouldAbortWorkerHttps() {
  return g_httpsAbortRequested.load(std::memory_order_relaxed) || (WiFi.status() != WL_CONNECTED);
}

bool readStreamLineBoundedWorker(NetworkClient* stream,
                                 uint32_t deadlineMs,
                                 std::string& outLine,
                                 size_t maxLineLen) {
  outLine.clear();
  while (static_cast<int32_t>(millis() - deadlineMs) < 0) {
    if (shouldAbortWorkerHttps()) {
      return false;
    }
    if (stream->available() > 0) {
      const int c = stream->read();
      if (c < 0) {
        return false;
      }
      if (c == '\n') {
        if (!outLine.empty() && outLine.back() == '\r') {
          outLine.pop_back();
        }
        return true;
      }
      if (outLine.size() >= maxLineLen) {
        return false;
      }
      outLine.push_back(static_cast<char>(c));
      continue;
    }
    if (!stream->connected()) {
      return false;
    }
    vTaskDelay(pdMS_TO_TICKS(2));
  }
  return false;
}

bool readBoundedHttpBodyWorker(NetworkClient* stream,
                               int contentLen,
                               bool isChunked,
                               size_t maxBodyBytes,
                               uint32_t deadlineMs,
                               std::string& outBody) {
  outBody.clear();
  if (!stream || maxBodyBytes == 0U) {
    return false;
  }
  outBody.reserve(std::min<size_t>(maxBodyBytes, 1024U));

  if (isChunked) {
    std::string line;
    uint8_t buf[256];
    while (static_cast<int32_t>(millis() - deadlineMs) < 0) {
      if (!readStreamLineBoundedWorker(stream, deadlineMs, line, 64U)) {
        return false;
      }
      const size_t semi = line.find(';');
      if (semi != std::string::npos) {
        line.resize(semi);
      }
      while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) {
        line.pop_back();
      }
      if (line.empty()) {
        return false;
      }
      size_t chunkSize = 0U;
      for (char ch : line) {
        unsigned digit = 0U;
        if (ch >= '0' && ch <= '9') {
          digit = static_cast<unsigned>(ch - '0');
        } else if (ch >= 'a' && ch <= 'f') {
          digit = static_cast<unsigned>(ch - 'a' + 10);
        } else if (ch >= 'A' && ch <= 'F') {
          digit = static_cast<unsigned>(ch - 'A' + 10);
        } else {
          return false;
        }
        if (digit > maxBodyBytes || chunkSize > (maxBodyBytes - digit) / 16U) {
          return false;
        }
        chunkSize = chunkSize * 16U + digit;
      }
      if (chunkSize == 0U) {
        return !outBody.empty();
      }
      if (chunkSize > (maxBodyBytes - outBody.size())) {
        return false;
      }
      size_t rem = chunkSize;
      while (rem > 0U) {
        if (shouldAbortWorkerHttps()) {
          return false;
        }
        if (static_cast<int32_t>(millis() - deadlineMs) >= 0) {
          return false;
        }
        const int avail = stream->available();
        if (avail > 0) {
          const size_t want =
              std::min<size_t>(rem, std::min<size_t>(sizeof(buf), static_cast<size_t>(avail)));
          const int got = stream->read(buf, want);
          if (got <= 0) {
            return false;
          }
          outBody.append(reinterpret_cast<const char*>(buf), static_cast<size_t>(got));
          rem -= static_cast<size_t>(got);
          continue;
        }
        if (!stream->connected()) {
          return false;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
      }
      if (!readStreamLineBoundedWorker(stream, deadlineMs, line, 16U) || !line.empty()) {
        return false;
      }
    }
    return false;
  }

  if (contentLen == 0) {
    return false;
  }
  size_t remaining = (contentLen > 0) ? static_cast<size_t>(contentLen) : 0U;
  uint8_t buf[256];
  while (static_cast<int32_t>(millis() - deadlineMs) < 0) {
    if (shouldAbortWorkerHttps()) {
      return false;
    }
    const int avail = stream->available();
    if (avail > 0) {
      size_t want = std::min<size_t>(sizeof(buf), static_cast<size_t>(avail));
      if (contentLen >= 0) {
        want = std::min<size_t>(want, remaining);
      }
      if (want > (maxBodyBytes - outBody.size())) {
        return false;
      }
      const int got = stream->read(buf, want);
      if (got > 0) {
        outBody.append(reinterpret_cast<const char*>(buf), static_cast<size_t>(got));
        if (contentLen >= 0) {
          remaining -= static_cast<size_t>(got);
          if (remaining == 0U) {
            return true;
          }
        }
      }
      continue;
    }
    if (!stream->connected()) {
      return (contentLen < 0) ? !outBody.empty() : (remaining == 0U);
    }
    vTaskDelay(pdMS_TO_TICKS(2));
  }
  return false;
}

bool httpsGetBoundedWorker(const char* initialUrl,
                           const char* rootCaOrNull,
                           const char* userAgentOrNull,
                           const char* const* allowedHosts,
                           size_t allowedHostCount,
                           uint8_t maxRedirects,
                           size_t maxBodyBytes,
                           std::string& outBody,
                           int& outStatus,
                           String* outDateHeader) {
  outBody.clear();
  outStatus = 0;
  if (outDateHeader) {
    *outDateHeader = "";
  }
  if (!initialUrl || initialUrl[0] == '\0') {
    return false;
  }
  String currentUrl(initialUrl);
  for (uint8_t hop = 0U; hop <= maxRedirects; ++hop) {
    if (!httputil::isAllowedHttpsUrl(std::string(currentUrl.c_str()), allowedHosts,
                                     allowedHostCount)) {
      return false;
    }
    if (shouldAbortWorkerHttps()) {
      return false;
    }
    NetworkClientSecure tlsClient;
    if (rootCaOrNull && rootCaOrNull[0] != '\0') {
      tlsClient.setCACert(rootCaOrNull);
    } else {
      tlsClient.useBuiltinCACertBundle();
    }
    tlsClient.setHandshakeTimeout(kHttpsHandshakeTimeoutSec);

    HTTPClient http;
    http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
    http.setRedirectLimit(0);
    http.setReuse(false);
    http.setConnectTimeout(kHttpsConnectTimeoutMs);
    http.setTimeout(kHttpsReadTimeoutMs);
    if (userAgentOrNull && userAgentOrNull[0] != '\0') {
      http.setUserAgent(userAgentOrNull);
    }
    const char* headerKeys[] = {"Date", "Transfer-Encoding"};
    http.collectHeaders(headerKeys, 2);

    if (!http.begin(tlsClient, currentUrl)) {
      return false;
    }

    const int statusCode = http.GET();
    outStatus = statusCode;
    if (shouldAbortWorkerHttps()) {
      http.end();
      return false;
    }

    if (statusCode == HTTP_CODE_MOVED_PERMANENTLY || statusCode == HTTP_CODE_FOUND ||
        statusCode == HTTP_CODE_SEE_OTHER || statusCode == HTTP_CODE_TEMPORARY_REDIRECT ||
        statusCode == HTTP_CODE_PERMANENT_REDIRECT) {
      if (hop >= maxRedirects) {
        http.end();
        return false;
      }
      const String nextLoc = http.getLocation();
      http.end();
      if (nextLoc.length() > 1024U ||
          !httputil::isAllowedHttpsUrl(std::string(nextLoc.c_str()), allowedHosts,
                                       allowedHostCount)) {
        return false;
      }
      currentUrl = nextLoc;
      continue;
    }

    if (statusCode != HTTP_CODE_OK) {
      http.end();
      return false;
    }
    if (shouldAbortWorkerHttps()) {
      http.end();
      return false;
    }

    if (outDateHeader) {
      *outDateHeader = http.header("Date");
    }

    const int contentLen = http.getSize();
    if (contentLen > static_cast<int>(maxBodyBytes)) {
      http.end();
      return false;
    }

    String teHdr = http.header("Transfer-Encoding");
    teHdr.toLowerCase();
    const bool isChunked = (teHdr.indexOf("chunked") >= 0);

    const bool bodyOk = readBoundedHttpBodyWorker(
        http.getStreamPtr(),
        contentLen,
        isChunked,
        maxBodyBytes,
        millis() + kHttpsBodyDeadlineMs,
        outBody);
    http.end();

    if (!bodyOk || outBody.empty() || shouldAbortWorkerHttps()) {
      outBody.clear();
      return false;
    }
    return true;
  }
  return false;
}

void executeFeedHttpsJobInWorker(const HttpsJobRequest& req, HttpsJobResult& out) {
  std::string body;
  int statusCode = 0;
  const char* feedHosts[3] = {
      (req.configuredHost[0] != '\0') ? req.configuredHost : "script.google.com",
      "script.google.com",
      "script.googleusercontent.com",
  };
  if (!httpsGetBoundedWorker(req.url, req.rootCaOrNull, nullptr, feedHosts, 3U, 2U,
                             kMaxFeedBodyBytes, body, statusCode, nullptr)) {
    out.httpStatus = statusCode;
    out.aborted = shouldAbortWorkerHttps();
    return;
  }
  out.httpStatus = statusCode;
  if (shouldAbortWorkerHttps()) {
    out.aborted = true;
    return;
  }

  JsonDocument doc;
  if (deserializeJson(doc, body) != DeserializationError::Ok) {
    return;
  }
  out.transportAndJsonOk = true;
  out.feedOk = (doc["ok"] | false);
  if (!out.feedOk) {
    const char* err = doc["error"] | "feed_error";
    std::snprintf(out.feedError, sizeof(out.feedError), "%s", err);
    return;
  }

  out.feedTs = doc["ts"] | 0LL;

  if (doc["market"].is<JsonObjectConst>()) {
    const bool mktOk = doc["market"]["ok"] | false;
    const JsonVariantConst pctVar = doc["market"]["change_pct"];
    const int64_t mktTs = doc["market"]["market_ts"] | 0LL;
    const bool pctNumeric = !pctVar.is<bool>() && (pctVar.is<double>() || pctVar.is<long>());
    if (mktOk && pctNumeric && SleepScheduler::isClockValid(mktTs)) {
      out.hasMarket = true;
      out.market = MarketSnapshot{true, pctVar.as<double>(), mktTs};
      const double price = doc["market"]["price"] | 0.0;
      out.marketPrice = std::isfinite(price) ? price : 0.0;
    }
  }

  if (doc["meeting"].is<JsonObjectConst>()) {
    out.hasMeeting = true;
    out.meetingAlert = doc["meeting"]["alert"] | false;
    const char* mid = doc["meeting"]["id"] | "";
    std::snprintf(out.meetingId, sizeof(out.meetingId), "%s", mid);
  }

  if (doc["gmail"].is<JsonObjectConst>()) {
    out.hasGmail = true;
    const JsonVariantConst latestVar = doc["gmail"]["latest_id"];
    if (latestVar.is<const char*>()) {
      std::snprintf(out.gmailLatestId, sizeof(out.gmailLatestId), "%s",
                    latestVar.as<const char*>());
    }
  }
}

bool tryFetchYahooMarketInWorker(const char* url, HttpsJobResult& out) {
  std::string body;
  int statusCode = 0;
  String dateHdr;
  static constexpr const char* kMarketHosts[2] = {
      "query1.finance.yahoo.com",
      "query2.finance.yahoo.com",
  };
  if (!httpsGetBoundedWorker(url, nullptr, "Mozilla/5.0", kMarketHosts, 2U, 0U,
                             kMaxMarketBodyBytes, body, statusCode, &dateHdr)) {
    out.httpStatus = statusCode;
    return false;
  }
  out.httpStatus = statusCode;

  if (dateHdr.length() > 0) {
    int64_t hdrTs = 0;
    if (SleepScheduler::parseHttpDateUtc(dateHdr.c_str(), hdrTs)) {
      out.hasDateHdrTs = true;
      out.dateHdrTs = hdrTs;
    }
  }

  JsonDocument filter;
  JsonObject metaFilter = filter["chart"]["result"][0]["meta"].to<JsonObject>();
  metaFilter["regularMarketPrice"] = true;
  metaFilter["regularMarketChangePercent"] = true;
  metaFilter["chartPreviousClose"] = true;
  metaFilter["regularMarketTime"] = true;

  JsonDocument doc;
  if (deserializeJson(doc, body, DeserializationOption::Filter(filter)) !=
      DeserializationError::Ok) {
    return false;
  }
  const JsonObjectConst meta = doc["chart"]["result"][0]["meta"];
  if (meta.isNull()) {
    return false;
  }

  const JsonVariantConst priceVar = meta["regularMarketPrice"];
  const JsonVariantConst regPctVar = meta["regularMarketChangePercent"];
  const JsonVariantConst prevVar = meta["chartPreviousClose"];
  const JsonVariantConst tsVar = meta["regularMarketTime"];

  const bool priceNum = !priceVar.is<bool>() && (priceVar.is<double>() || priceVar.is<long>());
  const bool tsNum = !tsVar.is<bool>() && (tsVar.is<int64_t>() || tsVar.is<double>());
  if (!priceNum || !tsNum) {
    return false;
  }

  const bool hasRegPct = !regPctVar.is<bool>() && (regPctVar.is<double>() || regPctVar.is<long>());
  const bool hasPrev = !prevVar.is<bool>() && (prevVar.is<double>() || prevVar.is<long>());

  MarketSnapshot nextSnap;
  double nextPrice = 0.0;
  if (!StripScheduler::buildMarketSnapshot(
          priceVar.as<double>(),
          hasRegPct,
          hasRegPct ? regPctVar.as<double>() : 0.0,
          hasPrev,
          hasPrev ? prevVar.as<double>() : 0.0,
          tsVar.as<int64_t>(),
          nextSnap,
          nextPrice)) {
    return false;
  }
  out.transportAndJsonOk = true;
  out.hasMarket = true;
  out.market = nextSnap;
  out.marketPrice = nextPrice;
  return true;
}

void executeMarketHttpsJobInWorker(HttpsJobResult& out) {
  if (tryFetchYahooMarketInWorker(kMarketUrlPrimary, out)) {
    out.aborted = shouldAbortWorkerHttps();
    return;
  }
  if (shouldAbortWorkerHttps()) {
    out.aborted = true;
    return;
  }
  (void)tryFetchYahooMarketInWorker(kMarketUrlFallback, out);
  out.aborted = shouldAbortWorkerHttps();
}

void httpsWorkerTaskMain(void*) {
  for (;;) {
    if (xSemaphoreTake(g_httpsWakeSem, portMAX_DELAY) != pdTRUE) {
      continue;
    }
    HttpsJobRequest req{};
    bool hasJob = false;
    if (xSemaphoreTake(g_httpsMutex, portMAX_DELAY) == pdTRUE) {
      if (g_httpsJobRunning && g_httpsPendingReq.kind != HttpsJobKind::None) {
        req = g_httpsPendingReq;
        g_httpsPendingReq.kind = HttpsJobKind::None;
        hotspot::secureZero(g_httpsPendingReq.url, sizeof(g_httpsPendingReq.url));
        hotspot::secureZero(
            g_httpsPendingReq.configuredHost, sizeof(g_httpsPendingReq.configuredHost));
        hasJob = true;
      }
      xSemaphoreGive(g_httpsMutex);
    }

    if (!hasJob) {
      continue;
    }

    HttpsJobResult res{};
    res.kind = req.kind;
    res.epoch = req.epoch;
    res.wasInitialPoll = req.wasInitialPoll;
    if (req.kind == HttpsJobKind::Feed) {
      executeFeedHttpsJobInWorker(req, res);
    } else if (req.kind == HttpsJobKind::Market) {
      executeMarketHttpsJobInWorker(res);
    }
    hotspot::secureZero(req.url, sizeof(req.url));

    res.ready = true;
    if (xSemaphoreTake(g_httpsMutex, portMAX_DELAY) == pdTRUE) {
      g_httpsCompletedRes = res;
      g_httpsJobRunning = false;
      xSemaphoreGive(g_httpsMutex);
    }
  }
}

void initHttpsWorkerTask() {
  if (g_httpsWorkerTask != nullptr) {
    return;
  }
  if (g_httpsMutex == nullptr) {
    g_httpsMutex = xSemaphoreCreateMutex();
  }
  if (g_httpsWakeSem == nullptr) {
    g_httpsWakeSem = xSemaphoreCreateBinary();
  }
  if (g_httpsMutex == nullptr || g_httpsWakeSem == nullptr) {
    Serial.println("[https] Failed to create worker mutex/semaphore; async TLS disabled.");
    return;
  }
#if defined(CONFIG_FREERTOS_NUMBER_OF_CORES) && (CONFIG_FREERTOS_NUMBER_OF_CORES > 1)
  const BaseType_t created = xTaskCreatePinnedToCore(
      httpsWorkerTaskMain,
      "https_poll",
      kHttpsWorkerStackBytes,
      nullptr,
      tskIDLE_PRIORITY + 1,
      &g_httpsWorkerTask,
      0);
#else
  const BaseType_t created = xTaskCreate(
      httpsWorkerTaskMain,
      "https_poll",
      kHttpsWorkerStackBytes,
      nullptr,
      tskIDLE_PRIORITY + 1,
      &g_httpsWorkerTask);
#endif
  if (created != pdPASS) {
    g_httpsWorkerTask = nullptr;
    Serial.println("[https] Failed to spawn background TLS worker.");
  }
}

bool startAsyncFeedPoll(bool wasInitialPoll) {
  if (g_httpsWorkerTask == nullptr || WiFi.status() != WL_CONNECTED || g_feedUrl.length() == 0) {
    return false;
  }
  std::string fullUrl;
  std::string configuredHost;
  const httputil::FeedUrlValidationResult vRes = httputil::validateFeedUrlAndToken(
      std::string(g_feedUrl.c_str()),
      std::string(g_feedToken.c_str()),
      &fullUrl,
      &configuredHost);
  if (vRes != httputil::FeedUrlValidationResult::Ok) {
    const uint32_t feedNow = millis();
    g_firstFeedPollDone = true;
    g_lastFeedPollMs = feedNow;
    handleFeedWatchdogResult(false);
    if (vRes == httputil::FeedUrlValidationResult::RequestUrlTooLong) {
      Serial.println("[feed] Feed URL exceeds maximum buffer size.");
    } else if (vRes == httputil::FeedUrlValidationResult::HostTooLong) {
      Serial.println("[feed] Feed host exceeds maximum buffer size.");
    } else {
      Serial.println("[feed] Refusing invalid or non-HTTPS feed URL.");
    }
    return false;
  }
#ifdef FEED_ROOT_CA
  const char* feedCa = FEED_ROOT_CA;
#else
  const char* feedCa = nullptr;
#endif

  bool scheduled = false;
  if (g_httpsMutex != nullptr && xSemaphoreTake(g_httpsMutex, portMAX_DELAY) == pdTRUE) {
    if (!g_httpsJobRunning && !g_httpsCompletedRes.ready) {
      g_httpsAbortRequested.store(false, std::memory_order_relaxed);
      g_httpsPendingReq = HttpsJobRequest{};
      g_httpsPendingReq.kind = HttpsJobKind::Feed;
      g_httpsPendingReq.epoch = g_httpsConfigEpoch;
      g_httpsPendingReq.wasInitialPoll = wasInitialPoll;
      g_httpsPendingReq.rootCaOrNull = feedCa;
      std::memcpy(g_httpsPendingReq.url, fullUrl.c_str(), fullUrl.size() + 1U);
      if (!configuredHost.empty()) {
        std::memcpy(g_httpsPendingReq.configuredHost, configuredHost.c_str(),
                    configuredHost.size() + 1U);
      }
      g_httpsJobRunning = true;
      scheduled = true;
    }
    xSemaphoreGive(g_httpsMutex);
  }

  if (scheduled) {
    xSemaphoreGive(g_httpsWakeSem);
  }
  return scheduled;
}

bool startAsyncMarketPoll(bool wasInitialPoll) {
  if (g_httpsWorkerTask == nullptr || g_httpsMutex == nullptr || WiFi.status() != WL_CONNECTED) {
    return false;
  }
  bool scheduled = false;
  if (xSemaphoreTake(g_httpsMutex, portMAX_DELAY) == pdTRUE) {
    if (!g_httpsJobRunning && !g_httpsCompletedRes.ready) {
      g_httpsAbortRequested.store(false, std::memory_order_relaxed);
      g_httpsPendingReq = HttpsJobRequest{};
      g_httpsPendingReq.kind = HttpsJobKind::Market;
      g_httpsPendingReq.epoch = g_httpsConfigEpoch;
      g_httpsPendingReq.wasInitialPoll = wasInitialPoll;
      g_httpsJobRunning = true;
      scheduled = true;
    }
    xSemaphoreGive(g_httpsMutex);
  }

  if (scheduled) {
    xSemaphoreGive(g_httpsWakeSem);
  }
  return scheduled;
}

void reapCompletedHttpsJobs() {
  if (g_httpsMutex == nullptr) {
    return;
  }
  HttpsJobResult res{};
  bool hasResult = false;
  if (xSemaphoreTake(g_httpsMutex, portMAX_DELAY) == pdTRUE) {
    if (g_httpsCompletedRes.ready) {
      res = g_httpsCompletedRes;
      g_httpsCompletedRes = HttpsJobResult{};
      hasResult = true;
    }
    xSemaphoreGive(g_httpsMutex);
  }

  if (!hasResult) {
    return;
  }

  if (res.kind == HttpsJobKind::Feed) {
    if (res.epoch != g_httpsConfigEpoch) {
      return;
    }
    if (res.aborted) {
      if (res.wasInitialPoll) {
        g_firstFeedPollDone = false;
      }
      return;
    }
    g_lastFeedPollMs = millis();
    if (!res.transportAndJsonOk) {
      Serial.printf("[feed] HTTPS poll failed (status=%d)\n", res.httpStatus);
      handleFeedWatchdogResult(false);
      return;
    }
    if (!res.feedOk) {
      Serial.printf("[feed] Feed returned ok=false (%s)\n",
                    res.feedError[0] != '\0' ? res.feedError : "feed_error");
      handleFeedWatchdogResult(false);
      return;
    }
    handleFeedWatchdogResult(true);

    if (SleepScheduler::isClockValid(res.feedTs)) {
      const int64_t curTs = static_cast<int64_t>(std::time(nullptr));
      const bool allowStep = !g_clockSynced ||
                             (std::llabs(res.feedTs - curTs) > 15LL &&
                              std::llabs(res.feedTs - curTs) <= 86400LL);
      if (allowStep) {
        struct timeval tv{};
        tv.tv_sec = static_cast<time_t>(res.feedTs);
        tv.tv_usec = 0;
        settimeofday(&tv, nullptr);
        g_clockSynced = true;
        char hhmm[8];
        SleepScheduler::formatLocalHHMM(
            res.feedTs, bulbcfg::kSleepSchedule.tzOffsetMins, hhmm, sizeof(hhmm));
        Serial.printf("[clock] Synced from HTTPS feed (local=%s)\n", hhmm);
      }
    }

    if (res.hasMarket) {
      const int64_t clockNowSec = static_cast<int64_t>(std::time(nullptr));
      if (StripScheduler::shouldAcceptMarketUpdate(g_market, res.market, clockNowSec)) {
        g_market = res.market;
        g_marketPrice = res.marketPrice;
      }
    }

    const bool quietNow = SleepScheduler::isInQuietHours(
        static_cast<int64_t>(std::time(nullptr)), bulbcfg::kSleepSchedule);

    if (res.hasMeeting) {
      const String meetingId(res.meetingId);
      if (res.meetingAlert && meetingId.length() > 0 && meetingId != g_lastMeetingId) {
        g_lastMeetingId = meetingId;
        Serial.printf("[feed] New calendar alert id=%s\n", meetingId.c_str());
        if (bulbcfg::kCalendar.enabled && !quietNow) {
          enqueueAlert(AlertKind::Calendar, false);
        } else {
          Serial.println("[feed] Suppressed calendar alert (disabled or quiet hours).");
        }
      }
    }

    if (res.hasGmail) {
      const String latestId(res.gmailLatestId);
      if (!g_gmailSeeded) {
        g_lastGmailId = latestId;
        g_gmailSeeded = true;
        Serial.printf("[feed] Seeded initial Gmail state (has_unread=%s)\n",
                      latestId.length() > 0 ? "YES" : "NO");
      } else if (latestId.length() > 0 && latestId != g_lastGmailId) {
        g_lastGmailId = latestId;
        Serial.println("[feed] New unread Gmail detected.");
        if (bulbcfg::kGmail.enabled && !quietNow) {
          enqueueAlert(AlertKind::Gmail, false);
        } else {
          Serial.println("[feed] Suppressed gmail alert (disabled or quiet hours).");
        }
      }
    }
    return;
  }

  if (res.kind == HttpsJobKind::Market) {
    if (res.epoch != g_httpsConfigEpoch) {
      if (res.wasInitialPoll) {
        g_firstMarketPollDone = false;
      }
      return;
    }
    if (res.aborted) {
      if (res.wasInitialPoll) {
        g_firstMarketPollDone = false;
      }
      return;
    }
    g_lastMarketPollOk = res.transportAndJsonOk;
    g_lastMarketPollMs = millis();
    if (!res.transportAndJsonOk) {
      if (g_marketFailStreak < 255U) {
        ++g_marketFailStreak;
      }
      if (res.httpStatus != 0 && res.httpStatus != HTTP_CODE_OK) {
        Serial.printf("[market] HTTP status=%d\n", res.httpStatus);
      }
      return;
    }
    g_marketFailStreak = 0;
    if (!g_clockSynced && res.hasDateHdrTs) {
      struct timeval tv{};
      tv.tv_sec = static_cast<time_t>(res.dateHdrTs);
      tv.tv_usec = 0;
      settimeofday(&tv, nullptr);
      g_clockSynced = true;
      char hhmm[8];
      SleepScheduler::formatLocalHHMM(
          res.dateHdrTs, bulbcfg::kSleepSchedule.tzOffsetMins, hhmm, sizeof(hhmm));
      Serial.printf("[clock] Synced from Yahoo Date header (local=%s)\n", hhmm);
    }
    if (res.hasMarket) {
      const int64_t clockNowSec = static_cast<int64_t>(std::time(nullptr));
      if (StripScheduler::shouldAcceptMarketUpdate(g_market, res.market, clockNowSec)) {
        g_market = res.market;
        g_marketPrice = res.marketPrice;
        Serial.printf("[market] Synced ^BSESN price=%.2f chg=%.4f%% ts=%lld\n",
                      g_marketPrice,
                      g_market.changePct,
                      static_cast<long long>(g_market.marketTs));
      }
    }
  }
}

bool pollMarketCliInteractive() {
  if (WiFi.status() != WL_CONNECTED || g_httpsWorkerTask == nullptr) {
    return false;
  }
  const uint32_t waitIdleDeadline = millis() + 15000UL;
  while (isHttpsWorkerBusy() && static_cast<int32_t>(millis() - waitIdleDeadline) < 0) {
    serviceHttpAndWatchdogTick();
    reapCompletedHttpsJobs();
    delay(5);
  }
  reapCompletedHttpsJobs();
  g_lastMarketPollOk = false;
  if (!startAsyncMarketPoll(false)) {
    return false;
  }
  const uint32_t waitDoneDeadline = millis() + 16000UL;
  while (isHttpsWorkerBusy() && static_cast<int32_t>(millis() - waitDoneDeadline) < 0) {
    serviceHttpAndWatchdogTick();
    delay(5);
  }
  if (isHttpsWorkerBusy()) {
    g_httpsAbortRequested.store(true, std::memory_order_relaxed);
    return false;
  }
  reapCompletedHttpsJobs();
  return g_lastMarketPollOk;
}

bool tokenizeCliArgs(const String& line, std::vector<String>& outTokens) {
  outTokens.clear();
  const size_t n = line.length();
  size_t i = 0;
  while (i < n) {
    while (i < n && std::isspace(static_cast<unsigned char>(line[i]))) {
      ++i;
    }
    if (i >= n) {
      break;
    }
    const size_t start = i;
    while (i < n && !std::isspace(static_cast<unsigned char>(line[i]))) {
      ++i;
    }
    outTokens.push_back(line.substring(start, i));
  }
  return !outTokens.empty();
}

void printHelp() {
  Serial.println(
      "Commands:\n"
      "  help                                 Show commands\n"
      "  status                               Show Wi-Fi/bulb/strip/portal status (never prints secrets)\n"
      "  time                                 Show synced local clock & sleep schedule state\n"
      "  health                               Show bulb longevity auto-OFF schedules & ON timer\n"
      "  portal                               Show M274 rotary encoder, OLED & preview LED diagnostics\n"
      "  oled [wake|sleep|test|flip|reinit]   Wake, sleep, test, flip 180°, or re-probe 0.96\" OLED\n"
      "  probe                                Discover/probe bulb protocol (3.5/3.4/3.3) and DPs\n"
      "  power <on|off>                       Turn bulb soft-ON or soft-OFF\n"
      "  test <calendar|gmail|discord|sleep|police> Play alert/siren pattern and restore bulb\n"
      "  strip status|on|off|auto|scan|market Inspect/control Magic Home strip & SENSEX\n"
      "  strip party [on|off|toggle] | toggle Async Strip Party <-> Off (slot-aware override)\n"
      "  strip rgb <r> <g> <b>                Set static RGB (0..255) on strip (5m manual hold)\n"
      "  strip test <night|red|green|party>   Test configured night/market/party mode (5m hold)\n"
      "  strip wiring <rgb|grb|brg>           Set strip controller LED channel wiring order\n"
      "  strip setip <ipv4>                   Save Magic Home strip IPv4 to NVS\n"
      "  setwifi <ssid> [pass]                Save Wi-Fi credentials to NVS and connect\n"
      "  setbulb <ip> <id> <key> [ver]        Save bulb IP/ID/16-char key/[0|33|34|35] to NVS\n"
      "  setfeed <url> [token]                Save Apps Script feed URL and token to NVS\n"
      "  setwebhook <token>                   Save local HTTP X-Auth-Token to NVS\n"
      "  unlock <master_pass>                 Unlock serial CLI (auto-relocks after 5m idle)\n"
      "  lock                                 Immediately lock serial CLI\n"
      "  setmaster <pass>                     Set/rotate serial master password (8..64 chars)\n"
      "  clearmaster                          Remove serial master password\n"
      "  clear                                Erase NVS settings and reboot\n"
      "  reboot                               Restart ESP32");
}

bool saveMasterAuthStateToNvs(const hotspot::SerialAuth& auth) {
  if (!auth.isConfigured()) {
    return !g_prefs.isKey("adm_auth") || g_prefs.remove("adm_auth");
  }
  char packed[hotspot::kPackedAuthLen + 1U];
  if (!auth.formatPacked(packed)) {
    return false;
  }
  const bool ok = g_prefs.putString("adm_auth", packed) == hotspot::kPackedAuthLen;
  hotspot::secureZero(packed, sizeof(packed));
  return ok;
}

void loadMasterAuthFromNvs() {
  const String packed = g_prefs.getString("adm_auth", "");
  if (g_serialAuth.loadFromPacked(packed.c_str())) {
    Serial.println("[auth] Master password active (CLI LOCKED). Run 'unlock <master_pass>'.");
    return;
  }
  if (hotspot::isValidMasterPassword(MASTER_PASS)) {
    uint8_t randSalt[hotspot::kSaltBytes];
    esp_fill_random(randSalt, sizeof(randSalt));
    hotspot::SerialAuth nextAuth;
    const bool ok = nextAuth.setPassword(randSalt, MASTER_PASS, millis());
    hotspot::secureZero(randSalt, sizeof(randSalt));
    if (ok) {
      nextAuth.lock();
      if (saveMasterAuthStateToNvs(nextAuth)) {
        g_serialAuth = nextAuth;
        nextAuth.clear();
        Serial.println("[auth] Seeded master password from build config (CLI LOCKED).");
        return;
      }
      nextAuth.clear();
    }
  }
  Serial.println("[auth] Master password not set; run 'setmaster <pass>' (8..64 chars) to lock CLI.");
}

void printTimeStatus() {
  const int64_t nowSec = static_cast<int64_t>(std::time(nullptr));
  char hhmm[8];
  const bool validClock = SleepScheduler::formatLocalHHMM(
      nowSec, bulbcfg::kSleepSchedule.tzOffsetMins, hhmm, sizeof(hhmm));
  const bool synced = g_clockSynced || validClock;
  const bool quiet = SleepScheduler::isInQuietHours(nowSec, bulbcfg::kSleepSchedule);
  const bool firedToday =
      g_sleepScheduler.hasFiredForCurrentDay(nowSec, bulbcfg::kSleepSchedule);
  const unsigned remHh = static_cast<unsigned>(bulbcfg::kSleepSchedule.reminderMinOfDay / 60U);
  const unsigned remMm = static_cast<unsigned>(bulbcfg::kSleepSchedule.reminderMinOfDay % 60U);
  const unsigned qStartHh =
      static_cast<unsigned>(bulbcfg::kSleepSchedule.quietStartMinOfDay / 60U);
  const unsigned qStartMm =
      static_cast<unsigned>(bulbcfg::kSleepSchedule.quietStartMinOfDay % 60U);
  const unsigned qEndHh = static_cast<unsigned>(bulbcfg::kSleepSchedule.quietEndMinOfDay / 60U);
  const unsigned qEndMm = static_cast<unsigned>(bulbcfg::kSleepSchedule.quietEndMinOfDay % 60U);

  Serial.printf(
      "[time] epoch=%lld local=%s tz_mins=%d synced=%s quiet=%s "
      "sleep_enabled=%s reminder=%02u:%02u quiet_win=%02u:%02u-%02u:%02u action=%s fired_today=%s\n",
      static_cast<long long>(nowSec),
      hhmm,
      static_cast<int>(bulbcfg::kSleepSchedule.tzOffsetMins),
      synced ? "YES" : "NO",
      quiet ? "YES" : "NO",
      bulbcfg::kSleepSchedule.enabled ? "YES" : "NO",
      remHh,
      remMm,
      qStartHh,
      qStartMm,
      qEndHh,
      qEndMm,
      sleepActionToString(bulbcfg::kSleepSchedule.postAction),
      firedToday ? "YES" : "NO");
}

void printHealthStatus() {
  const int64_t nowSec = static_cast<int64_t>(std::time(nullptr));
  const unsigned nHh = static_cast<unsigned>(bulbcfg::kBulbHealth.nightOffMinOfDay / 60U);
  const unsigned nMm = static_cast<unsigned>(bulbcfg::kBulbHealth.nightOffMinOfDay % 60U);
  const unsigned mHh = static_cast<unsigned>(bulbcfg::kBulbHealth.morningOffMinOfDay / 60U);
  const unsigned mMm = static_cast<unsigned>(bulbcfg::kBulbHealth.morningOffMinOfDay % 60U);
  const bool nFired = g_bulbHealth.hasNightOffFiredToday(
      nowSec, bulbcfg::kSleepSchedule.tzOffsetMins, bulbcfg::kBulbHealth);
  const bool mFired = g_bulbHealth.hasMorningOffFiredToday(
      nowSec, bulbcfg::kSleepSchedule.tzOffsetMins, bulbcfg::kBulbHealth);

  Serial.printf(
      "[health] enabled=%s night_off=%02u:%02u(%s,fired=%s) "
      "morning_off=%02u:%02u(%s,fired=%s) max_on=%um poll=%us "
      "default_max_br=%u%% handled=%s tracking_on=%s on_mins=%lu\n",
      bulbcfg::kBulbHealth.enabled ? "YES" : "NO",
      nHh,
      nMm,
      bulbcfg::kBulbHealth.nightOffEnabled ? "ON" : "OFF",
      nFired ? "YES" : "NO",
      mHh,
      mMm,
      bulbcfg::kBulbHealth.morningOffEnabled ? "ON" : "OFF",
      mFired ? "YES" : "NO",
      static_cast<unsigned>(bulbcfg::kBulbHealth.maxContinuousOnMins),
      static_cast<unsigned>(bulbcfg::kBulbHealth.pollIntervalSecs),
      static_cast<unsigned>(bulbcfg::kBulbHealth.defaultMaxBrightnessPct),
      g_bulbHealth.isSessionBrightnessHandled() ? "YES" : "NO",
      g_bulbHealth.isTrackingOn() ? "YES" : "NO",
      static_cast<unsigned long>(g_bulbHealth.continuousOnMins()));
}

void printStatus() {
  const bool wifiOk = (WiFi.status() == WL_CONNECTED);
  Serial.printf(
      "[status] wifi_ssid='%s' wifi_ok=%s ip=%s rssi=%d | "
      "bulb_ip=%s bulb_id=%s key=%s ver_cfg=%d ver_active=%s type=%s conn=%s known=%s on=%s | "
      "strip_ip=%s strip=%s(%s) ovr=%s mkt=%s(%.2f%%) | "
      "feed=%s feed_tok=%s webhook_tok=%s | portal=%s hue=%d br=%d white=%s | "
      "reset=%s wdt=%s feed_fails=%u on_mins=%lu heap=%lu max_alloc=%lu\n",
      g_wifiSsid.c_str(),
      wifiOk ? "YES" : "NO",
      wifiOk ? WiFi.localIP().toString().c_str() : "0.0.0.0",
      wifiOk ? WiFi.RSSI() : 0,
      g_bulbIp.c_str(),
      g_bulbId.length() > 0 ? g_bulbId.c_str() : "MISSING",
      g_bulbKey.length() == 16 ? "SET" : (g_bulbKey.length() == 0 ? "MISSING" : "BAD_LEN"),
      g_bulbVerInt,
      tuya::versionToString(g_bulb.activeVersion()),
      TuyaBulbClient::bulbTypeToString(g_bulb.bulbType()),
      g_bulb.isConnected() ? "YES" : "NO",
      g_bulbStateKnown ? "YES" : "NO",
      g_bulbIsOn ? "YES" : "NO",
      g_stripIp.c_str(),
      bulbcfg::kLedStrip.enabled
          ? ((g_stripAppliedValid && g_stripLastApplied.powerOn)
                 ? StripScheduler::modeToString(g_stripLastApplied.mode)
                 : "off")
          : "DISABLED",
      (g_stripAppliedValid && g_stripLastApplied.powerOn) ? "ON" : "OFF",
      g_stripOverride.isActive() ? "YES" : "NO",
      g_market.valid ? "OK" : "NONE",
      g_market.changePct,
      g_feedUrl.length() > 0 ? "SET" : "MISSING",
      g_feedToken.length() > 0 ? "SET" : "MISSING",
      g_webhookToken.length() > 0 ? "SET" : "MISSING",
      PortalStateMachine::modeToString(g_portal.mode()),
      g_portal.hueDeg(),
      g_portal.brightnessPct(),
      g_portal.isWarmWhite() ? "YES" : "NO",
      resetReasonToString(g_resetReason),
      g_wdtEnabled ? "ON" : "OFF",
      static_cast<unsigned>(g_watchdog.consecutiveFeedFails()),
      static_cast<unsigned long>(g_bulbHealth.continuousOnMins()),
      static_cast<unsigned long>(ESP.getFreeHeap()),
      static_cast<unsigned long>(ESP.getMaxAllocHeap()));
}

bool parseStrictU8Arg(const String& raw, uint8_t& outVal) {
  if (raw.length() == 0 || raw.length() > 3) {
    return false;
  }
  uint16_t acc = 0;
  for (size_t i = 0; i < raw.length(); ++i) {
    const unsigned char c = static_cast<unsigned char>(raw[i]);
    if (!std::isdigit(c)) {
      return false;
    }
    acc = static_cast<uint16_t>(acc * 10U + (c - '0'));
    if (acc > 255U) {
      return false;
    }
  }
  outVal = static_cast<uint8_t>(acc);
  return true;
}

constexpr uint32_t kStripCliPreemptLockWaitMs = 2500UL;
constexpr uint32_t kStripCliStatusLockWaitMs = 7500UL;  // Covers full 0x62 GRB wiring heal settle

struct StripCliIoLock {
  bool acquired = false;
  explicit StripCliIoLock(bool preemptWorker, uint32_t timeoutMs = kStripCliPreemptLockWaitMs) {
    g_stripCliBusy = true;
    if (preemptWorker) {
      // Cancel pending gesture/party queue at most ONCE on lock entry; never re-cancel after
      // pumping serviceHttpServer() inside the wait loop (preserves any newer 202-accepted webhook).
      g_stripGestureLoop.cancel();
      preemptActiveStripWorkerIfRunning();
    }
    if (g_stripIoMutex == nullptr) {
      g_strip.setGesturePriority(true);
      acquired = true;
      return;
    }
    const uint32_t startMs = millis();
    while (static_cast<uint32_t>(millis() - startMs) < timeoutMs) {
      reapCompletedStripJobs();
      if (!isStripWorkerBusy() && xSemaphoreTake(g_stripIoMutex, pdMS_TO_TICKS(5)) == pdTRUE) {
        reapCompletedStripJobs();
        g_strip.setGesturePriority(true);
        acquired = true;
        return;
      }
      serviceHttpAndWatchdogTick();
      delay(2);
    }
    g_stripCliBusy = false;
  }
  ~StripCliIoLock() {
    if (acquired) {
      g_strip.setGesturePriority(false);
      if (g_stripIoMutex != nullptr) {
        xSemaphoreGive(g_stripIoMutex);
      }
      g_stripCliBusy = false;
    }
  }
};

void handleStripCli(const std::vector<String>& args) {
  if (args.size() < 2) {
    Serial.println(
        "[err] Usage: strip status|on|off|party [on|off|toggle]|toggle|auto|scan|market|wiring <rgb|grb|brg>|rgb <r> <g> <b>|test <night|red|green|party>|setip <ipv4>");
    return;
  }
  const String& sub = args[1];
  if (sub == "auto") {
    const uint32_t nowMs = millis();
    g_stripGestureLoop.cancel();
    preemptActiveStripWorkerIfRunning();
    clearStripManualOverride();
    invalidateStripScheduleState();
    clearBedsideStripToast(nowMs);
    if (isPortalOledAwake()) {
      refreshPortalOled(nowMs, false, false);
    }
    Serial.println("[strip] Cleared manual override; returning to automatic schedule.");
    return;
  }
  if (g_stripCliBusy) {
    Serial.println("[err] Strip busy; try again shortly.");
    return;
  }

  if (sub == "toggle" || sub == "party") {
    bool isToggle = (sub == "toggle");
    bool wantParty = true;
    if (sub == "toggle") {
      if (args.size() != 2) {
        Serial.println("[err] Usage: strip toggle");
        return;
      }
    } else {
      if (args.size() > 3) {
        Serial.println("[err] Usage: strip party [on|off|toggle]");
        return;
      }
      if (args.size() == 3) {
        String pArg = args[2];
        pArg.toLowerCase();
        if (pArg == "on") {
          wantParty = true;
        } else if (pArg == "off") {
          wantParty = false;
        } else if (pArg == "toggle") {
          isToggle = true;
        } else {
          Serial.println("[err] Usage: strip party [on|off|toggle]");
          return;
        }
      }
    }
    reapCompletedStripJobs();
    const bool needPartyColors = isToggle || wantParty;
    if (!bulbcfg::kLedStrip.enabled || !g_stripConfigured ||
        (needPartyColors && bulbcfg::kLedStrip.partyColorCount < 2U) ||
        g_stripWorkerTask == nullptr) {
      Serial.println("[err] Strip party mode not configured.");
      return;
    }
    const uint32_t nowMs = millis();
    bool optimisticPartyOn = wantParty;
    bool preempt = false;
    if (isToggle) {
      const bool effectiveStripAppliedValid = g_stripAppliedValid && !isStripAutoJobInFlight();
      const bool currentlyParty =
          effectiveStripAppliedValid && g_stripLastApplied.powerOn &&
          (g_stripLastApplied.mode == StripMode::Party);
      (void)g_stripGestureLoop.enqueueGestureToggle(
          effectiveStripAppliedValid, currentlyParty, 0U, nowMs, optimisticPartyOn, preempt);
    } else {
      (void)g_stripGestureLoop.enqueueExplicitParty(wantParty, 0U, nowMs, preempt);
    }
    preemptActiveStripWorkerForGesture(preempt);
    serviceStripSubsystemTick();
    Serial.printf("[strip] Queued async %s -> %s\n",
                  isToggle ? "toggle" : "party",
                  optimisticPartyOn ? "PARTY ON" : "STRIP OFF");
    return;
  }

  if (sub == "market") {
    const bool ok = pollMarketCliInteractive();
    g_firstMarketPollDone = true;
    g_lastMarketPollMs = millis();
    g_lastMarketPollOk = ok;
    Serial.printf("[strip] Market refresh ok=%s price=%.2f chg=%.4f%% ts=%lld\n",
                  ok ? "YES" : "NO",
                  g_marketPrice,
                  g_market.changePct,
                  static_cast<long long>(g_market.marketTs));
    return;
  }

  const bool preemptForCli = (sub != "status");
  StripCliIoLock ioLock(
      preemptForCli, preemptForCli ? kStripCliPreemptLockWaitMs : kStripCliStatusLockWaitMs);
  if (!ioLock.acquired) {
    Serial.println("[err] Strip worker busy; try again shortly.");
    return;
  }
  reapCompletedStripJobs();

  if (sub == "setip") {
    if (args.size() != 3) {
      Serial.println("[err] Usage: strip setip <ipv4>");
      return;
    }
    IPAddress parsedIp;
    if (!parsedIp.fromString(args[2])) {
      Serial.println("[err] Invalid IPv4 address.");
      return;
    }
    const String canonicalIp = parsedIp.toString();
    if (!writeNvsString("strip_ip", canonicalIp)) {
      Serial.println("[err] Failed to save strip_ip to NVS.");
      return;
    }
    ++g_stripConfigEpoch;
    g_stripIp = canonicalIp;
    g_strip.configure(g_stripIp, effectiveStripMac(), static_cast<uint8_t>(bulbcfg::kLedStrip.wiring));
    g_stripConfigured = g_strip.isConfigured();
    invalidateStripScheduleState();
    Serial.printf("[nvs] Saved strip IP=%s (mac=%s)\n",
                  g_strip.ip().c_str(),
                  g_strip.mac().c_str());
    return;
  }

  if (sub == "scan") {
    const bool found = g_strip.discoverIpByMac(serviceWatchdogTick, true);
    persistDiscoveredStripIpIfChanged();
    Serial.printf("[strip] Scan mac=%s found=%s ip=%s\n",
                  g_strip.mac().c_str(),
                  found ? "YES" : "NO",
                  g_strip.ip().c_str());
    return;
  }

  if (sub == "wiring") {
    if (args.size() != 3) {
      Serial.println("[err] Usage: strip wiring <rgb|grb|brg>");
      return;
    }
    String w = args[2];
    w.toUpperCase();
    uint8_t wNum = 0;
    if (w == "RGB") {
      wNum = 1;
    } else if (w == "GRB") {
      wNum = 2;
    } else if (w == "BRG") {
      wNum = 3;
    } else {
      Serial.println("[err] Usage: strip wiring <rgb|grb|brg>");
      return;
    }
    const bool ok = g_strip.setWiring(wNum, serviceWatchdogTick);
    persistDiscoveredStripIpIfChanged();
    if (ok) {
      const uint32_t doneNow = millis();
      invalidateStripScheduleState();
      clearBedsideStripToast(doneNow);
      if (isPortalOledAwake()) {
        refreshPortalOled(doneNow, false, false);
      }
    }
    Serial.printf("[strip] Wiring -> %s ok=%s\n", magichome::wiringToString(wNum), ok ? "YES" : "NO");
    return;
  }

  if (sub == "status") {
    const int64_t nowSec = static_cast<int64_t>(std::time(nullptr));
    const StripTarget desired = StripScheduler::evaluate(
        nowSec,
        bulbcfg::kSleepSchedule.tzOffsetMins,
        g_bulbStateKnown,
        g_bulbIsOn,
        g_market,
        bulbcfg::kLedStrip);
    magichome::StripStatus hw;
    const bool hwOk = g_strip.queryStatus(hw, serviceWatchdogTick);
    persistDiscoveredStripIpIfChanged();
    const uint32_t ovrRemS = remainingStripManualOverrideSec(millis());
    Serial.printf(
        "[strip] enabled=%s ip=%s mac=%s desired=%s(%u,%u,%u) applied=%s ovr=%s(%lus) | "
        "bulb_known=%s bulb_on=%s | market ok=%s price=%.2f chg=%.4f ts=%lld | "
        "hw_ok=%s hw_power=%s hw_mode=0x%02X hw_speed=%u hw_wiring=%s hw_rgb=(%u,%u,%u)\n",
        bulbcfg::kLedStrip.enabled ? "YES" : "NO",
        g_strip.ip().c_str(),
        g_strip.mac().c_str(),
        StripScheduler::modeToString(desired.mode),
        desired.rgb.r,
        desired.rgb.g,
        desired.rgb.b,
        g_stripAppliedValid ? StripScheduler::modeToString(g_stripLastApplied.mode) : "NONE",
        g_stripOverride.isActive() ? "YES" : "NO",
        static_cast<unsigned long>(ovrRemS),
        g_bulbStateKnown ? "YES" : "NO",
        g_bulbIsOn ? "YES" : "NO",
        g_market.valid ? "YES" : "NO",
        g_marketPrice,
        g_market.changePct,
        static_cast<long long>(g_market.marketTs),
        hwOk ? "YES" : "NO",
        hwOk ? (hw.powerOn ? "ON" : "OFF") : "?",
        hwOk ? hw.mode : 0U,
        hwOk ? hw.speed : 0U,
        hwOk ? magichome::wiringToString(hw.wiringNum) : "?",
        hw.r,
        hw.g,
        hw.b);
    return;
  }

  if (sub == "on") {
    const bool ok = g_strip.turnOn(serviceWatchdogTick);
    persistDiscoveredStripIpIfChanged();
    if (ok) {
      const uint32_t doneNow = millis();
      invalidateStripScheduleState();
      g_stripAppliedValid = true;
      g_stripLastApplied = StripTarget{StripMode::NightSleep, true, bulbcfg::kLedStrip.nightRgb};
      armStripManualOverride(doneNow, kStripManualOverrideMs);
      clearBedsideStripToast(doneNow);
      if (isPortalOledAwake()) {
        refreshPortalOled(doneNow, false, false);
      }
    }
    Serial.printf("[strip] Manual ON (300s hold) ok=%s\n", ok ? "YES" : "NO");
    return;
  }

  if (sub == "off") {
    const StripTarget target{StripMode::Off, false, {0, 0, 0}};
    const bool ok = g_strip.turnOff(serviceWatchdogTick);
    persistDiscoveredStripIpIfChanged();
    if (ok) {
      const uint32_t doneNow = millis();
      invalidateStripScheduleState();
      g_stripAppliedValid = true;
      g_stripLastApplied = target;
      armStripManualOverride(doneNow, kStripManualOverrideMs);
      clearBedsideStripToast(doneNow);
      if (isPortalOledAwake()) {
        refreshPortalOled(doneNow, false, false);
      }
    }
    Serial.printf("[strip] Manual OFF (300s hold) ok=%s\n", ok ? "YES" : "NO");
    return;
  }

  if (sub == "rgb") {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
    if (args.size() != 5 || !parseStrictU8Arg(args[2], r) || !parseStrictU8Arg(args[3], g) ||
        !parseStrictU8Arg(args[4], b)) {
      Serial.println("[err] Usage: strip rgb <r 0..255> <g 0..255> <b 0..255>");
      return;
    }
    const bool ok = g_strip.setRgb(r, g, b, true, serviceWatchdogTick);
    logStripWiringNoticeOnLoopTask(g_strip.consumeWiringHealNotice());
    persistDiscoveredStripIpIfChanged();
    if (ok) {
      const uint32_t doneNow = millis();
      invalidateStripScheduleState();
      g_stripAppliedValid = true;
      g_stripLastApplied = StripTarget{StripMode::NightSleep, true, {r, g, b}};
      armStripManualOverride(doneNow, kStripManualOverrideMs);
      clearBedsideStripToast(doneNow);
      if (isPortalOledAwake()) {
        refreshPortalOled(doneNow, false, false);
      }
    }
    Serial.printf("[strip] Manual RGB=(%u,%u,%u) (300s hold) ok=%s\n",
                  r, g, b, ok ? "YES" : "NO");
    return;
  }

  if (sub == "test") {
    if (args.size() != 3) {
      Serial.println("[err] Usage: strip test <night|red|green|party>");
      return;
    }
    if (args[2] == "party") {
      const uint8_t trans = static_cast<uint8_t>(bulbcfg::kLedStrip.partyTransition);
      const uint8_t spd = bulbcfg::kLedStrip.partySpeedDelay;
      const bool ok = applyConfiguredPartyPattern(serviceWatchdogTick, spd, trans);
      logStripWiringNoticeOnLoopTask(g_strip.consumeWiringHealNotice());
      persistDiscoveredStripIpIfChanged();
      if (ok) {
        const uint32_t doneNow = millis();
        invalidateStripScheduleState();
        g_stripAppliedValid = true;
        g_stripLastApplied = StripTarget{StripMode::Party, true, bulbcfg::kLedStrip.partyColors[0],
                                         true, trans, spd};
        armStripManualOverride(doneNow, kStripManualOverrideMs);
        clearBedsideStripToast(doneNow);
        if (isPortalOledAwake()) {
          refreshPortalOled(doneNow, false, false);
        }
      }
      Serial.printf("[strip] Test 'party' (0x%02X, delay=%u, 300s hold) ok=%s\n",
                    trans, spd, ok ? "YES" : "NO");
      return;
    }
    bulbcfg::RgbColor rgb{0, 0, 0};
    StripMode testMode = StripMode::NightSleep;
    if (args[2] == "night") {
      rgb = bulbcfg::kLedStrip.nightRgb;
      testMode = StripMode::NightSleep;
    } else if (args[2] == "red") {
      rgb = bulbcfg::kLedStrip.marketRedRgb;
      testMode = StripMode::MarketMorning;
    } else if (args[2] == "green") {
      rgb = bulbcfg::kLedStrip.marketGreenRgb;
      testMode = StripMode::MarketMorning;
    } else {
      Serial.println("[err] Usage: strip test <night|red|green|party>");
      return;
    }
    const bool ok = g_strip.setRgb(rgb.r, rgb.g, rgb.b, true, serviceWatchdogTick);
    logStripWiringNoticeOnLoopTask(g_strip.consumeWiringHealNotice());
    persistDiscoveredStripIpIfChanged();
    if (ok) {
      const uint32_t doneNow = millis();
      invalidateStripScheduleState();
      g_stripAppliedValid = true;
      g_stripLastApplied = StripTarget{testMode, true, rgb};
      armStripManualOverride(doneNow, kStripManualOverrideMs);
      clearBedsideStripToast(doneNow);
      if (isPortalOledAwake()) {
        refreshPortalOled(doneNow, false, false);
      }
    }
    Serial.printf("[strip] Test '%s' RGB=(%u,%u,%u) (300s hold) ok=%s\n",
                  args[2].c_str(), rgb.r, rgb.g, rgb.b, ok ? "YES" : "NO");
    return;
  }

  Serial.println(
      "[err] Usage: strip status|on|off|party [on|off|toggle]|toggle|auto|scan|market|wiring <rgb|grb|brg>|rgb <r> <g> <b>|test <night|red|green|party>|setip <ipv4>");
}

void handleCliLine(const String& rawLine) {
  String line = rawLine;
  line.trim();
  if (line.length() == 0) {
    return;
  }

  const uint32_t now = millis();
  if (line == "unlock" || line.startsWith("unlock ")) {
    String pass = line.length() > 6 ? line.substring(6) : String("");
    pass.trim();
    const hotspot::UnlockResult res = g_serialAuth.tryUnlock(pass.c_str(), now);
    if (res == hotspot::UnlockResult::Ok) {
      Serial.println("[auth] CLI unlocked (auto-relocks after 5m idle).");
    } else if (res == hotspot::UnlockResult::NotConfigured) {
      Serial.println("[auth] Master password not configured; CLI already unlocked.");
    } else if (res == hotspot::UnlockResult::LockedOut) {
      const uint32_t remSec = (g_serialAuth.lockoutRemainingMs(now) + 999UL) / 1000UL;
      Serial.printf("[auth] Too many failed attempts; retry in %lus.\n",
                    static_cast<unsigned long>(remSec));
    } else {
      const uint32_t remSec = (g_serialAuth.lockoutRemainingMs(now) + 999UL) / 1000UL;
      if (remSec > 0UL) {
        Serial.printf("[auth] Invalid master password (locked out %lus).\n",
                      static_cast<unsigned long>(remSec));
      } else {
        Serial.println("[auth] Invalid master password.");
      }
    }
    return;
  }

  if (!g_serialAuth.isUnlocked(now)) {
    if (line == "help") {
      Serial.println("[auth] CLI is LOCKED. Commands: help, unlock <master_pass>");
    } else {
      Serial.println("[auth] Locked. Run 'unlock <master_pass>' first.");
    }
    return;
  }
  g_serialAuth.touchActivity(now);

  if (line == "lock") {
    if (!g_serialAuth.isConfigured()) {
      Serial.println("[auth] Master password not set; run 'setmaster <pass>' first.");
      return;
    }
    g_serialAuth.lock();
    Serial.println("[auth] CLI locked.");
    return;
  }
  if (line == "setmaster" || line.startsWith("setmaster ")) {
    String pass = line.length() > 9 ? line.substring(9) : String("");
    pass.trim();
    if (!hotspot::isValidMasterPassword(pass.c_str())) {
      Serial.println("[err] Usage: setmaster <pass> (8..64 printable non-space ASCII chars)");
      return;
    }
    uint8_t randSalt[hotspot::kSaltBytes];
    esp_fill_random(randSalt, sizeof(randSalt));
    hotspot::SerialAuth nextAuth;
    const bool ok = nextAuth.setPassword(randSalt, pass.c_str(), now);
    hotspot::secureZero(randSalt, sizeof(randSalt));
    if (!ok || !saveMasterAuthStateToNvs(nextAuth)) {
      nextAuth.clear();
      Serial.println("[err] Failed to save master password to NVS.");
      return;
    }
    g_serialAuth = nextAuth;
    nextAuth.clear();
    Serial.println("[auth] Master password saved to NVS (salted SHA-256). Run 'lock' to test.");
    return;
  }
  if (line == "clearmaster") {
    hotspot::SerialAuth clearedAuth;
    if (!saveMasterAuthStateToNvs(clearedAuth)) {
      Serial.println("[err] Failed to clear master password from NVS.");
      return;
    }
    g_serialAuth.clear();
    Serial.println("[auth] Master password cleared; CLI unlocked.");
    return;
  }

  std::vector<String> args;
  if (!tokenizeCliArgs(line, args)) {
    return;
  }

  const String& cmd = args[0];
  if (cmd == "help") {
    printHelp();
  } else if (cmd == "status") {
    printStatus();
  } else if (cmd == "time") {
    printTimeStatus();
  } else if (cmd == "health") {
    printHealthStatus();
  } else if (cmd == "portal") {
    printPortalDiag();
  } else if (cmd == "oled") {
    if (args.size() > 2) {
      Serial.println("[err] Usage: oled [wake|sleep|test|flip|reinit]");
      return;
    }
    if (args.size() == 2 && args[1] == "reinit") {
      const bool ok = reinitPortalOled(millis());
      Serial.printf("[oled] Re-init (SDA=11, SCL=9) ok=%s\n", ok ? "YES" : "NO");
    } else if (args.size() == 2 && args[1] == "flip") {
      const bool ok = togglePortalOledFlip(millis());
      Serial.printf("[oled] 180-deg flip saved (flipped=%s) ok=%s\n",
                    isPortalOledFlipped() ? "YES" : "NO",
                    ok ? "YES" : "NO");
    } else if (args.size() == 1 || args[1] == "wake") {
      if (!isPortalOledAvailable()) {
        Serial.println("[oled] Not detected on I2C (SDA=11, SCL=9). Check 3V3 & Pin 1=GND, then 'oled reinit'.");
      } else {
#if ENABLE_PORTAL_HW && defined(CONFIG_IDF_TARGET_ESP32S3)
        g_oledPowerRetryGate.reset();
#endif
        refreshPortalOled(millis(), true, true);
        Serial.println("[oled] Woke & refreshed OLED.");
      }
    } else if (args[1] == "sleep") {
      if (!isPortalOledAvailable()) {
        Serial.println("[oled] Not detected on I2C (SDA=11, SCL=9).");
      } else {
#if ENABLE_PORTAL_HW && defined(CONFIG_IDF_TARGET_ESP32S3)
        g_oledPowerRetryGate.reset();
#endif
        sleepPortalOled();
        Serial.println("[oled] Put OLED to sleep (0xAE).");
      }
    } else if (args[1] == "test") {
      if (!isPortalOledAvailable()) {
        Serial.println("[oled] Not detected on I2C (SDA=11, SCL=9).");
      } else {
        showBedsideWaveToast(true, millis());
        Serial.println("[oled] Rendered test banner on OLED.");
      }
    } else {
      Serial.println("[err] Usage: oled [wake|sleep|test|flip|reinit]");
    }
  } else if (cmd == "reboot") {
    g_httpsAbortRequested.store(true, std::memory_order_relaxed);
    requestAbortStripWorker();
    g_bulb.disconnect();
    Serial.println("[sys] Rebooting...");
    delay(100);
    ESP.restart();
  } else if (cmd == "clear") {
    if (!g_prefs.clear()) {
      Serial.println("[err] Failed to clear NVS namespace.");
      return;
    }
    g_httpsAbortRequested.store(true, std::memory_order_relaxed);
    requestAbortStripWorker();
    g_bulb.disconnect();
    Serial.println("[nvs] Cleared saved settings. Rebooting...");
    delay(100);
    ESP.restart();
  } else if (cmd == "probe") {
    if (g_bulbBusy || g_alertRunning) {
      Serial.println("[err] Bulb busy; try again after active probe/alert.");
      return;
    }
    g_bulbBusy = true;
    String summary;
    const bool ok = g_bulb.probeVersion(summary, serviceHttpAndWatchdogTick);
    g_bulbBusy = false;
    if (ok) {
      persistDiscoveredBulbIpIfChanged();
      Serial.printf("[probe] OK: %s\n", summary.c_str());
    } else {
      Serial.printf("[probe] FAILED: %s\n", summary.c_str());
    }
  } else if (cmd == "power") {
    if (args.size() != 2 || (args[1] != "on" && args[1] != "off")) {
      Serial.println("[err] Usage: power <on|off>");
      return;
    }
    if (!g_bulb.isConfigured()) {
      Serial.println("[err] Bulb not configured.");
      return;
    }
    if (g_bulbBusy || g_alertRunning) {
      Serial.println("[err] Bulb busy; try again after active probe/alert.");
      return;
    }
    g_bulbBusy = true;
    const bool wantOn = (args[1] == "on");
    const bool ok = wantOn ? g_bulb.turnOn(false, serviceHttpAndWatchdogTick)
                           : g_bulb.turnOff(false, serviceHttpAndWatchdogTick);
    persistDiscoveredBulbIpIfChanged();
    if (ok) {
      const uint32_t doneNow = millis();
      resetPortalBulbBackoff();
      g_bulbPollFailStreak = 0;
      g_bulbStateKnown = true;
      g_bulbIsOn = wantOn;
      syncPortalPowerState(wantOn, doneNow);
      if (!wantOn) {
        g_bulbHealth.resetOffSession();
        notePortalLocalBulbWrite(doneNow);
      } else {
        clearPendingBulbUnsolicitedPowerAndStatus();
        g_unsolicitedStatusSeen = true;
        g_unsolicitedStatusMs = nonZeroMs(doneNow);
      }
    }
    g_bulbBusy = false;
    Serial.printf("[power] Set %s ok=%s\n", wantOn ? "ON" : "OFF", ok ? "YES" : "NO");
  } else if (cmd == "strip") {
    handleStripCli(args);
  } else if (cmd == "test") {
    AlertKind kind = AlertKind::Calendar;
    if (args.size() != 2 || !parseAlertKindString(args[1], kind)) {
      Serial.println("[err] Usage: test <calendar|gmail|discord|sleep|police>");
      return;
    }
    if (g_alertRunning || g_bulbBusy) {
      Serial.println("[err] Bulb busy; try again after active probe/alert.");
      return;
    }
    executeAlert(kind);
  } else if (cmd == "setwifi") {
    if (g_bulbBusy || g_alertRunning) {
      Serial.println("[err] Bulb busy; cannot change Wi-Fi during active probe/alert.");
      return;
    }
    if (args.size() < 2 || args.size() > 3) {
      Serial.println("[err] Usage: setwifi <ssid> [pass]");
      return;
    }
    const String& ssid = args[1];
    const String pass = (args.size() == 3) ? args[2] : String("");
    if (ssid.length() == 0 || ssid.length() > 32 || pass.length() > 64) {
      Serial.println("[err] SSID must be 1..32 chars and password 0..64 chars.");
      return;
    }
    if (!writeNvsString("wifi_ssid", ssid) || !writeNvsString("wifi_pass", pass)) {
      Serial.println("[err] Failed to save Wi-Fi credentials to NVS.");
      return;
    }
    g_wifiSsid = ssid;
    g_wifiPass = pass;
    WatchdogReason unused = WatchdogReason::None;
    g_watchdog.onWifiState(true, millis(), &unused);
    g_watchdog.onWifiState(false, millis(), &unused);
    Serial.printf("[nvs] Saved Wi-Fi SSID '%s'. Reconnecting...\n", g_wifiSsid.c_str());
    connectWifi(true);
  } else if (cmd == "setbulb") {
    if (g_bulbBusy || g_alertRunning) {
      Serial.println("[err] Bulb busy; cannot reconfigure during active probe/alert.");
      return;
    }
    if (args.size() < 4 || args.size() > 5) {
      Serial.println("[err] Usage: setbulb <ip> <id> <16-char-key> [0|33|34|35]");
      return;
    }
    IPAddress parsedIp;
    if (!parsedIp.fromString(args[1])) {
      Serial.println("[err] Invalid IPv4 address.");
      return;
    }
    if (args[2].length() == 0 || args[2].length() > 64) {
      Serial.println("[err] Bulb ID must be 1..64 chars.");
      return;
    }
    for (size_t i = 0; i < args[2].length(); ++i) {
      const unsigned char c = static_cast<unsigned char>(args[2][i]);
      if (c < 0x21U || c >= 0x7FU || c == '"' || c == '\\') {
        Serial.println("[err] Bulb ID contains invalid characters.");
        return;
      }
    }
    if (args[3].length() != 16) {
      Serial.println("[err] Bulb local_key must be exactly 16 chars.");
      return;
    }
    int verCode = 0;
    if (args.size() == 5) {
      bool verOk = false;
      verCode = parseVersionArg(args[4], verOk);
      if (!verOk) {
        Serial.println("[err] Version must be 0, 33, 34, or 35 (or 3.3/3.4/3.5).");
        return;
      }
    }
    if (!writeNvsString("bulb_ip", args[1]) || !writeNvsString("bulb_id", args[2]) ||
        !writeNvsString("bulb_key", args[3]) || g_prefs.putInt("bulb_ver", verCode) != 4) {
      Serial.println("[err] Failed to save bulb settings to NVS.");
      return;
    }
    g_bulbIp = args[1];
    g_bulbId = args[2];
    g_bulbKey = args[3];
    g_bulbVerInt = verCode;
    configureBulbClient();
    Serial.printf("[nvs] Saved bulb ip=%s id=%s ver=%d (key hidden).\n",
                  g_bulbIp.c_str(), g_bulbId.c_str(), g_bulbVerInt);
  } else if (cmd == "setfeed") {
    if (args.size() < 2 || args.size() > 3) {
      Serial.println("[err] Usage: setfeed <url> [token]");
      return;
    }
    const String& url = args[1];
    const String tok = (args.size() == 3) ? args[2] : String("");
    const httputil::FeedUrlValidationResult vRes = httputil::validateFeedUrlAndToken(
        std::string(url.c_str()), std::string(tok.c_str()));
    if (vRes != httputil::FeedUrlValidationResult::Ok) {
      if (vRes == httputil::FeedUrlValidationResult::HostTooLong) {
        Serial.println("[err] Feed URL host exceeds 127 chars.");
      } else if (vRes == httputil::FeedUrlValidationResult::RequestUrlTooLong) {
        Serial.println("[err] Encoded feed request URL exceeds 511 chars.");
      } else {
        Serial.println("[err] Feed URL must be a valid https:// URL (port 443).");
      }
      return;
    }
    if (!writeNvsString("feed_url", url) || !writeNvsString("feed_tok", tok)) {
      Serial.println("[err] Failed to save feed settings to NVS.");
      return;
    }
    g_feedUrl = url;
    g_feedToken = tok;
    ++g_httpsConfigEpoch;
    g_httpsAbortRequested.store(true, std::memory_order_relaxed);
    g_gmailSeeded = false;
    g_lastGmailId = "";
    g_firstFeedPollDone = false;
    g_watchdog.resetFeedFails();
    Serial.println("[nvs] Saved feed URL and token.");
  } else if (cmd == "setwebhook") {
    if (args.size() != 2 || args[1].length() == 0) {
      Serial.println("[err] Usage: setwebhook <token>");
      return;
    }
    if (!writeNvsString("webhook_tok", args[1])) {
      Serial.println("[err] Failed to save webhook token to NVS.");
      return;
    }
    g_webhookToken = args[1];
    Serial.println("[nvs] Saved webhook token.");
  } else {
    Serial.println("[err] Unknown command. Type 'help'.");
  }
}

void pollSerialCli() {
  static bool inCli = false;
  if (inCli) {
    return;
  }
  inCli = true;
  constexpr size_t kMaxCliBytesPerTick = 512U;
  constexpr size_t kMaxCliLinesPerTick = 4U;
  size_t bytesProcessed = 0U;
  size_t linesProcessed = 0U;
  while (bytesProcessed < kMaxCliBytesPerTick &&
         linesProcessed < kMaxCliLinesPerTick &&
         Serial.available() > 0) {
    const int raw = Serial.read();
    if (raw < 0) {
      break;
    }
    ++bytesProcessed;
    const char ch = static_cast<char>(raw);
    if (ch == '\r' || ch == '\n') {
      if (g_cliOverflow) {
        g_cliOverflow = false;
        hotspot::secureZero(g_cliBuf, sizeof(g_cliBuf));
        g_cliLen = 0;
        ++linesProcessed;
        Serial.println("[err] Command too long (max 255 chars).");
      } else if (g_cliLen > 0U) {
        g_cliBuf[g_cliLen] = '\0';
        const String cmdLine(g_cliBuf);
        hotspot::secureZero(g_cliBuf, sizeof(g_cliBuf));
        g_cliLen = 0;
        ++linesProcessed;
        handleCliLine(cmdLine);
      }
      continue;
    }
    if (ch == '\b' || ch == 0x7F) {
      if (g_cliLen > 0) {
        --g_cliLen;
      }
      continue;
    }
    if (!g_cliOverflow) {
      if (g_cliLen < kMaxCliLine - 1) {
        g_cliBuf[g_cliLen++] = ch;
      } else {
        g_cliOverflow = true;
      }
    }
  }
  inCli = false;
}

}  // namespace

void setup() {
  Serial.begin(115200);
#if defined(ARDUINO_USB_CDC_ON_BOOT) && ARDUINO_USB_CDC_ON_BOOT
  Serial.setTxTimeoutMs(0);
#endif
  delay(800);
  g_resetReason = esp_reset_reason();
  Serial.println("\n[boot] ESP32 Smart Bulb Notifier & Desk Portal starting...");
  Serial.printf("[boot] Reset reason=%s\n", resetReasonToString(g_resetReason));
  initTaskWatchdog(kTaskWatchdogTimeoutMs);

  if (!g_prefs.begin(kNvsNamespace, false)) {
    Serial.println("[nvs] Failed to open Preferences namespace.");
  }

  g_wifiSsid = readPrefOrDefault("wifi_ssid", WIFI_SSID);
  g_wifiPass = readPrefOrDefault("wifi_pass", WIFI_PASS);
  g_bulbIp = readPrefOrDefault("bulb_ip", BULB_IP);
  {
    IPAddress parsedBulbIp;
    if (!parsedBulbIp.fromString(g_bulbIp)) {
      IPAddress fallbackBulbIp;
      g_bulbIp = fallbackBulbIp.fromString(BULB_IP) ? String(BULB_IP) : String("192.168.4.12");
      Serial.printf("[nvs] Invalid bulb_ip in NVS; falling back to %s\n", g_bulbIp.c_str());
    }
  }
  g_bulbId = readPrefOrDefault("bulb_id", BULB_ID);
  g_bulbKey = readPrefOrDefault("bulb_key", BULB_LOCAL_KEY);
  g_bulbVerInt = readPrefIntOrDefault("bulb_ver",
                                      normalizeVersionCode(static_cast<double>(BULB_VERSION)));
  g_stripIp = readPrefOrDefault("strip_ip", bulbcfg::kLedStrip.defaultIp);
  if (g_stripIp.length() > 0) {
    IPAddress parsedStripIp;
    if (!parsedStripIp.fromString(g_stripIp)) {
      g_stripIp = String(bulbcfg::kLedStrip.defaultIp);
      Serial.printf("[nvs] Invalid strip_ip in NVS; falling back to %s\n", g_stripIp.c_str());
    }
  }
  g_feedUrl = readPrefOrDefault("feed_url", FEED_URL);
  g_feedToken = readPrefOrDefault("feed_tok", FEED_TOKEN);
  g_webhookToken = readPrefOrDefault("webhook_tok", WEBHOOK_TOKEN);

  configureBulbClient();
  g_bulb.setAbortCallback([]() {
    return g_inBackgroundBulbPoll &&
           (hasUrgentPortalWork(millis()) || g_httpServer.hasClient());
  });
  g_strip.configure(g_stripIp, effectiveStripMac(), static_cast<uint8_t>(bulbcfg::kLedStrip.wiring));
  g_stripConfigured = g_strip.isConfigured();
  g_strip.setUserActivityCallback([]() {
    if (g_stripWorkerInIo.load(std::memory_order_acquire) &&
        g_stripWorkerActiveIsGesture.load(std::memory_order_relaxed)) {
      return false;
    }
    return g_portalUserActiveFlag.load(std::memory_order_relaxed);
  });
  g_strip.setAbortCallback([]() {
    if (WiFi.status() != WL_CONNECTED) {
      return true;
    }
    if (g_stripWorkerInIo.load(std::memory_order_acquire)) {
      if (g_stripWorkerAbortRequested.load(std::memory_order_relaxed)) {
        g_stripWorkerPreemptedByActivity.store(true, std::memory_order_relaxed);
        return true;
      }
      if (!g_stripWorkerActiveIsGesture.load(std::memory_order_relaxed) &&
          g_portalUserActiveFlag.load(std::memory_order_relaxed)) {
        g_stripWorkerPreemptedByActivity.store(true, std::memory_order_relaxed);
        return true;
      }
    }
    return false;
  });
  if (g_prefs.getType("portal_st") == PT_U32) {
    const uint32_t savedPortalSt = g_prefs.getUInt("portal_st", 0U);
    (void)g_portal.restorePersistentVisualState(savedPortalSt);
  }
  g_savedPortalPackedNvs = g_portal.packPersistentVisualState();
  initPortalHardware();

  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(false);
  WiFi.setSleep(false);
  // Load/seed master auth after Wi-Fi RF is active so esp_fill_random has true hardware entropy
  loadMasterAuthFromNvs();

  setupHttpServer();
  initHttpsWorkerTask();
  initStripWorkerTask();
  if (g_wifiSsid.length() > 0) {
    WatchdogReason unused = WatchdogReason::None;
    g_watchdog.onWifiState(false, millis(), &unused);
  }
  g_healthBootAnchorMs = millis();
  connectWifi(true);
  Serial.println("[sys] Ready. Type 'help' for serial commands.");
}

void loop() {
  feedWatchdog();
  pollSerialCli();
  syncObservedBulbPowerFromRx(millis());
  pollPortalHardware();
  serviceHttpServer();
  servicePendingPowerQueue(millis());
  serviceStripSubsystemTick();
  reapCompletedHttpsJobs();

  const uint32_t now = millis();
  (void)g_serialAuth.isUnlocked(now);
  const bool wifiOk = (WiFi.status() == WL_CONNECTED);

  if (wifiOk) {
    const bool justConnected = !g_wasWifiConnected || g_wifiConnecting;
    g_wasWifiConnected = true;
    WatchdogReason unused = WatchdogReason::None;
    g_watchdog.onWifiState(true, now, &unused);
    if (justConnected) {
      g_wifiConnecting = false;
      g_wifiConnectedSinceMs = nonZeroMs(now);
      g_fastBootBulbSyncAttempted = false;
      g_bulb.resetDiscoveryCooldown();
      g_strip.requestDiscoveryCooldownReset();
      Serial.printf("[wifi] Connected IP=%s RSSI=%d\n",
                    WiFi.localIP().toString().c_str(), WiFi.RSSI());
      if (!g_ntpConfigured) {
        configTime(0, 0, "pool.ntp.org", "time.google.com", "time.cloudflare.com");
        g_ntpConfigured = true;
      }
    }
  } else {
    if (g_wasWifiConnected) {
      g_wasWifiConnected = false;
      g_wifiConnecting = false;
      g_bulb.disconnect();
      g_bulb.resetDiscoveryCooldown();
      g_strip.requestDiscoveryCooldownReset();
      Serial.println("[wifi] Disconnected; closed bulb socket, will retry every 10s.");
    }
    if (g_wifiSsid.length() > 0) {
      WatchdogReason wifiReason = WatchdogReason::None;
      if (g_watchdog.onWifiState(false, now, &wifiReason) == WatchdogAction::Reboot) {
        triggerWatchdogReboot(wifiReason);
      }
      if (static_cast<uint32_t>(now - g_lastWifiAttemptMs) >= kWifiReconnectMs) {
        connectWifi(false);
      }
    }
  }

  if (!g_clockSynced && SleepScheduler::isClockValid(static_cast<int64_t>(std::time(nullptr)))) {
    g_clockSynced = true;
  }

  if (!g_alertRunning && !g_bulbBusy && !isHttpsWorkerBusy() && !isStripSubsystemBusy()) {
    WatchdogReason heapReason = WatchdogReason::None;
    if (g_watchdog.onHeapSample(ESP.getFreeHeap(), ESP.getMaxAllocHeap(), millis(), &heapReason) ==
        WatchdogAction::Reboot) {
      g_httpsAbortRequested.store(true, std::memory_order_relaxed);
      requestAbortStripWorker();
      triggerWatchdogReboot(heapReason);
    }
  }

  QueuedAlert nextAlert;
  if (!g_alertRunning && !g_bulbBusy && popQueuedAlert(nextAlert)) {
    executeAlert(nextAlert.kind, nextAlert.skipIfOff);
  }

  flushPortalBulbUpdateIfReady(millis());
  servicePortalVisualNvsSave(millis());

  // Idle background bulb IP self-heal (runs at most once per 2m when saved IP failed, aborts <180ms on user/HTTP)
  if (!g_alertRunning && !g_bulbBusy && !isStripSubsystemBusy() &&
      !g_stripGestureLoop.hasPending() && !hasUrgentPortalWork(millis()) &&
      WiFi.status() == WL_CONNECTED && g_bulb.isConfigured() &&
      g_bulb.needsIpDiscovery() && g_bulb.canRunBackgroundDiscovery(millis())) {
    ScopedBoolGuard bgBulbGuard(g_inBackgroundBulbPoll);
    ScopedBoolGuard busyGuard(g_bulbBusy);
    if (g_bulb.discoverBulbIp(serviceHttpAndWatchdogTick, false)) {
      persistDiscoveredBulbIpIfChanged();
      resetPortalBulbBackoff();
    }
  }

  if (!g_alertRunning && !g_bulbBusy && !g_stripGestureLoop.hasPending() &&
      !hasUrgentPortalWork(millis()) && !isHttpsWorkerBusy() && WiFi.status() == WL_CONNECTED &&
      g_feedUrl.length() > 0) {
    const uint32_t feedNow = millis();
    const uint32_t feedIntervalMs = g_watchdog.feedPollIntervalMs(kFeedPollIntervalMs);
    const bool initialFeedDue =
        !g_firstFeedPollDone &&
        static_cast<uint32_t>(feedNow - g_healthBootAnchorMs) >= kInitialFeedPollDelayMs;
    const bool periodicFeedDue =
        g_firstFeedPollDone &&
        static_cast<uint32_t>(feedNow - g_lastFeedPollMs) >= feedIntervalMs;
    if ((initialFeedDue || periodicFeedDue) && startAsyncFeedPoll(!g_firstFeedPollDone)) {
      g_firstFeedPollDone = true;
    }
  }

  if (!g_alertRunning && !g_bulbBusy && !g_stripGestureLoop.hasPending() &&
      !hasUrgentPortalWork(millis()) && !isHttpsWorkerBusy() && WiFi.status() == WL_CONNECTED &&
      bulbcfg::kLedStrip.enabled && bulbcfg::kLedStrip.marketEnabled) {
    const uint32_t mktNow = millis();
    const int64_t nowSec = static_cast<int64_t>(std::time(nullptr));
    const bool nearMkt = StripScheduler::isNearMarketWindow(
        nowSec, bulbcfg::kSleepSchedule.tzOffsetMins, bulbcfg::kLedStrip);
    const uint32_t marketIntervalMs =
        nearMkt
            ? (g_lastMarketPollOk ? kMarketPollActiveMs : currentMarketActiveRetryBackoffMs())
            : (g_lastMarketPollOk ? kMarketPollIdleMs : kMarketRetryIdleBackoffMs);
    const bool initialMktDue =
        !g_firstMarketPollDone &&
        static_cast<uint32_t>(mktNow - g_healthBootAnchorMs) >= kInitialMarketPollDelayMs;
    const bool periodicMktDue =
        g_firstMarketPollDone &&
        static_cast<uint32_t>(mktNow - g_lastMarketPollMs) >= marketIntervalMs;
    if ((initialMktDue || periodicMktDue) && startAsyncMarketPoll(!g_firstMarketPollDone)) {
      g_firstMarketPollDone = true;
    }
  }

  if (!g_alertRunning && !g_bulbBusy && WiFi.status() == WL_CONNECTED &&
      bulbcfg::kMidnightSiren.enabled && g_bulb.isConfigured()) {
    const uint32_t sirenNowMs = millis();
    if (static_cast<uint32_t>(sirenNowMs - g_lastSirenCheckMs) >= 500UL) {
      g_lastSirenCheckMs = sirenNowMs;
      const int64_t sirenNowSec = static_cast<int64_t>(std::time(nullptr));
      const bool sirenBackoffReady =
          (g_lastSirenAttemptMs == 0U) ||
          (static_cast<uint32_t>(sirenNowMs - g_lastSirenAttemptMs) >= kSirenRetryIntervalMs);
      uint16_t remSecs = 0U;
      int64_t triggerDay = -1LL;
      if (sirenBackoffReady &&
          g_sirenScheduler.peekDue(sirenNowSec,
                                   bulbcfg::kSleepSchedule.tzOffsetMins,
                                   bulbcfg::kMidnightSiren,
                                   remSecs,
                                   triggerDay)) {
        if (g_sirenFailDay != triggerDay) {
          g_sirenFailDay = triggerDay;
          g_sirenFailAttempts = 0U;
        }
        Serial.printf("[police] Midnight siren triggered (%us remaining).\n",
                      static_cast<unsigned>(remSecs));
        bool sirenDismissed = false;
        const bool ok = executeAlert(AlertKind::Police,
                                     bulbcfg::kMidnightSiren.skipIfOff,
                                     static_cast<uint32_t>(remSecs) * 1000UL,
                                     &sirenDismissed);
        if (ok || sirenDismissed) {
          g_sirenFailAttempts = 0U;
          g_sirenScheduler.markTriggered(triggerDay);
        } else {
          ++g_sirenFailAttempts;
          if (g_sirenFailAttempts >= kMaxScheduledOfflineAttempts) {
            g_sirenScheduler.markTriggered(triggerDay);
            Serial.println(
                "[police] Bulb unreachable twice; skipping remaining midnight siren retries tonight.");
          } else {
            Serial.println("[police] Midnight siren failed; retry queued in 5s.");
          }
        }
        g_lastSirenAttemptMs = nonZeroMs(millis());
      }
    }
  }

  if (!g_alertRunning && !g_bulbBusy && WiFi.status() == WL_CONNECTED &&
      bulbcfg::kSleep.enabled && g_bulb.isConfigured()) {
    const uint32_t sleepNowMs = millis();
    if (static_cast<uint32_t>(sleepNowMs - g_lastSleepCheckMs) >= 1000UL) {
      g_lastSleepCheckMs = sleepNowMs;
      const int64_t sleepNowSec = static_cast<int64_t>(std::time(nullptr));
      const bool sleepBackoffReady =
          (g_lastSleepAttemptMs == 0U) ||
          (static_cast<uint32_t>(sleepNowMs - g_lastSleepAttemptMs) >= kScheduleRetryIntervalMs);
      if (sleepBackoffReady && g_sleepScheduler.isDue(sleepNowSec, bulbcfg::kSleepSchedule)) {
        const int64_t sleepSchedDay = SleepScheduler::computeScheduleDay(
            sleepNowSec,
            bulbcfg::kSleepSchedule.tzOffsetMins,
            bulbcfg::kSleepSchedule.reminderMinOfDay);
        if (g_sleepFailDay != sleepSchedDay) {
          g_sleepFailDay = sleepSchedDay;
          g_sleepFailAttempts = 0U;
        }
        Serial.println("[sleep] Scheduled bedtime reminder triggered.");
        if (executeAlert(AlertKind::Sleep, true)) {
          g_sleepFailAttempts = 0U;
          g_sleepScheduler.markTriggered(sleepNowSec, bulbcfg::kSleepSchedule);
        } else {
          ++g_sleepFailAttempts;
          if (g_sleepFailAttempts >= kMaxScheduledOfflineAttempts) {
            g_sleepScheduler.markTriggered(sleepNowSec, bulbcfg::kSleepSchedule);
            Serial.println(
                "[sleep] Bulb unreachable twice; skipping remaining bedtime reminder retries tonight.");
          } else {
            Serial.println("[sleep] Bedtime reminder failed; retry queued in 30s.");
          }
        }
        g_lastSleepAttemptMs = nonZeroMs(millis());
      }
    }
  }

  if (!g_alertRunning && !g_bulbBusy && WiFi.status() == WL_CONNECTED) {
    const uint32_t healthNowMs = millis();
    if (bulbcfg::kBulbHealth.enabled && g_bulb.isConfigured() &&
        static_cast<uint32_t>(healthNowMs - g_lastHealthScheduleCheckMs) >= 1000UL) {
      g_lastHealthScheduleCheckMs = healthNowMs;
      const int64_t healthNowSec = static_cast<int64_t>(std::time(nullptr));
      const bool offBackoffReady =
          (g_lastHealthOffAttemptMs == 0U) ||
          (static_cast<uint32_t>(healthNowMs - g_lastHealthOffAttemptMs) >=
           kScheduleRetryIntervalMs);
      const HealthOffReason schedOff = g_bulbHealth.peekScheduledOff(
          healthNowSec, bulbcfg::kSleepSchedule.tzOffsetMins, bulbcfg::kBulbHealth);
      if (offBackoffReady && schedOff != HealthOffReason::None) {
        const uint16_t schedTargetMin =
            (schedOff == HealthOffReason::NightAutoOff)
                ? bulbcfg::kBulbHealth.nightOffMinOfDay
                : bulbcfg::kBulbHealth.morningOffMinOfDay;
        const int64_t healthSchedDay = SleepScheduler::computeScheduleDay(
            healthNowSec, bulbcfg::kSleepSchedule.tzOffsetMins, schedTargetMin);
        if (g_healthOffFailDay != healthSchedDay || g_healthOffFailReason != schedOff) {
          g_healthOffFailDay = healthSchedDay;
          g_healthOffFailReason = schedOff;
          g_healthOffFailAttempts = 0U;
        }
        if (performHealthSoftOff(schedOff, false)) {
          g_healthOffFailAttempts = 0U;
          g_bulbHealth.commitScheduledOff(
              schedOff, healthNowSec, bulbcfg::kSleepSchedule.tzOffsetMins, bulbcfg::kBulbHealth);
        } else {
          ++g_healthOffFailAttempts;
          if (g_healthOffFailAttempts >= kMaxScheduledOfflineAttempts) {
            g_bulbHealth.commitScheduledOff(
                schedOff, healthNowSec, bulbcfg::kSleepSchedule.tzOffsetMins, bulbcfg::kBulbHealth);
            Serial.printf(
                "[health] Scheduled %s: bulb unreachable twice; skipping remaining retries for window.\n",
                BulbHealthPolicy::reasonToString(schedOff));
          } else {
            Serial.printf("[health] Scheduled %s retry queued in 30s.\n",
                          BulbHealthPolicy::reasonToString(schedOff));
          }
        }
        g_lastHealthOffAttemptMs = nonZeroMs(millis());
      }
    }
    const bool monitorHealth =
        bulbcfg::kBulbHealth.enabled &&
        (bulbcfg::kBulbHealth.maxContinuousOnMins > 0U ||
         (bulbcfg::kBulbHealth.defaultMaxBrightnessPct > 0U &&
          bulbcfg::kBulbHealth.defaultMaxBrightnessPct < 100U));
    const bool monitorForStripNight =
        bulbcfg::kLedStrip.enabled && bulbcfg::kLedStrip.nightSleepEnabled;
    const uint32_t pollNowMs = millis();
    const bool fastSyncDue =
        !g_fastBootBulbSyncAttempted && g_bulb.isConfigured() &&
        g_wifiConnectedSinceMs != 0U &&
        static_cast<uint32_t>(pollNowMs - g_wifiConnectedSinceMs) >= kFastBootBulbSyncDelayMs;
    if (fastSyncDue && !hasUrgentPortalWork(pollNowMs) && !g_stripGestureLoop.hasPending()) {
      const bool fastOk = pollBulbHealthPower(false, true);
      if (!g_bulb.wasAborted()) {
        g_fastBootBulbSyncAttempted = true;
      }
      if (fastOk) {
        g_firstHealthPowerPollDone = true;
        g_lastHealthPowerPollMs = nonZeroMs(millis());
      }
    }
    if (!g_bulbBusy && (monitorHealth || monitorForStripNight)) {
      if (g_bulb.consumeUnsolicitedStatus()) {
        const bool isSelfEcho =
            isPortalUserActive(pollNowMs) || isPortalBulbSelfEchoWindow(pollNowMs);
        if (!isSelfEcho) {
          g_unsolicitedStatusSeen = true;
          g_unsolicitedStatusMs = pollNowMs;
        }
      }
      const bool unsolicitedFloorElapsed =
          !g_firstHealthPowerPollDone ||
          static_cast<uint32_t>(pollNowMs - g_lastHealthPowerPollMs) >=
              kMinUnsolicitedHealthPollGapMs;
      const bool unsolicitedReady =
          g_unsolicitedStatusSeen && unsolicitedFloorElapsed &&
          static_cast<uint32_t>(pollNowMs - g_unsolicitedStatusMs) >= 600UL;
      uint32_t pollMs = static_cast<uint32_t>(bulbcfg::kBulbHealth.pollIntervalSecs) * 1000UL;
      if (monitorForStripNight && isNightSleepWindowNow()) {
        pollMs = std::min<uint32_t>(pollMs, kNightBulbPollIntervalMs);
      }
      pollMs = currentBulbHealthPollBackoffMs(pollMs);
      const bool initialReady =
          !g_firstHealthPowerPollDone &&
          static_cast<uint32_t>(pollNowMs - g_healthBootAnchorMs) >= kInitialHealthPollDelayMs;
      const bool periodicReady =
          g_firstHealthPowerPollDone &&
          static_cast<uint32_t>(pollNowMs - g_lastHealthPowerPollMs) >= pollMs;
      if (!hasUrgentPortalWork(pollNowMs) && !g_stripGestureLoop.hasPending() &&
          (unsolicitedReady || initialReady || periodicReady)) {
        g_unsolicitedStatusSeen = false;
        g_firstHealthPowerPollDone = true;
        (void)pollBulbHealthPower();
        g_lastHealthPowerPollMs = millis();
      }
    }
  }

  if (!g_alertRunning && !g_bulbBusy && !isStripSubsystemBusy() &&
      !g_stripGestureLoop.hasPending() && WiFi.status() == WL_CONNECTED &&
      bulbcfg::kLedStrip.enabled && g_stripConfigured) {
    const uint32_t stripNowMs = millis();
    if (pollStripManualOverrideExpired(stripNowMs)) {
      invalidateStripScheduleState();
      Serial.println("[strip] Manual override released; resuming automatic schedule.");
    }
    const bool postGestureFailReady =
        !g_hasStripGestureFailed ||
        (static_cast<uint32_t>(stripNowMs - g_lastStripGestureFailMs) >= kStripRetryBackoffMs);
    if (!g_stripOverride.isActive() && postGestureFailReady && !hasUrgentPortalWork(stripNowMs) &&
        static_cast<uint32_t>(stripNowMs - g_lastStripCheckMs) >= 1000UL) {
      g_lastStripCheckMs = stripNowMs;
      const int64_t nowSec = static_cast<int64_t>(std::time(nullptr));
      const bool clockValid = SleepScheduler::isClockValid(nowSec);
      if (clockValid) {
        g_stripForceOffOnUnsyncedRelease = false;
      }
      if (clockValid || g_stripForceOffOnUnsyncedRelease) {
        const StripTarget desired = StripScheduler::evaluate(
            nowSec,
            bulbcfg::kSleepSchedule.tzOffsetMins,
            g_bulbStateKnown,
            g_bulbIsOn,
            g_market,
            bulbcfg::kLedStrip);
        const bool needStateSync = !g_stripAppliedValid || (desired != g_stripLastApplied);
        const bool targetChangedSinceAttempt =
            !g_stripAttemptTargetValid || (desired != g_stripLastAttemptTarget);
        if (targetChangedSinceAttempt) {
          g_stripFailStreak = 0;
        }
        // Skip 5m refresh during Party mode (avoids restarting 0x51 fade twice); allow 15m OFF heal.
        const bool periodicOnRefresh =
            !needStateSync && g_stripAppliedValid && desired.powerOn &&
            desired.mode != StripMode::Party &&
            static_cast<uint32_t>(stripNowMs - g_lastStripApplyMs) >= kStripRefreshIntervalMs;
        const bool periodicOffHeal =
            !needStateSync && g_stripAppliedValid && !desired.powerOn &&
            static_cast<uint32_t>(stripNowMs - g_lastStripApplyMs) >= kStripOffHealIntervalMs;
        const uint8_t shift = (g_stripFailStreak > 4U) ? 4U : g_stripFailStreak;
        const uint32_t retryBackoffMs =
            std::min<uint32_t>(kStripRetryBackoffMs << shift, kStripMaxRetryBackoffMs);
        const bool backoffElapsed =
            (g_lastStripAttemptMs == 0U) ||
            (static_cast<uint32_t>(stripNowMs - g_lastStripAttemptMs) >= retryBackoffMs);
        if ((needStateSync && (targetChangedSinceAttempt || backoffElapsed)) ||
            ((periodicOnRefresh || periodicOffHeal) && backoffElapsed)) {
          g_stripAutoPrevAttemptValid = g_stripAttemptTargetValid;
          g_stripAutoPrevAttemptTarget = g_stripLastAttemptTarget;
          StripWorkerRequest autoReq{};
          autoReq.jobKind = StripWorkerJobKind::AutoSchedule;
          autoReq.configEpoch = g_stripConfigEpoch;
          autoReq.scheduleTarget = desired;
          autoReq.knownPowerOn =
              (g_stripFailStreak == 0U) && g_stripAppliedValid && g_stripLastApplied.powerOn;
          autoReq.periodicOffHeal = periodicOffHeal;
          if (startAsyncStripJob(autoReq)) {
            g_stripAttemptTargetValid = true;
            g_stripLastAttemptTarget = desired;
          }
        }
      }
    }
  }

  if (!g_alertRunning && !g_bulbBusy && WiFi.status() == WL_CONNECTED) {
    g_bulb.serviceKeepAlive(millis());
  }

  delay((hasUrgentPortalWork(millis()) || g_stripGestureLoop.hasPending()) ? 1 : 10);
}
