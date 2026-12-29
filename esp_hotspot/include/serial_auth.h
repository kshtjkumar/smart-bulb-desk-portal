#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace hotspot {

static constexpr size_t kMasterPassMinLen = 8U;
static constexpr size_t kMasterPassMaxLen = 64U;
static constexpr size_t kSaltBytes = 16U;
static constexpr size_t kSaltHexLen = kSaltBytes * 2U;  // 32 hex chars
static constexpr size_t kHashHexLen = 64U;              // SHA-256 = 32 bytes = 64 hex chars
static constexpr size_t kPackedAuthLen = kSaltHexLen + 1U + kHashHexLen;  // "salt:hash" = 97 chars
static constexpr uint32_t kAutoRelockIdleMs = 300000UL; // 5 minutes
static constexpr uint8_t kLockoutThreshold = 3U;
static constexpr uint32_t kShortLockoutMs = 30000UL;    // 30s after 3..5 consecutive failures
static constexpr uint32_t kLongLockoutMs = 120000UL;    // 120s after >=6 consecutive failures

inline void secureZero(void* ptr, size_t len) {
  if (!ptr || len == 0U) {
    return;
  }
  volatile uint8_t* p = static_cast<volatile uint8_t*>(ptr);
  while (len-- > 0U) {
    *p++ = 0U;
  }
}

namespace detail {

inline uint32_t rotr32(uint32_t x, unsigned n) {
  return (x >> n) | (x << (32U - n));
}

inline void sha256Compress(uint32_t state[8], const uint8_t block[64]) {
  static constexpr uint32_t kK[64] = {
      0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U,
      0xab1c5ed5U, 0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU,
      0x9bdc06a7U, 0xc19bf174U, 0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU,
      0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU, 0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
      0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U, 0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU,
      0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U, 0xa2bfe8a1U, 0xa81a664bU,
      0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U, 0x19a4c116U,
      0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
      0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U,
      0xc67178f2U};

  uint32_t w[64];
  for (size_t i = 0; i < 16U; ++i) {
    w[i] = (static_cast<uint32_t>(block[i * 4U]) << 24U) |
           (static_cast<uint32_t>(block[i * 4U + 1U]) << 16U) |
           (static_cast<uint32_t>(block[i * 4U + 2U]) << 8U) |
           static_cast<uint32_t>(block[i * 4U + 3U]);
  }
  for (size_t i = 16U; i < 64U; ++i) {
    const uint32_t s0 = rotr32(w[i - 15U], 7U) ^ rotr32(w[i - 15U], 18U) ^ (w[i - 15U] >> 3U);
    const uint32_t s1 = rotr32(w[i - 2U], 17U) ^ rotr32(w[i - 2U], 19U) ^ (w[i - 2U] >> 10U);
    w[i] = w[i - 16U] + s0 + w[i - 7U] + s1;
  }

  uint32_t a = state[0];
  uint32_t b = state[1];
  uint32_t c = state[2];
  uint32_t d = state[3];
  uint32_t e = state[4];
  uint32_t f = state[5];
  uint32_t g = state[6];
  uint32_t h = state[7];

  for (size_t i = 0; i < 64U; ++i) {
    const uint32_t s1 = rotr32(e, 6U) ^ rotr32(e, 11U) ^ rotr32(e, 25U);
    const uint32_t ch = (e & f) ^ ((~e) & g);
    const uint32_t temp1 = h + s1 + ch + kK[i] + w[i];
    const uint32_t s0 = rotr32(a, 2U) ^ rotr32(a, 13U) ^ rotr32(a, 22U);
    const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    const uint32_t temp2 = s0 + maj;

    h = g;
    g = f;
    f = e;
    e = d + temp1;
    d = c;
    c = b;
    b = a;
    a = temp1 + temp2;
  }

  state[0] += a;
  state[1] += b;
  state[2] += c;
  state[3] += d;
  state[4] += e;
  state[5] += f;
  state[6] += g;
  state[7] += h;
  secureZero(w, sizeof(w));
}

}  // namespace detail

inline void sha256(const uint8_t* data, size_t len, uint8_t outDigest[32]) {
  uint32_t state[8] = {
      0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
      0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};

  uint8_t block[64]{};
  size_t offset = 0U;
  while (len - offset >= 64U) {
    detail::sha256Compress(state, data + offset);
    offset += 64U;
  }

  const size_t rem = len - offset;
  if (rem > 0U && data) {
    std::memcpy(block, data + offset, rem);
  }
  block[rem] = 0x80U;
  if (rem >= 56U) {
    detail::sha256Compress(state, block);
    std::memset(block, 0, sizeof(block));
  }

  const uint64_t bitLen = static_cast<uint64_t>(len) * 8ULL;
  for (size_t i = 0; i < 8U; ++i) {
    block[63U - i] = static_cast<uint8_t>((bitLen >> (i * 8U)) & 0xFFU);
  }
  detail::sha256Compress(state, block);

  for (size_t i = 0; i < 8U; ++i) {
    outDigest[i * 4U] = static_cast<uint8_t>((state[i] >> 24U) & 0xFFU);
    outDigest[i * 4U + 1U] = static_cast<uint8_t>((state[i] >> 16U) & 0xFFU);
    outDigest[i * 4U + 2U] = static_cast<uint8_t>((state[i] >> 8U) & 0xFFU);
    outDigest[i * 4U + 3U] = static_cast<uint8_t>(state[i] & 0xFFU);
  }
  secureZero(block, sizeof(block));
  secureZero(state, sizeof(state));
}

