#!/usr/bin/env bash
set -euo pipefail

ISO="build/brunos64.iso"
SERIAL_LOG="serial.log"
MON_SOCK="/tmp/brunos-mon.sock"
SCREEN_PPM="build/screen.ppm"
EXPECTED="${1:-[OK] Milestone 7 complete}"
SCREEN_PNG="${2:-build/screen.png}"
INTERACTIVE="${3:-auto}"
TIMEOUT_SEC=15

if [[ ! -f "$ISO" ]]; then
    echo "ERROR: $ISO not found. Run 'make' first." >&2
    exit 1
fi

rm -f "$SERIAL_LOG" "$MON_SOCK" "$SCREEN_PPM" "$SCREEN_PNG"
mkdir -p build

qemu-system-x86_64 \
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

mon_cmd() {
    echo "$1" | socat - "UNIX-CONNECT:${MON_SOCK}" >/dev/null 2>&1 || true
    sleep 0.08
}

FOUND=0
ELAPSED=0
MAX_TICKS=$((TIMEOUT_SEC * 10))
while (( ELAPSED < MAX_TICKS )); do
    if ! kill -0 "$QEMU_PID" 2>/dev/null; then
        echo "ERROR: QEMU exited unexpectedly." >&2
        break
    fi
    if [[ -f "$SERIAL_LOG" ]] && grep -qF "$EXPECTED" "$SERIAL_LOG"; then
        FOUND=1
        break
    fi
    sleep 0.1
    ELAPSED=$((ELAPSED + 1))
done

sleep 0.3

if (( FOUND == 1 )) && [[ "$INTERACTIVE" == "auto" && ( "$EXPECTED" == *"Milestone 5 complete"* || "$EXPECTED" == *"Milestone 6 complete"* || "$EXPECTED" == *"Milestone 7 complete"* ) ]]; then
    # Test ABNT2 default typing: "ola ç;/ " + dead keys "áàãâü" + extra keys (0x73, 0x7e) + extended keys
    for k in o l a spc semicolon slash alt_r-q spc \
             bracket_left a shift-bracket_left a apostrophe a shift-apostrophe a shift-6 u spc \
             0x73 shift-0x73 0x7e spc \
             ctrl_r up right; do
        mon_cmd "sendkey ${k}"
    done
    # Switch ABNT2 -> US with F2, then type ";/:?"
    mon_cmd "sendkey f2"
    for k in semicolon slash shift-semicolon shift-slash; do
        mon_cmd "sendkey ${k}"
    done

    # Test PS/2 mouse move + left click (1) + right click (2) + middle click (4)
    mon_cmd "mouse_move 120 -40"
    mon_cmd "mouse_move 80 60"
    mon_cmd "mouse_button 1"
    sleep 0.1
    mon_cmd "mouse_button 0"
    mon_cmd "mouse_button 2"
    sleep 0.1
    mon_cmd "mouse_button 0"
    mon_cmd "mouse_button 4"
    sleep 0.1
    mon_cmd "mouse_button 0"
    sleep 0.2
fi

if [[ -S "$MON_SOCK" ]]; then
    echo "screendump ${SCREEN_PPM}" | socat - "UNIX-CONNECT:${MON_SOCK}" >/dev/null 2>&1 || true
    PREV_SIZE=-1
    for _ in $(seq 1 20); do
        if [[ -f "$SCREEN_PPM" ]]; then
            CUR_SIZE=$(stat -c%s "$SCREEN_PPM" 2>/dev/null || echo 0)
            if (( CUR_SIZE > 0 && CUR_SIZE == PREV_SIZE )); then
                break
            fi
            PREV_SIZE=$CUR_SIZE
        fi
        sleep 0.1
    done
    echo "quit" | socat - "UNIX-CONNECT:${MON_SOCK}" >/dev/null 2>&1 || true
fi

cleanup
trap - EXIT

echo "=== Serial Log ==="
if [[ -f "$SERIAL_LOG" ]]; then
    cat "$SERIAL_LOG"
else
    echo "(no serial log created)"
fi
echo "=================="

if [[ -f "$SCREEN_PPM" ]]; then
    if command -v magick >/dev/null 2>&1; then
        magick "$SCREEN_PPM" "$SCREEN_PNG"
    elif command -v convert >/dev/null 2>&1; then
        convert "$SCREEN_PPM" "$SCREEN_PNG"
    else
        echo "ERROR: ImageMagick (magick/convert) not found." >&2
        exit 1
    fi
    echo "Screenshot saved to ${SCREEN_PNG}"
else
    echo "ERROR: Screenshot ${SCREEN_PPM} was not created." >&2
    exit 1
fi

if (( FOUND != 1 )); then
    echo "ERROR: Expected marker not found in ${SERIAL_LOG}: ${EXPECTED}" >&2
    exit 1
fi

if [[ "$INTERACTIVE" == "auto" && ( "$EXPECTED" == *"Milestone 5 complete"* || "$EXPECTED" == *"Milestone 6 complete"* || "$EXPECTED" == *"Milestone 7 complete"* ) ]]; then
    for pat in \
        "[KEY] DOWN key=SEMI scan=0x27 ext=0" \
        "ch=ç" \
        "[KEY] UP key=SEMI" \
        "ch=á" \
        "ch=à" \
        "ch=ã" \
        "ch=â" \
        "ch=ü" \
        "[KEY] DOWN key=ABNT_/ scan=0x73 ext=0" \
        "[KEY] UP key=ABNT_/ scan=0x73 ext=0" \
        "[KEY] DOWN key=ABNT_. scan=0x7e ext=0" \
        "[KEY] UP key=ABNT_. scan=0x7e ext=0" \
        "[KEY] DOWN key=RCTRL scan=0x1d ext=1" \
        "[KEY] UP key=RCTRL scan=0x1d ext=1" \
        "[KEY] DOWN key=ALTGR scan=0x38 ext=1" \
        "[KEY] DOWN key=UP scan=0x48 ext=1" \
        "[KEY] DOWN key=RIGHT scan=0x4d ext=1" \
        "[LAYOUT] Switched to US" \
        "[MOUSE] move pos=" \
        "buttons=0x01 changed=0x01" \
        "buttons=0x02 changed=0x02" \
        "buttons=0x04 changed=0x04"; do
        if ! grep -qF "$pat" "$SERIAL_LOG"; then
            echo "ERROR: Missing expected input event in ${SERIAL_LOG}: ${pat}" >&2
            exit 1
        fi
    done
    # QEMU button bitmask: bit 1 = right (0x02 in PS/2 standard packet), check both carefully.
fi

if [[ "$EXPECTED" == *"Milestone 7 complete"* ]]; then
    for pat in \
        "[USER] hello" \
        "[USER] float_a" \
        "[USER] float_b" \
        "[USER CRASH] Process 'crash_div0'" \
        "[USER CRASH] Process 'crash_kmem'" \
        "[USER] bad_syscall" \
        "[OK] Ring 3 tests passed: hello=0, float_a=0, float_b=0, div0=-128, kmem=-142, badsys=0"; do
        if ! grep -qF "$pat" "$SERIAL_LOG"; then
            echo "ERROR: Missing expected Ring 3 marker in ${SERIAL_LOG}: ${pat}" >&2
            exit 1
        fi
    done
fi

echo "PASS: Test succeeded (${EXPECTED})."
