#include "tuya_protocol.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#ifdef TUYA_HOST_TEST
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#else
#include <esp_random.h>
#include <mbedtls/aes.h>
#include <mbedtls/gcm.h>
#include <mbedtls/md.h>
#endif

namespace tuya {
namespace {

double clampDouble(double v, double lo, double hi) {
  return std::max(lo, std::min(hi, v));
}

void hsvToRgbUnit(double h, double s, double v, double& outR, double& outG, double& outB) {
  if (s <= 0.0) {
    outR = v;
    outG = v;
    outB = v;
    return;
  }
  double hMod = h - std::floor(h);
  double hf = hMod * 6.0;
  int i = static_cast<int>(std::floor(hf));
  double f = hf - static_cast<double>(i);
  double p = v * (1.0 - s);
  double q = v * (1.0 - s * f);
  double t = v * (1.0 - s * (1.0 - f));
  switch (i % 6) {
    case 0:
      outR = v;
      outG = t;
      outB = p;
      break;
    case 1:
      outR = q;
      outG = v;
      outB = p;
      break;
    case 2:
      outR = p;
      outG = v;
      outB = t;
      break;
    case 3:
      outR = p;
      outG = q;
      outB = v;
      break;
    case 4:
      outR = t;
      outG = p;
      outB = v;
      break;
    default:
      outR = v;
      outG = p;
      outB = q;
      break;
  }
}

void rgbToHsvUnit(double r, double g, double b, double& outH, double& outS, double& outV) {
  double maxC = std::max({r, g, b});
  double minC = std::min({r, g, b});
  outV = maxC;
  if (minC == maxC) {
    outH = 0.0;
    outS = 0.0;
    return;
  }
  double delta = maxC - minC;
  outS = delta / maxC;
  double rc = (maxC - r) / delta;
  double gc = (maxC - g) / delta;
  double bc = (maxC - b) / delta;
  if (r == maxC) {
    outH = bc - gc;
  } else if (g == maxC) {
    outH = 2.0 + rc - bc;
  } else {
    outH = 4.0 + gc - rc;
  }
  outH = outH / 6.0;
  outH = outH - std::floor(outH);
}

#ifdef TUYA_HOST_TEST
struct EvpCtxGuard {
  EVP_CIPHER_CTX* ctx = nullptr;
  EvpCtxGuard() : ctx(EVP_CIPHER_CTX_new()) {}
  ~EvpCtxGuard() {
    if (ctx) {
      EVP_CIPHER_CTX_free(ctx);
    }
  }
  EvpCtxGuard(const EvpCtxGuard&) = delete;
  EvpCtxGuard& operator=(const EvpCtxGuard&) = delete;
};
#else
struct MbedAesGuard {
  mbedtls_aes_context ctx;
  MbedAesGuard() { mbedtls_aes_init(&ctx); }
  ~MbedAesGuard() { mbedtls_aes_free(&ctx); }
  MbedAesGuard(const MbedAesGuard&) = delete;
  MbedAesGuard& operator=(const MbedAesGuard&) = delete;
};

struct MbedGcmGuard {
  mbedtls_gcm_context ctx;
  MbedGcmGuard() { mbedtls_gcm_init(&ctx); }
  ~MbedGcmGuard() { mbedtls_gcm_free(&ctx); }
  MbedGcmGuard(const MbedGcmGuard&) = delete;
  MbedGcmGuard& operator=(const MbedGcmGuard&) = delete;
};
#endif

bool findSubstr(const std::vector<uint8_t>& haystack, const char* needle) {
  const size_t nLen = std::strlen(needle);
  if (nLen == 0 || haystack.size() < nLen) {
    return false;
  }
  const auto* needleU8 = reinterpret_cast<const uint8_t*>(needle);
  return std::search(haystack.begin(), haystack.end(), needleU8, needleU8 + nLen) != haystack.end();
}

}  // namespace

namespace crypto {

uint32_t crc32(const uint8_t* data, size_t len) {
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; ++i) {
    crc ^= static_cast<uint32_t>(data[i]);
    for (int bit = 0; bit < 8; ++bit) {
      const uint32_t mask = static_cast<uint32_t>(-static_cast<int32_t>(crc & 1u));
      crc = (crc >> 1) ^ (0xEDB88320u & mask);
    }
  }
  return crc ^ 0xFFFFFFFFu;
}

bool fillRandom(uint8_t* out, size_t len) {
  if (len == 0) {
    return true;
  }
  if (!out) {
    return false;
  }
#ifdef TUYA_HOST_TEST
  return RAND_bytes(out, static_cast<int>(len)) == 1;
#else
  esp_fill_random(out, len);
  return true;
#endif
}

bool constantTimeEqual(const uint8_t* a, const uint8_t* b, size_t len) {
  if (!a || !b) {
    return false;
  }
  volatile uint8_t diff = 0;
  for (size_t i = 0; i < len; ++i) {
    diff = static_cast<uint8_t>(diff | static_cast<uint8_t>(a[i] ^ b[i]));
  }
  return diff == 0;
}

void pkcs7Pad(const uint8_t* in, size_t len, std::vector<uint8_t>& out) {
  const size_t padLen = 16 - (len % 16);
  out.resize(len + padLen);
  if (len > 0 && in) {
    std::memcpy(out.data(), in, len);
  }
  std::fill(out.begin() + static_cast<std::ptrdiff_t>(len), out.end(), static_cast<uint8_t>(padLen));
}

bool pkcs7Unpad(const uint8_t* in, size_t len, std::vector<uint8_t>& out, bool verifyPadding) {
  if (!in || len == 0 || (len % 16) != 0) {
    return false;
  }
  const uint8_t padLen = in[len - 1];
  if (padLen < 1 || padLen > 16 || static_cast<size_t>(padLen) > len) {
    return false;
  }
  if (verifyPadding) {
    for (size_t i = len - padLen; i < len; ++i) {
      if (in[i] != padLen) {
        return false;
      }
    }
  }
  out.assign(in, in + (len - padLen));
  return true;
}

bool aes128EcbEncrypt(const uint8_t key[16], const uint8_t* pt, size_t len, std::vector<uint8_t>& ct) {
  if ((len % 16) != 0) {
    return false;
  }
  if (len == 0) {
    ct.clear();
    return true;
  }
  if (!key || !pt) {
    return false;
  }
  ct.resize(len);
#ifdef TUYA_HOST_TEST
  EvpCtxGuard guard;
  if (!guard.ctx) {
    return false;
  }
  if (EVP_EncryptInit_ex(guard.ctx, EVP_aes_128_ecb(), nullptr, key, nullptr) != 1) {
    return false;
  }
  EVP_CIPHER_CTX_set_padding(guard.ctx, 0);
  int outLen1 = 0;
  if (EVP_EncryptUpdate(guard.ctx, ct.data(), &outLen1, pt, static_cast<int>(len)) != 1) {
    return false;
  }
  int outLen2 = 0;
  if (EVP_EncryptFinal_ex(guard.ctx, ct.data() + outLen1, &outLen2) != 1) {
    return false;
  }
  ct.resize(static_cast<size_t>(outLen1 + outLen2));
  return ct.size() == len;
#else
  MbedAesGuard guard;
  if (mbedtls_aes_setkey_enc(&guard.ctx, key, 128) != 0) {
    return false;
  }
  for (size_t off = 0; off < len; off += 16) {
    if (mbedtls_aes_crypt_ecb(&guard.ctx, MBEDTLS_AES_ENCRYPT, pt + off, ct.data() + off) != 0) {
      return false;
    }
  }
  return true;
#endif
}

bool aes128EcbDecrypt(const uint8_t key[16], const uint8_t* ct, size_t len, std::vector<uint8_t>& pt) {
  if ((len % 16) != 0) {
    return false;
  }
  if (len == 0) {
    pt.clear();
    return true;
  }
  if (!key || !ct) {
    return false;
  }
  pt.resize(len);
#ifdef TUYA_HOST_TEST
  EvpCtxGuard guard;
  if (!guard.ctx) {
    return false;
  }
  if (EVP_DecryptInit_ex(guard.ctx, EVP_aes_128_ecb(), nullptr, key, nullptr) != 1) {
    return false;
  }
  EVP_CIPHER_CTX_set_padding(guard.ctx, 0);
  int outLen1 = 0;
  if (EVP_DecryptUpdate(guard.ctx, pt.data(), &outLen1, ct, static_cast<int>(len)) != 1) {
    return false;
  }
  int outLen2 = 0;
  if (EVP_DecryptFinal_ex(guard.ctx, pt.data() + outLen1, &outLen2) != 1) {
    return false;
  }
  pt.resize(static_cast<size_t>(outLen1 + outLen2));
  return pt.size() == len;
#else
  MbedAesGuard guard;
  if (mbedtls_aes_setkey_dec(&guard.ctx, key, 128) != 0) {
    return false;
  }
  for (size_t off = 0; off < len; off += 16) {
    if (mbedtls_aes_crypt_ecb(&guard.ctx, MBEDTLS_AES_DECRYPT, ct + off, pt.data() + off) != 0) {
      return false;
    }
  }
  return true;
#endif
}

bool aes128GcmEncrypt(const uint8_t key[16],
                      const uint8_t* iv,
                      size_t ivLen,
                      const uint8_t* aad,
                      size_t aadLen,
                      const uint8_t* pt,
                      size_t ptLen,
                      std::vector<uint8_t>& ct,
                      uint8_t tag[16]) {
  if (!key || !iv || ivLen == 0 || !tag) {
    return false;
  }
  if (ptLen > 0 && !pt) {
    return false;
  }
  if (aadLen > 0 && !aad) {
    return false;
  }
  ct.resize(ptLen);
  uint8_t dummy = 0;
  const uint8_t* safePt = ptLen > 0 ? pt : &dummy;
  uint8_t* safeCt = ptLen > 0 ? ct.data() : &dummy;
  const uint8_t* safeAad = aadLen > 0 ? aad : &dummy;

#ifdef TUYA_HOST_TEST
  EvpCtxGuard guard;
  if (!guard.ctx) {
    return false;
  }
  if (EVP_EncryptInit_ex(guard.ctx, EVP_aes_128_gcm(), nullptr, nullptr, nullptr) != 1) {
    return false;
  }
  if (EVP_CIPHER_CTX_ctrl(guard.ctx, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(ivLen), nullptr) != 1) {
    return false;
  }
  if (EVP_EncryptInit_ex(guard.ctx, nullptr, nullptr, key, iv) != 1) {
    return false;
  }
  int len = 0;
  if (aadLen > 0 && EVP_EncryptUpdate(guard.ctx, nullptr, &len, safeAad, static_cast<int>(aadLen)) != 1) {
    return false;
  }
  int outLen1 = 0;
  if (ptLen > 0 && EVP_EncryptUpdate(guard.ctx, safeCt, &outLen1, safePt, static_cast<int>(ptLen)) != 1) {
    return false;
  }
  int outLen2 = 0;
  if (EVP_EncryptFinal_ex(guard.ctx, safeCt + outLen1, &outLen2) != 1) {
    return false;
  }
  if (EVP_CIPHER_CTX_ctrl(guard.ctx, EVP_CTRL_GCM_GET_TAG, 16, tag) != 1) {
    return false;
  }
  ct.resize(static_cast<size_t>(outLen1 + outLen2));
  return ct.size() == ptLen;
#else
  MbedGcmGuard guard;
  if (mbedtls_gcm_setkey(&guard.ctx, MBEDTLS_CIPHER_ID_AES, key, 128) != 0) {
    return false;
  }
  return mbedtls_gcm_crypt_and_tag(&guard.ctx, MBEDTLS_GCM_ENCRYPT, ptLen, iv, ivLen, safeAad,
                                   aadLen, safePt, safeCt, 16, tag) == 0;
#endif
}

bool aes128GcmDecrypt(const uint8_t key[16],
                      const uint8_t* iv,
                      size_t ivLen,
                      const uint8_t* aad,
                      size_t aadLen,
                      const uint8_t* ct,
                      size_t ctLen,
                      const uint8_t tag[16],
                      std::vector<uint8_t>& pt) {
  if (!key || !iv || ivLen == 0 || !tag) {
    return false;
  }
  if (ctLen > 0 && !ct) {
    return false;
  }
  if (aadLen > 0 && !aad) {
    return false;
  }
  pt.resize(ctLen);
  uint8_t dummy = 0;
  const uint8_t* safeCt = ctLen > 0 ? ct : &dummy;
  uint8_t* safePt = ctLen > 0 ? pt.data() : &dummy;
  const uint8_t* safeAad = aadLen > 0 ? aad : &dummy;

#ifdef TUYA_HOST_TEST
  EvpCtxGuard guard;
  if (!guard.ctx) {
    return false;
  }
  if (EVP_DecryptInit_ex(guard.ctx, EVP_aes_128_gcm(), nullptr, nullptr, nullptr) != 1) {
    return false;
  }
  if (EVP_CIPHER_CTX_ctrl(guard.ctx, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(ivLen), nullptr) != 1) {
    return false;
  }
  if (EVP_DecryptInit_ex(guard.ctx, nullptr, nullptr, key, iv) != 1) {
    return false;
  }
  int len = 0;
  if (aadLen > 0 && EVP_DecryptUpdate(guard.ctx, nullptr, &len, safeAad, static_cast<int>(aadLen)) != 1) {
    return false;
  }
  int outLen1 = 0;
  if (ctLen > 0 && EVP_DecryptUpdate(guard.ctx, safePt, &outLen1, safeCt, static_cast<int>(ctLen)) != 1) {
    return false;
  }
  if (EVP_CIPHER_CTX_ctrl(guard.ctx, EVP_CTRL_GCM_SET_TAG, 16, const_cast<uint8_t*>(tag)) != 1) {
    return false;
  }
  int outLen2 = 0;
  if (EVP_DecryptFinal_ex(guard.ctx, safePt + outLen1, &outLen2) != 1) {
    pt.clear();
    return false;
  }
  pt.resize(static_cast<size_t>(outLen1 + outLen2));
  return pt.size() == ctLen;
#else
  MbedGcmGuard guard;
  if (mbedtls_gcm_setkey(&guard.ctx, MBEDTLS_CIPHER_ID_AES, key, 128) != 0) {
    return false;
  }
  if (mbedtls_gcm_auth_decrypt(&guard.ctx, ctLen, iv, ivLen, safeAad, aadLen, tag, 16, safeCt,
                               safePt) != 0) {
    pt.clear();
    return false;
  }
  return true;
#endif
}

bool hmacSha256(const uint8_t* key, size_t keyLen, const uint8_t* data, size_t dataLen, uint8_t out[32]) {
  if (!key || !out) {
    return false;
  }
  if (dataLen > 0 && !data) {
    return false;
  }
  uint8_t dummy = 0;
  const uint8_t* safeData = dataLen > 0 ? data : &dummy;
#ifdef TUYA_HOST_TEST
  unsigned int outLen = 0;
  if (!HMAC(EVP_sha256(), key, static_cast<int>(keyLen), safeData, dataLen, out, &outLen)) {
    return false;
  }
  return outLen == 32;
#else
  const mbedtls_md_info_t* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (!md) {
    return false;
  }
  return mbedtls_md_hmac(md, key, keyLen, safeData, dataLen, out) == 0;
#endif
}

}  // namespace crypto

