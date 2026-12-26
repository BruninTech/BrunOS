#include "arch/hwinfo.h"

#include "arch/io.h"
#include "drivers/ac97.h"
#include "drivers/ata.h"
#include "drivers/fb.h"
#include "drivers/pci.h"
#include "drivers/ps2.h"
#include "drivers/usb/usb.h"
#include "fs/vfs.h"
#include "gui/compositor.h"
#include "lib/string.h"
#include "mm/pmm.h"
#include "mm/vmm.h"

#define BRUNOS_KERNEL_VERSION "0.1.0"

static bool     g_safe_mode = false;
static bool     g_nodisk    = false;
static bool     g_noaudio   = false;
static uint32_t g_cached_cpu_mhz = 0;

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

static uint32_t detect_intel_topology_cpus(uint32_t leaf) {
    uint32_t eax, ebx, ecx, edx;
    uint32_t best = 0;
    uint32_t pkg_cpus = 0;
    for (uint32_t sub = 0; sub < 16u; sub++) {
        cpuid_call(leaf, sub, &eax, &ebx, &ecx, &edx);
        uint32_t level_type = (ecx >> 8) & 0xFFu;
        if (level_type == 0u) {
            break;
        }
        uint32_t logical = ebx & 0xFFFFu;
        if (logical > best) {
            best = logical;
        }
        if (level_type == 2u && logical > 0u) {
            pkg_cpus = logical;
        }
    }
    return (pkg_cpus > 0u) ? pkg_cpus : best;
}

static uint32_t detect_logical_cpus(const char *vendor, uint32_t max_leaf,
                                    uint32_t max_ext, uint32_t leaf1_ebx,
                                    uint32_t leaf1_edx) {
    uint32_t eax, ebx, ecx, edx;
    uint32_t count = 0;

    if (strcmp(vendor, "GenuineIntel") == 0) {
        if (max_leaf >= 0x1Fu) {
            count = detect_intel_topology_cpus(0x1Fu);
        }
        if (count == 0u && max_leaf >= 0x0Bu) {
            count = detect_intel_topology_cpus(0x0Bu);
        }
        if (count == 0u && max_leaf >= 0x04u) {
            cpuid_call(0x04u, 0, &eax, &ebx, &ecx, &edx);
            uint32_t cores = ((eax >> 26) & 0x3Fu) + 1u;
            count = cores;
        }
    } else if (strcmp(vendor, "AuthenticAMD") == 0) {
        if (max_ext >= 0x80000008u) {
            cpuid_call(0x80000008u, 0, &eax, &ebx, &ecx, &edx);
            count = (ecx & 0xFFu) + 1u;
        }
    } else {
        if (max_leaf >= 0x0Bu) {
            count = detect_intel_topology_cpus(0x0Bu);
        }
        if (count <= 1u && max_ext >= 0x80000008u) {
            cpuid_call(0x80000008u, 0, &eax, &ebx, &ecx, &edx);
            uint32_t amd_cnt = (ecx & 0xFFu) + 1u;
            if (amd_cnt > count) {
                count = amd_cnt;
            }
        }
    }

    if (count == 0u) {
        count = (leaf1_edx & (1u << 28)) ? ((leaf1_ebx >> 16) & 0xFFu) : 1u;
    }
    return (count == 0u) ? 1u : count;
}

static uint32_t parse_brand_ghz_to_mhz(const char *brand) {
    /* Look for "@ X.XXGHz" or "@ X.XX GHz" inside CPUID brand string. */
    if (brand == NULL) return 0;
    for (const char *p = brand; *p != '\0'; p++) {
        if (*p == '@') {
            p++;
            while (*p == ' ') p++;
            uint32_t whole = 0;
            uint32_t frac = 0;
            uint32_t frac_div = 1;
            int got_digit = 0;
            while (*p >= '0' && *p <= '9') {
                whole = whole * 10u + (uint32_t)(*p - '0');
                got_digit = 1;
                p++;
            }
            if (!got_digit) continue;
            if (*p == '.') {
                p++;
                while (*p >= '0' && *p <= '9' && frac_div < 1000u) {
                    frac = frac * 10u + (uint32_t)(*p - '0');
                    frac_div *= 10u;
                    p++;
                }
                while (*p >= '0' && *p <= '9') p++;
            }
            while (*p == ' ') p++;
            if ((p[0] == 'G' || p[0] == 'g') && (p[1] == 'H' || p[1] == 'h')) {
                return whole * 1000u + (frac * 1000u) / frac_div;
            }
            if ((p[0] == 'M' || p[0] == 'm') && (p[1] == 'H' || p[1] == 'h')) {
                return whole;
            }
        }
    }
    return 0;
}

