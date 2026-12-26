#include "arch/hwinfo.h"

#include "drivers/ac97.h"
#include "drivers/ata.h"
#include "drivers/fb.h"
#include "drivers/pci.h"
#include "drivers/ps2.h"
#include "fs/vfs.h"
#include "lib/string.h"
#include "mm/pmm.h"
#include "mm/vmm.h"

static bool g_safe_mode = false;
static bool g_nodisk    = false;
static bool g_noaudio   = false;

static void cpuid_call(uint32_t leaf, uint32_t subleaf,
                       uint32_t *eax, uint32_t *ebx, uint32_t *ecx, uint32_t *edx) {
    __asm__ volatile("cpuid"
                     : "=a"(*eax), "=b"(*ebx), "=c"(*ecx), "=d"(*edx)
                     : "a"(leaf), "c"(subleaf));
}

void hwinfo_set_boot_flags(bool safe_mode, bool nodisk, bool noaudio) {
    g_safe_mode = safe_mode;
    g_nodisk    = nodisk;
    g_noaudio   = noaudio;
}

const char *hwinfo_pci_class_name(uint8_t cls, uint8_t sub) {
    switch (cls) {
    case 0x01:
        if (sub == 0x01) return "IDE Ctrl";
        if (sub == 0x06) return "SATA/AHCI";
        if (sub == 0x08) return "NVMe SSD";
        return "Storage";
    case 0x02:
        if (sub == 0x00) return "Ethernet";
        if (sub == 0x80) return "Wi-Fi/Net";
        return "Network";
    case 0x03:
        if (sub == 0x00) return "VGA GPU";
        return "Display";
    case 0x04:
        if (sub == 0x01) return "AC97 Audio";
        if (sub == 0x03) return "HD Audio";
        return "Audio";
    case 0x05: return "Memory";
    case 0x06:
        if (sub == 0x00) return "Host Bridge";
        if (sub == 0x01) return "ISA Bridge";
        if (sub == 0x04) return "PCI Bridge";
        return "Bridge";
    case 0x07: return "Serial/Comm";
    case 0x08: return "Sys Periph";
    case 0x0C:
        if (sub == 0x03) return "USB Ctrl";
        if (sub == 0x05) return "SMBus";
        return "Serial Bus";
    default: return "PCI Device";
    }
}

