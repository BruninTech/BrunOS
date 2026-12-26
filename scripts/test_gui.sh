#!/usr/bin/env bash
set -euo pipefail

ISO="${1:-build/brunos64.iso}"
SERIAL_LOG="serial.log"
MON_SOCK="/tmp/brunos-mon.sock"
TIMEOUT_SEC=15

if [[ ! -f "$ISO" ]]; then
    echo "ERROR: $ISO not found. Run 'make' first." >&2
    exit 1
fi

rm -f "$SERIAL_LOG" "$MON_SOCK" \
      build/m11_desktop.ppm build/m11_desktop.png \
      build/m11_about.ppm build/m11_about.png \
      build/m11_terminal.ppm build/m11_terminal.png \
      build/m11_editor.ppm build/m11_editor.png \
      build/m11_filemgr.ppm build/m11_filemgr.png \
      build/m11_editor_reopened.ppm build/m11_editor_reopened.png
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

CUR_X=512
CUR_Y=384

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
    sleep 0.06
}

click_at() {
    move_to "$1" "$2"
    mon_cmd "mouse_button 1"
    sleep 0.06
    mon_cmd "mouse_button 0"
    sleep 0.10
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
            '!') mon_cmd "sendkey shift-1" ;;
            '>') mon_cmd "sendkey shift-dot" ;;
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
    sleep 0.16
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
    local ppm="$1" png="$2"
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

echo "=== Waiting for M11 GUI desktop ($QEMU_ACCEL) ==="
wait_for_log "[GUI] Full-screen redraw"
wait_for_log "[BrunOS 64] Booting into GUI desktop"
sleep 0.25

# 1. Start Menu screenshot over clean desktop icons
click_at 40 748
sleep 0.15
screendump_png build/m11_desktop.ppm build/m11_desktop.png

# 2. Launch About from Start Menu (item 3: y=598, shifted up by 7th menu item), capture, close via OK
click_at 80 598
wait_for_log "'About BrunOS 64'"
sleep 0.25
screendump_png build/m11_about.ppm build/m11_about.png
click_at 650 450
wait_for_log "[GUI] Window destroyed id=1"

# 3. Launch Terminal from desktop icon (56, 60) click twice
click_at 56 60
click_at 56 60
wait_for_log "'Terminal (brunsh)'"
sleep 0.35
send_cmd "fetch"
send_cmd "mkdir /tmp"
send_cmd "spin"
sleep 0.2
mon_cmd "sendkey ctrl-c"
sleep 0.2
send_cmd "echo alive"
send_cmd "ls /initrd"
send_cmd "mem"
# Scroll up slightly to prove scrollback works
mon_cmd "sendkey pgup"
sleep 0.25
screendump_png build/m11_terminal.ppm build/m11_terminal.png
# Close Terminal via X (kills brunsh cleanly)
click_at 752 62
wait_for_log "[GUI] Window destroyed id=2"

# 4. Launch Text Editor from desktop icon (56, 232)
click_at 56 232
click_at 56 232
wait_for_log "'Text Editor'"
sleep 0.25
# Type "Café é bom!\nLinha 2" using ABNT2 dead keys
send_text_abnt2 "Caf"
mon_cmd "sendkey bracket_left"; mon_cmd "sendkey e"   # é
mon_cmd "sendkey spc"
mon_cmd "sendkey bracket_left"; mon_cmd "sendkey e"   # é
send_text_abnt2 " bom!"
mon_cmd "sendkey ret"
send_text_abnt2 "Linha 2"
sleep 0.15
# Click X to trigger unsaved-changes warning banner
click_at 788 94
sleep 0.2
screendump_png build/m11_editor.ppm build/m11_editor.png
# Click Cancel (670, 488), then Save (390, 127), enter /tmp/nota.txt
click_at 670 488
sleep 0.1
click_at 390 127
sleep 0.1
send_cmd "/tmp/nota.txt"
sleep 0.2
# Now saved -> X closes cleanly
click_at 788 94
wait_for_log "[GUI] Window destroyed id=3"

