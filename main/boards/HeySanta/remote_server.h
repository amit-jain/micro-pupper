#pragma once

#include <functional>
#include <string>

// Commands for Santa over the home Wi-Fi, for example from Home Assistant. Off unless
// SANTA_REMOTE_PASSWORD is set in heysanta/.env at build time. Every request needs "Authorization: Bearer <password>".
//   POST /say   the words, as plain text: answered as if he had heard them
//   POST /do    "sleep", "wake" or "dance"
//   GET  /      what he is doing: idle, listening, speaking...
//   GET  /start why he last started (start_report) and how long ago
void StartRemoteServer(const std::string& start_report, std::function<void()> wake);
