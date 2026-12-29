#include <Arduino.h>
#include <Preferences.h>
#include <SparkFun_VL53L5CX_Library.h>
#include <WiFi.h>
#include <Wire.h>
#include <esp_eap_client.h>
#include <esp_netif.h>
#include <esp_random.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <esp_wifi.h>
#include <errno.h>
#include <fcntl.h>
#include <lwip/etharp.h>
#include <lwip/sockets.h>
#include <unistd.h>

#undef connect
#undef write
#undef read
#undef close

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>

#include "mac_allowlist.h"
#include "serial_auth.h"
#include "wave_gesture.h"

#if __has_include("secrets.h")
#include "secrets.h"
#endif

#ifndef UPSTREAM_SSID
#define UPSTREAM_SSID "campus-wpa2e"
#endif
#ifndef UPSTREAM_PASS
#define UPSTREAM_PASS ""
#endif
#ifndef EAP_IDENTITY
#define EAP_IDENTITY ""
#endif
#ifndef EAP_USERNAME
#define EAP_USERNAME ""
#endif
#ifndef EAP_PASSWORD
#define EAP_PASSWORD ""
#endif
#ifndef AP_SSID
#define AP_SSID "esp_iot_ap"
#endif
#ifndef AP_PASS
#define AP_PASS ""
#endif
#ifndef MASTER_PASS
#define MASTER_PASS ""
#endif
#ifndef NOTIFIER_MAC
#define NOTIFIER_MAC ""
#endif
#ifndef NOTIFIER_IP
#define NOTIFIER_IP "192.168.4.10"
#endif
#ifndef NOTIFIER_TOKEN
#define NOTIFIER_TOKEN ""
#endif

// Bedside SmartElex VL53L5CX (I2C 0x29) on strapping-free ESP32-C3 GPIOs (SDA=6, SCL=7)
#define ENABLE_BEDSIDE_TOF 1
static constexpr int kTofPinSda = 6;
static constexpr int kTofPinScl = 7;
static constexpr uint8_t kTofI2cAddr = 0x29;
static constexpr uint8_t kTofRangingFreqHz = 30;
static constexpr uint32_t kTofPollIntervalMs = 8;
static constexpr uint8_t kTofDegrade100kErrorThreshold = 3;
static constexpr uint8_t kTofMaxConsecErrors = 12;
static constexpr uint32_t kTofFrameStallTimeoutMs = 900UL;
static constexpr uint8_t kTofMaxNoReadyPolls = 45;
static constexpr uint32_t kTofAutoReinitIntervalMs = 1500UL;
static constexpr uint32_t kTofRepeatedStallBackoffMs = 60000UL;
static constexpr uint32_t kTofAutoReinitScheduleMs[] = {
    1500UL, 3000UL, 6000UL, 12000UL, 30000UL, 60000UL,
};
static constexpr size_t kTofAutoReinitScheduleCount =
    sizeof(kTofAutoReinitScheduleMs) / sizeof(kTofAutoReinitScheduleMs[0]);
static constexpr int32_t kTofHttpConnectTimeoutMs = 350;
static constexpr uint32_t kTcpConnectSliceMs = 8UL;
static constexpr uint32_t kTofHttpReadDeadlineMs = 950UL;
static constexpr uint32_t kTofLanProbeCooldownMs = 15000UL;
static constexpr uint32_t kMinFullScanGapWithApClientsMs = 45000UL;
static constexpr uint32_t kAsyncStaScanTimeoutMs = 10000UL;
static constexpr size_t kMaxCliBytesPerTick = 512U;
static constexpr size_t kMaxCliLinesPerTick = 4U;

static const char* NVS_NS = "hotspot";
static const uint32_t RECONNECT_BACKOFF_MS[] = {5000, 8000, 15000};
static const size_t RECONNECT_BACKOFF_COUNT =
    sizeof(RECONNECT_BACKOFF_MS) / sizeof(RECONNECT_BACKOFF_MS[0]);
static const uint32_t CONNECT_TIMEOUT_MS = 30000;
static const uint32_t AP_FALLBACK_DELAY_MS = 45000;
static const uint32_t AP_FALLBACK_FORCE_MS = 60000;
static const uint32_t WATCHDOG_REBOOT_MS = 300000;
static const uint32_t TASK_WATCHDOG_MS = 60000;
static const uint32_t LOW_HEAP_BYTES = 20480;
static const uint32_t LOW_HEAP_REBOOT_MS = 30000;
static const uint32_t HEALTH_LOG_MS = 30000;
static const uint32_t ACL_SWEEP_INTERVAL_MS = 5000;
static const size_t MAX_CLI_LINE = 256;

static Preferences g_prefs;
static hotspot::MacAllowlist g_acl;
static hotspot::SerialAuth g_serialAuth;
static std::atomic<bool> g_serialUnlocked{false};
static portMUX_TYPE g_aclMux = portMUX_INITIALIZER_UNLOCKED;
static std::atomic<bool> g_aclSweepPending{false};
static std::atomic<uint32_t> g_aclKickCount{0};
static uint32_t g_lastAclSweepMs = 0;

static bool g_wdtEnabled = false;
static esp_reset_reason_t g_resetReason = ESP_RST_UNKNOWN;
static bool g_lowHeapActive = false;
static uint32_t g_lowHeapSinceMs = 0;

static String g_staSsid;
static String g_staPass;
static String g_eapId;
static String g_eapUser;
static String g_eapPass;
static String g_apSsid;
static String g_apPass;

static std::atomic<bool> g_apActive{false};
static int g_apChannel = 1;
static IPAddress g_apDns(8, 8, 8, 8);
static String g_activeApSsid;
static String g_activeApPass;
static uint32_t g_bootMs = 0;
static bool g_bootApFallbackElapsed = false;
static uint8_t g_reconnectAttempt = 0;
static uint8_t g_modeCycle = 0;
static int8_t g_txPowerQdbm = 0;  // 0 = default WIFI_POWER_19_5dBm
static uint8_t g_lastPinnedBssid[6]{};
static bool g_hasLastPinnedBssid = false;
static uint8_t g_cachedGoodBssid[6]{};
static int32_t g_cachedGoodChannel = 0;
static bool g_hasCachedGoodBssid = false;
static uint32_t g_lastFullStaScanMs = 0;
static bool g_staScanThrottleActive = false;

enum class StaConnectMode : uint8_t {
  FastCachedOrDirect = 0,
  BestBssid = 1,
  FailoverBssid = 2,
  Wildcard = 3,
};
static bool g_staAsyncScanPending = false;
static uint32_t g_staAsyncScanStartMs = 0;
static StaConnectMode g_staPendingMode = StaConnectMode::BestBssid;

static std::atomic<bool> g_staConnected{false};
static std::atomic<bool> g_staConnecting{false};
static std::atomic<bool> g_staGotIpEvent{false};
static std::atomic<bool> g_staDisconnectedEvent{false};
static std::atomic<bool> g_suppressNextDisconnect{false};
static std::atomic<uint8_t> g_lastDisconnectReason{0};
static std::atomic<bool> g_naptEnabled{false};
static std::atomic<uint32_t> g_staDownSinceMs{0};
static std::atomic<uint32_t> g_connectStartMs{0};

static uint32_t g_lastReconnectAttemptMs = 0;
static uint32_t g_lastHealthLogMs = 0;
static char g_cliBuf[MAX_CLI_LINE];
static size_t g_cliLen = 0;
static bool g_cliOverflow = false;

static SparkFun_VL53L5CX g_tof;
static VL53L5CX_ResultsData g_tofData{};
static hotspot::WaveGestureDetector g_waveDetector(
    hotspot::WaveConfig::forRangingHz(kTofRangingFreqHz));

struct BedsideWebhookChannel {
  const char* actionName = "";
  const char* logLabel = "";
  hotspot::BedsideToggleDeliveryLoop loop{};
  uint32_t deliveredCount = 0;
  bool fallbackPending = false;
  IPAddress fallbackIp{0, 0, 0, 0};
  bool lanProbeActive = false;
  bool forceLanProbe = false;
  uint8_t lanProbeHost = 10U;
  uint32_t lanProbeJoinEpoch = 0U;
  IPAddress lanProbeSkipIp{0, 0, 0, 0};

  void resetSubsteps() {
    fallbackPending = false;
    fallbackIp = IPAddress(0, 0, 0, 0);
    lanProbeActive = false;
    forceLanProbe = false;
    lanProbeHost = 10U;
    lanProbeJoinEpoch = 0U;
    lanProbeSkipIp = IPAddress(0, 0, 0, 0);
  }

  void resetAll() {
    loop.reset();
    resetSubsteps();
  }
};

static uint32_t g_bedsideSharedSeq = 0U;
static BedsideWebhookChannel g_bulbWebhook{
    "toggle_power", "Bedside wave", hotspot::BedsideToggleDeliveryLoop(&g_bedsideSharedSeq)};
static BedsideWebhookChannel g_stripWebhook{
    "toggle_strip_party",
    "Bedside strip hover",
    hotspot::BedsideToggleDeliveryLoop(&g_bedsideSharedSeq)};
static bool g_tofEnabled = true;
static bool g_tofReady = false;
static bool g_tofHasFrame = false;
static bool g_tofRecoveryPending = false;
static bool g_tofDegraded100k = false;
static bool g_tofPrefer100k = false;
static uint8_t g_tofConsecErrors = 0;
static uint8_t g_tofNoReadyPolls = 0;
static uint8_t g_tofConsecStallReinits = 0;
static uint8_t g_tofReinitBackoffStep = 0;
static uint32_t g_lastTofPollMs = 0;
static uint32_t g_lastTofFrameMs = 0;
static uint32_t g_lastTofAutoReinitMs = 0;
static uint32_t g_tofAutoReinitDelayMs = kTofAutoReinitIntervalMs;
static uint32_t g_tofReinitCount = 0;
static uint32_t g_tofStallReinitCount = 0;
static uint32_t g_tofHttpFailCount = 0;
static uint32_t g_lastTofLanProbeMs = 0;
static std::atomic<bool> g_hasTofLanProbed{false};
static std::atomic<uint32_t> g_tofTargetJoinEpoch{0};
static std::atomic<uint32_t> g_cachedNotifierIpRaw{0};
static uint8_t g_tofTargetMac[6] = {0, 0, 0, 0, 0, 0};
static bool g_tofHasTargetMac = false;
static String g_tofTargetIp;
static String g_tofToken;

static bool hasPendingBedsideDelivery() {
  return g_bulbWebhook.loop.hasPending() || g_stripWebhook.loop.hasPending();
}

static void resetAllBedsideDeliverySubsteps() {
  g_bulbWebhook.resetSubsteps();
  g_stripWebhook.resetSubsteps();
}

static void syncSerialUnlockedFlag(uint32_t nowMs) {
  g_serialUnlocked.store(g_serialAuth.isUnlocked(nowMs));
}

static bool saveMasterAuthStateToNvs(const hotspot::SerialAuth& auth) {
  if (!auth.isConfigured()) {
    const bool aOk = !g_prefs.isKey("adm_auth") || g_prefs.remove("adm_auth");
    return aOk;
  }
  char packed[hotspot::kPackedAuthLen + 1U];
  if (!auth.formatPacked(packed)) {
    return false;
  }
  const bool ok =
      g_prefs.putString("adm_auth", packed) == hotspot::kPackedAuthLen;
  hotspot::secureZero(packed, sizeof(packed));
  return ok;
}

static void loadMasterAuthFromNvs() {
  const String packed = g_prefs.getString("adm_auth", "");
  if (g_serialAuth.loadFromPacked(packed.c_str())) {
    syncSerialUnlockedFlag(millis());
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
        syncSerialUnlockedFlag(millis());
        Serial.println("[auth] Seeded master password from build config (CLI LOCKED).");
        return;
      }
      nextAuth.clear();
    }
  }
  syncSerialUnlockedFlag(millis());
  Serial.println("[auth] Master password not set; run 'setmaster <pass>' (8..64 chars) to lock CLI.");
}

static bool isMacAllowedThreadSafe(const uint8_t mac[6]) {
  taskENTER_CRITICAL(&g_aclMux);
  const bool ok = g_acl.isAllowedRaw(mac);
  taskEXIT_CRITICAL(&g_aclMux);
  return ok;
}

static bool isAclEnabledThreadSafe(size_t* outCount = nullptr) {
  taskENTER_CRITICAL(&g_aclMux);
  const bool en = g_acl.enabled();
  if (outCount) {
    *outCount = g_acl.count();
  }
  taskEXIT_CRITICAL(&g_aclMux);
  return en;
}

static bool saveAclToNvs() {
  hotspot::MacAllowlist snap;
  taskENTER_CRITICAL(&g_aclMux);
  snap = g_acl;
  taskEXIT_CRITICAL(&g_aclMux);
  const std::string serialized = snap.serialize();
  bool macsOk = true;
  if (serialized.empty()) {
    macsOk = !g_prefs.isKey("acl_macs") || g_prefs.remove("acl_macs");
  } else {
    macsOk = g_prefs.putString("acl_macs", serialized.c_str()) == serialized.length();
  }
  const bool enOk = g_prefs.putBool("acl_en", snap.enabled()) > 0;
  return macsOk && enOk;
}

static void loadAclFromNvs() {
  const String savedMacs = g_prefs.getString("acl_macs", "");
  const bool savedEn = g_prefs.getBool("acl_en", false);
  bool finalEn = false;
  size_t count = 0;
  taskENTER_CRITICAL(&g_aclMux);
  g_acl.deserialize(savedMacs.c_str());
  if (savedEn) {
    g_acl.setEnabled(true);
  }
  finalEn = g_acl.enabled();
  count = g_acl.count();
  taskEXIT_CRITICAL(&g_aclMux);
  Serial.printf("[acl] Loaded MAC allowlist: enabled=%s count=%u\n",
                finalEn ? "ON" : "OFF",
                static_cast<unsigned>(count));
}

static void enforceAclOnConnectedClients() {
  if (!g_apActive.load() || !isAclEnabledThreadSafe()) {
    return;
  }
  wifi_sta_list_t staList{};
  if (esp_wifi_ap_get_sta_list(&staList) != ESP_OK) {
    return;
  }
  for (int i = 0; i < staList.num; ++i) {
    const uint8_t* m = staList.sta[i].mac;
    if (isMacAllowedThreadSafe(m)) {
      continue;
    }
    uint16_t aid = 0;
    if (esp_wifi_ap_get_sta_aid(m, &aid) == ESP_OK && aid != 0) {
      const esp_err_t deauthErr = esp_wifi_deauth_sta(aid);
      char macBuf[18];
      hotspot::formatMacRaw(m, macBuf, sizeof(macBuf));
      if (deauthErr == ESP_OK) {
        g_aclKickCount.fetch_add(1);
        Serial.printf("[acl] Kicked unauthorized MAC %s (aid=%u)\n",
                      macBuf,
                      static_cast<unsigned>(aid));
      } else {
        Serial.printf("[acl] Failed to kick unauthorized MAC %s (aid=%u err=%d)\n",
                      macBuf,
                      static_cast<unsigned>(aid),
                      static_cast<int>(deauthErr));
      }
    }
  }
}

static void printAclStatus() {
  bool en = false;
  size_t count = 0;
  hotspot::MacAddr snap[hotspot::kMaxAclEntries]{};
  taskENTER_CRITICAL(&g_aclMux);
  en = g_acl.enabled();
  count = g_acl.count();
  for (size_t i = 0; i < count; ++i) {
    snap[i] = g_acl.at(i);
  }
  taskEXIT_CRITICAL(&g_aclMux);
  Serial.printf("[acl] enabled=%s count=%u/%u kicks=%lu\n",
                en ? "ON" : "OFF",
                static_cast<unsigned>(count),
                static_cast<unsigned>(hotspot::kMaxAclEntries),
                static_cast<unsigned long>(g_aclKickCount.load()));
  char macBuf[18];
  for (size_t i = 0; i < count; ++i) {
    hotspot::formatMac(snap[i], macBuf, sizeof(macBuf));
    Serial.printf("  [%u] %s\n", static_cast<unsigned>(i + 1U), macBuf);
  }
}

