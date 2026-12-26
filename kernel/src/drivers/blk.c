#include "drivers/blk.h"

#include "arch/spinlock.h"
#include "lib/string.h"

static spinlock_t g_blk_lock = SPINLOCK_INIT;
static struct blk_device g_devs[BLK_MAX_DEVICES];
static int g_dev_count = 0;
static int g_rw_dev = -1;

void blk_init(void) {
    uint64_t irq = spin_lock_irqsave(&g_blk_lock);
    memset(g_devs, 0, sizeof(g_devs));
    g_dev_count = 0;
    g_rw_dev = -1;
    spin_unlock_irqrestore(&g_blk_lock, irq);
}

int blk_register(const char *name, enum blk_transport trans, uint64_t sectors,
                 const char *model, void *ctx,
                 blk_read_fn read_fn, blk_write_fn write_fn, blk_flush_fn flush_fn) {
    if (read_fn == NULL || sectors == 0) {
        return -1;
    }
    uint64_t irq = spin_lock_irqsave(&g_blk_lock);
    int slot = -1;
    for (int i = 0; i < BLK_MAX_DEVICES; i++) {
        if (!g_devs[i].present) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        spin_unlock_irqrestore(&g_blk_lock, irq);
        return -1;
    }
    struct blk_device *d = &g_devs[slot];
    memset(d, 0, sizeof(*d));
    d->present = true;
    d->transport = trans;
    d->sectors = sectors;
    d->sector_size = BLK_SECTOR_SIZE;
    d->ctx = ctx;
    d->read = read_fn;
    d->write_noflush = write_fn;
    d->flush = flush_fn;
    if (name != NULL) {
        strncpy(d->name, name, sizeof(d->name) - 1);
    }
    if (model != NULL) {
        strncpy(d->model, model, sizeof(d->model) - 1);
    }
    if (slot + 1 > g_dev_count) {
        g_dev_count = slot + 1;
    }
    spin_unlock_irqrestore(&g_blk_lock, irq);
    return slot;
}

void blk_unregister_ctx(void *ctx) {
    if (ctx == NULL) return;
    uint64_t irq = spin_lock_irqsave(&g_blk_lock);
    for (int i = 0; i < BLK_MAX_DEVICES; i++) {
        if (g_devs[i].present && g_devs[i].ctx == ctx) {
            g_devs[i].present = false;
            g_devs[i].mounted_rw = false;
            if (g_rw_dev == i) {
                g_rw_dev = -1;
            }
        }
    }
    spin_unlock_irqrestore(&g_blk_lock, irq);
}

int blk_device_count(void) {
    return g_dev_count;
}

bool blk_get_device(int idx, struct blk_device *out) {
    if (idx < 0 || idx >= BLK_MAX_DEVICES || out == NULL) {
        return false;
    }
    uint64_t irq = spin_lock_irqsave(&g_blk_lock);
    bool ok = g_devs[idx].present;
    if (ok) {
        *out = g_devs[idx];
    }
    spin_unlock_irqrestore(&g_blk_lock, irq);
    return ok;
}

void blk_set_label(int idx, const char *label, bool mounted_rw) {
    if (idx < 0 || idx >= BLK_MAX_DEVICES) return;
    uint64_t irq = spin_lock_irqsave(&g_blk_lock);
    if (g_devs[idx].present) {
        if (label != NULL) {
            strncpy(g_devs[idx].label, label, sizeof(g_devs[idx].label) - 1);
            g_devs[idx].label[sizeof(g_devs[idx].label) - 1] = '\0';
        } else {
            g_devs[idx].label[0] = '\0';
        }
        g_devs[idx].mounted_rw = mounted_rw;
    }
    spin_unlock_irqrestore(&g_blk_lock, irq);
}

bool blk_select_rw_device(int idx) {
    if (idx < 0 || idx >= BLK_MAX_DEVICES) return false;
    uint64_t irq = spin_lock_irqsave(&g_blk_lock);
    if (!g_devs[idx].present) {
        spin_unlock_irqrestore(&g_blk_lock, irq);
        return false;
    }
    g_rw_dev = idx;
    g_devs[idx].mounted_rw = true;
    spin_unlock_irqrestore(&g_blk_lock, irq);
    return true;
}

int blk_active_rw_device(void) {
    return g_rw_dev;
}

bool blk_writes_enabled(void) {
    return g_rw_dev >= 0 && g_rw_dev < BLK_MAX_DEVICES && g_devs[g_rw_dev].present;
}

bool blk_read_device(int idx, uint64_t lba, uint32_t count, void *buf) {
    if (idx < 0 || idx >= BLK_MAX_DEVICES || buf == NULL || count == 0) {
        return false;
    }
    struct blk_device d;
    if (!blk_get_device(idx, &d) || d.read == NULL) {
        return false;
    }
    if (lba >= d.sectors || count > d.sectors - lba) {
        return false;
    }
    return d.read(d.ctx, lba, count, buf);
}

bool blk_read_sectors(uint64_t lba, uint32_t count, void *buf) {
    int rw = g_rw_dev;
    if (rw < 0) return false;
    return blk_read_device(rw, lba, count, buf);
}

bool blk_write_sectors_noflush(uint64_t lba, uint32_t count, const void *buf) {
    /* HARD SAFETY LOCK: refuse all writes unless explicitly unlocked on BRUNOS64. */
    int rw = g_rw_dev;
    if (rw < 0 || buf == NULL || count == 0) {
        return false;
    }
    struct blk_device d;
    if (!blk_get_device(rw, &d) || !d.mounted_rw || d.write_noflush == NULL) {
        return false;
    }
    if (lba >= d.sectors || count > d.sectors - lba) {
        return false;
    }
    return d.write_noflush(d.ctx, lba, count, buf);
}

bool blk_flush(void) {
    int rw = g_rw_dev;
    if (rw < 0) return false;
    struct blk_device d;
    if (!blk_get_device(rw, &d) || !d.mounted_rw) {
        return false;
    }
    return (d.flush != NULL) ? d.flush(d.ctx) : true;
}
