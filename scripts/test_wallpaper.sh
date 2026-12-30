#!/usr/bin/env bash
set -euo pipefail

ISO="${1:-build/brunos64.iso}"
SERIAL_LOG="serial.log"
MON_SOCK="/tmp/brunos-mon.sock"
NOWALL_DISK="build/test-nowall.img"
WALL_DISK="build/test-wall-disk.img"
TMP_DIR="build/test_wall_assets"
ARTIFACT_DIR="${ARTIFACT_DIR:-build/artifacts}"
mkdir -p "$ARTIFACT_DIR"

if [[ ! -f "$ISO" ]]; then
    echo "ERROR: $ISO not found. Run 'make' first." >&2
    exit 1
fi

if [[ ! -f "wall.png" ]]; then
    echo "ERROR: wall.png not found in project root." >&2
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
    rm -f "$SERIAL_LOG" "$MON_SOCK"
    CUR_X=512
    CUR_Y=384
    # shellcheck disable=SC2086
    qemu-system-x86_64 \
        $QEMU_ACCEL \
        -m 512M \
        -cdrom "$ISO" \
        -drive "file=${WALL_DISK},format=raw,if=ide,index=0,media=disk" \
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
    sleep 0.14
}

right_click_at() {
    move_to "$1" "$2"
    mon_cmd "mouse_button 2"
    sleep 0.06
    mon_cmd "mouse_button 0"
    sleep 0.14
}

wait_for_log() {
    local pat="$1"
    local timeout_sec="${2:-20}"
    local max_ticks=$((timeout_sec * 10))
    local elapsed=0
    while (( elapsed < max_ticks )); do
        if [[ -f "$SERIAL_LOG" ]] && grep -qF "$pat" "$SERIAL_LOG"; then
            return 0
        fi
        sleep 0.1
        elapsed=$((elapsed + 1))
    done
    echo "ERROR: Timed out waiting for '${pat}' in ${SERIAL_LOG}" >&2
    if [[ -f "$SERIAL_LOG" ]]; then tail -n 35 "$SERIAL_LOG" >&2; fi
    return 1
}

