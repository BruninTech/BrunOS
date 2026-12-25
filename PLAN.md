# BrunOS 64 — Architecture & Plan

## Overview
BrunOS 64 is a hobby x86_64 operating system written from scratch in freestanding C (with NASM assembly only where required), booting on Legacy BIOS via Limine (`v12.12.0`, Limine boot protocol).

## Hard Rules
- No Linux, BSD, Darwin, or other existing kernel code.
- Kernel written in freestanding C (`clang` + `ld.lld` targeting `x86_64-elf`), NASM only where needed.
- Legacy BIOS boot using Limine (`limine.conf` v12.x syntax).
- Allowed third-party code: Limine bootloader (`vendor/limine/`) and `doomgeneric` (for Milestone 12).
- Bootable ISO tested on `qemu-system-x86_64` (default SeaBIOS) with 512 MB RAM.
- `DOOM.WAD` lives in the project root and is never committed to git.
- Flat, clean GUI inspired by the Windows 8.1 desktop (original icons & logo), reading real resolution and pitch from the bootloader (targeting `1024x768x32`).

## Fedora Host Dependencies
```bash
sudo dnf install -y clang lld nasm xorriso qemu-system-x86 socat gdb make gcc git curl tar ImageMagick
```

## Folder Layout
```text
BrunOS64/
├── PLAN.md
├── PROGRESS.md
├── Makefile
├── boot/
│   └── limine.conf
├── docs/
│   └── DOOM.md                 # Created before Milestone 12
├── kernel/
│   ├── linker.ld
│   ├── include/
│   │   ├── limine.h            # Official Limine protocol header
│   │   ├── arch/               # I/O ports, GDT, IDT, TSS, paging helpers
│   │   ├── drivers/            # Serial, framebuffer, console, PIC, PIT, PS/2
│   │   ├── lib/                # string, font8x16, kprintf
│   │   ├── mm/                 # PMM, VMM/paging, kernel heap
│   │   ├── proc/               # Scheduler, threads, userspace, syscalls, ELF
│   │   └── fs/                 # Initrd, writable RAM filesystem
│   └── src/
│       ├── main.c
│       ├── arch/
│       ├── drivers/
│       ├── lib/
│       ├── mm/
│       ├── proc/
│       └── fs/
├── user/                       # Ring 3 libc, brunsh, GUI apps, DOOM port
├── scripts/
│   └── test_qemu.sh
└── vendor/
    └── limine/                 # Limine v12.12.0 binary release + host tool
```

## Milestones Roadmap
1. Boot to long mode, serial logging, clear the framebuffer, print text.
2. GDT, IDT, exception handlers with a readable panic screen (register dump).
3. Interrupts and timer (PIC + PIT first), millisecond clock.
4. Physical memory manager, paging, kernel heap.
5. PS/2 keyboard and mouse, with both key press AND release events.
6. Preemptive scheduler and kernel threads.
7. Ring 3 userspace, syscalls, ELF loader, small libc, FPU/SSE context switching.
8. Read-only initrd filesystem, then a simple writable RAM filesystem.
9. Text shell `brunsh` (`help`, `ls`, `cat`, `mem`, `fetch`, `reboot`).
10. Double-buffered GUI compositor, bitmap font, cursor, draggable windows, taskbar, start menu.
11. Userspace GUI apps: terminal (`brunsh`), file manager, text editor, About window.
12. `doomgeneric` port as a ring 3 GUI app + DOOM launcher app (after `docs/DOOM.md` research).