inline void bytesToLowerHex(const uint8_t* data, size_t len, char* outHex) {
  static constexpr char kHex[] = "0123456789abcdef";
  for (size_t i = 0; i < len; ++i) {
    outHex[i * 2U] = kHex[(data[i] >> 4U) & 0x0FU];
    outHex[i * 2U + 1U] = kHex[data[i] & 0x0FU];
  }
  outHex[len * 2U] = '\0';
}

inline bool isLowerHexExact(const char* s, size_t expectedLen) {
  if (!s) {
    return false;
  }
  size_t i = 0;
  for (; i < expectedLen; ++i) {
    const char c = s[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
      return false;
    }
  }
  return s[expectedLen] == '\0';
}

inline bool isValidMasterPassword(const char* pass) {
  if (!pass) {
    return false;
  }
  const size_t len = std::strlen(pass);
  if (len < kMasterPassMinLen || len > kMasterPassMaxLen) {
    return false;
  }
  for (size_t i = 0; i < len; ++i) {
    const unsigned char c = static_cast<unsigned char>(pass[i]);
    // Printable non-space ASCII only (0x21..0x7E)
    if (c < 0x21U || c > 0x7EU) {
      return false;
    }
  }
  return true;
}

inline bool constantTimeEqual(const char* a, const char* b, size_t len) {
  if (!a || !b) {
    return false;
  }
  volatile uint8_t diff = 0U;
  for (size_t i = 0; i < len; ++i) {
    diff = static_cast<uint8_t>(diff | static_cast<uint8_t>(a[i] ^ b[i]));
  }
  return diff == 0U;
}

inline bool computeSaltedPasswordHash(const char* saltHex,
                                      const char* password,
                                      char outHashHex[kHashHexLen + 1U]) {
  if (!isLowerHexExact(saltHex, kSaltHexLen) || !password || !outHashHex) {
    return false;
  }
  const size_t passLen = std::strlen(password);
  if (passLen == 0U || passLen > kMasterPassMaxLen) {
    return false;
  }
  uint8_t buf[kSaltHexLen + 1U + kMasterPassMaxLen];
  std::memcpy(buf, saltHex, kSaltHexLen);
  buf[kSaltHexLen] = static_cast<uint8_t>(':');
  std::memcpy(buf + kSaltHexLen + 1U, password, passLen);

  uint8_t digest[32];
  sha256(buf, kSaltHexLen + 1U + passLen, digest);
  secureZero(buf, sizeof(buf));
  bytesToLowerHex(digest, sizeof(digest), outHashHex);
  secureZero(digest, sizeof(digest));
  return true;
}

enum class UnlockResult : uint8_t {
  Ok = 0,
  NotConfigured = 1,
  InvalidPassword = 2,
  LockedOut = 3,
};

class SerialAuth {
 public:
  bool isConfigured() const { return configured_; }

  bool isUnlocked(uint32_t nowMs) {
    if (!configured_) {
      return true;
    }
    if (lockoutActive_ &&
        static_cast<uint32_t>(nowMs - lockoutStartMs_) >= lockoutDurationMs_) {
      lockoutActive_ = false;
      lockoutDurationMs_ = 0UL;
    }
    if (unlocked_ &&
        static_cast<uint32_t>(nowMs - lastActivityMs_) >= kAutoRelockIdleMs) {
      unlocked_ = false;
    }
    return unlocked_;
  }

  bool isUnlockedPeek(uint32_t nowMs) const {
    if (!configured_) {
      return true;
    }
    if (!unlocked_) {
      return false;
    }
    return static_cast<uint32_t>(nowMs - lastActivityMs_) < kAutoRelockIdleMs;
  }

  void touchActivity(uint32_t nowMs) {
    if (configured_ && unlocked_) {
      lastActivityMs_ = nowMs;
    }
  }

  void lock() {
    if (configured_) {
      unlocked_ = false;
    }
  }

  void clear() {
    configured_ = false;
    unlocked_ = false;
    failedAttempts_ = 0U;
    lockoutActive_ = false;
    lockoutStartMs_ = 0UL;
    lockoutDurationMs_ = 0UL;
    secureZero(saltHex_, sizeof(saltHex_));
    secureZero(hashHex_, sizeof(hashHex_));
  }

