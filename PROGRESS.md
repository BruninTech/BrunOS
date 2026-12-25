# BrunOS 64 — Progress

## Current Status
- **Milestone 7 complete and verified** (booted and tested on QEMU 11.1.4 SeaBIOS, 512 MB RAM).

## Working
- **Toolchain & Build System**
  - `Makefile` pinned to `/usr/bin/clang` (23.1.8) and `/usr/bin/ld.lld` (23.1.8), plus `nasm` (3.02).
  - Builds both the freestanding kernel (`-mno-sse/-mmx/-80387`) and Ring 3 user programs (`-msse -msse2`) + small `user/libc`.
  - `scripts/test_qemu.sh` defaults to `[OK] Milestone 7 complete` and validates all 6 Ring 3 test ELFs plus ABNT2/US keyboard and mouse regression checks.
- **Milestones 1–6 (Verified)**
  - Legacy BIOS + Limine 12.12.0 (base rev 6), COM1 serial, dynamic framebuffer (`1024x768x32`), 8×16 font (ASCII + Latin-1 accented glyphs), console, `kprintf`/`ksnprintf`.
  - 64-bit GDT + TSS (`0x08`/`0x10`/`0x18`/`0x20`/`0x28`, `IST1` for `#DF`), 256-entry IDT, NASM ISR stubs, BSOD panic screen.
  - Remapped 8259A PIC (disables LAPIC for legacy routing, spurious IRQ7/IRQ15 handling), 1000 Hz PIT millisecond clock.
  - Bitmap PMM, own 4-level W^X page tables (`CR0.WP=1`, `NX=on`, empty leaf PT reclamation, per-process address space API), coalescing kernel heap.
  - Full PS/2 keyboard (ABNT2 default with `ç`/`Ç`, `0x73`, `0x7E`, dead keys `´` `` ` `` `~` `^` `¨`, US toggle via `F2`) and mouse (12×19 arrow cursor, dark/light pad contrast, static IRQ queues).
  - Preemptive round-robin scheduler (10 ms slice) with guarded kernel stacks (`KSTACK_REGION_BASE`), `idle` thread, sleep/yield/exit/join/reap, and preemption-safe spinlocks across PMM/VMM/heap/console.
- **Milestone 7 (Verified)**
  - **FPU/SSE (`fpu.c`)**: Enables `OSFXSR` + `OSXMMEXCPT`, clears `EM`/`TS`, sets `MP`, initializes `MXCSR=0x1F80`, saves/restores full 512-byte `fxsave`/`fxrstor` state per thread on every context switch (TCB offset 0, 16-byte aligned).
  - **VMM User Pointer Validation (`vmm.c`)**: Added `vmm_check_user_page()` and `vmm_validate_user_range()` enforcing `USER_ADDR_LIMIT`, overflow safety, `PRESENT | USER` across all paging levels, and `WRITABLE` when writing.
  - **`SYSCALL`/`SYSRET` (`syscall_entry.asm`, `syscall.c`)**: `_Static_assert`-verified GDT order (`STAR` = `0x0010_0008_0000_0000`), `IA32_FMASK=0x4700`, immediate `swapgs` restore on entry (safe under preemption), canonical lower-half RIP & RSP validation rejecting bad return targets before `o64 sysret`, sanitized `RFLAGS`, and `sys_write` chunked copy after range validation.
    - Syscalls: `SYS_EXIT`, `SYS_WRITE`, `SYS_YIELD`, `SYS_SLEEP_MS`, `SYS_UPTIME_MS`, `SYS_GETPID`, `SYS_SBRK`.
  - **User Exception Isolation (`idt.c`, `panic.c`)**: Exceptions with `(CS & 3) == 3` log `[USER CRASH]` and terminate the offending process without panicking the kernel.
  - **ELF64 Loader (`elf.c`)**: Validates header/segments, maps `PT_LOAD` with W^X in a fresh `vmm_space`, maps 64 KiB user stack with guard page below it, sets up `brk` for `sbrk`/`malloc`.
  - **Userspace `libc` (`user/libc/`)**: `crt0.asm`, `string.c`, `stdio.c` (with `%f` float formatting), `stdlib.c` (`malloc`/`calloc`/`realloc`/`free` over `sys_sbrk`), `unistd.c`.
  - **All 6 Ring 3 Test Programs Passed (`make clean && make test`)**:
    - `hello.elf` (`pid=8`, exit `0`): `Hello from Ring 3 userspace! (heap=0x0000000010000018)`
    - `float_a.elf` (`pid=9`, exit `0`, concurrent): `pi=3.141592 (err=0.000000) check=124.456788`
    - `float_b.elf` (`pid=10`, exit `0`, concurrent): `e=2.718281 (err=0.000000) acc=-882.654320 s=1.000000`
    - `crash_div0.elf` (`pid=11`, exit `-128`): killed cleanly by `#0 (#DE - Divide Error)` at `RIP=0x40003b`
    - `crash_kmem.elf` (`pid=12`, exit `-142`): killed cleanly by `#14 (#PF - Page Fault)` at `RIP=0x400038 err=0x7 CR2=0xffffffff80000000`
    - `bad_syscall.elf` (`pid=13`, exit `0`): all 5 invalid pointers (kernel addr, non-canonical limit, overflow range, unmapped page, `NULL`) rejected with `-EFAULT`
    - Memory restored identically after all 6 exited and were reaped: `heap used=1312->1312 B, free=260736->260736 B, PMM free=130171->130171 pages` (`Thr 2`, `Reap 12`).

## Broken / Notes
- `DOOM.WAD` is present in the project root and excluded from git via `.gitignore`.

## Next
- **Milestone 8**: Read-only initrd filesystem, then a simple writable RAM filesystem.
