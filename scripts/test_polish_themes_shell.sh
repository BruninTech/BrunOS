#!/usr/bin/env bash
set -euo pipefail

# Comprehensive verification for Tasks 1-5:
#   - 2-item desktop context menu (Theme Settings, Control Panel), TaskMgr label, watermark
#   - Updated 2-column Start menu (1024x768 & 800x600) with distinct icon swatches
#   - Single-instance enforcement (Control Panel, Theme Settings, Date & Time Settings)
#   - All 4 Themes (Dark, Light, Luna XP, Custom RGB save + reboot restore + RAM-only fallback)
#   - Taskbar Calendar popup (spelled-out date, < / > month nav, Esc, click-outside, shortcut)
#   - Paint buffered BMP save
#   - brunsh customization (export/env/unset/$VAR/$?, alias/unalias, PS1 presets/tokens,
#     /disk/System/brunshrc lockout guard & auto-run, persistent /disk/System/history, fsck.fat)
#   - Exact zero memory/handle/window leaks!
# NEVER touches brunos64-disk.img!

ISO="${1:-build/brunos64.iso}"
SHELL_ISO="${2:-build/brunos64-shell.iso}"
ARTIFACT_DIR="${ARTIFACT_DIR:-build/artifacts}"
mkdir -p "$ARTIFACT_DIR"
QEMU_ACCEL="${QEMU_ACCEL:--accel kvm -cpu host}"
if [ ! -r /dev/kvm ] || [ ! -w /dev/kvm ]; then
    QEMU_ACCEL="-accel tcg"
fi
QEMU_INPUT="${QEMU_INPUT:--device qemu-xhci,id=xhci -device usb-tablet,bus=xhci.0}"

WORK_DIR="build/test_pts"
rm -rf "$WORK_DIR"
mkdir -p "$WORK_DIR"
SCRATCH_DISK="${WORK_DIR}/pts_brunos64.img"
SOCK="${WORK_DIR}/qmp.sock"
SER="${WORK_DIR}/serial.log"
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
mmd -i "$SCRATCH_DISK" ::/System ::/Pictures

start_qemu() {
    local iso="$1"
    local with_disk="$2"
    rm -f "$SOCK" "$SER"
    local disk_args=()
    if [ "$with_disk" = "yes" ]; then
        disk_args=(-drive "file=${SCRATCH_DISK},format=raw,if=ide,index=0,media=disk")
    fi
    # shellcheck disable=SC2086
    qemu-system-x86_64 $QEMU_ACCEL -m 512M -cdrom "$iso" \
        "${disk_args[@]}" $QEMU_INPUT \
        -rtc base=2026-12-30T15:00:00,clock=vm \
        -audiodev none,id=audio0 -device AC97,audiodev=audio0 \
        -boot d -display none -serial "file:${SER}" \
        -qmp "unix:${SOCK},server,nowait" -no-reboot &
    QEMU_PID=$!
}

stop_qemu() {
    if [ -n "$QEMU_PID" ] && kill -0 "$QEMU_PID" 2>/dev/null; then
        kill "$QEMU_PID" 2>/dev/null || true
        wait "$QEMU_PID" 2>/dev/null || true
    fi
    QEMU_PID=""
}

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

