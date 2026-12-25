# BrunOS 64 — Progress

## Current Status
- **Milestone 8 complete and verified** (booted and tested on QEMU 11.1.4 SeaBIOS, 512 MB RAM).

## Working
- **Toolchain & Build System**
  - `Makefile` pinned to `/usr/bin/clang` (23.1.8) and `/usr/bin/ld.lld` (23.1.8), plus `nasm` (3.02).
  - Builds kernel, small `user/libc`, all 9 Ring 3 test ELFs, and packs `initrd/` + ELFs into `build/initrd.tar` (POSIX USTAR).
  - Fails clearly if `DOOM.WAD` is missing from project root; copies `DOOM.WAD` into the ISO as a separate Limine module (`boot():/DOOM.WAD`) without ever committing it to git.
  - `scripts/test_qemu.sh` defaults to `[OK] Milestone 8 complete` and validates keyboard/mouse, Ring 3 tests, VFS tests, and byte-for-byte `DOOM.WAD` verification against the host file.
- **Milestones 1–7 (Verified)**
  - Legacy BIOS + Limine 12.12.0 (base rev 6), COM1 serial, dynamic framebuffer (`1024x768x32`), 8×16 font (ASCII + Latin-1 accented glyphs), console, `kprintf`/`ksnprintf`.
  - 64-bit GDT + TSS (`0x08`/`0x10`/`0x18`/`0x20`/`0x28`, `IST1` for `#DF`), 256-entry IDT, NASM ISR stubs, BSOD panic screen.
  - Remapped 8259A PIC (disables LAPIC for legacy routing, spurious IRQ7/IRQ15 handling), 1000 Hz PIT millisecond clock.
  - Bitmap PMM, own 4-level W^X page tables (`CR0.WP=1`, `NX=on`, empty leaf PT reclamation, per-process address space API), coalescing kernel heap.
  - Full PS/2 keyboard (ABNT2 default with `ç`/`Ç`, `0x73`, `0x7E`, dead keys `´` `` ` `` `~` `^` `¨`, US toggle via `F2`) and mouse (12×19 arrow cursor, dark/light pad contrast, static IRQ queues).
  - Preemptive round-robin scheduler (10 ms slice) with guarded kernel stacks (`KSTACK_REGION_BASE`), `idle` thread, sleep/yield/exit/join/reap, preemption-safe spinlocks.
  - FPU/SSE (`fxsave`/`fxrstor`), `SYSCALL`/`SYSRET` with canonical target check and user pointer validation, Ring 3 exception isolation, ELF64 loader, userspace `libc`.
- **Milestone 8 (Verified)**
  - **Unified VFS (`kernel/include/fs/vfs.h`, `kernel/src/fs/vfs.c`)**:
    - Mount layout: `/` → writable **RAMFS** (`/initrd` mountpoint pre-created & protected), `/initrd` → read-only **initrd** (USTAR tar + zero-copy `DOOM.WAD` exposed at `/initrd/DOOM.WAD`).
    - Path normalization (`//`, `.`, `..`, trailing slash enforcement, length limits), cross-mount rename rejection (`-EXDEV`), read-only protection (`-EROFS`), mountpoint protection (`-EBUSY`/`-EEXIST`).
    - Strict lock ordering (`VFS → Heap → VMM → PMM`), active open file tracking (`vfs_open_file_count()`).
  - **Read-Only Initrd (`initrd.h`/`initrd.c`)**: Parses POSIX USTAR headers zero-copy in place from the Limine module buffer and exposes `DOOM.WAD` (11,159,840 bytes) zero-copy at `/initrd/DOOM.WAD`.
  - **Writable RAMFS (`ramfs.h`/`ramfs.c`)**: Dynamic refcounted tree supporting `O_CREAT`, `O_TRUNC`, `O_APPEND`, `read`, `write` (with zero-filled seek-past-EOF growth), `seek`, `stat`, `readdir`, `mkdir`, `unlink` (`-ENOTEMPTY` on non-empty dir, deferred free if unlinked while open), and `rename`.
  - **Per-Process FDs & Auto-Close (`sched.h`/`sched.c`)**: Inline `fds[32]` table per thread (`0..2` reserved for serial stdin/stdout/stderr, `3..31` for VFS). `thread_exit_with_status()` calls `vfs_close_all()` before acquiring `g_sched_lock`, covering both normal exit and crashes (`#DE`/`#PF`/bad `SYSRET`).
  - **Process Spawn & Wait (`context.asm`, `elf.c`, `crt0.asm`, `sched.c`)**:
    - `process_spawn_path()` loads and executes ELFs from any VFS path with `argc`/`argv` placed on the 16-byte-aligned user stack.
    - `crt0.asm` preserves `rdi` (`argc`) and `rsi` (`argv`) with `and rsp, -16` alignment.
    - `thread_join_status()` rejects `tid == 0`, self-wait, and unknown TIDs (`-ECHILD`), and reaps zombies before returning.
  - **Syscalls & User Libc (`uapi/fs.h`, `uapi/syscall.h`, `syscall.c`, `user/libc/`)**:
    - Added `SYS_OPEN` (7), `SYS_READ` (8), `SYS_SEEK` (9), `SYS_CLOSE` (10), `SYS_STAT` (11), `SYS_READDIR` (12), `SYS_MKDIR` (13), `SYS_UNLINK` (14), `SYS_RENAME` (15), `SYS_SPAWN` (16), `SYS_WAIT` (17).
    - Safe `copy_user_string()` (per-page `vmm_check_user_page`) and `copy_user_argv()` with full cleanup.
  - **Verification (`make clean && make test`)**:
    - All 6 Milestone 7 regression tests passed via VFS path loading (`hello=0, float_a=0, float_b=0, div0=-128, kmem=-142, badsys=0`).
    - `argv_echo.elf` (`pid=15`): received `argc=4 argv=[argv_echo, hello, brunos64, --count=42]`, exited `42`.
    - `fd_leak_crash.elf` (`pid=16`): opened 3 FDs (including unlinked-while-open RAMFS file + `DOOM.WAD`), crashed with `#DE` (`-128`), all FDs auto-closed cleanly.
    - `fs_test.elf` (`pid=14`, exit `0`): verified initrd read/seek/readdir/`-EROFS`, RAMFS CRUD/seek-gap/`O_APPEND`/`O_TRUNC`/`-ENOTEMPTY`/cross-dir rename, invalid paths/bad pointers/bad FDs/cross-mount rename/non-ELF spawn/bogus wait.
    - **`DOOM.WAD` verified byte-for-byte**: `11159840` bytes, `IWAD` magic, `64/64` random-offset seeks/reads (`fnv64=0x22361bcb148974cc`) and all 16 logged sample slices matched the host `DOOM.WAD`.
    - Zero leaks: `open_files=0`, `heap used=3824->3824 B, free=257616->257616 B, PMM free=127374->127374 pages` (`Thr 2`, `Reap 15`).

## Broken / Notes
- `DOOM.WAD` is present in the project root and excluded from git via `.gitignore`.

## Next
- **Milestone 9**: Text shell `brunsh` with `help`, `ls`, `cat`, `mem`, `fetch`, `reboot`.
