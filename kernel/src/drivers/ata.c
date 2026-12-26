#include "drivers/ata.h"

#include "arch/io.h"
#include "arch/spinlock.h"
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

#define ATA_MAX_POLL      1000000u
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
static bool g_present = false;
static bool g_lba48 = false;
static uint16_t g_io_base = 0;
static uint16_t g_ctrl_base = 0;
static uint8_t g_slave = 0;
static uint64_t g_sectors = 0;
static char g_model[44];

static void ata_delay_400ns(uint16_t ctrl) {
    (void)inb(ctrl);
    (void)inb(ctrl);
    (void)inb(ctrl);
    (void)inb(ctrl);
}

static bool ata_wait_bsy_clear(uint16_t base) {
    for (uint32_t i = 0; i < ATA_MAX_POLL; i++) {
        if ((inb((uint16_t)(base + ATA_REG_STATUS)) & ATA_SR_BSY) == 0) {
            return true;
        }
    }
    return false;
}

static bool ata_wait_drq(uint16_t base) {
    for (uint32_t i = 0; i < ATA_MAX_POLL; i++) {
        uint8_t st = inb((uint16_t)(base + ATA_REG_STATUS));
        if (st & ATA_SR_BSY) continue;
        if (st & (ATA_SR_ERR | ATA_SR_DF)) return false;
        if (st & ATA_SR_DRQ) return true;
    }
    return false;
}

static bool ata_probe_slot(uint16_t base, uint16_t ctrl, uint8_t slave) {
    /* Disable ATA IRQs on this channel (nIEN = 1) so PIO polling stays silent. */
    outb(ctrl, 0x02u);

    uint8_t floating = inb((uint16_t)(base + ATA_REG_STATUS));
    if (floating == 0xFFu) {
        return false;
    }

    outb((uint16_t)(base + ATA_REG_HDDEVSEL), (uint8_t)(0xA0u | (slave << 4)));
    ata_delay_400ns(ctrl);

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
        return false;
    }

    uint16_t id[256];
    insw((uint16_t)(base + ATA_REG_DATA), id, 256);

    /* Words 27..46 contain the ASCII model string (byte-swapped per word). */
    for (int i = 0; i < 20; i++) {
        uint16_t w = id[27 + i];
        g_model[i * 2]     = (char)(w >> 8);
        g_model[i * 2 + 1] = (char)(w & 0xFFu);
    }
    g_model[40] = '\0';
    for (int i = 39; i >= 0 && g_model[i] == ' '; i--) {
        g_model[i] = '\0';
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

    g_present = true;
    g_lba48 = (has_lba48 && lba48 >= 0x10000000ULL);
    g_io_base = base;
    g_ctrl_base = ctrl;
    g_slave = slave;
    g_sectors = total;
    return true;
}

void ata_init(void) {
    g_present = false;
    g_lba48 = false;
    g_sectors = 0;
    g_model[0] = '\0';

    for (int ch = 0; ch < 2; ch++) {
        for (uint8_t slave = 0; slave < 2; slave++) {
            if (ata_probe_slot(g_channels[ch].base, g_channels[ch].ctrl, slave)) {
                kprintf("[OK] ATA disk: %s (%lu sectors, %lu MiB, ch=%d/%u%s)\n",
                        g_model[0] ? g_model : "ATA-HDD",
                        g_sectors,
                        (g_sectors * ATA_SECTOR_SIZE) / (1024ULL * 1024ULL),
                        ch, (unsigned)slave,
                        g_lba48 ? ", LBA48" : ", LBA28");
                return;
            }
        }
    }
    kprintf("[INFO] No ATA HDD detected\n");
}

bool ata_present(void) {
    return g_present;
}

uint64_t ata_sector_count(void) {
    return g_sectors;
}

const char *ata_model(void) {
    return g_model;
}

