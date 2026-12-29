#include <cassert>
#include <cstdio>
#include <cstring>

#include "serial_auth.h"

int main() {
  using namespace hotspot;
  int checks = 0;

  // 1. FIPS 180-4 SHA-256 NIST test vectors
  uint8_t dig[32];
  char hex[65];

  sha256(reinterpret_cast<const uint8_t*>(""), 0, dig);
  bytesToLowerHex(dig, 32, hex);
  assert(std::strcmp(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);
  checks++;

  sha256(reinterpret_cast<const uint8_t*>("abc"), 3, dig);
  bytesToLowerHex(dig, 32, hex);
  assert(std::strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
  checks++;

  const char* vec3 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
  sha256(reinterpret_cast<const uint8_t*>(vec3), std::strlen(vec3), dig);
  bytesToLowerHex(dig, 32, hex);
  assert(std::strcmp(hex, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1") == 0);
  checks++;

  // 2. Password validation
  assert(!isValidMasterPassword(nullptr));
  assert(!isValidMasterPassword(""));
  assert(!isValidMasterPassword("1234567"));       // < 8
  assert(!isValidMasterPassword("has space123"));  // space disallowed
  assert(!isValidMasterPassword("ctrl\nchar123")); // control char disallowed
  assert(isValidMasterPassword("Str0ng!Pass"));
  char max64[65];
  std::memset(max64, 'A', 64);
  max64[64] = '\0';
  assert(isValidMasterPassword(max64));
  char over65[66];
  std::memset(over65, 'A', 65);
  over65[65] = '\0';
  assert(!isValidMasterPassword(over65));
  checks += 8;

  // 3. Unconfigured defaults unlocked
  SerialAuth auth;
  assert(!auth.isConfigured());
  assert(auth.isUnlocked(1000UL));
  assert(auth.tryUnlock("anything", 1000UL) == UnlockResult::NotConfigured);
  checks += 3;

  // 4. Set password -> stays unlocked, produces salted hash, reloads locked on boot
  const uint8_t salt[kSaltBytes] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
  assert(!auth.setPassword(salt, "short", 1000UL));
  assert(!auth.isConfigured());
  assert(auth.setPassword(salt, "MyMaster#2026", 1000UL));
  assert(auth.isConfigured());
  assert(auth.isUnlocked(1000UL));
  assert(isLowerHexExact(auth.saltHex(), kSaltHexLen));
  assert(isLowerHexExact(auth.hashHex(), kHashHexLen));
  checks += 7;

  // Reload into fresh instance (simulates reboot) -> must boot LOCKED
  SerialAuth rebooted;
  assert(rebooted.loadFromHex(auth.saltHex(), auth.hashHex()));
  assert(rebooted.isConfigured());
  assert(!rebooted.isUnlocked(5000UL));
  assert(!rebooted.isUnlockedPeek(5000UL));
  checks += 4;

  // 5. Failed unlock attempts + 30s lockout after 3rd fail + 120s after 6th fail
  assert(rebooted.tryUnlock("WrongPass1", 5000UL) == UnlockResult::InvalidPassword);
  assert(rebooted.failedAttempts() == 1U && rebooted.lockoutRemainingMs(5000UL) == 0UL);
  assert(rebooted.tryUnlock("WrongPass2", 6000UL) == UnlockResult::InvalidPassword);
  assert(rebooted.failedAttempts() == 2U && rebooted.lockoutRemainingMs(6000UL) == 0UL);
  assert(rebooted.tryUnlock("WrongPass3", 7000UL) == UnlockResult::InvalidPassword);
  assert(rebooted.failedAttempts() == 3U && rebooted.lockoutRemainingMs(7000UL) == kShortLockoutMs);
  // Even correct password rejected during active lockout
  assert(rebooted.tryUnlock("MyMaster#2026", 17000UL) == UnlockResult::LockedOut);
  assert(rebooted.lockoutRemainingMs(17000UL) == 20000UL);
  // After 30s lockout expires -> wrong tries 4, 5, 6 trigger 120s lockout
  assert(rebooted.tryUnlock("Wrong4", 37000UL) == UnlockResult::InvalidPassword);
  assert(rebooted.tryUnlock("Wrong5", 67000UL) == UnlockResult::InvalidPassword);
  assert(rebooted.tryUnlock("Wrong6", 97000UL) == UnlockResult::InvalidPassword);
  assert(rebooted.failedAttempts() == 6U && rebooted.lockoutRemainingMs(97000UL) == kLongLockoutMs);
  // After 120s expires -> correct password unlocks and resets counter
  assert(rebooted.tryUnlock("MyMaster#2026", 217000UL) == UnlockResult::Ok);
  assert(rebooted.isUnlocked(217000UL));
  assert(rebooted.failedAttempts() == 0U && rebooted.lockoutRemainingMs(217000UL) == 0UL);
  checks += 15;

  // 6. Idle auto-relock after 5 minutes (including touchActivity & uint32 wraparound)
  const uint32_t wrapBase = 0xFFFFFF00U;
  rebooted.touchActivity(wrapBase);
  assert(rebooted.isUnlocked(static_cast<uint32_t>(wrapBase + 100000U)));  // wrapped across 32-bit boundary
  assert(!rebooted.isUnlocked(static_cast<uint32_t>(wrapBase + kAutoRelockIdleMs)));
  checks += 2;

  // 7. Manual lock & clear + corrupt NVS rejection
  assert(rebooted.tryUnlock("MyMaster#2026", 500000UL) == UnlockResult::Ok);
  rebooted.lock();
  assert(!rebooted.isUnlocked(500001UL));
  rebooted.clear();
  assert(!rebooted.isConfigured() && rebooted.isUnlocked(500002UL));
  assert(!rebooted.loadFromHex("short", auth.hashHex()));
  assert(!rebooted.loadFromHex(auth.saltHex(), "BADHASH"));
  assert(!rebooted.isConfigured());
  checks += 6;

  // 8. Packed atomic NVS round-trip ("salt:hash") + malformed packed rejection
  char packed[kPackedAuthLen + 1U];
  assert(auth.formatPacked(packed));
  assert(std::strlen(packed) == kPackedAuthLen && packed[kSaltHexLen] == ':');
  assert(rebooted.loadFromPacked(packed));
  assert(rebooted.isConfigured() && !rebooted.isUnlocked(1000UL));
  assert(rebooted.tryUnlock("MyMaster#2026", 1000UL) == UnlockResult::Ok);
  assert(!rebooted.loadFromPacked(nullptr));
  assert(!rebooted.loadFromPacked("short:hash"));
  packed[kSaltHexLen] = '-';
  assert(!rebooted.loadFromPacked(packed));
  checks += 8;

  // 9. Lockout 32-bit wraparound & periodic isUnlocked() expiry (prevents 24.85-day trap)
  assert(rebooted.loadFromHex(auth.saltHex(), auth.hashHex()));
  const uint32_t t0 = 0xFFFFF000U;
  assert(rebooted.tryUnlock("bad1", t0) == UnlockResult::InvalidPassword);
  assert(rebooted.tryUnlock("bad2", static_cast<uint32_t>(t0 + 100U)) == UnlockResult::InvalidPassword);
  assert(rebooted.tryUnlock("bad3", static_cast<uint32_t>(t0 + 200U)) == UnlockResult::InvalidPassword);
  assert(rebooted.lockoutRemainingMs(static_cast<uint32_t>(t0 + 10200U)) == 20000UL);
  assert(rebooted.tryUnlock("MyMaster#2026", static_cast<uint32_t>(t0 + 10200U)) == UnlockResult::LockedOut);
  // Periodic isUnlocked() tick after 30s expires lockout cleanly across wraparound
  assert(!rebooted.isUnlocked(static_cast<uint32_t>(t0 + 200U + kShortLockoutMs)));
  assert(rebooted.lockoutRemainingMs(static_cast<uint32_t>(t0 + 200U + kShortLockoutMs)) == 0UL);
  // Even 30 days later (past 2^31 ms), lockout stays expired and valid password unlocks
  assert(rebooted.tryUnlock("MyMaster#2026", static_cast<uint32_t>(t0 + 0x90000000U)) == UnlockResult::Ok);
  checks += 8;

  std::printf("PASS: SerialAuth (%d/%d assertions passed)\n", checks, checks);
  return 0;
}