static void handleAclCli(const String& rawArg) {
  String arg = rawArg;
  arg.trim();
  if (arg.length() == 0 || arg == "status") {
    printAclStatus();
    return;
  }
  if (arg == "on") {
    bool ok = false;
    taskENTER_CRITICAL(&g_aclMux);
    ok = g_acl.setEnabled(true);
    taskEXIT_CRITICAL(&g_aclMux);
    if (!ok) {
      Serial.println("[err] Allowlist is empty. Add MACs ('acl add <mac>') or run 'acl lock' first.");
      return;
    }
    if (!saveAclToNvs()) {
      Serial.println("[err] Failed to save ACL state to NVS.");
    }
    Serial.println("[acl] MAC allowlist ENABLED (saved to NVS).");
    enforceAclOnConnectedClients();
    return;
  }
  if (arg == "off") {
    taskENTER_CRITICAL(&g_aclMux);
    g_acl.setEnabled(false);
    taskEXIT_CRITICAL(&g_aclMux);
    if (!saveAclToNvs()) {
      Serial.println("[err] Failed to save ACL state to NVS.");
    }
    Serial.println("[acl] MAC allowlist DISABLED (saved to NVS).");
    return;
  }
  if (arg == "clear") {
    taskENTER_CRITICAL(&g_aclMux);
    g_acl.clear();
    taskEXIT_CRITICAL(&g_aclMux);
    if (!saveAclToNvs()) {
      Serial.println("[err] Failed to save cleared ACL to NVS.");
    }
    Serial.println("[acl] Cleared allowlist and disabled ACL (saved to NVS).");
    return;
  }
  if (arg == "lock") {
    if (!g_apActive.load()) {
      Serial.println("[err] SoftAP is not running.");
      return;
    }
    wifi_sta_list_t staList{};
    if (esp_wifi_ap_get_sta_list(&staList) != ESP_OK || staList.num <= 0) {
      Serial.println("[err] No AP clients connected; refusing to lock empty allowlist.");
      return;
    }
    size_t added = 0;
    size_t skippedFull = 0;
    size_t total = 0;
    bool enabledOk = false;
    taskENTER_CRITICAL(&g_aclMux);
    for (int i = 0; i < staList.num; ++i) {
      const hotspot::MacAddr mac = hotspot::fromRawMac(staList.sta[i].mac);
      bool already = false;
      if (g_acl.add(mac, &already)) {
        if (!already) {
          ++added;
        }
      } else {
        ++skippedFull;
      }
    }
    enabledOk = g_acl.setEnabled(true);
    total = g_acl.count();
    taskEXIT_CRITICAL(&g_aclMux);
    if (!enabledOk) {
      Serial.println("[err] Failed to enable ACL (no valid unicast client MACs found).");
      return;
    }
    if (!saveAclToNvs()) {
      Serial.println("[err] Failed to save locked ACL to NVS.");
    }
    Serial.printf("[acl] Locked %u connected client(s) (+%u new, %u skipped); ACL ENABLED (total=%u).\n",
                  static_cast<unsigned>(staList.num),
                  static_cast<unsigned>(added),
                  static_cast<unsigned>(skippedFull),
                  static_cast<unsigned>(total));
    printAclStatus();
    if (skippedFull > 0U) {
      enforceAclOnConnectedClients();
    }
    return;
  }
  if (arg.startsWith("add ")) {
    String macStr = arg.substring(4);
    macStr.trim();
    hotspot::MacAddr mac{};
    if (!hotspot::parseMac(macStr.c_str(), mac)) {
      Serial.println("[err] Invalid unicast MAC. Example: acl add AA:BB:CC:DD:EE:FF");
      return;
    }
    bool already = false;
    bool ok = false;
    size_t count = 0;
    taskENTER_CRITICAL(&g_aclMux);
    ok = g_acl.add(mac, &already);
    count = g_acl.count();
    taskEXIT_CRITICAL(&g_aclMux);
    if (!ok) {
      Serial.printf("[err] Allowlist full (max %u entries).\n",
                    static_cast<unsigned>(hotspot::kMaxAclEntries));
      return;
    }
    char macBuf[18];
    hotspot::formatMac(mac, macBuf, sizeof(macBuf));
    if (!already && !saveAclToNvs()) {
      Serial.println("[err] Failed to save ACL to NVS.");
    }
    Serial.printf("[acl] %s %s (count=%u/%u)\n",
                  already ? "Already present:" : "Added",
                  macBuf,
                  static_cast<unsigned>(count),
                  static_cast<unsigned>(hotspot::kMaxAclEntries));
    return;
  }
  if (arg.startsWith("del ")) {
    String macStr = arg.substring(4);
    macStr.trim();
    hotspot::MacAddr mac{};
    if (!hotspot::parseMac(macStr.c_str(), mac)) {
      Serial.println("[err] Invalid unicast MAC. Example: acl del AA:BB:CC:DD:EE:FF");
      return;
    }
    bool removed = false;
    bool autoDisabled = false;
    size_t count = 0;
    taskENTER_CRITICAL(&g_aclMux);
    removed = g_acl.remove(mac, &autoDisabled);
    count = g_acl.count();
    taskEXIT_CRITICAL(&g_aclMux);
    if (!removed) {
      Serial.println("[acl] MAC not found in allowlist.");
      return;
    }
    if (!saveAclToNvs()) {
      Serial.println("[err] Failed to save ACL to NVS.");
    }
    char macBuf[18];
    hotspot::formatMac(mac, macBuf, sizeof(macBuf));
    Serial.printf("[acl] Removed %s (count=%u/%u)%s\n",
                  macBuf,
                  static_cast<unsigned>(count),
                  static_cast<unsigned>(hotspot::kMaxAclEntries),
                  autoDisabled ? " — allowlist empty, ACL auto-disabled" : "");
    enforceAclOnConnectedClients();
    return;
  }
  Serial.println("[err] Usage: acl [status|on|off|lock|clear|add <mac>|del <mac>]");
}

static bool isValidTxPowerQdbm(int32_t qdbm) {
  return qdbm == 0 || qdbm == 34 || qdbm == 44 || qdbm == 52 ||
         qdbm == 60 || qdbm == 68 || qdbm == 78;
}

static wifi_power_t effectiveTxPowerEnum() {
  return (g_txPowerQdbm == 0) ? WIFI_POWER_19_5dBm : static_cast<wifi_power_t>(g_txPowerQdbm);
}

static void formatTxPowerDbm(int8_t qdbm, char* buf, size_t len) {
  if (!buf || len == 0) {
    return;
  }
  if (qdbm == 0) {
    std::snprintf(buf, len, "19.5(def)");
  } else {
    std::snprintf(buf, len, "%.1f", static_cast<double>(qdbm) / 4.0);
  }
}

static void applyRadioTuning(bool includeAp) {
  WiFi.setSleep(false);
  if (WiFi.STA.started()) {
    WiFi.STA.bandwidth(WIFI_BW_HT20);
  }
  if (includeAp && WiFi.AP.started()) {
    WiFi.AP.bandwidth(WIFI_BW_HT20);
  }
  if (WiFi.STA.started() || WiFi.AP.started()) {
    WiFi.setTxPower(effectiveTxPowerEnum());
  }
}

static uint32_t currentReconnectBackoffMs() {
  const size_t idx = std::min<size_t>(g_reconnectAttempt, RECONNECT_BACKOFF_COUNT - 1U);
  return RECONNECT_BACKOFF_MS[idx];
}

