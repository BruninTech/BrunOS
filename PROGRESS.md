# BrunOS 64 — Progress

## Current Status
- **Milestone 11 complete and verified** (booted and tested under both KVM `-accel kvm -cpu host` and TCG `-accel tcg`, 512 MB RAM).
- Boots straight into the **BrunOS 64 GUI desktop** by default (`mode=gui`) with desktop icons and Start Menu entries for **Terminal**, **File Manager**, **Text Editor**, and **About BrunOS**. `brunsh` is reachable via **Terminal**, **Start Menu → `Switch to brunsh`** (`Alt+F1`), or boot entry 2 (`mode=shell`). Self-tests + PS/2 input dashboard live under boot entry 3 (`mode=test`).

## Working
- **Toolchain & Build System**
  - `Makefile` pinned to `/usr/bin/clang` (23.1.8) and `/usr/bin/ld.lld` (23.1.8), plus `nasm` (3.02).
  - Builds 3 bootable ISOs sharing the same kernel, `initrd.tar`, and `DOOM.WAD`:
    - `build/brunos64.iso` (default entry 1: `mode=gui`)
    - `build/brunos64-shell.iso` (entry 2: `mode=shell`)
    - `build/brunos64-test.iso` (entry 3: `mode=test`)
  - `make test` runs all 3 suites: `test_qemu.sh` (`mode=test`), `test_brunsh.sh` (`mode=shell`), and `test_gui.sh` (`mode=gui`).
- **Milestones 1–9 (Verified)**
  - Legacy BIOS + Limine 12.12.0 (base rev 6), COM1 serial, dynamic framebuffer (`1024x768x32`), 8×16 font (ASCII + Latin-1 ABNT2 glyphs), `kprintf`/`ksnprintf`.
  - GDT + TSS (`IST1` for `#DF`), IDT, BSOD panic screen (`gui_force_unlock()` added so panic screens always render over GUI).
  - Remapped 8259A PIC (disables LAPIC), 1000 Hz PIT clock, CMOS RTC (`rtc.c`).
  - Bitmap PMM, own 4-level W^X page tables (`CR0.WP=1`, `NX=on`, empty leaf PT reclamation, shared `KHEAP_BASE`, `KSTACK_REGION_BASE`, and `KGUI_REGION_BASE` PDPTs), coalescing kernel heap.
  - PS/2 keyboard (ABNT2 default + dead keys + `F2` US toggle) & mouse (12×19 arrow cursor).
  - Preemptive round-robin scheduler (10 ms slice), guarded kernel stacks, `thread_kill()`, FPU/SSE `fxsave`/`fxrstor`, `SYSCALL`/`SYSRET`, ELF64 loader, userspace `libc`.
  - Unified VFS (`/` RAMFS rw, `/initrd` USTAR tar ro + zero-copy `/initrd/DOOM.WAD` 11,159,840 B), auto-closed FDs, `spawn`/`wait`, VT100 console + stream-based TTY, and `brunsh` Ring 3 shell.
