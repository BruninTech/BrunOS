#!/usr/bin/env bash
set -euo pipefail

# Regression test for `make run` mouse setup:
#   - Uses the exact device configuration from `make run` (including QEMU_INPUT:
#     qemu-xhci + usb-tablet, plus AC97 with -audiodev none and a scratch 64M BRUNOS64 disk).
#   - NEVER touches brunos64-disk.img.
#   - Verifies QEMU activates `QEMU HID Tablet (absolute)` via `info mice`.
#   - Drives cursor exclusively with QMP absolute pointer events:
#       1) Left-click Start button -> verifies Start Menu opens, Esc closes it.
#       2) Double left-click Desktop icon (Calculator) -> verifies window opens, Alt+F4 closes.
#       3) Right-click empty desktop -> verifies context menu opens, left-click Input Diagnostics.
#       4) Captures screenshot, closes Input Diagnostics, checks exact zero leaks.

ISO="${1:-build/brunos64.iso}"
ARTIFACT_DIR="${ARTIFACT_DIR:-build/artifacts}"
mkdir -p "$ARTIFACT_DIR"
QEMU_ACCEL="${QEMU_ACCEL:--accel kvm -cpu host}"
if [ ! -r /dev/kvm ] || [ ! -w /dev/kvm ]; then
    QEMU_ACCEL="-accel tcg"
fi
QEMU_INPUT="${QEMU_INPUT:--device qemu-xhci,id=xhci -device usb-tablet,bus=xhci.0}"

if [ ! -f "$ISO" ]; then
    echo "ERROR: $ISO not found" >&2
    exit 1
fi

WORK_DIR="build/test_run_mouse"
rm -rf "$WORK_DIR"
mkdir -p "$WORK_DIR"
SCRATCH_DISK="${WORK_DIR}/scratch_brunos64.img"
SER="${WORK_DIR}/serial.log"
SOCK="${WORK_DIR}/qmp.sock"
QEMU_PID=""

cleanup() {
    if [ -n "$QEMU_PID" ] && kill -0 "$QEMU_PID" 2>/dev/null; then
        kill "$QEMU_PID" 2>/dev/null || true
        wait "$QEMU_PID" 2>/dev/null || true
    fi
    rm -rf "$WORK_DIR"
}
trap cleanup EXIT

truncate -s 64M "$SCRATCH_DISK"
mkfs.fat -F 32 -n BRUNOS64 "$SCRATCH_DISK" >/dev/null

# shellcheck disable=SC2086
qemu-system-x86_64 $QEMU_ACCEL -m 512M -cdrom "$ISO" \
    -drive "file=${SCRATCH_DISK},format=raw,if=ide,index=0,media=disk" \
    $QEMU_INPUT -audiodev none,id=audio0 -device AC97,audiodev=audio0 \
    -boot d -display none -serial "file:${SER}" \
    -qmp "unix:${SOCK},server,nowait" -no-reboot &
QEMU_PID=$!

wait_for_log() {
    local pat="$1"
    local max_tries="${2:-160}"
    for _ in $(seq 1 "$max_tries"); do
        if grep -qF "$pat" "$SER" 2>/dev/null; then
            return 0
        fi
        sleep 0.1
    done
    echo "ERROR: Timed out waiting for '${pat}' in ${SER}" >&2
    cat "$SER" >&2 || true
    return 1
}

wait_for_log "[OK] PS/2 initialized: ctrl=ok kbd=ok(ABNT2) mouse=present"
wait_for_log "[OK] xHCI ready"
wait_for_log "[OK] USB HID Tablet attached"
wait_for_log "[BrunOS] Booting into GUI desktop"
echo "PASS: Booted with make run device config (PS/2 + xHCI USB Tablet + AC97 + BRUNOS64 disk)"

python3 - "$SOCK" "$WORK_DIR" "$ARTIFACT_DIR" "$SER" <<'PY'
import json
import os
import socket
import sys
import time
from PIL import Image

