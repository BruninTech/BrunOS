#include <brunos/hwinfo.h>

#include <brunos/syscall.h>
#include <stddef.h>

int64_t hwinfo_get(struct brunos_hwinfo *out) {
    if (out == NULL) {
        return -14;
    }
    return sys_hwinfo(out);
}

const char *hwinfo_pci_class_name(uint8_t cls, uint8_t sub) {
    switch (cls) {
    case 0x01:
        if (sub == 0x01) return "IDE Controller";
        if (sub == 0x06) return "SATA/AHCI";
        if (sub == 0x08) return "NVMe SSD";
        return "Storage";
    case 0x02:
        if (sub == 0x00) return "Ethernet NIC";
        if (sub == 0x80) return "Wi-Fi/Net";
        return "Network";
    case 0x03:
        if (sub == 0x00) return "VGA Display";
        return "Display";
    case 0x04:
        if (sub == 0x01) return "AC97/Audio";
        if (sub == 0x03) return "HD Audio";
        return "Multimedia";
    case 0x05: return "Memory Ctrl";
    case 0x06:
        if (sub == 0x00) return "Host Bridge";
        if (sub == 0x01) return "ISA Bridge";
        if (sub == 0x04) return "PCI Bridge";
        return "Bridge";
    case 0x07: return "Serial/Comm";
    case 0x08: return "System Periph";
    case 0x0C:
        if (sub == 0x03) return "USB Controller";
        if (sub == 0x05) return "SMBus";
        return "Serial Bus";
    default: return "PCI Device";
    }
}
