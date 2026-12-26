#!/usr/bin/env bash
set -euo pipefail

ISO="${1:-build/brunos64.iso}"
SERIAL_LOG="serial.log"
MON_SOCK="/tmp/brunos-mon.sock"
TIMEOUT_SEC=15

if [[ ! -f "$ISO" ]]; then
    echo "ERROR: $ISO not found. Run 'make' first." >&2
    exit 1
fi

rm -f "$SERIAL_LOG" "$MON_SOCK" build/p2_*.ppm build/p2_*.png
mkdir -p build

if [[ -z "${QEMU_ACCEL:-}" ]]; then
    if [[ -r /dev/kvm && -w /dev/kvm ]]; then
        QEMU_ACCEL="-accel kvm -cpu host"
    else
        QEMU_ACCEL="-accel tcg"
    fi
fi

# shellcheck disable=SC2086
qemu-system-x86_64 \
    $QEMU_ACCEL \
    -m 512M \
    -cdrom "$ISO" \
    -boot d \
    -display none \
    -serial "file:${SERIAL_LOG}" \
    -monitor "unix:${MON_SOCK},server,nowait" \
    -no-reboot \
    -no-shutdown &
QEMU_PID=$!

cleanup() {
    if kill -0 "$QEMU_PID" 2>/dev/null; then
        if [[ -S "$MON_SOCK" ]]; then
            echo "quit" | socat - "UNIX-CONNECT:${MON_SOCK}" >/dev/null 2>&1 || true
        fi
        for _ in $(seq 1 20); do
            if ! kill -0 "$QEMU_PID" 2>/dev/null; then break; fi
            sleep 0.1
        done
        kill -9 "$QEMU_PID" 2>/dev/null || true
    fi
    wait "$QEMU_PID" 2>/dev/null || true
    rm -f "$MON_SOCK"
}
trap cleanup EXIT

CUR_X=512
CUR_Y=384

mon_cmd() {
    echo "$1" | socat - "UNIX-CONNECT:${MON_SOCK}" >/dev/null 2>&1 || true
    sleep 0.04
}

move_to() {
    local tx="$1" ty="$2"
    while (( CUR_X != tx || CUR_Y != ty )); do
        local dx=$((tx - CUR_X))
        local dy=$((ty - CUR_Y))
        if (( dx > 80 )); then dx=80; fi
        if (( dx < -80 )); then dx=-80; fi
        if (( dy > 80 )); then dy=80; fi
        if (( dy < -80 )); then dy=-80; fi
        mon_cmd "mouse_move ${dx} ${dy}"
        CUR_X=$((CUR_X + dx))
        CUR_Y=$((CUR_Y + dy))
    done
    sleep 0.05
}

click_at() {
    move_to "$1" "$2"
    mon_cmd "mouse_button 1"
    sleep 0.06
    mon_cmd "mouse_button 0"
    sleep 0.12
}

send_cmd() {
    local s="$1"
    local i ch
    for (( i=0; i<${#s}; i++ )); do
        ch="${s:$i:1}"
        if [[ "$ch" == " " ]]; then mon_cmd "sendkey spc"
        else mon_cmd "sendkey ${ch}"; fi
    done
    mon_cmd "sendkey ret"
    sleep 0.2
}

wait_for_log() {
    local pat="$1"
    local max_ticks=$((TIMEOUT_SEC * 10))
    local elapsed=0
    while (( elapsed < max_ticks )); do
        if [[ -f "$SERIAL_LOG" ]] && grep -qF "$pat" "$SERIAL_LOG"; then
            return 0
        fi
        sleep 0.1
        elapsed=$((elapsed + 1))
    done
    echo "ERROR: Timed out waiting for '${pat}' in ${SERIAL_LOG}" >&2
    if [[ -f "$SERIAL_LOG" ]]; then tail -n 30 "$SERIAL_LOG" >&2; fi
    return 1
}

screendump_png() {
    local ppm="$1" png="$2"
    echo "screendump ${ppm}" | socat - "UNIX-CONNECT:${MON_SOCK}" >/dev/null 2>&1 || true
    local prev=-1 cur=0
    for _ in $(seq 1 20); do
        if [[ -f "$ppm" ]]; then
            cur=$(stat -c%s "$ppm" 2>/dev/null || echo 0)
            if (( cur > 0 && cur == prev )); then break; fi
            prev=$cur
        fi
        sleep 0.1
    done
    if command -v magick >/dev/null 2>&1; then magick "$ppm" "$png"; else convert "$ppm" "$png"; fi
}

echo "=== Waiting for GUI desktop ($QEMU_ACCEL) ==="
wait_for_log "[BrunOS 64] Booting into GUI desktop"
sleep 0.25

# 1. Open About (id=1) from desktop icon (56, 318)
click_at 56 318
click_at 56 318
wait_for_log "'About BrunOS 64'"
sleep 0.2

# 2. Open Terminal (id=2) from desktop icon (56, 60)
click_at 56 60
click_at 56 60
wait_for_log "'Terminal (brunsh)'"
sleep 0.35

# Run help and desktop easter egg in Terminal!
send_cmd "help"
send_cmd "desktop"
sleep 0.25
screendump_png build/p2_easter_egg.ppm build/p2_easter_egg.png

# 3. Click Start Menu -> Switch to brunsh (item 5: y=670)
click_at 40 748
sleep 0.15
click_at 80 670
wait_for_log "[BrunOS 64] Booting into brunsh (Ring 3)"
sleep 0.3
screendump_png build/p2_text_brunsh.ppm build/p2_text_brunsh.png

# 4. Run 'desktop' in text-mode brunsh to return to desktop with windows intact!
send_cmd "desktop"
wait_for_log "[GUI] Returned to desktop (2 window(s) preserved)"
sleep 0.25
screendump_png build/p2_back_to_desktop.ppm build/p2_back_to_desktop.png

# 5. Close Terminal (752, 62) and About (650, 450) and verify exact zero leaks!
click_at 752 62
wait_for_log "[GUI] Window destroyed id=2"
click_at 650 450
wait_for_log "[GUI] Window destroyed id=1"
wait_for_log "[GUI] Memory check: wins=0"

cleanup
trap - EXIT

echo "=== Part 2 Serial Log ==="
cat "$SERIAL_LOG"
echo "========================="

MEMLINE=$(grep -F "[GUI] Memory check: wins=0" "$SERIAL_LOG" | tail -n 1)
python3 - "$MEMLINE" <<'PYEOF'
import re, sys
line = sys.argv[1]
m = re.search(r"pmm=(\d+)/(\d+) heap_used=(\d+)/(\d+) heap_free=(\d+)/(\d+) open_files=(\d+)", line)
if not m:
    sys.exit(f"ERROR: Could not parse memory line: {line}")
pmm_a, pmm_b, hu_a, hu_b, hf_a, hf_b, of = map(int, m.groups())
if (pmm_a != pmm_b) or (hu_a != hu_b) or (hf_a != hf_b) or (of != 0):
    sys.exit(f"ERROR: Leak detected! {line}")
print(f"PASS: Exact zero leaks verified ({line})")
PYEOF

echo "PASS: Part 2 desktop switch & easter egg test succeeded."
