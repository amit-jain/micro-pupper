#pragma once

#include <cstddef>
#include <string>

// Rules for the commands Santa takes over Wi-Fi (remote_server.h). No hardware in here, so it is
// tested on the host (tests/heysanta/remote_command_test.cc).

constexpr size_t kRemoteTextLimit = 400;  // bytes

// An empty password lets nobody in. Takes equally long wherever the difference is.
inline bool RemotePasswordMatches(const std::string& authorization, const std::string& password) {
    const std::string expected = "Bearer " + password;
    if (password.empty() || authorization.size() != expected.size()) {
        return false;
    }
    unsigned char difference = 0;
    for (size_t i = 0; i < expected.size(); i++) {
        difference |= static_cast<unsigned char>(authorization[i] ^ expected[i]);
    }
    return difference == 0;
}

// Control characters become spaces; spaces at either end go. Empty if nothing is left.
inline std::string CleanRemoteText(std::string text) {
    for (char& c : text) {
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) {
            c = ' ';
        }
    }
    const size_t first = text.find_first_not_of(' ');
    return first == std::string::npos ? "" : text.substr(first, text.find_last_not_of(' ') - first + 1);
}

// For text without control characters (see CleanRemoteText).
inline std::string JsonEscape(const std::string& text) {
    std::string out;
    for (char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
        }
        out += c;
    }
    return out;
}

// Buttons that must work even when they open the conversation; the server takes such an opening
// order for chat. Everything else goes in as words. nullptr if there is no such button.
inline const char* RemoteActionTool(const std::string& action) {
    if (action == "sleep") return "self.system.sleep";
    if (action == "dance") return "self.chassis.dance";
    return nullptr;
}