static void formatStaBssid(char* buf, size_t len) {
  if (!buf || len == 0) {
    return;
  }
  uint8_t mac[6]{};
  if (!WiFi.STA.BSSID(mac)) {
    std::snprintf(buf, len, "00:00:00:00:00:00");
    return;
  }
  std::snprintf(buf, len, "%02X:%02X:%02X:%02X:%02X:%02X",
                mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

static String readPrefOrDefault(const char* key, const char* fallback) {
  if (g_prefs.getType(key) == PT_STR) {
    return g_prefs.getString(key, "");
  }
  return String(fallback);
}

static bool writeNvsString(const char* key, const String& value) {
  return g_prefs.putString(key, value) == value.length();
}

static uint8_t getApClientCount() {
  if (!g_apActive.load()) {
    return 0;
  }
  wifi_sta_list_t staList{};
  if (esp_wifi_ap_get_sta_list(&staList) == ESP_OK) {
    return staList.num;
  }
  return 0;
}

static bool isValidStaPskPass(const String& pass) {
  const size_t len = pass.length();
  if (len == 64U) {
    for (size_t i = 0; i < len; ++i) {
      if (!isxdigit(static_cast<unsigned char>(pass[i]))) {
        return false;
      }
    }
    return true;
  }
  if (len < 8U || len > 63U) {
    return false;
  }
  for (size_t i = 0; i < len; ++i) {
    const unsigned char c = static_cast<unsigned char>(pass[i]);
    if (c < 0x20U || c > 0x7EU) {
      return false;
    }
  }
  return true;
}

static bool isEapStaConfigured() {
  return g_staSsid.length() > 0 && g_eapUser.length() > 0 && g_eapPass.length() > 0;
}

static bool isPskStaConfigured() {
  return !isEapStaConfigured() && g_staSsid.length() > 0 && isValidStaPskPass(g_staPass);
}

static bool hasStaCreds() {
  return isEapStaConfigured() || isPskStaConfigured();
}

static bool isValidApCreds(const String& ssid, const String& pass) {
  return ssid.length() >= 1 && ssid.length() <= 32 && pass.length() >= 8 && pass.length() <= 63;
}

static uint32_t nonZeroMillis() {
  uint32_t m = millis();
  return m == 0 ? 1 : m;
}

static const char* resetReasonToString(esp_reset_reason_t reason) {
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

static void initTaskWatchdog(uint32_t timeoutMs) {
  const esp_task_wdt_config_t cfg = {
      timeoutMs,
      0U,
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

static void feedWatchdog() {
  if (g_wdtEnabled) {
    esp_task_wdt_reset();
  }
}

static bool startOrUpdateSoftAp(int channel, IPAddress dnsServer) {
  if (!isValidApCreds(g_apSsid, g_apPass)) {
    g_apActive.store(WiFi.AP.started());
    Serial.println("[ap] SoftAP disabled: AP_PASS missing/invalid (needs 8..63 chars). Set secrets.h or run 'ap <ssid> <pass>'.");
    return false;
  }
  int clampedChan = (channel >= 1 && channel <= 13) ? channel : 1;
  IPAddress effectiveDns = static_cast<uint32_t>(dnsServer) != 0 ? dnsServer : IPAddress(8, 8, 8, 8);

  // Preserve active SoftAP, DHCPS leases, and NAPT table when channel & AP credentials are unchanged.
  if (g_apActive.load() && WiFi.AP.started() && clampedChan == g_apChannel &&
      g_activeApSsid == g_apSsid && g_activeApPass == g_apPass) {
    if (effectiveDns != g_apDns) {
      esp_netif_t* apNetif = WiFi.AP.netif();
      if (apNetif == nullptr) {
        apNetif = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
      }
      if (apNetif != nullptr) {
        const esp_err_t stopErr = esp_netif_dhcps_stop(apNetif);
        if (stopErr == ESP_OK || stopErr == ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) {
          const bool dnsSetOk = WiFi.AP.dnsIP(0, effectiveDns);
          const esp_err_t startErr = esp_netif_dhcps_start(apNetif);
          if (dnsSetOk &&
              (startErr == ESP_OK || startErr == ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED)) {
            g_apDns = effectiveDns;
            Serial.printf("[ap] Updated SoftAP DNS in-place -> %s (ch=%d preserved)\n",
                          g_apDns.toString().c_str(),
                          g_apChannel);
          }
        }
      }
    }
    applyRadioTuning(true);
    if (g_staConnected.load() && !g_naptEnabled.load()) {
      const bool naptOk = WiFi.AP.enableNAPT(true);
      g_naptEnabled.store(naptOk);
      if (naptOk && !g_staConnected.load()) {
        WiFi.AP.enableNAPT(false);
        g_naptEnabled.store(false);
      }
    }
    return true;
  }

  IPAddress apIp(192, 168, 4, 1);
  IPAddress apMask(255, 255, 255, 0);
  // Start leases at .10 so stale .2 client caches get fresh non-colliding IPs (.10-.20)
  IPAddress apLeaseStart(192, 168, 4, 10);

  if (g_apActive.load() && g_naptEnabled.exchange(false)) {
    WiFi.AP.enableNAPT(false);
  }
  if (WiFi.getMode() != WIFI_AP_STA) {
    WiFi.mode(WIFI_AP_STA);
  }

  if (!WiFi.AP.begin() ||
      !WiFi.AP.config(apIp, apIp, apMask, apLeaseStart, effectiveDns) ||
      !WiFi.AP.create(g_apSsid.c_str(), g_apPass.c_str(), clampedChan, 0, 8) ||
      !WiFi.AP.waitStatusBits(ESP_NETIF_STARTED_BIT, 1000)) {
    g_apActive.store(WiFi.AP.started());
    Serial.println("[ap] Failed to start SoftAP!");
    return false;
  }

  g_apActive.store(true);
  g_apChannel = clampedChan;
  g_apDns = effectiveDns;
  g_activeApSsid = g_apSsid;
  g_activeApPass = g_apPass;
  applyRadioTuning(true);
  Serial.printf(
    "[ap] SoftAP '%s' up at %s ch=%d dns=%s\n",
    g_apSsid.c_str(),
    WiFi.AP.localIP().toString().c_str(),
    g_apChannel,
    g_apDns.toString().c_str()
  );
  return true;
}

static void pollBedsideTof(uint32_t nowMs, bool allowReinit = true);
static void serviceBedsideToggleLoop(uint32_t nowMs);

static void resetStaBeforeConnect() {
  if (g_naptEnabled.exchange(false) && g_apActive.load()) {
    WiFi.AP.enableNAPT(false);
  }
  g_staConnected.store(false);
  g_staConnecting.store(false);
  g_staGotIpEvent.store(false);
  g_staAsyncScanPending = false;

  if (WiFi.STA.started()) {
    esp_wifi_scan_stop();
    WiFi.scanDelete();
    g_suppressNextDisconnect.store(true);
    const esp_err_t discErr = esp_wifi_disconnect();
    if (discErr == ESP_OK) {
      const uint32_t waitStart = millis();
      while (g_suppressNextDisconnect.load() &&
             static_cast<uint32_t>(millis() - waitStart) < 150UL) {
        feedWatchdog();
        pollBedsideTof(millis(), false);
        delay(5);
      }
    }
    g_suppressNextDisconnect.store(false);
    WiFi.STA._setStatus(WL_DISCONNECTED);
  }
  esp_wifi_sta_enterprise_disable();
  g_staConnected.store(false);
  g_staConnecting.store(false);
  g_staGotIpEvent.store(false);
  if (hasStaCreds() && g_staDownSinceMs.load() == 0) {
    g_staDownSinceMs.store(nonZeroMillis());
  }
}

static bool extractStrongestBssidFromScan(int16_t n,
                                          const String& targetSsid,
                                          int32_t& outChannel,
                                          uint8_t outBssid[6],
                                          int32_t& outRssi,
                                          const uint8_t* excludeBssid = nullptr) {
  outChannel = 0;
  outRssi = -1000;
  std::memset(outBssid, 0, 6);
  if (n <= 0) {
    WiFi.scanDelete();
    return false;
  }
  const int limit = std::min<int>(static_cast<int>(n), 255);
  int bestIdx = -1;
  int32_t bestRssi = -1000;
  uint8_t bestMac[6]{};
  for (int i = 0; i < limit; ++i) {
    const uint8_t uIdx = static_cast<uint8_t>(i);
    if (WiFi.SSID(uIdx) != targetSsid) {
      continue;
    }
    const int32_t ch = WiFi.channel(uIdx);
    if (ch < 1 || ch > 13) {
      continue;
    }
    uint8_t candMac[6]{};
    if (!WiFi.BSSID(uIdx, candMac)) {
      continue;
    }
    if (excludeBssid != nullptr && std::memcmp(candMac, excludeBssid, 6) == 0) {
      continue;
    }
    const int32_t r = WiFi.RSSI(uIdx);
    if (bestIdx < 0 || r > bestRssi) {
      bestIdx = i;
      bestRssi = r;
      std::memcpy(bestMac, candMac, 6);
    }
  }
  bool ok = false;
  if (bestIdx >= 0) {
    outChannel = WiFi.channel(static_cast<uint8_t>(bestIdx));
    outRssi = bestRssi;
    std::memcpy(outBssid, bestMac, 6);
    ok = true;
  }
  WiFi.scanDelete();
  return ok;
}

static void launchStaEapConnect(StaConnectMode mode,
                                bool pinned,
                                int32_t bestChan,
                                const uint8_t* bestBssid,
                                int32_t bestRssi) {
  const String& identity = g_eapId.length() > 0 ? g_eapId : g_eapUser;
  const bool useFastScan = (!pinned && getApClientCount() > 0);
  WiFi.STA.begin();
  WiFi.setScanMethod(useFastScan ? WIFI_FAST_SCAN : WIFI_ALL_CHANNEL_SCAN);
  WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
  applyRadioTuning(false);

  g_connectStartMs.store(nonZeroMillis());
  g_staConnecting.store(true);
  g_lastReconnectAttemptMs = millis();

  bool connectOk = WiFi.STA.begin();
  if (connectOk) {
    const bool useEap = isEapStaConfigured();
    if (!useEap) {
      esp_wifi_sta_enterprise_disable();
    }
    if (pinned && bestBssid != nullptr && bestChan >= 1 && bestChan <= 13) {
      const char* modeLabel =
          (mode == StaConnectMode::FailoverBssid)
              ? "Failover AP"
              : ((mode == StaConnectMode::FastCachedOrDirect) ? "Cached AP" : "Best AP");
      Serial.printf(
        "[wifi] %s for '%s' (%s): bssid=%02X:%02X:%02X:%02X:%02X:%02X ch=%ld rssi=%ld\n",
        modeLabel,
        g_staSsid.c_str(),
        useEap ? "WPA2-Enterprise" : "WPA2-PSK",
        bestBssid[0], bestBssid[1], bestBssid[2],
        bestBssid[3], bestBssid[4], bestBssid[5],
        static_cast<long>(bestChan),
        static_cast<long>(bestRssi)
      );
      if (useEap) {
        connectOk = WiFi.STA.connect(
          g_staSsid.c_str(),
          WPA2_AUTH_PEAP,
          identity.c_str(),
          g_eapUser.c_str(),
          g_eapPass.c_str(),
          nullptr,
          nullptr,
          nullptr,
          -1,
          bestChan,
          bestBssid,
          true
        );
      } else {
        connectOk = WiFi.STA.connect(
          g_staSsid.c_str(),
          g_staPass.c_str(),
          bestChan,
          bestBssid,
          true
        );
      }
    } else if (useEap) {
      connectOk = WiFi.STA.connect(
        g_staSsid.c_str(),
        WPA2_AUTH_PEAP,
        identity.c_str(),
        g_eapUser.c_str(),
        g_eapPass.c_str()
      );
    } else {
      connectOk = WiFi.STA.connect(
        g_staSsid.c_str(),
        g_staPass.c_str()
      );
    }
  }
  if (!connectOk) {
    if (g_staDownSinceMs.load() == 0) {
      g_staDownSinceMs.store(nonZeroMillis());
    }
    resetStaBeforeConnect();
    Serial.println("[wifi] WiFi.STA.connect() failed; reset STA state.");
  }
}

static void serviceAsyncStaConnectScan() {
  if (!g_staAsyncScanPending) {
    return;
  }
  if (g_staConnected.load() || g_staGotIpEvent.load()) {
    g_staAsyncScanPending = false;
    WiFi.scanDelete();
    return;
  }
  const int16_t n = WiFi.scanComplete();
  if (n == WIFI_SCAN_RUNNING) {
    if (static_cast<uint32_t>(millis() - g_staAsyncScanStartMs) >= kAsyncStaScanTimeoutMs) {
      g_staAsyncScanPending = false;
      esp_wifi_scan_stop();
      WiFi.scanDelete();
      Serial.println("[wifi] Async AP scan timed out; falling back to direct STA connect.");
      launchStaEapConnect(StaConnectMode::Wildcard, false, 0, nullptr, -1000);
    }
    return;
  }
  g_staAsyncScanPending = false;
  int32_t bestChan = 0;
  int32_t bestRssi = -1000;
  uint8_t bestBssid[6]{};
  bool pinned = false;
  if (g_staPendingMode == StaConnectMode::BestBssid) {
    pinned = extractStrongestBssidFromScan(
        n, g_staSsid, bestChan, bestBssid, bestRssi, nullptr);
    if (pinned) {
      std::memcpy(g_lastPinnedBssid, bestBssid, 6);
      g_hasLastPinnedBssid = true;
    } else if (n == 0 && g_apActive.load()) {
      // Directed 13-channel async scan cleanly confirmed 0 APs for g_staSsid; avoid triggering a
      // redundant back-to-back 13-channel internal esp_wifi_connect() scan while serving SoftAP.
      if (g_staDownSinceMs.load() == 0) {
        g_staDownSinceMs.store(nonZeroMillis());
      }
      g_lastReconnectAttemptMs = millis();
      return;
    }
  } else if (g_staPendingMode == StaConnectMode::FailoverBssid) {
    pinned = extractStrongestBssidFromScan(
        n, g_staSsid, bestChan, bestBssid, bestRssi, g_lastPinnedBssid);
    g_hasLastPinnedBssid = false;
  } else {
    WiFi.scanDelete();
  }
  launchStaEapConnect(g_staPendingMode, pinned, bestChan, bestBssid, bestRssi);
}

static void connectSta(bool force = false) {
  if (!hasStaCreds()) {
    Serial.println("[wifi] No upstream Wi-Fi creds configured. Type 'set <user> <pass>' (WPA2-Enterprise) or 'setpsk <pass>' (Home WPA2-PSK).");
    return;
  }
  if (!force && (g_staConnected.load() || g_staGotIpEvent.load() || g_staAsyncScanPending)) {
    return;
  }
  if (!force && g_staConnecting.load()) {
    const uint32_t started = g_connectStartMs.load();
    const uint32_t now = millis();
    if (static_cast<int32_t>(now - started) < static_cast<int32_t>(CONNECT_TIMEOUT_MS)) {
      return;
    }
    Serial.println("[wifi] Previous STA handshake timed out; retrying...");
    if (g_staConnected.load() || g_staGotIpEvent.load()) {
      return;
    }
  }

  // Always reset pending STA/EAP driver state before scanning & re-connecting so WiFi.STA.connect()
  // cannot wedge on stale WL_CONNECT_FAILED after a mid-handshake drop.
  if (!force && (g_staConnected.load() || g_staGotIpEvent.load())) {
    return;
  }
  resetStaBeforeConnect();

  StaConnectMode mode = StaConnectMode::BestBssid;
  if (force) {
    g_reconnectAttempt = 0;
    g_modeCycle = 0;
    g_hasLastPinnedBssid = false;
    g_hasCachedGoodBssid = false;
    mode = StaConnectMode::BestBssid;
    g_modeCycle = 1U;
  } else {
    if (g_reconnectAttempt + 1U < RECONNECT_BACKOFF_COUNT) {
      ++g_reconnectAttempt;
    }
    const uint8_t cycle = g_modeCycle;
    g_modeCycle = static_cast<uint8_t>((g_modeCycle + 1U) % 5U);
    if (cycle == 0U) {
      mode = StaConnectMode::FastCachedOrDirect;
    } else if (cycle == 1U || cycle == 2U) {
      mode = StaConnectMode::BestBssid;
    } else if (cycle == 3U && g_hasLastPinnedBssid) {
      mode = StaConnectMode::FailoverBssid;
    } else {
      g_hasLastPinnedBssid = false;
      mode = StaConnectMode::Wildcard;
    }
  }

  if (isEapStaConfigured()) {
    Serial.printf("[wifi] Connecting STA to '%s' as '%s' (WPA2-Enterprise)...\n",
                  g_staSsid.c_str(), g_eapUser.c_str());
  } else {
    Serial.printf("[wifi] Connecting STA to '%s' (WPA2-PSK)...\n", g_staSsid.c_str());
  }

  // 1) Try cached known-good BSSID or fast direct connect first (0ms SoftAP blackout!)
  if (mode == StaConnectMode::FastCachedOrDirect) {
    if (g_hasCachedGoodBssid && g_cachedGoodChannel >= 1 && g_cachedGoodChannel <= 13) {
      launchStaEapConnect(mode, true, g_cachedGoodChannel, g_cachedGoodBssid, 0);
    } else {
      launchStaEapConnect(mode, false, 0, nullptr, -1000);
    }
    return;
  }
  if (mode == StaConnectMode::Wildcard) {
    launchStaEapConnect(mode, false, 0, nullptr, -1000);
    return;
  }

  // 2) Throttle 13-channel scans when SoftAP has active clients to prevent LAN blackouts
  const bool apHasClients = (getApClientCount() > 0U);
  const uint32_t scanNow = millis();
  if (!force && apHasClients && g_staScanThrottleActive &&
      static_cast<uint32_t>(scanNow - g_lastFullStaScanMs) < kMinFullScanGapWithApClientsMs) {
    launchStaEapConnect(StaConnectMode::FastCachedOrDirect, false, 0, nullptr, -1000);
    return;
  }

  // 3) Launch non-blocking async scan polled in loop() via serviceAsyncStaConnectScan()
  WiFi.STA.begin();
  applyRadioTuning(false);
  const uint32_t dwellMs = apHasClients ? 75UL : 120UL;
  WiFi.setScanActiveMinTime(apHasClients ? 30UL : 50UL);
  const uint32_t attemptMs = millis();
  g_lastFullStaScanMs = attemptMs;
  g_staScanThrottleActive = true;
  const int16_t rc =
      WiFi.scanNetworks(true, true, false, dwellMs, 0, g_staSsid.c_str());
  if (rc == WIFI_SCAN_RUNNING) {
    g_staAsyncScanPending = true;
    g_staAsyncScanStartMs = attemptMs;
    g_staPendingMode = mode;
    g_lastReconnectAttemptMs = attemptMs;
    return;
  }
  if (rc >= 0) {
    g_staPendingMode = mode;
    g_staAsyncScanPending = true;
    serviceAsyncStaConnectScan();
    return;
  }
  WiFi.scanDelete();
  launchStaEapConnect(StaConnectMode::Wildcard, false, 0, nullptr, -1000);
}

static void markStaDownFromEvent() {
  g_staConnected.store(false);
  g_staConnecting.store(false);
  g_staGotIpEvent.store(false);
  g_staDisconnectedEvent.store(true);
  if (g_staDownSinceMs.load() == 0) {
    g_staDownSinceMs.store(nonZeroMillis());
  }
}

static void onEvent(arduino_event_id_t event, arduino_event_info_t info) {
  switch (event) {
    case ARDUINO_EVENT_WIFI_STA_CONNECTED:
      if (!g_staConnected.load()) {
        g_connectStartMs.store(nonZeroMillis());
        g_staConnecting.store(true);
      }
      break;

    case ARDUINO_EVENT_WIFI_STA_GOT_IP: {
      g_staConnected.store(true);
      g_staConnecting.store(false);
      g_staDownSinceMs.store(0);
      g_staGotIpEvent.store(true);
      char bssidBuf[18];
      formatStaBssid(bssidBuf, sizeof(bssidBuf));
      Serial.printf(
        "[sta] GOT IP %s gw=%s dns=%s ch=%d rssi=%d bssid=%s\n",
        WiFi.localIP().toString().c_str(),
        WiFi.gatewayIP().toString().c_str(),
        WiFi.dnsIP(0).toString().c_str(),
        static_cast<int>(WiFi.channel()),
        WiFi.RSSI(),
        bssidBuf
      );
      break;
    }

    case ARDUINO_EVENT_WIFI_STA_LOST_IP:
      markStaDownFromEvent();
      Serial.printf("[sta] Lost IP (event=%d)\n", static_cast<int>(event));
      break;

    case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
      if (info.wifi_sta_disconnected.reason == WIFI_REASON_ASSOC_LEAVE &&
          g_suppressNextDisconnect.exchange(false)) {
        g_staConnected.store(false);
        g_staConnecting.store(false);
        g_staGotIpEvent.store(false);
        Serial.println("[sta] Disconnected (intentional reconnect)");
        break;
      }
      g_lastDisconnectReason.store(info.wifi_sta_disconnected.reason);
      markStaDownFromEvent();
      Serial.printf(
        "[sta] Disconnected (event=%d reason=%u)\n",
        static_cast<int>(event),
        static_cast<unsigned>(info.wifi_sta_disconnected.reason)
      );
      break;

    case ARDUINO_EVENT_WIFI_AP_STAIPASSIGNED: {
      const uint8_t* m = info.wifi_ap_staipassigned.mac;
      IPAddress clientIp(info.wifi_ap_staipassigned.ip.addr);
      if (!isMacAllowedThreadSafe(m)) {
        g_aclSweepPending.store(true);
        Serial.printf(
          "[acl] Unauthorized MAC %02x:%02x:%02x:%02x:%02x:%02x requested IP %s; scheduling kick\n",
          m[0], m[1], m[2], m[3], m[4], m[5],
          clientIp.toString().c_str()
        );
        break;
      }
      bool hasTargetMac = false;
      bool isTargetNotifier = false;
      taskENTER_CRITICAL(&g_aclMux);
      hasTargetMac = g_tofHasTargetMac;
      isTargetNotifier = g_tofHasTargetMac && (std::memcmp(m, g_tofTargetMac, 6U) == 0);
      taskEXIT_CRITICAL(&g_aclMux);
      if (isTargetNotifier) {
        g_tofTargetJoinEpoch.fetch_add(1U, std::memory_order_relaxed);
        g_hasTofLanProbed.store(false);
        if (info.wifi_ap_staipassigned.ip.addr != 0U) {
          g_cachedNotifierIpRaw.store(info.wifi_ap_staipassigned.ip.addr);
        }
      } else if (!hasTargetMac) {
        g_tofTargetJoinEpoch.fetch_add(1U, std::memory_order_relaxed);
        g_hasTofLanProbed.store(false);
      } else if (info.wifi_ap_staipassigned.ip.addr != 0U) {
        uint32_t staleIp = info.wifi_ap_staipassigned.ip.addr;
        (void)g_cachedNotifierIpRaw.compare_exchange_strong(staleIp, 0U);
      }
      if (g_serialUnlocked.load()) {
        Serial.printf(
          "[ap] Assigned %s -> %02x:%02x:%02x:%02x:%02x:%02x\n",
          clientIp.toString().c_str(),
          m[0], m[1], m[2], m[3], m[4], m[5]
        );
      }
      break;
    }

    case ARDUINO_EVENT_WIFI_AP_STACONNECTED: {
      const uint8_t* m = info.wifi_ap_staconnected.mac;
      const uint16_t aid = info.wifi_ap_staconnected.aid;
      if (!isMacAllowedThreadSafe(m)) {
        char macBuf[18];
        hotspot::formatMacRaw(m, macBuf, sizeof(macBuf));
        g_aclSweepPending.store(true);
        if (aid != 0 && esp_wifi_deauth_sta(aid) == ESP_OK) {
          g_aclKickCount.fetch_add(1);
          Serial.printf(
            "[acl] Blocked unauthorized MAC %s (aid=%u)\n",
            macBuf,
            static_cast<unsigned>(aid)
          );
        } else {
          Serial.printf(
            "[acl] Unauthorized MAC %s (aid=%u); sweep scheduled\n",
            macBuf,
            static_cast<unsigned>(aid)
          );
        }
        break;
      }
      bool hasTargetMac = false;
      bool isTargetNotifier = false;
      taskENTER_CRITICAL(&g_aclMux);
      hasTargetMac = g_tofHasTargetMac;
      isTargetNotifier = g_tofHasTargetMac && (std::memcmp(m, g_tofTargetMac, 6U) == 0);
      taskEXIT_CRITICAL(&g_aclMux);
      if (isTargetNotifier || !hasTargetMac) {
        g_tofTargetJoinEpoch.fetch_add(1U, std::memory_order_relaxed);
        g_hasTofLanProbed.store(false);
      }
      Serial.printf("[ap] Client joined (total=%u)\n", getApClientCount());
      break;
    }

    case ARDUINO_EVENT_WIFI_AP_STADISCONNECTED: {
      const uint8_t* m = info.wifi_ap_stadisconnected.mac;
      bool isTargetNotifier = false;
      taskENTER_CRITICAL(&g_aclMux);
      isTargetNotifier = g_tofHasTargetMac && (std::memcmp(m, g_tofTargetMac, 6U) == 0);
      taskEXIT_CRITICAL(&g_aclMux);
      if (isTargetNotifier) {
        g_cachedNotifierIpRaw.store(0U);
        g_tofTargetJoinEpoch.fetch_add(1U, std::memory_order_relaxed);
        g_hasTofLanProbed.store(false);
      }
      Serial.printf("[ap] Client left (total=%u)\n", getApClientCount());
      break;
    }

    default:
      break;
  }
}

static void handleStaGotIpInLoop() {
  if (!g_staConnected.load()) {
    return;
  }
  g_staAsyncScanPending = false;
  g_reconnectAttempt = 0;
  g_modeCycle = 0;
  g_hasLastPinnedBssid = false;
  uint8_t activeBssid[6]{};
  const int32_t activeChan = WiFi.channel();
  if (WiFi.STA.BSSID(activeBssid) && activeChan >= 1 && activeChan <= 13) {
    std::memcpy(g_cachedGoodBssid, activeBssid, 6);
    g_cachedGoodChannel = activeChan;
    g_hasCachedGoodBssid = true;
  }
  WiFi.STA.setDefault();

  IPAddress upstreamDns = WiFi.dnsIP(0);
  if (static_cast<uint32_t>(upstreamDns) == 0) {
    upstreamDns = IPAddress(8, 8, 8, 8);
  }
  int staChan = WiFi.channel();
  if (staChan < 1 || staChan > 13) {
    staChan = g_apChannel;
  }

  if (isValidApCreds(g_apSsid, g_apPass) &&
      (!g_apActive.load() || g_apDns != upstreamDns || g_apChannel != staChan)) {
    startOrUpdateSoftAp(staChan, upstreamDns);
    WiFi.STA.setDefault();
  }
  const bool apUp = g_apActive.load();
  applyRadioTuning(apUp);

  bool naptOk = g_naptEnabled.load();
  if (!naptOk && apUp) {
    naptOk = WiFi.AP.enableNAPT(true);
    g_naptEnabled.store(naptOk);
    if (naptOk && !g_staConnected.load()) {
      WiFi.AP.enableNAPT(false);
      g_naptEnabled.store(false);
      naptOk = false;
    }
  }
  Serial.printf(
    "[nat] AP '%s' ch=%d dns=%s default_sta=%d napt=%s\n",
    g_apSsid.c_str(),
    g_apChannel,
    g_apDns.toString().c_str(),
    WiFi.STA.isDefault() ? 1 : 0,
    naptOk ? "ON" : "OFF"
  );
}

static bool parseTwoArgs(const String& line, size_t cmdLen, String& arg1, String& arg2) {
  size_t len = line.length();
  size_t i = cmdLen;
  while (i < len && isspace(static_cast<unsigned char>(line[i]))) {
    ++i;
  }
  if (i >= len) {
    return false;
  }
  size_t start1 = i;
  while (i < len && !isspace(static_cast<unsigned char>(line[i]))) {
    ++i;
  }
  arg1 = line.substring(start1, i);
  while (i < len && isspace(static_cast<unsigned char>(line[i]))) {
    ++i;
  }
  if (i >= len) {
    return false;
  }
  arg2 = line.substring(i);
  return arg1.length() > 0 && arg2.length() > 0;
}

static void printHelp() {
  Serial.println(
    "Commands:\n"
    "  help                               Show commands\n"
    "  status                             Show STA/AP/NAPT/DNS/RF/heap status (never prints passwords)\n"
    "  netcheck                           Test upstream DNS + TCP:443 to Tuya & 1.1.1.1 from ESP\n"
    "  scan                               Scan 2.4GHz APs sorted by strongest RSSI (top 15)\n"
    "  txpower <8.5|11|13|15|17|19.5|default>\n"
    "                                     Set & save TX power dBm to NVS\n"
    "  clients                            List AP client MACs\n"
    "  acl [status|on|off|lock|clear|add <mac>|del <mac>]\n"
    "                                     Manage SoftAP MAC allowlist (saved to NVS)\n"
    "  tof [status|grid|on|off|test [strip]|strip|reinit|token <tok>|ip <ipv4>|mac <mac>]\n"
    "                                     Bedside VL53L5CX wave (bulb) & 0.55s palm hold (strip) control (SDA=6, SCL=7)\n"
    "  unlock <master_pass>               Unlock serial CLI (auto-relocks after 5m idle)\n"
    "  lock                               Immediately lock serial CLI\n"
    "  setmaster <pass>                   Set/rotate serial master password (8..64 chars, salted SHA-256)\n"
    "  clearmaster                        Remove serial master password\n"
    "  set <user> <pass>                  Save WPA2-Enterprise EAP creds (<=64 chars) to NVS and connect\n"
    "  setpsk <pass>                      Save Home 2.4GHz WPA2-PSK password (8..64 chars) to NVS and connect\n"
    "  ssid <upstream_ssid>               Save upstream SSID (1-32 chars) to NVS and reconnect\n"
    "  ap <ssid> <pass>                   Save SoftAP SSID/password (pass 8-63 chars) and reboot\n"
    "  clear                              Erase saved NVS credentials and reboot\n"
    "  reboot                             Restart board"
  );
}

static void printStatus() {
  const bool staUp = g_staConnected.load();
  const bool apUp = g_apActive.load();
  char bssidBuf[18] = "00:00:00:00:00:00";
  if (staUp) {
    formatStaBssid(bssidBuf, sizeof(bssidBuf));
  }
  char txBuf[16];
  formatTxPowerDbm(g_txPowerQdbm, txBuf, sizeof(txBuf));
  size_t aclCount = 0;
  const bool aclEn = isAclEnabledThreadSafe(&aclCount);
  Serial.printf(
    "[status] sta_ssid='%s' creds=%s sta_ok=%s ip=%s rssi=%d bssid=%s default_sta=%d | "
    "ap_ssid='%s' ap_up=%s ap_ip=%s ch=%d ap_dns=%s napt=%s clients=%u acl=%s(%u) kicks=%lu auth=%s | "
    "tof=%s(%s,waves=%lu,strip=%lu) tx_dbm=%s last_disc=%u reset=%s wdt=%s free_heap=%lu\n",
    g_staSsid.c_str(),
    isEapStaConfigured() ? "EAP" : (isPskStaConfigured() ? "PSK" : "MISSING"),
    staUp ? "YES" : "NO",
    staUp ? WiFi.localIP().toString().c_str() : "0.0.0.0",
    staUp ? WiFi.RSSI() : 0,
    bssidBuf,
    WiFi.STA.isDefault() ? 1 : 0,
    g_apSsid.c_str(),
    apUp ? "YES" : "NO",
    apUp ? WiFi.AP.localIP().toString().c_str() : "0.0.0.0",
    g_apChannel,
    g_apDns.toString().c_str(),
    g_naptEnabled.load() ? "ON" : "OFF",
    getApClientCount(),
    aclEn ? "ON" : "OFF",
    static_cast<unsigned>(aclCount),
    static_cast<unsigned long>(g_aclKickCount.load()),
    g_serialAuth.isConfigured() ? (g_serialAuth.isUnlockedPeek(millis()) ? "UNLOCKED" : "LOCKED") : "UNSET",
    g_tofReady ? (g_tofEnabled ? "ON" : "PAUSED") : "OFF",
    hotspot::WaveGestureDetector::stateToString(g_waveDetector.state()),
    static_cast<unsigned long>(g_bulbWebhook.deliveredCount),
    static_cast<unsigned long>(g_stripWebhook.deliveredCount),
    txBuf,
    static_cast<unsigned>(g_lastDisconnectReason.load()),
    resetReasonToString(g_resetReason),
    g_wdtEnabled ? "ON" : "OFF",
    static_cast<unsigned long>(ESP.getFreeHeap())
  );
}

static void runWifiScan() {
  feedWatchdog();
  if (g_staAsyncScanPending) {
    g_staAsyncScanPending = false;
    esp_wifi_scan_stop();
    WiFi.scanDelete();
  }
  WiFi.setScanActiveMinTime(50UL);
  const int16_t startRc = WiFi.scanNetworks(true, false, false, 120);
  int16_t n = startRc;
  if (startRc == WIFI_SCAN_RUNNING) {
    const uint32_t deadline = millis() + 8000UL;
    while (static_cast<int32_t>(millis() - deadline) < 0) {
      feedWatchdog();
      const uint32_t tickNow = millis();
      pollBedsideTof(tickNow, false);
      serviceBedsideToggleLoop(tickNow);
      n = WiFi.scanComplete();
      if (n != WIFI_SCAN_RUNNING) {
        break;
      }
      delay(5);
    }
    if (n == WIFI_SCAN_RUNNING) {
      esp_wifi_scan_stop();
      n = WIFI_SCAN_FAILED;
    }
  }
  feedWatchdog();
  if (n < 0) {
    Serial.printf("[scan] Wi-Fi scan failed (err=%d).\n", static_cast<int>(n));
    WiFi.scanDelete();
    return;
  }
  const int count = std::min<int>(static_cast<int>(n), 128);
  const int toShow = std::min<int>(count, 15);
  bool picked[128]{};
  Serial.printf("[scan] Found %d APs (showing top %d by RSSI):\n", static_cast<int>(n), toShow);
  for (int outIdx = 0; outIdx < toShow; ++outIdx) {
    int bestIdx = -1;
    int32_t bestRssi = -1000;
    for (int i = 0; i < count; ++i) {
      if (picked[i]) {
        continue;
      }
      const int32_t r = WiFi.RSSI(static_cast<uint8_t>(i));
      if (bestIdx < 0 || r > bestRssi) {
        bestIdx = i;
        bestRssi = r;
      }
    }
    if (bestIdx < 0) {
      break;
    }
    picked[bestIdx] = true;
    const uint8_t uIdx = static_cast<uint8_t>(bestIdx);
    Serial.printf(
      "[scan] [%d] rssi=%d ch=%d bssid=%s ssid='%s'\n",
      outIdx + 1,
      static_cast<int>(WiFi.RSSI(uIdx)),
      static_cast<int>(WiFi.channel(uIdx)),
      WiFi.BSSIDstr(uIdx).c_str(),
      WiFi.SSID(uIdx).c_str()
    );
  }
  WiFi.scanDelete();
}

static bool parseTxPowerArg(const String& raw, int8_t& outQdbm) {
  String s = raw;
  s.trim();
  s.toLowerCase();
  if (s == "default") {
    outQdbm = 0;
    return true;
  }
  if (s == "8.5") {
    outQdbm = 34;
    return true;
  }
  if (s == "11") {
    outQdbm = 44;
    return true;
  }
  if (s == "13") {
    outQdbm = 52;
    return true;
  }
  if (s == "15") {
    outQdbm = 60;
    return true;
  }
  if (s == "17") {
    outQdbm = 68;
    return true;
  }
  if (s == "19.5") {
    outQdbm = 78;
    return true;
  }
  return false;
}

static void runNetCheck() {
  if (!g_staConnected.load()) {
    Serial.println("[netcheck] STA is not connected yet.");
    return;
  }
  feedWatchdog();
  pollBedsideTof(millis(), false);
  serviceBedsideToggleLoop(millis());
  IPAddress resolved(0, 0, 0, 0);
  bool dnsOk = WiFi.hostByName("a1.tuyain.com", resolved) == 1 && static_cast<uint32_t>(resolved) != 0;
  feedWatchdog();
  pollBedsideTof(millis(), false);
  serviceBedsideToggleLoop(millis());
  WiFiClient client;
  bool tuya443 = false;
  if (dnsOk) {
    tuya443 = client.connect(resolved, 443, 1500);
    client.stop();
  }
  feedWatchdog();
  pollBedsideTof(millis(), false);
  serviceBedsideToggleLoop(millis());
  bool cf443 = client.connect(IPAddress(1, 1, 1, 1), 443, 1500);
  client.stop();
  feedWatchdog();
  pollBedsideTof(millis(), false);
  serviceBedsideToggleLoop(millis());
  Serial.printf(
    "[netcheck] dns_ok=%d tuya_ip=%s tuya_443=%s cf_443=%s default_sta=%d ap_dns=%s\n",
    dnsOk ? 1 : 0,
    resolved.toString().c_str(),
    tuya443 ? "OK" : "FAIL",
    cf443 ? "OK" : "FAIL",
    WiFi.STA.isDefault() ? 1 : 0,
    g_apDns.toString().c_str()
  );
}

static void printClients() {
  if (!g_apActive.load()) {
    Serial.println("[clients] SoftAP is not running.");
    return;
  }
  wifi_sta_list_t staList{};
  if (esp_wifi_ap_get_sta_list(&staList) != ESP_OK) {
    Serial.println("[clients] Failed to query AP station list.");
    return;
  }
  Serial.printf("[clients] Connected: %d\n", staList.num);
  for (int i = 0; i < staList.num; ++i) {
    const uint8_t* m = staList.sta[i].mac;
    const bool allowed = isMacAllowedThreadSafe(m);
    Serial.printf("  [%d] %02x:%02x:%02x:%02x:%02x:%02x rssi=%d [%s]\n",
                  i + 1, m[0], m[1], m[2], m[3], m[4], m[5], staList.sta[i].rssi,
                  allowed ? "ALLOW" : "BLOCK");
  }
}

static bool isSoftApLanIpv4(const IPAddress& ip) {
  const uint32_t raw = static_cast<uint32_t>(ip);
  if (raw == 0U || ip[0] != 192U || ip[1] != 168U || ip[2] != 4U || ip[3] <= 1U || ip[3] == 255U) {
    return false;
  }
  return true;
}

static bool getTargetMacThreadSafe(uint8_t outMac[6]) {
  taskENTER_CRITICAL(&g_aclMux);
  const bool has = g_tofHasTargetMac;
  if (has) {
    std::memcpy(outMac, g_tofTargetMac, 6U);
  }
  taskEXIT_CRITICAL(&g_aclMux);
  return has;
}

static bool isTargetMacAssociatedOnAp() {
  if (!g_apActive.load()) {
    return false;
  }
  uint8_t targetMac[6]{};
  if (!getTargetMacThreadSafe(targetMac)) {
    return true;  // No MAC filter configured: allow IP fallback attempt
  }
  wifi_sta_list_t staList{};
  if (esp_wifi_ap_get_sta_list(&staList) != ESP_OK) {
    return true;
  }
  for (int i = 0; i < staList.num; ++i) {
    if (std::memcmp(staList.sta[i].mac, targetMac, 6U) == 0) {
      return true;
    }
  }
  return false;
}

static IPAddress resolveNotifierIp() {
  uint8_t targetMac[6]{};
  const bool hasMac = getTargetMacThreadSafe(targetMac);
  if (g_apActive.load() && hasMac) {
    esp_netif_t* apNetif = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    if (apNetif != nullptr) {
      esp_netif_pair_mac_ip_t pair{};
      std::memcpy(pair.mac, targetMac, 6U);
      if (esp_netif_dhcps_get_clients_by_mac(apNetif, 1, &pair) == ESP_OK && pair.ip.addr != 0U) {
        IPAddress resolved(pair.ip.addr);
        if (isSoftApLanIpv4(resolved)) {
          g_cachedNotifierIpRaw.store(pair.ip.addr);
          return resolved;
        }
      }
      std::memset(&pair.ip, 0, sizeof(pair.ip));
      if (esp_netif_arp_get_client_by_mac(apNetif, &pair) == ESP_OK && pair.ip.addr != 0U) {
        IPAddress resolved(pair.ip.addr);
        if (isSoftApLanIpv4(resolved)) {
          g_cachedNotifierIpRaw.store(pair.ip.addr);
          return resolved;
        }
      }
    }
  }
  if (g_apActive.load()) {
    const uint32_t cachedRaw = g_cachedNotifierIpRaw.load();
    if (cachedRaw != 0U) {
      IPAddress cached(cachedRaw);
      if (isSoftApLanIpv4(cached)) {
        return cached;
      }
    }
  }
  IPAddress fallback;
  if (fallback.fromString(g_tofTargetIp) && isSoftApLanIpv4(fallback)) {
    return fallback;
  }
  return IPAddress(0, 0, 0, 0);
}

static bool isValidHttpToken(const String& tok) {
  if (tok.length() == 0 || tok.length() > 128) {
    return false;
  }
  for (size_t i = 0; i < tok.length(); ++i) {
    const unsigned char c = static_cast<unsigned char>(tok[i]);
    if (c < 0x21U || c > 0x7EU) {
      return false;
    }
  }
  return true;
}

static void pollBedsideTof(uint32_t nowMs, bool allowReinit);

static bool connectTcpSliced(WiFiClient& outClient,
                             const IPAddress& ip,
                             uint16_t port,
                             uint32_t timeoutMs,
                             uint32_t ioTimeoutMs,
                             bool abortIfBulbPending = false,
                             bool* outPreempted = nullptr) {
  if (outPreempted != nullptr) {
    *outPreempted = false;
  }
  outClient.stop();
  if (static_cast<uint32_t>(ip) == 0U) {
    return false;
  }
  struct sockaddr_in serveraddr{};
  serveraddr.sin_family = AF_INET;
  serveraddr.sin_addr.s_addr = static_cast<uint32_t>(ip);
  serveraddr.sin_port = htons(port);

  const int sockfd = socket(AF_INET, SOCK_STREAM, 0);
  if (sockfd < 0) {
    return false;
  }
  const int origFlags = fcntl(sockfd, F_GETFL, 0);
  if (origFlags < 0 || fcntl(sockfd, F_SETFL, origFlags | O_NONBLOCK) < 0) {
    ::close(sockfd);
    return false;
  }

  const int connRc =
      lwip_connect(sockfd, reinterpret_cast<struct sockaddr*>(&serveraddr), sizeof(serveraddr));
  if (connRc < 0 && errno != EINPROGRESS) {
    ::close(sockfd);
    return false;
  }

  if (connRc != 0) {
    const uint32_t startMs = millis();
    bool connectedOk = false;
    while (true) {
      feedWatchdog();
      pollBedsideTof(millis(), false);
      if (abortIfBulbPending && g_bulbWebhook.loop.hasPending()) {
        if (outPreempted != nullptr) {
          *outPreempted = true;
        }
        ::close(sockfd);
        return false;
      }
      const uint32_t elapsed = static_cast<uint32_t>(millis() - startMs);
      if (elapsed >= timeoutMs) {
        break;
      }
      const uint32_t sliceMs = std::min<uint32_t>(kTcpConnectSliceMs, timeoutMs - elapsed);
      fd_set wfds;
      FD_ZERO(&wfds);
      FD_SET(sockfd, &wfds);
      struct timeval tv{};
      tv.tv_sec = static_cast<time_t>(sliceMs / 1000UL);
      tv.tv_usec = static_cast<suseconds_t>((sliceMs % 1000UL) * 1000UL);
      const int sel = select(sockfd + 1, nullptr, &wfds, nullptr, &tv);
      if (sel < 0) {
        if (errno == EINTR) {
          continue;
        }
        ::close(sockfd);
        return false;
      }
      if (sel > 0) {
        int sockerr = 0;
        socklen_t errLen = static_cast<socklen_t>(sizeof(sockerr));
        if (getsockopt(sockfd, SOL_SOCKET, SO_ERROR, &sockerr, &errLen) < 0 || sockerr != 0) {
          ::close(sockfd);
          return false;
        }
        connectedOk = true;
        break;
      }
    }
    if (!connectedOk) {
      ::close(sockfd);
      return false;
    }
  }

  struct timeval ioTv{};
  ioTv.tv_sec = static_cast<time_t>(ioTimeoutMs / 1000UL);
  ioTv.tv_usec = static_cast<suseconds_t>((ioTimeoutMs % 1000UL) * 1000UL);
  (void)setsockopt(sockfd, SOL_SOCKET, SO_SNDTIMEO, &ioTv, sizeof(ioTv));
  (void)setsockopt(sockfd, SOL_SOCKET, SO_RCVTIMEO, &ioTv, sizeof(ioTv));
  (void)fcntl(sockfd, F_SETFL, origFlags & (~O_NONBLOCK));

  outClient = WiFiClient(sockfd);
  outClient.setConnectionTimeout(ioTimeoutMs);
  outClient.setTimeout(ioTimeoutMs);
  return true;
}

#if defined(LWIP_IPV4) && LWIP_IPV4 && defined(LWIP_ARP) && LWIP_ARP
struct ArpIpLookupCtx {
  ip4_addr_t ip4;
  uint8_t mac[6];
  bool found;
};

static esp_err_t lookupArpMacOnTcpipThread(void* arg) {
  auto* ctx = static_cast<ArpIpLookupCtx*>(arg);
  for (size_t i = 0U; i < static_cast<size_t>(ARP_TABLE_SIZE); ++i) {
    ip4_addr_t* entryIp = nullptr;
    struct netif* entryNetif = nullptr;
    struct eth_addr* entryEth = nullptr;
    if (etharp_get_entry(i, &entryIp, &entryNetif, &entryEth) != 0 &&
        entryIp != nullptr && entryEth != nullptr &&
        entryIp->addr == ctx->ip4.addr) {
      std::memcpy(ctx->mac, entryEth->addr, 6U);
      ctx->found = true;
      break;
    }
  }
  return ESP_OK;
}
#endif

static bool doesConnectedPeerMatchTargetMac(const IPAddress& candIp,
                                            const uint8_t targetMac[6]) {
  if (!isTargetMacAssociatedOnAp()) {
    return false;
  }
#if defined(LWIP_IPV4) && LWIP_IPV4 && defined(LWIP_ARP) && LWIP_ARP
  ArpIpLookupCtx ctx{};
  ctx.ip4.addr = static_cast<uint32_t>(candIp);
  ctx.found = false;
  if (esp_netif_tcpip_exec(lookupArpMacOnTcpipThread, &ctx) == ESP_OK && ctx.found) {
    return std::memcmp(ctx.mac, targetMac, 6U) == 0;
  }
#endif
  esp_netif_t* apNetif = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
  if (apNetif != nullptr) {
    esp_netif_pair_mac_ip_t pair{};
    std::memcpy(pair.mac, targetMac, 6U);
    if (esp_netif_dhcps_get_clients_by_mac(apNetif, 1, &pair) == ESP_OK &&
        pair.ip.addr != 0U && pair.ip.addr == static_cast<uint32_t>(candIp)) {
      return true;
    }
    std::memset(&pair.ip, 0, sizeof(pair.ip));
    if (esp_netif_arp_get_client_by_mac(apNetif, &pair) == ESP_OK &&
        pair.ip.addr != 0U && pair.ip.addr == static_cast<uint32_t>(candIp)) {
      return true;
    }
  }
  return false;
}

static void drainAndCloseHttpClient(WiFiClient& client,
                                    uint32_t maxDrainMs = 25UL,
                                    bool abortIfBulbPending = false) {
  uint8_t discard[128];
  size_t drained = 0U;
  const uint32_t deadline = millis() + maxDrainMs;
  while (drained < 1024U && static_cast<int32_t>(millis() - deadline) < 0) {
    pollBedsideTof(millis(), false);
    if (abortIfBulbPending && g_bulbWebhook.loop.hasPending()) {
      break;
    }
    const int avail = client.available();
    if (avail > 0) {
      const size_t want = std::min<size_t>(sizeof(discard), static_cast<size_t>(avail));
      const int got = client.read(discard, want);
      if (got > 0) {
        drained += static_cast<size_t>(got);
        continue;
      }
    }
    if (!client.connected()) {
      break;
    }
    delay(1);
  }
  client.stop();
}

static bool probeCandidateIsNotifier(const IPAddress& candIp,
                                     bool abortIfBulbPending = false,
                                     bool* outPreempted = nullptr) {
  if (outPreempted != nullptr) {
    *outPreempted = false;
  }
  WiFiClient probe;
  if (!connectTcpSliced(probe, candIp, 80, 90UL, 250UL, abortIfBulbPending, outPreempted)) {
    return false;
  }
  // Verify Layer-2 MAC of candIp matches g_tofTargetMac via lwIP ARP / DHCPS BEFORE
  // transmitting X-Auth-Token so untrusted SoftAP peers on :80 never see NOTIFIER_TOKEN.
  uint8_t targetMac[6]{};
  if (getTargetMacThreadSafe(targetMac) && !doesConnectedPeerMatchTargetMac(candIp, targetMac)) {
    probe.stop();
    return false;
  }
  probe.setNoDelay(true);
  const String hostIp = candIp.toString();
  char reqBuf[320];
  const int reqN = std::snprintf(
      reqBuf,
      sizeof(reqBuf),
      "GET /health HTTP/1.1\r\nHost: %s\r\nX-Auth-Token: %s\r\nConnection: close\r\n\r\n",
      hostIp.c_str(),
      g_tofToken.c_str());
  if (reqN <= 0 || static_cast<size_t>(reqN) >= sizeof(reqBuf)) {
    hotspot::secureZero(reqBuf, sizeof(reqBuf));
    probe.stop();
    return false;
  }
  const size_t wr =
      probe.write(reinterpret_cast<const uint8_t*>(reqBuf), static_cast<size_t>(reqN));
  hotspot::secureZero(reqBuf, sizeof(reqBuf));
  if (wr != static_cast<size_t>(reqN)) {
    probe.stop();
    return false;
  }

  char rx[768];
  size_t rxLen = 0U;
  bool matched = false;
  const uint32_t deadline = millis() + 240UL;
  while (rxLen < sizeof(rx) - 1U && static_cast<int32_t>(millis() - deadline) < 0) {
    feedWatchdog();
    pollBedsideTof(millis(), false);
    while (probe.available() > 0 && rxLen < sizeof(rx) - 1U) {
      const int ch = probe.read();
      if (ch < 0) {
        break;
      }
      rx[rxLen++] = static_cast<char>(ch);
    }
    rx[rxLen] = '\0';
    if (std::strstr(rx, "200 OK") != nullptr && std::strstr(rx, "\"portal_mode\"") != nullptr) {
      matched = true;
      break;
    }
    if (abortIfBulbPending && g_bulbWebhook.loop.hasPending()) {
      if (outPreempted != nullptr) {
        *outPreempted = true;
      }
      break;
    }
    if (!probe.connected() && probe.available() <= 0) {
      break;
    }
    delay(1);
  }
  drainAndCloseHttpClient(probe, 20UL, abortIfBulbPending);
  return matched;
}

enum class ToggleHttpOutcome : uint8_t {
  Delivered = 0,
  TransientError = 1,
  RejectedPermanent = 2,
  Preempted = 3,
};

static int parseHttpStatusCode(const char* statusLine) {
  if (!statusLine || (std::strncmp(statusLine, "HTTP/1.1 ", 9U) != 0 &&
                      std::strncmp(statusLine, "HTTP/1.0 ", 9U) != 0)) {
    return 0;
  }
  const char* p = statusLine + 9U;
  if (p[0] < '1' || p[0] > '5' || p[1] < '0' || p[1] > '9' || p[2] < '0' || p[2] > '9') {
    return 0;
  }
  if (p[3] != '\0' && p[3] != ' ') {
    return 0;
  }
  return (p[0] - '0') * 100 + (p[1] - '0') * 10 + (p[2] - '0');
}

static ToggleHttpOutcome sendBedsideWebhookOnce(BedsideWebhookChannel& ch,
                                                const IPAddress& targetIp,
                                                uint32_t seq) {
  if (static_cast<uint32_t>(targetIp) == 0U || !ch.actionName || ch.actionName[0] == '\0') {
    return ToggleHttpOutcome::TransientError;
  }
  const bool abortIfBulbPending = (&ch == &g_stripWebhook);
  feedWatchdog();
  WiFiClient client;
  bool preempted = false;
  if (!connectTcpSliced(client,
                        targetIp,
                        80,
                        static_cast<uint32_t>(kTofHttpConnectTimeoutMs),
                        kTofHttpReadDeadlineMs,
                        abortIfBulbPending,
                        &preempted)) {
    return preempted ? ToggleHttpOutcome::Preempted : ToggleHttpOutcome::TransientError;
  }
  client.setNoDelay(true);

  char bodyBuf[96];
  const int bodyN = std::snprintf(
      bodyBuf, sizeof(bodyBuf), "{\"action\":\"%s\",\"seq\":%lu}",
      ch.actionName, static_cast<unsigned long>(seq));
  if (bodyN <= 0 || static_cast<size_t>(bodyN) >= sizeof(bodyBuf)) {
    client.stop();
    return ToggleHttpOutcome::RejectedPermanent;
  }
  const String hostIp = targetIp.toString();
  // Single stack-assembled write sends headers + JSON body in ONE 802.11/TCP frame under
  // TCP_NODELAY (zero heap malloc, zero 8-segment packet fragmentation, immediate stack wipe).
  char reqBuf[448];
  const int reqN = std::snprintf(
      reqBuf,
      sizeof(reqBuf),
      "POST /portal HTTP/1.1\r\nHost: %s\r\nX-Auth-Token: %s\r\n"
      "Content-Type: application/json\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s",
      hostIp.c_str(),
      g_tofToken.c_str(),
      bodyN,
      bodyBuf);
  if (reqN <= 0 || static_cast<size_t>(reqN) >= sizeof(reqBuf)) {
    hotspot::secureZero(reqBuf, sizeof(reqBuf));
    client.stop();
    return ToggleHttpOutcome::RejectedPermanent;
  }
  const size_t wr =
      client.write(reinterpret_cast<const uint8_t*>(reqBuf), static_cast<size_t>(reqN));
  hotspot::secureZero(reqBuf, sizeof(reqBuf));
  if (wr != static_cast<size_t>(reqN)) {
    client.stop();
    return ToggleHttpOutcome::TransientError;
  }

  char statusLine[128];
  size_t len = 0U;
  const uint32_t deadline = millis() + kTofHttpReadDeadlineMs;
  while (static_cast<int32_t>(millis() - deadline) < 0) {
    feedWatchdog();
    pollBedsideTof(millis(), false);
    if (client.available() > 0) {
      const int c = client.read();
      if (c < 0 || c == '\n') {
        break;
      }
      if (c != '\r' && len < sizeof(statusLine) - 1U) {
        statusLine[len++] = static_cast<char>(c);
      }
      continue;
    }
    if (abortIfBulbPending && g_bulbWebhook.loop.hasPending()) {
      client.stop();
      return ToggleHttpOutcome::Preempted;
    }
    if (!client.connected()) {
      break;
    }
    delay(2);
  }
  statusLine[len] = '\0';
  // Drain remaining HTTP headers & small JSON body before closing to avoid sending TCP RST
  drainAndCloseHttpClient(client, 25UL, abortIfBulbPending);

  const int httpCode = parseHttpStatusCode(statusLine);
  if (httpCode == 200 || httpCode == 202) {
    g_cachedNotifierIpRaw.store(static_cast<uint32_t>(targetIp));
    ++ch.deliveredCount;
    Serial.printf("[tof] %s (action=%s seq=%lu) -> ESP #2 (%s) OK (%s)\n",
                  ch.logLabel, ch.actionName, static_cast<unsigned long>(seq),
                  hostIp.c_str(), statusLine);
    return ToggleHttpOutcome::Delivered;
  }
  if (httpCode == 400 || httpCode == 401 || httpCode == 408 || httpCode == 409 ||
      httpCode == 413 || httpCode == 429 || httpCode == 431 || httpCode == 503) {
    // Non-retryable ESP #2 rejection (e.g. 401 bad token / 429 backoff / 503 unconfigured):
    // do NOT retry or scan .10..20 (prevents tripping ESP #2's 3-strike HttpAuthBackoffTable),
    // and exclude 403/405 (never emitted by ESP #2 POST /portal) + avoid overwriting cached IP
    // with an unverified error responder.
    Serial.printf(
        "[tof] %s (action=%s seq=%lu) -> ESP #2 (%s) rejected (%s); skipping retries/LAN scan.\n",
        ch.logLabel,
        ch.actionName,
        static_cast<unsigned long>(seq),
        hostIp.c_str(),
        statusLine);
    return ToggleHttpOutcome::RejectedPermanent;
  }
  return ToggleHttpOutcome::TransientError;
}

static bool tryArmChannelLanProbe(BedsideWebhookChannel& ch,
                                  const IPAddress& skipIp,
                                  uint32_t nowMs) {
  if (!ch.forceLanProbe && !ch.loop.shouldProbeLanOnAttempt()) {
    return false;
  }
  if (!ch.forceLanProbe && g_hasTofLanProbed.load() &&
      static_cast<uint32_t>(nowMs - g_lastTofLanProbeMs) < kTofLanProbeCooldownMs) {
    return false;
  }
  ch.forceLanProbe = false;
  ch.lanProbeActive = true;
  ch.lanProbeHost = 10U;
  ch.lanProbeJoinEpoch = g_tofTargetJoinEpoch.load(std::memory_order_relaxed);
  ch.lanProbeSkipIp = skipIp;
  return true;
}

static void finishBedsideWebhookAttempt(BedsideWebhookChannel& ch,
                                        bool ok,
                                        uint32_t seq,
                                        uint8_t attemptNum,
                                        const IPAddress& lastTargetIp) {
  if (!ch.loop.hasPending() || ch.loop.pendingSeq() != seq) {
    return;
  }
  ch.resetSubsteps();
  const uint32_t doneNow = millis();
  const bool willRetry = ch.loop.onAttemptResult(ok, doneNow, seq);
  if (!ok) {
    if (!willRetry) {
      ++g_tofHttpFailCount;
      Serial.printf("[tof] %s (seq=%lu) FAILED after %u attempts (target=%s assoc=%s)\n",
                    ch.logLabel,
                    static_cast<unsigned long>(seq),
                    static_cast<unsigned>(attemptNum),
                    lastTargetIp.toString().c_str(),
                    isTargetMacAssociatedOnAp() ? "YES" : "NO");
    } else {
      Serial.printf("[tof] %s (seq=%lu) attempt %u missed; retrying internally...\n",
                    ch.logLabel,
                    static_cast<unsigned long>(seq),
                    static_cast<unsigned>(attemptNum));
    }
  }
}

static void enqueueBedsideWebhook(BedsideWebhookChannel& ch,
                                  uint32_t nowMs,
                                  bool bypassCooldown = false) {
  if (!g_apActive.load()) {
    Serial.printf("[tof] %s ignored: SoftAP not active yet.\n", ch.logLabel);
    return;
  }
  if (!isValidHttpToken(g_tofToken)) {
    Serial.println("[tof] Gesture detected! Set valid NOTIFIER_TOKEN via 'tof token <webhook_token>'.");
    return;
  }
  if (bypassCooldown) {
    ch.resetSubsteps();
    ch.forceLanProbe = true;
  }
  if (!ch.loop.enqueueWave(nowMs, bypassCooldown)) {
    if (ch.loop.isInFlutterPause(nowMs)) {
      Serial.printf("[tof] %s suppressed (flutter burst-breaker 1.5s pause active).\n", ch.logLabel);
    } else if (ch.loop.isInPostSuccessCooldown(nowMs)) {
      Serial.printf("[tof] %s suppressed (350ms post-toggle minimum interval active).\n", ch.logLabel);
    } else {
      Serial.printf("[tof] %s skipped (ESP #2 unreachable cooldown active).\n", ch.logLabel);
    }
  }
}

// Executes AT MOST ONE bounded TCP candidate step on `ch`; returns true if a step ran.
static bool serviceWebhookChannelStep(BedsideWebhookChannel& ch, uint32_t nowMs) {
  if (!ch.loop.hasPending()) {
    ch.resetSubsteps();
    return false;
  }
  if (!ch.fallbackPending && !ch.lanProbeActive && !ch.loop.isAttemptDue(nowMs)) {
    return false;
  }

  const uint32_t seq = ch.loop.pendingSeq();
  const uint8_t attemptNum = static_cast<uint8_t>(ch.loop.attemptsDone() + 1U);

  if (!g_apActive.load() || !isValidHttpToken(g_tofToken) || !isTargetMacAssociatedOnAp()) {
    finishBedsideWebhookAttempt(ch, false, seq, attemptNum, IPAddress(0, 0, 0, 0));
    return true;
  }

  // If the sibling channel or AP_STAIPASSIGNED just located ESP #2 while a .10..20 probe
  // was mid-scan on this channel, jump straight to that newly cached IP with zero wasted probes.
  if (ch.lanProbeActive) {
    const uint32_t newlyCachedRaw = g_cachedNotifierIpRaw.load();
    if (newlyCachedRaw != 0U) {
      const IPAddress newlyCached(newlyCachedRaw);
      if (isSoftApLanIpv4(newlyCached) && newlyCached != ch.lanProbeSkipIp) {
        ch.lanProbeActive = false;
        ch.fallbackPending = true;
        ch.fallbackIp = newlyCached;
      }
    }
  }

  // Sub-step A: 1 bounded fallback/discovered IP webhook attempt
  if (ch.fallbackPending) {
    const IPAddress cand = ch.fallbackIp;
    ch.fallbackPending = false;
    const ToggleHttpOutcome res = sendBedsideWebhookOnce(ch, cand, seq);
    if (!ch.loop.hasPending() || ch.loop.pendingSeq() != seq) {
      return true;
    }
    if (res == ToggleHttpOutcome::Delivered) {
      finishBedsideWebhookAttempt(ch, true, seq, attemptNum, cand);
    } else if (res == ToggleHttpOutcome::Preempted) {
      ch.fallbackPending = true;
      ch.fallbackIp = cand;
      (void)ch.loop.onAttemptPreempted(millis(), seq);
    } else if (res == ToggleHttpOutcome::RejectedPermanent) {
      ch.resetSubsteps();
      ++g_tofHttpFailCount;
      ch.loop.abortPermanent(millis(), seq);
    } else if (!tryArmChannelLanProbe(ch, cand, millis())) {
      finishBedsideWebhookAttempt(ch, false, seq, attemptNum, cand);
    }
    return true;
  }

  // Sub-step B: 1 single host (.10..20) port-80 /health probe per loop() tick
  if (ch.lanProbeActive) {
    while (ch.lanProbeHost <= 20U &&
           IPAddress(192, 168, 4, ch.lanProbeHost) == ch.lanProbeSkipIp) {
      ++ch.lanProbeHost;
    }
    if (ch.lanProbeHost > 20U) {
      if (g_tofTargetJoinEpoch.load(std::memory_order_relaxed) == ch.lanProbeJoinEpoch) {
        g_lastTofLanProbeMs = millis();
        g_hasTofLanProbed.store(true);
      }
      finishBedsideWebhookAttempt(ch, false, seq, attemptNum, ch.lanProbeSkipIp);
      return true;
    }
    const IPAddress cand(192, 168, 4, ch.lanProbeHost++);
    bool probePreempted = false;
    const bool located =
        probeCandidateIsNotifier(cand, (&ch == &g_stripWebhook), &probePreempted);
    if (located) {
      g_cachedNotifierIpRaw.store(static_cast<uint32_t>(cand));
      Serial.printf("[tof] Auto-located ESP #2 Notifier at %s:80\n", cand.toString().c_str());
    }
    if (!ch.loop.hasPending() || ch.loop.pendingSeq() != seq) {
      return true;
    }
    if (located) {
      ch.lanProbeActive = false;
      // Schedule actual POST /portal webhook for the very next loop() tick (zero chaining)
      ch.fallbackPending = true;
      ch.fallbackIp = cand;
    } else if (probePreempted) {
      --ch.lanProbeHost;
    } else {
      while (ch.lanProbeHost <= 20U &&
             IPAddress(192, 168, 4, ch.lanProbeHost) == ch.lanProbeSkipIp) {
        ++ch.lanProbeHost;
      }
      if (ch.lanProbeHost > 20U) {
        if (g_tofTargetJoinEpoch.load(std::memory_order_relaxed) == ch.lanProbeJoinEpoch) {
          g_lastTofLanProbeMs = millis();
          g_hasTofLanProbed.store(true);
        }
        finishBedsideWebhookAttempt(ch, false, seq, attemptNum, cand);
      }
    }
    return true;
  }

  // Sub-step C: 1 primary resolved IP webhook attempt
  const IPAddress targetIp = resolveNotifierIp();
  const ToggleHttpOutcome res = sendBedsideWebhookOnce(ch, targetIp, seq);
  if (!ch.loop.hasPending() || ch.loop.pendingSeq() != seq) {
    return true;
  }
  if (res == ToggleHttpOutcome::Delivered) {
    finishBedsideWebhookAttempt(ch, true, seq, attemptNum, targetIp);
    return true;
  }
  if (res == ToggleHttpOutcome::Preempted) {
    ch.resetSubsteps();
    (void)ch.loop.onAttemptPreempted(millis(), seq);
    return true;
  }
  if (res == ToggleHttpOutcome::RejectedPermanent) {
    ch.resetSubsteps();
    ++g_tofHttpFailCount;
    ch.loop.abortPermanent(millis(), seq);
    return true;
  }

  const uint32_t failedRaw = static_cast<uint32_t>(targetIp);
  if (failedRaw != 0U && g_cachedNotifierIpRaw.load() == failedRaw) {
    g_cachedNotifierIpRaw.store(0U);
  }
  IPAddress configuredFallback;
  if (configuredFallback.fromString(g_tofTargetIp) &&
      isSoftApLanIpv4(configuredFallback) && configuredFallback != targetIp) {
    ch.fallbackPending = true;
    ch.fallbackIp = configuredFallback;
    return true;
  }
  if (!tryArmChannelLanProbe(ch, targetIp, millis())) {
    finishBedsideWebhookAttempt(ch, false, seq, attemptNum, targetIp);
  }
  return true;
}

// Strict 1-TCP-candidate-per-tick scheduler: Wipro Bulb quick-wave ALWAYS takes Priority 1
// over Magic Home LED Strip hover toggles so strip webhooks never delay bulb ON/OFF!
static void serviceBedsideToggleLoop(uint32_t nowMs) {
  static bool inDelivery = false;
  if (inDelivery) {
    return;
  }
  inDelivery = true;
  g_bulbWebhook.loop.expireStaleTimers(nowMs);
  g_stripWebhook.loop.expireStaleTimers(nowMs);
  if (!serviceWebhookChannelStep(g_bulbWebhook, nowMs)) {
    (void)serviceWebhookChannelStep(g_stripWebhook, nowMs);
    if (g_bulbWebhook.loop.hasPending()) {
      (void)serviceWebhookChannelStep(g_bulbWebhook, millis());
    }
  }
  inDelivery = false;
}

static void freeTofDriverAllocations() {
#if ENABLE_BEDSIDE_TOF
  delete g_tof.VL53L5CX_i2c;
  g_tof.VL53L5CX_i2c = nullptr;
  delete g_tof.Dev;
  g_tof.Dev = nullptr;
#endif
}

static bool recoverTofI2cBus(int sdaPin, int sclPin) {
  pinMode(sdaPin, INPUT_PULLUP);
  pinMode(sclPin, INPUT_PULLUP);
  delayMicroseconds(50);
  // Clock up to 9 open-drain SCL pulses if VL53L5CX is holding SDA low across reset/glitch
  for (int i = 0; i < 9 && digitalRead(sdaPin) == LOW; ++i) {
    digitalWrite(sclPin, LOW);
    pinMode(sclPin, OUTPUT_OPEN_DRAIN);
    delayMicroseconds(10);
    pinMode(sclPin, INPUT_PULLUP);
    delayMicroseconds(10);
  }
  // Emit clean open-drain I2C STOP condition (SDA LOW -> SCL HIGH -> SDA HIGH)
  digitalWrite(sdaPin, LOW);
  pinMode(sdaPin, OUTPUT_OPEN_DRAIN);
  delayMicroseconds(10);
  pinMode(sclPin, INPUT_PULLUP);
  delayMicroseconds(10);
  pinMode(sdaPin, INPUT_PULLUP);
  delayMicroseconds(30);
  return digitalRead(sdaPin) == HIGH && digitalRead(sclPin) == HIGH;
}

static bool probeVl53l5cxIdentity(uint8_t& outDevId, uint8_t& outRevId) {
  outDevId = 0U;
  outRevId = 0U;
  auto wr8 = [](uint16_t reg, uint8_t val) -> bool {
    Wire.beginTransmission(kTofI2cAddr);
    Wire.write(static_cast<uint8_t>(reg >> 8));
    Wire.write(static_cast<uint8_t>(reg & 0xFFU));
    Wire.write(val);
    return Wire.endTransmission(true) == 0;
  };
  auto rd8 = [](uint16_t reg, uint8_t& out) -> bool {
    Wire.beginTransmission(kTofI2cAddr);
    Wire.write(static_cast<uint8_t>(reg >> 8));
    Wire.write(static_cast<uint8_t>(reg & 0xFFU));
    if (Wire.endTransmission(true) != 0) {
      return false;
    }
    if (Wire.requestFrom(kTofI2cAddr, static_cast<uint8_t>(1U)) != 1U || Wire.available() < 1) {
      return false;
    }
    out = static_cast<uint8_t>(Wire.read());
    return true;
  };
  if (!wr8(0x7FFFU, 0x00U)) {
    return false;
  }
  const bool idOk = rd8(0x0000U, outDevId) && rd8(0x0001U, outRevId);
  (void)wr8(0x7FFFU, 0x02U);
  return idOk && outDevId == 0xF0U && outRevId == 0x02U;
}

static void resetTofAutoReinitBackoff() {
  g_tofReinitBackoffStep = 0;
  g_tofAutoReinitDelayMs = kTofAutoReinitIntervalMs;
}

static void teardownTofDriver(bool applyBackoff = false) {
#if ENABLE_BEDSIDE_TOF
  g_tofReady = false;
  g_tofHasFrame = false;
  g_tofNoReadyPolls = 0;
  g_lastTofFrameMs = 0;
  g_lastTofAutoReinitMs = millis();
  g_waveDetector.reset();
  freeTofDriverAllocations();
  Wire.end();
  if (applyBackoff) {
    const size_t idx =
        std::min<size_t>(g_tofReinitBackoffStep, kTofAutoReinitScheduleCount - 1U);
    g_tofAutoReinitDelayMs = kTofAutoReinitScheduleMs[idx];
    if (g_tofConsecStallReinits >= 3U &&
        g_tofAutoReinitDelayMs < kTofRepeatedStallBackoffMs) {
      g_tofAutoReinitDelayMs = kTofRepeatedStallBackoffMs;
    }
    if (g_tofReinitBackoffStep + 1U < kTofAutoReinitScheduleCount) {
      ++g_tofReinitBackoffStep;
    }
  }
#else
  (void)applyBackoff;
#endif
}

static void initBedsideTof(bool quietMissing = false) {
#if ENABLE_BEDSIDE_TOF
  g_tofConsecErrors = 0;
  teardownTofDriver(false);
  if (!recoverTofI2cBus(kTofPinSda, kTofPinScl)) {
    teardownTofDriver(true);
    if (!quietMissing) {
      Serial.printf("[tof] I2C bus (SDA=%d SCL=%d) stuck LOW after 9-clock recovery; retry in %lums.\n",
                    kTofPinSda,
                    kTofPinScl,
                    static_cast<unsigned long>(g_tofAutoReinitDelayMs));
    }
    return;
  }

  // Fast <2ms probe FIRST so missing/unplugged sensor NEVER stalls SoftAP hotspot!
  if (Wire.setBufferSize(256) < 256U || !Wire.begin(kTofPinSda, kTofPinScl)) {
    teardownTofDriver(true);
    if (!quietMissing) {
      Serial.println("[tof] Failed to initialize I2C bus; hotspot running normally.");
    }
    return;
  }
  g_tofDegraded100k = g_tofPrefer100k;
  Wire.setClock(g_tofDegraded100k ? 100000UL : 400000UL);
  Wire.setTimeOut(50);

  Wire.beginTransmission(kTofI2cAddr);
  if (Wire.endTransmission(true) != 0) {
    teardownTofDriver(true);
    if (!quietMissing) {
      Serial.printf("[tof] VL53L5CX not found at 0x%02X (SDA=%d SCL=%d); hotspot running normally.\n",
                    static_cast<unsigned>(kTofI2cAddr), kTofPinSda, kTofPinScl);
    }
    return;
  }

  uint8_t devId = 0U;
  uint8_t revId = 0U;
  if (!probeVl53l5cxIdentity(devId, revId)) {
    teardownTofDriver(true);
    if (!quietMissing) {
      Serial.printf("[tof] Unexpected device at 0x%02X (dev=0x%02X rev=0x%02X, want 0xF0/0x02); hotspot-only.\n",
                    static_cast<unsigned>(kTofI2cAddr),
                    static_cast<unsigned>(devId),
                    static_cast<unsigned>(revId));
    }
    return;
  }

  Serial.printf("[tof] VL53L5CX verified at 0x%02X (SDA=%d SCL=%d clk=%ukHz); uploading ULD firmware...\n",
                static_cast<unsigned>(kTofI2cAddr), kTofPinSda, kTofPinScl,
                g_tofDegraded100k ? 100U : 400U);
  feedWatchdog();
  if (!g_tof.begin(kTofI2cAddr, Wire)) {
    g_tofPrefer100k = true;
    teardownTofDriver(true);
    Serial.println("[tof] VL53L5CX begin() failed; continuing hotspot-only (will retry at 100kHz).");
    return;
  }
  g_tof.setWireMaxPacketSize(128);
  feedWatchdog();
  if (!g_tof.setResolution(4 * 4) ||
      !g_tof.setTargetOrder(SF_VL53L5CX_TARGET_ORDER::CLOSEST) ||
      !g_tof.setRangingFrequency(kTofRangingFreqHz) ||
      !g_tof.startRanging()) {
    g_tofPrefer100k = true;
    teardownTofDriver(true);
    Serial.println("[tof] VL53L5CX config/start failed; continuing hotspot-only.");
    return;
  }
  feedWatchdog();
  g_tofReady = true;
  g_lastTofFrameMs = nonZeroMillis();
  Serial.printf(
      "[tof] VL53L5CX ready (4x4 @ %uHz, CLOSEST, 124B atomic frame, >=70mm, wave=35..480ms bulb / live-hold=550ms strip).\n",
      static_cast<unsigned>(kTofRangingFreqHz));
#else
  (void)quietMissing;
#endif
}

static void recordTofI2cError() {
  ++g_tofConsecErrors;
  if (g_tofConsecErrors >= kTofDegrade100kErrorThreshold && !g_tofDegraded100k) {
    g_tofDegraded100k = true;
    g_tofPrefer100k = true;
    Wire.setClock(100000UL);
    Serial.println("[tof] I2C noise detected; stepped down VL53L5CX I2C clock 400kHz -> 100kHz.");
  }
  if (g_tofConsecErrors >= kTofMaxConsecErrors) {
    const uint8_t streak = g_tofConsecErrors;
    teardownTofDriver(true);
    Serial.printf("[tof] I2C error streak (%u); resetting ToF, auto-reinit in %lums (or run 'tof reinit').\n",
                  static_cast<unsigned>(streak),
                  static_cast<unsigned long>(g_tofAutoReinitDelayMs));
  }
}

static void pollBedsideTof(uint32_t nowMs, bool allowReinit) {
#if ENABLE_BEDSIDE_TOF
  static bool inTofPoll = false;
  if (inTofPoll) {
    return;
  }
  inTofPoll = true;

  if (!g_tofEnabled) {
    inTofPoll = false;
    return;
  }
  if (!g_tofReady) {
    if (allowReinit &&
        static_cast<uint32_t>(nowMs - g_lastTofAutoReinitMs) >= g_tofAutoReinitDelayMs) {
      g_tofRecoveryPending = true;
      initBedsideTof(true);
    }
    inTofPoll = false;
    return;
  }
  if (static_cast<uint32_t>(nowMs - g_lastTofPollMs) < kTofPollIntervalMs) {
    inTofPoll = false;
    return;
  }
  g_lastTofPollMs = nowMs;

  const bool ready = g_tof.isDataReady();
  if (g_tof.lastError.lastErrorCode != SF_VL53L5CX_ERROR_TYPE::NO_ERROR) {
    recordTofI2cError();
    inTofPoll = false;
    return;
  }
  if (!ready) {
    // Do NOT clear g_tofConsecErrors on !ready (polled 3x per 33.3ms frame); only clear after
    // a valid getRangingData() so 124B read errors reach 100kHz step-down & bus recovery.
    if (g_tofNoReadyPolls < 0xFFU) {
      ++g_tofNoReadyPolls;
    }
    const uint32_t frameIdleMs = static_cast<uint32_t>(nowMs - g_lastTofFrameMs);
    // VL53L5CX has zero onboard flash (86 KB ULD lives in volatile RAM): a 1ms 3V3 Dupont
    // micro-bounce resets the sensor to ROM idle where 0x29 still ACKs I2C with NO_ERROR
    // while isDataReady() stays false forever. Detect frame stall and re-upload ULD,
    // deferring the ~2.1s upload when inside a nested network/HTTP/scan deadline (!allowReinit).
    if (frameIdleMs >= kTofFrameStallTimeoutMs &&
        g_tofNoReadyPolls >= kTofMaxNoReadyPolls) {
      if (!allowReinit) {
        inTofPoll = false;
        return;
      }
      ++g_tofStallReinitCount;
      g_tofRecoveryPending = true;
      if (g_tofConsecErrors > 0U) {
        g_tofPrefer100k = true;
      }
      if (g_tofConsecStallReinits == 0U) {
        g_tofConsecStallReinits = 1U;
        Serial.printf(
            "[tof] Frame stream stalled (%lums / %u empty polls, 3V3/I2C glitch); re-uploading ULD at %ukHz...\n",
            static_cast<unsigned long>(frameIdleMs),
            static_cast<unsigned>(g_tofNoReadyPolls),
            g_tofPrefer100k ? 100U : 400U);
        initBedsideTof(true);
      } else {
        if (g_tofConsecStallReinits < 0xFFU) {
          ++g_tofConsecStallReinits;
        }
        teardownTofDriver(true);
        Serial.printf(
            "[tof] Repeated frame stall (#%u, clk=%ukHz); pausing ToF, retry in %lums.\n",
            static_cast<unsigned>(g_tofConsecStallReinits),
            g_tofPrefer100k ? 100U : 400U,
            static_cast<unsigned long>(g_tofAutoReinitDelayMs));
      }
    }
    inTofPoll = false;
    return;
  }
  // Internal immediate retry on transient I2C glitch so an active ready frame is not lost
  bool gotData = g_tof.getRangingData(&g_tofData);
  if (!gotData) {
    delay(1);
    gotData = g_tof.getRangingData(&g_tofData);
  }
  if (!gotData) {
    recordTofI2cError();
    inTofPoll = false;
    return;
  }
  const uint8_t prevStallStreak = g_tofConsecStallReinits;
  g_tofConsecErrors = 0;
  g_tofNoReadyPolls = 0;
  g_tofConsecStallReinits = 0;
  resetTofAutoReinitBackoff();
  if (g_tofRecoveryPending) {
    g_tofRecoveryPending = false;
    ++g_tofReinitCount;
    Serial.printf("[tof] Auto-recovered VL53L5CX (reinits=%lu stalls=%lu prev_stall_streak=%u).\n",
                  static_cast<unsigned long>(g_tofReinitCount),
                  static_cast<unsigned long>(g_tofStallReinitCount),
                  static_cast<unsigned>(prevStallStreak));
  }
  g_tofHasFrame = true;
  g_lastTofFrameMs = nowMs != 0U ? nowMs : 1U;

  const hotspot::WaveFrameStats preReleaseStats = g_waveDetector.lastStats();
  const hotspot::WaveEvent ev = g_waveDetector.update(
      g_tofData.distance_mm, g_tofData.target_status, hotspot::WaveGestureDetector::kZones4x4, nowMs);
  if (ev == hotspot::WaveEvent::Toggle) {
    Serial.printf("[tof] Quick wave detected -> Bulb ON/OFF (fg_zones=%u raw=%u masked=%u nearest=%dmm)\n",
                  static_cast<unsigned>(preReleaseStats.inRangeZones),
                  static_cast<unsigned>(preReleaseStats.rawInRangeZones),
                  static_cast<unsigned>(preReleaseStats.maskedZones),
                  static_cast<int>(preReleaseStats.nearestMm));
    enqueueBedsideWebhook(g_bulbWebhook, nowMs);
  } else if (ev == hotspot::WaveEvent::StripToggle) {
    const auto& activeSt =
        g_waveDetector.lastStats().handPresent ? g_waveDetector.lastStats() : preReleaseStats;
    Serial.printf("[tof] Live 0.55s palm hold detected -> Strip PARTY/OFF (fg_zones=%u raw=%u masked=%u nearest=%dmm)\n",
                  static_cast<unsigned>(activeSt.inRangeZones),
                  static_cast<unsigned>(activeSt.rawInRangeZones),
                  static_cast<unsigned>(activeSt.maskedZones),
                  static_cast<int>(activeSt.nearestMm));
    enqueueBedsideWebhook(g_stripWebhook, nowMs);
  }
  inTofPoll = false;
#else
  (void)nowMs;
  (void)allowReinit;
#endif
}

static void printTofStatus() {
  const IPAddress resolved = resolveNotifierIp();
  uint8_t macSnap[6]{};
  (void)getTargetMacThreadSafe(macSnap);
  const auto& st = g_waveDetector.lastStats();
  Serial.printf(
      "[tof] ready=%s enabled=%s clk=%ukHz state=%s fg_zones=%u raw_zones=%u masked=%u nearest=%dmm | "
      "mac=%02X:%02X:%02X:%02X:%02X:%02X assoc=%s ip_resolved=%s ip_fallback=%s token=%s pending=%s | "
      "waves=%lu strip_holds=%lu http_fails=%lu i2c_errs=%u reinits=%lu stalls=%lu\n",
      g_tofReady ? "YES" : "NO",
      g_tofEnabled ? "ON" : "OFF",
      g_tofDegraded100k ? 100U : 400U,
      hotspot::WaveGestureDetector::stateToString(g_waveDetector.state()),
      static_cast<unsigned>(st.inRangeZones),
      static_cast<unsigned>(st.rawInRangeZones),
      static_cast<unsigned>(st.maskedZones),
      static_cast<int>(st.nearestMm),
      macSnap[0], macSnap[1], macSnap[2],
      macSnap[3], macSnap[4], macSnap[5],
      isTargetMacAssociatedOnAp() ? "YES" : "NO",
      resolved.toString().c_str(),
      g_tofTargetIp.c_str(),
      g_tofToken.length() > 0 ? "SET" : "MISSING",
      hasPendingBedsideDelivery() ? "YES" : "NO",
      static_cast<unsigned long>(g_bulbWebhook.deliveredCount),
      static_cast<unsigned long>(g_stripWebhook.deliveredCount),
      static_cast<unsigned long>(g_tofHttpFailCount),
      static_cast<unsigned>(g_tofConsecErrors),
      static_cast<unsigned long>(g_tofReinitCount),
      static_cast<unsigned long>(g_tofStallReinitCount));
}

static void printTofGrid() {
#if ENABLE_BEDSIDE_TOF
  if (!g_tofReady || !g_tofHasFrame) {
    Serial.printf("[tof] Grid unavailable (ready=%s has_frame=%s).\n",
                  g_tofReady ? "YES" : "NO",
                  g_tofHasFrame ? "YES" : "NO");
    return;
  }
  Serial.println("[tof] 4x4 grid dist_mm(status)[baseline_mm]:");
  for (size_t row = 0; row < 4U; ++row) {
    Serial.printf("[tof] r%u:", static_cast<unsigned>(row));
    for (size_t col = 0; col < 4U; ++col) {
      const size_t idx = row * 4U + col;
      Serial.printf(" %4d(%2u)[%3d]",
                    static_cast<int>(g_tofData.distance_mm[idx]),
                    static_cast<unsigned>(g_tofData.target_status[idx]),
                    static_cast<int>(g_waveDetector.zoneBaselineMm(idx)));
    }
    Serial.println();
  }
#else
  Serial.println("[tof] Bedside ToF disabled at compile time.");
#endif
}

static void handleTofCli(const String& rawArg) {
  String arg = rawArg;
  arg.trim();
  if (arg.length() == 0 || arg == "status") {
    printTofStatus();
    return;
  }
  if (arg == "grid") {
    printTofGrid();
    return;
  }
  if (arg == "on") {
    if (g_prefs.putBool("tof_en", true) != 1U) {
      Serial.println("[err] Failed to save tof_en to NVS.");
      return;
    }
    g_tofEnabled = true;
    g_tofRecoveryPending = false;
    g_tofConsecStallReinits = 0;
    resetTofAutoReinitBackoff();
    g_waveDetector.reset();
    Serial.println("[tof] Bedside wave detection enabled.");
    if (!g_tofReady) {
      initBedsideTof();
    }
    return;
  }
  if (arg == "off") {
    if (g_prefs.putBool("tof_en", false) != 1U) {
      Serial.println("[err] Failed to save tof_en to NVS.");
      return;
    }
    g_tofEnabled = false;
    g_tofRecoveryPending = false;
    g_bulbWebhook.resetAll();
    g_stripWebhook.resetAll();
#if ENABLE_BEDSIDE_TOF
    if (g_tofReady) {
      (void)g_tof.stopRanging();
    }
#endif
    teardownTofDriver(false);
    Serial.println("[tof] Bedside wave detection stopped & powered down.");
    return;
  }
  if (arg == "reinit") {
    g_tofRecoveryPending = false;
    g_tofConsecStallReinits = 0;
    g_tofPrefer100k = false;
    resetTofAutoReinitBackoff();
    initBedsideTof();
    return;
  }
  if (arg == "test" || arg == "test bulb") {
    const uint32_t now = millis();
    enqueueBedsideWebhook(g_bulbWebhook, now, true);
    serviceBedsideToggleLoop(now);
    return;
  }
  if (arg == "test strip" || arg == "strip") {
    const uint32_t now = millis();
    enqueueBedsideWebhook(g_stripWebhook, now, true);
    serviceBedsideToggleLoop(now);
    return;
  }
  if (arg.startsWith("token ")) {
    String tok = arg.substring(6);
    tok.trim();
    if (!isValidHttpToken(tok)) {
      Serial.println("[err] Usage: tof token <webhook_token> (1..128 printable non-space ASCII chars)");
      return;
    }
    if (!writeNvsString("tof_tok", tok)) {
      Serial.println("[err] Failed to save tof_tok to NVS.");
      return;
    }
    g_tofToken = tok;
    resetAllBedsideDeliverySubsteps();
    Serial.println("[tof] Saved ESP #2 webhook token to NVS (value redacted).");
    return;
  }
  if (arg.startsWith("ip ")) {
    String ipStr = arg.substring(3);
    ipStr.trim();
    IPAddress parsed;
    if (!parsed.fromString(ipStr) || !isSoftApLanIpv4(parsed)) {
      Serial.println("[err] Usage: tof ip <192.168.4.2..254>");
      return;
    }
    const String canon = parsed.toString();
    if (!writeNvsString("tof_ip", canon)) {
      Serial.println("[err] Failed to save tof_ip to NVS.");
      return;
    }
    g_tofTargetIp = canon;
    g_cachedNotifierIpRaw.store(0U);
    g_tofTargetJoinEpoch.fetch_add(1U, std::memory_order_relaxed);
    g_hasTofLanProbed.store(false);
    resetAllBedsideDeliverySubsteps();
    Serial.printf("[tof] Saved fallback ESP #2 IP=%s\n", g_tofTargetIp.c_str());
    return;
  }
  if (arg.startsWith("mac ")) {
    String macStr = arg.substring(4);
    macStr.trim();
    if (macStr == "auto" || macStr == "clear") {
      if (!writeNvsString("tof_mac", String(""))) {
        Serial.println("[err] Failed to clear tof_mac in NVS.");
        return;
      }
      taskENTER_CRITICAL(&g_aclMux);
      std::memset(g_tofTargetMac, 0, sizeof(g_tofTargetMac));
      g_tofHasTargetMac = false;
      taskEXIT_CRITICAL(&g_aclMux);
      g_cachedNotifierIpRaw.store(0U);
      g_tofTargetJoinEpoch.fetch_add(1U, std::memory_order_relaxed);
      g_hasTofLanProbed.store(false);
      resetAllBedsideDeliverySubsteps();
      Serial.println("[tof] Cleared target MAC (auto-discovery enabled).");
      return;
    }
    hotspot::MacAddr parsedMac{};
    if (!hotspot::parseMac(macStr.c_str(), parsedMac)) {
      Serial.println("[err] Usage: tof mac <AA:BB:CC:DD:EE:FF|auto>");
      return;
    }
    char canon[18];
    hotspot::formatMac(parsedMac, canon, sizeof(canon));
    if (!writeNvsString("tof_mac", String(canon))) {
      Serial.println("[err] Failed to save tof_mac to NVS.");
      return;
    }
    taskENTER_CRITICAL(&g_aclMux);
    std::memcpy(g_tofTargetMac, parsedMac.data(), 6U);
    g_tofHasTargetMac = true;
    taskEXIT_CRITICAL(&g_aclMux);
    g_cachedNotifierIpRaw.store(0U);
    g_tofTargetJoinEpoch.fetch_add(1U, std::memory_order_relaxed);
    g_hasTofLanProbed.store(false);
    resetAllBedsideDeliverySubsteps();
    Serial.printf("[tof] Saved ESP #2 MAC=%s\n", canon);
    return;
  }
  Serial.println("[err] Usage: tof [status|grid|on|off|test [strip]|strip|reinit|token <tok>|ip <192.168.4.x>|mac <mac>]");
}

static void handleCliLine(const String& rawLine) {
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
    syncSerialUnlockedFlag(now);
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
    syncSerialUnlockedFlag(now);
    if (line == "help") {
      Serial.println("[auth] CLI is LOCKED. Commands: help, unlock <master_pass>");
    } else {
      Serial.println("[auth] Locked. Run 'unlock <master_pass>' first.");
    }
    return;
  }
  g_serialAuth.touchActivity(now);
  syncSerialUnlockedFlag(now);

  if (line == "lock") {
    if (!g_serialAuth.isConfigured()) {
      Serial.println("[auth] Master password not set; run 'setmaster <pass>' first.");
      return;
    }
    g_serialAuth.lock();
    syncSerialUnlockedFlag(now);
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
    syncSerialUnlockedFlag(now);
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
    syncSerialUnlockedFlag(now);
    Serial.println("[auth] Master password cleared; CLI unlocked.");
    return;
  }

  if (line == "help") {
    printHelp();
  } else if (line == "status") {
    printStatus();
  } else if (line == "netcheck") {
    runNetCheck();
  } else if (line == "scan") {
    runWifiScan();
  } else if (line == "txpower" || line.startsWith("txpower ")) {
    const String arg = line.length() > 7 ? line.substring(7) : String("");
    int8_t qdbm = 0;
    if (!parseTxPowerArg(arg, qdbm)) {
      Serial.println("[err] Usage: txpower <8.5|11|13|15|17|19.5|default>");
      return;
    }
    if (g_prefs.putInt("tx_qdbm", static_cast<int32_t>(qdbm)) == 0) {
      Serial.println("[err] Failed to save tx_qdbm to NVS.");
      return;
    }
    g_txPowerQdbm = qdbm;
    applyRadioTuning(g_apActive.load());
    char txBuf[16];
    formatTxPowerDbm(g_txPowerQdbm, txBuf, sizeof(txBuf));
    Serial.printf("[rf] TX power set to %s dBm (saved to NVS)\n", txBuf);
  } else if (line == "clients") {
    printClients();
  } else if (line == "acl" || line.startsWith("acl ")) {
    const String arg = line.length() > 3 ? line.substring(3) : String("");
    handleAclCli(arg);
  } else if (line == "tof" || line.startsWith("tof ")) {
    const String arg = line.length() > 3 ? line.substring(3) : String("");
    handleTofCli(arg);
  } else if (line == "reboot") {
    Serial.println("[sys] Rebooting...");
    resetStaBeforeConnect();
    delay(100);
    ESP.restart();
  } else if (line == "clear") {
    if (!g_prefs.clear()) {
      Serial.println("[err] Failed to clear NVS namespace.");
      return;
    }
    Serial.println("[nvs] Cleared saved credentials. Rebooting...");
    resetStaBeforeConnect();
    delay(100);
    ESP.restart();
  } else if (line == "set" || line.startsWith("set ")) {
    String user;
    String pass;
    if (!parseTwoArgs(line, 3, user, pass)) {
      Serial.println("[err] Usage: set <user> <pass>");
      return;
    }
    if (user.length() > 64 || pass.length() > 64) {
      Serial.println("[err] EAP username and password must be 1..64 chars.");
      return;
    }
    if (!writeNvsString("eap_id", user) ||
        !writeNvsString("eap_user", user) ||
        !writeNvsString("eap_pass", pass) ||
        !writeNvsString("sta_pass", String(""))) {
      Serial.println("[err] Failed to save EAP credentials to NVS.");
      return;
    }
    g_eapId = user;
    g_eapUser = user;
    g_eapPass = pass;
    g_staPass = "";
    Serial.printf("[nvs] Saved EAP credentials for '%s'.\n", g_eapUser.c_str());
    g_staDownSinceMs.store(nonZeroMillis());
    connectSta(true);
  } else if (line == "setpsk" || line.startsWith("setpsk ")) {
    String pass = line.length() > 6 ? line.substring(6) : String("");
    pass.trim();
    if (!isValidStaPskPass(pass)) {
      Serial.println("[err] Usage: setpsk <pass> (8..64 printable ASCII chars; set SSID first via 'ssid <name>')");
      return;
    }
    if (!writeNvsString("sta_pass", pass) ||
        !writeNvsString("eap_id", String("")) ||
        !writeNvsString("eap_user", String("")) ||
        !writeNvsString("eap_pass", String(""))) {
      Serial.println("[err] Failed to save WPA2-PSK credentials to NVS.");
      return;
    }
    g_staPass = pass;
    g_eapId = "";
    g_eapUser = "";
    g_eapPass = "";
    Serial.printf("[nvs] Saved WPA2-PSK password for '%s'.\n", g_staSsid.c_str());
    g_staDownSinceMs.store(nonZeroMillis());
    connectSta(true);
  } else if (line == "ssid" || line.startsWith("ssid ")) {
    String ssid = line.length() > 4 ? line.substring(4) : String("");
    ssid.trim();
    if (ssid.length() == 0 || ssid.length() > 32) {
      Serial.println("[err] Usage: ssid <upstream_ssid> (1..32 chars)");
      return;
    }
    if (!writeNvsString("sta_ssid", ssid)) {
      Serial.println("[err] Failed to save upstream SSID to NVS.");
      return;
    }
    g_staSsid = ssid;
    Serial.printf("[nvs] Saved upstream SSID '%s'.\n", g_staSsid.c_str());
    g_staDownSinceMs.store(nonZeroMillis());
    connectSta(true);
  } else if (line == "ap" || line.startsWith("ap ")) {
    String ssid;
    String pass;
    if (!parseTwoArgs(line, 2, ssid, pass)) {
      Serial.println("[err] Usage: ap <ssid> <pass>");
      return;
    }
    if (!isValidApCreds(ssid, pass)) {
      Serial.println("[err] AP SSID must be 1..32 chars and password 8..63 chars.");
      return;
    }
    if (!writeNvsString("ap_ssid", ssid) || !writeNvsString("ap_pass", pass)) {
      Serial.println("[err] Failed to save AP credentials to NVS.");
      return;
    }
    Serial.printf("[nvs] Saved AP '%s'. Rebooting...\n", ssid.c_str());
    resetStaBeforeConnect();
    delay(100);
    ESP.restart();
  } else {
    Serial.println("[err] Unknown command. Type 'help'.");
  }
}

static void pollSerialCli() {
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
        Serial.println("[err] Command too long (max 255 chars).");
        g_cliOverflow = false;
        hotspot::secureZero(g_cliBuf, sizeof(g_cliBuf));
        g_cliLen = 0;
        ++linesProcessed;
      } else if (g_cliLen > 0U) {
        g_cliBuf[g_cliLen] = '\0';
        handleCliLine(String(g_cliBuf));
        hotspot::secureZero(g_cliBuf, sizeof(g_cliBuf));
        g_cliLen = 0;
        ++linesProcessed;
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
      if (g_cliLen < MAX_CLI_LINE - 1) {
        g_cliBuf[g_cliLen++] = ch;
      } else {
        g_cliOverflow = true;
      }
    }
  }
}

static void expireHotspotStaleTimers(uint32_t nowMs) {
  g_bulbWebhook.loop.expireStaleTimers(nowMs);
  g_stripWebhook.loop.expireStaleTimers(nowMs);
  if (g_staScanThrottleActive &&
      static_cast<uint32_t>(nowMs - g_lastFullStaScanMs) >= kMinFullScanGapWithApClientsMs) {
    g_staScanThrottleActive = false;
  }
  if (g_hasTofLanProbed.load(std::memory_order_relaxed) &&
      static_cast<uint32_t>(nowMs - g_lastTofLanProbeMs) >= kTofLanProbeCooldownMs) {
    g_hasTofLanProbed.store(false, std::memory_order_relaxed);
  }
  if (!g_bootApFallbackElapsed &&
      static_cast<uint32_t>(nowMs - g_bootMs) >= AP_FALLBACK_FORCE_MS) {
    g_bootApFallbackElapsed = true;
  }
}

void setup() {
  Serial.begin(115200);
#if defined(ARDUINO_USB_CDC_ON_BOOT) && ARDUINO_USB_CDC_ON_BOOT
  Serial.setTxTimeoutMs(0);
#endif
  delay(800);
  g_resetReason = esp_reset_reason();
  Serial.println("\n[boot] ESP32 Clean NAT Hotspot starting...");
  Serial.printf("[boot] Reset reason=%s\n", resetReasonToString(g_resetReason));
  initTaskWatchdog(TASK_WATCHDOG_MS);
  g_bootMs = millis();

  if (!g_prefs.begin(NVS_NS, false)) {
    Serial.println("[nvs] Failed to open Preferences namespace.");
  }

  g_staSsid = readPrefOrDefault("sta_ssid", UPSTREAM_SSID);
  if (g_staSsid.length() == 0U || g_staSsid.length() > 32U) {
    g_staSsid = String(UPSTREAM_SSID);
  }
  g_staPass = readPrefOrDefault("sta_pass", UPSTREAM_PASS);
  g_eapId = readPrefOrDefault("eap_id", EAP_IDENTITY);
  g_eapUser = readPrefOrDefault("eap_user", EAP_USERNAME);
  g_eapPass = readPrefOrDefault("eap_pass", EAP_PASSWORD);
  if (g_eapId.length() == 0 && g_eapUser.length() > 0) {
    g_eapId = g_eapUser;
  }
  g_apSsid = readPrefOrDefault("ap_ssid", AP_SSID);
  if (g_apSsid.length() < 1U || g_apSsid.length() > 32U) {
    g_apSsid = String(AP_SSID);
  }
  g_apPass = readPrefOrDefault("ap_pass", AP_PASS);
  if (g_apPass.length() < 8U || g_apPass.length() > 63U) {
    g_apPass = String(AP_PASS);
  }
  const int32_t savedTxQdbm = g_prefs.getInt("tx_qdbm", 0);
  g_txPowerQdbm = isValidTxPowerQdbm(savedTxQdbm) ? static_cast<int8_t>(savedTxQdbm) : 0;
  loadAclFromNvs();

  g_tofEnabled = g_prefs.getBool("tof_en", true);
  g_tofTargetIp = readPrefOrDefault("tof_ip", NOTIFIER_IP);
  IPAddress parsedTofIp;
  if (!parsedTofIp.fromString(g_tofTargetIp) || !isSoftApLanIpv4(parsedTofIp)) {
    IPAddress defaultTofIp;
    if (defaultTofIp.fromString(NOTIFIER_IP) && isSoftApLanIpv4(defaultTofIp)) {
      g_tofTargetIp = defaultTofIp.toString();
    } else {
      g_tofTargetIp = "192.168.4.10";
    }
  } else {
    g_tofTargetIp = parsedTofIp.toString();
  }
  g_tofToken = readPrefOrDefault("tof_tok", NOTIFIER_TOKEN);
  if (g_tofToken.length() > 0U && !isValidHttpToken(g_tofToken)) {
    const String fallbackTok(NOTIFIER_TOKEN);
    g_tofToken = isValidHttpToken(fallbackTok) ? fallbackTok : String("");
  }
  const String savedMac = readPrefOrDefault("tof_mac", NOTIFIER_MAC);
  hotspot::MacAddr parsedMac{};
  if (hotspot::parseMac(savedMac.c_str(), parsedMac) ||
      hotspot::parseMac(NOTIFIER_MAC, parsedMac)) {
    std::memcpy(g_tofTargetMac, parsedMac.data(), 6U);
    g_tofHasTargetMac = true;
  } else {
    g_tofHasTargetMac = false;
  }

  WiFi.persistent(false);
  WiFi.setAutoReconnect(false);
  WiFi.setScanTimeout(15000);
  Network.onEvent(onEvent);

  if (hasStaCreds()) {
    // Boot STA-only until STA obtains channel + upstream DNS (eliminates ghost AP client kicks)
    WiFi.mode(WIFI_STA);
    WiFi.STA.waitStatusBits(ESP_NETIF_STARTED_BIT, 1000);
    // Load/seed master auth after Wi-Fi RF is active so esp_fill_random has true hardware entropy
    loadMasterAuthFromNvs();
    WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
    WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
    applyRadioTuning(false);
    g_staDownSinceMs.store(nonZeroMillis());
    connectSta(true);
  } else {
    WiFi.mode(WIFI_AP_STA);
    WiFi.STA.waitStatusBits(ESP_NETIF_STARTED_BIT, 1000);
    loadMasterAuthFromNvs();
    applyRadioTuning(false);
    startOrUpdateSoftAp(1, IPAddress(8, 8, 8, 8));
    Serial.println("[wifi] Ready. Type 'set <user> <pass>' (WPA2-Enterprise), 'setpsk <pass>' (Home WPA2-PSK), or 'help'.");
  }
  if (g_tofEnabled) {
    initBedsideTof();
  } else {
    Serial.println("[tof] Bedside wave detection disabled in NVS ('tof on' to enable).");
  }
}

void loop() {
  feedWatchdog();
  pollSerialCli();
  const uint32_t loopStartMs = millis();
  expireHotspotStaleTimers(loopStartMs);
  pollBedsideTof(loopStartMs, true);
  serviceBedsideToggleLoop(loopStartMs);
  serviceAsyncStaConnectScan();

  if (g_staGotIpEvent.exchange(false)) {
    handleStaGotIpInLoop();
  }
  if (g_staDisconnectedEvent.exchange(false)) {
    g_lastReconnectAttemptMs = millis();
    if (!g_staConnected.load() && g_naptEnabled.exchange(false) && g_apActive.load()) {
      WiFi.AP.enableNAPT(false);
    }
  }

  const uint32_t bootElapsed = static_cast<uint32_t>(millis() - g_bootMs);
  if (!g_apActive.load() && !g_staConnected.load() && !g_staGotIpEvent.load() &&
      isValidApCreds(g_apSsid, g_apPass)) {
    if (!g_staConnecting.load() && !g_staAsyncScanPending &&
        (g_bootApFallbackElapsed || bootElapsed >= AP_FALLBACK_DELAY_MS)) {
      Serial.println("[ap] STA still down after 45s; starting fallback SoftAP on ch 1...");
      if (!g_staConnected.load() && !g_staGotIpEvent.load()) {
        startOrUpdateSoftAp(1, IPAddress(8, 8, 8, 8));
      }
    } else if (g_bootApFallbackElapsed || bootElapsed >= AP_FALLBACK_FORCE_MS) {
      if (!g_staConnected.load() && !g_staGotIpEvent.load()) {
        resetStaBeforeConnect();
        g_lastReconnectAttemptMs = millis();
        Serial.println("[ap] Forcing fallback SoftAP after 60s; reset pending STA.");
        startOrUpdateSoftAp(1, IPAddress(8, 8, 8, 8));
      }
    }
  }

  if (!g_staConnected.load() && !g_staGotIpEvent.load() && hasStaCreds() &&
      !g_staAsyncScanPending) {
    const uint32_t downSince = g_staDownSinceMs.load();
    const bool connecting = g_staConnecting.load();
    const uint32_t connectStart = g_connectStartMs.load();
    const uint32_t checkNow = millis();
    if (downSince != 0 &&
        static_cast<int32_t>(checkNow - downSince) >= static_cast<int32_t>(WATCHDOG_REBOOT_MS)) {
      if (g_apActive.load() || getApClientCount() > 0U || g_tofReady) {
        Serial.println(
            "[watchdog] Upstream STA down >5m; resetting STA in-place (SoftAP & ToF preserved).");
        resetStaBeforeConnect();
        g_reconnectAttempt = 0;
        g_modeCycle = 0;
        g_hasLastPinnedBssid = false;
        g_hasCachedGoodBssid = false;
        g_staDownSinceMs.store(nonZeroMillis());
        g_lastReconnectAttemptMs = checkNow;
      } else {
        Serial.println("[watchdog] Upstream down >5m; rebooting...");
        resetStaBeforeConnect();
        Serial.flush();
        delay(100);
        esp_restart();
      }
    }
    const bool connectTimedOut =
        !connecting ||
        static_cast<int32_t>(checkNow - connectStart) >= static_cast<int32_t>(CONNECT_TIMEOUT_MS);
    if (connectTimedOut &&
        static_cast<uint32_t>(checkNow - g_lastReconnectAttemptMs) >= currentReconnectBackoffMs()) {
      connectSta(false);
    }
  }

  const uint32_t now = millis();
  syncSerialUnlockedFlag(now);
  if (g_apActive.load() &&
      (g_aclSweepPending.exchange(false) ||
       static_cast<uint32_t>(now - g_lastAclSweepMs) >= ACL_SWEEP_INTERVAL_MS)) {
    g_lastAclSweepMs = now;
    enforceAclOnConnectedClients();
  }
  static uint32_t g_lastNaptRetryMs = 0;
  if (g_staConnected.load() && g_apActive.load() && !g_naptEnabled.load() &&
      static_cast<uint32_t>(now - g_lastNaptRetryMs) >= 5000UL) {
    g_lastNaptRetryMs = now;
    const bool naptOk = WiFi.AP.enableNAPT(true);
    g_naptEnabled.store(naptOk);
    if (naptOk && !g_staConnected.load()) {
      WiFi.AP.enableNAPT(false);
      g_naptEnabled.store(false);
    } else if (naptOk) {
      Serial.println("[nat] NAPT retry succeeded (napt=ON).");
    }
  }
  if (ESP.getFreeHeap() < LOW_HEAP_BYTES) {
    if (!g_lowHeapActive) {
      g_lowHeapActive = true;
      g_lowHeapSinceMs = now;
    } else if (static_cast<uint32_t>(now - g_lowHeapSinceMs) >= LOW_HEAP_REBOOT_MS) {
      Serial.println("[watchdog] Sustained low heap (<20KB for 30s); rebooting...");
      resetStaBeforeConnect();
      Serial.flush();
      delay(100);
      esp_restart();
    }
  } else {
    g_lowHeapActive = false;
  }

  if (static_cast<uint32_t>(now - g_lastHealthLogMs) >= HEALTH_LOG_MS) {
    g_lastHealthLogMs = now;
    Serial.printf(
      "[health] sta_ok=%d ip=%s rssi=%d napt=%d clients=%u free_heap=%lu\n",
      g_staConnected.load() ? 1 : 0,
      g_staConnected.load() ? WiFi.localIP().toString().c_str() : "0.0.0.0",
      g_staConnected.load() ? WiFi.RSSI() : 0,
      g_naptEnabled.load() ? 1 : 0,
      getApClientCount(),
      static_cast<unsigned long>(ESP.getFreeHeap())
    );
  }

  delay((g_tofReady || hasPendingBedsideDelivery() || g_staAsyncScanPending) ? 2 : 10);
}