bool needsProtocolHeader(uint32_t cmd) {
  // Matches tinytuya.core.header.NO_PROTOCOL_HEADER_CMDS:
  // [10, 16, 18, 9, 3, 4, 5, 64]
  switch (cmd) {
    case CMD_DP_QUERY:
    case CMD_DP_QUERY_NEW:
    case CMD_UPDATEDPS:
    case CMD_HEART_BEAT:
    case CMD_SESS_KEY_NEG_START:
    case CMD_SESS_KEY_NEG_RESP:
    case CMD_SESS_KEY_NEG_FINISH:
    case CMD_LAN_EXT_STREAM:
      return false;
    default:
      return true;
  }
}

const char* versionToString(ProtocolVersion ver) {
  switch (ver) {
    case ProtocolVersion::V33:
      return "3.3";
    case ProtocolVersion::V34:
      return "3.4";
    case ProtocolVersion::V35:
      return "3.5";
    case ProtocolVersion::Auto:
    default:
      return "auto";
  }
}

ProtocolVersion parseProtocolVersion(const char* raw) {
  if (!raw || raw[0] == '\0') {
    return ProtocolVersion::Auto;
  }
  std::string s(raw);
  if (s == "33" || s == "3.3" || s == "v3.3") {
    return ProtocolVersion::V33;
  }
  if (s == "34" || s == "3.4" || s == "v3.4") {
    return ProtocolVersion::V34;
  }
  if (s == "35" || s == "3.5" || s == "v3.5") {
    return ProtocolVersion::V35;
  }
  return ProtocolVersion::Auto;
}

