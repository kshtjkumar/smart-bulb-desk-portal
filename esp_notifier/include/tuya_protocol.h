#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace tuya {

enum class ProtocolVersion : uint8_t {
  Auto = 0,
  V33 = 33,
  V34 = 34,
  V35 = 35,
};

enum Command : uint32_t {
  CMD_AP_CONFIG = 1,
  CMD_ACTIVE = 2,
  CMD_SESS_KEY_NEG_START = 3,
  CMD_SESS_KEY_NEG_RESP = 4,
  CMD_SESS_KEY_NEG_FINISH = 5,
  CMD_UNBIND = 6,
  CMD_CONTROL = 7,
  CMD_STATUS = 8,
  CMD_HEART_BEAT = 9,
  CMD_DP_QUERY = 10,
  CMD_CONTROL_NEW = 13,
  CMD_DP_QUERY_NEW = 16,
  CMD_UPDATEDPS = 18,
  CMD_LAN_EXT_STREAM = 64,
};

static constexpr uint32_t PREFIX_55AA = 0x000055AAu;
static constexpr uint32_t SUFFIX_55AA = 0x0000AA55u;
static constexpr uint32_t PREFIX_6699 = 0x00006699u;
static constexpr uint32_t SUFFIX_6699 = 0x00009966u;

static constexpr size_t HEADER_55AA_LEN = 16;
static constexpr size_t HEADER_6699_LEN = 18;
static constexpr size_t PROTOCOL_HEADER_LEN = 15;  // "3.x" + 12 zero bytes
static constexpr size_t GCM_IV_LEN = 12;
static constexpr size_t GCM_TAG_LEN = 16;
static constexpr size_t HMAC_SHA256_LEN = 32;
static constexpr size_t MAX_PAYLOAD_LENGTH = 4096;

struct FrameHeader {
  uint32_t prefix = 0;
  uint32_t seqno = 0;
  uint32_t cmd = 0;
  uint32_t payloadLen = 0;
  size_t headerLen = 0;
  size_t totalLen = 0;
};

struct DecodedMessage {
  uint32_t prefix = 0;
  uint32_t seqno = 0;
  uint32_t cmd = 0;
  uint32_t retcode = 0;
  std::vector<uint8_t> payload;
  bool crcGood = false;
  bool hasRetcode = false;
};

struct ParseResult {
  enum class Status : uint8_t {
    NeedMore = 0,
    Ok = 1,
    Invalid = 2,
  };

  Status status = Status::NeedMore;
  size_t consumedBytes = 0;
  DecodedMessage message;
};

namespace crypto {

uint32_t crc32(const uint8_t* data, size_t len);
bool fillRandom(uint8_t* out, size_t len);
bool constantTimeEqual(const uint8_t* a, const uint8_t* b, size_t len);

void pkcs7Pad(const uint8_t* in, size_t len, std::vector<uint8_t>& out);
bool pkcs7Unpad(const uint8_t* in, size_t len, std::vector<uint8_t>& out, bool verifyPadding = true);

bool aes128EcbEncrypt(const uint8_t key[16], const uint8_t* pt, size_t len, std::vector<uint8_t>& ct);
bool aes128EcbDecrypt(const uint8_t key[16], const uint8_t* ct, size_t len, std::vector<uint8_t>& pt);

bool aes128GcmEncrypt(const uint8_t key[16],
                      const uint8_t* iv,
                      size_t ivLen,
                      const uint8_t* aad,
                      size_t aadLen,
                      const uint8_t* pt,
                      size_t ptLen,
                      std::vector<uint8_t>& ct,
                      uint8_t tag[16]);

bool aes128GcmDecrypt(const uint8_t key[16],
                      const uint8_t* iv,
                      size_t ivLen,
                      const uint8_t* aad,
                      size_t aadLen,
                      const uint8_t* ct,
                      size_t ctLen,
                      const uint8_t tag[16],
                      std::vector<uint8_t>& pt);

bool hmacSha256(const uint8_t* key, size_t keyLen, const uint8_t* data, size_t dataLen, uint8_t out[32]);

}  // namespace crypto

