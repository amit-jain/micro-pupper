// Host test for the Wi-Fi commands. Run from the repository root:
// g++ -std=c++17 -I main/boards/HeySanta tests/heysanta/remote_command_test.cc -o remote_command_test && ./remote_command_test
#include "remote_command.h"

#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

int main() {
    // Password
    CHECK(RemotePasswordMatches("Bearer abc123", "abc123"));
    CHECK(!RemotePasswordMatches("Bearer abc124", "abc123"));
    CHECK(!RemotePasswordMatches("Bearer abc12", "abc123"));
    CHECK(!RemotePasswordMatches("Bearer abc1234", "abc123"));
    CHECK(!RemotePasswordMatches("abc123", "abc123"));
    CHECK(!RemotePasswordMatches("", "abc123"));
    CHECK(!RemotePasswordMatches("Bearer ", ""));  // no password set: nobody gets in

    // Words for Santa
    CHECK(CleanRemoteText("  Sing Jingle Bells.\r\n") == "Sing Jingle Bells.");
    CHECK(CleanRemoteText("one\ntwo\tthree") == "one two three");
    CHECK(CleanRemoteText("what is 2+2 at 50%?") == "what is 2+2 at 50%?");
    CHECK(CleanRemoteText("नमस्ते सांता") == "नमस्ते सांता");
    CHECK(CleanRemoteText(" \n ").empty());

    // They go into a JSON string
    CHECK(JsonEscape("say \"hi\"") == "say \\\"hi\\\"");
    CHECK(JsonEscape("a\\b") == "a\\\\b");
    CHECK(JsonEscape("नमस्ते") == "नमस्ते");

    // Buttons: only these, never any other tool
    CHECK(RemoteActionTool("sleep") == std::string("self.system.sleep"));
    CHECK(RemoteActionTool("dance") == std::string("self.chassis.dance"));
    CHECK(RemoteActionTool("self.system.quit") == nullptr);
    CHECK(RemoteActionTool("") == nullptr);

    printf(failures ? "%d check(s) failed\n" : "all passed\n", failures);
    return failures != 0;
}
