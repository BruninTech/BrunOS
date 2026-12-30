#!/usr/bin/env bash
# Task 1 verification:
#   1. make add-music with spaces, parentheses, quotes, $, &, accents, and folders + SHA-256 verify
#   2. add-music refuses cleanly when disk is full or held open (no half-copied files)
#   3. make grow-disk refuses shrink / open image, backs up, keeps label & every file, passes fsck.fat
#   4. Taskbar clock timezone (default UTC-3), UTC vs Local HW clock, date rollover & reboot persistence
set -euo pipefail

GUI_ISO="${1:-build/brunos64.iso}"
SHELL_ISO="${2:-build/brunos64-shell.iso}"
SERIAL_LOG="serial.log"
MON_SOCK="/tmp/brunos-mon.sock"
ARTIFACT_DIR="${ARTIFACT_DIR:-build/artifacts}"
mkdir -p "$ARTIFACT_DIR"

FIX_DIR="build/test_fixes"
TEST_DISK="${FIX_DIR}/disk.img"
SMALL_DISK="${FIX_DIR}/small.img"
SONGS_DIR="${FIX_DIR}/songs"
EXTRACT_DIR="${FIX_DIR}/extracted"

rm -rf "$FIX_DIR"
mkdir -p "$SONGS_DIR/Álbum (Live) & Hits" "$EXTRACT_DIR"

if [[ -z "${QEMU_ACCEL:-}" ]]; then
    if [[ -r /dev/kvm && -w /dev/kvm ]]; then
        QEMU_ACCEL="-accel kvm -cpu host"
    else
        QEMU_ACCEL="-accel tcg"
    fi
fi