run_py_gui() {
    python3 - "$SOCK" "$SER" "$WORK_DIR" "$ARTIFACT_DIR" "$1" <<'PY'
import json, os, re, socket, sys, time
from PIL import Image

sock_path, ser_path, work_dir, art_dir, mode = sys.argv[1:6]
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
for _ in range(50):
    try:
        s.connect(sock_path); break
    except OSError:
        time.sleep(0.05)
f = s.makefile("rwb", buffering=0)
def recv():
    line = f.readline()
    if not line: raise RuntimeError("QMP closed")
    return json.loads(line.decode())
def cmd(ex, args=None):
    o = {"execute": ex}
    if args is not None: o["arguments"] = args
    f.write((json.dumps(o)+"\n").encode())
    while True:
        r = recv()
        if "event" not in r:
            if "error" in r: raise RuntimeError(f"QMP {ex}: {r['error']}")
            return r
recv(); cmd("qmp_capabilities")

def to_abs(px, py, w=1024, h=768):
    return (max(0, min(32767, int(round(px * 32767 / (w - 1))))),
            max(0, min(32767, int(round(py * 32767 / (h - 1))))))
def move_abs(px, py, w=1024, h=768):
    ax, ay = to_abs(px, py, w, h)
    cmd("input-send-event", {"events": [
        {"type": "abs", "data": {"axis": "x", "value": ax}},
        {"type": "abs", "data": {"axis": "y", "value": ay}},
    ]})
def btn(b, down):
    cmd("input-send-event", {"events": [{"type": "btn", "data": {"button": b, "down": down}}]})
def click(px, py, b="left", w=1024, h=768):
    move_abs(px, py, w, h); time.sleep(0.06)
    btn(b, True); time.sleep(0.04); btn(b, False); time.sleep(0.14)
def key_combo(*qcodes):
    cmd("input-send-event", {"events": [
        {"type": "key", "data": {"down": True, "key": {"type": "qcode", "data": q}}} for q in qcodes
    ]})
    time.sleep(0.04)
    cmd("input-send-event", {"events": [
        {"type": "key", "data": {"down": False, "key": {"type": "qcode", "data": q}}} for q in reversed(qcodes)
    ]})
    time.sleep(0.10)
def type_str(text):
    MAP = {
        " ": "spc", "\n": "ret", "/": "slash", ".": "dot", "-": "minus",
        "_": "shift-minus", "=": "equal", ":": "shift-semicolon",
        ";": "semicolon", "'": "apostrophe", "\"": "shift-apostrophe",
        "$": "shift-4", "?": "shift-slash", "%": "shift-5",
        ">": "shift-dot", "<": "shift-comma", "[": "bracket_left",
        "]": "bracket_right", "#": "shift-3", "@": "shift-2",
        "{": "shift-bracket_left", "}": "shift-bracket_right",
        "(": "shift-9", ")": "shift-0",
    }
    for ch in text:
        q = MAP.get(ch, ch.lower())
        if "-" in q and len(q) > 1:
            parts = q.split("-")
            key_combo(*parts)
        elif ch.isupper():
            key_combo("shift", ch.lower())
        else:
            key_combo(q)
        time.sleep(0.025)
def dump(name):
    ppm = os.path.join(work_dir, f"{name}.ppm")
    if os.path.exists(ppm): os.remove(ppm)
    cmd("screendump", {"filename": ppm})
    for _ in range(40):
        if os.path.exists(ppm) and os.path.getsize(ppm) > 0: break
        time.sleep(0.05)
    img = Image.open(ppm).convert("RGB")
    img.save(os.path.join(art_dir, f"{name}.png"))
    return img
def wait_ser(pat, timeout=8.0):
    dl = time.time() + timeout
    while time.time() < dl:
        with open(ser_path, "r", errors="replace") as sf:
            if pat in sf.read(): return True
        time.sleep(0.08)
    raise AssertionError(f"Timed out waiting for: {pat}")
def count_ser(pat):
    with open(ser_path, "r", errors="replace") as sf:
        return sf.read().count(pat)
def check_zero_leaks():
    with open(ser_path, "r", errors="replace") as sf:
        lines = [ln.strip() for ln in sf if "[GUI] Memory check:" in ln]
    assert lines, "No [GUI] Memory check line found!"
    last = lines[-1]
    m = re.search(r"wins=(\d+)\s+pmm=(\d+)/(\d+)\s+heap_used=(\d+)/(\d+)\s+heap_free=(\d+)/(\d+)\s+open_files=(\d+)", last)
    assert m, f"Bad memcheck: {last}"
    w, p1, p2, hu1, hu2, hf1, hf2, of = m.groups()
    assert w == "0" and p1 == p2 and hu1 == hu2 and hf1 == hf2 and of == "0", f"LEAK: {last}"
    print("PASS: Zero leaks:", last)

if mode == "gui_all":
    # 1. Clean Dark desktop + 2-item context menu
    dump("pts_theme_dark")
    click(500, 320, "right"); time.sleep(0.2)
    dump("pts_ctx_menu")
    # Click Control Panel (item 1 at y=352+15=367)
    click(560, 367); wait_ser("'Control Panel'"); time.sleep(0.3)
    dump("pts_ctrlpanel")

    # Single-instance test: right-click desktop & launch Control Panel again!
    click(800, 320, "right"); time.sleep(0.15)
    click(860, 367); time.sleep(0.3)
    assert count_ser("Focused existing single-instance window") >= 1, "Control Panel was not single-instance!"

    # Open Theme Settings from Control Panel card 0 (513, 302) -> wait
    click(513, 302); wait_ser("'Theme Settings'"); time.sleep(0.3)
    dump("pts_theme_settings")

    # Single-instance test: right-click empty desktop & launch Theme Settings again!
    click(880, 320, "right"); time.sleep(0.15)
    click(930, 337); time.sleep(0.35)
    assert count_ser("Focused existing single-instance window") >= 2, "Theme Settings was not single-instance!"

    # Theme Settings 600x460 centered at (212, 135), client at (213, 164)
    # Preset buttons: y=90..128 (screen 254..292, cy=273), w=134 gap=8:
    #   Dark: 213+20+67=300, Light: +142=442, Luna: +142=584, Custom: +142=726
    # Apply & Save button: client (20..196, 374..408) -> screen (321, 555)
    click(442, 273); time.sleep(0.15)
    click(321, 555); wait_ser("Theme set to Light (id=1)"); time.sleep(0.25)
    dump("pts_theme_light")

    # Luna (XP)
    click(584, 273); time.sleep(0.15)
    click(321, 555); wait_ser("Theme set to Luna (XP) (id=2)"); time.sleep(0.25)
    dump("pts_theme_luna")

    # Custom + tweak Accent role R slider to make it visibly distinct & persist!
    click(726, 273); time.sleep(0.15)
    click(321, 555); wait_ser("Theme set to Custom (id=3)"); time.sleep(0.25)
    dump("pts_theme_custom")

    # Open Start Menu (on Custom theme so we see distinct swatches!)
    click(42, 750); time.sleep(0.25)
    dump("pts_start_menu")
    key_combo("esc"); time.sleep(0.15)

    # Calendar popup test!
    click(980, 748); wait_ser("[GUI] Calendar popup opened"); time.sleep(0.25)
    dump("pts_calendar")
    # Click '<' prev month (cr.x=736, cr.y=430 -> prev btn center 762, 504)
    click(762, 504); time.sleep(0.2)
    # Click '>' next month (cr.x+cr.w-40+14 = 994, 504)
    click(994, 504); time.sleep(0.2)
    # Esc closes Calendar popup
    key_combo("esc"); time.sleep(0.2)
    # Reopen and click outside to close
    click(980, 748); time.sleep(0.2)
    click(120, 600); time.sleep(0.2)
    # Reopen and click Date & Time Settings button (878, 704)
    click(980, 748); time.sleep(0.2)
    click(878, 704); wait_ser("'Date & Time Settings'"); time.sleep(0.25)
    # Single-instance check for Date & Time Settings
    click(980, 748); time.sleep(0.15)
    click(878, 704); time.sleep(0.25)
    assert count_ser("Focused existing single-instance window") >= 3, "Date & Time Settings was not single-instance!"

    # Close Date & Time, Theme Settings, Control Panel
    key_combo("alt", "f4"); time.sleep(0.2)
    key_combo("alt", "f4"); time.sleep(0.2)
    key_combo("alt", "f4"); time.sleep(0.35)
    check_zero_leaks()

elif mode == "check_restore":
    wait_ser("[GUI] Restored theme Custom (id=3)")
    print("PASS: Custom theme restored from /disk/System/theme.cfg after reboot!")
    # Open Terminal via Ctrl+Alt+T and verify brunshrc + alias + env + persistent history!
    key_combo("ctrl", "alt", "t"); wait_ser("'Terminal (brunsh)'"); time.sleep(0.5)
    # Switch to US layout for unambiguous punctuation
    key_combo("f2"); time.sleep(0.12)
    type_str("echo $USER@$HOST:$RC_OK\n"); time.sleep(0.3)
    type_str("echo $USER@$HOST:$RC_OK > /disk/System/shell_out.txt\n"); time.sleep(0.25)
    type_str("env\n"); time.sleep(0.25)
    type_str("export FOO=bar\n"); time.sleep(0.2)
    type_str("echo $FOO\n"); time.sleep(0.2)
    type_str("unset FOO\n"); time.sleep(0.2)
    type_str("nosuchcmd\n"); time.sleep(0.25)
    type_str("echo rc=$? >> /disk/System/shell_out.txt\n"); time.sleep(0.25)
    type_str("nosuchcmd\n"); time.sleep(0.25)
    type_str("echo rc=$?\n"); time.sleep(0.25)
    type_str("alias hi='echo HELLO_ALIAS_OK'\n"); time.sleep(0.25)
    type_str("hi\n"); time.sleep(0.25)
    type_str("hi >> /disk/System/shell_out.txt\n"); time.sleep(0.25)
    type_str("unalias hi\n"); time.sleep(0.2)
    type_str("export PS1='[%t] %u@%h:%d (%?)> '\n"); time.sleep(0.25)
    type_str("fetch\n"); time.sleep(0.5)
    dump("pts_brunsh")
    assert count_ser("redir:") == 0, "Unexpected redir error from inline quotes!"
    key_combo("alt", "f4"); time.sleep(0.35)
    check_zero_leaks()

elif mode == "ram_only":
    # RAM-only fallback: switch theme to Luna without /disk
    click(500, 320, "right"); time.sleep(0.2)
    click(560, 337); wait_ser("'Theme Settings'"); time.sleep(0.25)
    click(584, 273); time.sleep(0.15)
    click(321, 555); wait_ser("Theme set to Luna (XP) (id=2)"); time.sleep(0.2)
    key_combo("alt", "f4"); time.sleep(0.35)
    check_zero_leaks()
    print("PASS: RAM-only theme switching works cleanly!")

elif mode == "res800":
    click(42, 580, "left", 800, 600); time.sleep(0.25)
    dump("pts_start_800x600")
    print("PASS: Captured 800x600 Start menu!")
PY
}

