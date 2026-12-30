#!/usr/bin/env bash
# Task 2 verification: Real Legacy BIOS PC & USB boot compatibility + disk safety.
#   Test A: Foreign second disk (label WINDOWS) left bit-for-bit untouched across ALL apps,
#           both alone (RAM-only mode) and alongside a BRUNOS64 disk.
#   Test B: Safe mode (nodisk noaudio) skips both ATA and AC97 probing.
#   Test C: >4 GB RAM (-m 6G) + multi-core (-smp 4) + AC97 (<4 GiB DMA).
#   Test D: Multiple resolutions (800x600x32, 1280x720x32, 1920x1080x32).
#   Test E: Hardware Info screen (mode=hwinfo + GUI hwinfo.elf) screenshots.
#   Test F: make usb image contains no wall.png/music & boots as raw HDD/USB in QEMU.
set -euo pipefail

GUI_ISO="${1:-build/brunos64.iso}"
SERIAL_LOG="serial.log"
MON_SOCK="/tmp/brunos-mon.sock"
ARTIFACT_DIR="${ARTIFACT_DIR:-build/artifacts}"
mkdir -p "$ARTIFACT_DIR"
USB_TEST_DIR="build/test_usb"
FOREIGN_DISK="${USB_TEST_DIR}/windows.img"
BRUNOS_DISK="${USB_TEST_DIR}/brunos.img"
USB_IMG="build/brunos64-usb.img"

rm -rf "$USB_TEST_DIR"
mkdir -p "$USB_TEST_DIR"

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
right_click_at() {
    move_to "$1" "$2"
    mon_cmd "mouse_button 2"
    sleep 0.06
    mon_cmd "mouse_button 0"
    sleep 0.14
}
wait_for_log() {
    local pat="$1"
    local timeout_sec="${2:-25}"
    local ticks=$((timeout_sec * 10))
    for (( i=0; i<ticks; i++ )); do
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
    for _ in $(seq 1 25); do
        if [[ -f "$ppm" ]]; then
            cur=$(stat -c%s "$ppm" 2>/dev/null || echo 0)
            if (( cur > 0 && cur == prev )); then break; fi
            prev=$cur
        fi
        sleep 0.1
    done
    if command -v magick >/dev/null 2>&1; then magick "$ppm" "$png"; else convert "$ppm" "$png"; fi
}
make_variant_iso() {
    local name="$1" cmdline="$2" res="$3" out_iso="$4"
    local root="${USB_TEST_DIR}/iso_${name}"
    rm -rf "$root"
    mkdir -p "$root/boot/limine"
    cp build/iso_root/boot/brunos64.elf "$root/boot/"
    cp build/iso_root/boot/initrd.tar "$root/boot/"
    cp build/iso_root/DOOM.WAD "$root/"
    cp vendor/limine/limine-bios.sys vendor/limine/limine-bios-cd.bin "$root/boot/limine/"
    cat > "$root/boot/limine/limine.conf" <<EOF
timeout: 0
verbose: yes
default_entry: 1

/BrunOS Variant
    protocol: limine
    path: boot():/boot/brunos64.elf
    cmdline: ${cmdline}
    resolution: ${res}
    module_path: boot():/boot/initrd.tar
    module_path: boot():/DOOM.WAD
EOF
    xorriso -as mkisofs -R -r -J \
        -b boot/limine/limine-bios-cd.bin \
        -no-emul-boot -boot-load-size 4 -boot-info-table \
        --protective-msdos-label \
        "$root" -o "$out_iso" >/dev/null 2>&1
    vendor/limine/limine bios-install "$out_iso" --quiet
}

# ---------------------------------------------------------------------------
# Test A: Disk Safety — foreign WINDOWS disk untouched across EVERY app
# ---------------------------------------------------------------------------
echo "=== Test A: Disk safety (foreign WINDOWS disk untouched) ==="
truncate -s 64M "$FOREIGN_DISK"
mkfs.fat -F 32 -n WINDOWS "$FOREIGN_DISK" >/dev/null
printf "Do not touch this Windows disk!\n" > "${USB_TEST_DIR}/important.txt"
mcopy -i "$FOREIGN_DISK" "${USB_TEST_DIR}/important.txt" "::/important.txt"
FOREIGN_SHA_BEFORE="$(sha256sum "$FOREIGN_DISK" | awk '{print $1}')"

rm -f "$SERIAL_LOG" "$MON_SOCK"
CUR_X=512; CUR_Y=384
# shellcheck disable=SC2086
qemu-system-x86_64 $QEMU_ACCEL -m 512M -cdrom "$GUI_ISO" \
    -drive "file=${FOREIGN_DISK},format=raw,if=ide,index=0,media=disk" \
    -boot d -display none -serial "file:${SERIAL_LOG}" \
    -monitor "unix:${MON_SOCK},server,nowait" -no-reboot -no-shutdown &
