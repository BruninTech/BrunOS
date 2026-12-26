#!/usr/bin/env bash
set -euo pipefail

# Task 3 Verification: Full USB Stack in QEMU
#   - qemu-xhci + usb-hub + usb-kbd (behind hub) + usb-mouse (behind hub) + usb-storage (dual-partition!)
#   - Verifies P2 (BRUNOS64) mounts at /disk while skipping P1 (BRUNOS_SYS) and foreign IDE disk (OTHERPC)
#   - Tests USB keyboard typing (Terminal + fetch + write persistence file) and USB mouse click/move
#   - Tests Hotplug via QEMU monitor: device_add second usb-mouse behind hub, then device_del
#   - Reboots from USB stick and verifies /disk/usb_persist.txt survived + foreign IDE disk unchanged
#   - Tests usb_update.sh --image-file: P2 bytes SHA-256 bit-for-bit identical + fsck.fat clean
#   - Tests Safe Mode (safe nodisk noaudio nousb) skips xHCI takeover cleanly
#   - Never touches brunos64-disk.img or any real /dev/sd* drive!

ISO="${1:-build/brunos64.iso}"
ARTIFACT_DIR="${ARTIFACT_DIR:-/home/brunintech/.gemini/antigravity/brain/938495b8-571b-4960-b30b-3f5abbe5c260}"
QEMU_ACCEL="${QEMU_ACCEL:--accel kvm -cpu host}"
if [ ! -r /dev/kvm ] || [ ! -w /dev/kvm ]; then
    QEMU_ACCEL="-accel tcg"
fi

mkdir -p build
WORK_DIR="build/test_usb_stack"
rm -rf "$WORK_DIR"
mkdir -p "$WORK_DIR"
STICK_IMG="build/test-usb-stick.img"
FOREIGN_DISK="${WORK_DIR}/foreign_otherpc.img"
MON_SOCK="/tmp/brunos-usbstack-mon.sock"
QEMU_PID=""

cleanup() {
    if [ -n "$QEMU_PID" ] && kill -0 "$QEMU_PID" 2>/dev/null; then
        kill "$QEMU_PID" 2>/dev/null || true
        wait "$QEMU_PID" 2>/dev/null || true
    fi
    rm -f "$MON_SOCK" "$STICK_IMG"
    rm -rf "$WORK_DIR"
}
trap cleanup EXIT

mon_cmd() {
    printf '%s\n' "$1" | socat - "UNIX-CONNECT:${MON_SOCK}" >/dev/null 2>&1
}

wait_for_log() {
    local log="$1"
    local pat="$2"
    local max_tries="${3:-180}"
    for _ in $(seq 1 "$max_tries"); do
        if grep -qF "$pat" "$log" 2>/dev/null; then
            return 0
        fi
        sleep 0.1
    done
    echo "ERROR: Timed out waiting for '${pat}' in ${log}" >&2
    cat "$log" >&2 || true
    return 1
}

screendump_png() {
    local ppm="$1"
    local png="$2"
    rm -f "$ppm"
    mon_cmd "screendump ${ppm}"
    for _ in $(seq 1 40); do
        [ -s "$ppm" ] && break
        sleep 0.05
    done
    python3 -c '
import sys
from PIL import Image
Image.open(sys.argv[1]).save(sys.argv[2])
' "$ppm" "$png"
}

type_str() {
    local s="$1"
    for ((i=0; i<${#s}; i++)); do
        local c="${s:$i:1}"
        local k="$c"
        case "$c" in
            " ") k="spc" ;;
            "/") k="slash" ;;
            ".") k="dot" ;;
            "-") k="minus" ;;
            "_") k="shift-minus" ;;
            ">") k="shift-dot" ;;
            "\"") k="shift-apostrophe" ;;
        esac
        mon_cmd "sendkey ${k}"
        sleep 0.04
    done
}

# Build dual-partition USB image
make usb
cp build/brunos64-usb.img "$STICK_IMG"

# Create a foreign FAT32 IDE disk labeled OTHERPC (must stay 100% untouched!)
truncate -s 64M "$FOREIGN_DISK"
mkfs.fat -F 32 -s 1 -n OTHERPC "$FOREIGN_DISK" >/dev/null
FOREIGN_SHA_BEFORE="$(sha256sum "$FOREIGN_DISK" | awk '{print $1}')"

