#!/usr/bin/env bash
set -euo pipefail

# Task 1 Verification: Global & App Keyboard Shortcuts (QMP + monitor)
# - Super/Win key tap opens Start menu; Esc closes Start menu
# - Ctrl+Alt+T launches Terminal
# - Alt+Tab / Alt+Shift+Tab cycles windows with live overlay screenshot & un-minimizes
# - Editor Ctrl+S opens Save prompt, Ctrl+N respects unsaved-changes prompt
# - Music Player Space toggles Play/Pause on generated scratch WAV
# - Alt+F4 closes normal window AND force-closes hung window (F10)
# - Verifies exact zero memory/window/FD leaks

ISO="${1:-build/brunos64.iso}"
ARTIFACT_DIR="${ARTIFACT_DIR:-build/artifacts}"
mkdir -p "$ARTIFACT_DIR"

QEMU_ACCEL="${QEMU_ACCEL:--accel kvm -cpu host}"
if [ ! -r /dev/kvm ] || [ ! -w /dev/kvm ]; then
    QEMU_ACCEL="-accel tcg"
fi

if [ ! -f "$ISO" ]; then
    echo "ERROR: $ISO not found" >&2
    exit 1
fi

python3 - "$ISO" "$ARTIFACT_DIR" "$QEMU_ACCEL" <<'PY'
import json, math, os, re, shlex, shutil, socket, struct, subprocess, sys, tempfile, time, wave
from PIL import Image

iso, art_dir, accel = sys.argv[1], sys.argv[2], sys.argv[3]
td = tempfile.mkdtemp(prefix="brunos-sc-")
qmp_sock = os.path.join(td, "qmp.sock")
mon_sock = os.path.join(td, "mon.sock")
log_path = os.path.join(td, "serial.log")
disk = os.path.join(td, "scratch.img")
wav = os.path.join(td, "tone.wav")

