#!/usr/bin/env bash
# Safely grow a FAT32 disk image while preserving all files, timestamps, and volume label.
# Never shrinks, never modifies while QEMU/another process has it open, always backs up first,
# and verifies every file checksum + fsck.fat before replacing the original image.
set -euo pipefail

if [[ $# -lt 1 ]]; then
    echo "Usage: DISK_IMG=brunos64-disk.img $0 <NEW_SIZE>   (e.g. 2G, 512M)" >&2
    exit 1
fi

DISK="${DISK_IMG:-brunos64-disk.img}"
SIZE_ARG="$1"

if [[ ! -f "$DISK" ]]; then
    echo "ERROR: Disk image '${DISK}' does not exist." >&2
    exit 1
fi

# Refuse immediately if QEMU or any other process holds the disk image open.
./scripts/disk_in_use.sh "$DISK"

# Parse size and validate no shrink + host disk space.
read -r OLD_BYTES NEW_BYTES LABEL < <(python3 - "$DISK" "$SIZE_ARG" <<'PYEOF'
import os, re, shutil, struct, sys

disk = sys.argv[1]
sarg = sys.argv[2].strip()
m = re.fullmatch(r"(\d+(?:\.\d+)?)\s*([kKmMgGtT]?)[iI]?[bB]?", sarg)
if not m:
    print(f"ERROR: Invalid size '{sarg}'. Use e.g. 256M, 512M, 2G.", file=sys.stderr)
    sys.exit(1)

num = float(m.group(1))
unit = m.group(2).lower()
mult = {"": 1, "k": 1024, "m": 1024**2, "g": 1024**3, "t": 1024**4}[unit]
new_bytes = int(num * mult)
new_bytes = (new_bytes + 511) & ~511

old_bytes = os.path.getsize(disk)
if new_bytes <= old_bytes:
    print(f"ERROR: Refusing to shrink or keep same size! Current: {old_bytes} bytes ({old_bytes/(1024*1024):.1f} MiB), requested: {new_bytes} bytes ({new_bytes/(1024*1024):.1f} MiB).", file=sys.stderr)
    sys.exit(1)
if new_bytes < 64 * 1024 * 1024:
    print(f"ERROR: Minimum FAT32 disk size is 64 MiB (requested {new_bytes} bytes).", file=sys.stderr)
    sys.exit(1)

# Check host free space (require backup + minimal overhead for sparse image).
host_free = shutil.disk_usage(os.path.dirname(os.path.abspath(disk)) or ".").free
need_host = old_bytes + 64 * 1024 * 1024
if host_free < need_host:
    print(f"ERROR: Not enough host disk space for backup (need ~{need_host/(1024*1024):.1f} MiB, have {host_free/(1024*1024):.1f} MiB).", file=sys.stderr)
    sys.exit(1)

# Read volume label from BPB or root ATTR_VOLUME_ID entry.
label = ""
with open(disk, "rb") as f:
    sec0 = f.read(512)
    if len(sec0) == 512 and sec0[510:512] == b"\x55\xaa":
        part_lba = 0
        fatsz16 = struct.unpack_from("<H", sec0, 22)[0]
        fatsz32 = struct.unpack_from("<I", sec0, 36)[0]
        if fatsz16 != 0 or fatsz32 == 0:
            for i in range(4):
                off = 446 + i * 16
                if sec0[off + 4] in (0x0B, 0x0C):
                    lba = struct.unpack_from("<I", sec0, off + 8)[0]
                    if lba > 0:
                        f.seek(lba * 512)
                        bpb = f.read(512)
                        if len(bpb) == 512 and bpb[510:512] == b"\x55\xaa":
                            sec0 = bpb
                            part_lba = lba
                            break
        bps = struct.unpack_from("<H", sec0, 11)[0]
        spc = sec0[13]
        reserved = struct.unpack_from("<H", sec0, 14)[0]
        num_fats = sec0[16]
        fatsz32 = struct.unpack_from("<I", sec0, 36)[0]
        root_cl = struct.unpack_from("<I", sec0, 44)[0]
        bpb_label = sec0[71:82].decode("ascii", errors="ignore").strip()
        # Scan root dir first cluster for ATTR_VOLUME_ID entry
        data_start = reserved + num_fats * fatsz32
        if bps == 512 and spc > 0 and root_cl >= 2:
            f.seek((part_lba + data_start + (root_cl - 2) * spc) * 512)
            rdir = f.read(spc * 512)
            for off in range(0, len(rdir), 32):
                de = rdir[off:off + 32]
                if len(de) < 32 or de[0] == 0x00:
                    break
                if de[0] == 0xE5 or de[11] == 0x0F:
                    continue
                if de[11] & 0x08:
                    lbl = de[0:11].decode("ascii", errors="ignore").strip()
                    if lbl:
                        label = lbl
                        break
        if not label and bpb_label and bpb_label != "NO NAME":
            label = bpb_label

if not label:
    label = "BRUNOS64"
label = label[:11]

print(f"{old_bytes} {new_bytes} {label}")
PYEOF
)

STAMP="$(date +%Y%m%d-%H%M%S)"
BACKUP="${DISK}.bak.${STAMP}"
if [[ -e "$BACKUP" ]]; then
    BACKUP="${DISK}.bak.${STAMP}.$$"
fi
TMP_DIR="$(mktemp -d "${DISK}.tmp.XXXXXX")"
NEW_IMG="${DISK}.growing.$$"
STAGE_ORIG="${TMP_DIR}/orig"
STAGE_NEW="${TMP_DIR}/verify"
mkdir -p "$STAGE_ORIG" "$STAGE_NEW"

cleanup() {
    rm -rf "$TMP_DIR" "$NEW_IMG"
}
trap cleanup EXIT

echo "Backing up ${DISK} -> ${BACKUP} ..."
cp --reflink=auto --sparse=auto "$DISK" "$BACKUP"
BAK_BYTES="$(stat -c%s "$BACKUP")"
if [[ "$BAK_BYTES" != "$OLD_BYTES" ]]; then
    echo "ERROR: Backup size mismatch (${BAK_BYTES} != ${OLD_BYTES}). Aborting." >&2
    exit 1
fi

echo "Extracting existing files from ${DISK} (label='${LABEL}') ..."
# Copy every top-level entry from ::/ into STAGE_ORIG (works whether empty or populated).
mapfile -t TOP_ITEMS < <(mdir -b -i "$DISK" "::/" 2>/dev/null | sed 's|^::/||; s|/$||' | sed '/^$/d' || true)
for item in "${TOP_ITEMS[@]}"; do
    mcopy -s -m -i "$DISK" "::/${item}" "$STAGE_ORIG/"
done

echo "Creating new FAT32 image (${NEW_BYTES} bytes, label='${LABEL}') ..."
truncate -s "$NEW_BYTES" "$NEW_IMG"
mkfs.fat -F 32 -n "$LABEL" "$NEW_IMG" >/dev/null

# Copy all staged entries into the new image preserving hierarchy & timestamps.
shopt -s dotglob nullglob
STAGE_ITEMS=("$STAGE_ORIG"/*)
shopt -u dotglob nullglob
if (( ${#STAGE_ITEMS[@]} > 0 )); then
    echo "Restoring ${#STAGE_ITEMS[@]} top-level item(s) into new image ..."
    mcopy -s -m -i "$NEW_IMG" "${STAGE_ITEMS[@]}" "::/"
fi

echo "Running fsck.fat on new image ..."
if ! fsck.fat -n -v "$NEW_IMG"; then
    echo "ERROR: fsck.fat failed on grown image! Original disk untouched (backup at ${BACKUP})." >&2
    exit 1
fi

# Verify volume label preserved.
NEW_LABEL="$(mlabel -i "$NEW_IMG" -s :: 2>/dev/null | sed 's/.*Volume label is //' | sed 's/[[:space:]]*$//' || true)"
if [[ "$NEW_LABEL" != "$LABEL" ]]; then
    echo "ERROR: Volume label mismatch ('${NEW_LABEL}' != '${LABEL}'). Aborting." >&2
    exit 1
fi

# Extract from new image and verify every file & SHA-256 checksum matches original.
echo "Verifying every file checksum in grown image ..."
mapfile -t NEW_TOP < <(mdir -b -i "$NEW_IMG" "::/" 2>/dev/null | sed 's|^::/||; s|/$||' | sed '/^$/d' || true)
for item in "${NEW_TOP[@]}"; do
    mcopy -s -m -i "$NEW_IMG" "::/${item}" "$STAGE_NEW/"
done

FILE_COUNT="$(python3 - "$STAGE_ORIG" "$STAGE_NEW" <<'PYEOF'
import hashlib, os, sys

d1, d2 = sys.argv[1], sys.argv[2]

def collect(root):
    res = {}
    for dp, dns, fns in os.walk(root):
        dns.sort()
        fns.sort()
        for fn in fns:
            p = os.path.join(dp, fn)
            rel = os.path.relpath(p, root)
            h = hashlib.sha256()
            with open(p, "rb") as f:
                while True:
                    b = f.read(1024 * 1024)
                    if not b:
                        break
                    h.update(b)
            res[rel] = (os.path.getsize(p), h.hexdigest())
    return res

m1 = collect(d1)
m2 = collect(d2)
if m1 != m2:
    s1, s2 = set(m1), set(m2)
    print(f"ERROR: Verification mismatch! Missing={sorted(s1-s2)}, Extra={sorted(s2-s1)}", file=sys.stderr)
    for k in sorted(s1 & s2):
        if m1[k] != m2[k]:
            print(f"  Diff {k}: {m1[k]} != {m2[k]}", file=sys.stderr)
    sys.exit(1)
print(len(m1))
PYEOF
)"

# Re-check lock right before replacing original.
./scripts/disk_in_use.sh "$DISK"
mv "$NEW_IMG" "$DISK"
trap - EXIT
rm -rf "$TMP_DIR"

OLD_MIB=$((OLD_BYTES / (1024 * 1024)))
NEW_MIB=$((NEW_BYTES / (1024 * 1024)))
echo "PASS: Grew '${DISK}' from ${OLD_MIB} MiB to ${NEW_MIB} MiB."
echo "  Label  : ${LABEL}"
echo "  Files  : ${FILE_COUNT} verified (SHA-256 match)"
echo "  Backup : ${BACKUP}"
