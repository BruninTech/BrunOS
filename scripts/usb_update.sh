#!/usr/bin/env bash
set -euo pipefail

# Safely update ONLY the system partition (P1: BRUNOS_SYS) and Limine BIOS
# bootloader on an existing BrunOS USB stick. NEVER touches P2 (BRUNOS64)!
#
# Usage:
#   sudo make usb-update DEVICE=/dev/sdX
#   ./scripts/usb_update.sh --image-file build/test-usb-stick.img  (for automated QEMU tests ONLY)

KERNEL_ELF="${KERNEL_ELF:-build/brunos64.elf}"
INITRD_TAR="${INITRD_TAR:-build/initrd.tar}"
DOOM_WAD="${DOOM_WAD:-DOOM.WAD}"
LIMINE_DIR="${LIMINE_DIR:-vendor/limine}"
LIMINE_TOOL="${LIMINE_TOOL:-${LIMINE_DIR}/limine}"
LIMINE_CONF="${LIMINE_CONF:-boot/limine-usb.conf}"

for req in "$KERNEL_ELF" "$INITRD_TAR" "$LIMINE_TOOL" "$LIMINE_CONF" "${LIMINE_DIR}/limine-bios.sys"; do
    if [ ! -f "$req" ]; then
        echo "ERROR: Required build artifact missing: $req" >&2
        exit 1
    fi
done