std::string hsvToHexV2(double hueDeg, double satPct, double valPct) {
  // Matches tinytuya.BulbDevice.hsv_to_hexvalue(..., "hsv16"):
  //   '%04x%04x%04x' % (int(h * 360), int(s * 1000), int(v * 1000))
  const double h = clampDouble(hueDeg, 0.0, 360.0) / 360.0;
  const double s = clampDouble(satPct, 0.0, 100.0) / 100.0;
  const double v = clampDouble(valPct, 0.0, 100.0) / 100.0;

  const unsigned int hVal = static_cast<unsigned int>(h * 360.0);
  const unsigned int sVal = static_cast<unsigned int>(s * 1000.0);
  const unsigned int vVal = static_cast<unsigned int>(v * 1000.0);

  char buf[16];
  std::snprintf(buf, sizeof(buf), "%04x%04x%04x", hVal, sVal, vVal);
  return std::string(buf);
}

std::string hsvToHexV1(double hueDeg, double satPct, double valPct) {
  // Matches tinytuya.BulbDevice.hsv_to_hexvalue(..., "rgb8") -> rgb_to_hexvalue(..., "rgb8"):
  //   (r, g, b) = hsv_to_rgb(h, s, v) * 255
  //   '%02x%02x%02x%04x%02x%02x'
  const double h = clampDouble(hueDeg, 0.0, 360.0) / 360.0;
  const double s = clampDouble(satPct, 0.0, 100.0) / 100.0;
  const double v = clampDouble(valPct, 0.0, 100.0) / 100.0;

  double r = 0.0, g = 0.0, b = 0.0;
  hsvToRgbUnit(h, s, v, r, g, b);
  const double r255 = r * 255.0;
  const double g255 = g * 255.0;
  const double b255 = b * 255.0;

  double h2 = 0.0, s2 = 0.0, v2 = 0.0;
  rgbToHsvUnit(r255 / 255.0, g255 / 255.0, b255 / 255.0, h2, s2, v2);

  const unsigned int rByte = static_cast<unsigned int>(std::llround(r255));
  const unsigned int gByte = static_cast<unsigned int>(std::llround(g255));
  const unsigned int bByte = static_cast<unsigned int>(std::llround(b255));
  const unsigned int hVal = static_cast<unsigned int>(h2 * 360.0);
  const unsigned int sByte = static_cast<unsigned int>(s2 * 255.0);
  const unsigned int vByte = static_cast<unsigned int>(v2 * 255.0);

  char buf[20];
  std::snprintf(buf, sizeof(buf), "%02x%02x%02x%04x%02x%02x",
                rByte, gByte, bByte, hVal, sByte, vByte);
  return std::string(buf);
}

