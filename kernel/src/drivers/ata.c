#include "drivers/ata.h"

#include "arch/io.h"
#include "arch/spinlock.h"
#include "drivers/blk.h"
#include "lib/kprintf.h"
#include "lib/string.h"

/* ATA register offsets from channel I/O base */
#define ATA_REG_DATA      0u
#define ATA_REG_ERROR     1u
#define ATA_REG_SECCOUNT  2u
#define ATA_REG_LBA0      3u
#define ATA_REG_LBA1      4u
#define ATA_REG_LBA2      5u
#define ATA_REG_HDDEVSEL  6u
#define ATA_REG_COMMAND   7u
#define ATA_REG_STATUS    7u

/* ATA status bits */
#define ATA_SR_BSY        0x80u
#define ATA_SR_DRDY       0x40u
#define ATA_SR_DF         0x20u
#define ATA_SR_DRQ        0x08u
#define ATA_SR_ERR        0x01u

/* ATA commands */
#define ATA_CMD_READ_PIO      0x20u
#define ATA_CMD_READ_PIO_EXT  0x24u
#define ATA_CMD_WRITE_PIO     0x30u
#define ATA_CMD_WRITE_PIO_EXT 0x34u
#define ATA_CMD_CACHE_FLUSH   0xE7u
#define ATA_CMD_CACHE_FLUSH_E 0xEAu
#define ATA_CMD_IDENTIFY      0xECu

#define ATA_MAX_POLL      250000u
#define ATA_MAX_BURST     128u

struct ata_channel {
    uint16_t base;
    uint16_t ctrl;
};

static const struct ata_channel g_channels[2] = {
    { 0x1F0u, 0x3F6u }, /* Primary */
    { 0x170u, 0x376u }, /* Secondary */
};

static spinlock_t g_ata_lock = SPINLOCK_INIT;
static struct ata_drive_info g_drives[ATA_MAX_DRIVES];
static int  g_drive_count   = 0;
static int  g_active_drive  = -1;
static bool g_write_enabled = false;

static void ata_delay_400ns(uint16_t ctrl) {
    (void)inb(ctrl);
    (void)inb(ctrl);
    (void)inb(ctrl);
    (void)inb(ctrl);
}

static bool ata_wait_bsy_clear(uint16_t base) {
    for (uint32_t i = 0; i < ATA_MAX_POLL; i++) {
        uint8_t st = inb((uint16_t)(base + ATA_REG_STATUS));
        if (st == 0xFFu) {
            return false; /* Floating bus — no device responding */
        }
        if ((st & ATA_SR_BSY) == 0) {
            return true;
        }
        if ((i & 0x3FFu) == 0) {
            io_wait();
        }
    }
    return false;
}

static bool ata_wait_drq(uint16_t base) {
    for (uint32_t i = 0; i < ATA_MAX_POLL; i++) {
        uint8_t st = inb((uint16_t)(base + ATA_REG_STATUS));
        if (st == 0xFFu) {
            return false;
        }
        if (st & ATA_SR_BSY) {
            if ((i & 0x3FFu) == 0) io_wait();
            continue;
        }
        if (st & (ATA_SR_ERR | ATA_SR_DF)) {
            return false;
        }
        if (st & ATA_SR_DRQ) {
            return true;
        }
    }
    return false;
}