if [ "${1:-}" = "--image-file" ]; then
    IMG="${2:-}"
    if [ -z "$IMG" ] || [ ! -f "$IMG" ]; then
        echo "ERROR: --image-file requires an existing image file path." >&2
        exit 1
    fi
    case "$IMG" in
        build/*) ;;
        *)
            echo "ERROR: --image-file is restricted to images under build/." >&2
            exit 1
            ;;
    esac
    # Read P1 start/size and P2 label via Python MBR parser.
    INFO="$(python3 - "$IMG" <<'PY'
import struct, sys
p = sys.argv[1]
with open(p, "rb") as f:
    mbr = f.read(512)
    assert mbr[510:512] == b"\x55\xaa", "Missing MBR 0x55AA"
    p1_lba, p1_sec = struct.unpack("<II", mbr[446+8:446+16])
    p2_lba, p2_sec = struct.unpack("<II", mbr[446+16+8:446+16+16])
    assert p1_lba > 0 and p1_sec > 0, "Missing P1"
    assert p2_lba > 0 and p2_sec > 0, "Missing P2"
    print(f"{p1_lba} {p1_sec} {p2_lba} {p2_sec}")
PY
)"
    read -r P1_START P1_SECS P2_START P2_SECS <<< "$INFO"

    WORK="$(mktemp -d)"
    trap 'rm -rf "$WORK"' EXIT
    P1_IMG="$WORK/p1.img"
    dd if="$IMG" of="$P1_IMG" bs=512 skip="$P1_START" count="$P1_SECS" status=none

    LBL1="$(mlabel -i "$P1_IMG" -s :: 2>/dev/null || true)"
    if ! echo "$LBL1" | grep -qi "BRUNOS_SYS"; then
        echo "ERROR: Partition 1 is not labeled BRUNOS_SYS (got: $LBL1)" >&2
        exit 1
    fi

    # Update ONLY P1 files and write P1 back (never touch P2 sectors!).
    mcopy -o -i "$P1_IMG" "$KERNEL_ELF" ::/boot/brunos64.elf
    mcopy -o -i "$P1_IMG" "$INITRD_TAR" ::/boot/initrd.tar
    if [ -f "$DOOM_WAD" ]; then
        mcopy -o -i "$P1_IMG" "$DOOM_WAD" ::/DOOM.WAD
        mcopy -o -i "$P1_IMG" "$LIMINE_CONF" ::/boot/limine/limine.conf
    else
        grep -v 'DOOM\.WAD' "$LIMINE_CONF" > "$WORK/limine.conf"
        mcopy -o -i "$P1_IMG" "$WORK/limine.conf" ::/boot/limine/limine.conf
    fi
    mcopy -o -i "$P1_IMG" "${LIMINE_DIR}/limine-bios.sys" ::/boot/limine/limine-bios.sys
    fsck.fat -n "$P1_IMG" >/dev/null

    dd if="$P1_IMG" of="$IMG" bs=512 seek="$P1_START" conv=notrunc status=none
    "$LIMINE_TOOL" bios-install "$IMG"
    echo "[OK] Updated P1 (BRUNOS_SYS) and Limine on $IMG (P2 untouched)."
    exit 0
fi

# Real block device path: enforce ALL safety checks.
DEVICE="${1:-}"
if [ -z "$DEVICE" ]; then
    echo "Usage: sudo make usb-update DEVICE=/dev/sdX" >&2
    exit 1
fi

if [ "$(id -u)" -ne 0 ]; then
    echo "ERROR: Must be run as root (use: sudo make usb-update DEVICE=${DEVICE})." >&2
    exit 1
fi

REAL_DEV="$(readlink -f "$DEVICE")"
if [ ! -b "$REAL_DEV" ]; then
    echo "ERROR: '$DEVICE' ($REAL_DEV) is not a block device." >&2
    exit 1
fi

DEV_TYPE="$(lsblk -dn -o TYPE "$REAL_DEV")"
if [ "$DEV_TYPE" != "disk" ]; then
    echo "ERROR: Refusing '$REAL_DEV' — expected a whole disk (got TYPE='${DEV_TYPE}')." >&2
    exit 1
fi

ROOT_SRC="$(findmnt -n -o SOURCE / || true)"
ROOT_PKNAME="$(lsblk -dn -o PKNAME "$ROOT_SRC" 2>/dev/null || true)"
DEV_NAME="$(basename "$REAL_DEV")"
if [ -n "$ROOT_PKNAME" ] && [ "$ROOT_PKNAME" = "$DEV_NAME" ]; then
    echo "ERROR: Refusing '$REAL_DEV' — this disk contains your root filesystem (/)!" >&2
    exit 1
fi

REMOVABLE="0"
if [ -r "/sys/block/${DEV_NAME}/removable" ]; then
    REMOVABLE="$(cat "/sys/block/${DEV_NAME}/removable")"
fi
TRAN="$(lsblk -dn -o TRAN "$REAL_DEV" 2>/dev/null || true)"
if [ "$REMOVABLE" != "1" ] && [ "$TRAN" != "usb" ]; then
    echo "ERROR: Refusing '$REAL_DEV' — NOT a removable/USB drive (removable=${REMOVABLE}, tran='${TRAN}')." >&2
    exit 1
fi

P1="$(lsblk -ln -o PATH "$REAL_DEV" | sed -n '2p')"
P2="$(lsblk -ln -o PATH "$REAL_DEV" | sed -n '3p')"
if [ -z "$P1" ] || [ -z "$P2" ] || [ ! -b "$P1" ] || [ ! -b "$P2" ]; then
    echo "ERROR: '$REAL_DEV' does not have the expected 2-partition BrunOS USB layout." >&2
    exit 1
fi

LBL1="$(lsblk -dn -o LABEL "$P1" 2>/dev/null || true)"
LBL2="$(lsblk -dn -o LABEL "$P2" 2>/dev/null || true)"
if [ "$LBL1" != "BRUNOS_SYS" ] || [ "$LBL2" != "BRUNOS64" ]; then
    echo "ERROR: Refusing '$REAL_DEV' — expected P1=BRUNOS_SYS and P2=BRUNOS64 (got P1='${LBL1}', P2='${LBL2}')." >&2
    exit 1
fi

VENDOR="$(lsblk -dn -o VENDOR "$REAL_DEV" 2>/dev/null | xargs || true)"
MODEL="$(lsblk -dn -o MODEL "$REAL_DEV" 2>/dev/null | xargs || true)"
SIZE="$(lsblk -dn -o SIZE "$REAL_DEV" 2>/dev/null | xargs || true)"

echo "====================================================================="
echo "  BrunOS USB Update (System Partition Only)"
echo "    Device : $REAL_DEV (${VENDOR:-?} ${MODEL:-?}, ${SIZE:-?})"
echo "    P1     : $P1 (BRUNOS_SYS) -> WILL BE UPDATED"
echo "    P2     : $P2 (BRUNOS64)   -> WILL NOT BE TOUCHED"
echo "====================================================================="
read -r -p "Type YES (all caps) to update system partition on ${REAL_DEV}: " CONFIRM
if [ "$CONFIRM" != "YES" ]; then
    echo "Aborted. Nothing was modified."
    exit 1
fi

if findmnt -n "$P1" >/dev/null 2>&1; then
    umount "$P1"
fi

MNT="$(mktemp -d)"
cleanup() {
    if findmnt -n "$MNT" >/dev/null 2>&1; then
        umount "$MNT" || true
    fi
    rm -rf "$MNT"
}
trap cleanup EXIT

mount "$P1" "$MNT"
mkdir -p "$MNT/boot/limine"
cp "$KERNEL_ELF" "$MNT/boot/brunos64.elf"
cp "$INITRD_TAR" "$MNT/boot/initrd.tar"
if [ -f "$DOOM_WAD" ]; then
    cp "$DOOM_WAD" "$MNT/DOOM.WAD"
    cp "$LIMINE_CONF" "$MNT/boot/limine/limine.conf"
else
    grep -v 'DOOM\.WAD' "$LIMINE_CONF" > "$MNT/boot/limine/limine.conf"
fi
cp "${LIMINE_DIR}/limine-bios.sys" "$MNT/boot/limine/limine-bios.sys"
sync
umount "$MNT"

"$LIMINE_TOOL" bios-install "$REAL_DEV"
sync
echo "[OK] System partition & Limine updated on ${REAL_DEV}. P2 (BRUNOS64) was untouched!"