bool parseFixedHexSlice(const char* s, size_t start, size_t count, uint32_t& outVal) {
  if (!s || count == 0U || count > 8U) {
    return false;
  }
  const size_t len = std::strlen(s);
  if (start > len || count > (len - start)) {
    return false;
  }
  uint32_t v = 0U;
  for (size_t i = 0U; i < count; ++i) {
    const char c = s[start + i];
    uint32_t nib = 0U;
    if (c >= '0' && c <= '9') {
      nib = static_cast<uint32_t>(c - '0');
    } else if (c >= 'a' && c <= 'f') {
      nib = static_cast<uint32_t>(c - 'a' + 10);
    } else if (c >= 'A' && c <= 'F') {
      nib = static_cast<uint32_t>(c - 'A' + 10);
    } else {
      return false;
    }
    v = (v << 4U) | nib;
  }
  outVal = v;
  return true;
}

bool parseHsvHexV2(const char* hex, int& outHueDeg, int& outSatPct, int& outValPct) {
  if (!hex || std::strlen(hex) != 12U) {
    return false;
  }
  uint32_t hhhh = 0U;
  uint32_t ssss = 0U;
  uint32_t vvvv = 0U;
  if (!parseFixedHexSlice(hex, 0U, 4U, hhhh) ||
      !parseFixedHexSlice(hex, 4U, 4U, ssss) ||
      !parseFixedHexSlice(hex, 8U, 4U, vvvv)) {
    return false;
  }
  if (hhhh > 360U || ssss > 1000U || vvvv > 1000U) {
    return false;
  }
  outHueDeg = static_cast<int>(hhhh % 360U);
  outSatPct = static_cast<int>((ssss + 5U) / 10U);
  outValPct = static_cast<int>((vvvv + 5U) / 10U);
  return true;
}

bool parseHsvHexV1(const char* hex, int& outHueDeg, int& outSatPct, int& outValPct) {
  if (!hex || std::strlen(hex) != 14U) {
    return false;
  }
  uint32_t rgbPrefix = 0U;
  uint32_t hhhh = 0U;
  uint32_t ss = 0U;
  uint32_t vv = 0U;
  if (!parseFixedHexSlice(hex, 0U, 6U, rgbPrefix) ||
      !parseFixedHexSlice(hex, 6U, 4U, hhhh) ||
      !parseFixedHexSlice(hex, 10U, 2U, ss) ||
      !parseFixedHexSlice(hex, 12U, 2U, vv)) {
    return false;
  }
  (void)rgbPrefix;
  if (hhhh > 360U) {
    return false;
  }
  outHueDeg = static_cast<int>(hhhh % 360U);
  outSatPct = static_cast<int>((ss * 100U + 127U) / 255U);
  outValPct = static_cast<int>((vv * 100U + 127U) / 255U);
  return true;
}

void TuyaSession::writeU32BE(uint8_t* dst, uint32_t val) {
  dst[0] = static_cast<uint8_t>((val >> 24) & 0xFFu);
  dst[1] = static_cast<uint8_t>((val >> 16) & 0xFFu);
  dst[2] = static_cast<uint8_t>((val >> 8) & 0xFFu);
  dst[3] = static_cast<uint8_t>(val & 0xFFu);
}

uint32_t TuyaSession::readU32BE(const uint8_t* src) {
  return (static_cast<uint32_t>(src[0]) << 24) |
         (static_cast<uint32_t>(src[1]) << 16) |
         (static_cast<uint32_t>(src[2]) << 8) |
         static_cast<uint32_t>(src[3]);
}

uint16_t TuyaSession::readU16BE(const uint8_t* src) {
  return static_cast<uint16_t>((static_cast<uint16_t>(src[0]) << 8) |
                               static_cast<uint16_t>(src[1]));
}