wait_for_log_count() {
    local pat="$1"
    local need="$2"
    local timeout_sec="${3:-25}"
    local max_ticks=$((timeout_sec * 10))
    local elapsed=0
    while (( elapsed < max_ticks )); do
        local got=0
        if [[ -f "$SERIAL_LOG" ]]; then
            got=$(grep -cF "$pat" "$SERIAL_LOG" || true)
        fi
        if (( got >= need )); then
            return 0
        fi
        sleep 0.1
        elapsed=$((elapsed + 1))
    done
    echo "ERROR: Timed out waiting for ${need}x '${pat}' in ${SERIAL_LOG}" >&2
    if [[ -f "$SERIAL_LOG" ]]; then tail -n 35 "$SERIAL_LOG" >&2; fi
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

rm -rf "$TMP_DIR"
mkdir -p build "$TMP_DIR"
rm -f "$NOWALL_DISK" "$WALL_DISK" build/p3_*.ppm build/p3_*.png

echo "=== 1. Test ensure_disk.sh WITHOUT wall.png ==="
WALL_SRC="/nonexistent-wall.png" DISK_SIZE="64M" ./scripts/ensure_disk.sh "$NOWALL_DISK"
fsck.fat -n "$NOWALL_DISK" >/dev/null
echo "PASS: ensure_disk.sh succeeded cleanly without wall.png"

echo "=== 2. Test ensure_disk.sh WITH wall.png and non-overwrite ==="
DISK_SIZE="128M" ./scripts/ensure_disk.sh "$WALL_DISK"
printf "do-not-overwrite\n" > "${TMP_DIR}/keep.txt"
mmd -i "$WALL_DISK" ::/Notes >/dev/null 2>&1 || true
mcopy -o -i "$WALL_DISK" "${TMP_DIR}/keep.txt" ::/Notes/keep.txt
DISK_SIZE="128M" ./scripts/ensure_disk.sh "$WALL_DISK"
mcopy -o -i "$WALL_DISK" ::/Notes/keep.txt "${TMP_DIR}/keep_out.txt"
cmp "${TMP_DIR}/keep.txt" "${TMP_DIR}/keep_out.txt"
mdir -i "$WALL_DISK" ::/Pictures | grep -qi "wall"
echo "PASS: wall.png installed and existing file preserved"

echo "=== 3. Populate synthetic test images in /disk/Pictures ==="
# Alphabetical order: 0=a_bad.png, 1=b_huge.png, 2=c_sample.bmp, 3=d_sample.jpg, 4=wall.png
python3 - "$TMP_DIR" <<'PYEOF'
import os, struct, sys, zlib
d = sys.argv[1]
# Corrupt file
with open(os.path.join(d, "a_bad.png"), "wb") as f:
    f.write(b"NOT_A_REAL_PNG_FILE_" * 4)
# Valid PNG header claiming 20000x20000 (huge image guard test)
def chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
ihdr = struct.pack(">IIBBBBB", 20000, 20000, 8, 2, 0, 0, 0)
png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IEND", b"")
with open(os.path.join(d, "b_huge.png"), "wb") as f:
    f.write(png)
PYEOF

if command -v magick >/dev/null 2>&1; then
    magick -size 640x360 plasma:blue-orange "BMP3:${TMP_DIR}/c_sample.bmp"
    magick -size 640x480 plasma:green-purple "${TMP_DIR}/d_sample.jpg"
else
    convert -size 640x360 plasma:blue-orange "BMP3:${TMP_DIR}/c_sample.bmp"
    convert -size 640x480 plasma:green-purple "${TMP_DIR}/d_sample.jpg"
fi

mcopy -o -i "$WALL_DISK" "${TMP_DIR}/a_bad.png" ::/Pictures/a_bad.png
mcopy -o -i "$WALL_DISK" "${TMP_DIR}/b_huge.png" ::/Pictures/b_huge.png
mcopy -o -i "$WALL_DISK" "${TMP_DIR}/c_sample.bmp" ::/Pictures/c_sample.bmp
mcopy -o -i "$WALL_DISK" "${TMP_DIR}/d_sample.jpg" ::/Pictures/d_sample.jpg

echo "=== 4. Boot 1: Right-click context menu & solid color ==="
start_qemu
wait_for_log "[BrunOS] Booting into GUI desktop"
sleep 0.25

right_click_at 600 300
sleep 0.15
screendump_png build/p3_context_menu.ppm build/p3_context_menu.png

click_at 660 316
wait_for_log "'Theme Settings'"
sleep 0.25
# Switch to Wallpaper tab (Theme Settings 600x460 centered at 212,135; client at 213,164)
click_at 416 228
sleep 0.2
screendump_png build/p3_settings.ppm build/p3_settings.png

# Forest Green swatch (row 1, col 0 -> client 53,179 -> screen 266,343)
click_at 266 343
# Apply Solid Color button (client 129,380 -> screen 342,544)
click_at 342 544
wait_for_log "[GUI] Wallpaper set to solid color 0x14532d"

# Close Theme Settings (screen 800, 149)
click_at 800 149
wait_for_log "[GUI] Memory check: wins=0"
verify_zero_leaks
cleanup

echo "=== 5. Boot 2: Solid persistence, bad/huge/BMP/JPEG/wall.png ==="
start_qemu
wait_for_log "[GUI] Restored solid wallpaper 0x14532d"
wait_for_log "[BrunOS] Booting into GUI desktop"
sleep 0.25
screendump_png build/p3_solid_reboot.ppm build/p3_solid_reboot.png

right_click_at 600 300
sleep 0.1
click_at 660 316
wait_for_log "'Theme Settings'"
sleep 0.2
click_at 416 228
sleep 0.2

# Row 0: a_bad.png (screen 633, 319) -> Apply Image (screen 635, 544)
click_at 633 319
click_at 635 544
sleep 0.3
screendump_png build/p3_bad_img.ppm build/p3_bad_img.png

# Row 1: b_huge.png (screen 633, 341) -> Apply Image (must reject safely)
click_at 633 341
click_at 635 544
sleep 0.3

# Row 2: c_sample.bmp (screen 633, 363) -> Apply Image
click_at 633 363
click_at 635 544
wait_for_log_count "[GUI] Wallpaper set to cached image" 1 25
sleep 0.15

# Row 3: d_sample.jpg (screen 633, 385) -> Apply Image
click_at 633 385
click_at 635 544
wait_for_log_count "[GUI] Wallpaper set to cached image" 2 25
sleep 0.15

# Row 4: wall.png (5000x2813 16-bit PNG, ~44 MiB) -> Apply Image
echo "Decoding & scaling 44 MiB 5000x2813 wall.png..."
click_at 633 407
click_at 635 544
wait_for_log_count "[GUI] Wallpaper set to cached image" 3 60
sleep 0.3

# Close Theme Settings & verify exact zero leaks
click_at 800 149
wait_for_log "[GUI] Memory check: wins=0"
verify_zero_leaks
sleep 0.15
screendump_png build/p3_wall_png.ppm build/p3_wall_png.png
cleanup

echo "=== 6. Boot 3: Cached wall.png reboot persistence ==="
start_qemu
wait_for_log "[GUI] Restored cached wallpaper (1024x768) from /disk"
wait_for_log "[BrunOS] Booting into GUI desktop"
sleep 0.25
screendump_png build/p3_wall_reboot.ppm build/p3_wall_reboot.png
cleanup

echo "=== 7. Host fsck.fat check ==="
fsck.fat -n -v "$WALL_DISK"

echo "=== 8. Copy screenshots to artifact directory ==="
mkdir -p "$ARTIFACT_DIR"
cp build/p3_context_menu.png build/p3_settings.png build/p3_solid_reboot.png \
   build/p3_bad_img.png build/p3_wall_png.png build/p3_wall_reboot.png "$ARTIFACT_DIR/"

rm -rf "$TMP_DIR" "$NOWALL_DISK" "$WALL_DISK"
echo "PASS: Part 3 wallpaper test succeeded."