static bool ata_probe_slot(uint8_t ch, uint8_t slave, struct ata_drive_info *out) {
    uint16_t base = g_channels[ch].base;
    uint16_t ctrl = g_channels[ch].ctrl;

    /* Disable ATA IRQs on this channel (nIEN = 1) so PIO polling stays silent. */
    outb(ctrl, 0x02u);
    io_wait();

    uint8_t floating = inb((uint16_t)(base + ATA_REG_STATUS));
    if (floating == 0xFFu) {
        return false;
    }

    outb((uint16_t)(base + ATA_REG_HDDEVSEL), (uint8_t)(0xA0u | (slave << 4)));
    ata_delay_400ns(ctrl);

    /* Recheck floating status after drive select */
    floating = inb((uint16_t)(base + ATA_REG_STATUS));
    if (floating == 0xFFu || floating == 0x00u) {
        return false;
    }

    outb((uint16_t)(base + ATA_REG_SECCOUNT), 0);
    outb((uint16_t)(base + ATA_REG_LBA0), 0);
    outb((uint16_t)(base + ATA_REG_LBA1), 0);
    outb((uint16_t)(base + ATA_REG_LBA2), 0);
    outb((uint16_t)(base + ATA_REG_COMMAND), ATA_CMD_IDENTIFY);
    ata_delay_400ns(ctrl);

    uint8_t st = inb((uint16_t)(base + ATA_REG_STATUS));
    if (st == 0 || st == 0xFFu) {
        return false;
    }

    if (!ata_wait_bsy_clear(base)) {
        kprintf("[WARN] ATA ch=%u/%u IDENTIFY BSY timeout; skipping\n",
                (unsigned)ch, (unsigned)slave);
        return false;
    }

    uint8_t lba1 = inb((uint16_t)(base + ATA_REG_LBA1));
    uint8_t lba2 = inb((uint16_t)(base + ATA_REG_LBA2));
    if ((lba1 == 0x14u && lba2 == 0xEBu) || (lba1 == 0x69u && lba2 == 0x96u)) {
        /* ATAPI device (e.g. CD-ROM) — skip. */
        return false;
    }
    if (lba1 != 0 || lba2 != 0) {
        return false;
    }

    if (!ata_wait_drq(base)) {
        kprintf("[WARN] ATA ch=%u/%u IDENTIFY DRQ timeout; skipping\n",
                (unsigned)ch, (unsigned)slave);
        return false;
    }

    uint16_t id[256];
    insw((uint16_t)(base + ATA_REG_DATA), id, 256);

    memset(out, 0, sizeof(*out));
    for (int i = 0; i < 20; i++) {
        uint16_t w = id[27 + i];
        out->model[i * 2]     = (char)(w >> 8);
        out->model[i * 2 + 1] = (char)(w & 0xFFu);
    }
    out->model[40] = '\0';
    for (int i = 39; i >= 0 && out->model[i] == ' '; i--) {
        out->model[i] = '\0';
    }

    uint64_t lba28 = (uint64_t)id[60] | ((uint64_t)id[61] << 16);
    bool has_lba48 = (id[83] & (1u << 10)) != 0;
    uint64_t lba48 = 0;
    if (has_lba48) {
        lba48 = (uint64_t)id[100] |
                ((uint64_t)id[101] << 16) |
                ((uint64_t)id[102] << 32) |
                ((uint64_t)id[103] << 48);
    }

    uint64_t total = (has_lba48 && lba48 > 0) ? lba48 : lba28;
    if (total == 0) {
        return false;
    }

    out->present   = true;
    out->lba48     = (has_lba48 && lba48 >= 0x10000000ULL);
    out->channel   = ch;
    out->slave     = slave;
    out->io_base   = base;
    out->ctrl_base = ctrl;
    out->sectors   = total;
    out->mounted_rw = false;
    out->label[0]  = '\0';
    return true;
}

static bool ata_blk_read(void *ctx, uint64_t lba, uint32_t count, void *buf) {
    int idx = (int)(uintptr_t)ctx;
    return ata_read_drive(idx, lba, count, buf);
}

static bool ata_blk_write_noflush(void *ctx, uint64_t lba, uint32_t count, const void *buf) {
    int idx = (int)(uintptr_t)ctx;
    if (!ata_select_rw_drive(idx)) return false;
    return ata_write_sectors_noflush(lba, count, buf);
}

static bool ata_blk_flush(void *ctx) {
    int idx = (int)(uintptr_t)ctx;
    if (g_active_drive != idx) return false;
    return ata_flush();
}

void ata_init(void) {
    memset(g_drives, 0, sizeof(g_drives));
    g_drive_count = 0;
    g_active_drive = -1;
    g_write_enabled = false;

    for (uint8_t ch = 0; ch < 2; ch++) {
        for (uint8_t slave = 0; slave < 2; slave++) {
            if (g_drive_count >= ATA_MAX_DRIVES) break;
            struct ata_drive_info d;
            if (ata_probe_slot(ch, slave, &d)) {
                int idx = g_drive_count;
                g_drives[idx] = d;
                char name[16];
                ksnprintf(name, sizeof(name), "ata%d", idx);
                (void)blk_register(name, BLK_TRANS_ATA, d.sectors,
                                   d.model[0] ? d.model : "ATA-HDD",
                                   (void *)(uintptr_t)idx,
                                   ata_blk_read, ata_blk_write_noflush, ata_blk_flush);
                kprintf("[OK] ATA drive %d: %s (%lu sectors, %lu MiB, ch=%u/%u%s)\n",
                        idx,
                        d.model[0] ? d.model : "ATA-HDD",
                        d.sectors,
                        (d.sectors * ATA_SECTOR_SIZE) / (1024ULL * 1024ULL),
                        (unsigned)ch, (unsigned)slave,
                        d.lba48 ? ", LBA48" : ", LBA28");
                g_drive_count++;
            }
        }
    }
    if (g_drive_count == 0) {
        kprintf("[INFO] No ATA HDD detected\n");
    }
}

