#!/usr/bin/env bash
set -euo pipefail

GUI_ISO="${1:-build/brunos64.iso}"
SHELL_ISO="${2:-build/brunos64-shell.iso}"
SERIAL_LOG="serial.log"
MON_SOCK="/tmp/brunos-mon.sock"
AUDIO_DISK="build/test-audio-disk.img"
ASSET_DIR="build/test_audio_assets"
MIX_WAV="build/test_mix.wav"
MD_WAV="build/test_music_doom.wav"
ARTIFACT_DIR="/home/brunintech/.gemini/antigravity/brain/938495b8-571b-4960-b30b-3f5abbe5c260"

if [[ ! -f "$GUI_ISO" || ! -f "$SHELL_ISO" ]]; then
    echo "ERROR: Missing ISO(s). Run 'make' first." >&2
    exit 1
fi

if [[ -z "${QEMU_ACCEL:-}" ]]; then
    if [[ -r /dev/kvm && -w /dev/kvm ]]; then
        QEMU_ACCEL="-accel kvm -cpu host"
    else
        QEMU_ACCEL="-accel tcg"
    fi
fi

QEMU_PID=""
cleanup() {
    if [[ -n "$QEMU_PID" ]] && kill -0 "$QEMU_PID" 2>/dev/null; then
        if [[ -S "$MON_SOCK" ]]; then
            echo "quit" | socat - "UNIX-CONNECT:${MON_SOCK}" >/dev/null 2>&1 || true
        fi
        for _ in $(seq 1 20); do
            if ! kill -0 "$QEMU_PID" 2>/dev/null; then break; fi
            sleep 0.1
        done
        kill -9 "$QEMU_PID" 2>/dev/null || true
    fi
    if [[ -n "$QEMU_PID" ]]; then
        wait "$QEMU_PID" 2>/dev/null || true
        QEMU_PID=""
    fi
    rm -f "$MON_SOCK"
}
trap cleanup EXIT

CUR_X=512
CUR_Y=384

mon_cmd() {
    echo "$1" | socat - "UNIX-CONNECT:${MON_SOCK}" >/dev/null 2>&1 || true
    sleep 0.06
}

move_to() {
    local tx="$1" ty="$2"
    while (( CUR_X != tx || CUR_Y != ty )); do
        local dx=$((tx - CUR_X))
        local dy=$((ty - CUR_Y))
        if (( dx > 80 )); then dx=80; fi
        if (( dx < -80 )); then dx=-80; fi
        if (( dy > 80 )); then dy=80; fi
        if (( dy < -80 )); then dy=-80; fi
        mon_cmd "mouse_move ${dx} ${dy}"
        CUR_X=$((CUR_X + dx))
        CUR_Y=$((CUR_Y + dy))
    done
    sleep 0.05
}

click_at() {
    move_to "$1" "$2"
    mon_cmd "mouse_button 1"
    sleep 0.06
    mon_cmd "mouse_button 0"
    sleep 0.12
}

send_cmd() {
    local s="$1"
    local i ch
    for (( i=0; i<${#s}; i++ )); do
        ch="${s:$i:1}"
        case "$ch" in
            ' ') mon_cmd "sendkey spc" ;;
            '_') mon_cmd "sendkey shift-minus" ;;
            '-') mon_cmd "sendkey minus" ;;
            *)   mon_cmd "sendkey ${ch}" ;;
        esac
    done
    mon_cmd "sendkey ret"
    sleep 0.2
}

wait_for_log() {
    local pat="$1"
    local timeout_sec="${2:-20}"
    local max_ticks=$((timeout_sec * 10))
    local elapsed=0
    while (( elapsed < max_ticks )); do
        if [[ -f "$SERIAL_LOG" ]] && grep -qF "$pat" "$SERIAL_LOG"; then
            return 0
        fi
        sleep 0.1
        elapsed=$((elapsed + 1))
    done
    echo "ERROR: Timed out waiting for '${pat}' in ${SERIAL_LOG}" >&2
    if [[ -f "$SERIAL_LOG" ]]; then tail -n 35 "$SERIAL_LOG" >&2; fi
    return 1
}

screendump_png() {
    local ppm="$1" png="$2"
    rm -f "$ppm" "$png"
    echo "screendump ${ppm}" | socat - "UNIX-CONNECT:${MON_SOCK}" >/dev/null 2>&1 || true
    local prev=-1 cur=0
    for _ in $(seq 1 20); do
        if [[ -f "$ppm" ]]; then
            cur=$(stat -c%s "$ppm" 2>/dev/null || echo 0)
            if (( cur > 0 && cur == prev )); then break; fi
            prev=$cur
        fi
        sleep 0.1
    done
    if command -v magick >/dev/null 2>&1; then magick "$ppm" "$png"; else convert "$ppm" "$png"; fi
}