bool parseFrameHeader(const uint8_t* data, size_t len, FrameHeader& outHeader) {
  if (!data || len < 4) {
    return false;
  }
  const uint32_t prefix =
      (static_cast<uint32_t>(data[0]) << 24) |
      (static_cast<uint32_t>(data[1]) << 16) |
      (static_cast<uint32_t>(data[2]) << 8) |
      static_cast<uint32_t>(data[3]);

  if (prefix == PREFIX_55AA) {
    if (len < HEADER_55AA_LEN) {
      return false;
    }
    outHeader.prefix = prefix;
    outHeader.seqno =
        (static_cast<uint32_t>(data[4]) << 24) | (static_cast<uint32_t>(data[5]) << 16) |
        (static_cast<uint32_t>(data[6]) << 8) | static_cast<uint32_t>(data[7]);
    outHeader.cmd =
        (static_cast<uint32_t>(data[8]) << 24) | (static_cast<uint32_t>(data[9]) << 16) |
        (static_cast<uint32_t>(data[10]) << 8) | static_cast<uint32_t>(data[11]);
    outHeader.payloadLen =
        (static_cast<uint32_t>(data[12]) << 24) | (static_cast<uint32_t>(data[13]) << 16) |
        (static_cast<uint32_t>(data[14]) << 8) | static_cast<uint32_t>(data[15]);
    outHeader.headerLen = HEADER_55AA_LEN;
    outHeader.totalLen = HEADER_55AA_LEN + static_cast<size_t>(outHeader.payloadLen);
    return outHeader.payloadLen <= MAX_PAYLOAD_LENGTH;
  }

  if (prefix == PREFIX_6699) {
    if (len < HEADER_6699_LEN) {
      return false;
    }
    outHeader.prefix = prefix;
    // bytes [4..6) are unknown uint16
    outHeader.seqno =
        (static_cast<uint32_t>(data[6]) << 24) | (static_cast<uint32_t>(data[7]) << 16) |
        (static_cast<uint32_t>(data[8]) << 8) | static_cast<uint32_t>(data[9]);
    outHeader.cmd =
        (static_cast<uint32_t>(data[10]) << 24) | (static_cast<uint32_t>(data[11]) << 16) |
        (static_cast<uint32_t>(data[12]) << 8) | static_cast<uint32_t>(data[13]);
    outHeader.payloadLen =
        (static_cast<uint32_t>(data[14]) << 24) | (static_cast<uint32_t>(data[15]) << 16) |
        (static_cast<uint32_t>(data[16]) << 8) | static_cast<uint32_t>(data[17]);
    outHeader.headerLen = HEADER_6699_LEN;
    outHeader.totalLen = HEADER_6699_LEN + static_cast<size_t>(outHeader.payloadLen) + 4;
    return outHeader.payloadLen <= MAX_PAYLOAD_LENGTH;
  }

  return false;
}

void TuyaSession::init(ProtocolVersion ver, const uint8_t localKey[16]) {
  version_ = ver;
  if (localKey) {
    std::memcpy(realLocalKey_, localKey, 16);
  } else {
    std::memset(realLocalKey_, 0, 16);
  }
  device22_ = false;
  hasTestNonce_ = false;
  resetSession();
}

void TuyaSession::resetSession() {
  std::memcpy(sessionKey_, realLocalKey_, 16);
  std::memset(localNonce_, 0, 16);
  std::memset(remoteNonce_, 0, 16);
  seqno_ = 1;
  sessionReady_ = (version_ == ProtocolVersion::V33);
}

void TuyaSession::setNextLocalNonceForTest(const uint8_t nonce[16]) {
  if (nonce) {
    std::memcpy(testNonce_, nonce, 16);
    hasTestNonce_ = true;
  }
}

void TuyaSession::getVersionBytes(uint8_t out3[3]) const {
  switch (version_) {
    case ProtocolVersion::V34:
      out3[0] = '3';
      out3[1] = '.';
      out3[2] = '4';
      break;
    case ProtocolVersion::V35:
      out3[0] = '3';
      out3[1] = '.';
      out3[2] = '5';
      break;
    case ProtocolVersion::V33:
    default:
      out3[0] = '3';
      out3[1] = '.';
      out3[2] = '3';
      break;
  }
}

bool TuyaSession::buildHandshakeStep1(std::vector<uint8_t>& outFrame) {
  resetSession();
  if (version_ != ProtocolVersion::V34 && version_ != ProtocolVersion::V35) {
    return false;
  }
  if (hasTestNonce_) {
    std::memcpy(localNonce_, testNonce_, 16);
    hasTestNonce_ = false;
  } else if (!crypto::fillRandom(localNonce_, 16)) {
    return false;
  }
  return encodeCommand(CMD_SESS_KEY_NEG_START, localNonce_, 16, outFrame);
}

bool TuyaSession::handleHandshakeStep2(const DecodedMessage& resp,
                                       std::vector<uint8_t>& outStep3Frame) {
  if (version_ != ProtocolVersion::V34 && version_ != ProtocolVersion::V35) {
    return false;
  }
  if (resp.cmd != CMD_SESS_KEY_NEG_RESP || !resp.crcGood || resp.payload.size() < 48) {
    return false;
  }

  std::memcpy(remoteNonce_, resp.payload.data(), 16);

  uint8_t expectedMac[32]{};
  if (!crypto::hmacSha256(realLocalKey_, 16, localNonce_, 16, expectedMac)) {
    return false;
  }
  if (!crypto::constantTimeEqual(expectedMac, resp.payload.data() + 16, 32)) {
    return false;
  }

  uint8_t step3Mac[32]{};
  if (!crypto::hmacSha256(realLocalKey_, 16, remoteNonce_, 16, step3Mac)) {
    return false;
  }
  // Step 3 frame MUST be packed under realLocalKey_ (currently in sessionKey_)
  if (!encodeCommand(CMD_SESS_KEY_NEG_FINISH, step3Mac, 32, outStep3Frame)) {
    return false;
  }
  return finalizeSessionKey();
}

