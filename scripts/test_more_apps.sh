#!/usr/bin/env bash
set -euo pipefail

# Task 2 Verification: All 6 new apps + File Manager image launch + 800x600 layout
# Uses ONLY a scratch FAT32 disk image inside a temp dir (NEVER brunos64-disk.img!).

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
import json, os, re, shlex, shutil, socket, subprocess, sys, tempfile, time
from PIL import Image, ImageDraw

iso, art_dir, accel = sys.argv[1], sys.argv[2], sys.argv[3]
td = tempfile.mkdtemp(prefix="brunos-more-")
qmp_sock = os.path.join(td, "qmp.sock")
mon_sock = os.path.join(td, "mon.sock")
log_path = os.path.join(td, "serial.log")
disk = os.path.join(td, "scratch.img")

def make_scratch_disk():
    subprocess.run(["truncate", "-s", "64M", disk], check=True)
    subprocess.run(["mkfs.vfat", "-F", "32", "-n", "BRUNOS64", disk], check=True, stdout=subprocess.DEVNULL)
    subprocess.run(["mmd", "-i", disk, "::/Pictures", "::/Notes", "::/System"], check=True)
    # Create valid PNG, JPEG, BMP, and a corrupt PNG
    def make_sample(path, fmt, bg, fg):
        im = Image.new("RGB", (320, 200), bg)
        dr = ImageDraw.Draw(im)
        dr.rectangle([20, 20, 300, 180], outline=fg, width=4)
        dr.ellipse([100, 40, 220, 160], fill=fg)
        dr.text((34, 30), f"BrunOS {fmt}", fill=(255, 255, 255))
        im.save(path, format=fmt)
    p_png = os.path.join(td, "a.png")
    p_jpg = os.path.join(td, "b.jpg")
    p_bmp = os.path.join(td, "c.bmp")
    p_bad = os.path.join(td, "z_bad.png")
    make_sample(p_png, "PNG", (15, 41, 66), (56, 189, 248))
    make_sample(p_jpg, "JPEG", (60, 20, 20), (251, 191, 36))
    make_sample(p_bmp, "BMP", (20, 60, 40), (74, 222, 128))
    open(p_bad, "wb").write(b"\x89PNG\r\n\x1a\nCORRUPT_NOT_A_VALID_IMAGE_DATA_123456")
    for p, nm in [(p_png, "a.png"), (p_jpg, "b.jpg"), (p_bmp, "c.bmp"), (p_bad, "z_bad.png")]:
        subprocess.run(["mcopy", "-o", "-i", disk, p, f"::/Pictures/{nm}"], check=True)

