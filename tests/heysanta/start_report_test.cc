// Host test for the report on why Santa last started. Run from the repository root:
// g++ -std=c++17 -I main/boards/HeySanta tests/heysanta/start_report_test.cc -o start_report_test && ./start_report_test
#include "start_report.h"

#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

int main() {
    const uint64_t kButton = 1ULL << 21, kBoot = 1ULL << 0;

    // Woken by a pin: which one, and after how long
    CHECK(StartReport("deep sleep", true, kButton, SleepPhase::kAsleep, 31250) ==
          "deep sleep; woken by GPIO21; after 31250 ms asleep");
    CHECK(StartReport("deep sleep", true, kBoot | kButton, SleepPhase::kAsleep, 40) ==
          "deep sleep; woken by GPIO0 GPIO21; after 40 ms asleep");
    CHECK(StartReport("deep sleep", true, 0, SleepPhase::kAsleep, 40) ==
          "deep sleep; woken by no button; after 40 ms asleep");

    // A real restart: how far he had got with going to sleep
    CHECK(StartReport("brownout", false, 0, SleepPhase::kAwake, 0) == "brownout; was awake");
    CHECK(StartReport("brownout", false, 0, SleepPhase::kGoingToSleep, 0) == "brownout; was going to sleep");
    CHECK(StartReport("brownout", false, 0, SleepPhase::kAsleep, 0) == "brownout; was asleep");

    // After a power cut the note he left himself is garbage
    CHECK(StartReport("power on", false, 0, static_cast<SleepPhase>(0xdeadbeef), 0) ==
          "power on; before that unknown");

    printf(failures ? "%d check(s) failed\n" : "all passed\n", failures);
    return failures != 0;
}
