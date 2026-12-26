#!/usr/bin/env bash
set -euo pipefail

ISO="${1:-build/brunos64.iso}"
SERIAL_LOG="serial.log"
MON_SOCK="/tmp/brunos-mon.sock"
TIMEOUT_SEC=20

if [[ ! -f "$ISO" ]]; then
    echo "ERROR: $ISO not found. Run 'make' first." >&2
    exit 1
fi

rm -f "$SERIAL_LOG" "$MON_SOCK" build/m12_*.ppm build/m12_*.png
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
    sleep 0.04
}

hold_key() {
    local key="$1" ms="$2"
    echo "sendkey ${key} ${ms}" | socat - "UNIX-CONNECT:${MON_SOCK}" >/dev/null 2>&1 || true
    local sec
    sec=$(python3 -c "print(f'{($ms + 80)/1000:.3f}')")
    sleep "$sec"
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
    sleep 0.06
}

click_at() {
    move_to "$1" "$2"
    mon_cmd "mouse_button 1"
    sleep 0.06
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
    if [[ -f "$SERIAL_LOG" ]]; then
        echo "--- serial.log tail ---" >&2
        tail -n 40 "$SERIAL_LOG" >&2
    fi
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

echo "=== Waiting for BrunOS 64 GUI desktop ($QEMU_ACCEL) ==="
wait_for_log "[BrunOS 64] Booting into GUI desktop"
sleep 0.25

# 1. Open Start Menu and launch DOOM Launcher (item 4: y=634)
click_at 40 748
sleep 0.15
click_at 80 634
wait_for_log "'DOOM Launcher'"
sleep 0.25
screendump_png build/m12_launcher.ppm build/m12_launcher.png

# 2. Launch DOOM at 3x (960x600) and verify it fits on 1024x768
mon_cmd "sendkey 3"
sleep 0.15
mon_cmd "sendkey ret"
wait_for_log "[DOOM] Window created: 960x600 (scale=3x)"
wait_for_log "[DOOM] scale=3x"
sleep 0.2
screendump_png build/m12_scale3x.ppm build/m12_scale3x.png

# Close 3x window via X (960x600 centered: wx=32, wy=51 -> X at 980,66)
click_at 980 66
wait_for_log "[GUI] Window destroyed id=2"
sleep 0.15

# 3. Launch DOOM at 2x (640x400)
mon_cmd "sendkey 2"
sleep 0.15
mon_cmd "sendkey ret"
wait_for_log "[DOOM] Window created: 640x400 (scale=2x)"
wait_for_log "[DOOM] scale=2x"
sleep 0.2
screendump_png build/m12_title.ppm build/m12_title.png

# 4. Start a New Game (E1M1 Hangar, Hurt Me Plenty)
mon_cmd "sendkey esc"
sleep 0.25
mon_cmd "sendkey ret"
sleep 0.25
mon_cmd "sendkey ret"
sleep 0.25
mon_cmd "sendkey ret"
sleep 1.4
screendump_png build/m12_e1m1_start.ppm build/m12_e1m1_start.png

# 5. Move forward, fire pistol (Ctrl held 600ms -> ammo drops below 50), turn right, walk to corridor/door and press Space (Use)
hold_key up 1000
hold_key ctrl 600
hold_key right 260
hold_key up 1500
hold_key spc 150
sleep 0.4
screendump_png build/m12_action.ppm build/m12_action.png

# 6. Save Game to slot 0 via main menu (avoid F2, which toggles ABNT2/US globally):
#    Esc -> Down x3 (Save Game, item 3) -> Enter -> Enter (slot 0) -> "brunos" -> Enter
mon_cmd "sendkey esc"
sleep 0.25
mon_cmd "sendkey down"
sleep 0.12
mon_cmd "sendkey down"
sleep 0.12
mon_cmd "sendkey down"
sleep 0.12
mon_cmd "sendkey ret"
sleep 0.25
mon_cmd "sendkey ret"
sleep 0.25
for ch in b r u n o s; do
    mon_cmd "sendkey ${ch}"
done
mon_cmd "sendkey ret"
sleep 0.8
screendump_png build/m12_saved.ppm build/m12_saved.png

# 7. Fire more shots (ammo drops 48 -> 46), then Load Game from slot 0 via main menu:
#    Menu remembers cursor at item 3 (Save Game), so Up x1 lands on item 2 (Load Game)!
hold_key ctrl 700
sleep 0.2
mon_cmd "sendkey esc"
sleep 0.25
mon_cmd "sendkey up"
sleep 0.12
mon_cmd "sendkey ret"
sleep 0.25
mon_cmd "sendkey ret"
sleep 0.8
screendump_png build/m12_loaded.ppm build/m12_loaded.png

# 8. Test focus loss while key is held -> verify release_all_keys() runs
echo "sendkey up 800" | socat - "UNIX-CONNECT:${MON_SOCK}" >/dev/null 2>&1 || true
sleep 0.15
click_at 900 100
sleep 0.4
wait_for_log "[DOOM] Focus lost: released"

# Refocus DOOM and close cleanly via X (640x400 centered: wx=192, wy=151 -> X at 820,166)
click_at 820 166
wait_for_log "[GUI] Window destroyed id=3"

# Close DOOM Launcher (Esc)
mon_cmd "sendkey esc"
wait_for_log "[GUI] Window destroyed id=1"

# 9. Verify /doom/ contents in Terminal, capture screenshot, then clean up /doom for exact zero-leak check
click_at 56 60
click_at 56 60
wait_for_log "'Terminal (brunsh)'"
sleep 0.35
for ch in l s spc 0x73 d o o m; do
    mon_cmd "sendkey ${ch}"
done
mon_cmd "sendkey ret"
sleep 0.3
screendump_png build/m12_doom_files.ppm build/m12_doom_files.png

for f in default.cfg doomgenericdoom.cfg doomsav0.dsg; do
    for ch in r m spc 0x73 d o o m 0x73; do
        mon_cmd "sendkey ${ch}"
    done
    for (( i=0; i<${#f}; i++ )); do
        c="${f:$i:1}"
        if [[ "$c" == "." ]]; then
            mon_cmd "sendkey dot"
        else
            mon_cmd "sendkey ${c}"
        fi
    done
    mon_cmd "sendkey ret"
    sleep 0.15
done
for ch in r m spc 0x73 d o o m; do
    mon_cmd "sendkey ${ch}"
done
mon_cmd "sendkey ret"
sleep 0.2
click_at 752 62
wait_for_log "[GUI] Window destroyed id=4"
sleep 0.25

wait_for_log "[GUI] Memory check: wins=0"

cleanup
trap - EXIT

echo "=== M12 DOOM Serial Log ==="
cat "$SERIAL_LOG"
echo "==========================="

for pat in \
    "[DOOM] Starting BrunOS 64 DOOM" \
    "[DOOM] Window created: 960x600 (scale=3x)" \
    "[DOOM] Window created: 640x400 (scale=2x)" \
    "[DOOM] scale=3x" \
    "[DOOM] scale=2x" \
    "[DOOM] Focus lost: released" \
    "[DOOM] Window close requested" \
    "[GUI] Memory check: wins=0"; do
    if ! grep -qF "$pat" "$SERIAL_LOG"; then
        echo "ERROR: Missing expected DOOM marker in ${SERIAL_LOG}: ${pat}" >&2
        exit 1
    fi
done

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

echo "PASS: M12 DOOM interactive test succeeded ($QEMU_ACCEL)."
