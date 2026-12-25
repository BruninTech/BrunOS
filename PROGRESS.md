# BrunOS 64 — Progress

## Current Status
- **Milestone 3 complete and verified** (booted on QEMU 11.1.4 SeaBIOS, 512 MB RAM).

## Working
- **Toolchain & Build System**
  - `Makefile` pinned to `/usr/bin/clang` (23.1.8) and `/usr/bin/ld.lld` (23.1.8), plus `nasm` (3.02).
  - Limine `v12.12.0` binary release extracted in `vendor/limine/`; host `limine` tool compiled with `CC=cc` for `bios-install`.
  - Official `kernel/include/limine.h` protocol header; `boot/limine.conf` using v12.x syntax (base revision 6).
  - `Makefile` targets: `make`, `make run`, `make debug`, `make test`, `make clean`.
  - `scripts/test_qemu.sh` defaults to `[OK] Milestone 3 complete` and supports custom markers/output paths.
- **Milestone 1 (Verified)**
  - Booted cleanly to x86_64 long mode via Legacy BIOS + Limine 12.12.0 (`protocol base rev 6`).
  - COM1 serial logging, dynamic framebuffer driver (`1024x768x32`, pitch `4096`), original 8×16 bitmap font, text console, `kprintf`, and `ksnprintf`.
- **Milestone 2 (Verified)**
  - 64-bit GDT + TSS (`IST1` 16 KiB stack for `#DF`, `gdt_set_rsp0()`).
  - 256-entry IDT with NASM ISR stub table and handler registration API (`idt_register_handler`).
  - Readable flat Windows 8.1 BSOD-styled panic screen with full register dump and decoded `#PF` flags (verified with both `#DE` and `#PF`).
- **Milestone 3 (Verified)**
  - MSR/CPUID helpers (`rdmsr`, `wrmsr`, `cpuid_has_apic`) in `kernel/include/arch/io.h`.
  - `ksnprintf` / `kvsnprintf` added by refactoring `kprintf.c` around a character sink.
  - 8259A dual PIC driver (`pic.c`): disables Local APIC (`IA32_APIC_BASE` `0x00000000fee00900 -> 0x00000000fee00100`) because Limine base rev 6 enables LAPIC with `LVT_LINT0` masked; remaps `IRQ 0-7 -> 32-39` and `IRQ 8-15 -> 40-47`; masks all IRQs initially; handles spurious `IRQ7` (no EOI) and `IRQ15` (master EOI only) via ISR checks with counters.
  - 8253/8254 PIT driver (`pit.c`) at 1000 Hz (Mode 2, divisor `1193`), 1 ms tick counter, `pit_uptime_ms()`, and `hlt`-based `pit_sleep_ms()`.
  - Live System Clock card on screen showing `HH:MM:SS.mmm`, total `ms`, `PIT Ticks`, and spurious IRQ7/IRQ15 counters.
  - Verified 10-second real-time comparison via two headless QEMU screenshots:
    - `t1`: `00:00:00.626` (`626 ms`, `626` ticks)
    - `t2`: `00:00:10.701` (`10701 ms`, `10701` ticks)
    - OS uptime delta: `10075 ms` vs host real elapsed: `10073 ms` (`+2 ms` drift, `0.02%`).

## Broken / Notes
- `DOOM.WAD` is present in the project root and excluded from git via `.gitignore`.

## Next
- **Milestone 4**: Physical memory manager, paging, kernel heap.