def run_qemu(iso_path, extra_disk=True):
    for s in (qmp_sock, mon_sock, log_path):
        if os.path.exists(s): os.remove(s)
    cmd = ["qemu-system-x86_64", *shlex.split(accel), "-m", "512M",
           "-cdrom", iso_path, "-boot", "d"]
    if extra_disk:
        cmd += ["-drive", f"file={disk},format=raw,if=ide,index=0,media=disk"]
    cmd += ["-display", "none", "-serial", f"file:{log_path}",
            "-qmp", f"unix:{qmp_sock},server,nowait",
            "-monitor", f"unix:{mon_sock},server,nowait", "-no-reboot"]
    proc = subprocess.Popen(cmd)
    for _ in range(120):
        if os.path.exists(qmp_sock) and os.path.exists(mon_sock): break
        time.sleep(0.05)
    q = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    q.connect(qmp_sock); q.recv(4096)
    def qcmd(obj):
        q.sendall((json.dumps(obj) + "\n").encode())
        buf = b""
        while b"\n" not in buf:
            buf += q.recv(4096)
        return buf.decode()
    qcmd({"execute": "qmp_capabilities"})
    def wait_log(pat, timeout=15.0):
        dl = time.time() + timeout
        while time.time() < dl:
            if os.path.exists(log_path) and pat in open(log_path, errors="replace").read():
                return
            time.sleep(0.05)
        raise RuntimeError(f"Timeout waiting for '{pat}'\n" + open(log_path, errors="replace").read())
    def key(qcode, down):
        qcmd({"execute": "input-send-event", "arguments": {"events": [
            {"type": "key", "data": {"down": down, "key": {"type": "qcode", "data": qcode}}}
        ]}})
    def tap(qcode, hold=0.04):
        key(qcode, True); time.sleep(hold); key(qcode, False); time.sleep(0.04)
    def type_abnt2(s):
        # ABNT2-safe mapping for simple paths (/disk/Pictures/...)
        for ch in s:
            if ch == '/':
                # ABNT2 '/' is scancode 0x73 (ro) -> use AltGr+Q for '/'!
                key("alt_r", True); tap("q"); key("alt_r", False)
            elif ch == '_':
                key("shift", True); tap("minus"); key("shift", False)
            elif ch == '.':
                tap("dot")
            elif ch.isupper():
                key("shift", True); tap(ch.lower()); key("shift", False)
            else:
                tap(ch)
    def mon(s):
        m = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        m.connect(mon_sock); m.recv(4096)
        m.sendall((s + "\n").encode()); time.sleep(0.03); m.close()
    def move(x, y):
        for _ in range(12): mon("mouse_move -120 -120")
        rx, ry = x, y
        while rx > 0 or ry > 0:
            dx = min(rx, 120); dy = min(ry, 120)
            mon(f"mouse_move {dx} {dy}")
            rx -= dx; ry -= dy
        time.sleep(0.03)
    def click(x, y, btn=1):
        move(x, y)
        mon(f"mouse_button {btn}"); time.sleep(0.05); mon("mouse_button 0"); time.sleep(0.06)
    def dblclick(x, y):
        move(x, y)
        for _ in range(2):
            mon("mouse_button 1"); time.sleep(0.05); mon("mouse_button 0"); time.sleep(0.06)
    def drag(x0, y0, x1, y1, steps=8):
        move(x0, y0)
        mon("mouse_button 1"); time.sleep(0.04)
        for i in range(1, steps + 1):
            nx = int(x0 + (x1 - x0) * i / steps)
            ny = int(y0 + (y1 - y0) * i / steps)
            move(nx, ny)
        mon("mouse_button 0"); time.sleep(0.06)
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
    return proc, q, wait_log, key, tap, type_abnt2, move, click, dblclick, drag, shot

def stop_qemu(proc):
    proc.terminate()
    try: proc.wait(timeout=5)
    except subprocess.TimeoutExpired: proc.kill()