QEMU_PID=$!

wait_for_log "[SAFE] Skipping ata0"
wait_for_log "No BRUNOS64 volume found"
wait_for_log "[BrunOS] Booting into GUI desktop"
sleep 0.35
screendump_png "${USB_TEST_DIR}/usb_ram_only.ppm" "${USB_TEST_DIR}/usb_ram_only.png"
cp "${USB_TEST_DIR}/usb_ram_only.png" "${ARTIFACT_DIR}/usb_ram_only.png"

# Open every app and interact (About, Hardware Info, Terminal, File Manager, Editor,
# Wallpaper Settings, Time Settings, Music Player, DOOM Launcher)
# 1. Right-click empty desktop -> Theme Settings
right_click_at 500 300
sleep 0.15
click_at 540 316
wait_for_log "'Theme Settings'"
sleep 0.2
mon_cmd "sendkey esc"
sleep 0.15

# 2. Right-click empty desktop -> Control Panel -> Hardware Info
right_click_at 500 300
sleep 0.15
click_at 540 346
wait_for_log "'Control Panel'"
sleep 0.2
click_at 513 414
wait_for_log "'Hardware Info'"
sleep 0.25
screendump_png "${USB_TEST_DIR}/usb_hwinfo_gui.ppm" "${USB_TEST_DIR}/usb_hwinfo_gui.png"
cp "${USB_TEST_DIR}/usb_hwinfo_gui.png" "${ARTIFACT_DIR}/usb_hwinfo_gui.png"
mon_cmd "sendkey esc"
sleep 0.15
mon_cmd "sendkey esc"
sleep 0.15

# 3. Click taskbar clock -> Calendar popup -> Date & Time Settings -> Apply
click_at 980 748
wait_for_log "[GUI] Calendar popup opened"
sleep 0.2
click_at 878 704
wait_for_log "'Date & Time Settings'"
sleep 0.15
click_at 429 525   # Apply & Save (must stay RAM only!)
sleep 0.15
mon_cmd "sendkey esc"
sleep 0.15

# 4. Desktop icons: Terminal, Files, Editor, About, DOOM, Music
for spec in \
    "56 60 'Terminal (brunsh)'" \
    "56 146 'File Manager'" \
    "56 232 'Text Editor'" \
    "56 318 'About BrunOS'" \
    "56 404 'DOOM Launcher'" \
    "56 490 'Music Player'"; do
    read -r ix iy pat <<< "$spec"
    pat="${pat#\'}"
    pat="${pat%\'}"
    click_at "$ix" "$iy"
    click_at "$ix" "$iy"
    wait_for_log "$pat"
    sleep 0.15
    if [[ "$pat" == "Terminal (brunsh)" ]]; then
        click_at 752 62
    elif [[ "$pat" == "File Manager" ]]; then
        click_at 708 114
    elif [[ "$pat" == "Text Editor" ]]; then
        click_at 788 94
    elif [[ "$pat" == "About BrunOS" ]]; then
        mon_cmd "sendkey esc"
    elif [[ "$pat" == "DOOM Launcher" ]]; then
        mon_cmd "sendkey esc"
    elif [[ "$pat" == "Music Player" ]]; then
        mon_cmd "sendkey esc"
    fi
    sleep 0.2
done

wait_for_log "[GUI] Memory check: wins=0"
MEMLINE=$(grep -F "[GUI] Memory check: wins=0" "$SERIAL_LOG" | tail -n 1)
python3 - "$MEMLINE" <<'PYEOF'
import re, sys
line = sys.argv[1]
m = re.search(r"pmm=(\d+)/(\d+) heap_used=(\d+)/(\d+) heap_free=(\d+)/(\d+) open_files=(\d+)", line)
pmm_a, pmm_b, hu_a, hu_b, hf_a, hf_b, of = map(int, m.groups())
if (pmm_a != pmm_b) or (hu_a != hu_b) or (hf_a != hf_b) or (of != 0):
    sys.exit(f"ERROR: Leak detected! {line}")
print(f"PASS: Exact zero leaks after every app in RAM-only mode ({line})")
PYEOF
cleanup

FOREIGN_SHA_AFTER="$(sha256sum "$FOREIGN_DISK" | awk '{print $1}')"
if [[ "$FOREIGN_SHA_BEFORE" != "$FOREIGN_SHA_AFTER" ]]; then
    echo "ERROR: Foreign WINDOWS disk was MODIFIED! ($FOREIGN_SHA_BEFORE != $FOREIGN_SHA_AFTER)" >&2
    exit 1
fi
echo "PASS: Foreign WINDOWS disk SHA-256 unchanged (${FOREIGN_SHA_BEFORE:0:16}...)"

