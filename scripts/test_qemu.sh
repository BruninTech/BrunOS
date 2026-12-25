#!/usr/bin/env bash
set -euo pipefail

ISO="build/brunos64.iso"
SERIAL_LOG="serial.log"
MON_SOCK="/tmp/brunos-mon.sock"
SCREEN_PPM="build/screen.ppm"
EXPECTED="${1:-[OK] Milestone 4 complete}"
SCREEN_PNG="${2:-build/screen.png}"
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

# Give framebuffer rendering a brief moment to settle before dumping.
sleep 0.3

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

echo "PASS: Test succeeded (${EXPECTED})."