- **Milestone 10 (Verified)**
  - **Double-Buffered Dirty-Rect Compositor (`kernel/include/gui/compositor.h`, `kernel/src/gui/compositor.c`, `fb_blit_xrgb_rect`)**:
    - Screen backbuffer mapped in `KGUI_REGION_BASE` (slot 0); per-window shared `XRGB8888` pixel buffers mapped into both kernel (`KGUI_REGION_BASE + 8 MiB + slot*4 MiB`) and user space (`0x600000000000 + slot*4 MiB`).
    - Dirty rectangle tracking (`DIRTY_MAX=32`, clipped & coalesced) painting desktop → bottom-to-top windows → taskbar + live RTC clock + `ABNT2`/`US` badge → Start Menu → exact 12×19 arrow cursor, flushing only dirty rects to the framebuffer.
    - Full-screen redraw benchmark (`1024×768×32`, 20 frames under QEMU TCG with byte-loop `memcpy`): **`2949 ms` total (`147.4 ms/frame`, `531,411,255 cycles/frame`)**. (Can be accelerated later with 64-bit/SSE `rep movsq` blit for DOOM if needed.)
  - **Permanent Userspace Window API (`uapi/input.h`, `uapi/gui.h`, `uapi/syscall.h`, `user/libc/src/gui.c`)**:
    - `SYS_WIN_CREATE` (21), `SYS_WIN_DESTROY` (22), `SYS_WIN_PRESENT` (23, optional damaged rect), `SYS_WIN_EVENT` (24, non-blocking poll or timed wait).
    - Delivers per-window `WIN_EV_KEY_DOWN`, `WIN_EV_KEY_UP`, `WIN_EV_MOUSE_MOVE`, `WIN_EV_MOUSE_DOWN`, `WIN_EV_MOUSE_UP`, `WIN_EV_FOCUS_IN`, `WIN_EV_FOCUS_OUT`, and `WIN_EV_CLOSE`. Designed to remain unchanged for M11 (GUI apps) and M12 (DOOM).
    - Keyboard/mouse input goes strictly to the focused window; clicking raises & focuses; dragging moves titlebar cleanly; `-` minimizes and taskbar tab restores; `X` sends `WIN_EV_CLOSE` and force-kills unresponsive apps after `1500 ms` or a second `X` click.
  - **Crash & Leak-Safe Cleanup (`sched.c`, `compositor.c`)**:
    - `thread_exit_with_status()` calls `gui_cleanup_process()` before `g_sched_lock` and `vmm_destroy_space()`, unmapping shared pages from both user and kernel spaces and freeing each physical page exactly once.
  - **Demo & Test Ring 3 GUI Apps**:
    - `gui_demo.elf` (`BrunOS Monitor`): focus badge, ABNT2 text input + last key `DOWN`/`UP`, mouse coordinates + button, live RAM/uptime.
    - `gui_paint.elf` (`Mini Paint`): color palette, Clear button, interactive brush canvas with small damaged-rect presents.
    - `gui_crash.elf` (`F9` hotkey): opens a window, sleeps 250 ms, triggers `#DE` without cleanup.
    - `gui_hung.elf` (`F10` hotkey): opens a window and ignores `WIN_EV_CLOSE` indefinitely.
  - **Verification (`make clean && make test`)**:
    - `mode=test`: all M4–M8 assertions, keyboard/mouse checks, `DOOM.WAD` 64/64 random-offset match (`fnv64=0x22361bcb148974cc`), zero leaks.
    - `mode=shell`: all `brunsh` commands, ABNT2 accents + backspace, arrows, history, Tab completion, `argv_echo`, `spin` + `Ctrl+C`, `reboot`.
    - `mode=gui`: overlapping windows, raise/focus, ABNT2 `olá` typed + key `UP` event, titlebar drag, minimize & restore via taskbar, `gui_crash.elf` (`#DE`) auto-cleanup, `gui_hung.elf` double-`X` force-close, Start Menu + `Reboot`, and **exact zero leaks**: `wins=0 pmm=126360/126360 heap_used=4640/4640 heap_free=256576/256576 open_files=0`.
    - Screenshots visually inspected: `m10_gui_desktop.png`, `m10_gui_drag.png`, `m10_gui_start.png`.
- **Performance Optimization (Phase A, commit `842cfbe`, Verified)**
  - Fast `rep movsq`/`movsb` `memcpy`, `rep stosq`/`stosb` `memset`, and 8-byte backward `memmove` in both `kernel/src/lib/string.c` and `user/libc/src/string.c`, plus 64-bit `rep stosq` `bb_fill_rect()` in `compositor.c`.
  - Enabled PAT Write-Combining (`IA32_PAT` MSR `0x277` entries 1 & 5 = `0x01`) for the framebuffer (`VMM_FLAG_PWT` → `PAT=WC`).
  - Defaulted `Makefile` and test scripts to `-accel kvm -cpu host` with automatic fallback to `-accel tcg`.
  - Fixed real-hardware AMD/KVM `SYSRET` `#GP(0x18)` bug by setting `IA32_STAR[63:48] = 0x13` (so `SS = 0x1B` with RPL=3 instead of `0x18`).
  - Full-screen redraw (`1024×768×32`, 20 frames) before → after:
    - **TCG:** `147.4 ms/frame` (`531,411,255` cycles/frame) → **`20.4–22.3 ms/frame`** (`75–81M` cycles/frame)
    - **KVM:** `1.2 ms/frame` (`4,446,437` cycles/frame) → **`0.3–0.4 ms/frame`** (`0.98–1.24M` cycles/frame, well under 16 ms target)
