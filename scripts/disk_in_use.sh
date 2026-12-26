#!/usr/bin/env bash
# Exit 1 with a clear error message if any process has <disk_path> open.
set -euo pipefail

if [[ $# -ne 1 ]]; then
    echo "Usage: $0 <disk_path>" >&2
    exit 2
fi

DISK="$1"
if [[ ! -e "$DISK" ]]; then
    exit 0
fi

exec python3 - "$DISK" "$$" "$PPID" <<'PYEOF'
import os, subprocess, sys

disk = sys.argv[1]
skip = {int(sys.argv[2]), int(sys.argv[3]), os.getpid()}
resolved = os.path.realpath(disk)
try:
    st = os.stat(resolved)
    target_id = (st.st_dev, st.st_ino)
except OSError:
    target_id = None

pids = set()

# 1. Fast /proc/<pid>/fd scan in Python (handles QEMU, symlinks, deleted unlinked refs).
for entry in os.listdir("/proc"):
    if not entry.isdigit():
        continue
    pid = int(entry)
    if pid in skip:
        continue
    fd_dir = f"/proc/{pid}/fd"
    try:
        fds = os.listdir(fd_dir)
    except OSError:
        continue
    for fd in fds:
        fp = f"{fd_dir}/{fd}"
        try:
            link = os.readlink(fp)
        except OSError:
            continue
        if link == resolved or link == f"{resolved} (deleted)":
            pids.add(pid)
            break
        if target_id is not None and link.startswith("/"):
            try:
                fst = os.stat(fp)
                if (fst.st_dev, fst.st_ino) == target_id:
                    pids.add(pid)
                    break
            except OSError:
                pass

# 2. Also query fuser if available (catches mmap/cwd/etc.).
try:
    out = subprocess.run(["fuser", disk], capture_output=True, text=True, timeout=2)
    for tok in (out.stdout + " " + out.stderr).split():
        if tok.isdigit():
            p = int(tok)
            if p not in skip:
                pids.add(p)
except (FileNotFoundError, subprocess.SubprocessError):
    pass

if pids:
    parts = []
    for p in sorted(pids):
        try:
            with open(f"/proc/{p}/comm", "r") as f:
                comm = f.read().strip()
        except OSError:
            comm = "unknown"
        parts.append(f"PID {p} ({comm})")
    print(f"ERROR: Disk image '{disk}' is currently open by {', '.join(parts)}. Close QEMU (or that process) first.", file=sys.stderr)
    sys.exit(1)

sys.exit(0)
PYEOF
