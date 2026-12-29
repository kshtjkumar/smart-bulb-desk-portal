#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

#include "mac_allowlist.h"

int main() {
  using namespace hotspot;
  int checks = 0;

  // 1. parseMac valid formats (colon, dash, compact, case-insensitive, whitespace-trimmed)
  MacAddr m1{};
  assert(parseMac("02:11:22:33:44:02", m1));
  assert(m1 == (MacAddr{0x02, 0x11, 0x22, 0x33, 0x44, 0x02}));
  checks++;

  MacAddr m2{};
  assert(parseMac("  02-11-22-33-44-04 \n", m2));
  assert(m2 == (MacAddr{0x02, 0x11, 0x22, 0x33, 0x44, 0x04}));
  checks++;

  MacAddr m3{};
  assert(parseMac("aabbccddeeff", m3));
  assert(m3 == (MacAddr{0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF}));
  checks++;

  // Locally administered unicast MAC (bit 1 = 1, bit 0 = 0 -> e.g. 0x02) must be allowed
  MacAddr mLocal{};
  assert(parseMac("02:11:22:33:44:55", mLocal));
  assert(mLocal[0] == 0x02);
  checks++;

  // 2. parseMac rejects malformed, zero, broadcast, multicast, mixed separators
  MacAddr bad{};
  assert(!parseMac(nullptr, bad));
  assert(!parseMac("", bad));
  assert(!parseMac("00:00:00:00:00:00", bad));
  assert(!parseMac("FF:FF:FF:FF:FF:FF", bad));
  assert(!parseMac("01:00:5E:00:00:01", bad));  // multicast bit set
  assert(!parseMac("33:33:00:00:00:01", bad));  // IPv6 multicast
  assert(!parseMac("02:11:22:33:44", bad));     // too short
  assert(!parseMac("02:11:22:33:44:02:00", bad));
  assert(!parseMac("02:11-22:33:44:02", bad));  // mixed separators
  assert(!parseMac("02:11:22:33:44:GG", bad));  // non-hex
  assert(!parseMac("AABBCCDDEEF", bad));        // 11 chars
  checks += 11;

  // 3. formatMac & formatMacRaw
  char buf[18]{};
  formatMac(m1, buf, sizeof(buf));
  assert(std::strcmp(buf, "02:11:22:33:44:02") == 0);
  const uint8_t rawBytes[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x04};
  formatMacRaw(rawBytes, buf, sizeof(buf));
  assert(std::strcmp(buf, "02:11:22:33:44:04") == 0);
  formatMacRaw(nullptr, buf, sizeof(buf));
  assert(std::strcmp(buf, "00:00:00:00:00:00") == 0);
  checks += 3;

  // 4. Default disabled allows all; refuses enable when empty
  MacAllowlist acl;
  assert(!acl.enabled());
  assert(acl.empty());
  assert(acl.isAllowed(m1));
  assert(acl.isAllowedRaw(rawBytes));
  assert(!acl.setEnabled(true));  // self-lockout guard
  assert(!acl.enabled());
  checks += 6;

  // 5. Add, deduplicate, enable, check allow/deny
  bool already = false;
  assert(acl.add(m1, &already) && !already);
  assert(acl.add(m1, &already) && already);  // dedup
  assert(acl.count() == 1U);
  assert(acl.add(m2));
  assert(acl.count() == 2U);
  assert(acl.setEnabled(true));
  assert(acl.enabled());
  assert(acl.isAllowed(m1));
  assert(acl.isAllowed(m2));
  assert(acl.isAllowedRaw(rawBytes));
  assert(!acl.isAllowed(m3));
  assert(!acl.isAllowedRaw(nullptr));
  checks += 12;

  // 6. Remove entry + auto-disable on removing last entry
  bool autoDis = false;
  assert(!acl.remove(m3, &autoDis) && !autoDis);
  assert(acl.remove(m1, &autoDis) && !autoDis);
  assert(acl.enabled());
  assert(!acl.isAllowed(m1));
  assert(acl.isAllowed(m2));
  assert(acl.remove(m2, &autoDis) && autoDis);
  assert(!acl.enabled());
  assert(acl.empty());
  assert(acl.isAllowed(m3));  // disabled -> allows all again
  checks += 9;

  // 7. Capacity limit (kMaxAclEntries = 16)
  for (size_t i = 0; i < kMaxAclEntries; ++i) {
    MacAddr entry{0x02, 0x00, 0x00, 0x00, 0x00, static_cast<uint8_t>(i + 1U)};
    assert(acl.add(entry));
  }
  assert(acl.full());
  assert(acl.count() == kMaxAclEntries);
  MacAddr overflow{0x02, 0x00, 0x00, 0x00, 0x00, 0x99};
  assert(!acl.add(overflow));
  // Adding an already-present entry when full succeeds with alreadyPresent=true
  MacAddr existing{0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
  assert(acl.add(existing, &already) && already);
  checks += 5;

  // 8. Serialize / Deserialize round-trip + malformed token resilience
  acl.clear();
  assert(!acl.enabled() && acl.empty());
  assert(acl.add(m1));
  assert(acl.add(m2));
  const std::string ser = acl.serialize();
  assert(ser == "021122334402,021122334404");

  MacAllowlist acl2;
  acl2.deserialize(ser.c_str());
  assert(acl2.count() == 2U);
  assert(acl2.contains(m1) && acl2.contains(m2));
  assert(acl2.setEnabled(true));
  assert(!acl2.isAllowed(m3));

  // Corrupt / mixed NVS string skips bad tokens and dedups
  acl2.deserialize("BADMAC,02:11:22:33:44:02,01:00:5E:00:00:01,021122334402,,021122334404");
  assert(acl2.count() == 2U);
  assert(acl2.contains(m1) && acl2.contains(m2));

  // Empty NVS string clears and disables
  acl2.deserialize("");
  assert(acl2.empty() && !acl2.enabled());
  checks += 9;

  // 9. Extra edge cases: nullptr, >16 CSV entries, >=32-char token, invalid add(), clear() while enabled
  assert(acl2.isAllowedRaw(nullptr));  // disabled -> allows all
  assert(!acl2.add(MacAddr{0x00, 0x00, 0x00, 0x00, 0x00, 0x00}));
  assert(!acl2.add(MacAddr{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}));
  assert(!acl2.add(MacAddr{0x01, 0x00, 0x5E, 0x00, 0x00, 0x01}));
  assert(acl2.add(m1));
  assert(acl2.setEnabled(true));
  acl2.clear();
  assert(!acl2.enabled() && acl2.empty());

  acl2.deserialize(nullptr);
  assert(!acl2.enabled() && acl2.empty());

  // Oversized (>=32 chars) token skipped cleanly, valid entries kept
  acl2.deserialize("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA,021122334402");
  assert(acl2.count() == 1U && acl2.contains(m1));

  // >16 valid CSV entries capped at kMaxAclEntries
  std::string manyCsv;
  for (size_t i = 0; i < kMaxAclEntries + 4U; ++i) {
    if (i > 0U) manyCsv.push_back(',');
    char hex[13];
    std::snprintf(hex, sizeof(hex), "0200000000%02X", static_cast<unsigned>(i + 1U));
    manyCsv.append(hex);
  }
  acl2.deserialize(manyCsv.c_str());
  assert(acl2.count() == kMaxAclEntries);
  assert(acl2.contains(MacAddr{0x02, 0x00, 0x00, 0x00, 0x00, 0x10}));
  assert(!acl2.contains(MacAddr{0x02, 0x00, 0x00, 0x00, 0x00, 0x11}));
  checks += 12;

  std::printf("PASS: MacAllowlist (%d/%d assertions passed)\n", checks, checks);
  return 0;
}