verify_zero_leaks() {
    local memline
    memline=$(grep -F "[GUI] Memory check: wins=0" "$SERIAL_LOG" | tail -n 1)
    python3 - "$memline" <<'PYEOF'
import re, sys
line = sys.argv[1]
m = re.search(r"pmm=(\d+)/(\d+) heap_used=(\d+)/(\d+) heap_free=(\d+)/(\d+) open_files=(\d+)", line)
if not m:
    sys.exit(f"ERROR: Could not parse memory line: {line}")
pmm_a, pmm_b, hu_a, hu_b, hf_a, hf_b, of = map(int, m.groups())
if (pmm_a != pmm_b) or (hu_a != hu_b) or (hf_a != hf_b) or (of != 0):
    sys.exit(f"ERROR: Leak detected! {line}")
print(f"PASS: Exact zero leaks verified ({line})")
PYEOF
}

rm -rf "$ASSET_DIR" "$AUDIO_DISK" "$MIX_WAV" "$MD_WAV" build/audio_*.ppm build/audio_*.png
mkdir -p build "$ASSET_DIR"

echo "=== Stage 1: Kernel mixer (440 Hz 44.1kHz mono + 660 Hz 48kHz stereo) ==="
rm -f "$SERIAL_LOG" "$MON_SOCK"
# shellcheck disable=SC2086
qemu-system-x86_64 \
    $QEMU_ACCEL -m 512M -cdrom "$SHELL_ISO" -boot d \
    -audiodev "wav,id=audio0,path=${MIX_WAV},out.frequency=48000,out.channels=2,out.format=s16" \
    -device AC97,audiodev=audio0 \
    -display none -serial "file:${SERIAL_LOG}" \
    -monitor "unix:${MON_SOCK},server,nowait" \
    -no-reboot -no-shutdown &
QEMU_PID=$!

wait_for_log "[OK] AC97 audio ready"
wait_for_log "brunsh:/$"
sleep 0.4
send_cmd "audio_mix_test"
wait_for_log "[AUDIO MIX] Done." 20
sleep 0.25
cleanup

python3 - "$MIX_WAV" <<'PYEOF'
import math, struct, sys

path = sys.argv[1]
sr, ch = 48000, 2
with open(path, "rb") as f:
    hdr = f.read(44)
    if hdr[:4] != b"RIFF" or hdr[8:12] != b"WAVE":
        sys.exit(f"ERROR: Not a WAV file: {path}")
    raw = f.read()
n = len(raw) // (ch * 2)
samples = struct.unpack(f"<{n * ch}h", raw[:n * ch * 2])
mono = [(samples[i * ch] + samples[i * ch + (1 if ch > 1 else 0)]) * 0.5 for i in range(n)]

# Compute RMS in 30 ms slices
win = int(sr * 0.03)
rms = []
for off in range(0, n - win, win):
    seg = mono[off:off + win]
    rms.append(math.sqrt(sum(x * x for x in seg) / len(seg)))

active = [i for i, r in enumerate(rms) if r > 2500.0]
if len(active) < 35:
    sys.exit(f"ERROR: Active audio too short ({len(active)} slices of 30 ms, max_rms={max(rms) if rms else 0:.1f})")

first, last = active[0], active[-1]
inner = rms[first + 2:last - 1]
min_inner = min(inner)
if min_inner < 2000.0:
    sys.exit(f"ERROR: Dropout/stutter detected in mixer WAV! min_inner_rms={min_inner:.1f}")

# Goertzel energy check on middle 0.5s
start_s = (first + 5) * win
length_s = int(sr * 0.5)
seg = mono[start_s:start_s + length_s]
def goertzel(sig, freq, rate):
    omega = 2.0 * math.pi * freq / rate
    coeff = 2.0 * math.cos(omega)
    s1 = s2 = 0.0
    for x in sig:
        s0 = x + coeff * s1 - s2
        s2 = s1
        s1 = s0
    power = s1 * s1 + s2 * s2 - coeff * s1 * s2
    return math.sqrt(max(0.0, power)) / len(sig)

e440 = goertzel(seg, 440.0, sr)
e660 = goertzel(seg, 660.0, sr)
e990 = goertzel(seg, 990.0, sr)
print(f"Mixer WAV: sr={sr} ch={ch} frames={n} active_ms={(last-first)*30} "
      f"min_rms={min_inner:.0f} E440={e440:.0f} E660={e660:.0f} E990={e990:.0f}")
