#!/usr/bin/env bash
set -euo pipefail

DISK="${1:-brunos64-disk.img}"
SIZE="${DISK_SIZE:-128M}"
WALL_SRC="${WALL_SRC:-wall.png}"

if [[ ! -f "$DISK" ]]; then
    echo "Creating persistent disk image: ${DISK} (${SIZE}, FAT32)"
    truncate -s "$SIZE" "$DISK"
    mkfs.fat -F 32 -n BRUNOS64 "$DISK" >/dev/null
fi

if [[ -f "$WALL_SRC" ]]; then
    if ! mdir -i "$DISK" "::/Pictures/wall.png" >/dev/null 2>&1; then
        echo "Adding ${WALL_SRC} -> /disk/Pictures/wall.png"
        mmd -D s -i "$DISK" "::/Pictures" >/dev/null 2>&1 || true
        mcopy -i "$DISK" "$WALL_SRC" "::/Pictures/wall.png"
    fi
fi