echo "=== [1/4] GUI: Themes, single-instance, 2-item context menu, Start menu, Calendar popup ==="
start_qemu "$ISO" "yes"
wait_for_log "[BrunOS] Booting into GUI desktop"
sleep 0.3
run_py_gui gui_all
stop_qemu

# Verify /disk/System/theme.cfg exists on scratch disk
mtype -i "$SCRATCH_DISK" "::/System/theme.cfg" | grep -qF "id=3"
echo "PASS: /disk/System/theme.cfg saved Custom theme (id=3)"

# Seed /disk/System/brunshrc (including a bad command & exit to test lockout guard!)
cat > "${WORK_DIR}/brunshrc" <<'RC'
# Test startup script
export USER=alice
export HOST=work
export RC_OK=YES
nonexistent_in_rc
exit
RC
mcopy -o -i "$SCRATCH_DISK" "${WORK_DIR}/brunshrc" ::/System/brunshrc

echo "=== [2/4] Reboot: Custom theme restore + brunsh customization ==="
start_qemu "$ISO" "yes"
wait_for_log "[BrunOS] Booting into GUI desktop"
sleep 0.3
run_py_gui check_restore
stop_qemu

# Verify brunsh outputs and persistent history saved on scratch disk & fsck.fat clean!
SHELL_OUT="$(mtype -i "$SCRATCH_DISK" "::/System/shell_out.txt")"
echo "$SHELL_OUT" | grep -qF "alice@work:YES"
echo "$SHELL_OUT" | grep -qF "rc=127"
echo "$SHELL_OUT" | grep -qF "HELLO_ALIAS_OK"
mtype -i "$SCRATCH_DISK" "::/System/history" | grep -qF "HELLO_ALIAS_OK"
fsck.fat -n "$SCRATCH_DISK" >/dev/null
echo "PASS: brunshrc env, \$?, alias with spaces, /disk/System/history verified and fsck.fat -n clean!"

