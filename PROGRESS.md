# BrunOS 64 — Progress

## Current Status
- **ABNT2 full layout & dead keys complete and verified.**
- **Milestone 6 complete and verified** (booted and tested on QEMU 11.1.4 SeaBIOS, 512 MB RAM).

## Working
- **Toolchain & Build System**
  - `Makefile` pinned to `/usr/bin/clang` (23.1.8) and `/usr/bin/ld.lld` (23.1.8), plus `nasm` (3.02).
  - Limine `v12.12.0` binary release extracted in `vendor/limine/`; host `limine` tool compiled with `CC=cc` for `bios-install`.
  - `scripts/test_qemu.sh` defaults to `[OK] Milestone 6 complete` and verifies scheduler startup plus ABNT2/US keyboard (`ç`, dead keys `áàãâü`, `0x73`, `0x7E`, extended keys) and PS/2 mouse events via QEMU monitor.
- **Milestones 1–4 (Verified)**
  - Higher-half long mode boot (Limine 12.12.0, base rev 6), COM1 serial, dynamic framebuffer (`1024x768x32`, pitch `4096`), 8×16 bitmap font, console, `kprintf`/`ksnprintf`.
  - 64-bit GDT + TSS (`IST1` `#DF` stack, `gdt_set_rsp0`), 256-entry IDT, NASM ISR stubs, Windows 8.1 BSOD-styled panic screen.
  - Remapped 8259A PIC (disables LAPIC for legacy routing, spurious IRQ7/IRQ15 handling), 1000 Hz PIT millisecond clock.
  - Bitmap PMM, own 4-level W^X page tables (`CR0.WP=1`, `NX=on`, empty leaf PT reclamation, per-process space API), coalescing kernel heap (`PMM`/`Heap`/`VMM` stress tests + `.text` write-protection `#PF` verified).
- **Milestone 5 + Full ABNT2 (Verified)**
  - i8042 PS/2 controller + keyboard (IRQ1) + mouse (IRQ12) using fixed-size static ring buffers (no heap/drawing/serial in IRQs).
  - Full press & release reporting including extended keys (`RCTRL`, `ALTGR`, arrows, etc.) and modifiers.
  - Switchable **ABNT2** (default) and **US** layouts (`F2` or button).
  - Full ABNT2 support: `ç`/`Ç`, extra `/ ? °` key (`0x73`), numpad `.` (`0x7E`) and `,` (`0x53`), plus dead keys `´` `` ` `` `~` `^` `¨` composing `á à ã â ü` and all Latin-1 accented vowels (`ÀÁÂÃÄ Ç ÈÉÊË ÌÍÎÏ Ñ ÒÓÔÕÖ ÙÚÛÜ` + lowercase + `¨ ° ´`) with matching glyphs in `font8x16.c` and UTF-8 serial logging.
  - Verified live typing output: `ola ç;/ áàãâü /?. ;/:?` + mouse move/clicks (`L=1 M=1 R=1`).
- **Milestone 6 (Verified)**
  - **Preemption Safety**: Added IRQ-saving spinlock (`kernel/include/arch/spinlock.h`) protecting PMM, VMM, heap, serial, console, and `kprintf` (strict `Heap -> VMM -> PMM` lock order, no recursion, force-unlock on panic).
  - **Preemptive Timer Hook**: `pic_irq_dispatch()` sends EOI on IRQ 0 *before* invoking `sched_tick()`.
  - **Guarded Kernel Stacks & Limine Stack Abandoned**: Pre-allocated `KSTACK_REGION_BASE` (`0xffffd00000000000`, PML4 index 416) PDPT shared across address spaces. Each thread gets a 5-page slot (1 unmapped guard page + 16 KiB RW+NX stack). `sched_start()` switches permanently onto the `init` thread's guarded stack (`RSP=0xffffd00000009e70`).
  - **Scheduler (`kernel/src/proc/sched.c` + `context.asm`)**: Round-robin preemptive scheduler (10 ms slice), `idle` thread (reaps dead threads & `hlt`s), `thread_create`, `thread_yield`, `thread_sleep_ms`, `thread_exit`, `thread_join`, `sched_reap_zombies`, and `gdt_set_rsp0()` update on every context switch.
  - **Multi-Thread Stress Test (`sched_test.c`)**:
    - 6 concurrent threads (`cpu0`, `cpu1` pure CPU-bound; `mem0`, `mem1` 300 rounds each of random `kmalloc` + `pmm_alloc_page` with byte verification; `slp0`, `slp1` timed sleepers).
    - Results: `6 threads joined & reaped (6 reaped, 59 switches, 9 preempts)`.
    - Memory restored identically: `heap used=192->192 B, free=261856->261856 B, PMM free=130273->130273 pages`.
    - Active thread & stack slot counts returned to `2` (`idle` + `init`).

## Broken / Notes
- `DOOM.WAD` is present in the project root and excluded from git via `.gitignore`.

## Next
- **Milestone 7**: Ring 3 userspace, syscalls, ELF loader, a small libc for user programs, and FPU/SSE state saving on context switch.
