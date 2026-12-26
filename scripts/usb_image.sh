#!/usr/bin/env bash
set -euo pipefail

# Build a dual-partition Legacy BIOS BrunOS USB image (no root required):
#   MBR + Limine BIOS stages (1 MiB gap before P1)
#   P1 (63 MiB, FAT32, active, label BRUNOS_SYS): kernel, initrd, DOOM.WAD (if present), limine
#   P2 (64 MiB, FAT32, label BRUNOS64): persistent /disk volume

OUT_IMG="${1:-build/brunos64-usb.img}"
KERNEL_ELF="${KERNEL_ELF:-build/brunos64.elf}"
INITRD_TAR="${INITRD_TAR:-build/initrd.tar}"
DOOM_WAD="${DOOM_WAD:-DOOM.WAD}"
LIMINE_DIR="${LIMINE_DIR:-vendor/limine}"
LIMINE_TOOL="${LIMINE_TOOL:-${LIMINE_DIR}/limine}"
LIMINE_CONF="${LIMINE_CONF:-boot/limine-usb.conf}"

for req in "$KERNEL_ELF" "$INITRD_TAR" "$LIMINE_TOOL" "$LIMINE_CONF" "${LIMINE_DIR}/limine-bios.sys"; do
    if [ ! -f "$req" ]; then
        echo "ERROR: Required file missing: $req" >&2
        exit 1
    fi
done

WORK="$(mktemp -d)"
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT

P1_START=2048      # 1 MiB
P1_SECS=129024     # 63 MiB
P2_START=131072    # 64 MiB
P2_SECS=131072     # 64 MiB
TOTAL_MB=128

# Stage P1 files and enforce hygiene (no wall.png or music files).
SYS_DIR="$WORK/sys"
mkdir -p "$SYS_DIR/boot/limine"
cp "$KERNEL_ELF" "$SYS_DIR/boot/brunos64.elf"
cp "$INITRD_TAR" "$SYS_DIR/boot/initrd.tar"
if [ -f "$DOOM_WAD" ]; then
    cp "$DOOM_WAD" "$SYS_DIR/DOOM.WAD"
    cp "$LIMINE_CONF" "$SYS_DIR/boot/limine/limine.conf"
else
    echo "NOTE: DOOM.WAD not found; building USB image without DOOM.WAD."
    grep -v 'DOOM\.WAD' "$LIMINE_CONF" > "$SYS_DIR/boot/limine/limine.conf"
fi
cp "${LIMINE_DIR}/limine-bios.sys" "$SYS_DIR/boot/limine/limine-bios.sys"

BAD=$(find "$SYS_DIR" -type f \( -iname 'wall.png' -o -iname '*.mp3' -o -iname '*.wav' -o -iname '*.ogg' -o -iname '*.flac' -o -iname '*.m4a' -o -iname '*.aac' -o -iname '*.opus' -o -iname '*.wma' -o -iname '*.mid' -o -iname '*.midi' \))
if [ -n "$BAD" ]; then
    echo "ERROR: Forbidden personal media found in USB staging dir: $BAD" >&2
    exit 1
fi

# Create P1 FAT32 (label BRUNOS_SYS).
P1_IMG="$WORK/p1.img"
truncate -s $((P1_SECS * 512)) "$P1_IMG"
mkfs.fat -F 32 -s 1 -n BRUNOS_SYS "$P1_IMG" >/dev/null
mmd -i "$P1_IMG" ::/boot ::/boot/limine
mcopy -i "$P1_IMG" "$SYS_DIR/boot/brunos64.elf" ::/boot/brunos64.elf
mcopy -i "$P1_IMG" "$SYS_DIR/boot/initrd.tar" ::/boot/initrd.tar
mcopy -i "$P1_IMG" "$SYS_DIR/boot/limine/limine.conf" ::/boot/limine/limine.conf
mcopy -i "$P1_IMG" "$SYS_DIR/boot/limine/limine-bios.sys" ::/boot/limine/limine-bios.sys
if [ -f "$SYS_DIR/DOOM.WAD" ]; then
    mcopy -i "$P1_IMG" "$SYS_DIR/DOOM.WAD" ::/DOOM.WAD
fi
fsck.fat -n "$P1_IMG" >/dev/null

# Create P2 FAT32 (label BRUNOS64).
P2_IMG="$WORK/p2.img"
truncate -s $((P2_SECS * 512)) "$P2_IMG"
mkfs.fat -F 32 -s 1 -n BRUNOS64 "$P2_IMG" >/dev/null
mmd -i "$P2_IMG" ::/Pictures ::/Music ::/Documents ::/System
fsck.fat -n "$P2_IMG" >/dev/null

# Assemble full 128 MiB MBR disk image.
mkdir -p "$(dirname "$OUT_IMG")"
rm -f "$OUT_IMG"
truncate -s $((TOTAL_MB * 1024 * 1024)) "$OUT_IMG"

sfdisk --quiet "$OUT_IMG" <<EOF
label: dos
start=${P1_START}, size=${P1_SECS}, type=0c, bootable
start=${P2_START}, size=${P2_SECS}, type=0c
EOF

dd if="$P1_IMG" of="$OUT_IMG" bs=512 seek="$P1_START" conv=notrunc status=none
dd if="$P2_IMG" of="$OUT_IMG" bs=512 seek="$P2_START" conv=notrunc status=none

"$LIMINE_TOOL" bios-install "$OUT_IMG"

python3 - "$OUT_IMG" <<'PY'
import sys
p = sys.argv[1]
with open(p, "rb") as f:
    mbr = f.read(512)
assert mbr[510:512] == b"\x55\xaa", "Missing MBR 0x55AA signature!"
assert mbr[446] == 0x80, f"P1 not active (0x{mbr[446]:02x})"
assert mbr[446 + 4] == 0x0c, f"P1 type mismatch (0x{mbr[446 + 4]:02x})"
assert mbr[446 + 16 + 4] == 0x0c, f"P2 type mismatch (0x{mbr[446 + 16 + 4]:02x})"
print(f"[OK] Dual-partition MBR verified on {p} (P1=BRUNOS_SYS active, P2=BRUNOS64)")
PY

echo ""
echo "====================================================================="
echo "  BrunOS dual-partition USB image ready: $OUT_IMG"
echo "    P1 (63 MiB, FAT32, BRUNOS_SYS) : bootloader + kernel + initrd"
echo "    P2 (64 MiB, FAT32, BRUNOS64)   : persistent /disk storage"
echo "  (wall.png and music files are NOT included.)"
echo ""
echo "  To write directly to a removable USB stick (safe interactive mode):"
echo "    sudo make usb DEVICE=/dev/sdX"
echo "  To update ONLY the OS/bootloader later (keeps all P2 data intact!):"
echo "    sudo make usb-update DEVICE=/dev/sdX"
echo "====================================================================="
