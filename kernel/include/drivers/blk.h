#ifndef BRUNOS_DRIVERS_BLK_H
#define BRUNOS_DRIVERS_BLK_H

#include <stdbool.h>
#include <stdint.h>

#define BLK_MAX_DEVICES 8
#define BLK_SECTOR_SIZE 512u

enum blk_transport {
    BLK_TRANS_ATA = 0,
    BLK_TRANS_USB = 1
};

typedef bool (*blk_read_fn)(void *ctx, uint64_t lba, uint32_t count, void *buf);
typedef bool (*blk_write_fn)(void *ctx, uint64_t lba, uint32_t count, const void *buf);
typedef bool (*blk_flush_fn)(void *ctx);

struct blk_device {
    bool               present;
    enum blk_transport transport;
    uint64_t           sectors;
    uint32_t           sector_size;
    char               name[16];
    char               model[44];
    char               label[12];
    bool               mounted_rw;
    void              *ctx;
    blk_read_fn        read;
    blk_write_fn       write_noflush;
    blk_flush_fn       flush;
};

void blk_init(void);
int  blk_register(const char *name, enum blk_transport trans, uint64_t sectors,
                  const char *model, void *ctx,
                  blk_read_fn read_fn, blk_write_fn write_fn, blk_flush_fn flush_fn);
void blk_unregister_ctx(void *ctx);
int  blk_device_count(void);
bool blk_get_device(int idx, struct blk_device *out);
void blk_set_label(int idx, const char *label, bool mounted_rw);

/* HARD SAFETY LOCK: writes are ONLY allowed on the single verified BRUNOS64 device. */
bool blk_select_rw_device(int idx);
int  blk_active_rw_device(void);
bool blk_writes_enabled(void);

bool blk_read_device(int idx, uint64_t lba, uint32_t count, void *buf);
bool blk_read_sectors(uint64_t lba, uint32_t count, void *buf);
bool blk_write_sectors_noflush(uint64_t lba, uint32_t count, const void *buf);
bool blk_flush(void);

#endif