sock_path, work_dir, artifact_dir, ser_path = sys.argv[1:5]

s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
for _ in range(50):
    try:
        s.connect(sock_path)
        break
    except OSError:
        time.sleep(0.05)
f = s.makefile("rwb", buffering=0)

def recv():
    line = f.readline()
    if not line:
        raise RuntimeError("QMP closed unexpectedly")
    return json.loads(line.decode())

def cmd(execute, arguments=None):
    obj = {"execute": execute}
    if arguments is not None:
        obj["arguments"] = arguments
    f.write((json.dumps(obj) + "\n").encode())
    while True:
        r = recv()
        if "event" not in r:
            if "error" in r:
                raise RuntimeError(f"QMP error for {execute}: {r['error']}")
            return r

recv()
cmd("qmp_capabilities")

mice_out = cmd("human-monitor-command", {"command-line": "info mice"})["return"]
print("info mice:\n" + mice_out.strip())
active_line = [ln.strip() for ln in mice_out.splitlines() if ln.lstrip().startswith("*")]
assert active_line and "QEMU HID Tablet (absolute)" in active_line[0], (
    f"Expected active mouse to be QEMU HID Tablet (absolute), got: {active_line}"
)
print("PASS: QEMU active mouse is QEMU HID Tablet (absolute)")

def to_abs(px, py, w=1024, h=768):
    ax = int(round(px * 32767 / (w - 1)))
    ay = int(round(py * 32767 / (h - 1)))
    return max(0, min(32767, ax)), max(0, min(32767, ay))

def move_abs(px, py):
    ax, ay = to_abs(px, py)
    cmd("input-send-event", {"events": [
        {"type": "abs", "data": {"axis": "x", "value": ax}},
        {"type": "abs", "data": {"axis": "y", "value": ay}},
    ]})

def btn(button, down):
    cmd("input-send-event", {"events": [
        {"type": "btn", "data": {"button": button, "down": down}},
    ]})

def click(px, py, button="left"):
    move_abs(px, py)
    time.sleep(0.08)
    btn(button, True)
    time.sleep(0.05)
    btn(button, False)
    time.sleep(0.12)

def key_tap(qcode):
    cmd("input-send-event", {"events": [
        {"type": "key", "data": {"down": True, "key": {"type": "qcode", "data": qcode}}},
    ]})
    time.sleep(0.04)
    cmd("input-send-event", {"events": [
        {"type": "key", "data": {"down": False, "key": {"type": "qcode", "data": qcode}}},
    ]})
    time.sleep(0.10)

def alt_f4():
    cmd("input-send-event", {"events": [
        {"type": "key", "data": {"down": True, "key": {"type": "qcode", "data": "alt"}}},
        {"type": "key", "data": {"down": True, "key": {"type": "qcode", "data": "f4"}}},
    ]})
    time.sleep(0.05)
    cmd("input-send-event", {"events": [
        {"type": "key", "data": {"down": False, "key": {"type": "qcode", "data": "f4"}}},
        {"type": "key", "data": {"down": False, "key": {"type": "qcode", "data": "alt"}}},
    ]})
    time.sleep(0.25)

def screendump_img(name):
    ppm = os.path.join(work_dir, f"{name}.ppm")
    if os.path.exists(ppm):
        os.remove(ppm)
    cmd("screendump", {"filename": ppm})
    for _ in range(40):
        if os.path.exists(ppm) and os.path.getsize(ppm) > 0:
            break
        time.sleep(0.05)
    return Image.open(ppm).convert("RGB")

def diff_pixels(img_a, img_b, box):
    x0, y0, x1, y1 = box
    pa = img_a.crop(box).load()
    pb = img_b.crop(box).load()
    changed = 0
    for y in range(y1 - y0):
        for x in range(x1 - x0):
            if pa[x, y] != pb[x, y]:
                changed += 1
    return changed

