#!/usr/bin/env bash
set -euo pipefail

# Safely partition, format, and install BrunOS onto a REAL removable USB flash drive:
#   P1 (63 MiB, FAT32, active, label BRUNOS_SYS): kernel, initrd, DOOM.WAD (optional), limine
#   P2 (remaining space, FAT32, label BRUNOS64): persistent /disk data partition
#
# Safety guards:
#   - Must run as root
#   - Target must be a whole block device (NOT a partition, NOT root disk)
#   - Target MUST be removable (sysfs removable==1) OR USB transport (lsblk TRAN==usb)
#   - Shows device, vendor/model, size, and existing partitions
#   - Requires typing exact YES (all caps) before making any change

DEVICE="${1:-}"
if [ -z "$DEVICE" ]; then
    echo "Usage: sudo make usb DEVICE=/dev/sdX" >&2
    exit 1
fi

if [ "$(id -u)" -ne 0 ]; then
    echo "ERROR: Must be run as root (use: sudo make usb DEVICE=${DEVICE})." >&2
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

# Never allow writing to the disk hosting /.
ROOT_SRC="$(findmnt -n -o SOURCE / || true)"
ROOT_PKNAME="$(lsblk -dn -o PKNAME "$ROOT_SRC" 2>/dev/null || true)"
DEV_NAME="$(basename "$REAL_DEV")"
if [ -n "$ROOT_PKNAME" ] && [ "$ROOT_PKNAME" = "$DEV_NAME" ]; then
    echo "ERROR: Refusing '$REAL_DEV' — this disk contains your root filesystem (/)!" >&2
    exit 1
fi

# Require removable==1 OR TRAN==usb.
REMOVABLE="0"
if [ -r "/sys/block/${DEV_NAME}/removable" ]; then
    REMOVABLE="$(cat "/sys/block/${DEV_NAME}/removable")"
fi
TRAN="$(lsblk -dn -o TRAN "$REAL_DEV" 2>/dev/null || true)"
if [ "$REMOVABLE" != "1" ] && [ "$TRAN" != "usb" ]; then
    echo "ERROR: Refusing '$REAL_DEV' — NOT a removable/USB drive (removable=${REMOVABLE}, tran='${TRAN}')." >&2
    exit 1
fi

KERNEL_ELF="${KERNEL_ELF:-build/brunos64.elf}"
INITRD_TAR="${INITRD_TAR:-build/initrd.tar}"
DOOM_WAD="${DOOM_WAD:-DOOM.WAD}"
LIMINE_DIR="${LIMINE_DIR:-vendor/limine}"
LIMINE_TOOL="${LIMINE_TOOL:-${LIMINE_DIR}/limine}"
LIMINE_CONF="${LIMINE_CONF:-boot/limine-usb.conf}"

for req in "$KERNEL_ELF" "$INITRD_TAR" "$LIMINE_TOOL" "$LIMINE_CONF" "${LIMINE_DIR}/limine-bios.sys"; do
    if [ ! -f "$req" ]; then
        echo "ERROR: Required build artifact missing: $req. Run 'make' first (as your normal user)." >&2
        exit 1
    fi
done

VENDOR="$(lsblk -dn -o VENDOR "$REAL_DEV" 2>/dev/null | xargs || true)"
MODEL="$(lsblk -dn -o MODEL "$REAL_DEV" 2>/dev/null | xargs || true)"
SIZE="$(lsblk -dn -o SIZE "$REAL_DEV" 2>/dev/null | xargs || true)"

echo "====================================================================="
echo "  WARNING: THIS WILL COMPLETELY ERASE THE FOLLOWING USB DRIVE!"
echo "    Device    : $REAL_DEV"
echo "    Model     : ${VENDOR:-?} ${MODEL:-?}"
echo "    Size      : ${SIZE:-?}"
echo "    Transport : ${TRAN:-?} (removable=${REMOVABLE})"
echo ""
echo "  Existing layout:"
lsblk -o NAME,SIZE,FSTYPE,LABEL,MOUNTPOINTS "$REAL_DEV"
echo ""
echo "  New layout:"
echo "    P1 (63 MiB, FAT32, BRUNOS_SYS) : BrunOS system + Limine bootloader"
echo "    P2 (rest,   FAT32, BRUNOS64)   : persistent /disk storage"
echo "====================================================================="
read -r -p "Type YES (all caps) to erase and create BrunOS USB on ${REAL_DEV}: " CONFIRM
if [ "$CONFIRM" != "YES" ]; then
    echo "Aborted. Nothing was modified."
    exit 1
fi

# Unmount any mounted partitions on target device.
for part in $(lsblk -ln -o PATH "$REAL_DEV" | tail -n +2); do
    if findmnt -n "$part" >/dev/null 2>&1; then
        echo "Unmounting $part..."
        umount "$part"
    fi
done

echo "Wiping partition signatures on ${REAL_DEV}..."
wipefs -a "$REAL_DEV" >/dev/null 2>&1 || true
dd if=/dev/zero of="$REAL_DEV" bs=1M count=2 status=none

echo "Creating MBR partitions (P1=63 MiB BRUNOS_SYS, P2=rest BRUNOS64)..."
sfdisk --quiet "$REAL_DEV" <<'EOF'
label: dos
start=2048, size=129024, type=0c, bootable
start=131072, type=0c
EOF

partprobe "$REAL_DEV" >/dev/null 2>&1 || true
udevadm settle >/dev/null 2>&1 || sleep 1

P1="$(lsblk -ln -o PATH "$REAL_DEV" | sed -n '2p')"
P2="$(lsblk -ln -o PATH "$REAL_DEV" | sed -n '3p')"
if [ -z "$P1" ] || [ -z "$P2" ] || [ ! -b "$P1" ] || [ ! -b "$P2" ]; then
    echo "ERROR: Could not locate created partitions on $REAL_DEV." >&2
    exit 1
fi

echo "Formatting ${P1} (BRUNOS_SYS) and ${P2} (BRUNOS64)..."
mkfs.fat -F 32 -s 1 -n BRUNOS_SYS "$P1" >/dev/null
mkfs.fat -F 32 -n BRUNOS64 "$P2" >/dev/null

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

# Create empty standard folders on P2.
mount "$P2" "$MNT"
mkdir -p "$MNT/Pictures" "$MNT/Music" "$MNT/Documents" "$MNT/System"
sync
umount "$MNT"

echo "Installing Limine Legacy BIOS bootloader to ${REAL_DEV}..."
"$LIMINE_TOOL" bios-install "$REAL_DEV"
sync

echo "[OK] BrunOS USB stick ready on ${REAL_DEV}!"
echo "     To update OS/bootloader later without touching your data:"
echo "       sudo make usb-update DEVICE=${REAL_DEV}"
