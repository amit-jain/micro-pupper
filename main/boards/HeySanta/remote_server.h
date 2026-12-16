#pragma once

// Commands for Santa over the home Wi-Fi, for example from Home Assistant. Off unless
// SANTA_REMOTE_PASSWORD is set in heysanta/.env at build time. Every request needs "Authorization: Bearer <password>".
//   POST /say   the words, as plain text: answered as if he had heard them
//   POST /do    "sleep" or "dance"
//   GET  /      what he is doing: idle, listening, speaking...
void StartRemoteServer();