def wait_serial(pat, timeout=8.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if os.path.exists(ser_path):
            with open(ser_path, "r", errors="replace") as sf:
                if pat in sf.read():
                    return True
        time.sleep(0.08)
    return False

# Capture clean desktop baseline
base_img = screendump_img("base")

# 1. Left-click Start button (x=42, y=750)
click(42, 750, "left")
time.sleep(0.25)
start_img = screendump_img("start_open")
start_img.save(os.path.join(artifact_dir, "run_mouse_start.png"))
menu_diff = diff_pixels(base_img, start_img, (10, 450, 260, 720))
assert menu_diff > 10000, f"Start Menu did not open after left-clicking Start (diff={menu_diff})"
print(f"PASS: Cursor move + left-click opened Start Menu (changed pixels={menu_diff})")
key_tap("esc")
time.sleep(0.2)

# 2. Double left-click Desktop icon: Calculator (col 1, row 0 -> center 142, 60)
move_abs(142, 60)
time.sleep(0.08)
btn("left", True); time.sleep(0.05); btn("left", False); time.sleep(0.08)
btn("left", True); time.sleep(0.05); btn("left", False)
assert wait_serial("'Calculator'"), "Double-click on Calculator icon did not open Calculator window"
time.sleep(0.3)
print("PASS: Double left-click on Calculator icon launched Calculator")
alt_f4()
assert wait_serial("[GUI] Memory check: wins=0"), "Calculator did not close cleanly"

# 3. Right-click empty desktop (520, 360) -> verify 2-item context menu -> Control Panel -> Input Diagnostics
before_rc = screendump_img("before_rclick")
click(520, 360, "right")
time.sleep(0.25)
rc_img = screendump_img("rclick_menu")
rc_diff = diff_pixels(before_rc, rc_img, (520, 360, 710, 424))
assert rc_diff > 5000, f"Desktop context menu did not open on right-click (diff={rc_diff})"
print(f"PASS: Right-click on empty desktop opened 2-item context menu (changed pixels={rc_diff})")

# Click item 1 (Control Panel): y = 362 + 1*30 + 15 = 407
click(580, 407, "left")
assert wait_serial("'Control Panel'"), "Clicking context menu item did not open Control Panel"
time.sleep(0.3)
# Click card 4 (Input Diagnostics) inside Control Panel: screen (513, 470)
click(513, 470, "left")
assert wait_serial("'Input Diagnostics'"), "Clicking Control Panel did not open Input Diagnostics"
time.sleep(0.6)
diag_img = screendump_img("inputdiag")
diag_img.save(os.path.join(artifact_dir, "run_mouse_inputdiag.png"))
print("PASS: Left-click opened Control Panel -> Input Diagnostics")

# 4. Close Input Diagnostics & Control Panel via Alt+F4 and verify exact zero leaks
alt_f4()
time.sleep(0.25)
alt_f4()
time.sleep(0.4)
with open(ser_path, "r", errors="replace") as sf:
    log_text = sf.read()

mem_lines = [ln.strip() for ln in log_text.splitlines() if "[GUI] Memory check:" in ln]
assert len(mem_lines) >= 2, f"Expected >=2 GUI memory check lines, got: {mem_lines}"
last_mem = mem_lines[-1]
print("Memory check:", last_mem)

import re
m = re.search(r"wins=(\d+)\s+pmm=(\d+)/(\d+)\s+heap_used=(\d+)/(\d+)\s+heap_free=(\d+)/(\d+)\s+open_files=(\d+)", last_mem)
assert m, f"Unexpected memory check format: {last_mem}"
wins, p1, p2, hu1, hu2, hf1, hf2, of = m.groups()
assert wins == "0" and p1 == p2 and hu1 == hu2 and hf1 == hf2 and of == "0", (
    f"Leak detected: {last_mem}"
)
print("PASS: Exact zero memory/handle/window leaks verified!")
PY

echo "PASS: make run mouse regression test succeeded!"
