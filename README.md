# BrunOS

**BrunOS** is a hobby x86_64 operating system written from scratch in freestanding C and NASM assembly, booting via Legacy BIOS with the [Limine](https://github.com/Limine-Bootloader/Limine) bootloader.

It features a double-buffered desktop compositor inspired by Windows 8.1, Ring 3 userspace apps, a custom shell (`brunsh`), persistent FAT32 storage, an AC97 audio mixer, an xHCI USB stack (with hubs, HID keyboards/mice, hotplug, and USB mass storage), and a native port of DOOM.

## Screenshots

| Desktop | Terminal & `fetch` |
| :---: | :---: |
| ![BrunOS Desktop](docs/screenshots/desktop.png) | ![BrunOS Terminal fetch](docs/screenshots/terminal_fetch.png) |
| **DOOM (2x scale window)** | **Music Player (AC97 audio)** |
| ![DOOM on BrunOS](docs/screenshots/doom.png) | ![BrunOS Music Player](docs/screenshots/music_player.png) |

## Features

- **Kernel & Boot:** 64-bit long mode via Legacy BIOS + Limine 12.12.0, COM1 serial logging, dynamic framebuffer resolution/pitch detection, GDT + TSS (with IST1 for `#DF`), IDT, 32 exception handlers with a readable panic screen, remapped 8259A PIC (spurious IRQ7/15 handled), 1000 Hz PIT clock, and CMOS RTC with configurable timezone (default UTC-3) and UTC/local-time mode.
- **Memory & Scheduling:** Bitmap physical memory manager (supports >4 GiB RAM), own 4-level W^X page tables (`CR0.WP=1`, `NX=on`, PAT write-combining framebuffer), coalescing kernel heap, preemptive round-robin scheduler (10 ms slice) with guarded kernel stacks, and full FPU/SSE `fxsave`/`fxrstor` context switching.
- **Userspace:** Ring 3 execution via `SYSCALL`/`SYSRET` (per-process address spaces, strict user pointer validation, crash isolation), ELF64 loader, pipes/mini-PTY, and a freestanding `libc` supporting `stdio`, `stdlib`, `string`, `math`, and window/audio syscalls.
- **Filesystems & Storage:** Unified VFS combining a read-only USTAR `initrd` (`/initrd`), writable RAMFS (`/`), and persistent FAT32 with Long File Names (`/disk`) over ATA/IDE PIO and USB Mass Storage. Write safety locks RW access strictly to volumes labeled `BRUNOS64`.
- **Shell (`brunsh`):** Runs in Ring 3 both in text mode and inside the GUI Terminal, with `help`, `ls`, `cd`, `pwd`, `cat`, `echo`, `env`, `export`, `unset`, `alias`, `unalias`, `history`, `mkdir`, `rm`, `cp`, `mv`, `clear`, `mem`, `fetch` (fastfetch-style with real detected info, `$USER@$HOST`, and active theme), `date`, `hwinfo`, `desktop`, `exit`, `reboot`, line editing, inline-quoted arguments, tab completion, `Ctrl+C`, and ABNT2 accent support. Supports environment variables (`$USER`, `$HOST`, `$HOME`, `$PWD`, `$PATH`, `$PS1`, `$?` with `$VAR`/`${VAR}` expansion), customizable `PS1` presets (`classic`, `minimal`, `timed`, `arrow`) and tokens (`%u` user, `%h` host, `%d` path, `%t` `HH:MM`, `%?` exit status) tinted to match the active theme, startup auto-run from `/disk/System/brunshrc` (with lockout safeguards ignoring `exit`/`reboot` and bad commands), and persistent bounded history at `/disk/System/history` (silent no-op in RAM-only mode).
- **GUI & Apps:** Double-buffered dirty-rect compositor with a crisp 12×19 arrow cursor, live **Themes** engine (**Dark**, **Light**, **Luna (XP)**, and **Custom** with RGB sliders & hex readout persisted to `/disk/System/theme.cfg`, with RAM-only fallback), adaptive bottom-right `"BrunOS"` watermark, draggable/minimizable/closable windows, taskbar with live clock + **Calendar popup** (spelled-out Gregorian date, `<`/`>` month navigation, today accent highlight, and `Date & Time Settings` button; closes on `Esc` or click-outside) and layout indicator, 2-column Start menu (with per-app swatch colors matching desktop icons) and 2-column desktop icons (fitting cleanly at both `1024×768` and `800×600`), 2-item desktop right-click menu (**Theme Settings**, **Control Panel**), single-instance enforcement for utility/settings apps (`Control Panel`, `Theme Settings`, `Date & Time Settings`, `Hardware Info`, `Input Diagnostics`, `About BrunOS`), `Alt+Tab` window switcher overlay, and force-close for unresponsive apps. Includes:
  - **Terminal** (runs `brunsh` over pipes with 200-line scrollback)
  - **File Manager** (browse, create, rename, delete with confirm, refresh, open text files in Editor and images in Image Viewer)
  - **Text Editor** (open, save, unsaved-changes prompt, blinking cursor with arrow & click navigation, `Ctrl+N`/`O`/`S`/`A`)
  - **Calculator** (`Calc` — mouse & keyboard, main + numpad, `%`, `+/-`, `sqrt`, graceful div-by-zero/overflow)
  - **Paint** (Pencil, Eraser, Line, Rect, FRect, Circle, iterative Fill, Picker, brush sizes, 16-color palette + RGB mixer, 5-level Undo, open PNG/JPEG/BMP, buffered 64 KiB 24-bit BMP save)
  - **Task Manager** (`TaskMgr` — live CPU % bar + sparkline graph, RAM/uptime/window counts, `SYS_PROC_LIST`, safe `End Task`)
  - **Image Viewer** (PNG/JPEG/BMP via `stb_image`, prev/next, Fit/1:1/zoom/pan, corrupt-file guard, Set as Wallpaper)
  - **Minesweeper** (Beginner/Intermediate/Expert, safe first click, flood-fill, flags, chord-click, timer)
  - **Snake** (Arrow/WASD, turn queue, Pause, speed choice, persistent best score, **Walls ON / OFF wrap toggle**)
  - **Music Player** (WAV and MP3 via `minimp3`, seek, playlist, volume, keyboard controls, plays while minimized)
  - **DOOM Launcher & DOOM** (1x/2x/3x scale windows, full press/release controls, 35 tics/s, SFX, persistent saves/config)
  - **Theme Settings** (Dark, Light, Luna XP, Custom + RGB color picker & live miniature preview, plus solid colors & PNG/JPEG/BMP cover-crop wallpaper browser/cache via `stb_image`)
  - **Control Panel** (central launcher for **Theme Settings**, **Date & Time Settings**, **Hardware Info**, **Input Diagnostics**, and **About BrunOS**)
  - **Date & Time Settings**, **Hardware Info**, **Input Diagnostics**, and **About BrunOS** (with **Shortcuts** reference)

## Keyboard Shortcuts

| Scope | Shortcut | Action |
| --- | --- | --- |
| **Global** | `Alt+Tab` / `Alt+Shift+Tab` | Cycle open windows with switcher overlay (un-minimizes selected) |
| **Global** | `Alt+F4` | Close focused window (force-closes hung windows on 2nd press) |
| **Global** | `Super` / `Win` (tap) | Toggle Start Menu |
| **Global** | `Esc` | Close open Start Menu / context menu |
| **Global** | `Ctrl+Alt+T` | Open a new Terminal |
| **Global** | `Alt+F1` | Switch to text-mode `brunsh` |
| **Global** | `F2` | Toggle ABNT2 / US keyboard layout |
| **Text Editor** | `Ctrl+N` / `Ctrl+O` / `Ctrl+S` | New / Open / Save (respects unsaved-changes prompt) |
| **Text Editor** | `Ctrl+A` | Select all |
| **File Manager** | `Enter` / `Backspace` | Open selected / go to parent folder |
| **File Manager** | `F5` / `Delete` | Refresh directory / delete selected (with confirm bar) |
| **Music Player** | `Space` | Play / Pause |
| **Music Player** | `Left` / `Right` | Seek −5 s / +5 s |
| **Music Player** | `Up` / `Down` | Volume +10% / −10% |
| **Music Player** | `N` / `P` (or `Ctrl+Right`/`Left`) | Next / Previous track |
| **Paint** | `Ctrl+Z` / `Ctrl+O` / `Ctrl+S` | Undo / Open / Save BMP |
| **Task Manager** | `F5` / `Delete` | Refresh / End selected user task |
| **Image Viewer** | `Left` / `Right`, `+`/`-`, `F`, `1`, `Ctrl+O` | Prev/Next, Zoom, Fit, 1:1, Open |
| **Minesweeper** | `1`/`2`/`3`, `R` | Difficulty / New Game |
| **Snake** | Arrows/`WASD`, `B`, `Space`/`P`, `R` | Move, toggle Walls/Wrap, Pause, Restart |
- **Audio:** AC97 driver with a multi-client kernel mixer and userspace audio API.
- **Input & USB:** Brazilian ABNT2 (default, with dead keys & accents) and US (`F2` toggle) keyboard layouts; hardened PS/2 touchpad driver with AUX-only reset (`0xD4 0xFF`), Synaptics/Elantech/ALPS vendor detection, and broken-packet quarantine; xHCI USB stack with BIOS handoff, Intel port routing, external hubs, multi-device HID keyboards/mice with hotplug, and USB Mass Storage (BOT/SCSI).

## Dependencies (Fedora)

Install all required build, disk-image, and testing packages in one command:

```bash
sudo dnf install clang lld nasm xorriso mtools dosfstools parted util-linux qemu-system-x86 socat python3 python3-pillow git make
```

## Building & Running in QEMU

### Supply your own `DOOM.WAD`

`DOOM.WAD` is **not** included in this repository. Before building the ISO, place your own `DOOM.WAD` (for example, the shareware `DOOM1.WAD` renamed to `DOOM.WAD`, or a registered copy) in the project root.

### Common targets

```bash
make                        # Build bootable ISO (build/brunos64.iso)
make run                    # Boot in QEMU (KVM auto-detected, falls back to TCG)
make debug                  # Boot in QEMU paused with GDB stub (-s -S)
make test                   # Run the full 17-suite automated test harness
make add-music SONGS="path/to/song_or_folder"  # Copy songs to /disk/Music safely
make grow-disk SIZE=2G      # Grow brunos64-disk.img (backs up old image first)
make clean                  # Remove build/ artifacts and logs
```

`make run` creates `brunos64-disk.img` only if it does not already exist and never overwrites it. If a `wall.png` file is placed in the project root, it is copied into `/disk/Pictures/wall.png` without overwriting existing files (not required to build).

## Booting on a Real PC from USB

BrunOS boots on real Legacy BIOS/CSM PCs from a dual-partition USB stick:
- **P1 (`BRUNOS_SYS`, FAT32, active):** Limine bootloader, kernel, and `initrd`
- **P2 (`BRUNOS64`, FAT32):** Persistent `/disk` storage

> **WARNING: `sudo make usb DEVICE=/dev/sdX` completely erases the target drive!**
> Double-check the device path (e.g. with `lsblk`) before confirming. The script only accepts removable USB drives, prints the model and size, and requires typing `YES` before partitioning.

```bash
# First-time setup (ERASES /dev/sdX!)
sudo make usb DEVICE=/dev/sdX

# Build a dual-partition raw USB image without touching a physical drive
make usb

# Update only the OS/bootloader later (keeps all P2 data intact!)
sudo make usb-update DEVICE=/dev/sdX
```

**Disk write safety:** BrunOS never writes to disks that do not carry the `BRUNOS64` FAT32 volume label. If no `BRUNOS64` volume is found, it runs cleanly in RAM-only mode. Boot **Safe Mode** from the Limine menu to skip disk, audio, and USB takeover (keeping BIOS legacy USB keyboard emulation active).

## Real Hardware Limits

- **Boot mode:** Legacy BIOS / CSM only (no UEFI boot yet).
- **USB:** xHCI only (tested on real Intel Haswell-ULT `8086:9C31` hardware with BIOS handoff and Intel port routing). EHCI, UHCI, and OHCI controllers are not implemented.
- **Storage:** ATA/IDE PIO and USB Mass Storage (no AHCI/SATA or NVMe yet).
- **Audio:** AC97 (QEMU); Intel HD Audio is not implemented yet.
- **Graphics:** Linear framebuffer only (no GPU acceleration).
- **Multicore:** Detects real logical CPU count via CPUID, but scheduling runs on a single core.
- **Networking:** No Ethernet or Wi-Fi stack yet.
- **Touchpads:** Hardened against broken/6-byte vendor packets; some laptops may still emit proprietary modes requiring vendor-specific absolute decoders. Use **Input Diagnostics** (boot entry or **Control Panel**) to inspect raw PS/2 bytes.

## License & Third-Party Software

BrunOS is licensed under the **GNU General Public License v2.0** — see [LICENSE](LICENSE).

| Component | Path | License |
| --- | --- | --- |
| **Limine** (bootloader) | `vendor/limine/` | BSD-2-Clause ([`LICENSE`](vendor/limine/LICENSE), [`3RDPARTY.md`](vendor/limine/3RDPARTY.md)) |
| **doomgeneric** (DOOM engine) | `vendor/doomgeneric/` | GPL-2.0 ([`LICENSE`](vendor/doomgeneric/LICENSE)) |
| **stb_image** (PNG/JPEG/BMP decoder) | `vendor/stb/stb_image.h` | MIT / Public Domain (Unlicense) |
| **minimp3** (MP3 decoder) | `vendor/minimp3/minimp3.h` | CC0 1.0 Public Domain |

## Credits

BrunOS was vibecoded using **Claude Sonnet 5.6 (Medium strength)** to refine prompts and **Gemini 4 Neon (High)** inside **Google Antigravity** to do the coding.
