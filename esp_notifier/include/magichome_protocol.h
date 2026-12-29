#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace magichome {

enum class RgbFrameKind : uint8_t {
  Bytes7 = 7,
  Bytes8 = 8,
  Bytes9 = 9,
};

constexpr uint8_t kModeWiringTransition = 0x5E;
constexpr uint8_t kModeCustomPattern = 0x60;
constexpr uint8_t kModeStaticColor = 0x61;

constexpr uint8_t kTransitionGradual = 0x3A;
constexpr uint8_t kTransitionJump = 0x3B;
constexpr uint8_t kTransitionStrobe = 0x3C;
constexpr size_t kCustomPatternPacketLen = 70U;
constexpr size_t kStatusFrameLen = 14U;
constexpr size_t kMaxStatusStreamScanBytes = 64U;

struct StripStatus {
  bool valid = false;
  uint8_t modelType = 0;
  bool powerOn = false;
  uint8_t mode = 0;
  uint8_t wiringNum = 0;
  uint8_t speed = 0;
  uint8_t r = 0;
  uint8_t g = 0;
  uint8_t b = 0;
  uint8_t warmWhite = 0;
  uint8_t version = 0;
};

inline bool isWiringTransitionActive(const StripStatus& st) {
  return st.valid && st.mode == kModeWiringTransition;
}

inline const char* wiringToString(uint8_t wiringNum) {
  switch (wiringNum) {
    case 1:
      return "RGB";
    case 2:
      return "GRB";
    case 3:
      return "BRG";
    default:
      return "UNKNOWN";
  }
}

inline uint8_t checksum(const uint8_t* data, size_t len) {
  if (!data) {
    return 0;
  }
  uint32_t acc = 0;
  for (size_t i = 0; i < len; ++i) {
    acc += data[i];
  }
  return static_cast<uint8_t>(acc & 0xFFU);
}

inline size_t buildWiringPacket(uint8_t wiringNum, uint8_t out[5]) {
  if (!out || wiringNum < 1U || wiringNum > 3U) {
    return 0;
  }
  out[0] = 0x62;
  out[1] = 0x00;
  out[2] = wiringNum;
  out[3] = 0x0F;
  out[4] = checksum(out, 4);
  return 5;
}

inline size_t buildStatusQuery(uint8_t out[4]) {
  if (!out) {
    return 0;
  }
  out[0] = 0x81;
  out[1] = 0x8A;
  out[2] = 0x8B;
  out[3] = checksum(out, 3);
  return 4;
}

inline size_t buildPowerPacket(bool on, uint8_t out[4]) {
  if (!out) {
    return 0;
  }
  out[0] = 0x71;
  out[1] = on ? 0x23 : 0x24;
  out[2] = 0x0F;
  out[3] = checksum(out, 3);
  return 4;
}

inline size_t buildRgbPacket(uint8_t r, uint8_t g, uint8_t b, RgbFrameKind kind, uint8_t out[9]) {
  if (!out) {
    return 0;
  }
  out[0] = 0x31;
  out[1] = r;
  out[2] = g;
  out[3] = b;
  out[4] = 0x00;
  size_t bodyLen = 0;
  switch (kind) {
    case RgbFrameKind::Bytes7:
      out[5] = 0x0F;
      bodyLen = 6;
      break;
    case RgbFrameKind::Bytes9:
      out[5] = 0x00;
      out[6] = 0xF0;
      out[7] = 0x0F;
      bodyLen = 8;
      break;
    case RgbFrameKind::Bytes8:
    default:
      out[5] = 0xF0;
      out[6] = 0x0F;
      bodyLen = 7;
      break;
  }
  out[bodyLen] = checksum(out, bodyLen);
  return bodyLen + 1U;
}

inline bool isValidTransitionCode(uint8_t transitionCode) {
  return transitionCode == kTransitionGradual || transitionCode == kTransitionJump ||
         transitionCode == kTransitionStrobe;
}

inline size_t buildCustomPatternPacket(const uint8_t* rgbTriplets,
                                       size_t colorCount,
                                       uint8_t speedDelay,
                                       uint8_t transitionCode,
                                       uint8_t out[kCustomPatternPacketLen]) {
  if (!out || !rgbTriplets || colorCount < 1U || colorCount > 16U || speedDelay < 1U ||
      speedDelay > 31U || !isValidTransitionCode(transitionCode)) {
    return 0;
  }
  size_t pos = 0;
  for (size_t i = 0; i < 16U; ++i) {
    if (i < colorCount) {
      out[pos++] = (i == 0U) ? 0x51U : 0x00U;
      out[pos++] = rgbTriplets[i * 3U];
      out[pos++] = rgbTriplets[i * 3U + 1U];
      out[pos++] = rgbTriplets[i * 3U + 2U];
    } else {
      out[pos++] = 0x00U;
      out[pos++] = 0x01U;
      out[pos++] = 0x02U;
      out[pos++] = 0x03U;
    }
  }
  out[pos++] = 0x00U;
  out[pos++] = speedDelay;
  out[pos++] = transitionCode;
  out[pos++] = 0xFFU;
  out[pos++] = 0x0FU;
  out[pos] = checksum(out, kCustomPatternPacketLen - 1U);
  return kCustomPatternPacketLen;
}