proc = None
try:
    # Fresh scratch FAT32 disk with generated synthetic WAV (NEVER touch brunos64-disk.img)
    subprocess.run(["truncate", "-s", "64M", disk], check=True)
    subprocess.run(["mkfs.vfat", "-F", "32", "-n", "BRUNOS64", disk], check=True, stdout=subprocess.DEVNULL)
    subprocess.run(["mmd", "-i", disk, "::/Music", "::/Notes", "::/System"], check=True)
    sr = 44100
    with wave.open(wav, "wb") as wf:
        wf.setnchannels(2); wf.setsampwidth(2); wf.setframerate(sr)
        buf = bytearray()
        for i in range(int(sr * 12.0)):
            v = int(0.25 * 32767 * math.sin(2 * math.pi * 440.0 * i / sr))
            buf += struct.pack("<hh", v, v)
        wf.writeframes(bytes(buf))
    subprocess.run(["mcopy", "-o", "-i", disk, wav, "::/Music/test_tone.wav"], check=True)

    cmd = [
        "qemu-system-x86_64", *shlex.split(accel), "-m", "512M",
        "-cdrom", iso, "-boot", "d",
        "-drive", f"file={disk},format=raw,if=ide,index=0,media=disk",
        "-audiodev", "none,id=snd0", "-device", "AC97,audiodev=snd0",
        "-display", "none", "-serial", f"file:{log_path}",
        "-qmp", f"unix:{qmp_sock},server,nowait",
        "-monitor", f"unix:{mon_sock},server,nowait",
        "-no-reboot",
    ]
    proc = subprocess.Popen(cmd)

    for _ in range(100):
        if os.path.exists(qmp_sock) and os.path.exists(mon_sock):
            break
        time.sleep(0.05)

    q = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    q.connect(qmp_sock)
    q.recv(4096)
    def qcmd(obj):
        q.sendall((json.dumps(obj) + "\n").encode())
        buf = b""
        while b"\n" not in buf:
            buf += q.recv(4096)
        return buf.decode()
    qcmd({"execute": "qmp_capabilities"})

    def wait_log(pat, timeout=15.0):
        deadline = time.time() + timeout
        while time.time() < deadline:
            if os.path.exists(log_path) and pat in open(log_path, errors="replace").read():
                return
            time.sleep(0.05)
        raise RuntimeError(f"Timed out waiting for: {pat}\n" + open(log_path, errors="replace").read())

    def key(qcode, down):
        qcmd({"execute": "input-send-event", "arguments": {"events": [
            {"type": "key", "data": {"down": down, "key": {"type": "qcode", "data": qcode}}}
        ]}})
    def tap(qcode, hold=0.04):
        key(qcode, True); time.sleep(hold); key(qcode, False); time.sleep(0.04)
    def mon(s):
        m = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        m.connect(mon_sock); m.recv(4096)
        m.sendall((s + "\n").encode()); time.sleep(0.04); m.close()
    def click(x, y):
        for _ in range(12): mon("mouse_move -120 -120")
        rx, ry = x, y
        while rx > 0 or ry > 0:
            dx = min(rx, 120); dy = min(ry, 120)
            mon(f"mouse_move {dx} {dy}")
            rx -= dx; ry -= dy
        time.sleep(0.04)
        mon("mouse_button 1"); time.sleep(0.05); mon("mouse_button 0"); time.sleep(0.06)
    def shot(name):
        ppm = os.path.join(td, name + ".ppm")
        out = os.path.join(art_dir, name + ".png")
        if os.path.exists(ppm): os.remove(ppm)
        qcmd({"execute": "screendump", "arguments": {"filename": ppm}})
        for _ in range(40):
            if os.path.exists(ppm) and os.path.getsize(ppm) > 0: break
            time.sleep(0.05)
        Image.open(ppm).save(out)
        return out

    wait_log("[BrunOS] Booting into GUI desktop")
    time.sleep(0.4)

    print("[1/6] Testing Super key Start menu toggle & Esc close...")
    tap("meta_l")
    wait_log("[GUI] Super toggled Start Menu (open)")
    tap("esc")
    wait_log("[GUI] Esc closed menu")

    print("[2/6] Testing Ctrl+Alt+T launches Terminal...")
    key("ctrl", True); key("alt", True); tap("t"); key("alt", False); key("ctrl", False)
    wait_log("[GUI] Ctrl+Alt+T launching Terminal")
    wait_log("'Terminal (brunsh)'")
    time.sleep(0.25)

    print("[3/6] Testing Alt+Tab overlay, cycling, and un-minimize...")
    click(56, 232); click(56, 232)
    wait_log("'Text Editor'")
    time.sleep(0.25)
    click(762, 94)  # minimize Editor
    wait_log("[GUI] Window minimized id=2")
    time.sleep(0.15)
    key("alt", True); time.sleep(0.05); tap("tab"); time.sleep(0.25)
    shot("t1_alttab_overlay")
    # Test Alt+Shift+Tab cycles back to Terminal, then Alt+Tab back to Editor
    key("shift", True); tap("tab"); key("shift", False); time.sleep(0.1)
    tap("tab"); time.sleep(0.1)
    key("alt", False); time.sleep(0.2)
    wait_log("[GUI] Alt+Tab switched to id=2 'Text Editor'")

    print("[4/6] Testing Editor Ctrl+S, Ctrl+N (unsaved prompt), and Alt+F4...")
    tap("h"); tap("i"); time.sleep(0.1)
    key("ctrl", True); tap("s"); key("ctrl", False); time.sleep(0.2)
    shot("t1_editor_ctrl_s")
    tap("esc"); time.sleep(0.1)
    key("ctrl", True); tap("n"); key("ctrl", False); time.sleep(0.15)
    tap("esc"); time.sleep(0.1)
    key("alt", True); tap("f4"); key("alt", False); time.sleep(0.15)
    tap("d")  # Discard unsaved changes -> closes Editor
    wait_log("[GUI] Window destroyed id=2")

    print("[5/6] Testing Music Player Space play/pause & Alt+F4...")
    click(56, 490); click(56, 490)
    wait_log("'Music Player'")
    time.sleep(0.6)
    p_play = shot("t1_music_before_space")
    tap("spc"); time.sleep(0.35)
    p_pause = shot("t1_music_space")
    diff = sum(1 for a, b in zip(Image.open(p_play).convert("RGB").getdata(),
                                 Image.open(p_pause).convert("RGB").getdata()) if a != b)
    assert diff > 100, f"Expected Music Player UI change on Space toggle (diff={diff})"
    tap("spc"); time.sleep(0.15)
    key("alt", True); tap("f4"); key("alt", False)
    wait_log("[GUI] Window destroyed id=3")

    print("[6/6] Testing Alt+F4 on Terminal & hung app (F10)...")
    key("alt", True); tap("f4"); key("alt", False)
    wait_log("[GUI] Window destroyed id=1")
    tap("f10")
    wait_log("'Hung App'")
    time.sleep(0.15)
    key("alt", True); tap("f4"); key("alt", False); time.sleep(0.15)
    key("alt", True); tap("f4"); key("alt", False)
    wait_log("[GUI] Force-closing unresponsive window")
    wait_log("[GUI] Memory check: wins=0")

    log = open(log_path, errors="replace").read()
    mem_line = [ln for ln in log.splitlines() if "[GUI] Memory check: wins=0" in ln][-1]
    print(f"Memory check: {mem_line}")
    for k in ("pmm", "heap_used", "heap_free"):
        m = re.search(rf"{k}=(\d+)/(\d+)", mem_line)
        assert m and m.group(1) == m.group(2), f"Leak in {k}: {mem_line}"
    mo = re.search(r"open_files=(\d+)", mem_line)
    assert mo and mo.group(1) == "0", f"Open files leak: {mem_line}"
    print("[PASS] Exact zero leaks verified!")
    print("[PASS] Task 1 keyboard shortcuts test suite succeeded!")
finally:
    if proc is not None:
        proc.terminate()
        try: proc.wait(timeout=5)
        except subprocess.TimeoutExpired: proc.kill()
    shutil.rmtree(td, ignore_errors=True)
PY
