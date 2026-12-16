#pragma once

// Decides what to do after each try to join the Wi-Fi at start-up. No hardware in here, so it is
// tested on the host (tests/heysanta/join_policy_test.cc).
class JoinPolicy {
public:
    enum class Action {
        kProceed,
        kRejoin,
        kSleep,
    };

    Action Next(bool has_address, bool server_answers) {
        if (has_address && server_answers) {
            return Action::kProceed;
        }
        if (++failed_ < kMaxTries) {
            return Action::kRejoin;
        }
        // With an address the Wi-Fi works and the server is probably off: start up as usual.
        return has_address ? Action::kProceed : Action::kSleep;
    }

private:
    static constexpr int kMaxTries = 4;

    int failed_ = 0;
};
