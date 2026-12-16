#pragma once

#include <initializer_list>

// Hip movement as logged from the shipped 0.9.0 firmware: eased in to 72%, stopped, then the other
// way. The published source throws the motor between +100% and -100% instead, which is harder on the
// mechanism and electrically noisier. No hardware in here, so it is tested on the host
// (tests/heysanta/hip_motion_test.cc).
//
// Hip: Set(speed in %), Wait(ms).

template <typename Hip>
void SwingHips(Hip& hip, int swings) {
    constexpr int kTopSpeed = 72;
    constexpr int kSpeedStep = 9;
    for (int i = 0; i < swings; i++) {
        for (int direction : {1, -1}) {
            for (int speed = kSpeedStep; speed <= kTopSpeed; speed += kSpeedStep) {
                hip.Set(direction * speed);
                hip.Wait(30);
            }
            hip.Wait(50);
            hip.Set(0);
            hip.Wait(50);
        }
    }
}
