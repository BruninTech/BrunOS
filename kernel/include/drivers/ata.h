#ifndef BRUNOS_DRIVERS_ATA_H
#define BRUNOS_DRIVERS_ATA_H

#include <stdbool.h>
#include <stdint.h>

#define ATA_SECTOR_SIZE 512u
#define ATA_MAX_DRIVES  4

struct ata_drive_info {
    bool     present;
    bool     lba48;
    uint8_t  channel;
    uint8_t  slave;
    uint16_t io_base;
    uint16_t ctrl_base;
    uint64_t sectors;
    char     model[44];
    char     label[12];
    bool     mounted_rw;
};

void ata_init(void);
bool ata_present(void);
int  ata_drive_count(void);
bool ata_get_drive(int idx, struct ata_drive_info *out);
void ata_set_drive_label(int idx, const char *label, bool mounted_rw);
bool ata_select_rw_drive(int idx);
int  ata_active_rw_drive(void);
bool ata_writes_enabled(void);

uint64_t ata_sector_count(void);
const char *ata_model(void);

bool ata_read_drive(int idx, uint64_t lba, uint32_t count, void *buf);
bool ata_read_sectors(uint64_t lba, uint32_t count, void *buf);
bool ata_write_sectors_noflush(uint64_t lba, uint32_t count, const void *buf);
bool ata_flush(void);
bool ata_write_sectors(uint64_t lba, uint32_t count, const void *buf);

#endif
