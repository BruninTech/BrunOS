# DOOM on BrunOS 64 — Research & Porting Plan

This document summarizes how [`ozkl/doomgeneric`](https://github.com/ozkl/doomgeneric) works based on inspecting the upstream source vendored in `vendor/doomgeneric/`, and lays out the porting plan for **Milestone 12** of BrunOS 64.

---

## 1. How `doomgeneric` Works

`doomgeneric` is a thin portability wrapper around Chocolate Doom / Vanilla Doom. Instead of requiring SDL, X11, or Win32 directly, the engine runs through two entry points in `doomgeneric.h`:

- **`void doomgeneric_Create(int argc, char **argv)`** (`doomgeneric.c`):
  - Saves `myargc`/`myargv`, calls `M_FindResponseFile()`.
  - Allocates `DG_ScreenBuffer = malloc(DOOMGENERIC_RESX * DOOMGENERIC_RESY * 4)` (we compile with `-DDOOMGENERIC_RESX=320 -DDOOMGENERIC_RESY=200`, so `DG_ScreenBuffer` is `320×200×4 = 256 KiB`).
  - Calls `DG_Init()`, then `D_DoomMain()`.
  - `D_DoomMain()` initializes the zone allocator (`DEFAULT_RAM = 6 MiB`), loads the IWAD, reads config files, enters `D_DoomLoop()`, calls `doomgeneric_Tick()` once, and returns.
- **`void doomgeneric_Tick(void)`** (`d_main.c`):
  - Calls `I_StartFrame()`, `TryRunTics()` (at least one 35 Hz tic, sleeping via `I_Sleep(1)` when ahead), `S_UpdateSounds()` (no-op with no sound backend), and `D_Display()`.
  - Our `main()` calls `doomgeneric_Tick()` in a loop until the window is closed or DOOM calls `exit()`.

### Pixel Format & Resolution
- Without `CMAP256`, `pixel_t` is `uint32_t`.
- `i_video.c` defaults to `"rgba8888"` with `blue.offset = 0`, `green.offset = 8`, `red.offset = 16`, `transp.offset = 24` (`0x00RRGGBB`, little-endian BGRX in memory).
- This matches BrunOS 64's `XRGB8888` window buffer format identically — no color conversion or byte swapping is required.
- `DOOMGENERIC_RESX=320`, `DOOMGENERIC_RESY=200` keeps DOOM's native rendering fast and crisp. Scaling to `1x` (`320×200`), `2x` (`640×400`), or `3x` (`960×600`) is done with integer nearest-neighbor replication in `DG_DrawFrame()`.

### Sound
- `FEATURE_SOUND` is not enabled in our build (`i_sound.c` has no SDL/platform sound module linked). Sound and music are disabled for Milestone 12.

---

## 2. The 6 `DG_*` Platform Functions

Implemented in `user/apps/doom/doomgeneric_brunos.c` using **only** the existing Milestone 10 window API (`win_create`, `win_destroy`, `win_present`, `win_poll_event`):

| Function | Role in BrunOS 64 |
| --- | --- |
| `void DG_Init(void)` | Queries display resolution via `sysinfo()`, centers a `320*scale × 200*scale` window (`1x/2x/3x`, all fitting on `1024×768`), registers an `atexit` cleanup handler to call `win_destroy()`, and initializes timing & key state. |
| `void DG_DrawFrame(void)` | Blits native `320×200` `DG_ScreenBuffer` to the window's shared `XRGB8888` pixel buffer using fast integer nearest-neighbor scaling (`1x`: `memcpy`; `2x`: 64-bit pixel doubling + row `memcpy`; `3x`: triple-pixel write + two row `memcpy`s), calls `win_present(win.id, NULL)`, and periodically logs measured FPS (`[DOOM] scale=%dx (%ux%u) fps=%u.%u (%u frames / %lu ms)`). |
| `void DG_SleepMs(uint32_t ms)` | Calls `sleep_ms(ms)` (`SYS_SLEEP_MS`). |
| `uint32_t DG_GetTicksMs(void)` | Returns `(uint32_t)sys_uptime_ms()` (`SYS_UPTIME_MS`, 1000 Hz PIT clock). |
| `int DG_GetKey(int *pressed, unsigned char *key)` | Drains BrunOS window events (`win_poll_event`) into a ring queue of `(pressed, doom_key)`. Handles `WIN_EV_CLOSE` (clean destroy + `exit(0)`) and `WIN_EV_FOCUS_OUT` (emits synthetic key-release events for every key currently held down so nothing gets stuck). |
| `void DG_SetWindowTitle(const char *title)` | No-op / debug log (the Milestone 10 window API sets the title at `win_create` time; we leave the syscall ABI unchanged). |

---

## 3. WAD Loading & RAMFS Persistence

### IWAD (`/initrd/DOOM.WAD`)
- The project root contains Registered **DOOM.WAD** (`11,159,840` bytes, `IWAD`, `2194` lumps including `E1M1`–`E3M9`). It is excluded from git via `.gitignore`.
- Limine loads it as a boot module, and BrunOS's read-only initrd exposes it at `/initrd/DOOM.WAD` with zero-copy reads and verified random-offset seeking (`64/64` match in Milestone 8).
- `doomgeneric_brunos.c` passes `-iwad /initrd/DOOM.WAD` to `doomgeneric_Create()`.
- `w_file_stdc.c` reads the WAD via standard `fopen("rb")`, `fseek(SEEK_SET)`, `fread()`, `fclose()`.

### Config & Savegames (`/doom/`)
- BrunOS's VFS rejects relative paths (`raw[0] != '/'` → `-EINVAL`).
- Upstream `vendor/doomgeneric/m_config.c` defaults `GetDefaultConfigDir()` to `"."` and `M_GetSaveGameDir()` to `<configdir>/.savegame/`.
- We add a minimal `#ifdef __BRUNOS__` override in `vendor/doomgeneric/m_config.c` so both `GetDefaultConfigDir()` and `M_GetSaveGameDir()` return `strdup("/doom/")`.
- `doomgeneric_brunos.c` ensures `/doom` exists via `mkdir("/doom")` before starting DOOM and passes `-config /doom/default.cfg`.
- Config and savegames persist in the writable RAMFS:
  - `/doom/default.cfg`
  - `/doom/doomsav0.dsg` – `/doom/doomsav5.dsg` (written via `/doom/temp.dsg`, then `remove()` + `rename()`).

---

## 4. `user/libc` Requirements & Additions

Auditing all core files listed in `vendor/doomgeneric/Makefile` (with unused platform backends removed) shows the following requirements:

### Standard Headers
Existing: `stdio.h`, `stdlib.h`, `string.h`, `unistd.h`, compiler-provided `stdarg.h`, `stdbool.h`, `stddef.h`, `stdint.h`.

Added to `user/libc/include/`:
- `ctype.h`, `errno.h`, `fcntl.h`, `inttypes.h`, `limits.h`, `assert.h`, `math.h`, `strings.h`, `time.h`, `signal.h`, `sys/types.h`, `sys/stat.h`.

Note on `mkdir`: BrunOS's existing `unistd.h` declares 1-arg `int64_t mkdir(const char *path)` used by `brunsh` and `filemgr`. `vendor/doomgeneric/m_misc.c` calls 2-arg `mkdir(path, 0755)` on non-Windows targets. We keep 1-arg `mkdir` in `unistd.h` and expose 2-arg `int mkdir(const char *path, mode_t mode)` inside `sys/stat.h` (or `#ifdef __BRUNOS__` only if needed — keeping `sys/stat.h` separate avoids any clash).

### Key Libc Functions
- **Chunked POSIX I/O (`unistd.c`)**: BrunOS enforces `SYS_IO_MAX_LEN = 65536` per `SYS_READ`/`SYS_WRITE`. `read()` and `write()` loop in `<= 65536`-byte chunks so large WAD reads and savegame writes never fail with `-EINVAL`.
- **Buffered `FILE` & Formatting (`stdio.c`)**:
  - `stdin`, `stdout`, `stderr` + static pool of 32 `FILE` handles backed by `open`/`read`/`write`/`lseek`/`close` with a 4 KiB read buffer (invalidated on `fseek`/write).
  - `fopen`, `fclose`, `fread`, `fwrite`, `fseek`, `ftell`, `fflush`, `feof`, `ferror`, `clearerr`, `fgets`, `fputs`, `fputc`, `putc`, `fgetc`, `getc`, `ungetc`, `remove`, `rename`.
  - `fprintf`, `vfprintf`, `vprintf`, `sprintf`, `vsprintf`, `snprintf`, `vsnprintf`, `putchar`, `puts`, `printf`.
  - Upgrade `vsnprintf` to support flags (`-`, `+`, `0`, `#`, space), width (`*` and digits), precision (`.*` and `.N`, needed for `%.8s` lump names), length modifiers (`hh`, `h`, `l`, `ll`, `z`), and `%X`, `%o`, `%p`, `%f`, `%g`.
  - `sscanf` and `fscanf` covering every pattern used by `doomgeneric`:
    - `m_config.c`: `fscanf(f, "%79s %99[^\n]\n", ...)`, `sscanf(strparm + 2, "%x", ...)`, `sscanf(strparm, "%i", ...)`
    - `m_misc.c`: `" 0x%x"`, `" 0X%x"`, `" 0%o"`, `" %d"`
- **Process / Memory / Utilities (`stdlib.c`)**:
  - `atexit` (LIFO callback table called by `exit()`), `abort`, `EXIT_SUCCESS`, `EXIT_FAILURE`.
  - `atoi`, `atol`, `atof`, `strtol`, `strtoul`, `strtod`, `abs`, `labs`, `qsort`, `bsearch`, `rand`, `srand`.
  - `getenv` (returns `"/doom"` for `"HOME"`, `NULL` otherwise), `system` (returns `-1`).
- **Strings (`string.c` / `strings.h`)**:
  - `strnlen`, `strcasecmp`, `strncasecmp`, `strncat`, `strstr`, `strdup`, `strerror`, `strspn`, `strcspn`.

---

## 5. Minimal Kernel Prep (No Window API Changes)

- `kernel/src/proc/elf.c`: increase `USER_STACK_PAGES` from `16u` (64 KiB) to `64u` (256 KiB) to comfortably accommodate DOOM's recursive BSP/rendering calls and stack buffers.
- `kernel/src/proc/sched.c`: lower `USER_BRK_LIMIT` from `0x0000700000000000ULL` to `0x0000500000000000ULL` so `sbrk()` heap growth can never collide with `USER_WINBUF_BASE = 0x0000600000000000ULL`.
- `kernel/src/gui/compositor.c`: add the 5th desktop icon (`DOOM`) and Start Menu entry (`DOOM` → `/initrd/bin/doom_launcher.elf`), keeping `Switch to brunsh` and `Reboot` below it.

---

## 6. Controls, Pacing, Launcher & Memory Cleanup

### Controls (`doomkeys.h`)
All keys emit both **press** (`1`) and **release** (`0`):

| Action | BrunOS Keycode | DOOM Key |
| --- | --- | --- |
| Move / Turn | `KEY_UP`, `KEY_DOWN`, `KEY_LEFT`, `KEY_RIGHT` | `KEY_UPARROW`, `KEY_DOWNARROW`, `KEY_LEFTARROW`, `KEY_RIGHTARROW` |
| Fire | `KEY_LCTRL`, `KEY_RCTRL` | `KEY_FIRE` |
| Use / Open Door | `KEY_SPACE` | `KEY_USE` |
| Run | `KEY_LSHIFT`, `KEY_RSHIFT` | `KEY_RSHIFT` |
| Strafe | `KEY_LALT`, `KEY_RALT` | `KEY_RALT` (`KEY_LALT` alias) |
| Weapons | `KEY_1`–`KEY_7` (plus `8`–`0`) | `'1'`–`'7'` |
| Menu / Confirm | `KEY_ESC`, `KEY_ENTER`/`KEY_KP_ENTER` | `KEY_ESCAPE`, `KEY_ENTER` |
| Automap / Misc | `KEY_TAB`, `KEY_BACKSPACE`, `KEY_MINUS`, `KEY_EQUAL`, `A`–`Z`, `F1`–`F12` | Matching `doomkeys.h` constants |

We maintain `bool g_key_down[256]`. When `WIN_EV_FOCUS_OUT` arrives, we enqueue release events `(0, k)` for every key where `g_key_down[k]` is true and clear the array so keys can never get stuck when switching windows.

### Timing (35 tics/sec)
DOOM's native `TICRATE` is `35` Hz (`~28.57 ms/tic`). `i_timer.c` computes `(DG_GetTicksMs() * 35) / 1000`, directly powered by BrunOS's 1000 Hz PIT clock. `TryRunTics()` calls `DG_SleepMs(1)` when ahead of the next tic, pacing gameplay accurately at 35 tics/s without busy-burning CPU.

### Launcher GUI App (`user/apps/doom_launcher/main.c`)
- Flat Windows 8.1-inspired dark slate + crimson window (`460×380`, centered, title `"DOOM Launcher"`).
- Checks `/initrd/DOOM.WAD` via `stat()` and displays file status/size.
- Scale buttons: **`1x (320x200)`**, **`2x (640x400)`** (default), **`3x (960x600)`**.
- Controls reference card.
- **`Play DOOM`** button (or `Enter`) spawns `/initrd/bin/doom.elf` with `--scale 1|2|3`.
- **`Quit`** button (or `Esc` / `X`) exits cleanly.

### Memory Cleanup Guarantee
- Normal quit (`Quit Game → Y`), window close (`X`), or `I_Error` all invoke `win_destroy()` (directly or via `atexit`) and `exit()`, triggering kernel process cleanup (`gui_cleanup_process`, auto-closing FDs, unmapping user address space and `sbrk` pages).
- A crash (e.g., `#DE`/`#PF`) triggers the exact same kernel cleanup path without panicking the OS.
