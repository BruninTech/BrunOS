#ifndef BRUNOS_USER_HWINFO_H
#define BRUNOS_USER_HWINFO_H

#include <stdint.h>

#define HWINFO_MAX_ATA 4u
#define HWINFO_MAX_PCI 64u
#define HWINFO_MAX_FS  4u

#define HW_FEAT_FPU     (1u << 0)
#define HW_FEAT_TSC     (1u << 1)
#define HW_FEAT_APIC    (1u << 2)
#define HW_FEAT_PAT     (1u << 3)
#define HW_FEAT_FXSR    (1u << 4)
#define HW_FEAT_SSE     (1u << 5)
#define HW_FEAT_SSE2    (1u << 6)
#define HW_FEAT_NX      (1u << 7)
#define HW_FEAT_SYSCALL (1u << 8)
#define HW_FEAT_GB1     (1u << 9)

struct brunos_pci_entry {
    uint8_t  bus;
    uint8_t  slot;
    uint8_t  func;
    uint8_t  class_code;
    uint8_t  subclass;
    uint8_t  prog_if;
    uint8_t  irq_line;
    uint8_t  reserved;
    uint16_t vendor_id;
    uint16_t device_id;
};

struct brunos_ata_entry {
    uint8_t  channel;
    uint8_t  slave;
    uint8_t  lba48;
    uint8_t  mounted_rw;
    uint64_t sectors;
    char     model[44];
    char     label[12];
};

struct brunos_fs_entry {
    char     mount[16];
    char     fstype[12];
    uint32_t reserved;
    uint64_t total_bytes;
    uint64_t used_bytes;
};

struct brunos_hwinfo {
    /* CPU */
    char     cpu_vendor[16];
    char     cpu_brand[52];
    uint32_t cpu_family;
    uint32_t cpu_model;
    uint32_t cpu_stepping;
    uint32_t logical_cpus;
    uint32_t cpu_features;
    uint32_t cpu_mhz;

    /* Memory */
    uint64_t total_pages;
    uint64_t free_pages;
    uint64_t above_4g_pages;
    uint64_t highest_phys;
    uint64_t memmap_entries;
    uint64_t page_size;

    /* Display */
    uint64_t fb_width;
    uint64_t fb_height;
    uint64_t fb_pitch;
    uint32_t fb_bpp;
    uint8_t  fb_r_shift, fb_g_shift, fb_b_shift, fb_r_size;
    uint8_t  fb_g_size, fb_b_size, fb_pat_wc, gui_active;

    /* Boot flags & Devices */
    uint8_t  safe_mode;
    uint8_t  nodisk;
    uint8_t  noaudio;
    uint8_t  ps2_ctrl;
    uint8_t  ps2_kbd;
    uint8_t  ps2_mouse;
    uint8_t  ac97_ok;
    uint8_t  disk_mounted;
    uint32_t ac97_rate;
    int32_t  skipped_drives;
    char     disk_status[96];

    char     kernel_version[24];
    uint32_t usb_xhci_count;
    uint32_t usb_kbd_count;
    uint32_t usb_mouse_count;
    uint32_t usb_msc_count;
    uint32_t fs_count;
    uint32_t reserved2;
    struct brunos_fs_entry fs[HWINFO_MAX_FS];

    uint32_t ata_count;
    uint32_t pci_count;
    struct brunos_ata_entry ata[HWINFO_MAX_ATA];
    struct brunos_pci_entry pci[HWINFO_MAX_PCI];
};

int64_t hwinfo_get(struct brunos_hwinfo *out);
const char *hwinfo_pci_class_name(uint8_t cls, uint8_t sub);

#endif