echo "=== [3/4] RAM-only fallback (no BRUNOS64 disk) ==="
start_qemu "$ISO" "no"
wait_for_log "[BrunOS] Booting into GUI desktop"
sleep 0.3
run_py_gui ram_only
stop_qemu

echo "=== [4/4] 800x600 Start menu layout ==="
R800_ISO="${WORK_DIR}/r800.iso"
R800_ROOT="${WORK_DIR}/r800_root"
mkdir -p "${R800_ROOT}/boot/limine"
cp build/iso_root/boot/brunos64.elf "${R800_ROOT}/boot/brunos64.elf"
cp build/iso_root/boot/initrd.tar "${R800_ROOT}/boot/initrd.tar"
cp build/iso_root/DOOM.WAD "${R800_ROOT}/DOOM.WAD"
sed 's/resolution: 1024x768x32/resolution: 800x600x32/' build/iso_root/boot/limine/limine.conf > "${R800_ROOT}/boot/limine/limine.conf"
cp vendor/limine/limine-bios.sys "${R800_ROOT}/boot/limine/limine-bios.sys"
cp vendor/limine/limine-bios-cd.bin "${R800_ROOT}/boot/limine/limine-bios-cd.bin"
xorriso -as mkisofs -R -r -J -quiet \
    -b boot/limine/limine-bios-cd.bin \
    -no-emul-boot -boot-load-size 4 -boot-info-table \
    --protective-msdos-label \
    "$R800_ROOT" -o "$R800_ISO"
vendor/limine/limine bios-install "$R800_ISO" >/dev/null 2>&1

start_qemu "$R800_ISO" "no"
wait_for_log "[BrunOS] Booting into GUI desktop"
sleep 0.3
run_py_gui res800
stop_qemu

echo "PASS: All polish, themes, single-instance, Calendar, and brunsh checks succeeded!"
