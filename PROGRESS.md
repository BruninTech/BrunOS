# BrunOS 64 — Progress

## Current Status
- **Milestone 5 complete and verified** (booted and interactively tested on QEMU 11.1.4 SeaBIOS, 512 MB RAM).

## Working
- **Toolchain & Build System**
  - `Makefile` pinned to `/usr/bin/clang` (23.1.8) and `/usr/bin/ld.lld` (23.1.8), plus `nasm` (3.02).
  - Limine `v12.12.0` binary release extracted in `vendor/limine/`; host `limine` tool compiled with `CC=cc` for `bios-install`.
  - `scripts/test_qemu.sh` defaults to `[OK] Milestone 5 complete` and automates `sendkey`, `mouse_move`, and `mouse_button` verification via QEMU monitor.
- **Milestones 1–4 (Verified)**
  - Legacy BIOS + Limine 12.12.0 (base rev 6), COM1 serial, dynamic framebuffer (`1024x768x32`, pitch `4096`), 8×16 bitmap font (now including Latin-1 `ç` / `Ç`), console, `kprintf` / `ksnprintf` (with `-` left-align flag support).
  - 64-bit GDT + TSS (`IST1` `#DF` stack, `gdt_set_rsp0`), 256-entry IDT, NASM ISR stubs, Windows 8.1 BSOD-styled panic screen.
  - Remapped 8259A PIC (disables LAPIC for legacy routing, spurious IRQ7/IRQ15 handling), 1000 Hz PIT millisecond clock.
  - Next-fit bitmap PMM, own 4-level W^X page tables (`CR0.WP=1`, `NX=on`, empty leaf PT reclamation, per-process space API), coalescing kernel heap (all PMM/heap/VMM stress tests and `.text` write-protection `#PF` test passed).
- **Milestone 5 (Verified)**
  - `fb_get_pixel()` added for pixel save/restore under the software cursor; `ç` (`0xE7`) and `Ç` (`0xC7`) glyphs added to `font8x16.c`.
  - **i8042 PS/2 Controller (`ps2.c`)**: Configures both ports with timeout bounds, keeps Set 1 translation, enables keyboard scanning + mouse packet streaming (`0xF6`/`0xF4`), and registers IRQ1 + IRQ12. Both IRQ handlers strictly read ports `0x64`/`0x60` and push into fixed-size static ring buffers (no heap allocation, drawing, or serial I/O inside IRQs).
  - **Keyboard (`keyboard.c`)**: 256-entry SPSC ring buffer, press & release (`DOWN`/`UP`) events for standard keys, modifiers (`LSHIFT`, `RSHIFT`, `LCTRL`, `RCTRL`, `LALT`, `ALTGR`, `CAPS`), and `0xE0`-extended keys (arrows, Home/End/PgUp/PgDn/Ins/Del, Right Ctrl, AltGr). Switchable **ABNT2** (default, with `ç`/`Ç`, `;`/`:`, ABNT2 `/` & `?`, `AltGr+Q=/`, `AltGr+W=?`) and **US** layouts (`F2` or clickable button).
  - **Mouse (`mouse.c`)**: 256-entry SPSC ring buffer, 3-byte packet assembler with sync check & overflow discard, inverted screen Y axis, screen-bounds clamping, and Left/Middle/Right button states.
  - **Interactive Test Dashboard (`main.c`)**: Flat Windows 8.1-inspired layout with Typed Text card, 14-row Last Key Events table + modifier pills, PS/2 Mouse state card (coords, deltas, buttons, click counts, Toggle Layout & Click Target buttons, click pad), bottom status bar, and save/restore 12×18 arrow cursor.
  - **Verified QEMU Monitor Test (`make clean && make test`)**:
    - ABNT2 default typing `o l a spc semicolon slash alt_r-q spc` -> `ola ç;/ `
    - Extended keys: `RCTRL` (`E0 1D`), `ALTGR` (`E0 38`), `UP` (`E0 48`), `RIGHT` (`E0 4D`) — both `DOWN` and `UP` logged.
    - `F2` switched layout `ABNT2 -> US`, then typed `;/:?`.
    - Mouse moved `(512,384) -> (632,344) -> (712,404)` (deltas `(120,-40)` and `(80,60)`) and clicked Left (`0x01`), Right (`0x02`), and Middle (`0x04`) press & release (`L=1 M=1 R=1`, `Dropped K=0 M=0`).
    - Fixed `%-8s` formatting flag in `kprintf.c` after visual screenshot inspection; re-verified crisp aligned table.

## Broken / Notes
- `DOOM.WAD` is present in the project root and excluded from git via `.gitignore`.

## Next
- **Milestone 6**: Preemptive scheduler and kernel threads.