bool TuyaSession::finalizeSessionKey() {
  uint8_t xored[16]{};
  for (size_t i = 0; i < 16; ++i) {
    xored[i] = static_cast<uint8_t>(localNonce_[i] ^ remoteNonce_[i]);
  }

  if (version_ == ProtocolVersion::V34) {
    std::vector<uint8_t> derived;
    if (!crypto::aes128EcbEncrypt(realLocalKey_, xored, 16, derived) || derived.size() != 16) {
      return false;
    }
    std::memcpy(sessionKey_, derived.data(), 16);
    sessionReady_ = true;
    return true;
  }

  if (version_ == ProtocolVersion::V35) {
    // Matches tinytuya XenonDevice._negotiate_session_key_generate_finalize:
    //   iv = self.local_nonce[:12]
    //   self.local_key = cipher.encrypt(xored, use_base64=False, pad=False, iv=iv)[12:28]
    std::vector<uint8_t> derived;
    uint8_t tag[16]{};
    if (!crypto::aes128GcmEncrypt(realLocalKey_, localNonce_, 12, nullptr, 0, xored, 16, derived, tag) ||
        derived.size() != 16) {
      return false;
    }
    std::memcpy(sessionKey_, derived.data(), 16);
    sessionReady_ = true;
    return true;
  }

  return false;
}

std::string TuyaSession::buildStatusPayloadJson(const std::string& devId,
                                                uint64_t timestamp,
                                                uint32_t& outCmd) const {
  if (version_ == ProtocolVersion::V34 || version_ == ProtocolVersion::V35) {
    outCmd = CMD_DP_QUERY_NEW;
    return "{}";
  }
  if (device22_) {
    outCmd = CMD_CONTROL_NEW;
    return std::string("{\"devId\":\"") + devId + "\",\"uid\":\"" + devId + "\",\"t\":\"" +
           std::to_string(timestamp) + "\",\"dps\":{\"1\":null}}";
  }
  outCmd = CMD_DP_QUERY;
  return std::string("{\"gwId\":\"") + devId + "\",\"devId\":\"" + devId + "\",\"uid\":\"" +
         devId + "\",\"t\":\"" + std::to_string(timestamp) + "\"}";
}

std::string TuyaSession::buildControlPayloadJson(const std::string& devId,
                                                 uint64_t timestamp,
                                                 const std::string& dpsJsonObject,
                                                 uint32_t& outCmd) const {
  if (version_ == ProtocolVersion::V34 || version_ == ProtocolVersion::V35) {
    outCmd = CMD_CONTROL_NEW;
    return std::string("{\"protocol\":5,\"t\":") + std::to_string(timestamp) +
           ",\"data\":{\"dps\":" + dpsJsonObject + "}}";
  }
  outCmd = CMD_CONTROL;
  return std::string("{\"devId\":\"") + devId + "\",\"uid\":\"" + devId + "\",\"t\":\"" +
         std::to_string(timestamp) + "\",\"dps\":" + dpsJsonObject + "}";
}

std::string TuyaSession::buildHeartbeatPayloadJson(const std::string& devId, uint32_t& outCmd) const {
  outCmd = CMD_HEART_BEAT;
  return std::string("{\"gwId\":\"") + devId + "\",\"devId\":\"" + devId + "\"}";
}

bool TuyaSession::encodeCommand(uint32_t cmd,
                                const std::string& jsonPayload,
                                std::vector<uint8_t>& outFrame) {
  return encodeCommand(cmd, reinterpret_cast<const uint8_t*>(jsonPayload.data()),
                       jsonPayload.size(), outFrame);
}

