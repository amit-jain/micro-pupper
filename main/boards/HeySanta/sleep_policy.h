#pragma once

// Decides when Santa goes to sleep. Tick it once a second; no hardware in here, so it is tested
// on the host (tests/heysanta/sleep_policy_test.cc). Not thread safe.
class SleepPolicy {
public:
    enum class Action {
        kStay,
        kHangUp,  // close the conversation, then keep ticking
        kSleep,
    };

    explicit SleepPolicy(int idle_seconds) : idle_seconds_(idle_seconds) {}

    // He was asked to sleep: let him say good night first.
    void Request() {
        Cancel();
        requested_ = true;
    }

    void Cancel() {
        requested_ = false;
        spoke_ = false;
        idle_ticks_ = request_ticks_ = silent_ticks_ = 0;
    }

    bool requested() const { return requested_; }

    Action Tick(bool idle, bool speaking) {
        if (!requested_) {
            idle_ticks_ = idle ? idle_ticks_ + 1 : 0;
            return idle_ticks_ >= idle_seconds_ ? Action::kSleep : Action::kStay;
        }
        request_ticks_++;
        silent_ticks_ = speaking ? 0 : silent_ticks_ + 1;
        spoke_ = spoke_ || speaking;

        bool said_good_night = spoke_ && silent_ticks_ >= kGapSeconds;
        bool no_answer = !spoke_ && request_ticks_ >= kAnswerSeconds;
        if (!said_good_night && !no_answer && request_ticks_ < kMaxSeconds) {
            return Action::kStay;
        }
        return idle || request_ticks_ >= kMaxSeconds + kHangUpSeconds ? Action::kSleep : Action::kHangUp;
    }

private:
    static constexpr int kGapSeconds = 2;      // silence that counts as the end of his answer
    static constexpr int kAnswerSeconds = 20;  // how long to wait for an answer to start
    static constexpr int kMaxSeconds = 60;     // sleep even if he never stops talking
    static constexpr int kHangUpSeconds = 10;  // sleep even if the conversation does not close

    const int idle_seconds_;
    bool requested_ = false;
    bool spoke_ = false;
    int idle_ticks_ = 0;
    int request_ticks_ = 0;
    int silent_ticks_ = 0;
};