try:
    make_scratch_disk()
    proc, q, wait_log, key, tap, type_abnt2, move, click, dblclick, drag, shot = run_qemu(iso, True)
    try:
        wait_log("[BrunOS] Booting into GUI desktop")
        time.sleep(0.4)

        # 1. Calculator
        print("[1/7] Testing Calculator...")
        dblclick(142, 60)
        wait_log("'Calculator'")
        time.sleep(0.25)
        for k in ["1", "2", "kp_add", "3", "4", "ret"]:
            tap(k)
        time.sleep(0.15)
        shot("t2_calc")
        for k in ["9", "kp_divide", "0", "ret"]:
            tap(k)
        time.sleep(0.15)
        shot("t2_calc_div0")
        tap("c")
        key("alt", True); tap("f4"); key("alt", False)
        wait_log("[GUI] Window destroyed id=1")

        # 2. Paint (draw, undo, save BMP, clear, reopen BMP)
        print("[2/7] Testing Paint (draw/undo/save/reopen)...")
        dblclick(142, 146)
        wait_log("'Paint'")
        time.sleep(0.35)
        # Window at (150, 70), client y=99, canvas at (162, 175)
        # Pick blue-ish brush & thick size 6 (client 641,25 -> screen 791,124)
        click(791, 124)
        drag(220, 230, 520, 320, steps=6)
        # Undo stroke via Ctrl+Z
        key("ctrl", True); tap("z"); key("ctrl", False); time.sleep(0.15)
        # Filled rect (FRect client 279,25 -> screen 429,124)
        click(429, 124)
        drag(210, 210, 380, 340, steps=5)
        # Circle (client 342,25 -> screen 492,124)
        click(492, 124)
        drag(420, 220, 620, 420, steps=5)
        # Save BMP via Ctrl+S -> default /disk/Pictures/drawing.bmp -> Enter
        key("ctrl", True); tap("s"); key("ctrl", False); time.sleep(0.25)
        tap("ret"); time.sleep(2.2)
        # Clear (client 272,56 -> screen 422,155)
        click(422, 155); time.sleep(0.25)
        # Open via Ctrl+O -> Enter (reopens /disk/Pictures/drawing.bmp)
        key("ctrl", True); tap("o"); key("ctrl", False); time.sleep(0.25)
        tap("ret"); time.sleep(1.5)
        shot("t2_paint")
        key("alt", True); tap("f4"); key("alt", False)
        wait_log("[GUI] Window destroyed id=2")

        # 3. Task Manager (list real procs + End Task on hung app)
        print("[3/7] Testing Task Manager (list & End Task on hung app)...")
        tap("f10")
        wait_log("'Hung App'")
        time.sleep(0.2)
        dblclick(142, 232)
        wait_log("'Task Manager'")
        time.sleep(1.3)  # collect CPU% history samples
        # Click row 1 (or find gui_hung — User processes sorted by PID, so row 0=gui_hung.elf, row 1=taskmgr.elf)
        click(320, 265)
        time.sleep(0.2)
        shot("t2_taskmgr")
        tap("delete")  # End Task on selected gui_hung.elf!
        wait_log("cleanup pid=")
        time.sleep(0.3)
        key("alt", True); tap("f4"); key("alt", False)
        wait_log("[GUI] Window destroyed id=4")

        # 4. Image Viewer (launched from File Manager double-click on a.png + Next/corrupt)
        print("[4/7] Testing Image Viewer via File Manager + corrupt file rejection...")
        dblclick(56, 146)
        wait_log("'File Manager'")
        time.sleep(0.3)
        # Root sorted: disk (row 0), initrd (row 1). Open /disk
        dblclick(280, 210); time.sleep(0.25)
        # Inside /disk: Notes, Pictures, System (sorted alphabetically: row 0=Notes, row 1=Pictures)
        dblclick(280, 232); time.sleep(0.25)
        # Inside /disk/Pictures: a.png (row 0) -> double-click opens Image Viewer!
        dblclick(280, 210)
        wait_log("'Image Viewer'")
        time.sleep(0.45)
        shot("t2_imgview")
        # Next -> b.jpg, Next -> c.bmp, Next -> drawing.bmp, Next -> z_bad.png
        for _ in range(4):
            tap("right"); time.sleep(0.35)
        shot("t2_imgview_corrupt")
        key("alt", True); tap("f4"); key("alt", False)
        wait_log("[GUI] Window destroyed id=6")
        key("alt", True); tap("f4"); key("alt", False)
        wait_log("[GUI] Window destroyed id=5")

        # 5. Minesweeper (first click safe + flag + restart)
        print("[5/7] Testing Minesweeper...")
        dblclick(142, 404)
        wait_log("'Minesweeper'")
        time.sleep(0.25)
        # Center of Beginner 9x9 board: win (200,100), client y=129, board centered around x=510, y=370
        click(510, 370, btn=1); time.sleep(0.2)
        click(420, 280, btn=2); time.sleep(0.2)  # right-click flag
        shot("t2_mines")
        tap("r"); time.sleep(0.2)
        key("alt", True); tap("f4"); key("alt", False)
        wait_log("[GUI] Window destroyed id=7")

        # 6. Snake (Walls ON -> Game Over, Restart, Walls OFF -> wrap around!)
        print("[6/7] Testing Snake (Walls ON collision + Walls OFF wrap)...")
        dblclick(142, 490)
        wait_log("'Snake'")
        # Snake starts length 4 at (12, 9) moving right at 110ms/tick; hits right wall in ~1.3s
        time.sleep(1.8)
        shot("t2_snake_walls_on")
        tap("r"); time.sleep(0.08)
        tap("b"); time.sleep(0.08)  # Toggle Walls OFF (wrap mode!)
        time.sleep(2.1)  # Cross right edge and wrap around cleanly!
        shot("t2_snake_wrap")
        key("alt", True); tap("f4"); key("alt", False)
        wait_log("[GUI] Window destroyed id=8")

        wait_log("[GUI] Memory check: wins=0")
        log = open(log_path, errors="replace").read()
        mem_line = [ln for ln in log.splitlines() if "[GUI] Memory check: wins=0" in ln][-1]
        print(f"Memory check: {mem_line}")
        for k in ("pmm", "heap_used", "heap_free"):
            m = re.search(rf"{k}=(\d+)/(\d+)", mem_line)
            assert m and m.group(1) == m.group(2), f"Leak in {k}: {mem_line}"
        mo = re.search(r"open_files=(\d+)", mem_line)
        assert mo and mo.group(1) == "0", f"Open files leak: {mem_line}"
        print("[PASS] Exact zero memory/window/FD leaks verified across all 6 new apps!")
    finally:
        stop_qemu(proc)

    # Check Paint BMP saved to disk & fsck.fat clean
    fsck = subprocess.run(["fsck.fat", "-n", disk], capture_output=True, text=True)
    assert fsck.returncode == 0, f"fsck.fat failed:\n{fsck.stdout}\n{fsck.stderr}"
    mdir = subprocess.run(["mdir", "-i", disk, "::/Pictures"], capture_output=True, text=True)
    assert "drawing.bmp" in mdir.stdout.lower(), f"Expected drawing.bmp in /Pictures:\n{mdir.stdout}"
    print("[PASS] Paint BMP verified on disk and fsck.fat -n clean!")

    # 7. 800x600 desktop & 2-column Start menu layout check
    print("[7/7] Testing 800x600 2-column desktop & Start menu...")
    rdir = os.path.join(td, "iso800")
    os.makedirs(os.path.join(rdir, "boot/limine"))
    shutil.copy("build/iso_root/boot/brunos64.elf", os.path.join(rdir, "boot/brunos64.elf"))
    shutil.copy("build/iso_root/boot/initrd.tar", os.path.join(rdir, "boot/initrd.tar"))
    shutil.copy("build/iso_root/DOOM.WAD", os.path.join(rdir, "DOOM.WAD"))
    conf = open("build/iso_root/boot/limine/limine.conf").read()
    conf = re.sub(r"resolution:.*", "resolution: 800x600x32", conf)
    if "resolution:" not in conf:
        conf = conf.replace("protocol: limine", "protocol: limine\n    resolution: 800x600x32", 1)
    open(os.path.join(rdir, "boot/limine/limine.conf"), "w").write(conf)
    shutil.copy("vendor/limine/limine-bios.sys", os.path.join(rdir, "boot/limine/limine-bios.sys"))
    shutil.copy("vendor/limine/limine-bios-cd.bin", os.path.join(rdir, "boot/limine/limine-bios-cd.bin"))
    iso800 = os.path.join(td, "800.iso")
    subprocess.run([
        "xorriso", "-as", "mkisofs", "-R", "-r", "-J", "-quiet",
        "-b", "boot/limine/limine-bios-cd.bin",
        "-no-emul-boot", "-boot-load-size", "4", "-boot-info-table",
        "--protective-msdos-label", rdir, "-o", iso800
    ], check=True)
    subprocess.run(["vendor/limine/limine", "bios-install", iso800], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    proc, q, wait_log, key, tap, type_abnt2, move, click, dblclick, drag, shot = run_qemu(iso800, False)
    try:
        wait_log("Framebuffer  : 800x600x32")
        wait_log("[BrunOS] Booting into GUI desktop")
        time.sleep(0.4)
        tap("meta_l")
        wait_log("[GUI] Super toggled Start Menu (open)")
        time.sleep(0.25)
        shot("t2_800x600_menu")
        print("[PASS] 800x600 2-column desktop & Start menu screenshot captured!")
    finally:
        stop_qemu(proc)

    print("[PASS] Task 2 more-apps test suite succeeded!")
finally:
    shutil.rmtree(td, ignore_errors=True)
PY
