# BrunOS 64 — Progress

## Current Status
- **Milestone 4 complete and verified** (booted on QEMU 11.1.4 SeaBIOS, 512 MB RAM).

## Working
- **Toolchain & Build System**
  - `Makefile` pinned to `/usr/bin/clang` (23.1.8) and `/usr/bin/ld.lld` (23.1.8), plus `nasm` (3.02).
  - Limine `v12.12.0` binary release extracted in `vendor/limine/`; host `limine` tool compiled with `CC=cc` for `bios-install`.
  - `scripts/test_qemu.sh` defaults to `[OK] Milestone 4 complete`.
- **Milestones 1–3 (Verified)**
  - Legacy BIOS + Limine 12.12.0 (base rev 6) higher-half long mode boot, COM1 serial, dynamic framebuffer (`1024x768x32`, pitch `4096`), original 8×16 bitmap font, console, `kprintf`/`ksnprintf`.
  - 64-bit GDT + TSS (`IST1` `#DF` stack, `gdt_set_rsp0`), 256-entry IDT, NASM ISR stubs, Windows 8.1 BSOD-styled panic screen.
  - Remapped 8259A PIC (disables LAPIC for legacy routing under Limine base rev 6, spurious IRQ7/IRQ15 handling), 1000 Hz PIT millisecond clock (verified `10075 ms` OS vs `10073 ms` real wall-clock over 10s).
- **Milestone 4 (Verified)**
  - Linker script exports 4 KiB page-aligned boundaries (`__limine_reqs_*`, `__text_*`, `__rodata_*`, `__data_*`).
  - **PMM (`pmm.c`)**: Next-fit bitmap allocator over strictly `LIMINE_MEMMAP_USABLE` pages (`>= 0x1000`). Leaves bootloader-reclaimable memory, kernel/modules, ACPI, framebuffer, and reserved regions marked used. Detects double-free and invalid frees. (`130655` usable pages / `510 MiB`, `15 KiB` bitmap).
  - **VMM (`vmm.c`)**: Builds and switches to BrunOS 64's own 4-level page tables (`CR3=0x000000000007e000`, `CR0.WP=1`, hardware `NX=on`).
    - HHDM maps usable, bootloader-reclaimable, executable/modules, ACPI, reserved-mapped, and full framebuffer (`RW, NX`).
    - Kernel ELF sections mapped with strict W^X: `.limine_requests` (`RW, NX`), `.text` (`RX`), `.rodata` (`RO, NX`), `.data`/`.bss` (`RW, NX`).
    - Pre-allocates kernel heap PDPT (PML4 index 384, `0xffffc00000000000`) so future process address spaces created with `vmm_create_space()` automatically share dynamic kernel heap growth.
    - Reclaims empty leaf PT pages on `vmm_unmap_page()` (with CR3 flush) so heap grow/shrink across 2 MiB boundaries returns 100% of PMM pages.
    - Full per-process address space API: `vmm_create_space`, `vmm_destroy_space`, `vmm_switch_space`, `vmm_map_page`, `vmm_unmap_page`, `vmm_virt_to_phys`.
  - **Kernel Heap (`heap.c`)**: Coalescing doubly-linked allocator at `0xffffc00000000000` (`256 KiB` initial), 16-byte aligned, magic headers (`double-free`/corruption checks), overflow-checked `kcalloc`, `krealloc`, dynamic grow (`64 KiB` min), and trailing page unmap/shrink back to PMM.
  - **Stress & Protection Tests (All Passed)**:
    - PMM: `4000` ops (`2065` alloc, `2065` free, peak `149` pages), full-page 64-bit pattern check, `free=130319->130319 pages`.
    - Heap: `5000` ops (`2310` alloc, `511` realloc, `2310` free, sizes `1 B..24 KiB`, peak `2440 KiB`), byte-level verification, `free=262112->262112 B`, `used=0 B`, `PMM free=130319->130319 pages`.
    - VMM space isolation: created, mapped user page, confirmed invisible to kernel space and kernel text visible in user space, destroyed, `PMM free=130319->130319 pages`.
    - Kernel `.text` write-protection test: writing to `kmain` (`0xffffffff800041e0`) triggered `#PF` (`Error Code 0x0000000000000003`: `Protection violation, Write, Supervisor`, `CR0=0x0000000080010011`, `CR3=0x000000000007e000`). Trigger removed before final commit.

## Broken / Notes
- `DOOM.WAD` is present in the project root and excluded from git via `.gitignore`.

## Next
- **Milestone 5**: PS/2 keyboard and mouse, with both key press AND release events.
