#!/usr/bin/env bash
# Copy music files (.mp3, .wav) from the host into /disk/Music without erasing existing files.
# Safe with spaces, parentheses, quotes, $, &, accents, and nested folders.
set -euo pipefail

DISK="${DISK_IMG:-brunos64-disk.img}"

# Parse inputs into NUL-delimited array so no special character is ever mangled.
INPUTS=()
if [[ "${1:-}" == "--from-env" ]]; then
    if [[ -z "${BRUNOS_SONGS_ENV:-}" ]]; then
        echo "ERROR: No songs specified. Usage: make add-music SONGS=\"file1.mp3\"" >&2
        exit 1
    fi
    while IFS= read -r -d '' item; do
        INPUTS+=("$item")
    done < <(python3 - <<'PYEOF'
import os, shlex, sys

raw = os.environ.get("BRUNOS_SONGS_ENV", "")
raw_stripped = raw.strip()
if not raw_stripped:
    sys.exit(0)

if os.path.exists(raw):
    items = [raw]
elif os.path.exists(raw_stripped):
    items = [raw_stripped]
elif "\n" in raw:
    items = [ln.strip() for ln in raw.splitlines() if ln.strip()]
else:
    try:
        items = shlex.split(raw)
    except ValueError as e:
        print(f"ERROR: Could not parse SONGS value ({e}). Try passing a folder or calling ./scripts/add_music.sh directly.", file=sys.stderr)
        sys.exit(2)

for it in items:
    sys.stdout.buffer.write(it.encode("utf-8", errors="surrogateescape") + b"\0")
PYEOF
    )
