#pragma once

#include <cstdint>
#include <string>

// Why Santa last started, in words, so it can be read over Wi-Fi (GET /start) when no cable is
// connected. No hardware in here: tested on the host (tests/heysanta/start_report_test.cc).

// How far he had got with going to sleep. Kept in memory that survives a restart but not a power
// cut, after which it holds garbage; hence the odd numbers.
enum class SleepPhase : uint32_t {
    kAwake = 0x5a17a001,
    kGoingToSleep = 0x5a17a002,
    kAsleep = 0x5a17a003,
};

inline std::string StartReport(const std::string& reset, bool woke_from_sleep, uint64_t wake_pins,
                               SleepPhase before, int64_t slept_ms) {
    if (!woke_from_sleep) {
        switch (before) {
            case SleepPhase::kAwake: return reset + "; was awake";
            case SleepPhase::kGoingToSleep: return reset + "; was going to sleep";
            case SleepPhase::kAsleep: return reset + "; was asleep";
        }
        return reset + "; before that unknown";
    }
    std::string pins;
    for (int pin = 0; pin < 64; pin++) {
        if (wake_pins & (1ULL << pin)) {
            pins += " GPIO" + std::to_string(pin);
        }
    }
    return reset + "; woken by" + (pins.empty() ? " no button" : pins) + "; after " + std::to_string(slept_ms) +
           " ms asleep";
}
