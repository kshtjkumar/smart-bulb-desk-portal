#pragma once

#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace hotspot {

using MacAddr = std::array<uint8_t, 6>;

static constexpr size_t kMaxAclEntries = 16U;

inline int hexNibble(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return 10 + (c - 'a');
  }
  if (c >= 'A' && c <= 'F') {
    return 10 + (c - 'A');
  }
  return -1;
}

inline bool isUnicastClientMac(const MacAddr& mac) {
  bool allZero = true;
  bool allFF = true;
  for (uint8_t b : mac) {
    if (b != 0x00U) {
      allZero = false;
    }
    if (b != 0xFFU) {
      allFF = false;
    }
  }
  if (allZero || allFF) {
    return false;
  }
  // IEEE 802 I/G bit (LSB of first octet): 0 = unicast, 1 = multicast
  return (mac[0] & 0x01U) == 0U;
}

inline bool parseMac(const char* raw, MacAddr& out) {
  if (!raw) {
    return false;
  }
  while (*raw != '\0' && std::isspace(static_cast<unsigned char>(*raw))) {
    ++raw;
  }
  size_t len = std::strlen(raw);
  while (len > 0U && std::isspace(static_cast<unsigned char>(raw[len - 1U]))) {
    --len;
  }

  MacAddr parsed{};
  if (len == 12U) {
    for (size_t i = 0; i < 6U; ++i) {
      const int hi = hexNibble(raw[i * 2U]);
      const int lo = hexNibble(raw[i * 2U + 1U]);
      if (hi < 0 || lo < 0) {
        return false;
      }
      parsed[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
  } else if (len == 17U) {
    const char sep = raw[2];
    if (sep != ':' && sep != '-') {
      return false;
    }
    for (size_t i = 0; i < 6U; ++i) {
      const size_t pos = i * 3U;
      const int hi = hexNibble(raw[pos]);
      const int lo = hexNibble(raw[pos + 1U]);
      if (hi < 0 || lo < 0) {
        return false;
      }
      if (i < 5U && raw[pos + 2U] != sep) {
        return false;
      }
      parsed[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
  } else {
    return false;
  }

  if (!isUnicastClientMac(parsed)) {
    return false;
  }
  out = parsed;
  return true;
}

inline void formatMac(const MacAddr& mac, char* buf, size_t len) {
  if (!buf || len == 0U) {
    return;
  }
  std::snprintf(buf, len, "%02X:%02X:%02X:%02X:%02X:%02X",
                mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

inline void formatMacRaw(const uint8_t mac[6], char* buf, size_t len) {
  if (!buf || len == 0U) {
    return;
  }
  if (!mac) {
    std::snprintf(buf, len, "00:00:00:00:00:00");
    return;
  }
  std::snprintf(buf, len, "%02X:%02X:%02X:%02X:%02X:%02X",
                mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

inline MacAddr fromRawMac(const uint8_t mac[6]) {
  MacAddr out{};
  if (mac) {
    for (size_t i = 0; i < 6U; ++i) {
      out[i] = mac[i];
    }
  }
  return out;
}

class MacAllowlist {
 public:
  bool enabled() const { return enabled_; }
  size_t count() const { return count_; }
  bool empty() const { return count_ == 0U; }
  bool full() const { return count_ >= kMaxAclEntries; }

  const MacAddr& at(size_t idx) const { return entries_[idx]; }

  bool contains(const MacAddr& mac) const {
    for (size_t i = 0; i < count_; ++i) {
      if (entries_[i] == mac) {
        return true;
      }
    }
    return false;
  }

  bool isAllowed(const MacAddr& mac) const {
    if (!enabled_) {
      return true;
    }
    return contains(mac);
  }

  bool isAllowedRaw(const uint8_t mac[6]) const {
    if (!enabled_) {
      return true;
    }
    if (!mac) {
      return false;
    }
    return contains(fromRawMac(mac));
  }

  // Returns true if added or already present; false if invalid MAC or list full.
  bool add(const MacAddr& mac, bool* outAlreadyPresent = nullptr) {
    if (outAlreadyPresent) {
      *outAlreadyPresent = false;
    }
    if (!isUnicastClientMac(mac)) {
      return false;
    }
    if (contains(mac)) {
      if (outAlreadyPresent) {
        *outAlreadyPresent = true;
      }
      return true;
    }
    if (count_ >= kMaxAclEntries) {
      return false;
    }
    entries_[count_++] = mac;
    return true;
  }

  // Returns true if removed. Auto-disables ACL if the last entry was removed.
  bool remove(const MacAddr& mac, bool* outAutoDisabled = nullptr) {
    if (outAutoDisabled) {
      *outAutoDisabled = false;
    }
    for (size_t i = 0; i < count_; ++i) {
      if (entries_[i] == mac) {
        for (size_t j = i + 1U; j < count_; ++j) {
          entries_[j - 1U] = entries_[j];
        }
        --count_;
        if (count_ == 0U && enabled_) {
          enabled_ = false;
          if (outAutoDisabled) {
            *outAutoDisabled = true;
          }
        }
        return true;
      }
    }
    return false;
  }

  void clear() {
    count_ = 0U;
    enabled_ = false;
  }

  // Refuses enabling when allowlist is empty to prevent self-lockout.
  bool setEnabled(bool en) {
    if (en && count_ == 0U) {
      return false;
    }
    enabled_ = en;
    return true;
  }

  std::string serialize() const {
    std::string out;
    out.reserve(count_ * 13U);
    char hex[13];
    for (size_t i = 0; i < count_; ++i) {
      if (i > 0U) {
        out.push_back(',');
      }
      std::snprintf(hex, sizeof(hex), "%02X%02X%02X%02X%02X%02X",
                    entries_[i][0], entries_[i][1], entries_[i][2],
                    entries_[i][3], entries_[i][4], entries_[i][5]);
      out.append(hex);
    }
    return out;
  }

  void deserialize(const char* raw) {
    count_ = 0U;
    if (!raw || raw[0] == '\0') {
      enabled_ = false;
      return;
    }
    const char* p = raw;
    while (*p != '\0' && count_ < kMaxAclEntries) {
      const char* comma = std::strchr(p, ',');
      const size_t tokLen = comma ? static_cast<size_t>(comma - p) : std::strlen(p);
      if (tokLen > 0U && tokLen < 32U) {
        char token[32];
        std::memcpy(token, p, tokLen);
        token[tokLen] = '\0';
        MacAddr mac{};
        if (parseMac(token, mac)) {
          add(mac);
        }
      }
      if (!comma) {
        break;
      }
      p = comma + 1;
    }
    if (count_ == 0U) {
      enabled_ = false;
    }
  }

 private:
  MacAddr entries_[kMaxAclEntries]{};
  size_t count_ = 0U;
  bool enabled_ = false;
};

}  // namespace hotspot