if e440 < 2000 or e660 < 2000 or e990 > e440 * 0.15:
    sys.exit("ERROR: Expected strong simultaneous 440 Hz and 660 Hz tones!")
print("PASS: Multi-stream kernel mixer verified with zero stutter!")
PYEOF

echo "=== Stage 2: add_music.sh non-overwrite check + Music Player WAV/MP3/minimize + DOOM SFX ==="
python3 - "$ASSET_DIR" <<'PYEOF'
import math, os, struct, sys, wave
d = sys.argv[1]
def make_wav(path, freq, dur=2.5, sr=44100):
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(sr)
        frames = int(sr * dur)
        data = bytearray()
        for i in range(frames):
            v = int(math.sin(2.0 * math.pi * freq * i / sr) * 18000)
            data += struct.pack("<h", v)
        w.writeframes(bytes(data))
make_wav(os.path.join(d, "track1_c5.wav"), 523.25, 2.5, 44100)
make_wav(os.path.join(d, "track2_g5_src.wav"), 783.99, 2.5, 44100)
PYEOF
ffmpeg -y -loglevel error -i "${ASSET_DIR}/track2_g5_src.wav" -codec:a libmp3lame -b:a 128k "${ASSET_DIR}/track2_g5.mp3"

WALL_SRC="/nonexistent-wall.png" DISK_SIZE="64M" ./scripts/ensure_disk.sh "$AUDIO_DISK"
printf "preserve-me\n" > "${ASSET_DIR}/keep.txt"
mmd -i "$AUDIO_DISK" ::/Notes >/dev/null 2>&1 || true
mcopy -o -i "$AUDIO_DISK" "${ASSET_DIR}/keep.txt" ::/Notes/keep.txt

DISK_IMG="$AUDIO_DISK" WALL_SRC="/nonexistent-wall.png" ./scripts/add_music.sh \
    "${ASSET_DIR}/track1_c5.wav" "${ASSET_DIR}/track2_g5.mp3"

mcopy -o -i "$AUDIO_DISK" ::/Notes/keep.txt "${ASSET_DIR}/keep_out.txt"
cmp "${ASSET_DIR}/keep.txt" "${ASSET_DIR}/keep_out.txt"
echo "PASS: add_music.sh copied WAV + MP3 without erasing existing files"

rm -f "$SERIAL_LOG" "$MON_SOCK"
CUR_X=512
CUR_Y=384
# shellcheck disable=SC2086
qemu-system-x86_64 \
    $QEMU_ACCEL -m 512M -cdrom "$GUI_ISO" \
    -drive "file=${AUDIO_DISK},format=raw,if=ide,index=0,media=disk" \
    -audiodev "wav,id=audio0,path=${MD_WAV},out.frequency=48000,out.channels=2,out.format=s16" \
    -device AC97,audiodev=audio0 \
    -boot d -display none -serial "file:${SERIAL_LOG}" \
    -monitor "unix:${MON_SOCK},server,nowait" \
    -no-reboot -no-shutdown &
QEMU_PID=$!

wait_for_log "[OK] AC97 audio ready"
wait_for_log "[BrunOS 64] Booting into GUI desktop"
sleep 0.25

# Open Music Player (desktop icon 5: 56, 490)
click_at 56 490
click_at 56 490
wait_for_log "'Music Player'"
sleep 0.25

# Start track1_c5.wav via Play button (client 148,188 -> screen 391,362)
click_at 391 362
sleep 0.4
screendump_png build/audio_music_player.ppm build/audio_music_player.png

# Minimize Music Player (window frame top-left=242,145, width=542 -> '-' btn at ~743,160)
click_at 743 160
sleep 0.2
screendump_png build/audio_music_minimized.ppm build/audio_music_minimized.png

# Keep playing while minimized for 1.1s!
sleep 1.1

# Restore from taskbar tab (approx x=160, y=748)
click_at 160 748
sleep 0.2

# Click Next -> track2_g5.mp3 (client 242,188 -> screen 485,362)
click_at 485 362
sleep 1.6

# Close Music Player ('X' btn at ~770,160)
click_at 770 160
wait_for_log "[GUI] Window destroyed id=1"
wait_for_log "[GUI] Memory check: wins=0"
verify_zero_leaks

# Now test DOOM SFX (launcher -> 2x -> Play -> New Game -> fire pistol twice)
click_at 56 404
click_at 56 404
wait_for_log "'DOOM Launcher'"
sleep 0.2

# Launch DOOM (Play button at client 120,341; launcher centered at 282,161 -> screen 403,531)
click_at 403 531
wait_for_log "[DOOM SFX] Initialized" 20
sleep 1.2

