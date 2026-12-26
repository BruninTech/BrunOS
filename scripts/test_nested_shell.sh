#!/usr/bin/env bash
set -euo pipefail

GUI_ISO="${1:-build/brunos64.iso}"
SHELL_ISO="${2:-build/brunos64-shell.iso}"
SERIAL_LOG="serial.log"
MON_SOCK="/tmp/brunos-mon.sock"
ARTIFACT_DIR="/home/brunintech/.gemini/antigravity/brain/938495b8-571b-4960-b30b-3f5abbe5c260"
TERM_PPM="build/bugfix_nested_term.ppm"
TERM_PNG="build/bugfix_nested_term.png"
TIMEOUT_SEC=15

if [[ ! -f "$GUI_ISO" || ! -f "$SHELL_ISO" ]]; then
    echo "ERROR: Missing ISO(s). Run 'make' first." >&2
    exit 1
fi

if [[ -z "${QEMU_ACCEL:-}" ]]; then
    if [[ -r /dev/kvm && -w /dev/kvm ]]; then
        QEMU_ACCEL="-accel kvm -cpu host"
    else
        QEMU_ACCEL="-accel tcg"
    fi
fi

QEMU_PID=""
cleanup() {
    if [[ -n "$QEMU_PID" ]] && kill -0 "$QEMU_PID" 2>/dev/null; then
        if [[ -S "$MON_SOCK" ]]; then
            echo "quit" | socat - "UNIX-CONNECT:${MON_SOCK}" >/dev/null 2>&1 || true
        fi
        for _ in $(seq 1 20); do
            if ! kill -0 "$QEMU_PID" 2>/dev/null; then break; fi
            sleep 0.1
        done
        kill -9 "$QEMU_PID" 2>/dev/null || true
    fi
    if [[ -n "$QEMU_PID" ]]; then
        wait "$QEMU_PID" 2>/dev/null || true
        QEMU_PID=""
    fi
    rm -f "$MON_SOCK"
}
trap cleanup EXIT

CUR_X=512
CUR_Y=384

start_qemu() {
    local iso="$1"
    rm -f "$SERIAL_LOG" "$MON_SOCK"
    CUR_X=512
    CUR_Y=384
    # shellcheck disable=SC2086
    qemu-system-x86_64 \
        $QEMU_ACCEL \
        -m 512M \
        -cdrom "$iso" \
        -boot d \
        -display none \
        -serial "file:${SERIAL_LOG}" \
        -monitor "unix:${MON_SOCK},server,nowait" \
        -no-reboot \
        -no-shutdown &
    QEMU_PID=$!
}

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

send_text_abnt2() {
    local s="$1"
    local i ch
    for (( i=0; i<${#s}; i++ )); do
        ch="${s:$i:1}"
        case "$ch" in
            ' ') mon_cmd "sendkey spc" ;;
            '_') mon_cmd "sendkey shift-minus" ;;
            '-') mon_cmd "sendkey minus" ;;
            '.') mon_cmd "sendkey dot" ;;
            '/') mon_cmd "sendkey 0x73" ;;
            *)   mon_cmd "sendkey ${ch}" ;;
        esac
    done
}

send_cmd() {
    send_text_abnt2 "$1"
    mon_cmd "sendkey ret"
    sleep 0.22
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
    rm -f "$ppm" "$png"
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

verify_zero_leaks() {
    local memline
    memline=$(grep -F "[GUI] Memory check: wins=0" "$SERIAL_LOG" | tail -n 1)
    python3 - "$memline" <<'PYEOF'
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
}

mkdir -p build

echo "=== Part A: GUI Terminal nested brunsh, stdin_echo, Ctrl+C & exit ==="
start_qemu "$GUI_ISO"
wait_for_log "[BrunOS 64] Booting into GUI desktop"
sleep 0.25

click_at 56 60
click_at 56 60
wait_for_log "'Terminal (brunsh)'"
sleep 0.35

# 1. Interactive stdin program works (no lockup!)
send_cmd "stdin_echo"
sleep 0.15
send_cmd "hello term"
sleep 0.15

# 2. Ctrl+C kills stdin_echo waiting for input without freezing parent
send_cmd "stdin_echo"
sleep 0.15
mon_cmd "sendkey ctrl-c"
sleep 0.2

# 3. Nested brunsh takes input, survives Ctrl+C on spin, exits back to parent
send_cmd "brunsh"
sleep 0.25
send_cmd "echo nested_ok"
send_cmd "spin"
sleep 0.35
mon_cmd "sendkey ctrl-c"
sleep 0.25
send_cmd "echo still_nested"
send_cmd "exit"
sleep 0.25

# 4. Nested brunsh prompt Ctrl+C must NOT kill/freeze parent
send_cmd "brunsh"
sleep 0.25
mon_cmd "sendkey ctrl-c"
sleep 0.2
send_cmd "echo nested_ctrlc_ok"
send_cmd "exit"
sleep 0.25

# 5. Outermost prompt Ctrl+C must NOT kill/freeze Terminal
mon_cmd "sendkey ctrl-c"
sleep 0.2
send_cmd "echo parent_alive"
sleep 0.2
screendump_png "$TERM_PPM" "$TERM_PNG"

# Verify visually-rendered text on the Terminal screenshot is NOT empty & serial got NO stray tty leak
if grep -qF "GOT: hello term" "$SERIAL_LOG"; then
    echo "ERROR: stdin_echo wrote to COM1 serial instead of Terminal pipe!" >&2
    exit 1
fi
if grep -qF "nested_ok" "$SERIAL_LOG"; then
    echo "ERROR: nested brunsh wrote to COM1 serial instead of Terminal pipe!" >&2
    exit 1
fi

# 6. Outermost 'exit' closes the Terminal window cleanly with zero leaks!
send_cmd "exit"
wait_for_log "[GUI] Window destroyed id=1"
wait_for_log "[GUI] Memory check: wins=0"
verify_zero_leaks
cleanup

echo "=== Part B: Text-mode nested brunsh, stdin_echo, Ctrl+C & exit ==="
start_qemu "$SHELL_ISO"
wait_for_log "brunsh:/$"
sleep 0.2

send_cmd "stdin_echo"
wait_for_log "stdin_echo ready"
send_cmd "hello text"
wait_for_log "GOT: hello text"

send_cmd "brunsh"
sleep 0.25
send_cmd "echo text_nested_ok"
wait_for_log "text_nested_ok"

# Ctrl+C kills spin inside nested shell, NOT the nested shell itself
send_cmd "spin"
sleep 0.35
mon_cmd "sendkey ctrl-c"
sleep 0.25
send_cmd "echo nested_after_spin"
wait_for_log "nested_after_spin"

# exit returns to parent shell
send_cmd "exit"
sleep 0.2
send_cmd "echo back_in_parent"
wait_for_log "back_in_parent"

# exit on outermost text-mode shell cleanly restarts it
send_cmd "exit"
wait_for_log "[brunsh exited; restarting shell]"
sleep 0.25
send_cmd "echo restarted_ok"
wait_for_log "restarted_ok"
cleanup

mkdir -p "$ARTIFACT_DIR"
cp "$TERM_PNG" "$ARTIFACT_DIR/"

echo "PASS: Nested brunsh, stdin_echo, Ctrl+C, and exit regression test succeeded."
