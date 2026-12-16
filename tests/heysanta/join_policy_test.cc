// Host test, from the repository root:
// g++ -std=c++17 -I main/boards/HeySanta tests/heysanta/join_policy_test.cc -o join_policy_test
#include "join_policy.h"

#include <cstdio>

using Action = JoinPolicy::Action;
static int failures = 0;

#define CHECK(cond) \
    do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __func__, __LINE__, #cond); failures++; } } while (0)

static const bool ADDRESS = true, NO_ADDRESS = false, ANSWERS = true, SILENT = false;

static void GoodJoinProceedsAtOnce() {
    JoinPolicy p;
    CHECK(p.Next(ADDRESS, ANSWERS) == Action::kProceed);
}

static void NoAddressRejoinsThreeTimesThenSleeps() {
    JoinPolicy p;
    for (int i = 0; i < 3; i++) CHECK(p.Next(NO_ADDRESS, SILENT) == Action::kRejoin);
    CHECK(p.Next(NO_ADDRESS, SILENT) == Action::kSleep);
}

static void RejoinThatWorksProceeds() {
    JoinPolicy p;
    CHECK(p.Next(NO_ADDRESS, SILENT) == Action::kRejoin);
    CHECK(p.Next(ADDRESS, SILENT) == Action::kRejoin);
    CHECK(p.Next(ADDRESS, ANSWERS) == Action::kProceed);
}

// The server may simply be switched off: the Wi-Fi is fine, so the normal start-up takes over.
static void SilentServerRejoinsThenProceeds() {
    JoinPolicy p;
    for (int i = 0; i < 3; i++) CHECK(p.Next(ADDRESS, SILENT) == Action::kRejoin);
    CHECK(p.Next(ADDRESS, SILENT) == Action::kProceed);
}

// A last try without an address must sleep, even if an earlier try had one.
static void LastTryDecides() {
    JoinPolicy p;
    for (int i = 0; i < 3; i++) CHECK(p.Next(ADDRESS, SILENT) == Action::kRejoin);
    CHECK(p.Next(NO_ADDRESS, SILENT) == Action::kSleep);
}

int main() {
    GoodJoinProceedsAtOnce();
    NoAddressRejoinsThreeTimesThenSleeps();
    RejoinThatWorksProceeds();
    SilentServerRejoinsThenProceeds();
    LastTryDecides();
    printf(failures ? "%d check(s) failed\n" : "all passed\n", failures);
    return failures != 0;
}