- **Milestone 11 (Verified under KVM and TCG)**
  - **Kernel Pipes / Mini-PTY (`kernel/include/fs/pipe.h`, `kernel/src/fs/pipe.c`, `vfs.c`, `elf.c`, `sched.c`, `syscall.c`)**:
    - Refcounted 4 KiB ring-buffer pipes with `VFS_O_NONBLOCK`, `unlocked_io=true`, `pipe_dup_file()`, and `Ctrl+C` (`0x03`) foreground kill via `pipe_set_fg_pid()` / `thread_kill()`.
    - Added `SYS_PIPE` (25), `SYS_SPAWN_STDIO` (26), `BRUNOS_EAGAIN` (11), `BRUNOS_EPIPE` (32), `vfs_alloc_file()`, `vfs_free_unlinked_file()`, `vfs_get_file()`, and `process_spawn_path_stdio()` without changing the M10 window API.
  - **Responsive-App Close Handling (`kernel/src/gui/compositor.c`)**:
    - Tracks `last_poll_ms` per window (initialized in `gui_win_create()`, updated in `gui_win_poll_event()`).
    - Responsive apps waiting on a dialog (such as `Text Editor`'s `Unsaved changes!` prompt) are no longer auto-killed after `UNRESP_TIMEOUT_MS` and re-receive `WIN_EV_CLOSE` after `Cancel → Save → X`, while truly unresponsive apps (`gui_hung.elf`) still get force-closed after `1500 ms` or a second `X` click.
  - **Desktop Icons, Start Menu & Ring 3 GUI Apps** (all using the M10 window API unchanged):
    - **Terminal (`user/apps/terminal/main.c`)**: runs `/initrd/bin/brunsh.elf` over pipes, 200-line scrollback with scrollbar, `PageUp`/`PageDown`, VT100, ABNT2 accents, `Ctrl+C`.
    - **File Manager (`user/apps/filemgr/main.c`)**: directory browsing, `Up`, `New Dir`, `New File`, `Rename`, `Delete`, `Open`, double-click opens folders or launches `editor.elf`.
    - **Text Editor (`user/apps/editor/main.c`)**: `New`, `Open`, `Save`, `argv[1]` open, ABNT2 accents, unsaved-changes warning banner (`Save`/`Discard`/`Cancel`), centered button labels.
    - **About (`user/apps/about/main.c`)**: system info dialog (`OK` button).
    - Clean desktop startup with 4 desktop icons (`Terminal`, `Files`, `Editor`, `About`) and 6 Start Menu entries (`Terminal`, `File Manager`, `Text Editor`, `About BrunOS`, `Switch to brunsh`, `Reboot`).
  - **Verification (`make && make test` under KVM + `QEMU_ACCEL="-accel tcg" ./scripts/test_gui.sh`)**:
    - `mode=test` and `mode=shell` passed under KVM.
    - `mode=gui` passed under **KVM** (`7 ms` for 20 frames, `0.3 ms/frame`, `993,627 cycles/frame`, exact zero leaks: `wins=0 pmm=126260/126260 heap_used=5088/5088 heap_free=256000/256000 open_files=0`).
    - `mode=gui` passed under **TCG** (`409 ms` for 20 frames, `20.4 ms/frame`, `75,209,637 cycles/frame`, exact zero leaks: `wins=0 pmm=126257/126257 heap_used=5088/5088 heap_free=256000/256000 open_files=0`).
    - Verified `Text Editor` (`id=3`) closes cleanly after `Cancel → Save → X` (not force-closed), `File Manager` creates/renames/deletes and opens `/tmp/nota.txt` in `Text Editor` (`id=5`), and `gui_crash.elf` (`#DE`) + `gui_hung.elf` (force-close) clean up cleanly.
    - Screenshots visually inspected: `m11_desktop.png`, `m11_about.png`, `m11_terminal.png`, `m11_editor.png`, `m11_filemgr.png`, `m11_editor_reopened.png`.

## Broken / Notes
- `DOOM.WAD` is present in the project root and excluded from git via `.gitignore`.

## Next
- **Milestone 12 (DOOM)**: Search the web for `doomgeneric` (`DG_*` API, libc needs, WAD loading), write findings and porting plan in `docs/DOOM.md` first, then port `doomgeneric` as a Ring 3 GUI app and build a `DOOM` launcher GUI app in the Start Menu.