bool TuyaSession::encodeCommand(uint32_t cmd,
                                const uint8_t* payload,
                                size_t payloadLen,
                                std::vector<uint8_t>& outFrame) {
  outFrame.clear();
  if (payloadLen > 0 && !payload) {
    return false;
  }

  uint8_t ver3[3]{};
  getVersionBytes(ver3);

  if (version_ == ProtocolVersion::V35) {
    std::vector<uint8_t> plain;
    if (needsProtocolHeader(cmd)) {
      plain.resize(PROTOCOL_HEADER_LEN + payloadLen, 0);
      std::memcpy(plain.data(), ver3, 3);
      if (payloadLen > 0) {
        std::memcpy(plain.data() + PROTOCOL_HEADER_LEN, payload, payloadLen);
      }
    } else if (payloadLen > 0) {
      plain.assign(payload, payload + payloadLen);
    }

    uint8_t iv[GCM_IV_LEN]{};
    if (!crypto::fillRandom(iv, GCM_IV_LEN)) {
      return false;
    }

    const uint32_t seq = seqno_++;
    const uint32_t msgLen = static_cast<uint32_t>(GCM_IV_LEN + plain.size() + GCM_TAG_LEN);

    outFrame.resize(HEADER_6699_LEN);
    writeU32BE(outFrame.data(), PREFIX_6699);
    outFrame[4] = 0;
    outFrame[5] = 0;
    writeU32BE(outFrame.data() + 6, seq);
    writeU32BE(outFrame.data() + 10, cmd);
    writeU32BE(outFrame.data() + 14, msgLen);

    std::vector<uint8_t> ct;
    uint8_t tag[GCM_TAG_LEN]{};
    // AAD = header[4..18) (14 bytes) matching tinytuya pack_message header=data[4:]
    if (!crypto::aes128GcmEncrypt(sessionKey_, iv, GCM_IV_LEN, outFrame.data() + 4,
                                  HEADER_6699_LEN - 4, plain.data(), plain.size(), ct, tag)) {
      outFrame.clear();
      return false;
    }

    outFrame.insert(outFrame.end(), iv, iv + GCM_IV_LEN);
    outFrame.insert(outFrame.end(), ct.begin(), ct.end());
    outFrame.insert(outFrame.end(), tag, tag + GCM_TAG_LEN);
    const size_t sufPos = outFrame.size();
    outFrame.resize(sufPos + 4);
    writeU32BE(outFrame.data() + sufPos, SUFFIX_6699);
    return true;
  }

  if (version_ == ProtocolVersion::V34) {
    std::vector<uint8_t> plain;
    if (needsProtocolHeader(cmd)) {
      plain.resize(PROTOCOL_HEADER_LEN + payloadLen, 0);
      std::memcpy(plain.data(), ver3, 3);
      if (payloadLen > 0) {
        std::memcpy(plain.data() + PROTOCOL_HEADER_LEN, payload, payloadLen);
      }
    } else if (payloadLen > 0) {
      plain.assign(payload, payload + payloadLen);
    }

    std::vector<uint8_t> padded;
    crypto::pkcs7Pad(plain.data(), plain.size(), padded);
    std::vector<uint8_t> ct;
    if (!crypto::aes128EcbEncrypt(sessionKey_, padded.data(), padded.size(), ct)) {
      return false;
    }

    const uint32_t seq = seqno_++;
    const uint32_t msgLen = static_cast<uint32_t>(ct.size() + HMAC_SHA256_LEN + 4);
    outFrame.resize(HEADER_55AA_LEN);
    writeU32BE(outFrame.data(), PREFIX_55AA);
    writeU32BE(outFrame.data() + 4, seq);
    writeU32BE(outFrame.data() + 8, cmd);
    writeU32BE(outFrame.data() + 12, msgLen);
    outFrame.insert(outFrame.end(), ct.begin(), ct.end());

    uint8_t mac[HMAC_SHA256_LEN]{};
    if (!crypto::hmacSha256(sessionKey_, 16, outFrame.data(), outFrame.size(), mac)) {
      outFrame.clear();
      return false;
    }
    outFrame.insert(outFrame.end(), mac, mac + HMAC_SHA256_LEN);
    const size_t sufPos = outFrame.size();
    outFrame.resize(sufPos + 4);
    writeU32BE(outFrame.data() + sufPos, SUFFIX_55AA);
    return true;
  }

  // V33
  std::vector<uint8_t> padded;
  crypto::pkcs7Pad(payload, payloadLen, padded);
  std::vector<uint8_t> ct;
  if (!crypto::aes128EcbEncrypt(realLocalKey_, padded.data(), padded.size(), ct)) {
    return false;
  }

  std::vector<uint8_t> wirePayload;
  if (needsProtocolHeader(cmd)) {
    wirePayload.resize(PROTOCOL_HEADER_LEN + ct.size(), 0);
    std::memcpy(wirePayload.data(), ver3, 3);
    std::memcpy(wirePayload.data() + PROTOCOL_HEADER_LEN, ct.data(), ct.size());
  } else {
    wirePayload = std::move(ct);
  }

  const uint32_t seq = seqno_++;
  const uint32_t msgLen = static_cast<uint32_t>(wirePayload.size() + 8);
  outFrame.resize(HEADER_55AA_LEN);
  writeU32BE(outFrame.data(), PREFIX_55AA);
  writeU32BE(outFrame.data() + 4, seq);
  writeU32BE(outFrame.data() + 8, cmd);
  writeU32BE(outFrame.data() + 12, msgLen);
  outFrame.insert(outFrame.end(), wirePayload.begin(), wirePayload.end());

  const uint32_t crc = crypto::crc32(outFrame.data(), outFrame.size());
  const size_t endPos = outFrame.size();
  outFrame.resize(endPos + 8);
  writeU32BE(outFrame.data() + endPos, crc);
  writeU32BE(outFrame.data() + endPos + 4, SUFFIX_55AA);
  return true;
}