# Dual-disk test: WINDOWS on index 0 + BRUNOS64 on index 1
DISK_SIZE=64M WALL_SRC=/nonexistent_wall.png ./scripts/ensure_disk.sh "$BRUNOS_DISK"
rm -f "$SERIAL_LOG" "$MON_SOCK"
# shellcheck disable=SC2086
qemu-system-x86_64 $QEMU_ACCEL -m 512M -cdrom "$GUI_ISO" \
    -drive "file=${FOREIGN_DISK},format=raw,if=ide,index=0,media=disk" \
    -drive "file=${BRUNOS_DISK},format=raw,if=ide,index=1,media=disk" \
    -boot d -display none -serial "file:${SERIAL_LOG}" \
    -monitor "unix:${MON_SOCK},server,nowait" -no-reboot -no-shutdown &
QEMU_PID=$!
wait_for_log "[SAFE] Skipping ata0"
wait_for_log "Verified FAT32 volume label 'BRUNOS64' on ATA ata1"
wait_for_log "[BrunOS] Booting into GUI desktop"
cleanup
FOREIGN_SHA_DUAL="$(sha256sum "$FOREIGN_DISK" | awk '{print $1}')"
if [[ "$FOREIGN_SHA_BEFORE" != "$FOREIGN_SHA_DUAL" ]]; then
    echo "ERROR: Foreign WINDOWS disk modified during dual-disk boot!" >&2
    exit 1
fi
echo "PASS: Dual-disk mounted BRUNOS64 on drive 1 while keeping drive 0 (WINDOWS) untouched!"

# ---------------------------------------------------------------------------
# Test B: Safe Mode (nodisk noaudio)
# ---------------------------------------------------------------------------
echo "=== Test B: Safe Mode (nodisk noaudio) ==="
SAFE_ISO="${USB_TEST_DIR}/safe.iso"
make_variant_iso safe "mode=gui safe nodisk noaudio verbose" "1024x768x32" "$SAFE_ISO"
rm -f "$SERIAL_LOG" "$MON_SOCK"
# shellcheck disable=SC2086
qemu-system-x86_64 $QEMU_ACCEL -m 512M -cdrom "$SAFE_ISO" \
    -drive "file=${BRUNOS_DISK},format=raw,if=ide,index=0,media=disk" \
    -audiodev none,id=audio0 -device AC97,audiodev=audio0 \
    -boot d -display none -serial "file:${SERIAL_LOG}" \
    -monitor "unix:${MON_SOCK},server,nowait" -no-reboot -no-shutdown &
QEMU_PID=$!
wait_for_log "[SAFE] Safe mode active: disk, audio & USB takeover disabled"
wait_for_log "Disk probing disabled (nodisk/safe mode)"
wait_for_log "Audio probing skipped (safe/noaudio mode)"
wait_for_log "[BrunOS] Booting into GUI desktop"
cleanup
echo "PASS: Safe mode skipped both disk and audio probing!"

# ---------------------------------------------------------------------------
# Test C & E: >4 GB RAM (-m 6G) + Multi-core (-smp 4) + AC97 + mode=hwinfo
# ---------------------------------------------------------------------------
echo "=== Test C & E: -m 6G -smp 4 + AC97 + full-screen Hardware Info ==="
HW_ISO="${USB_TEST_DIR}/hwinfo.iso"
make_variant_iso hwinfo "mode=hwinfo verbose" "1024x768x32" "$HW_ISO"
rm -f "$SERIAL_LOG" "$MON_SOCK"
# shellcheck disable=SC2086
qemu-system-x86_64 $QEMU_ACCEL -m 6G -smp 4 -cdrom "$HW_ISO" \
    -audiodev none,id=audio0 -device AC97,audiodev=audio0 \
    -boot d -display none -serial "file:${SERIAL_LOG}" \
    -monitor "unix:${MON_SOCK},server,nowait" -no-reboot -no-shutdown &
QEMU_PID=$!
wait_for_log "[HWINFO] Screen ready:" 30
sleep 0.3
screendump_png "${USB_TEST_DIR}/usb_hwinfo_full.ppm" "${USB_TEST_DIR}/usb_hwinfo_full.png"
cp "${USB_TEST_DIR}/usb_hwinfo_full.png" "${ARTIFACT_DIR}/usb_hwinfo_full.png"
grep -qF "[OK] AC97 audio ready" "$SERIAL_LOG"
grep -qF ">4G=" "$SERIAL_LOG"
grep -F "[HWINFO] Screen ready:" "$SERIAL_LOG"
cleanup
echo "PASS: -m 6G -smp 4 + AC97 (<4G DMA) + mode=hwinfo succeeded!"