  bool loadFromHex(const char* saltHex, const char* hashHex) {
    clear();
    if (!isLowerHexExact(saltHex, kSaltHexLen) || !isLowerHexExact(hashHex, kHashHexLen)) {
      return false;
    }
    std::memcpy(saltHex_, saltHex, kSaltHexLen + 1U);
    std::memcpy(hashHex_, hashHex, kHashHexLen + 1U);
    configured_ = true;
    unlocked_ = false;  // Always boot locked when master password is configured
    return true;
  }

  bool loadFromPacked(const char* packed) {
    clear();
    if (!packed || std::strlen(packed) != kPackedAuthLen || packed[kSaltHexLen] != ':') {
      return false;
    }
    char s[kSaltHexLen + 1U];
    char h[kHashHexLen + 1U];
    std::memcpy(s, packed, kSaltHexLen);
    s[kSaltHexLen] = '\0';
    std::memcpy(h, packed + kSaltHexLen + 1U, kHashHexLen);
    h[kHashHexLen] = '\0';
    const bool ok = loadFromHex(s, h);
    secureZero(s, sizeof(s));
    secureZero(h, sizeof(h));
    return ok;
  }

  bool formatPacked(char outBuf[kPackedAuthLen + 1U]) const {
    if (!configured_ || !outBuf) {
      return false;
    }
    std::memcpy(outBuf, saltHex_, kSaltHexLen);
    outBuf[kSaltHexLen] = ':';
    std::memcpy(outBuf + kSaltHexLen + 1U, hashHex_, kHashHexLen);
    outBuf[kPackedAuthLen] = '\0';
    return true;
  }

  bool setPassword(const uint8_t saltBytes[kSaltBytes], const char* password, uint32_t nowMs) {
    if (!saltBytes || !isValidMasterPassword(password)) {
      return false;
    }
    char newSalt[kSaltHexLen + 1U];
    char newHash[kHashHexLen + 1U];
    bytesToLowerHex(saltBytes, kSaltBytes, newSalt);
    if (!computeSaltedPasswordHash(newSalt, password, newHash)) {
      secureZero(newSalt, sizeof(newSalt));
      secureZero(newHash, sizeof(newHash));
      return false;
    }
    std::memcpy(saltHex_, newSalt, kSaltHexLen + 1U);
    std::memcpy(hashHex_, newHash, kHashHexLen + 1U);
    secureZero(newSalt, sizeof(newSalt));
    secureZero(newHash, sizeof(newHash));
    configured_ = true;
    unlocked_ = true;
    lastActivityMs_ = nowMs;
    failedAttempts_ = 0U;
    lockoutActive_ = false;
    lockoutStartMs_ = 0UL;
    lockoutDurationMs_ = 0UL;
    return true;
  }

  uint32_t lockoutRemainingMs(uint32_t nowMs) const {
    if (!lockoutActive_) {
      return 0UL;
    }
    const uint32_t elapsed = static_cast<uint32_t>(nowMs - lockoutStartMs_);
    return (elapsed < lockoutDurationMs_) ? (lockoutDurationMs_ - elapsed) : 0UL;
  }

  UnlockResult tryUnlock(const char* password, uint32_t nowMs) {
    if (!configured_) {
      return UnlockResult::NotConfigured;
    }
    if (lockoutActive_) {
      if (static_cast<uint32_t>(nowMs - lockoutStartMs_) < lockoutDurationMs_) {
        return UnlockResult::LockedOut;
      }
      lockoutActive_ = false;
      lockoutDurationMs_ = 0UL;
    }
    char candidateHash[kHashHexLen + 1U];
    const bool hashed =
        password && computeSaltedPasswordHash(saltHex_, password, candidateHash);
    const bool match = hashed && constantTimeEqual(candidateHash, hashHex_, kHashHexLen);
    secureZero(candidateHash, sizeof(candidateHash));
    if (match) {
      unlocked_ = true;
      lastActivityMs_ = nowMs;
      failedAttempts_ = 0U;
      lockoutActive_ = false;
      lockoutStartMs_ = 0UL;
      lockoutDurationMs_ = 0UL;
      return UnlockResult::Ok;
    }
    if (failedAttempts_ < 255U) {
      ++failedAttempts_;
    }
    if (failedAttempts_ >= kLockoutThreshold) {
      const uint32_t penaltyMs =
          (failedAttempts_ >= 6U) ? kLongLockoutMs : kShortLockoutMs;
      lockoutActive_ = true;
      lockoutStartMs_ = nowMs;
      lockoutDurationMs_ = penaltyMs;
    }
    return UnlockResult::InvalidPassword;
  }

  uint8_t failedAttempts() const { return failedAttempts_; }
  const char* saltHex() const { return saltHex_; }
  const char* hashHex() const { return hashHex_; }

 private:
  bool configured_ = false;
  bool unlocked_ = false;
  uint32_t lastActivityMs_ = 0UL;
  uint8_t failedAttempts_ = 0U;
  bool lockoutActive_ = false;
  uint32_t lockoutStartMs_ = 0UL;
  uint32_t lockoutDurationMs_ = 0UL;
  char saltHex_[kSaltHexLen + 1U]{};
  char hashHex_[kHashHexLen + 1U]{};
};

}  // namespace hotspot