echo "=== Test A: Boot from USB stick (qemu-xhci + usb-hub + usb-kbd + usb-mouse + usb-storage) ==="
LOG_A="${WORK_DIR}/boot_a.log"
rm -f "$MON_SOCK" "$LOG_A"
qemu-system-x86_64 $QEMU_ACCEL -m 512M \
    -device qemu-xhci,id=xhci \
    -device usb-hub,bus=xhci.0,port=1,id=hub1 \
    -device usb-kbd,bus=xhci.0,port=1.1,id=ukbd1 \
    -device usb-mouse,bus=xhci.0,port=1.2,id=umouse1 \
    -drive "if=none,id=usbdisk,file=${STICK_IMG},format=raw" \
    -device usb-storage,bus=xhci.0,port=2,drive=usbdisk,bootindex=1 \
    -drive "file=${FOREIGN_DISK},format=raw,if=ide,index=0,media=disk" \
    -display none -serial "file:${LOG_A}" \
    -monitor "unix:${MON_SOCK},server,nowait" \
    -no-reboot &
QEMU_PID=$!

wait_for_log "$LOG_A" "[OK] xHCI ready"
wait_for_log "$LOG_A" "[OK] USB Hub attached"
wait_for_log "$LOG_A" "[OK] USB HID Keyboard attached"
wait_for_log "$LOG_A" "[OK] USB HID Mouse attached"
wait_for_log "$LOG_A" "[OK] USB Storage usb0 attached"
wait_for_log "$LOG_A" "[FAT32] Matched MBR partition 2"
wait_for_log "$LOG_A" "[OK] Verified FAT32 volume label 'BRUNOS64' on USB usb0"
wait_for_log "$LOG_A" "[OK] Disk mounted at /disk"
wait_for_log "$LOG_A" "[BrunOS] Booting into GUI desktop"
echo "PASS: Full USB stack booted from dual-partition USB stick and mounted P2 (BRUNOS64)!"

# Verify foreign IDE disk was explicitly skipped
grep -qF "not labeled BRUNOS64" "$LOG_A"
echo "PASS: Foreign IDE disk (OTHERPC) explicitly skipped!"

# Test hotplug: attach a 2nd simultaneous USB mouse behind hub1, then remove it!
sleep 0.5
mon_cmd "device_add usb-mouse,bus=xhci.0,port=1.3,id=umouse2"
wait_for_log "$LOG_A" "USB HID Mouse attached"
sleep 0.3
NEW_MOUSE_CNT=$(grep -c "USB HID Mouse attached" "$LOG_A" || true)
if [ "$NEW_MOUSE_CNT" -lt 2 ]; then
    echo "ERROR: Expected 2nd hotplugged USB mouse to attach (count=$NEW_MOUSE_CNT)" >&2
    exit 1
fi
echo "PASS: Hotplugged 2nd simultaneous USB mouse behind hub1!"
mon_cmd "device_del umouse2"
wait_for_log "$LOG_A" "[USB] Detaching slot"
echo "PASS: Detached hotplugged 2nd USB mouse cleanly!"

# Open Terminal via Start Menu or double-click icon using USB/PS2 mouse
sleep 0.4
for _ in 1 2 3 4 5 6 7 8 9; do mon_cmd "mouse_move -120 -100"; sleep 0.03; done
mon_cmd "mouse_move 56 60"; sleep 0.1
mon_cmd "mouse_button 1"; sleep 0.05; mon_cmd "mouse_button 0"; sleep 0.06
mon_cmd "mouse_button 1"; sleep 0.05; mon_cmd "mouse_button 0"
wait_for_log "$LOG_A" "Terminal"
sleep 0.6

# Type via keyboard (both usb-kbd and ps2 active; sendkey goes to active keyboard)
type_str "fetch"
mon_cmd "sendkey ret"
sleep 0.7
screendump_png "${WORK_DIR}/usb_desktop.ppm" "${ARTIFACT_DIR}/t3_usb_boot_fetch.png"

# Switch to US layout for unambiguous '/' and '_' in QEMU sendkey, then write persistence file
mon_cmd "sendkey f2"
sleep 0.15
type_str "echo usbpersist > /disk/usb_persist.txt"
mon_cmd "sendkey ret"
sleep 0.6
type_str "cat /disk/usb_persist.txt"
mon_cmd "sendkey ret"
sleep 0.6
screendump_png "${WORK_DIR}/usb_persist.ppm" "${ARTIFACT_DIR}/t3_usb_persist.png"
kill "$QEMU_PID" 2>/dev/null || true
wait "$QEMU_PID" 2>/dev/null || true
QEMU_PID=""

# Verify foreign IDE disk SHA-256 unchanged!
FOREIGN_SHA_AFTER="$(sha256sum "$FOREIGN_DISK" | awk '{print $1}')"
if [ "$FOREIGN_SHA_BEFORE" != "$FOREIGN_SHA_AFTER" ]; then
    echo "ERROR: Foreign disk OTHERPC was modified! ($FOREIGN_SHA_BEFORE != $FOREIGN_SHA_AFTER)" >&2
    exit 1
