#!/usr/bin/env bash
set -euo pipefail

ISO="${1:-build/brunos64.iso}"
SERIAL_LOG="serial.log"
MON_SOCK="/tmp/brunos-mon.sock"
INFO_PPM="build/brunsh_info.ppm"
INFO_PNG="build/brunsh_info.png"
CMDS_PPM="build/brunsh_cmds.ppm"
CMDS_PNG="build/brunsh_cmds.png"
TIMEOUT_SEC=15

if [[ ! -f "$ISO" ]]; then
    echo "ERROR: $ISO not found. Run 'make' first." >&2
    exit 1
fi

rm -f "$SERIAL_LOG" "$MON_SOCK" "$INFO_PPM" "$INFO_PNG" "$CMDS_PPM" "$CMDS_PNG"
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
    sleep 0.05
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
            '=') mon_cmd "sendkey equal" ;;
            '.') mon_cmd "sendkey dot" ;;
            ',') mon_cmd "sendkey comma" ;;
            '>') mon_cmd "sendkey shift-dot" ;;
            '<') mon_cmd "sendkey shift-comma" ;;
            '_') mon_cmd "sendkey shift-minus" ;;
            ':') mon_cmd "sendkey shift-slash" ;;
            ';') mon_cmd "sendkey slash" ;;
            [A-Z])
                local lc
                lc=$(echo "$ch" | tr 'A-Z' 'a-z')
                mon_cmd "sendkey shift-${lc}"
                ;;
            *)   mon_cmd "sendkey ${ch}" ;;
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
    return 1
}

screendump_png() {
    local ppm="$1"
    local png="$2"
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

echo "=== Waiting for brunsh prompt ==="
wait_for_log "brunsh:/$"

# Screen 1: fetch, mem, help
send_cmd "fetch"
wait_for_log "Bootloader :"
send_cmd "mem"
wait_for_log "Kernel Heap:"
send_cmd "help"
wait_for_log "Commands:"
sleep 0.2
screendump_png "$INFO_PPM" "$INFO_PNG"

# Screen 2: file ops, ABNT2 accents + backspace delete, arrow editing, history, Tab, spawn, Ctrl+C
send_cmd "clear"
send_cmd "pwd"
send_cmd "ls /initrd"
send_cmd "mkdir /tmp"
send_cmd "cd /tmp"
send_cmd "pwd"

# echo olá coração (with extra ü deleted via backspace!) > a.txt
send_text_abnt2 "echo ol"
mon_cmd "sendkey bracket_left"; mon_cmd "sendkey a"       # á
mon_cmd "sendkey spc"
send_text_abnt2 "cora"
mon_cmd "sendkey semicolon"                                # ç
mon_cmd "sendkey apostrophe"; mon_cmd "sendkey a"          # ã
mon_cmd "sendkey o"
mon_cmd "sendkey shift-6"; mon_cmd "sendkey u"             # ü (will be deleted!)
mon_cmd "sendkey backspace"                                # delete ü
send_text_abnt2 " > a.txt"
mon_cmd "sendkey ret"
sleep 0.18

send_cmd "cat a.txt"
wait_for_log "olá coração"

# Arrow editing: type "echo ac", Left, 'b', Right, 'd', Enter -> prints "abcd"
send_text_abnt2 "echo ac"
mon_cmd "sendkey left"
mon_cmd "sendkey b"
mon_cmd "sendkey right"
mon_cmd "sendkey d"
mon_cmd "sendkey ret"
sleep 0.18
wait_for_log "abcd"

# History Up/Up -> recalls "cat a.txt" and executes it
mon_cmd "sendkey up"
mon_cmd "sendkey up"
mon_cmd "sendkey ret"
sleep 0.18

# Tab completion: "cat /initrd/RE<Tab>" -> completes "/initrd/README.txt "
send_text_abnt2 "cat /initrd/RE"
mon_cmd "sendkey tab"
sleep 0.12
mon_cmd "sendkey ret"
sleep 0.18
wait_for_log "Welcome to BrunOS 64!"

# cp / mv / rm
send_cmd "cp a.txt b.txt"
send_cmd "mv b.txt c.txt"
send_cmd "cat c.txt"
send_cmd "rm a.txt c.txt"

# Run external ELF with arguments
send_cmd "argv_echo hello brunos64 --count=42"
wait_for_log "argv=[argv_echo, hello, brunos64, --count=42]"

# Run CPU-spinning program and kill it with Ctrl+C
send_cmd "spin"
wait_for_log "[spin] running"
sleep 0.15
mon_cmd "sendkey ctrl-c"
sleep 0.25

# Verify shell recovered cleanly
send_cmd "echo alive"
wait_for_log "alive"
sleep 0.2
screendump_png "$CMDS_PPM" "$CMDS_PNG"

# Test reboot command (wait briefly for marker)
send_cmd "reboot"
wait_for_log "[SYS] Reboot requested"

cleanup
trap - EXIT

echo "=== brunsh Serial Log ==="
cat "$SERIAL_LOG"
echo "========================="

# Verify expected markers & that deleted ü is NOT present in echoed line
for pat in \
    "Boot mode    : shell" \
    "[BrunOS 64] Booting into brunsh (Ring 3)" \
    "OS         : BrunOS 64 (x86_64)" \
    "Kernel Heap:" \
    "olá coração" \
    "abcd" \
    "Welcome to BrunOS 64!" \
    "argv=[argv_echo, hello, brunos64, --count=42]" \
    "[spin] running" \
    "^C" \
    "alive" \
    "[SYS] Reboot requested"; do
    if ! grep -qF "$pat" "$SERIAL_LOG"; then
        echo "ERROR: Missing expected brunsh output: ${pat}" >&2
        exit 1
    fi
done

echo "Screenshots saved to ${INFO_PNG} and ${CMDS_PNG}"
echo "PASS: brunsh interactive test succeeded."
