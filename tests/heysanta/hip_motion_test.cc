// Host test for the hip movement. Run from the repository root:
// g++ -std=c++17 -I main/boards/HeySanta tests/heysanta/hip_motion_test.cc -o hip_motion_test && ./hip_motion_test
#include "hip_motion.h"

#include <cstdio>
#include <cstdlib>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

struct FakeHip {
    int speed = 0, strongest = 0, biggest_push = 0, reversals_at_speed = 0, ms = 0, left = 0, right = 0;
    void Set(int s) {
        if (s * speed < 0) reversals_at_speed++;
        if (abs(s) > abs(speed)) biggest_push = abs(s) - abs(speed) > biggest_push ? abs(s) - abs(speed) : biggest_push;
        if (abs(s) > strongest) strongest = abs(s);
        if (s == 72) right++;
        if (s == -72) left++;
        speed = s;
    }
    void Wait(int t) { ms += t; }
};

int main() {
    FakeHip hip;
    SwingHips(hip, 12);
    CHECK(hip.strongest == 72);         // as the shipped firmware; the published source uses 100
    CHECK(hip.biggest_push == 9);       // eased in
    CHECK(hip.reversals_at_speed == 0);  // always stops before going the other way
    CHECK(hip.left == 12 && hip.right == 12);
    CHECK(hip.speed == 0);
    CHECK(hip.ms > 7800 && hip.ms < 8300);  // 8.2 s on the shipped firmware
    printf(failures ? "%d check(s) failed\n" : "all passed\n", failures);
    return failures != 0;
}
