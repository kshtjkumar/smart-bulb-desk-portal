#include <cstdint>
#include <cstdio>

#include "watchdog_policy.h"

namespace {

int g_assertions = 0;

#define CHECK(expr)                                                           \
  do {                                                                        \
    ++g_assertions;                                                           \
    if (!(expr)) {                                                            \
      std::fprintf(stderr, "FAIL (%s:%d): %s\n", __FILE__, __LINE__, #expr); \
      return 1;                                                               \
    }                                                                         \
  } while (false)

}  // namespace

int main() {
  // 1) Wi-Fi down 4m59s -> recover cleanly; 5m00s -> Reboot (including nowMs == 0)
  {
    WatchdogPolicy w;
    WatchdogReason reason = WatchdogReason::None;

    CHECK(w.onWifiState(false, 0U, &reason) == WatchdogAction::None);
    CHECK(reason == WatchdogReason::None);
    CHECK(w.onWifiState(false, 299999U, &reason) == WatchdogAction::None);
    CHECK(w.onWifiState(true, 300000U, &reason) == WatchdogAction::None);

    // Re-armed after reconnect
    CHECK(w.onWifiState(false, 500000U, &reason) == WatchdogAction::None);
    CHECK(w.onWifiState(false, 500000U + 299999U, &reason) == WatchdogAction::None);
    CHECK(w.onWifiState(false, 500000U + 300000U, &reason) == WatchdogAction::Reboot);
    CHECK(reason == WatchdogReason::WifiDownTimeout);
  }

  // 2) 49-day millis() rollover across UINT32_MAX -> 0
  {
    WatchdogPolicy w;
    WatchdogReason reason = WatchdogReason::None;
    constexpr uint32_t kStart = 0xFFFFF000U;  // 4096 ms before 32-bit wrap

    CHECK(w.onWifiState(false, kStart, &reason) == WatchdogAction::None);
    CHECK(w.onWifiState(false, 0x00000000U, &reason) == WatchdogAction::None);
    // +299,999 ms from 0xFFFFF000U = 0x000483DFU
    CHECK(w.onWifiState(false, static_cast<uint32_t>(kStart + 299999U), &reason) ==
          WatchdogAction::None);
    // +300,000 ms from 0xFFFFF000U = 0x000483E0U
    CHECK(w.onWifiState(false, static_cast<uint32_t>(kStart + 300000U), &reason) ==
          WatchdogAction::Reboot);
    CHECK(reason == WatchdogReason::WifiDownTimeout);

    // Low-heap rollover test
    CHECK(w.onHeapSample(20000U, kStart, &reason) == WatchdogAction::None);
    CHECK(w.onHeapSample(20000U, static_cast<uint32_t>(kStart + 29999U), &reason) ==
          WatchdogAction::None);
    CHECK(w.onHeapSample(20000U, static_cast<uint32_t>(kStart + 30000U), &reason) ==
          WatchdogAction::Reboot);
    CHECK(reason == WatchdogReason::LowHeapTimeout);
  }

  // 3) Feed failure streak: backs off exponentially without Wi-Fi disconnect or reboot
  {
    WatchdogPolicy w;
    WatchdogReason reason = WatchdogReason::None;

    CHECK(w.feedPollIntervalMs(60000UL) == 60000UL);
    CHECK(w.onFeedResult(false, &reason) == WatchdogAction::None);
    CHECK(reason == WatchdogReason::None);
    CHECK(w.consecutiveFeedFails() == 1U);
    CHECK(w.feedPollIntervalMs(60000UL) == 60000UL);

    CHECK(w.onFeedResult(false, &reason) == WatchdogAction::None);
    CHECK(w.consecutiveFeedFails() == 2U);
    CHECK(w.feedPollIntervalMs(60000UL) == 120000UL);

    CHECK(w.onFeedResult(false, &reason) == WatchdogAction::None);
    CHECK(w.consecutiveFeedFails() == 3U);
    CHECK(w.feedPollIntervalMs(60000UL) == 240000UL);

    for (int i = 4; i <= 20; ++i) {
      CHECK(w.onFeedResult(false, &reason) == WatchdogAction::None);
      CHECK(reason == WatchdogReason::None);
      CHECK(w.consecutiveFeedFails() == static_cast<uint16_t>(i));
      CHECK(w.feedPollIntervalMs(60000UL) == WatchdogPolicy::kMaxFeedBackoffMs);
    }

    // Recovery resets streak and interval
    CHECK(w.onFeedResult(true, &reason) == WatchdogAction::None);
    CHECK(w.consecutiveFeedFails() == 0U);
    CHECK(w.feedPollIntervalMs(60000UL) == 60000UL);

    // Explicit resetFeedFails() clears streak
    CHECK(w.onFeedResult(false, &reason) == WatchdogAction::None);
    CHECK(w.onFeedResult(false, &reason) == WatchdogAction::None);
    CHECK(w.consecutiveFeedFails() == 2U);
    w.resetFeedFails();
    CHECK(w.consecutiveFeedFails() == 0U);
    CHECK(w.feedPollIntervalMs(60000UL) == 60000UL);
  }

  // 4) Low-heap guard: transient 29.9s recovers vs sustained 30.0s reboots (freeHeap + maxAllocHeap)
  {
    WatchdogPolicy w;
    WatchdogReason reason = WatchdogReason::None;

    CHECK(w.onHeapSample(24576U, 1000U, &reason) == WatchdogAction::None);
    CHECK(w.onHeapSample(24575U, 2000U, &reason) == WatchdogAction::None);
    CHECK(w.onHeapSample(24575U, 31999U, &reason) == WatchdogAction::None);
    CHECK(w.onHeapSample(25000U, 32000U, &reason) == WatchdogAction::None);  // recovered

    CHECK(w.onHeapSample(16384U, 40000U, &reason) == WatchdogAction::None);
    CHECK(w.onHeapSample(16384U, 70000U, &reason) == WatchdogAction::Reboot);
    CHECK(reason == WatchdogReason::LowHeapTimeout);

    // Fragmentation guard: high total freeHeap (120 KB) but low maxAllocHeap (< 32 KB)
    WatchdogPolicy frag;
    CHECK(frag.onHeapSample(120000U, 32768U, 1000U, &reason) == WatchdogAction::None);
    CHECK(frag.onHeapSample(120000U, 32767U, 2000U, &reason) == WatchdogAction::None);
    CHECK(frag.onHeapSample(120000U, 20000U, 31999U, &reason) == WatchdogAction::None);
    CHECK(frag.onHeapSample(120000U, 40000U, 32000U, &reason) == WatchdogAction::None);  // recovered
    CHECK(frag.onHeapSample(120000U, 20000U, 40000U, &reason) == WatchdogAction::None);
    CHECK(frag.onHeapSample(120000U, 20000U, 70000U, &reason) == WatchdogAction::Reboot);
    CHECK(reason == WatchdogReason::LowHeapTimeout);
  }

  std::printf("PASS: WatchdogPolicy (%d/%d assertions passed)\n",
              g_assertions,
              g_assertions);
  return 0;
}