bool needsProtocolHeader(uint32_t cmd);
const char* versionToString(ProtocolVersion ver);
ProtocolVersion parseProtocolVersion(const char* raw);

bool parseFixedHexSlice(const char* s, size_t start, size_t count, uint32_t& outVal);

// Matches tinytuya.BulbDevice.hsv_to_hexvalue(..., "hsv16") -> "hhhhssssvvvv"
std::string hsvToHexV2(double hueDeg, double satPct, double valPct);
bool parseHsvHexV2(const char* hex, int& outHueDeg, int& outSatPct, int& outValPct);

// Matches tinytuya.BulbDevice.hsv_to_hexvalue(..., "rgb8") -> "rrggbbhhhhssvv"
std::string hsvToHexV1(double hueDeg, double satPct, double valPct);
bool parseHsvHexV1(const char* hex, int& outHueDeg, int& outSatPct, int& outValPct);

bool parseFrameHeader(const uint8_t* data, size_t len, FrameHeader& outHeader);

/**
 * Tuya LAN protocol v3.3 / v3.4 / v3.5 wire session state.
 */
class TuyaSession {
 public:
  TuyaSession() = default;

  void init(ProtocolVersion ver, const uint8_t localKey[16]);
  void resetSession();

  ProtocolVersion version() const { return version_; }
  bool isSessionReady() const { return sessionReady_; }
  bool isDevice22() const { return device22_; }
  void setDevice22(bool d22) { device22_ = d22; }
  uint32_t seqno() const { return seqno_; }

  const uint8_t* realLocalKey() const { return realLocalKey_; }
  const uint8_t* sessionKey() const { return sessionKey_; }
  const uint8_t* localNonce() const { return localNonce_; }
  const uint8_t* remoteNonce() const { return remoteNonce_; }

  // Deterministic nonce injection hook for unit tests; production uses CSPRNG.
  void setNextLocalNonceForTest(const uint8_t nonce[16]);

  bool buildHandshakeStep1(std::vector<uint8_t>& outFrame);
  bool handleHandshakeStep2(const DecodedMessage& resp, std::vector<uint8_t>& outStep3Frame);

  std::string buildStatusPayloadJson(const std::string& devId, uint64_t timestamp, uint32_t& outCmd) const;
  std::string buildControlPayloadJson(const std::string& devId,
                                      uint64_t timestamp,
                                      const std::string& dpsJsonObject,
                                      uint32_t& outCmd) const;
  std::string buildHeartbeatPayloadJson(const std::string& devId, uint32_t& outCmd) const;

  bool encodeCommand(uint32_t cmd, const uint8_t* payload, size_t payloadLen, std::vector<uint8_t>& outFrame);
  bool encodeCommand(uint32_t cmd, const std::string& jsonPayload, std::vector<uint8_t>& outFrame);

  ParseResult unpackNextFrame(const uint8_t* buf, size_t len) const;

  bool decodeJsonPayload(const DecodedMessage& msg,
                         std::string& outJson,
                         bool* outDevice22Detected = nullptr);

 private:
  bool finalizeSessionKey();
  static void writeU32BE(uint8_t* dst, uint32_t val);
  static uint32_t readU32BE(const uint8_t* src);
  static uint16_t readU16BE(const uint8_t* src);
  void getVersionBytes(uint8_t out3[3]) const;

  ProtocolVersion version_ = ProtocolVersion::V33;
  uint8_t realLocalKey_[16]{};
  uint8_t sessionKey_[16]{};
  uint8_t localNonce_[16]{};
  uint8_t remoteNonce_[16]{};
  uint8_t testNonce_[16]{};
  bool hasTestNonce_ = false;
  uint32_t seqno_ = 1;
  bool sessionReady_ = false;
  bool device22_ = false;
};

}  // namespace tuya
