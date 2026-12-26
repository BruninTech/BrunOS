#!/usr/bin/env bash
set -euo pipefail

ISO="${ISO:-build/brunos64-test.iso}"
SERIAL_LOG="serial.log"
MON_SOCK="/tmp/brunos-mon.sock"
SCREEN_PPM="build/screen.ppm"
EXPECTED="${1:-[OK] Milestone 8 complete}"
SCREEN_PNG="${2:-build/screen.png}"
INTERACTIVE="${3:-auto}"
TIMEOUT_SEC=15

if [[ ! -f "$ISO" ]]; then
    echo "ERROR: $ISO not found. Run 'make' first." >&2
    exit 1
fi

rm -f "$SERIAL_LOG" "$MON_SOCK" "$SCREEN_PPM" "$SCREEN_PNG"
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

if (( FOUND == 1 )) && [[ "$INTERACTIVE" == "auto" && ( "$EXPECTED" == *"Milestone 5 complete"* || "$EXPECTED" == *"Milestone 6 complete"* || "$EXPECTED" == *"Milestone 7 complete"* || "$EXPECTED" == *"Milestone 8 complete"* ) ]]; then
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

if [[ "$INTERACTIVE" == "auto" && ( "$EXPECTED" == *"Milestone 5 complete"* || "$EXPECTED" == *"Milestone 6 complete"* || "$EXPECTED" == *"Milestone 7 complete"* || "$EXPECTED" == *"Milestone 8 complete"* ) ]]; then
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
fi

if [[ "$EXPECTED" == *"Milestone 7 complete"* || "$EXPECTED" == *"Milestone 8 complete"* ]]; then
    for pat in \
        "[USER] hello" \
        "[USER] float_a" \
        "[USER] float_b" \
        "[USER CRASH] Process 'crash_div0.elf'" \
        "[USER CRASH] Process 'crash_kmem.elf'" \
        "[USER] bad_syscall" \
        "[OK] Ring 3 tests passed: hello=0, float_a=0, float_b=0, div0=-128, kmem=-142, badsys=0"; do
        if ! grep -qF "$pat" "$SERIAL_LOG"; then
            echo "ERROR: Missing expected Ring 3 marker in ${SERIAL_LOG}: ${pat}" >&2
            exit 1
        fi
    done
fi

if [[ "$EXPECTED" == *"Milestone 8 complete"* ]]; then
    for pat in \
        "[OK] VFS ready:" \
        "[USER] argv_echo" \
        "[USER] fd_leak_crash" \
        "[USER CRASH] Process 'fd_leak_crash.elf'" \
        "[USER] fs_test" \
        "[OK] VFS tests passed: fs_test=0, open_files=0"; do
        if ! grep -qF "$pat" "$SERIAL_LOG"; then
            echo "ERROR: Missing expected VFS marker in ${SERIAL_LOG}: ${pat}" >&2
            exit 1
        fi
    done

    python3 - "$SERIAL_LOG" "DOOM.WAD" <<'PYEOF'
import os, re, sys

log_path, wad_path = sys.argv[1], sys.argv[2]
with open(log_path, "r", encoding="utf-8", errors="replace") as f:
    log = f.read()

m = re.search(r"\[WAD_CHECK\] size=(\d+) samples=(\d+) fnv64=(0x[0-9a-fA-F]+)", log)
if not m:
    sys.exit("ERROR: Missing [WAD_CHECK] line in serial log")

os_size = int(m.group(1))
os_samples = int(m.group(2))
os_fnv = int(m.group(3), 16)

with open(wad_path, "rb") as wf:
    wad_size = os.fstat(wf.fileno()).st_size
    if os_size != wad_size:
        sys.exit(f"ERROR: DOOM.WAD size mismatch: OS={os_size} host={wad_size}")
    if os_samples != 64:
        sys.exit(f"ERROR: Expected 64 WAD samples, got {os_samples}")

    # Recompute exact xorshift64 offsets and FNV-1a 64-bit hash against host DOOM.WAD
    rng = 0x9E3779B97F4A7C15
    mask64 = (1 << 64) - 1
    fnv = 14695981039346656037
    expected_samples = []
    for i in range(64):
        rng ^= (rng << 13) & mask64
        rng ^= (rng >> 7)
        rng ^= (rng << 17) & mask64
        if i == 0:
            off, length = 0, 16
        elif i == 1:
            off, length = wad_size - 16, 16
        else:
            length = 16 + (rng % 49)
            off = rng % (wad_size - length + 1)
        wf.seek(off)
        data = wf.read(length)
        for b in data:
            fnv ^= b
            fnv = (fnv * 1099511628211) & mask64
        if i < 16:
            expected_samples.append((off, length, data.hex()))

    if os_fnv != fnv:
        sys.exit(f"ERROR: DOOM.WAD FNV64 mismatch: OS={os_fnv:#018x} host={fnv:#018x}")

    seen_samples = re.findall(r"\[WAD_SAMPLE\] off=(\d+) len=(\d+) hex=([0-9a-fA-F]+)", log)
    if len(seen_samples) != 16:
        sys.exit(f"ERROR: Expected 16 [WAD_SAMPLE] lines, got {len(seen_samples)}")
    for idx, ((s_off, s_len, s_hex), (e_off, e_len, e_hex)) in enumerate(zip(seen_samples, expected_samples)):
        if int(s_off) != e_off or int(s_len) != e_len or s_hex.lower() != e_hex:
            sys.exit(f"ERROR: WAD sample {idx} mismatch: OS=({s_off},{s_len},{s_hex}) host=({e_off},{e_len},{e_hex})")

print(f"PASS: DOOM.WAD verified byte-for-byte ({wad_size} bytes, 64/64 random offsets, fnv64={fnv:#018x})")
PYEOF
fi

echo "PASS: Test succeeded (${EXPECTED})."
