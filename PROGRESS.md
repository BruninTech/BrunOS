# BrunOS 64 — Progress

## Current Status
- **Milestone 10 complete and verified** (booted and tested on QEMU 11.1.4 SeaBIOS, 512 MB RAM).
- Boots straight into the **BrunOS 64 GUI desktop** by default (`mode=gui`). `brunsh` is reachable via **Start Menu → `Switch to brunsh`** (`Alt+F1`) or boot entry 2 (`mode=shell`). Self-tests + PS/2 input dashboard live under boot entry 3 (`mode=test`).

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

## Broken / Notes
- `DOOM.WAD` is present in the project root and excluded from git via `.gitignore`.
- `kernel/src/lib/string.c` `memcpy` is byte-by-byte (`147.4 ms/frame` full-screen redraw under QEMU TCG); upgrading `memcpy` to 64-bit chunks / `rep movsq` is an easy win when optimizing for DOOM.

## Next
- **Milestone 11**: GUI apps as userspace programs: terminal (runs `brunsh`), file manager, text editor, About window.
