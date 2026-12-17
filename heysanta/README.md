# HeySanta on a local server

Firmware for MangDang's HeySanta robot, for use with your own server now that the original one is
gone. It adds a "Hi Jolly" wake word, sleep, commands over Wi-Fi, gentle hip movement, and fixes
for blank eyes and dead Wi-Fi joins. You need Docker and a USB cable. Use it at your own risk.

## Build

1. Copy `heysanta/.env.example` to `heysanta/.env` and fill in your server's address and, if you
   want commands over Wi-Fi, a password. Git ignores `.env`.
2. Run `heysanta/build.sh`.

Both values end up in the built firmware, so never publish `build/`.

## Install

```bash
heysanta/flash.sh backup     # once, first; keep the file private, it holds the Wi-Fi password
heysanta/flash.sh install
heysanta/flash.sh rollback   # back to the original firmware
```

The original firmware stays on the robot. The backup goes to `heysanta/backup.bin`, which git
ignores; keep a second copy somewhere else.

## Server

`server/config.yaml` and `server/emotions.yaml` are settings for
[MangDang's xiaozhi-esp32-server fork](https://github.com/mangdangroboticsclub/xiaozhi-esp32-server):
Santa's personality, voice and eye pictures. The first goes to `data/.config.yaml`, the second
replaces `config/emotions.yaml`.

## Commands over Wi-Fi

```bash
. heysanta/.env
curl -H "Authorization: Bearer $SANTA_REMOTE_PASSWORD" -d "Sing Jingle Bells." http://ROBOT/say
curl -H "Authorization: Bearer $SANTA_REMOTE_PASSWORD" -d sleep http://ROBOT/do     # or wake, or dance
curl -H "Authorization: Bearer $SANTA_REMOTE_PASSWORD" http://ROBOT/                # idle, speaking...
curl -H "Authorization: Bearer $SANTA_REMOTE_PASSWORD" http://ROBOT/start           # why he last started
```

This is plain HTTP: use it on your home network only. While he sleeps his eyes
are dark but the Wi-Fi stays on, so any command or his button wakes him.

## Tests

The first lines of each file in `tests/heysanta` show how to run it; no robot needed.
