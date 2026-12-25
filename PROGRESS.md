# BrunOS 64 — Progress

## Current Status
- **Milestone 2 complete and verified** (booted on QEMU 11.1.4 SeaBIOS, 512 MB RAM).

## Working
- **Toolchain & Build System**
  - `Makefile` pinned to `/usr/bin/clang` (23.1.8) and `/usr/bin/ld.lld` (23.1.8), plus `nasm` (3.02).
  - Limine `v12.12.0` binary release extracted in `vendor/limine/`; host `limine` tool compiled with `CC=cc` for `bios-install`.
  - Official `kernel/include/limine.h` protocol header; `boot/limine.conf` using v12.x syntax (base revision 6).
  - `Makefile` targets: `make`, `make run`, `make debug`, `make test`, `make clean`.
  - `scripts/test_qemu.sh` accepts optional expected serial marker and screenshot path arguments.
- **Milestone 1 (Verified)**
  - Booted cleanly to x86_64 long mode via Legacy BIOS + Limine 12.12.0 (`protocol base rev 6`).
  - COM1 (`0x3F8`, 115200 8N1) serial logging, dynamic framebuffer driver (`1024x768x32`, pitch `4096`), original 8×16 bitmap font, text console, and `kprintf`.
  - Re-verified with `make clean && make test` after pinning `/usr/bin/clang` and `/usr/bin/ld.lld`.
- **Milestone 2 (Verified)**
  - 64-bit GDT (`0x00` null, `0x08` kernel code, `0x10` kernel data, `0x18` user data, `0x20` user code, `0x28` TSS descriptor) + 64-bit TSS with 16 KiB `IST1` stack for `#DF` and `gdt_set_rsp0()`.
  - NASM reload helpers (`gdt_load`, `tss_load`) and 256-vector ISR stub table (`isr_stubs.asm`, proper error-code handling, 16-byte stack alignment, `iretq`).
  - 256-entry IDT with handler registration API (`idt_register_handler`) and dispatch (`isr_dispatch`).
  - Readable flat Windows 8.1 BSOD-styled kernel panic screen (`#005A9E` background) with full GPR (`RAX`–`R15`), interrupt frame (`RIP`, `RFLAGS`, `CS`, `SS`), control registers (`CR0`, `CR2`, `CR3`, `CR4`), and decoded `#PF` flags logged to both framebuffer and serial.
  - Verified panic screen with both divide-by-zero (`#DE`, vector 0) and page fault (`#PF`, vector 14, `CR2 = 0x00000000deadbeef`, `Non-present page, Write, Supervisor`), visually inspected screenshots, then removed the test triggers.
  - Clean rebuild and boot verified (`make clean && make test` -> `[OK] Milestone 2 complete`).

## Broken / Notes
- `DOOM.WAD` is present in the project root and excluded from git via `.gitignore`.

## Next
- **Milestone 3**: Interrupts and timer (PIC + PIT first), millisecond clock.
