#ifndef BRUNOS_DRIVERS_TTY_H
#define BRUNOS_DRIVERS_TTY_H

#include <stdbool.h>
#include <stdint.h>
#include "fs/vfs.h"

void tty_init(void);
void tty_set_screen_enabled(bool enabled);
void tty_set_fg_pid(uint64_t pid);
uint64_t tty_get_fg_pid(void);
uint64_t tty_swap_fg_pid(uint64_t pid);
void tty_restore_fg_pid(uint64_t expected_pid, uint64_t prev_pid);
bool tty_is_tty(const struct vfs_file *f);
void tty_poll_input(void);
bool tty_consume_layout_changed(void);

struct vfs_file *tty_stdin_file(void);
struct vfs_file *tty_stdout_file(void);
struct vfs_file *tty_stderr_file(void);
const struct vfs_fs_ops *tty_ops(void);

#endif
