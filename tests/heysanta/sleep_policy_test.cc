// Host test, from the repository root:
// g++ -std=c++17 -I main/boards/HeySanta tests/heysanta/sleep_policy_test.cc -o sleep_policy_test
#include "sleep_policy.h"

#include <cstdio>

using Action = SleepPolicy::Action;
static int failures = 0;

#define CHECK(cond) \
    do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __func__, __LINE__, #cond); failures++; } } while (0)

static const bool IDLE = true, BUSY = false, SPEAKING = true, SILENT = false;

// Ticks until the policy stops answering kStay; -1 if it never does within max.
static int TicksUntilAction(SleepPolicy& p, bool idle, bool speaking, int max, Action* out) {
    for (int i = 1; i <= max; i++) {
        Action a = p.Tick(idle, speaking);
        if (a != Action::kStay) { *out = a; return i; }
    }
    return -1;
}

static void SleepsAfterQuietPeriod() {
    SleepPolicy p(900);
    Action a = Action::kStay;
    CHECK(TicksUntilAction(p, IDLE, SILENT, 2000, &a) == 900);
    CHECK(a == Action::kSleep);
}

static void ConversationRestartsQuietPeriod() {
    SleepPolicy p(900);
    Action a = Action::kStay;
    CHECK(TicksUntilAction(p, IDLE, SILENT, 899, &a) == -1);
    CHECK(p.Tick(BUSY, SILENT) == Action::kStay);
    CHECK(TicksUntilAction(p, IDLE, SILENT, 2000, &a) == 900);
}

static void NeverSleepsWhileBusyWithoutRequest() {
    SleepPolicy p(900);
    Action a = Action::kStay;
    CHECK(TicksUntilAction(p, BUSY, SPEAKING, 5000, &a) == -1);
    CHECK(TicksUntilAction(p, BUSY, SILENT, 5000, &a) == -1);
}

static void RequestLetsHimFinishGoodNight() {
    SleepPolicy p(900);
    Action a = Action::kStay;
    p.Request();
    CHECK(TicksUntilAction(p, BUSY, SILENT, 5, &a) == -1);     // the answer is being prepared
    CHECK(TicksUntilAction(p, BUSY, SPEAKING, 12, &a) == -1);  // good night
    CHECK(p.Tick(BUSY, SILENT) == Action::kStay);              // a short gap is not the end
    CHECK(p.Tick(BUSY, SILENT) == Action::kHangUp);
    CHECK(p.Tick(IDLE, SILENT) == Action::kSleep);
}

static void RequestWithoutAnyAnswerStillSleeps() {
    SleepPolicy p(900);
    Action a = Action::kStay;
    p.Request();
    CHECK(TicksUntilAction(p, IDLE, SILENT, 100, &a) == 20);
    CHECK(a == Action::kSleep);
}

static void EndlessSpeechOrStuckCallCannotBlockSleep() {
    SleepPolicy p(900);
    Action a = Action::kStay;
    p.Request();
    CHECK(TicksUntilAction(p, BUSY, SPEAKING, 200, &a) == 60);
    CHECK(a == Action::kHangUp);
    int ticks = 0;
    while (p.Tick(BUSY, SPEAKING) == Action::kHangUp && ticks < 100) ticks++;
    CHECK(ticks < 20);
}

static void CancelForgetsRequestAndQuietTime() {
    SleepPolicy p(900);
    Action a = Action::kStay;
    CHECK(TicksUntilAction(p, IDLE, SILENT, 800, &a) == -1);
    p.Request();
    p.Tick(BUSY, SPEAKING);
    p.Cancel();
    CHECK(TicksUntilAction(p, IDLE, SILENT, 2000, &a) == 900);
}

int main() {
    SleepsAfterQuietPeriod();
    ConversationRestartsQuietPeriod();
    NeverSleepsWhileBusyWithoutRequest();
    RequestLetsHimFinishGoodNight();
    RequestWithoutAnyAnswerStillSleeps();
    EndlessSpeechOrStuckCallCannotBlockSleep();
    CancelForgetsRequestAndQuietTime();
    printf(failures ? "%d check(s) failed\n" : "all passed\n", failures);
    return failures != 0;
}