# 5. Launch File Manager from desktop icon (56, 146)
click_at 56 146
click_at 56 146
wait_for_log "'File Manager'"
sleep 0.25
# Sorted root entries: initrd (row 0), tmp (row 1). Open /tmp
click_at 280 232
click_at 280 232
sleep 0.15
# Create dir "sub"
click_at 293 147
send_cmd "sub"
sleep 0.15
# Create file "a.txt"
click_at 377 147
send_cmd "a.txt"
sleep 0.15
# Sorted /tmp entries: sub (row 0), a.txt (row 1), nota.txt (row 2)
# Rename a.txt -> b.txt
click_at 280 232
click_at 457 147
for _ in 1 2 3 4 5; do mon_cmd "sendkey backspace"; done
send_cmd "b.txt"
sleep 0.2
screendump_png build/m11_filemgr.ppm build/m11_filemgr.png
# Delete b.txt (row 1) and sub (row 0)
click_at 280 232
click_at 529 147
sleep 0.15
click_at 280 210
click_at 529 147
sleep 0.15
# Open nota.txt (now row 0!) in Text Editor
click_at 280 210
click_at 280 210
wait_for_log "id=5 'Text Editor'"
sleep 0.25
screendump_png build/m11_editor_reopened.ppm build/m11_editor_reopened.png
# Close Text Editor (788, 94)
click_at 788 94
wait_for_log "[GUI] Window destroyed id=5"
# Delete nota.txt (row 0) and go Up to delete /tmp (row 1) so RAMFS returns empty
click_at 280 210
click_at 529 147
sleep 0.15
click_at 229 147
sleep 0.15
click_at 280 232
click_at 529 147
sleep 0.15
# Close File Manager (708, 114)
click_at 708 114
sleep 0.2

# 6. Crash & Hung cleanup tests (F9 & F10)
mon_cmd "sendkey f9"
wait_for_log "[USER CRASH] Process 'gui_crash.elf'"
wait_for_log "cleanup pid="

mon_cmd "sendkey f10"
wait_for_log "'Hung App'"
sleep 0.15
click_at 748 274
sleep 0.12
click_at 748 274
wait_for_log "[GUI] Force-closing unresponsive window"

# Wait for exact zero-leak check
wait_for_log "[GUI] Memory check: wins=0"
sleep 0.15

# Reboot via Start Menu (item 5: y=706)
click_at 40 748
sleep 0.12
click_at 80 706
wait_for_log "[SYS] Reboot requested"

cleanup
trap - EXIT

echo "=== M11 GUI Serial Log ==="
cat "$SERIAL_LOG"
echo "=========================="

for pat in \
    "Boot mode    : gui" \
    "PAT=WC" \
    "[OK] GUI compositor ready" \
    "[GUI] Full-screen redraw" \
    "'About BrunOS 64'" \
    "'Terminal (brunsh)'" \
    "'Text Editor'" \
    "'File Manager'" \
    "[USER CRASH] Process 'gui_crash.elf'" \
    "[GUI] Force-closing unresponsive window" \
    "[GUI] Memory check: wins=0" \
    "[SYS] Reboot requested"; do
    if ! grep -qF "$pat" "$SERIAL_LOG"; then
        echo "ERROR: Missing expected GUI marker in ${SERIAL_LOG}: ${pat}" >&2
        exit 1
    fi
done

# Ensure responsive Text Editor closed cleanly (NOT force-closed)
if grep -qF "Force-closing unresponsive window id=3" "$SERIAL_LOG"; then
    echo "ERROR: Text Editor (id=3) was unexpectedly force-closed!" >&2
    exit 1
fi

# Assert exact zero leaks in [GUI] Memory check line
MEMLINE=$(grep -F "[GUI] Memory check: wins=0" "$SERIAL_LOG" | tail -n 1)
python3 - "$MEMLINE" <<'PYEOF'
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

echo "PASS: M11 GUI interactive test succeeded ($QEMU_ACCEL)."