void hwinfo_collect(struct brunos_hwinfo *out) {
    if (out == NULL) return;
    memset(out, 0, sizeof(*out));

    uint32_t eax, ebx, ecx, edx;
    cpuid_call(0, 0, &eax, &ebx, &ecx, &edx);
    uint32_t max_leaf = eax;
    memcpy(out->cpu_vendor + 0, &ebx, 4);
    memcpy(out->cpu_vendor + 4, &edx, 4);
    memcpy(out->cpu_vendor + 8, &ecx, 4);
    out->cpu_vendor[12] = '\0';

    if (max_leaf >= 1u) {
        cpuid_call(1, 0, &eax, &ebx, &ecx, &edx);
        uint32_t base_fam = (eax >> 8) & 0xFu;
        uint32_t ext_fam  = (eax >> 20) & 0xFFu;
        uint32_t base_mod = (eax >> 4) & 0xFu;
        uint32_t ext_mod  = (eax >> 16) & 0xFu;
        out->cpu_stepping = eax & 0xFu;
        out->cpu_family   = (base_fam == 0xFu) ? (base_fam + ext_fam) : base_fam;
        out->cpu_model    = (base_fam == 0x6u || base_fam == 0xFu)
                            ? ((ext_mod << 4) | base_mod) : base_mod;
        out->logical_cpus = (edx & (1u << 28)) ? ((ebx >> 16) & 0xFFu) : 1u;
        if (out->logical_cpus == 0) out->logical_cpus = 1u;

        if (edx & (1u << 0))  out->cpu_features |= HW_FEAT_FPU;
        if (edx & (1u << 4))  out->cpu_features |= HW_FEAT_TSC;
        if (edx & (1u << 9))  out->cpu_features |= HW_FEAT_APIC;
        if (edx & (1u << 16)) out->cpu_features |= HW_FEAT_PAT;
        if (edx & (1u << 24)) out->cpu_features |= HW_FEAT_FXSR;
        if (edx & (1u << 25)) out->cpu_features |= HW_FEAT_SSE;
        if (edx & (1u << 26)) out->cpu_features |= HW_FEAT_SSE2;
    } else {
        out->logical_cpus = 1u;
    }

    cpuid_call(0x80000000u, 0, &eax, &ebx, &ecx, &edx);
    uint32_t max_ext = eax;
    if (max_ext >= 0x80000001u) {
        cpuid_call(0x80000001u, 0, &eax, &ebx, &ecx, &edx);
        if (edx & (1u << 20)) out->cpu_features |= HW_FEAT_NX;
        if (edx & (1u << 11)) out->cpu_features |= HW_FEAT_SYSCALL;
        if (edx & (1u << 26)) out->cpu_features |= HW_FEAT_GB1;
    }
    if (max_ext >= 0x80000004u) {
        uint32_t regs[12];
        cpuid_call(0x80000002u, 0, &regs[0], &regs[1], &regs[2], &regs[3]);
        cpuid_call(0x80000003u, 0, &regs[4], &regs[5], &regs[6], &regs[7]);
        cpuid_call(0x80000004u, 0, &regs[8], &regs[9], &regs[10], &regs[11]);
        char raw[49];
        memcpy(raw, regs, 48);
        raw[48] = '\0';
        const char *s = raw;
        while (*s == ' ') s++;
        strncpy(out->cpu_brand, s, sizeof(out->cpu_brand) - 1);
        out->cpu_brand[sizeof(out->cpu_brand) - 1] = '\0';
        for (int i = (int)strlen(out->cpu_brand) - 1; i >= 0 && out->cpu_brand[i] == ' '; i--) {
            out->cpu_brand[i] = '\0';
        }
    }
    if (out->cpu_brand[0] == '\0') {
        strcpy(out->cpu_brand, out->cpu_vendor);
    }

    out->total_pages    = pmm_total_usable_pages();
    out->free_pages     = pmm_free_page_count();
    out->above_4g_pages = pmm_above_4g_pages();
    out->highest_phys   = pmm_highest_phys();
    out->memmap_entries = pmm_memmap_entries();
    out->page_size      = PAGE_SIZE;

    out->fb_width   = fb_width();
    out->fb_height  = fb_height();
    out->fb_pitch   = fb_pitch();
    out->fb_bpp     = (uint32_t)fb_bpp();
    out->fb_r_shift = fb_red_shift();
    out->fb_g_shift = fb_green_shift();
    out->fb_b_shift = fb_blue_shift();
    out->fb_r_size  = fb_red_size();
    out->fb_g_size  = fb_green_size();
    out->fb_b_size  = fb_blue_size();
    out->fb_pat_wc  = vmm_pat_wc_enabled() ? 1u : 0u;

    out->safe_mode      = g_safe_mode ? 1u : 0u;
    out->nodisk         = g_nodisk ? 1u : 0u;
    out->noaudio        = g_noaudio ? 1u : 0u;
    out->ps2_ctrl       = ps2_ctrl_present() ? 1u : 0u;
    out->ps2_kbd        = ps2_kbd_present() ? 1u : 0u;
    out->ps2_mouse      = ps2_mouse_present() ? 1u : 0u;
    out->ac97_ok        = ac97_present() ? 1u : 0u;
    out->ac97_rate      = ac97_sample_rate();
    out->disk_mounted   = vfs_disk_mounted() ? 1u : 0u;
    out->skipped_drives = vfs_skipped_drive_count();
    strncpy(out->disk_status, vfs_disk_status(), sizeof(out->disk_status) - 1);

    int acnt = ata_drive_count();
    if (acnt > (int)HWINFO_MAX_ATA) acnt = (int)HWINFO_MAX_ATA;
    out->ata_count = (uint32_t)acnt;
    for (int i = 0; i < acnt; i++) {
        struct ata_drive_info d;
        if (ata_get_drive(i, &d)) {
            out->ata[i].channel    = d.channel;
            out->ata[i].slave      = d.slave;
            out->ata[i].lba48      = d.lba48 ? 1u : 0u;
            out->ata[i].mounted_rw = d.mounted_rw ? 1u : 0u;
            out->ata[i].sectors    = d.sectors;
            strncpy(out->ata[i].model, d.model, sizeof(out->ata[i].model) - 1);
            strncpy(out->ata[i].label, d.label, sizeof(out->ata[i].label) - 1);
        }
    }

    int pcnt = pci_device_count();
    if (pcnt > (int)HWINFO_MAX_PCI) pcnt = (int)HWINFO_MAX_PCI;
    out->pci_count = (uint32_t)pcnt;
    for (int i = 0; i < pcnt; i++) {
        struct pci_device p;
        if (pci_get_device(i, &p)) {
            out->pci[i].bus        = p.bus;
            out->pci[i].slot       = p.slot;
            out->pci[i].func       = p.func;
            out->pci[i].class_code = p.class_code;
            out->pci[i].subclass   = p.subclass;
            out->pci[i].prog_if    = p.prog_if;
            out->pci[i].irq_line   = p.irq_line;
            out->pci[i].vendor_id  = p.vendor_id;
            out->pci[i].device_id  = p.device_id;
        }
    }
}
