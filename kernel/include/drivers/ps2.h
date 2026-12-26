#ifndef BRUNOS_DRIVERS_PS2_H
#define BRUNOS_DRIVERS_PS2_H

#include <stdbool.h>
#include <stdint.h>

void ps2_init(int32_t screen_w, int32_t screen_h);
void ps2_poll_service(void);
bool ps2_ctrl_present(void);
bool ps2_kbd_present(void);
bool ps2_mouse_present(void);

#endif
