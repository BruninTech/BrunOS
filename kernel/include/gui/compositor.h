#ifndef BRUNOS_GUI_COMPOSITOR_H
#define BRUNOS_GUI_COMPOSITOR_H

#include <stdbool.h>
#include <stdint.h>
#include "mm/vmm.h"
#include "uapi/gui.h"
#include "uapi/proc.h"
#include "uapi/theme.h"

void gui_init(void);
void gui_benchmark_full_redraw(void);
void gui_step(void);
void gui_compose(void);
void gui_shutdown(void);
void gui_suspend(void);
void gui_resume(void);
bool gui_is_active(void);
bool gui_is_initialized(void);
bool gui_wants_shell(void);
bool gui_wants_desktop(void);
void gui_request_desktop(void);
void gui_set_safe_mode(bool safe);
void gui_refresh_disk_status(void);
void gui_notify_time_changed(void);
void gui_force_unlock(void);

int64_t gui_win_create(uint64_t owner_tid, struct vmm_space *owner_space,
                       const struct win_create_req *req, struct win_info *out_info);
int64_t gui_win_destroy(uint64_t owner_tid, uint32_t win_id);
int64_t gui_win_present(uint64_t owner_tid, uint32_t win_id, const struct win_rect *damage);
int64_t gui_win_poll_event(uint64_t owner_tid, uint32_t win_id,
                           struct win_event *out_ev, uint32_t wait_ms);
int64_t gui_set_wallpaper(struct vmm_space *space, const struct wallpaper_req *req);
void gui_theme_get(struct brunos_theme *out);
int64_t gui_theme_set(const struct brunos_theme *req);
void gui_cleanup_process(uint64_t owner_tid);
void gui_fill_window_counts(struct brunos_proc_snapshot *snap);

#endif