bool ata_present(void) {
    return g_active_drive >= 0 && g_active_drive < g_drive_count;
}

int ata_drive_count(void) {
    return g_drive_count;
}

bool ata_get_drive(int idx, struct ata_drive_info *out) {
    if (idx < 0 || idx >= g_drive_count || out == NULL) {
        return false;
    }
    *out = g_drives[idx];
    return true;
}

void ata_set_drive_label(int idx, const char *label, bool mounted_rw) {
    if (idx < 0 || idx >= g_drive_count) return;
    if (label != NULL) {
        strncpy(g_drives[idx].label, label, sizeof(g_drives[idx].label) - 1);
        g_drives[idx].label[sizeof(g_drives[idx].label) - 1] = '\0';
    } else {
        g_drives[idx].label[0] = '\0';
    }
    g_drives[idx].mounted_rw = mounted_rw;
}

bool ata_select_rw_drive(int idx) {
    if (idx < 0 || idx >= g_drive_count || !g_drives[idx].present) {
        return false;
    }
    uint64_t irq = spin_lock_irqsave(&g_ata_lock);
    g_active_drive = idx;
    g_write_enabled = true;
    g_drives[idx].mounted_rw = true;
    spin_unlock_irqrestore(&g_ata_lock, irq);
    return true;
}

int ata_active_rw_drive(void) {
    return g_active_drive;
}

bool ata_writes_enabled(void) {
    return g_write_enabled;
}

uint64_t ata_sector_count(void) {
    return ata_present() ? g_drives[g_active_drive].sectors : 0;
}

const char *ata_model(void) {
    return ata_present() ? g_drives[g_active_drive].model : "";
}

static void ata_issue_cmd_locked(const struct ata_drive_info *d, uint64_t lba, uint32_t count, bool write) {
    outb(d->ctrl_base, 0x02u); /* keep nIEN=1 */

    if (d->lba48 || lba >= 0x0FFFFFFFULL) {
        uint8_t sel = (uint8_t)(0x40u | (d->slave << 4));
        outb((uint16_t)(d->io_base + ATA_REG_HDDEVSEL), sel);
        ata_delay_400ns(d->ctrl_base);

        outb((uint16_t)(d->io_base + ATA_REG_SECCOUNT), (uint8_t)((count >> 8) & 0xFFu));
        outb((uint16_t)(d->io_base + ATA_REG_LBA0),     (uint8_t)((lba >> 24) & 0xFFu));
        outb((uint16_t)(d->io_base + ATA_REG_LBA1),     (uint8_t)((lba >> 32) & 0xFFu));
        outb((uint16_t)(d->io_base + ATA_REG_LBA2),     (uint8_t)((lba >> 40) & 0xFFu));

        outb((uint16_t)(d->io_base + ATA_REG_SECCOUNT), (uint8_t)(count & 0xFFu));
        outb((uint16_t)(d->io_base + ATA_REG_LBA0),     (uint8_t)(lba & 0xFFu));
        outb((uint16_t)(d->io_base + ATA_REG_LBA1),     (uint8_t)((lba >> 8) & 0xFFu));
        outb((uint16_t)(d->io_base + ATA_REG_LBA2),     (uint8_t)((lba >> 16) & 0xFFu));

        outb((uint16_t)(d->io_base + ATA_REG_COMMAND),
             write ? ATA_CMD_WRITE_PIO_EXT : ATA_CMD_READ_PIO_EXT);
    } else {
        uint8_t sel = (uint8_t)(0xE0u | (d->slave << 4) | ((lba >> 24) & 0x0Fu));
        outb((uint16_t)(d->io_base + ATA_REG_HDDEVSEL), sel);
        ata_delay_400ns(d->ctrl_base);

        outb((uint16_t)(d->io_base + ATA_REG_SECCOUNT), (uint8_t)(count & 0xFFu));
        outb((uint16_t)(d->io_base + ATA_REG_LBA0),     (uint8_t)(lba & 0xFFu));
        outb((uint16_t)(d->io_base + ATA_REG_LBA1),     (uint8_t)((lba >> 8) & 0xFFu));
        outb((uint16_t)(d->io_base + ATA_REG_LBA2),     (uint8_t)((lba >> 16) & 0xFFu));

        outb((uint16_t)(d->io_base + ATA_REG_COMMAND),
             write ? ATA_CMD_WRITE_PIO : ATA_CMD_READ_PIO);
    }
    ata_delay_400ns(d->ctrl_base);
}

