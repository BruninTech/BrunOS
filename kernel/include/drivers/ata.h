#ifndef BRUNOS_DRIVERS_ATA_H
#define BRUNOS_DRIVERS_ATA_H

#include <stdbool.h>
#include <stdint.h>

#define ATA_SECTOR_SIZE 512u

void ata_init(void);
bool ata_present(void);
uint64_t ata_sector_count(void);
const char *ata_model(void);

bool ata_read_sectors(uint64_t lba, uint32_t count, void *buf);
bool ata_write_sectors_noflush(uint64_t lba, uint32_t count, const void *buf);
bool ata_flush(void);
bool ata_write_sectors(uint64_t lba, uint32_t count, const void *buf);

#endif