# Verify GUI mode also boots cleanly with -m 6G -smp 4 + AC97
rm -f "$SERIAL_LOG" "$MON_SOCK"
# shellcheck disable=SC2086
qemu-system-x86_64 $QEMU_ACCEL -m 6G -smp 4 -cdrom "$GUI_ISO" \
    -audiodev none,id=audio0 -device AC97,audiodev=audio0 \
    -boot d -display none -serial "file:${SERIAL_LOG}" \
    -monitor "unix:${MON_SOCK},server,nowait" -no-reboot -no-shutdown &
QEMU_PID=$!
wait_for_log "[BrunOS] Booting into GUI desktop" 30
grep -qF "[OK] AC97 audio ready" "$SERIAL_LOG"
cleanup
echo "PASS: GUI desktop booted cleanly with -m 6G -smp 4 + AC97!"

# ---------------------------------------------------------------------------
# Test D: Multiple Resolutions & Pitches (800x600, 1280x720, 1920x1080)
# ---------------------------------------------------------------------------
echo "=== Test D: Multiple resolutions (800x600, 1280x720, 1920x1080) ==="
for res in 800x600x32 1280x720x32 1920x1080x32; do
    R_ISO="${USB_TEST_DIR}/res_${res}.iso"
    make_variant_iso "res_${res}" "mode=gui" "$res" "$R_ISO"
    rm -f "$SERIAL_LOG" "$MON_SOCK"
    # shellcheck disable=SC2086
    qemu-system-x86_64 $QEMU_ACCEL -m 512M -vga std -cdrom "$R_ISO" \
        -boot d -display none -serial "file:${SERIAL_LOG}" \
        -monitor "unix:${MON_SOCK},server,nowait" -no-reboot -no-shutdown &
    QEMU_PID=$!
    wait_for_log "[BrunOS] Booting into GUI desktop"
    sleep 0.25
    dims="${res%x32}"
    grep -qF "Framebuffer  : ${dims}x32" "$SERIAL_LOG"
    if [[ "$dims" == "800x600" || "$dims" == "1920x1080" ]]; then
        screendump_png "${USB_TEST_DIR}/usb_res_${dims}.ppm" "${USB_TEST_DIR}/usb_res_${dims}.png"
        cp "${USB_TEST_DIR}/usb_res_${dims}.png" "${ARTIFACT_DIR}/usb_res_${dims}.png"
    fi
    cleanup
    echo "  PASS: Resolution ${res} booted and rendered cleanly"
done

# ---------------------------------------------------------------------------
# Test F: make usb image hygiene + raw HDD & USB storage boot
# ---------------------------------------------------------------------------
echo "=== Test F: make usb build, hygiene check, and raw HDD/USB boot ==="
make usb
BAD_USB=$(mdir -/ -i "${USB_IMG}@@1048576" ::/ 2>/dev/null | grep -iE 'wall\.png|\.mp3|\.wav|\.ogg|\.flac' || true)
if [[ -n "$BAD_USB" ]]; then
    echo "ERROR: Forbidden media found in ${USB_IMG}: ${BAD_USB}" >&2
    exit 1
fi
echo "PASS: ${USB_IMG} contains no wall.png or music files"

# Boot as raw IDE hard drive (-boot c, NO CD-ROM)
rm -f "$SERIAL_LOG" "$MON_SOCK"
# shellcheck disable=SC2086
qemu-system-x86_64 $QEMU_ACCEL -m 512M \
    -drive "file=${USB_IMG},format=raw,if=ide,index=0,media=disk" \
    -boot c -display none -serial "file:${SERIAL_LOG}" \
    -monitor "unix:${MON_SOCK},server,nowait" -no-reboot -no-shutdown &
QEMU_PID=$!
wait_for_log "[BrunOS] Booting into GUI desktop" 30
cleanup
echo "PASS: ${USB_IMG} booted cleanly as raw Legacy BIOS HDD!"

# Boot as USB mass storage device via qemu-xhci + usb-storage
rm -f "$SERIAL_LOG" "$MON_SOCK"
# shellcheck disable=SC2086
qemu-system-x86_64 $QEMU_ACCEL -m 512M \
    -device qemu-xhci,id=xhci \
    -drive "id=usbdisk,file=${USB_IMG},format=raw,if=none" \
    -device usb-storage,drive=usbdisk,bootindex=1 \
    -display none -serial "file:${SERIAL_LOG}" \
    -monitor "unix:${MON_SOCK},server,nowait" -no-reboot -no-shutdown &
QEMU_PID=$!
wait_for_log "[BrunOS] Booting into GUI desktop" 30
cleanup
echo "PASS: ${USB_IMG} booted cleanly as QEMU USB mass storage!"

echo "PASS: Task 2 USB & real-PC compatibility test suite succeeded!"