inline bool parseStatusResponse(const uint8_t* data, size_t len, StripStatus& out) {
  out = StripStatus{};
  if (!data || len != 14U || data[0] != 0x81) {
    return false;
  }
  if (checksum(data, 13U) != data[13]) {
    return false;
  }
  if (data[2] != 0x23 && data[2] != 0x24) {
    return false;
  }
  out.valid = true;
  out.modelType = data[1];
  out.powerOn = (data[2] == 0x23);
  out.mode = data[3];
  out.wiringNum = static_cast<uint8_t>((data[4] >> 4) & 0x0FU);
  out.speed = data[5];
  out.r = data[6];
  out.g = data[7];
  out.b = data[8];
  out.warmWhite = data[9];
  out.version = data[10];
  return true;
}

/**
 * Scans up to `kMaxStatusStreamScanBytes` (64B) with a 14-byte sliding window to resync
 * on the first valid checksummed `0x81` status frame after leading garbage or echoed bytes.
 */
inline bool findStatusResponseInStream(const uint8_t* buf,
                                       size_t len,
                                       StripStatus& out,
                                       size_t* outOffset = nullptr) {
  out = StripStatus{};
  if (!buf || len < kStatusFrameLen) {
    return false;
  }
  const size_t scanLen = (len > kMaxStatusStreamScanBytes) ? kMaxStatusStreamScanBytes : len;
  for (size_t offset = 0U; offset + kStatusFrameLen <= scanLen; ++offset) {
    if (buf[offset] != 0x81U) {
      continue;
    }
    if (parseStatusResponse(buf + offset, kStatusFrameLen, out)) {
      if (outOffset != nullptr) {
        *outOffset = offset;
      }
      return true;
    }
  }
  out = StripStatus{};
  return false;
}

namespace detail {

inline bool isAsciiSpace(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

inline char toUpperHex(char c) {
  if (c >= '0' && c <= '9') {
    return c;
  }
  if (c >= 'A' && c <= 'F') {
    return c;
  }
  if (c >= 'a' && c <= 'f') {
    return static_cast<char>(c - 'a' + 'A');
  }
  return '\0';
}

inline bool parseStrictIpv4Slice(const char* begin, size_t len, char* outIp, size_t outLen) {
  if (!begin || !outIp || outLen < 16U || len < 7U || len > 15U) {
    return false;
  }
  size_t pos = 0;
  for (int oct = 0; oct < 4; ++oct) {
    if (pos >= len) {
      return false;
    }
    const size_t start = pos;
    uint32_t val = 0;
    while (pos < len && begin[pos] != '.') {
      const char ch = begin[pos];
      if (ch < '0' || ch > '9') {
        return false;
      }
      val = val * 10U + static_cast<uint32_t>(ch - '0');
      if (val > 255U) {
        return false;
      }
      ++pos;
    }
    const size_t digits = pos - start;
    if (digits == 0U || digits > 3U) {
      return false;
    }
    if (digits > 1U && begin[start] == '0') {
      return false;
    }
    if (oct < 3) {
      if (pos >= len || begin[pos] != '.') {
        return false;
      }
      ++pos;
    } else if (pos != len) {
      return false;
    }
  }
  std::memcpy(outIp, begin, len);
  outIp[len] = '\0';
  return true;
}

}  // namespace detail

inline bool parseDiscoveryReply(
    const char* raw, char* outIp, size_t ipLen, char* outMac, size_t macLen) {
  if (!raw || !outIp || ipLen < 16U || !outMac || macLen < 13U) {
    return false;
  }
  outIp[0] = '\0';
  outMac[0] = '\0';

  const char* p = raw;
  while (*p != '\0' && detail::isAsciiSpace(*p)) {
    ++p;
  }
  const char* comma1 = std::strchr(p, ',');
  if (!comma1) {
    return false;
  }
  const char* ipEnd = comma1;
  while (ipEnd > p && detail::isAsciiSpace(ipEnd[-1])) {
    --ipEnd;
  }
  char tmpIp[16];
  if (!detail::parseStrictIpv4Slice(p, static_cast<size_t>(ipEnd - p), tmpIp, sizeof(tmpIp))) {
    return false;
  }

  const char* macStart = comma1 + 1;
  while (*macStart != '\0' && detail::isAsciiSpace(*macStart)) {
    ++macStart;
  }
  const char* comma2 = std::strchr(macStart, ',');
  const char* macEnd = comma2 ? comma2 : (macStart + std::strlen(macStart));
  while (macEnd > macStart && detail::isAsciiSpace(macEnd[-1])) {
    --macEnd;
  }
  if (static_cast<size_t>(macEnd - macStart) != 12U) {
    return false;
  }
  char tmpMac[13];
  for (size_t i = 0; i < 12U; ++i) {
    const char hex = detail::toUpperHex(macStart[i]);
    if (hex == '\0') {
      return false;
    }
    tmpMac[i] = hex;
  }
  tmpMac[12] = '\0';

  std::memcpy(outIp, tmpIp, std::strlen(tmpIp) + 1U);
  std::memcpy(outMac, tmpMac, 13U);
  return true;
}

inline bool parseIpv4Octets(const char* rawIp, uint8_t outOctets[4]) {
  if (!rawIp || !outOctets) {
    return false;
  }
  const size_t len = std::strlen(rawIp);
  char validated[16];
  if (!detail::parseStrictIpv4Slice(rawIp, len, validated, sizeof(validated))) {
    return false;
  }
  size_t pos = 0;
  for (int oct = 0; oct < 4; ++oct) {
    uint32_t val = 0;
    while (pos < len && validated[pos] != '.') {
      val = val * 10U + static_cast<uint32_t>(validated[pos] - '0');
      ++pos;
    }
    outOctets[oct] = static_cast<uint8_t>(val);
    if (oct < 3) {
      ++pos;
    }
  }
  return true;
}

}  // namespace magichome