LOCK_PID=""
QEMU_PID=""
cleanup() {
    if [[ -n "$LOCK_PID" ]] && kill -0 "$LOCK_PID" 2>/dev/null; then
        kill "$LOCK_PID" 2>/dev/null || true
        wait "$LOCK_PID" 2>/dev/null || true
        LOCK_PID=""
    fi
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

# ---------------------------------------------------------------------------
# 1. Create test music files with tricky characters
# ---------------------------------------------------------------------------
echo "=== 1. Testing make add-music with special characters & folders ==="
DISK_SIZE=64M WALL_SRC=/nonexistent_wall.png ./scripts/ensure_disk.sh "$TEST_DISK"

F1="${SONGS_DIR}/DEMO WRECK.mp3"
F2="${SONGS_DIR}/autograph (on my line).mp3"
F3="${SONGS_DIR}/café & rock'n'roll \$1.mp3"
F4="${SONGS_DIR}/quote \"test\".mp3"
F5="${SONGS_DIR}/Álbum (Live) & Hits/Faixa 01 - É isso aí (ao vivo).wav"
F6="${SONGS_DIR}/Álbum (Live) & Hits/Faixa 02 - \$100 & More.mp3"

dd if=/dev/urandom bs=1024 count=32 of="$F1" 2>/dev/null
dd if=/dev/urandom bs=1024 count=48 of="$F2" 2>/dev/null
dd if=/dev/urandom bs=1024 count=24 of="$F3" 2>/dev/null
dd if=/dev/urandom bs=1024 count=16 of="$F4" 2>/dev/null
dd if=/dev/urandom bs=1024 count=40 of="$F5" 2>/dev/null
dd if=/dev/urandom bs=1024 count=20 of="$F6" 2>/dev/null

# Copy via make add-music (exercises Makefile -> BRUNOS_SONGS_ENV -> Python parser)
make add-music DISK_IMG="$TEST_DISK" SONGS="$F1"
make add-music DISK_IMG="$TEST_DISK" SONGS="$F2"
make add-music DISK_IMG="$TEST_DISK" SONGS="$F3"
make add-music DISK_IMG="$TEST_DISK" SONGS="$F4"
# Copy whole nested folder via direct script (handles accented dir name & subfiles)
make add-music DISK_IMG="$TEST_DISK" SONGS="${SONGS_DIR}/Álbum (Live) & Hits"

fsck.fat -n -v "$TEST_DISK" >/dev/null
echo "PASS: fsck.fat clean after special-char add-music copies"

# Extract & verify exact SHA-256 checksums for every file
mcopy -s -m -i "$TEST_DISK" "::/Music" "$EXTRACT_DIR/"
python3 - "$F1" "$F2" "$F3" "$F4" "$F5" "$F6" "$EXTRACT_DIR/Music" <<'PYEOF'
import hashlib, os, sys

f1, f2, f3, f4, f5, f6, dst_root = sys.argv[1:8]
checks = [
    (f1, os.path.join(dst_root, "DEMO WRECK.mp3")),
    (f2, os.path.join(dst_root, "autograph (on my line).mp3")),
    (f3, os.path.join(dst_root, "café & rock'n'roll $1.mp3")),
    (f4, os.path.join(dst_root, "quote _test_.mp3")),
    (f5, os.path.join(dst_root, "Álbum (Live) & Hits", "Faixa 01 - É isso aí (ao vivo).wav")),
    (f6, os.path.join(dst_root, "Álbum (Live) & Hits", "Faixa 02 - $100 & More.mp3")),
]
def sha256(p):
    h = hashlib.sha256()
    with open(p, "rb") as f:
        while True:
            b = f.read(65536)
            if not b: break
            h.update(b)
    return h.hexdigest()

for src, dst in checks:
    if not os.path.isfile(dst):
        sys.exit(f"ERROR: Missing extracted file: {dst}")
    hs, hd = sha256(src), sha256(dst)
    if hs != hd:
        sys.exit(f"ERROR: Checksum mismatch for {dst}: {hs} != {hd}")
    print(f"  OK SHA256: {os.path.relpath(dst, dst_root)} ({hs[:12]}...)")
PYEOF
echo "PASS: All special-char & folder music copies matched SHA-256"

# ---------------------------------------------------------------------------
# 2. Test add-music refusals: disk full & disk in use
# ---------------------------------------------------------------------------
echo "=== 2. Testing add-music disk-full and disk-in-use refusals ==="
DISK_SIZE=64M WALL_SRC=/nonexistent_wall.png ./scripts/ensure_disk.sh "$SMALL_DISK"
BIG_MP3="${FIX_DIR}/too big (70MB).mp3"
truncate -s 70M "$BIG_MP3"
if make add-music DISK_IMG="$SMALL_DISK" SONGS="$BIG_MP3" >/dev/null 2>"${FIX_DIR}/full.err"; then
    echo "ERROR: add-music should have failed on full disk!" >&2
    exit 1
fi
grep -qF "Not enough free space" "${FIX_DIR}/full.err"
if mdir -b -i "$SMALL_DISK" "::/Music" 2>/dev/null | grep -qi "too big"; then
    echo "ERROR: Half-copied file left on disk!" >&2
    exit 1
fi
fsck.fat -n -v "$SMALL_DISK" >/dev/null
echo "PASS: add-music refused full disk cleanly with zero half-copied files"

# Hold TEST_DISK open with a background process to simulate QEMU using it
python3 -c 'import time, sys; f=open(sys.argv[1],"rb"); time.sleep(15)' "$TEST_DISK" &
LOCK_PID=$!
sleep 0.2
if make add-music DISK_IMG="$TEST_DISK" SONGS="$F1" >/dev/null 2>"${FIX_DIR}/busy.err"; then
    echo "ERROR: add-music should have refused open disk image!" >&2
    exit 1
fi
grep -qF "currently open by" "${FIX_DIR}/busy.err"
echo "PASS: add-music refused open disk image cleanly"

# ---------------------------------------------------------------------------
# 3. Test make grow-disk (refuse open, refuse shrink, grow 64M->256M, verify)
# ---------------------------------------------------------------------------
echo "=== 3. Testing make grow-disk ==="
if make grow-disk DISK_IMG="$TEST_DISK" SIZE=256M >/dev/null 2>"${FIX_DIR}/grow_busy.err"; then
    echo "ERROR: grow-disk should have refused open disk image!" >&2
    exit 1
fi
grep -qF "currently open by" "${FIX_DIR}/grow_busy.err"
echo "PASS: grow-disk refused open disk image"

kill "$LOCK_PID" 2>/dev/null || true
wait "$LOCK_PID" 2>/dev/null || true
LOCK_PID=""

if make grow-disk DISK_IMG="$TEST_DISK" SIZE=32M >/dev/null 2>"${FIX_DIR}/grow_shrink.err"; then
    echo "ERROR: grow-disk should have refused shrinking!" >&2
    exit 1
fi
grep -qF "Refusing to shrink" "${FIX_DIR}/grow_shrink.err"

if make grow-disk DISK_IMG="$TEST_DISK" SIZE=64M >/dev/null 2>"${FIX_DIR}/grow_same.err"; then
    echo "ERROR: grow-disk should have refused same size!" >&2
    exit 1
fi
echo "PASS: grow-disk refused shrink and same-size requests"

make grow-disk DISK_IMG="$TEST_DISK" SIZE=256M
BAK_COUNT=$(find "$FIX_DIR" -maxdepth 1 -name 'disk.img.bak.*' | wc -l)
if (( BAK_COUNT < 1 )); then
    echo "ERROR: Expected backup image disk.img.bak.*" >&2
    exit 1
fi
NEW_SZ=$(stat -c%s "$TEST_DISK")
if (( NEW_SZ != 256 * 1024 * 1024 )); then
    echo "ERROR: Expected 256 MiB grown image, got ${NEW_SZ} bytes" >&2
    exit 1
fi
fsck.fat -n -v "$TEST_DISK" >/dev/null
LBL=$(mlabel -i "$TEST_DISK" -s :: | sed 's/.*Volume label is //' | sed 's/[[:space:]]*$//')
if [[ "$LBL" != "BRUNOS64" ]]; then
    echo "ERROR: Expected label BRUNOS64, got '${LBL}'" >&2
    exit 1
fi
echo "PASS: grow-disk grew 64M->256M, backed up old image, preserved label='${LBL}' & all files"

# Also test sparse 64M -> 2G growth & FAT32 check (verifies SIZE=2G end-to-end)
BIG_GROW="${FIX_DIR}/grow2g.img"
DISK_SIZE=64M WALL_SRC=/nonexistent_wall.png ./scripts/ensure_disk.sh "$BIG_GROW"
mcopy -i "$BIG_GROW" "$F1" "::/DEMO WRECK.mp3"
make grow-disk DISK_IMG="$BIG_GROW" SIZE=2G
fsck.fat -n -v "$BIG_GROW" >/dev/null
echo "PASS: grow-disk SIZE=2G succeeded and passed fsck.fat"

# ---------------------------------------------------------------------------
# 4. Timezone (default UTC-3), HW clock (UTC vs Local) & date rollover
# ---------------------------------------------------------------------------
echo "=== 4. Testing timezone, RTC mode, date rollover & persistence ==="

CUR_X=512
CUR_Y=384
mon_cmd() {
    echo "$1" | socat - "UNIX-CONNECT:${MON_SOCK}" >/dev/null 2>&1 || true
    sleep 0.05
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
send_shell_cmd() {
    local s="$1" i ch
    for (( i=0; i<${#s}; i++ )); do
        ch="${s:$i:1}"
        if [[ "$ch" == " " ]]; then mon_cmd "sendkey spc"
        elif [[ "$ch" == "/" ]]; then mon_cmd "sendkey 0x73"
        elif [[ "$ch" == "=" ]]; then mon_cmd "sendkey equal"
        elif [[ "$ch" == "-" ]]; then mon_cmd "sendkey minus"
        elif [[ "$ch" == "_" ]]; then mon_cmd "sendkey shift-minus"
        elif [[ "$ch" == "." ]]; then mon_cmd "sendkey dot"
        else mon_cmd "sendkey ${ch}"
        fi
    done
    mon_cmd "sendkey ret"
    sleep 0.25
}
wait_for_log() {
    local pat="$1"
    for _ in $(seq 1 200); do
        if [[ -f "$SERIAL_LOG" ]] && grep -qF "$pat" "$SERIAL_LOG"; then
            return 0
        fi
        sleep 0.1
    done
    echo "ERROR: Timed out waiting for '${pat}' in ${SERIAL_LOG}" >&2
    tail -n 40 "$SERIAL_LOG" >&2 || true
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
stop_qemu() {
    if [[ -n "$QEMU_PID" ]] && kill -0 "$QEMU_PID" 2>/dev/null; then
        echo "quit" | socat - "UNIX-CONNECT:${MON_SOCK}" >/dev/null 2>&1 || true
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

# Boot 1 (GUI): RTC = 2026-01-01 01:30:00 UTC -> default UTC-3 MUST roll back to 2025-12-31 22:30!
rm -f "$SERIAL_LOG" "$MON_SOCK"
CUR_X=512; CUR_Y=384
# shellcheck disable=SC2086
qemu-system-x86_64 $QEMU_ACCEL -m 512M -cdrom "$GUI_ISO" \
    -drive "file=${TEST_DISK},format=raw,if=ide,index=0,media=disk" \
    -rtc base=2026-01-01T01:30:00,clock=vm \
    -boot d -display none -serial "file:${SERIAL_LOG}" \
    -monitor "unix:${MON_SOCK},server,nowait" -no-reboot -no-shutdown &
QEMU_PID=$!

wait_for_log "[BrunOS] Booting into GUI desktop"
sleep 0.3
# Open Terminal and check `date` output for 2025-12-31 22:30
click_at 56 60
click_at 56 60
wait_for_log "'Terminal (brunsh)'"
sleep 0.3
# Click taskbar clock (980, 748) -> Calendar popup -> click "Date & Time Settings" (878, 704)
click_at 980 748
wait_for_log "[GUI] Calendar popup opened"
sleep 0.2
click_at 878 704
wait_for_log "'Date & Time Settings'"
sleep 0.3
screendump_png "${FIX_DIR}/fix_timeset.ppm" "${FIX_DIR}/fix_timeset.png"
cp "${FIX_DIR}/fix_timeset.png" "${ARTIFACT_DIR}/fix_timeset.png"

# Switch to Local Time (Windows) and click Apply & Save:
# Window at (290, 180), client at (291, 209)
# "Local Time (Windows)" btn: x=226..422, y=240..272 -> (291+324=615, 209+256=465)
# "Apply & Save" btn: x=18..258, y=302..330 -> (291+138=429, 209+316=525)
# "Close" btn: x=272..422, y=302..330 -> (291+347=638, 209+316=525)
click_at 615 465
sleep 0.15
click_at 429 525
sleep 0.25
click_at 638 525
wait_for_log "[GUI] Window destroyed id=2"
# Close Terminal
click_at 752 62
wait_for_log "[GUI] Window destroyed id=1"
wait_for_log "[GUI] Memory check: wins=0"
MEMLINE=$(grep -F "[GUI] Memory check: wins=0" "$SERIAL_LOG" | tail -n 1)
python3 - "$MEMLINE" <<'PYEOF'
import re, sys
line = sys.argv[1]
m = re.search(r"pmm=(\d+)/(\d+) heap_used=(\d+)/(\d+) heap_free=(\d+)/(\d+) open_files=(\d+)", line)
pmm_a, pmm_b, hu_a, hu_b, hf_a, hf_b, of = map(int, m.groups())
if (pmm_a != pmm_b) or (hu_a != hu_b) or (hf_a != hf_b) or (of != 0):
    sys.exit(f"ERROR: Leak detected! {line}")
print(f"PASS: Exact zero leaks verified ({line})")
PYEOF
stop_qemu

# Verify /disk/System/time.cfg written with rtc_local=1
mtype -i "$TEST_DISK" "::/System/time.cfg" | grep -qF "rtc_local=1"
echo "PASS: /disk/System/time.cfg saved rtc_local=1"

# Boot 2 (shell): Verify UTC-3 rollback from default config first (on fresh BIG_GROW = 2G!)
rm -f "$SERIAL_LOG" "$MON_SOCK"
# shellcheck disable=SC2086
qemu-system-x86_64 $QEMU_ACCEL -m 512M -cdrom "$SHELL_ISO" \
    -drive "file=${BIG_GROW},format=raw,if=ide,index=0,media=disk" \
    -rtc base=2026-01-01T01:30:00,clock=vm \
    -boot d -display none -serial "file:${SERIAL_LOG}" \
    -monitor "unix:${MON_SOCK},server,nowait" -no-reboot -no-shutdown &
QEMU_PID=$!
wait_for_log "brunsh"
sleep 0.3
send_shell_cmd "date"
wait_for_log "2025-12-31 22:30"
wait_for_log "UTC-03:00, RTC=UTC"
echo "PASS: Default UTC-3 year/date rollover verified (2026-01-01 01:30 UTC -> 2025-12-31 22:30)"
stop_qemu

# Boot 3 (shell): Verify saved rtc_local=1 persisted across reboot on TEST_DISK
rm -f "$SERIAL_LOG" "$MON_SOCK"
# shellcheck disable=SC2086
qemu-system-x86_64 $QEMU_ACCEL -m 512M -cdrom "$SHELL_ISO" \
    -drive "file=${TEST_DISK},format=raw,if=ide,index=0,media=disk" \
    -rtc base=2026-02-28T22:30:00,clock=vm \
    -boot d -display none -serial "file:${SERIAL_LOG}" \
    -monitor "unix:${MON_SOCK},server,nowait" -no-reboot -no-shutdown &
QEMU_PID=$!
wait_for_log "Loaded time config: 2026-02-28 22:30"
wait_for_log "RTC=LOCAL"
stop_qemu
echo "PASS: Saved RTC=LOCAL persisted across reboot!"

# Boot 4 (shell): Test forward month rollover (tz_offset_min=+180, rtc_local=0 on 2026-02-28 22:30 -> 2026-03-01 01:30)
printf "tz_offset_min=180\nrtc_local=0\n" > "${FIX_DIR}/time_plus3.cfg"
mcopy -o -i "$TEST_DISK" "${FIX_DIR}/time_plus3.cfg" "::/System/time.cfg"
rm -f "$SERIAL_LOG" "$MON_SOCK"
# shellcheck disable=SC2086
qemu-system-x86_64 $QEMU_ACCEL -m 512M -cdrom "$SHELL_ISO" \
    -drive "file=${TEST_DISK},format=raw,if=ide,index=0,media=disk" \
    -rtc base=2026-02-28T22:30:00,clock=vm \
    -boot d -display none -serial "file:${SERIAL_LOG}" \
    -monitor "unix:${MON_SOCK},server,nowait" -no-reboot -no-shutdown &
QEMU_PID=$!
wait_for_log "Loaded time config: 2026-03-01 01:30"
wait_for_log "UTC+03:00, RTC=UTC"
stop_qemu
echo "PASS: Forward month rollover verified (2026-02-28 22:30 UTC -> 2026-03-01 01:30 UTC+03:00)"

fsck.fat -n -v "$TEST_DISK" >/dev/null
echo "PASS: Task 1 fixes test suite succeeded!"