bool ata_read_drive(int idx, uint64_t lba, uint32_t count, void *buf) {
    if (idx < 0 || idx >= g_drive_count || buf == NULL || count == 0) {
        return false;
    }
    const struct ata_drive_info *d = &g_drives[idx];
    if (!d->present || lba >= d->sectors || count > d->sectors - lba) {
        return false;
    }

    uint8_t *dst = (uint8_t *)buf;
    uint32_t rem = count;
    uint64_t cur = lba;

    uint64_t irq = spin_lock_irqsave(&g_ata_lock);
    while (rem > 0) {
        uint32_t burst = (rem > ATA_MAX_BURST) ? ATA_MAX_BURST : rem;
        if (!ata_wait_bsy_clear(d->io_base)) {
            spin_unlock_irqrestore(&g_ata_lock, irq);
            return false;
        }
        ata_issue_cmd_locked(d, cur, burst, false);
        for (uint32_t i = 0; i < burst; i++) {
            if (!ata_wait_drq(d->io_base)) {
                spin_unlock_irqrestore(&g_ata_lock, irq);
                return false;
            }
            insw((uint16_t)(d->io_base + ATA_REG_DATA), dst, 256);
            dst += ATA_SECTOR_SIZE;
        }
        cur += burst;
        rem -= burst;
    }
    spin_unlock_irqrestore(&g_ata_lock, irq);
    return true;
}

bool ata_read_sectors(uint64_t lba, uint32_t count, void *buf) {
    if (!ata_present()) {
        return false;
    }
    return ata_read_drive(g_active_drive, lba, count, buf);
}

bool ata_write_sectors_noflush(uint64_t lba, uint32_t count, const void *buf) {
    /* HARD SAFETY LOCK: never write unless a BRUNOS64 volume was explicitly selected! */
    if (!g_write_enabled || !ata_present() || buf == NULL || count == 0) {
        return false;
    }
    const struct ata_drive_info *d = &g_drives[g_active_drive];
    if (!d->mounted_rw || lba >= d->sectors || count > d->sectors - lba) {
        return false;
    }

    const uint8_t *src = (const uint8_t *)buf;
    uint32_t rem = count;
    uint64_t cur = lba;

    uint64_t irq = spin_lock_irqsave(&g_ata_lock);
    while (rem > 0) {
        uint32_t burst = (rem > ATA_MAX_BURST) ? ATA_MAX_BURST : rem;
        if (!ata_wait_bsy_clear(d->io_base)) {
            spin_unlock_irqrestore(&g_ata_lock, irq);
            return false;
        }
        ata_issue_cmd_locked(d, cur, burst, true);
        for (uint32_t i = 0; i < burst; i++) {
            if (!ata_wait_drq(d->io_base)) {
                spin_unlock_irqrestore(&g_ata_lock, irq);
                return false;
            }
            outsw((uint16_t)(d->io_base + ATA_REG_DATA), src, 256);
            src += ATA_SECTOR_SIZE;
        }
        cur += burst;
        rem -= burst;
    }
    spin_unlock_irqrestore(&g_ata_lock, irq);
    return true;
}

bool ata_flush(void) {
    if (!g_write_enabled || !ata_present()) {
        return false;
    }
    const struct ata_drive_info *d = &g_drives[g_active_drive];
    if (!d->mounted_rw) {
        return false;
    }
    uint64_t irq = spin_lock_irqsave(&g_ata_lock);
    if (!ata_wait_bsy_clear(d->io_base)) {
        spin_unlock_irqrestore(&g_ata_lock, irq);
        return false;
    }
    outb((uint16_t)(d->io_base + ATA_REG_COMMAND),
         d->lba48 ? ATA_CMD_CACHE_FLUSH_E : ATA_CMD_CACHE_FLUSH);
    ata_delay_400ns(d->ctrl_base);
    bool ok = ata_wait_bsy_clear(d->io_base);
    spin_unlock_irqrestore(&g_ata_lock, irq);
    return ok;
}

bool ata_write_sectors(uint64_t lba, uint32_t count, const void *buf) {
    return ata_write_sectors_noflush(lba, count, buf) && ata_flush();
}
