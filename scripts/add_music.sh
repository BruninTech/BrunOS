#!/usr/bin/env bash
# Copy music files (.mp3, .wav) from the host into /disk/Music without erasing existing files.
set -euo pipefail

if [[ $# -lt 1 ]]; then
    echo "Usage: $0 <file-or-dir>..." >&2
    exit 1
fi

DISK="${DISK_IMG:-brunos64-disk.img}"
./scripts/ensure_disk.sh "$DISK"
mmd -D s -i "$DISK" "::/Music" >/dev/null 2>&1 || true

copied=0
copy_one() {
    local f="$1"
    local base
    base=$(basename "$f")
    case "${base,,}" in
        *.mp3|*.wav)
            echo "Copying ${f} -> /disk/Music/${base}"
            mcopy -o -i "$DISK" "$f" "::/Music/${base}"
            copied=$((copied + 1))
            ;;
        *)
            echo "Skipping unsupported file: ${f}"
            ;;
    esac
}

for arg in "$@"; do
    if [[ -d "$arg" ]]; then
        while IFS= read -r -d '' f; do
            copy_one "$f"
        done < <(find "$arg" -type f \( -iname '*.mp3' -o -iname '*.wav' \) -print0 | sort -z)
    elif [[ -f "$arg" ]]; then
        copy_one "$arg"
    else
        echo "WARNING: Not found: ${arg}" >&2
    fi
done

echo "=== /disk/Music (${copied} file(s) copied) ==="
mdir -i "$DISK" "::/Music"