# Enter New Game E1M1
mon_cmd "sendkey ret"; sleep 0.25
mon_cmd "sendkey ret"; sleep 0.25
mon_cmd "sendkey ret"; sleep 0.25
mon_cmd "sendkey ret"; sleep 0.7

# Fire pistol twice!
mon_cmd "sendkey ctrl"; sleep 0.25; mon_cmd "sendkey ctrl"; sleep 0.5
mon_cmd "sendkey ctrl"; sleep 0.25; mon_cmd "sendkey ctrl"; sleep 0.5
screendump_png build/audio_doom_sfx.ppm build/audio_doom_sfx.png

# Close DOOM ('X' at 820,166) and Launcher ('X' at 730,176)
click_at 820 166
wait_for_log "[GUI] Window destroyed id=3"
click_at 730 176
wait_for_log "[GUI] Window destroyed id=2"
wait_for_log "[GUI] Memory check: wins=0"
verify_zero_leaks
cleanup

python3 - "$MD_WAV" <<'PYEOF'
import math, struct, sys

path = sys.argv[1]
sr, ch = 48000, 2
with open(path, "rb") as f:
    hdr = f.read(44)
    if hdr[:4] != b"RIFF" or hdr[8:12] != b"WAVE":
        sys.exit(f"ERROR: Not a WAV file: {path}")
    raw = f.read()
n = len(raw) // (ch * 2)
samples = struct.unpack(f"<{n * ch}h", raw[:n * ch * 2])
mono = [(samples[i * ch] + samples[i * ch + (1 if ch > 1 else 0)]) * 0.5 for i in range(n)]

win = int(sr * 0.1) # 100 ms windows
def goertzel(sig, freq, rate):
    omega = 2.0 * math.pi * freq / rate
    coeff = 2.0 * math.cos(omega)
    s1 = s2 = 0.0
    for x in sig:
        s0 = x + coeff * s1 - s2
        s2 = s1
        s1 = s0
    power = s1 * s1 + s2 * s2 - coeff * s1 * s2
    return math.sqrt(max(0.0, power)) / len(sig)

c5_windows = 0
g5_windows = 0
last_g5 = -1
other_after_g5 = 0

for idx, off in enumerate(range(0, n - win, win)):
    seg = mono[off:off + win]
    rms = math.sqrt(sum(x * x for x in seg) / len(seg))
    if rms < 300.0:
        continue
    e_c5 = goertzel(seg, 523.25, sr)
    e_g5 = goertzel(seg, 783.99, sr)
    if e_c5 > 2000.0 and e_c5 > e_g5 * 2.0:
        c5_windows += 1
    elif e_g5 > 2000.0 and e_g5 > e_c5 * 2.0:
        g5_windows += 1
        last_g5 = idx
    elif last_g5 >= 0 and idx > last_g5 + 2 and rms > 600.0:
        other_after_g5 += 1

print(f"Music+DOOM WAV: sr={sr} frames={n} ({n/sr:.2f}s) "
      f"C5_WAV_win={c5_windows} G5_MP3_win={g5_windows} DOOM_SFX_win={other_after_g5}")
if c5_windows < 8:
    sys.exit("ERROR: Expected >= 800 ms of 523 Hz WAV playback (including while minimized)!")
if g5_windows < 8:
    sys.exit("ERROR: Expected >= 800 ms of 784 Hz MP3 playback (minimp3)!")
if other_after_g5 < 2:
    sys.exit("ERROR: Expected DOOM pistol SFX audio after MP3 playback!")
print("PASS: WAV (minimized), MP3 (minimp3), and DOOM SFX verified in recorded WAV!")
PYEOF

echo "=== Stage 3: Verify host fsck.fat ==="
fsck.fat -n -v "$AUDIO_DISK"

echo "=== Stage 4: Verify clean boot with -audiodev none ==="
rm -f "$SERIAL_LOG" "$MON_SOCK"
# shellcheck disable=SC2086
qemu-system-x86_64 \
    $QEMU_ACCEL -m 512M -cdrom "$GUI_ISO" -boot d \
    -audiodev none,id=audio0 -device AC97,audiodev=audio0 \
    -display none -serial "file:${SERIAL_LOG}" \
    -monitor "unix:${MON_SOCK},server,nowait" \
    -no-reboot -no-shutdown &
QEMU_PID=$!
wait_for_log "[BrunOS 64] Booting into GUI desktop"
cleanup

mkdir -p "$ARTIFACT_DIR"
cp build/audio_music_player.png build/audio_music_minimized.png build/audio_doom_sfx.png "$ARTIFACT_DIR/"
rm -rf "$ASSET_DIR" "$AUDIO_DISK"
echo "PASS: Full audio test suite succeeded."