static uint32_t calibrate_tsc_pit_mhz(void) {
    /* Measure TSC ticks over a 10 ms PIT channel 2 one-shot gate (11932 counts). */
    const uint16_t pit_count = 11932u;
    uint8_t gate = inb(0x61);
    gate = (uint8_t)((gate & ~0x02u) | 0x01u); /* Enable gate, disable speaker */
    outb(0x61, gate);

    /* Channel 2, lobyte/hibyte, mode 0 (interrupt on terminal count), binary. */
    outb(0x43, 0xB0u);
    outb(0x42, (uint8_t)(pit_count & 0xFFu));
    outb(0x42, (uint8_t)((pit_count >> 8) & 0xFFu));

    /* Pulse gate low->high to start one-shot countdown cleanly. */
    outb(0x61, (uint8_t)(gate & ~0x01u));
    io_wait();
    outb(0x61, (uint8_t)(gate | 0x01u));

    uint64_t t0 = rdtsc();
    uint32_t guard = 0;
    while ((inb(0x61) & 0x20u) == 0 && guard < 2000000u) {
        __asm__ volatile("pause");
        guard++;
    }
    uint64_t t1 = rdtsc();
    outb(0x61, (uint8_t)(gate & ~0x03u));

    if (guard >= 2000000u || t1 <= t0) {
        return 0;
    }
    /* elapsed_us = 11932 / 1.193182 = ~10000 us => MHz = delta_tsc / 10000. */
    uint64_t mhz = (t1 - t0) / 10000ULL;
    if (mhz < 100ULL || mhz > 10000ULL) {
        return 0;
    }
    return (uint32_t)mhz;
}

static uint32_t detect_cpu_mhz(uint32_t max_leaf, uint32_t features, const char *brand) {
    if (g_cached_cpu_mhz != 0u) {
        return g_cached_cpu_mhz;
    }

    uint32_t mhz = 0;
    if (max_leaf >= 0x16u) {
        uint32_t eax, ebx, ecx, edx;
        cpuid_call(0x16u, 0, &eax, &ebx, &ecx, &edx);
        uint32_t base = eax & 0xFFFFu;
        if (base >= 100u && base <= 10000u) {
            mhz = base;
        }
    }
    if (mhz == 0u && (features & HW_FEAT_TSC)) {
        mhz = calibrate_tsc_pit_mhz();
    }
    if (mhz == 0u) {
        mhz = parse_brand_ghz_to_mhz(brand);
    }
    g_cached_cpu_mhz = mhz;
    return mhz;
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
    uint32_t leaf1_ebx = 0;
    uint32_t leaf1_edx = 0;

    cpuid_call(0, 0, &eax, &ebx, &ecx, &edx);
    uint32_t max_leaf = eax;
    memcpy(out->cpu_vendor + 0, &ebx, 4);
    memcpy(out->cpu_vendor + 4, &edx, 4);
    memcpy(out->cpu_vendor + 8, &ecx, 4);
    out->cpu_vendor[12] = '\0';

    if (max_leaf >= 1u) {
        cpuid_call(1, 0, &eax, &ebx, &ecx, &edx);
        leaf1_ebx = ebx;
        leaf1_edx = edx;
        uint32_t base_fam = (eax >> 8) & 0xFu;
        uint32_t ext_fam  = (eax >> 20) & 0xFFu;
        uint32_t base_mod = (eax >> 4) & 0xFu;
        uint32_t ext_mod  = (eax >> 16) & 0xFu;
        out->cpu_stepping = eax & 0xFu;
        out->cpu_family   = (base_fam == 0xFu) ? (base_fam + ext_fam) : base_fam;
        out->cpu_model    = (base_fam == 0x6u || base_fam == 0xFu)
                            ? ((ext_mod << 4) | base_mod) : base_mod;

        if (edx & (1u << 0))  out->cpu_features |= HW_FEAT_FPU;
        if (edx & (1u << 4))  out->cpu_features |= HW_FEAT_TSC;
        if (edx & (1u << 9))  out->cpu_features |= HW_FEAT_APIC;
        if (edx & (1u << 16)) out->cpu_features |= HW_FEAT_PAT;
        if (edx & (1u << 24)) out->cpu_features |= HW_FEAT_FXSR;
        if (edx & (1u << 25)) out->cpu_features |= HW_FEAT_SSE;
        if (edx & (1u << 26)) out->cpu_features |= HW_FEAT_SSE2;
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

    out->logical_cpus = detect_logical_cpus(out->cpu_vendor, max_leaf, max_ext,
                                            leaf1_ebx, leaf1_edx);
    out->cpu_mhz = detect_cpu_mhz(max_leaf, out->cpu_features, out->cpu_brand);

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
    out->gui_active = gui_is_initialized() ? 1u : 0u;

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
    strncpy(out->kernel_version, BRUNOS_KERNEL_VERSION, sizeof(out->kernel_version) - 1);
    usb_get_counts(&out->usb_xhci_count, &out->usb_kbd_count,
                   &out->usb_mouse_count, &out->usb_msc_count);
    out->fs_count = vfs_get_mount_stats(out->fs, HWINFO_MAX_FS);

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