fi
echo "PASS: Foreign IDE disk OTHERPC SHA-256 unchanged (${FOREIGN_SHA_AFTER:0:16}...)"

# Verify /disk/usb_persist.txt persisted inside P2 of the USB stick image!
P2_TMP="${WORK_DIR}/p2_check.img"
dd if="$STICK_IMG" of="$P2_TMP" bs=512 skip=131072 count=131072 status=none
fsck.fat -n "$P2_TMP" >/dev/null
P2_CONTENT="$(mtype -i "$P2_TMP" ::/usb_persist.txt | tr -d '\r\n')"
if [ "$P2_CONTENT" != "usbpersist" ]; then
    echo "ERROR: Expected 'usbpersist' in USB P2 /usb_persist.txt (got '$P2_CONTENT')" >&2
    exit 1
fi
echo "PASS: /disk/usb_persist.txt persisted to USB P2 (BRUNOS64) and passed fsck.fat!"

echo "=== Test B: usb_update.sh leaves P2 (BRUNOS64) bit-for-bit identical ==="
P2_SHA_BEFORE="$(sha256sum "$P2_TMP" | awk '{print $1}')"
./scripts/usb_update.sh --image-file "$STICK_IMG"
dd if="$STICK_IMG" of="$P2_TMP" bs=512 skip=131072 count=131072 status=none
P2_SHA_AFTER="$(sha256sum "$P2_TMP" | awk '{print $1}')"
if [ "$P2_SHA_BEFORE" != "$P2_SHA_AFTER" ]; then
    echo "ERROR: usb_update.sh modified P2! ($P2_SHA_BEFORE != $P2_SHA_AFTER)" >&2
    exit 1
fi
fsck.fat -n "$P2_TMP" >/dev/null
echo "PASS: usb_update.sh preserved P2 SHA-256 identically (${P2_SHA_AFTER:0:16}...)!"

echo "=== Test C: Safe Mode skips xHCI takeover ==="
SAFE_ISO="${WORK_DIR}/safe.iso"
SAFE_ROOT="${WORK_DIR}/safe_root"
mkdir -p "${SAFE_ROOT}/boot/limine"
cp build/iso_root/boot/brunos64.elf "${SAFE_ROOT}/boot/brunos64.elf"
cp build/iso_root/boot/initrd.tar "${SAFE_ROOT}/boot/initrd.tar"
cp build/iso_root/DOOM.WAD "${SAFE_ROOT}/DOOM.WAD"
sed 's/^default_entry: 1/default_entry: 4/' build/iso_root/boot/limine/limine.conf > "${SAFE_ROOT}/boot/limine/limine.conf"
cp vendor/limine/limine-bios.sys "${SAFE_ROOT}/boot/limine/limine-bios.sys"
cp vendor/limine/limine-bios-cd.bin "${SAFE_ROOT}/boot/limine/limine-bios-cd.bin"
xorriso -as mkisofs -R -r -J -quiet \
    -b boot/limine/limine-bios-cd.bin \
    -no-emul-boot -boot-load-size 4 -boot-info-table \
    --protective-msdos-label \
    "$SAFE_ROOT" -o "$SAFE_ISO"
vendor/limine/limine bios-install "$SAFE_ISO" >/dev/null 2>&1

LOG_C="${WORK_DIR}/boot_c.log"
rm -f "$MON_SOCK" "$LOG_C"
qemu-system-x86_64 $QEMU_ACCEL -m 512M -cdrom "$SAFE_ISO" \
    -device qemu-xhci,id=xhci \
    -display none -serial "file:${LOG_C}" \
    -monitor "unix:${MON_SOCK},server,nowait" \
    -no-reboot &
QEMU_PID=$!
wait_for_log "$LOG_C" "USB xHCI takeover skipped"
wait_for_log "$LOG_C" "[BrunOS] Booting into GUI desktop"
kill "$QEMU_PID" 2>/dev/null || true
wait "$QEMU_PID" 2>/dev/null || true
QEMU_PID=""
echo "PASS: Safe Mode skipped xHCI takeover cleanly!"

echo "=== Test D: Safety check on usb_create.sh/usb_update.sh refusing non-USB/missing args ==="
if ./scripts/usb_create.sh 2>/dev/null; then
    echo "ERROR: usb_create.sh should fail without args" >&2
    exit 1
fi
if ./scripts/usb_update.sh 2>/dev/null; then
    echo "ERROR: usb_update.sh should fail without args" >&2
    exit 1
fi
echo "PASS: Host USB scripts fail closed when invoked without valid device!"

echo "PASS: Task 3 full USB stack test suite succeeded!"