ParseResult TuyaSession::unpackNextFrame(const uint8_t* buf, size_t len) const {
  ParseResult res;
  if (!buf || len < 4) {
    return res;
  }

  // Scan for earliest 000055AA or 00006699 prefix
  size_t prefixOffset = len;
  for (size_t i = 0; i + 4 <= len; ++i) {
    if (buf[i] == 0x00 && buf[i + 1] == 0x00 &&
        ((buf[i + 2] == 0x55 && buf[i + 3] == 0xAA) ||
         (buf[i + 2] == 0x66 && buf[i + 3] == 0x99))) {
      prefixOffset = i;
      break;
    }
  }

  if (prefixOffset == len) {
    // Discard leading garbage while keeping up to 3 trailing bytes for partial prefix match
    res.status = ParseResult::Status::NeedMore;
    res.consumedBytes = len > 3 ? (len - 3) : 0;
    return res;
  }

  const uint8_t* frame = buf + prefixOffset;
  const size_t rem = len - prefixOffset;
  const uint32_t prefix = readU32BE(frame);
  const size_t minHdrLen = (prefix == PREFIX_6699) ? HEADER_6699_LEN : HEADER_55AA_LEN;
  if (rem < minHdrLen) {
    res.status = ParseResult::Status::NeedMore;
    res.consumedBytes = prefixOffset;
    return res;
  }

  FrameHeader hdr;
  if (!parseFrameHeader(frame, rem, hdr)) {
    res.status = ParseResult::Status::Invalid;
    res.consumedBytes = prefixOffset + 4;
    return res;
  }

  // Strictly enforce expected wire framing per negotiated/configured protocol version
  // (prevents unauthenticated 55AA downgrade in V35 and mismatched 6699 in V33/V34).
  const bool validPrefixForVer =
      (version_ == ProtocolVersion::V35) ? (hdr.prefix == PREFIX_6699)
                                         : (hdr.prefix == PREFIX_55AA);
  if (!validPrefixForVer) {
    res.status = ParseResult::Status::Invalid;
    res.consumedBytes = prefixOffset + 4;
    return res;
  }

  const bool useHmac = (version_ == ProtocolVersion::V34);
  const size_t endLen = useHmac ? (HMAC_SHA256_LEN + 4) : 8;
  const size_t retcodeLen = 4;
  if (hdr.prefix == PREFIX_6699) {
    if (hdr.payloadLen < GCM_IV_LEN + GCM_TAG_LEN) {
      res.status = ParseResult::Status::Invalid;
      res.consumedBytes = prefixOffset + 4;
      return res;
    }
  } else {
    if (hdr.payloadLen < retcodeLen + endLen) {
      res.status = ParseResult::Status::Invalid;
      res.consumedBytes = prefixOffset + 4;
      return res;
    }
  }

  if (rem < hdr.totalLen) {
    res.status = ParseResult::Status::NeedMore;
    res.consumedBytes = prefixOffset;
    return res;
  }

  res.message.prefix = hdr.prefix;
  res.message.seqno = hdr.seqno;
  res.message.cmd = hdr.cmd;

  if (hdr.prefix == PREFIX_6699) {
    const uint32_t suffix = readU32BE(frame + HEADER_6699_LEN + hdr.payloadLen);
    if (suffix != SUFFIX_6699) {
      res.status = ParseResult::Status::Invalid;
      res.consumedBytes = prefixOffset + 4;
      return res;
    }
    res.consumedBytes = prefixOffset + hdr.totalLen;
    const uint8_t* iv = frame + HEADER_6699_LEN;
    const size_t ctLen = static_cast<size_t>(hdr.payloadLen) - GCM_IV_LEN - GCM_TAG_LEN;
    const uint8_t* ct = iv + GCM_IV_LEN;
    const uint8_t* tag = ct + ctLen;

    std::vector<uint8_t> pt;
    if (!crypto::aes128GcmDecrypt(sessionKey_, iv, GCM_IV_LEN, frame + 4, HEADER_6699_LEN - 4,
                                  ct, ctLen, tag, pt)) {
      res.status = ParseResult::Status::Invalid;
      return res;
    }
    res.message.crcGood = true;
    if (pt.size() >= 4) {
      res.message.hasRetcode = true;
      res.message.retcode = readU32BE(pt.data());
      res.message.payload.assign(pt.begin() + 4, pt.end());
    } else {
      res.message.hasRetcode = false;
      res.message.payload = std::move(pt);
    }
    res.status = ParseResult::Status::Ok;
    return res;
  }

  // 55AA frame
  const uint32_t suffix = readU32BE(frame + hdr.totalLen - 4);
  if (suffix != SUFFIX_55AA) {
    res.status = ParseResult::Status::Invalid;
    res.consumedBytes = prefixOffset + 4;
    return res;
  }
  res.consumedBytes = prefixOffset + hdr.totalLen;

  const size_t signedLen = hdr.totalLen - endLen;
  if (useHmac) {
    uint8_t expectedMac[HMAC_SHA256_LEN]{};
    if (!crypto::hmacSha256(sessionKey_, 16, frame, signedLen, expectedMac) ||
        !crypto::constantTimeEqual(expectedMac, frame + signedLen, HMAC_SHA256_LEN)) {
      res.status = ParseResult::Status::Invalid;
      return res;
    }
  } else {
    const uint32_t expectedCrc = crypto::crc32(frame, signedLen);
    const uint32_t wireCrc = readU32BE(frame + signedLen);
    if (expectedCrc != wireCrc) {
      res.status = ParseResult::Status::Invalid;
      return res;
    }
  }

  res.message.crcGood = true;
  res.message.hasRetcode = true;
  res.message.retcode = readU32BE(frame + HEADER_55AA_LEN);

  const uint8_t* rawSlice = frame + HEADER_55AA_LEN + retcodeLen;
  const size_t rawLen = signedLen - (HEADER_55AA_LEN + retcodeLen);

  if (useHmac) {
    if (rawLen == 0) {
      res.message.payload.clear();
    } else {
      std::vector<uint8_t> dec;
      if (!crypto::aes128EcbDecrypt(sessionKey_, rawSlice, rawLen, dec) ||
          !crypto::pkcs7Unpad(dec.data(), dec.size(), res.message.payload, true)) {
        res.status = ParseResult::Status::Invalid;
        return res;
      }
    }
  } else {
    res.message.payload.assign(rawSlice, rawSlice + rawLen);
  }

  res.status = ParseResult::Status::Ok;
  return res;
}

bool TuyaSession::decodeJsonPayload(const DecodedMessage& msg,
                                    std::string& outJson,
                                    bool* outDevice22Detected) {
  outJson.clear();
  if (outDevice22Detected) {
    *outDevice22Detected = false;
  }
  if (!msg.crcGood || msg.payload.empty()) {
    return false;
  }

  std::vector<uint8_t> work = msg.payload;
  uint8_t ver3[3]{};
  getVersionBytes(ver3);

  auto trim3xHeader = [&]() {
    if (work.size() >= PROTOCOL_HEADER_LEN &&
        work[0] == ver3[0] && work[1] == ver3[1] && work[2] == ver3[2]) {
      work.erase(work.begin(), work.begin() + static_cast<std::ptrdiff_t>(PROTOCOL_HEADER_LEN));
    } else if (device22_ && (work.size() & 0x0Fu) != 0 && work.size() >= PROTOCOL_HEADER_LEN) {
      work.erase(work.begin(), work.begin() + static_cast<std::ptrdiff_t>(PROTOCOL_HEADER_LEN));
    }
  };

  if (version_ == ProtocolVersion::V33) {
    trim3xHeader();
    if (work.empty()) {
      return false;
    }
    std::vector<uint8_t> dec;
    if (!crypto::aes128EcbDecrypt(realLocalKey_, work.data(), work.size(), dec) ||
        !crypto::pkcs7Unpad(dec.data(), dec.size(), work, true)) {
      return false;
    }
  } else {
    trim3xHeader();
  }

  if ((version_ == ProtocolVersion::V33 || version_ == ProtocolVersion::V34) &&
      findSubstr(work, "data unvalid")) {
    device22_ = true;
    if (outDevice22Detected) {
      *outDevice22Detected = true;
    }
    return false;
  }

  while (!work.empty() && work.back() == '\0') {
    work.pop_back();
  }
  if (work.empty() || work.front() != '{') {
    return false;
  }

  outJson.assign(work.begin(), work.end());
  return true;
}

}  // namespace tuya
