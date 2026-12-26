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

rm -f "$SERIAL_LOG" "$MON_SOCK" \
      build/gui_desktop.ppm build/gui_desktop.png \
      build/gui_drag.ppm build/gui_drag.png \
      build/gui_start.ppm build/gui_start.png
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
            if ! kill -0 "$QEMU_PID" 2>/dev/null; then
                break
            fi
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
    sleep 0.06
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
    sleep 0.08
}

click_at() {
    move_to "$1" "$2"
    mon_cmd "mouse_button 1"
    sleep 0.08
    mon_cmd "mouse_button 0"
    sleep 0.12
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
    return 1
}

screendump_png() {
    local ppm="$1" png="$2"
    echo "screendump ${ppm}" | socat - "UNIX-CONNECT:${MON_SOCK}" >/dev/null 2>&1 || true
    local prev=-1 cur=0
    for _ in $(seq 1 20); do
        if [[ -f "$ppm" ]]; then
            cur=$(stat -c%s "$ppm" 2>/dev/null || echo 0)
            if (( cur > 0 && cur == prev )); then
                break
            fi
            prev=$cur
        fi
        sleep 0.1
    done
    if command -v magick >/dev/null 2>&1; then
        magick "$ppm" "$png"
    else
        convert "$ppm" "$png"
    fi
}

echo "=== Waiting for GUI desktop & demo apps ==="
wait_for_log "[GUI] Full-screen redraw"
wait_for_log "'BrunOS Monitor'"
wait_for_log "'Mini Paint'"
sleep 0.4

# Screenshot 1: initial overlapping windows, taskbar, clock, cursor
screendump_png build/gui_desktop.ppm build/gui_desktop.png

# Click lower window (BrunOS Monitor at 70,60 titlebar 71..431, 61..89) to raise & focus it
click_at 160 75
# Type ABNT2 accented text into the focused window
for k in o l bracket_left a; do
    mon_cmd "sendkey ${k}"
done
sleep 0.15

# Drag BrunOS Monitor titlebar by (+110, +50): (160,75) -> (270,125)
mon_cmd "mouse_button 1"
sleep 0.06
move_to 270 125
mon_cmd "mouse_button 0"
sleep 0.25

# Screenshot 2: dragged & raised window with typed ABNT2 text
screendump_png build/gui_drag.ppm build/gui_drag.png

# After drag, BrunOS Monitor outer frame is at (180, 110), w=360, titlebar y=111..139
# Minimize button: x = 181 + 360 - 52 = 489 .. 515, y = 111..139 -> click (502, 125)
click_at 502 125
wait_for_log "[GUI] Window minimized"
# Restore from its taskbar tab (first tab: x=90..260, y=734..764)
click_at 150 748
wait_for_log "[GUI] Window restored"

# Launch crashing app via F9 -> verify crash + window cleanup
mon_cmd "sendkey f9"
wait_for_log "[USER CRASH] Process 'gui_crash.elf'"
wait_for_log "cleanup pid="

# Launch unresponsive app via F10 (outer frame 520,260, w=240 -> close X at x=521+240-13=748, y=274)
mon_cmd "sendkey f10"
wait_for_log "'Hung App'"
sleep 0.2
click_at 748 274
sleep 0.15
click_at 748 274
wait_for_log "[GUI] Force-closing unresponsive window"

# Open Start Menu (Start button at 0..84, 730..768) and take Screenshot 3
click_at 40 748
sleep 0.2
screendump_png build/gui_start.ppm build/gui_start.png

# Close Start Menu by clicking desktop empty area
click_at 800 500
sleep 0.15

# Close Mini Paint (outer frame 290,140, w=340 -> close X at x=291+340-13=618, y=154)
click_at 618 154
sleep 0.2

# Close BrunOS Monitor (outer frame 180,110, w=360 -> close X at x=181+360-13=528, y=124)
click_at 528 124
wait_for_log "[GUI] Memory check: wins=0"

# Click Start Menu -> Reboot (item 3 at y = 730 - 156 + 6 + 3*36 + 18 = 706)
click_at 40 748
sleep 0.15
click_at 80 706
wait_for_log "[SYS] Reboot requested"

cleanup
trap - EXIT

echo "=== GUI Serial Log ==="
cat "$SERIAL_LOG"
echo "======================"

for pat in \
    "Boot mode    : gui" \
    "[OK] GUI compositor ready" \
    "[GUI] Full-screen redraw" \
    "[GUI] Window created id=1" \
    "[GUI] Window created id=2" \
    "[GUI] Window minimized" \
    "[GUI] Window restored" \
    "[USER CRASH] Process 'gui_crash.elf'" \
    "[GUI] Force-closing unresponsive window" \
    "[GUI] Memory check: wins=0" \
    "[SYS] Reboot requested"; do
    if ! grep -qF "$pat" "$SERIAL_LOG"; then
        echo "ERROR: Missing expected GUI marker in ${SERIAL_LOG}: ${pat}" >&2
        exit 1
    fi
done

echo "Screenshots saved to build/gui_desktop.png, build/gui_drag.png, build/gui_start.png"
echo "PASS: GUI interactive test succeeded."
