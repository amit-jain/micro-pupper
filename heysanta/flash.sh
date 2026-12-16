#!/usr/bin/env bash
# Put this firmware on a HeySanta robot over USB, next to its original one, or go back.
#
#   heysanta/flash.sh backup     copy the robot's whole flash to $BACKUP. Keep that file private:
#                                it holds the robot's Wi-Fi password.
#   heysanta/flash.sh install    write the speech model (0x10000) and the app (spare slot ota_1,
#                                0x700000), then make the robot start ota_1
#   heysanta/flash.sh rollback   start the original firmware (ota_0) again and put its model
#                                partition back
#
# Bootloader, partition table, Wi-Fi settings, eye animations and the original firmware are never
# written. Assumes the robot still starts from ota_0, as shipped (firmware 0.9.0).
set -euo pipefail
cd "$(dirname "$0")/.."

PORT="${PORT:-/dev/ttyUSB0}"
BAUD="${BAUD:-460800}"
BACKUP="${BACKUP:-heysanta/backup.bin}"   # git ignores *.bin; must be inside this repository
FLASH_SIZE=$((16 * 1024 * 1024))

esptool() {
  docker run --rm --device "$PORT" -v "$PWD":/work -w /work espressif/idf:v5.4.1 \
    python -m esptool --chip esp32s3 --port "$PORT" --baud "$BAUD" "$@"
}

need_backup() {
  [ -f "$BACKUP" ] && [ "$(stat -c %s "$BACKUP")" -eq "$FLASH_SIZE" ] ||
    { echo "No complete backup at $BACKUP. Run: $0 backup" >&2; exit 1; }
}

case "${1:-}" in
  backup)
    [ ! -e "$BACKUP" ] || { echo "$BACKUP already exists; not overwriting it." >&2; exit 1; }
    esptool read_flash 0 $FLASH_SIZE "$BACKUP"
    ;;
  install)
    need_backup
    test -f build/HeySanta.bin && test -f build/srmodels/srmodels.bin
    # Boot record: sequence 2 = ota_1 (the original record, sequence 1, stays in the other sector).
    python3 - build/otadata-slot1.bin <<'P'
import struct, sys, zlib
seq = struct.pack("<I", 2)
record = seq + b"\xff" * 24 + struct.pack("<I", zlib.crc32(seq, 0xFFFFFFFF))
open(sys.argv[1], "wb").write(record.ljust(4096, b"\xff"))
P
    esptool write_flash 0x10000 build/srmodels/srmodels.bin 0x700000 build/HeySanta.bin
    esptool write_flash 0xe000 build/otadata-slot1.bin
    ;;
  rollback)
    need_backup
    dd if="$BACKUP" of=build/model-original.bin bs=4096 skip=$((0x10000 / 4096)) count=$((0xF0000 / 4096)) status=none
    esptool erase_region 0xe000 0x1000
    esptool write_flash 0x10000 build/model-original.bin
    ;;
  *)
    echo "usage: $0 backup|install|rollback" >&2; exit 2 ;;
esac
