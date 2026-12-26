# BrunOS 64 — Progress

## Current Status
- **Milestone 9 complete and verified** (booted and tested on QEMU 11.1.4 SeaBIOS, 512 MB RAM).
- Boots straight into **brunsh** (Ring 3 shell) by default; stress tests, Ring 3/VFS/WAD tests, and the PS/2 input test screen live under the separate `mode=test` boot entry (`build/brunos64-test.iso`, run by `make test`).

## Working
- **Toolchain & Build System**
  - `Makefile` pinned to `/usr/bin/clang` (23.1.8) and `/usr/bin/ld.lld` (23.1.8), plus `nasm` (3.02).
  - Builds kernel, small `user/libc`, user apps (`brunsh.elf`, `spin.elf` in `/initrd/bin/`), and 9 test ELFs (`/initrd/tests/`), packed into `build/initrd.tar` (POSIX USTAR).
  - Generates both `build/brunos64.iso` (default entry 1: `mode=shell`) and `build/brunos64-test.iso` (entry 2: `mode=test`).
  - `make test` runs both `scripts/test_qemu.sh` (`mode=test`, all M4–M8 + `DOOM.WAD` checks) and `scripts/test_brunsh.sh` (`mode=shell`, interactive `sendkey` test of `brunsh`).
- **Milestones 1–8 (Verified)**
  - Legacy BIOS + Limine 12.12.0 (base rev 6), COM1 serial, dynamic framebuffer (`1024x768x32`), 8×16 font (ASCII + Latin-1 accented glyphs), `kprintf`/`ksnprintf`.
  - 64-bit GDT + TSS (`0x08`/`0x10`/`0x18`/`0x20`/`0x28`, `IST1` for `#DF`), 256-entry IDT, NASM ISR stubs, BSOD panic screen.
  - Remapped 8259A PIC (disables LAPIC for legacy routing, spurious IRQ7/IRQ15 handling), 1000 Hz PIT millisecond clock.
  - Bitmap PMM, own 4-level W^X page tables (`CR0.WP=1`, `NX=on`, empty leaf PT reclamation, per-process address space API), coalescing kernel heap.
  - Full PS/2 keyboard (ABNT2 default with `ç`/`Ç`, `0x73`, `0x7E`, dead keys `´` `` ` `` `~` `^` `¨`, US toggle via `F2`) and mouse (12×19 arrow cursor, static IRQ queues).
  - Preemptive round-robin scheduler (10 ms slice) with guarded kernel stacks, `idle` thread, sleep/yield/exit/join/reap, preemption-safe spinlocks.
  - FPU/SSE (`fxsave`/`fxrstor`), `SYSCALL`/`SYSRET` with canonical target check & user pointer validation, Ring 3 exception isolation, ELF64 loader, userspace `libc`.
  - Unified VFS (`/` RAMFS rw, `/initrd` USTAR tar ro + zero-copy `/initrd/DOOM.WAD` 11,159,840 B), per-process FDs with auto-close on exit/crash, `spawn` (`argc`/`argv`) + `wait`.
- **Milestone 9 (Verified)**
  - **VT100 Framebuffer Console (`kernel/src/drivers/console.c`)**: Shadow cell grid (`64x160`), visible underline cursor, ANSI/CSI support (`\r`, `\b`, `\n`, `\t`, `\x1b[2J`, `\x1b[H`, `\x1b[K`, `\x1b[nD`/`\x1b[nC`, SGR colors).
  - **Stream-Based TTY (`kernel/include/drivers/tty.h`, `kernel/src/drivers/tty.c`)**:
    - Static `fds[0..2]` wired into every user process via `vfs_init_stdio()` (GUI-terminal-ready: a future GUI terminal window can replace a child's `fds[0..2]` without modifying `brunsh`).
    - Reads keyboard events (ABNT2 default, `F2` layout toggle, VT100 arrow/Home/End/Delete sequences, `Ctrl+L`, `Ctrl+C` foreground kill), writes to the framebuffer console and mirrors to COM1 serial (CSI-stripped, Latin-1 → UTF-8).
    - Unlocked I/O flag (`unlocked_io = true`) in VFS so blocking `tty_read` never holds `g_vfs_lock`; `is_static = true` preserves `vfs_open_file_count() == 0` in zero-leak tests.
  - **Process Kill & System Syscalls (`sched.c`, `pic.c`, `syscall.c`, `uapi/sysinfo.h`)**:
    - Added `SYS_SYSINFO` (18), `SYS_REBOOT` (19), `SYS_KILL` (20).
    - `thread_kill()` safely marks a user process killed and wakes it; checked on `sched_tick(from_user)` (after PIC EOI), `thread_sleep_ms()`, and before returning from `syscall_dispatch()`. Kills even pure CPU loops (`spin.elf`) via `Ctrl+C`.
    - `sys_reboot()` logs `[SYS] Reboot requested`, tries 8042 reset (`0x64`←`0xFE`), PCI reset (`0xCF9`←`0x06`), and triple-fault fallback.
  - **Boot Modes (`boot/limine.conf`, `main.c`)**:
    - Entry 1 (`mode=shell`, default): draws clean flat header bar and boots straight into `/initrd/bin/brunsh.elf`.
    - Entry 2 (`mode=test`): runs PMM/heap/VMM, scheduler, Ring 3, VFS, `DOOM.WAD`, and PS/2 input dashboard tests.
  - **`brunsh` (`user/apps/brunsh/main.c`) & `spin` (`user/apps/spin/main.c`)**:
    - Commands: `help`, `ls`, `cd`, `pwd`, `cat`, `echo` (with `>` / `>>`), `mkdir`, `rm`, `cp`, `mv`, `clear`, `mem`, `fetch`, `reboot`, plus launching external ELFs by name with arguments.
    - Line editing: Backspace, Delete, Left/Right, Home/End, Up/Down history (32 entries + draft preservation), Tab completion (builtins, `/initrd/bin`, `/initrd/tests`, files/dirs), `Ctrl+C` (cancel line / kill foreground process), `Ctrl+L` (clear), and full single-byte Latin-1 ABNT2 accent display & deletion.
  - **Verification (`make clean && make test`)**:
    - `build/brunos64-test.iso` (`mode=test`): passed all M4–M8 assertions, keyboard/mouse checks, `DOOM.WAD` 64/64 random-offset byte-for-byte verification (`fnv64=0x22361bcb148974cc`), and zero leaks.
    - `build/brunos64.iso` (`mode=shell`): passed `fetch`, `mem`, `help`, `clear`, `pwd`, `ls /initrd`, `mkdir`, `cd`, `echo olá coraçãoü\b > a.txt` → `cat a.txt` (`olá coração`), arrow edit (`echo abcd`), Up/Up history recall, Tab completion (`cat /initrd/RE<Tab>` → `README.txt`), `cp`, `mv`, `rm`, `argv_echo` (`[exit 42]`), `spin` killed with `Ctrl+C` (`^C`) + `echo alive`, and `reboot` (`[SYS] Reboot requested`).
    - Screenshots visually inspected (`m9_brunsh_info.png`, `m9_brunsh_cmds.png`).

## Broken / Notes
- `DOOM.WAD` is present in the project root and excluded from git via `.gitignore`.

## Next
- **Milestone 10**: GUI: double-buffered compositor, bitmap font, mouse cursor, draggable windows with close/minimize, taskbar, start menu.
