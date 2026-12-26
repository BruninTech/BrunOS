#ifndef BRUNOS_ARCH_HWINFO_H
#define BRUNOS_ARCH_HWINFO_H

#include <stdbool.h>
#include "uapi/hwinfo.h"

void hwinfo_set_boot_flags(bool safe_mode, bool nodisk, bool noaudio);
void hwinfo_collect(struct brunos_hwinfo *out);
const char *hwinfo_pci_class_name(uint8_t cls, uint8_t sub);

#endif