elif [[ $# -lt 1 ]]; then
    echo "Usage: $0 <file-or-dir>..." >&2
    exit 1
else
    INPUTS=("$@")
fi

if (( ${#INPUTS[@]} == 0 )); then
    echo "ERROR: No songs specified." >&2
    exit 1
fi

# Refuse immediately if QEMU or another process has the disk open.
if [[ -e "$DISK" ]]; then
    ./scripts/disk_in_use.sh "$DISK"
fi

# Build list of (src_abs, dst_rel) pairs upfront before modifying the disk image.
COPY_LIST=()
missing=0
while IFS= read -r -d '' rec; do
    COPY_LIST+=("$rec")
done < <(python3 - "${INPUTS[@]}" <<'PYEOF'
import os, sys

FORBIDDEN = set('"*:<>?|')
SUPPORTED = (".mp3", ".wav")

def sanitize_component(name):
    out = []
    changed = False
    for ch in name:
        if ch in FORBIDDEN or ord(ch) < 32:
            out.append("_")
            changed = True
        else:
            out.append(ch)
    cleaned = "".join(out).rstrip(" .")
    if not cleaned:
        cleaned = "track"
        changed = True
    return cleaned, changed

pairs = []
missing = 0
for raw in sys.argv[1:]:
    if os.path.isdir(raw):
        root_name, _ = sanitize_component(os.path.basename(os.path.abspath(raw)))
        for dirpath, dirnames, filenames in os.walk(raw):
            dirnames.sort()
            filenames.sort()
            rel_dir = os.path.relpath(dirpath, raw)
            sanitized_parts = [root_name] if root_name else []
            if rel_dir != ".":
                for part in rel_dir.split(os.sep):
                    sp, chg = sanitize_component(part)
                    if chg:
                        print(f"NOTE: Sanitized folder name '{part}' -> '{sp}' for FAT32 compatibility.", file=sys.stderr)
                    sanitized_parts.append(sp)
            for fn in filenames:
                if fn.lower().endswith(SUPPORTED):
                    src = os.path.join(dirpath, fn)
                    sfn, chg = sanitize_component(fn)
                    if chg:
                        print(f"NOTE: Sanitized filename '{fn}' -> '{sfn}' for FAT32 compatibility.", file=sys.stderr)
                    dst_rel = "/".join(sanitized_parts + [sfn])
                    pairs.append((src, dst_rel))
    elif os.path.isfile(raw):
        fn = os.path.basename(raw)
        if fn.lower().endswith(SUPPORTED):
            sfn, chg = sanitize_component(fn)
            if chg:
                print(f"NOTE: Sanitized filename '{fn}' -> '{sfn}' for FAT32 compatibility.", file=sys.stderr)
            pairs.append((raw, sfn))
        else:
            print(f"Skipping unsupported file: {raw}", file=sys.stderr)
    else:
        print(f"ERROR: Not found: {raw}", file=sys.stderr)
        missing += 1

if missing > 0:
    sys.exit(3)

for src, dst_rel in pairs:
    sys.stdout.buffer.write(src.encode("utf-8", errors="surrogateescape") + b"\t" + dst_rel.encode("utf-8", errors="surrogateescape") + b"\0")
PYEOF
)

if (( ${#COPY_LIST[@]} == 0 )); then
    echo "ERROR: No supported music files (.mp3, .wav) found to copy." >&2
    exit 1
fi

./scripts/ensure_disk.sh "$DISK"
# Re-check lock right after ensure_disk in case a race opened it.
./scripts/disk_in_use.sh "$DISK"

# Pre-check exact FAT32 free space BEFORE touching the disk (no half-copied files).
python3 - "$DISK" "${COPY_LIST[@]}" <<'PYEOF'
import math, os, struct, sys

disk_path = sys.argv[1]
recs = sys.argv[2:]

def parse_fat32_free(path):
    with open(path, "rb") as f:
        sec0 = f.read(512)
        if len(sec0) < 512 or sec0[510:512] != b"\x55\xaa":
            raise RuntimeError("Invalid boot sector signature")
        part_lba = 0
        bps = struct.unpack_from("<H", sec0, 11)[0]
        fatsz16 = struct.unpack_from("<H", sec0, 22)[0]
        fatsz32 = struct.unpack_from("<I", sec0, 36)[0]
        if bps != 512 or fatsz16 != 0 or fatsz32 == 0:
            # Check MBR partition table
            found = False
            for i in range(4):
                off = 446 + i * 16
                ptype = sec0[off + 4]
                lba = struct.unpack_from("<I", sec0, off + 8)[0]
                if ptype in (0x0B, 0x0C) and lba > 0:
                    f.seek(lba * 512)
                    bpb = f.read(512)
                    if len(bpb) == 512 and bpb[510:512] == b"\x55\xaa":
                        sec0 = bpb
                        part_lba = lba
                        found = True
                        break
            if not found:
                raise RuntimeError("No valid FAT32 volume found in image")
        bps = struct.unpack_from("<H", sec0, 11)[0]
        spc = sec0[13]
        reserved = struct.unpack_from("<H", sec0, 14)[0]
        num_fats = sec0[16]
        tot16 = struct.unpack_from("<H", sec0, 19)[0]
        tot32 = struct.unpack_from("<I", sec0, 32)[0]
        fatsz32 = struct.unpack_from("<I", sec0, 36)[0]
        total_sec = tot16 if tot16 != 0 else tot32
        data_start = reserved + num_fats * fatsz32
        total_cl = (total_sec - data_start) // spc
        cluster_bytes = bps * spc

        f.seek((part_lba + reserved) * 512)
        fat_bytes = f.read(fatsz32 * 512)
        free_cl = 0
        for c in range(2, total_cl + 2):
            off = c * 4
            if off + 4 > len(fat_bytes):
                break
            entry = struct.unpack_from("<I", fat_bytes, off)[0] & 0x0FFFFFFF
            if entry == 0:
                free_cl += 1
        return cluster_bytes, free_cl * cluster_bytes

try:
    cl_bytes, free_bytes = parse_fat32_free(disk_path)
except Exception as e:
    print(f"ERROR: Cannot inspect FAT32 free space in '{disk_path}': {e}", file=sys.stderr)
    sys.exit(1)

required = 65536  # directory / LFN slack
for rec in recs:
    src, _ = rec.split("\t", 1)
    sz = os.path.getsize(src)
    required += max(1, math.ceil(sz / cl_bytes)) * cl_bytes if sz > 0 else 0

if required > free_bytes:
    req_mb = required / (1024 * 1024)
    free_mb = free_bytes / (1024 * 1024)
    grow_mb = int(math.ceil((os.path.getsize(disk_path) + (required - free_bytes) + 32 * 1024 * 1024) / (1024 * 1024)))
    print(f"ERROR: Not enough free space in '{disk_path}'!", file=sys.stderr)
    print(f"  Required : {required} bytes ({req_mb:.2f} MiB, incl. FAT32 slack)", file=sys.stderr)
    print(f"  Available: {free_bytes} bytes ({free_mb:.2f} MiB)", file=sys.stderr)
    print(f"  Tip      : Close QEMU and run 'make grow-disk SIZE={grow_mb}M' (or 'SIZE=2G'), then retry.", file=sys.stderr)
    sys.exit(1)
PYEOF

mmd -D s -i "$DISK" "::/Music" >/dev/null 2>&1 || true

ensure_mtools_dir() {
    local rel_dir="$1"
    [[ -z "$rel_dir" || "$rel_dir" == "." ]] && return 0
    local cur="::/Music"
    local IFS='/'
    local part
    for part in $rel_dir; do
        [[ -z "$part" ]] && continue
        cur="${cur}/${part}"
        mmd -D s -i "$DISK" "$cur" >/dev/null 2>&1 || true
    done
}

copied=0
for rec in "${COPY_LIST[@]}"; do
    src="${rec%%$'\t'*}"
    dst_rel="${rec#*$'\t'}"
    dst_dir="$(dirname "$dst_rel")"
    dst_mtools="::/Music/${dst_rel}"

    ensure_mtools_dir "$dst_dir"

    existed=0
    if mdir -b -i "$DISK" "$dst_mtools" >/dev/null 2>&1; then
        existed=1
    fi

    echo "Copying ${src} -> /disk/Music/${dst_rel}"
    if ! mcopy -o -i "$DISK" -- "$src" "$dst_mtools"; then
        if (( existed == 0 )); then
            mdel -i "$DISK" "$dst_mtools" >/dev/null 2>&1 || true
        fi
        echo "ERROR: Failed to copy '${src}' to '${dst_mtools}' (disk full or I/O error). Partial file removed." >&2
        exit 1
    fi
    copied=$((copied + 1))
done

echo "=== /disk/Music (${copied} file(s) copied) ==="
mdir -i "$DISK" "::/Music"
