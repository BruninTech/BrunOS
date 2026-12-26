#!/usr/bin/env bash
set -euo pipefail

SHELL_ISO="${1:-build/brunos64-shell.iso}"
DISK_IMG="build/test-disk.img"
SERIAL_LOG="serial.log"
MON_SOCK="/tmp/brunos-mon.sock"
TIMEOUT_SEC=20

if [[ ! -f "$SHELL_ISO" ]]; then
    echo "ERROR: $SHELL_ISO not found. Run 'make test' or build ISOs first." >&2
    exit 1
fi

rm -f "$DISK_IMG" "$SERIAL_LOG" "$MON_SOCK"
mkdir -p build

# Create a fresh 64 MiB FAT32 disk image (valid FAT32 requires >= 65525 clusters)
DISK_SIZE=64M WALL_SRC=/nonexistent_wall.png ./scripts/ensure_disk.sh "$DISK_IMG"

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
    fi
    QEMU_PID=""
    rm -f "$MON_SOCK"
}
trap cleanup EXIT

start_qemu() {
    rm -f "$SERIAL_LOG" "$MON_SOCK"
    # shellcheck disable=SC2086
    qemu-system-x86_64 \
        $QEMU_ACCEL \
        -m 512M \
        -cdrom "$SHELL_ISO" \
        -drive "file=${DISK_IMG},format=raw,if=ide,index=0,media=disk" \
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
    sleep 0.03
}

send_text_abnt2() {
    local s="$1"
    local i ch
    for (( i=0; i<${#s}; i++ )); do
        ch="${s:$i:1}"
        case "$ch" in
            ' ') mon_cmd "sendkey spc" ;;
            '/') mon_cmd "sendkey 0x73" ;;
            '-') mon_cmd "sendkey minus" ;;
            '_') mon_cmd "sendkey shift-minus" ;;
            '=') mon_cmd "sendkey equal" ;;
            '.') mon_cmd "sendkey dot" ;;
            ',') mon_cmd "sendkey comma" ;;
            '>') mon_cmd "sendkey shift-dot" ;;
            '"') mon_cmd "sendkey shift-grave_accent" ;;
            [A-Z])
                local lc
                lc=$(echo "$ch" | tr 'A-Z' 'a-z')
                mon_cmd "sendkey shift-${lc}"
                ;;
            *) mon_cmd "sendkey ${ch}" ;;
        esac
    done
}

send_cmd() {
    send_text_abnt2 "$1"
    mon_cmd "sendkey ret"
    sleep 0.18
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

echo "=== Boot 1: Write files, LFN dirs/files, multi-cluster copy, rename, delete ==="
start_qemu
wait_for_log "[OK] Disk mounted at /disk (FAT32 LFN"
wait_for_log "brunsh"
sleep 0.25

send_cmd "echo persistent-ok > /disk/hello.txt"
send_cmd "mkdir /disk/MyLongDir"
send_cmd "echo long-filename-ok > /disk/MyLongDir/VeryLongFilenameTest.txt"
# Test multi-cluster file by copying /initrd/README.txt (small) and appending, plus fs_test? No, copy /initrd/bin/about.elf (>100KB!)
send_cmd "cp /initrd/bin/about.elf /disk/MyLongDir/bigcopy.bin"
send_cmd "echo rename-me > /disk/old.txt"
send_cmd "mv /disk/old.txt /disk/renamed_long_name.txt"
send_cmd "echo delete-me > /disk/tmpdel.txt"
send_cmd "rm /disk/tmpdel.txt"
send_cmd "ls /disk"
send_cmd "ls /disk/MyLongDir"
send_cmd "reboot"
wait_for_log "[SYS] Reboot requested"
cleanup

echo "=== Host fsck.fat check after Boot 1 ==="
fsck.fat -n -v "$DISK_IMG"

echo "=== Boot 2: Verify persistence across reboot ==="
start_qemu
wait_for_log "[OK] Disk mounted at /disk (FAT32 LFN"
wait_for_log "brunsh"
sleep 0.25

send_cmd "cat /disk/hello.txt"
send_cmd "cat /disk/MyLongDir/VeryLongFilenameTest.txt"
send_cmd "cat /disk/renamed_long_name.txt"
send_cmd "ls /disk"
send_cmd "ls /disk/MyLongDir"
send_cmd "reboot"
wait_for_log "[SYS] Reboot requested"
cat "$SERIAL_LOG" > build/test_disk_boot2.log
cleanup

echo "=== Verify Boot 2 contents ==="
for pat in \
    "[OK] Disk mounted at /disk (FAT32 LFN" \
    "persistent-ok" \
    "long-filename-ok" \
    "rename-me" \
    "MyLongDir/" \
    "VeryLongFilenameTest.txt" \
    "bigcopy.bin" \
    "renamed_long_name.txt"; do
    if ! grep -qF "$pat" build/test_disk_boot2.log; then
        echo "ERROR: Missing expected persistence marker after reboot: ${pat}" >&2
        cat build/test_disk_boot2.log >&2
        exit 1
    fi
done

echo "=== Verify bigcopy.bin byte-for-byte against build/user/apps/about.elf ==="
mcopy -i "$DISK_IMG" "::/MyLongDir/bigcopy.bin" build/test_bigcopy.bin
cmp build/user/apps/about.elf build/test_bigcopy.bin
rm -f build/test_bigcopy.bin

echo "=== Final host fsck.fat check ==="
fsck.fat -n "$DISK_IMG"

trap - EXIT
echo "PASS: Part 1 ATA + FAT32 LFN persistence & fsck.fat passed."