static void ata_issue_cmd_locked(uint64_t lba, uint32_t count, bool write) {
    outb(g_ctrl_base, 0x02u); /* keep nIEN=1 */

    if (g_lba48 || lba >= 0x0FFFFFFFULL) {
        uint8_t sel = (uint8_t)(0x40u | (g_slave << 4));
        outb((uint16_t)(g_io_base + ATA_REG_HDDEVSEL), sel);
        ata_delay_400ns(g_ctrl_base);

        outb((uint16_t)(g_io_base + ATA_REG_SECCOUNT), (uint8_t)((count >> 8) & 0xFFu));
        outb((uint16_t)(g_io_base + ATA_REG_LBA0),     (uint8_t)((lba >> 24) & 0xFFu));
        outb((uint16_t)(g_io_base + ATA_REG_LBA1),     (uint8_t)((lba >> 32) & 0xFFu));
        outb((uint16_t)(g_io_base + ATA_REG_LBA2),     (uint8_t)((lba >> 40) & 0xFFu));

        outb((uint16_t)(g_io_base + ATA_REG_SECCOUNT), (uint8_t)(count & 0xFFu));
        outb((uint16_t)(g_io_base + ATA_REG_LBA0),     (uint8_t)(lba & 0xFFu));
        outb((uint16_t)(g_io_base + ATA_REG_LBA1),     (uint8_t)((lba >> 8) & 0xFFu));
        outb((uint16_t)(g_io_base + ATA_REG_LBA2),     (uint8_t)((lba >> 16) & 0xFFu));

        outb((uint16_t)(g_io_base + ATA_REG_COMMAND),
             write ? ATA_CMD_WRITE_PIO_EXT : ATA_CMD_READ_PIO_EXT);
    } else {
        uint8_t sel = (uint8_t)(0xE0u | (g_slave << 4) | ((lba >> 24) & 0x0Fu));
        outb((uint16_t)(g_io_base + ATA_REG_HDDEVSEL), sel);
        ata_delay_400ns(g_ctrl_base);

        outb((uint16_t)(g_io_base + ATA_REG_SECCOUNT), (uint8_t)(count & 0xFFu));
        outb((uint16_t)(g_io_base + ATA_REG_LBA0),     (uint8_t)(lba & 0xFFu));
        outb((uint16_t)(g_io_base + ATA_REG_LBA1),     (uint8_t)((lba >> 8) & 0xFFu));
        outb((uint16_t)(g_io_base + ATA_REG_LBA2),     (uint8_t)((lba >> 16) & 0xFFu));

        outb((uint16_t)(g_io_base + ATA_REG_COMMAND),
             write ? ATA_CMD_WRITE_PIO : ATA_CMD_READ_PIO);
    }
    ata_delay_400ns(g_ctrl_base);
}

bool ata_read_sectors(uint64_t lba, uint32_t count, void *buf) {
    if (!g_present || buf == NULL || count == 0) {
        return false;
    }
    if (lba >= g_sectors || count > g_sectors - lba) {
        return false;
    }

    uint8_t *dst = (uint8_t *)buf;
    uint32_t rem = count;
    uint64_t cur = lba;

    uint64_t irq = spin_lock_irqsave(&g_ata_lock);
    while (rem > 0) {
        uint32_t burst = (rem > ATA_MAX_BURST) ? ATA_MAX_BURST : rem;
        if (!ata_wait_bsy_clear(g_io_base)) {
            spin_unlock_irqrestore(&g_ata_lock, irq);
            return false;
        }
        ata_issue_cmd_locked(cur, burst, false);
        for (uint32_t i = 0; i < burst; i++) {
            if (!ata_wait_drq(g_io_base)) {
                spin_unlock_irqrestore(&g_ata_lock, irq);
                return false;
            }
            insw((uint16_t)(g_io_base + ATA_REG_DATA), dst, 256);
            dst += ATA_SECTOR_SIZE;
        }
        cur += burst;
        rem -= burst;
    }
    spin_unlock_irqrestore(&g_ata_lock, irq);
    return true;
}

bool ata_write_sectors_noflush(uint64_t lba, uint32_t count, const void *buf) {
    if (!g_present || buf == NULL || count == 0) {
        return false;
    }
    if (lba >= g_sectors || count > g_sectors - lba) {
        return false;
    }

    const uint8_t *src = (const uint8_t *)buf;
    uint32_t rem = count;
    uint64_t cur = lba;

    uint64_t irq = spin_lock_irqsave(&g_ata_lock);
    while (rem > 0) {
        uint32_t burst = (rem > ATA_MAX_BURST) ? ATA_MAX_BURST : rem;
        if (!ata_wait_bsy_clear(g_io_base)) {
            spin_unlock_irqrestore(&g_ata_lock, irq);
            return false;
        }
        ata_issue_cmd_locked(cur, burst, true);
        for (uint32_t i = 0; i < burst; i++) {
            if (!ata_wait_drq(g_io_base)) {
                spin_unlock_irqrestore(&g_ata_lock, irq);
                return false;
            }
            outsw((uint16_t)(g_io_base + ATA_REG_DATA), src, 256);
            src += ATA_SECTOR_SIZE;
        }
        cur += burst;
        rem -= burst;
    }
    spin_unlock_irqrestore(&g_ata_lock, irq);
    return true;
}

bool ata_flush(void) {
    if (!g_present) {
        return false;
    }
    uint64_t irq = spin_lock_irqsave(&g_ata_lock);
    if (!ata_wait_bsy_clear(g_io_base)) {
        spin_unlock_irqrestore(&g_ata_lock, irq);
        return false;
    }
    outb((uint16_t)(g_io_base + ATA_REG_COMMAND),
         g_lba48 ? ATA_CMD_CACHE_FLUSH_E : ATA_CMD_CACHE_FLUSH);
    ata_delay_400ns(g_ctrl_base);
    bool ok = ata_wait_bsy_clear(g_io_base);
    spin_unlock_irqrestore(&g_ata_lock, irq);
    return ok;
}

bool ata_write_sectors(uint64_t lba, uint32_t count, const void *buf) {
    return ata_write_sectors_noflush(lba, count, buf) && ata_flush();
}
