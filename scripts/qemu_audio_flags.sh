#!/usr/bin/env bash
# Print QEMU audio flags using PipeWire when available, falling back cleanly to none.
set -euo pipefail

RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"
if [[ -S "${RUNTIME_DIR}/pipewire-0" ]] && command -v pw-cli >/dev/null 2>&1; then
    if pw-cli info 0 >/dev/null 2>&1; then
        echo "-audiodev pipewire,id=audio0 -device AC97,audiodev=audio0"
        exit 0
    fi
fi

echo "-audiodev none,id=audio0 -device AC97,audiodev=audio0"
