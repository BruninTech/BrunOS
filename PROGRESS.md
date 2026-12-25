# BrunOS 64 — Progress

## Current Status
- **Milestone 1 complete and verified** (booted on QEMU 11.1.4 SeaBIOS, 512 MB RAM).

## Working
- **Toolchain & Build System**
  - `clang` + `ld.lld` targeting `x86_64-elf` (freestanding, `-mno-red-zone`, `-mno-sse/-mmx/-80387`, `-mcmodel=kernel`).
  - Limine `v12.12.0` binary release extracted in `vendor/limine/`; host `limine` tool compiled with `CC=cc` for `bios-install`.
  - Official `kernel/include/limine.h` protocol header; `boot/limine.conf` using v12.x syntax (base revision 6).
  - `Makefile` targets: `make`, `make run`, `make debug`, `make test`, `make clean`.
  - `scripts/test_qemu.sh` runs QEMU headless with `-display none -serial file:serial.log -monitor unix:/tmp/brunos-mon.sock,server,nowait`, captures `screendump`, converts to `build/screen.png`, and checks the expected serial marker.
- **Milestone 1 (Verified)**
  - Booted cleanly to x86_64 long mode via Legacy BIOS + Limine 12.12.0 (`protocol base rev 6`).
  - COM1 (`0x3F8`, 115200 8N1) serial logging working and verified in `serial.log`.
  - Framebuffer driver reads dynamic resolution/pitch/bpp/masks from Limine (`1024x768x32`, pitch `4096`, `R(8@16) G(8@8) B(8@0)`, addr `0xffff8000fd000000`).
  - Flat Windows 8.1-inspired dark slate clear, top blue header bar, and original 4-tile geometric logo verified visually in `build/screen.png`.
  - Original from-scratch 8x16 bitmap font (`0x20`-`0x7E`), text console with scrolling, and `kprintf` verified visually and on serial.
  - Memory map reported `17 entries, 522784 KiB (510 MiB) usable RAM` and HHDM offset `0xffff800000000000`.

## Broken / Notes
- `nasm` is not yet installed on the host. It is not needed for Milestone 1, but must be installed before Milestone 2 (for ISR stubs and GDT/TSS reload helpers).
  - Install command: `sudo dnf install -y clang lld nasm xorriso qemu-system-x86 socat gdb make gcc git curl tar ImageMagick`
- Note: `~/.local/opt/llvm-mingw/bin` is ahead of `/usr/bin` in `PATH`, so the `Makefile` compiles the host `limine` binary explicitly with `CC=cc`.
- `DOOM.WAD` is present in the project root and excluded from git via `.gitignore`.

## Next
- **Milestone 2**: GDT, IDT, exception handlers with a readable panic screen (register dump).
