#include "fs/fat32.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "drivers/ata.h"
#include "drivers/blk.h"
#include "drivers/rtc.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "uapi/syscall.h"

#define FAT32_EOC          0x0FFFFFF8u
#define FAT32_EOC_WRITE    0x0FFFFFFFu
#define FAT32_MASK         0x0FFFFFFFu

#define ATTR_READ_ONLY     0x01u
#define ATTR_HIDDEN        0x02u
#define ATTR_SYSTEM        0x04u
#define ATTR_VOLUME_ID     0x08u
#define ATTR_DIRECTORY     0x10u
#define ATTR_ARCHIVE       0x20u
#define ATTR_LFN           0x0Fu

#define FAT32_MAX_LFN_LEN  127u
#define FAT32_MAX_SLOTS    12u /* 10 LFN + 1 SFN + spare */

struct fat32_bpb {
    uint8_t  jmp[3];
    uint8_t  oem[8];
    uint16_t bytes_per_sector;
    uint8_t  sectors_per_cluster;
    uint16_t reserved_sectors;
    uint8_t  num_fats;
    uint16_t root_entry_count;
    uint16_t total_sectors_16;
    uint8_t  media;
    uint16_t fat_size_16;
    uint16_t sectors_per_track;
    uint16_t num_heads;
    uint32_t hidden_sectors;
    uint32_t total_sectors_32;
    uint32_t fat_size_32;
    uint16_t ext_flags;
    uint16_t fs_version;
    uint32_t root_cluster;
    uint16_t fs_info;
    uint16_t backup_boot_sector;
    uint8_t  reserved[12];
    uint8_t  drive_number;
    uint8_t  reserved1;
    uint8_t  boot_signature;
    uint32_t volume_id;
    uint8_t  volume_label[11];
    uint8_t  fs_type[8];
} __attribute__((packed));

struct fat32_fsinfo {
    uint32_t lead_sig;      /* 0x41615252 */
    uint8_t  reserved1[480];
    uint32_t struct_sig;    /* 0x61417272 */
    uint32_t free_count;
    uint32_t next_free;
    uint8_t  reserved2[12];
    uint32_t trail_sig;     /* 0xAA550000 */
} __attribute__((packed));

struct fat32_dirent {
    uint8_t  name[11];
    uint8_t  attr;
    uint8_t  nt_res;
    uint8_t  crt_time_tenth;
    uint16_t crt_time;
    uint16_t crt_date;
    uint16_t lst_acc_date;
    uint16_t fst_clus_hi;
    uint16_t wrt_time;
    uint16_t wrt_date;
    uint16_t fst_clus_lo;
    uint32_t file_size;
} __attribute__((packed));

struct fat32_lfn_entry {
    uint8_t  order;
    uint16_t name1[5];
    uint8_t  attr;
    uint8_t  type;
    uint8_t  checksum;
    uint16_t name2[6];
    uint16_t fst_clus_lo;
    uint16_t name3[2];
} __attribute__((packed));

struct mbr_part {
    uint8_t  status;
    uint8_t  chs_first[3];
    uint8_t  type;
    uint8_t  chs_last[3];
    uint32_t lba_start;
    uint32_t sector_count;
} __attribute__((packed));

struct fat32_fs {
    uint64_t part_lba;
    uint32_t bytes_per_sector;
    uint32_t sectors_per_cluster;
    uint32_t cluster_bytes;
    uint32_t reserved_sectors;
    uint32_t num_fats;
    uint32_t fat_size_sectors;
    uint32_t fat_start_lba;
    uint32_t data_start_lba;
    uint32_t total_clusters;
    uint32_t root_cluster;
    uint16_t fsinfo_sector;
    uint32_t free_count;
    uint32_t next_free_hint;
    bool     has_fsinfo;
    bool     fsinfo_dirty;
    /* Small 1-sector FAT writeback cache to avoid redundant disk reads/writes */
    uint32_t cached_fat_sec;
    uint8_t  fat_sec_buf[512];
    bool     fat_sec_valid;
    bool     fat_sec_dirty;
    uint8_t  dir_sec_buf[512];
};

struct fat32_node {
    uint32_t refcount;
    uint32_t parent_cluster;
    uint32_t entry_cluster;   /* cluster holding SFN */
    uint32_t entry_offset;    /* byte offset within entry_cluster of SFN */
    uint32_t lfn_start_cluster;
    uint32_t lfn_start_offset;
    uint32_t lfn_entry_count; /* number of LFN slots immediately before SFN */
    uint32_t first_cluster;
    uint32_t size;
    uint8_t  attr;
    uint8_t  sfn[11];
    char     name[VFS_NAME_MAX];
    struct fat32_node *next;
};

struct fat32_handle {
    struct fat32_node *node;
    uint32_t cur_cluster;
    uint32_t cur_cluster_idx;
    bool     cur_valid;
    uint32_t dir_scan_cluster;
    uint32_t dir_scan_idx;
};

static struct fat32_fs g_fs;
static struct fat32_node *g_open_nodes = NULL;

static const char *k_strchr(const char *s, int c) {
    char target = (char)c;
    for (; *s != '\0'; s++) {
        if (*s == target) return s;
    }
    return (target == '\0') ? s : NULL;
}

static const char *k_strrchr(const char *s, int c) {
    char target = (char)c;
    const char *last = NULL;
    for (; *s != '\0'; s++) {
        if (*s == target) last = s;
    }
    return (target == '\0') ? s : last;
}

static int tolower_ascii(int c) {
    return (c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c;
}

static int toupper_ascii(int c) {
    return (c >= 'a' && c <= 'z') ? (c - 'a' + 'A') : c;
}

static int strcasecmp_ascii(const char *a, const char *b) {
    while (*a && tolower_ascii((unsigned char)*a) == tolower_ascii((unsigned char)*b)) {
        a++;
        b++;
    }
    return tolower_ascii((unsigned char)*a) - tolower_ascii((unsigned char)*b);
}

static inline uint32_t sfn_cluster(const struct fat32_dirent *de) {
    return ((uint32_t)de->fst_clus_hi << 16) | (uint32_t)de->fst_clus_lo;
}

static inline void sfn_set_cluster(struct fat32_dirent *de, uint32_t cl) {
    de->fst_clus_hi = (uint16_t)(cl >> 16);
    de->fst_clus_lo = (uint16_t)(cl & 0xFFFFu);
}

static uint64_t cluster_to_lba(const struct fat32_fs *fs, uint32_t cluster) {
    return fs->part_lba + (uint64_t)fs->data_start_lba +
           (uint64_t)(cluster - 2u) * (uint64_t)fs->sectors_per_cluster;
}

static bool valid_cluster(const struct fat32_fs *fs, uint32_t cluster) {
    return cluster >= 2u && cluster < (fs->total_clusters + 2u);
}

static uint8_t lfn_checksum(const uint8_t sfn[11]) {
    uint8_t sum = 0;
    for (int i = 0; i < 11; i++) {
        sum = (uint8_t)(((sum & 1u) ? 0x80u : 0u) + (sum >> 1) + sfn[i]);
    }
    return sum;
}

static void fat_get_now(uint16_t *out_time, uint16_t *out_date) {
    struct brunos_time_info ti;
    rtc_get_info(&ti);
    uint32_t year = ti.year;
    if (year < 1980u) year = 1980u;
    if (year > 2107u) year = 2107u;
    uint32_t month = (ti.month >= 1u && ti.month <= 12u) ? ti.month : 1u;
    uint32_t day = (ti.day >= 1u && ti.day <= 31u) ? ti.day : 1u;
    uint16_t date = (uint16_t)(((year - 1980u) << 9) | (month << 5) | day);
    uint16_t time = (uint16_t)((ti.hour << 11) | (ti.minute << 5) | (ti.second >> 1));
    *out_time = time;
    *out_date = date;
}

static void fat32_update_fsinfo(struct fat32_fs *fs) {
    if (!fs->has_fsinfo) {
        return;
    }
    uint8_t sec[512];
    uint64_t lba = fs->part_lba + (uint64_t)fs->fsinfo_sector;
    if (!blk_read_sectors(lba, 1, sec)) {
        return;
    }
    struct fat32_fsinfo *info = (struct fat32_fsinfo *)sec;
    if (info->lead_sig != 0x41615252u || info->struct_sig != 0x61417272u ||
        info->trail_sig != 0xAA550000u) {
        return;
    }
    info->free_count = fs->free_count;
    info->next_free = fs->next_free_hint;
    (void)blk_write_sectors_noflush(lba, 1, sec);
}

static bool fat_flush_cached_sec(struct fat32_fs *fs) {
    if (!fs->fat_sec_valid || !fs->fat_sec_dirty) {
        return true;
    }
    for (uint32_t f = 0; f < fs->num_fats; f++) {
        uint64_t lba = fs->part_lba + (uint64_t)fs->fat_start_lba +
                       (uint64_t)f * (uint64_t)fs->fat_size_sectors +
                       (uint64_t)fs->cached_fat_sec;
        if (!blk_write_sectors_noflush(lba, 1, fs->fat_sec_buf)) {
            fs->fat_sec_valid = false;
            fs->fat_sec_dirty = false;
            return false;
        }
    }
    fs->fat_sec_dirty = false;
    return true;
}

static void fat_sync_fs(struct fat32_fs *fs) {
    (void)fat_flush_cached_sec(fs);
    if (fs->fsinfo_dirty) {
        fat32_update_fsinfo(fs);
        fs->fsinfo_dirty = false;
    }
    (void)blk_flush();
}

static bool fat_read_sector_cached(struct fat32_fs *fs, uint32_t fat_sec_idx) {
    if (fs->fat_sec_valid && fs->cached_fat_sec == fat_sec_idx) {
        return true;
    }
    if (!fat_flush_cached_sec(fs)) {
        return false;
    }
    uint64_t lba = fs->part_lba + (uint64_t)fs->fat_start_lba + (uint64_t)fat_sec_idx;
    if (!blk_read_sectors(lba, 1, fs->fat_sec_buf)) {
        fs->fat_sec_valid = false;
        return false;
    }
    fs->cached_fat_sec = fat_sec_idx;
    fs->fat_sec_valid = true;
    fs->fat_sec_dirty = false;
    return true;
}

static bool fat_get_entry(struct fat32_fs *fs, uint32_t cluster, uint32_t *out_val) {
    if (!valid_cluster(fs, cluster)) {
        return false;
    }
    uint32_t byte_off = cluster * 4u;
    uint32_t fat_sec = byte_off / 512u;
    uint32_t sec_off = byte_off % 512u;
    if (fat_sec >= fs->fat_size_sectors) {
        return false;
    }
    if (!fat_read_sector_cached(fs, fat_sec)) {
        return false;
    }
    uint32_t raw;
    memcpy(&raw, fs->fat_sec_buf + sec_off, 4);
    *out_val = raw & FAT32_MASK;
    return true;
}

static bool fat_set_entry(struct fat32_fs *fs, uint32_t cluster, uint32_t value) {
    if (!valid_cluster(fs, cluster)) {
        return false;
    }
    uint32_t byte_off = cluster * 4u;
    uint32_t fat_sec = byte_off / 512u;
    uint32_t sec_off = byte_off % 512u;
    if (fat_sec >= fs->fat_size_sectors) {
        return false;
    }
    if (!fat_read_sector_cached(fs, fat_sec)) {
        return false;
    }

    uint32_t raw;
    memcpy(&raw, fs->fat_sec_buf + sec_off, 4);
    uint32_t updated = (raw & ~FAT32_MASK) | (value & FAT32_MASK);
    memcpy(fs->fat_sec_buf + sec_off, &updated, 4);
    fs->fat_sec_dirty = true;
    return true;
}

static bool fat_zero_cluster(struct fat32_fs *fs, uint32_t cluster) {
    uint8_t zero[512];
    memset(zero, 0, sizeof(zero));
    uint64_t lba = cluster_to_lba(fs, cluster);
    for (uint32_t s = 0; s < fs->sectors_per_cluster; s++) {
        if (!blk_write_sectors_noflush(lba + s, 1, zero)) {
            return false;
        }
    }
    return true;
}

static uint32_t fat_alloc_cluster(struct fat32_fs *fs, uint32_t prev_cluster, bool zero) {
    uint32_t start = fs->next_free_hint;
    if (!valid_cluster(fs, start)) {
        start = 2u;
    }

    uint32_t end = fs->total_clusters + 2u;
    for (uint32_t pass = 0; pass < 2u; pass++) {
        uint32_t lo = (pass == 0) ? start : 2u;
        uint32_t hi = (pass == 0) ? end : start;
        for (uint32_t c = lo; c < hi; c++) {
            uint32_t val = 0;
            if (!fat_get_entry(fs, c, &val)) {
                return 0;
            }
            if (val == 0) {
                if (!fat_set_entry(fs, c, FAT32_EOC_WRITE)) {
                    return 0;
                }
                if (prev_cluster != 0) {
                    if (!fat_set_entry(fs, prev_cluster, c)) {
                        (void)fat_set_entry(fs, c, 0);
                        return 0;
                    }
                }
                if (zero && !fat_zero_cluster(fs, c)) {
                    if (prev_cluster != 0) {
                        (void)fat_set_entry(fs, prev_cluster, FAT32_EOC_WRITE);
                    }
                    (void)fat_set_entry(fs, c, 0);
                    return 0;
                }
                if (fs->free_count > 0) {
                    fs->free_count--;
                }
                fs->next_free_hint = (c + 1u < end) ? (c + 1u) : 2u;
                fs->fsinfo_dirty = true;
                return c;
            }
        }
    }
    return 0;
}

static void fat_free_chain(struct fat32_fs *fs, uint32_t first_cluster) {
    uint32_t c = first_cluster;
    uint32_t limit = fs->total_clusters + 2u;
    bool changed = false;

    while (valid_cluster(fs, c) && limit-- > 0) {
        uint32_t next = 0;
        if (!fat_get_entry(fs, c, &next)) {
            break;
        }
        if (fat_set_entry(fs, c, 0)) {
            fs->free_count++;
            if (c < fs->next_free_hint || !valid_cluster(fs, fs->next_free_hint)) {
                fs->next_free_hint = c;
            }
            changed = true;
        }
        if (next >= FAT32_EOC || next == 0) {
            break;
        }
        c = next;
    }

    if (changed) {
        fs->fsinfo_dirty = true;
        fat_sync_fs(fs);
    }
}

static bool fat_read_dir_entry(struct fat32_fs *fs, uint32_t cluster, uint32_t offset,
                               struct fat32_dirent *out_de) {
    uint32_t sec_in_cl = offset / 512u;
    uint32_t off_in_sec = offset % 512u;
    uint64_t lba = cluster_to_lba(fs, cluster) + sec_in_cl;
    if (!blk_read_sectors(lba, 1, fs->dir_sec_buf)) {
        return false;
    }
    memcpy(out_de, fs->dir_sec_buf + off_in_sec, 32);
    return true;
}

static bool fat_write_dir_entry(struct fat32_fs *fs, uint32_t cluster, uint32_t offset,
                                const struct fat32_dirent *de) {
    uint32_t sec_in_cl = offset / 512u;
    uint32_t off_in_sec = offset % 512u;
    uint64_t lba = cluster_to_lba(fs, cluster) + sec_in_cl;
    if (!blk_read_sectors(lba, 1, fs->dir_sec_buf)) {
        return false;
    }
    memcpy(fs->dir_sec_buf + off_in_sec, de, 32);
    return blk_write_sectors_noflush(lba, 1, fs->dir_sec_buf);
}

static void sfn_to_name(const uint8_t sfn[11], char out[VFS_NAME_MAX]) {
    int pos = 0;
    int base_end = 8;
    while (base_end > 0 && sfn[base_end - 1] == ' ') base_end--;
    for (int i = 0; i < base_end; i++) {
        uint8_t c = sfn[i];
        if (i == 0 && c == 0x05u) c = 0xE5u;
        out[pos++] = (char)c;
    }
    int ext_end = 3;
    while (ext_end > 0 && sfn[8 + ext_end - 1] == ' ') ext_end--;
    if (ext_end > 0) {
        out[pos++] = '.';
        for (int i = 0; i < ext_end; i++) {
            out[pos++] = (char)sfn[8 + i];
        }
    }
    out[pos] = '\0';
}

static void lfn_extract_chars(const struct fat32_lfn_entry *lfn, char *buf, uint32_t max_len) {
    uint32_t seq = (uint32_t)(lfn->order & 0x1Fu);
    if (seq == 0) return;
    uint32_t base = (seq - 1u) * 13u;
    uint16_t chars[13];
    for (int i = 0; i < 5; i++) chars[i] = lfn->name1[i];
    for (int i = 0; i < 6; i++) chars[5 + i] = lfn->name2[i];
    for (int i = 0; i < 2; i++) chars[11 + i] = lfn->name3[i];

    for (int i = 0; i < 13; i++) {
        uint32_t idx = base + (uint32_t)i;
        if (idx + 1u >= max_len) break;
        uint16_t ch = chars[i];
        if (ch == 0x0000u) {
            buf[idx] = '\0';
            break;
        }
        if (ch == 0xFFFFu) {
            break;
        }
        buf[idx] = (ch <= 0x00FFu) ? (char)ch : '?';
    }
}

struct dir_slot {
    uint32_t cluster;
    uint32_t offset;
};

struct found_entry {
    struct dir_slot sfn_slot;
    struct dir_slot lfn_slots[16];
    uint32_t lfn_count;
    struct fat32_dirent de;
    char name[VFS_NAME_MAX];
};

static bool fat_find_in_dir(struct fat32_fs *fs, uint32_t dir_cluster,
                            const char *target_name, struct found_entry *out) {
    uint32_t cl = dir_cluster;
    uint32_t entries_per_cl = fs->cluster_bytes / 32u;
    char lfn_buf[FAT32_MAX_LFN_LEN + 1];
    uint8_t lfn_cksum = 0;
    bool lfn_active = false;
    struct dir_slot lfn_slots[16];
    uint32_t lfn_count = 0;
    uint32_t limit = fs->total_clusters + 2u;

    while (valid_cluster(fs, cl) && limit-- > 0) {
        for (uint32_t idx = 0; idx < entries_per_cl; idx++) {
            uint32_t off = idx * 32u;
            struct fat32_dirent de;
            if (!fat_read_dir_entry(fs, cl, off, &de)) {
                return false;
            }
            if (de.name[0] == 0x00u) {
                return false;
            }
            if (de.name[0] == 0xE5u) {
                lfn_active = false;
                lfn_count = 0;
                continue;
            }
            if (de.attr == ATTR_LFN) {
                const struct fat32_lfn_entry *lfn = (const struct fat32_lfn_entry *)&de;
                if (lfn->order & 0x40u) {
                    memset(lfn_buf, 0, sizeof(lfn_buf));
                    lfn_cksum = lfn->checksum;
                    lfn_active = true;
                    lfn_count = 0;
                } else if (!lfn_active || lfn->checksum != lfn_cksum) {
                    lfn_active = false;
                    lfn_count = 0;
                    continue;
                }
                if (lfn_count < 16u) {
                    lfn_slots[lfn_count++] = (struct dir_slot){ cl, off };
                }
                lfn_extract_chars(lfn, lfn_buf, sizeof(lfn_buf));
                continue;
            }
            if (de.attr & ATTR_VOLUME_ID) {
                lfn_active = false;
                lfn_count = 0;
                continue;
            }

            char candidate[VFS_NAME_MAX];
            bool used_lfn = false;
            if (lfn_active && lfn_checksum(de.name) == lfn_cksum && lfn_buf[0] != '\0') {
                strncpy(candidate, lfn_buf, VFS_NAME_MAX - 1);
                candidate[VFS_NAME_MAX - 1] = '\0';
                used_lfn = true;
            } else {
                sfn_to_name(de.name, candidate);
            }

            if (strcasecmp_ascii(candidate, target_name) == 0) {
                out->sfn_slot = (struct dir_slot){ cl, off };
                out->de = de;
                strcpy(out->name, candidate);
                if (used_lfn) {
                    out->lfn_count = lfn_count;
                    for (uint32_t i = 0; i < lfn_count; i++) {
                        out->lfn_slots[i] = lfn_slots[i];
                    }
                } else {
                    out->lfn_count = 0;
                }
                return true;
            }

            lfn_active = false;
            lfn_count = 0;
        }

        uint32_t next = 0;
        if (!fat_get_entry(fs, cl, &next) || next >= FAT32_EOC || next == 0) {
            break;
        }
        cl = next;
    }
    return false;
}

static bool fat_is_valid_sfn_char(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return true;
    if (c >= '0' && c <= '9') return true;
    if (k_strchr("$%'-_@~`!(){}^#&", (int)c) != NULL) return true;
    return false;
}

static bool fat_sfn_exists(struct fat32_fs *fs, uint32_t dir_cluster, const uint8_t sfn[11]) {
    uint32_t cl = dir_cluster;
    uint32_t entries_per_cl = fs->cluster_bytes / 32u;
    uint32_t limit = fs->total_clusters + 2u;

    while (valid_cluster(fs, cl) && limit-- > 0) {
        for (uint32_t idx = 0; idx < entries_per_cl; idx++) {
            struct fat32_dirent de;
            if (!fat_read_dir_entry(fs, cl, idx * 32u, &de)) {
                return false;
            }
            if (de.name[0] == 0x00u) return false;
            if (de.name[0] == 0xE5u || de.attr == ATTR_LFN || (de.attr & ATTR_VOLUME_ID)) continue;
            if (memcmp(de.name, sfn, 11) == 0) return true;
        }
        uint32_t next = 0;
        if (!fat_get_entry(fs, cl, &next) || next >= FAT32_EOC || next == 0) break;
        cl = next;
    }
    return false;
}

static bool fat_generate_sfn(struct fat32_fs *fs, uint32_t dir_cluster,
                             const char *name, uint8_t out_sfn[11]) {
    memset(out_sfn, ' ', 11);

    const char *dot = k_strrchr(name, '.');
    const char *ext_src = (dot != NULL && dot != name) ? (dot + 1) : "";
    size_t base_len = (dot != NULL && dot != name) ? (size_t)(dot - name) : strlen(name);

    char base_clean[64];
    size_t bpos = 0;
    for (size_t i = 0; i < base_len && bpos < sizeof(base_clean) - 1; i++) {
        unsigned char c = (unsigned char)toupper_ascii((unsigned char)name[i]);
        if (c == ' ' || c == '.') continue;
        base_clean[bpos++] = fat_is_valid_sfn_char(c) ? (char)c : '_';
    }
    if (bpos == 0) {
        base_clean[bpos++] = '_';
    }
    base_clean[bpos] = '\0';

    size_t epos = 0;
    for (size_t i = 0; ext_src[i] != '\0' && epos < 3; i++) {
        unsigned char c = (unsigned char)toupper_ascii((unsigned char)ext_src[i]);
        if (c == ' ' || c == '.') continue;
        out_sfn[8 + epos++] = (uint8_t)(fat_is_valid_sfn_char(c) ? c : '_');
    }

    /* Try direct uppercase 8.3 first if it fits without truncation or extra dots. */
    bool fits_direct = (base_len <= 8 && strlen(ext_src) <= 3 && bpos == base_len);
    if (fits_direct) {
        uint8_t direct[11];
        memcpy(direct, out_sfn, 11);
        for (size_t i = 0; i < bpos; i++) direct[i] = (uint8_t)base_clean[i];
        if (!fat_sfn_exists(fs, dir_cluster, direct)) {
            memcpy(out_sfn, direct, 11);
            return true;
        }
    }

    /* Generate ~N numeric tail up to 99999. */
    for (uint32_t n = 1; n < 100000u; n++) {
        char tail[8];
        int tlen = ksnprintf(tail, sizeof(tail), "~%u", n);
        size_t keep = (bpos < (size_t)(8 - tlen)) ? bpos : (size_t)(8 - tlen);
        uint8_t cand[11];
        memcpy(cand, out_sfn, 11);
        for (size_t i = 0; i < keep; i++) cand[i] = (uint8_t)base_clean[i];
        for (int i = 0; i < tlen; i++) cand[keep + (size_t)i] = (uint8_t)tail[i];
        if (!fat_sfn_exists(fs, dir_cluster, cand)) {
            memcpy(out_sfn, cand, 11);
            return true;
        }
    }
    return false;
}

static bool fat_find_free_slots(struct fat32_fs *fs, uint32_t dir_cluster,
                                uint32_t needed, struct dir_slot *out_slots) {
    uint32_t cl = dir_cluster;
    uint32_t prev = 0;
    uint32_t entries_per_cl = fs->cluster_bytes / 32u;
    uint32_t run = 0;
    uint32_t limit = fs->total_clusters + 2u;

    while (valid_cluster(fs, cl) && limit-- > 0) {
        for (uint32_t idx = 0; idx < entries_per_cl; idx++) {
            uint32_t off = idx * 32u;
            struct fat32_dirent de;
            if (!fat_read_dir_entry(fs, cl, off, &de)) {
                return false;
            }
            if (de.name[0] == 0x00u || de.name[0] == 0xE5u) {
                out_slots[run++] = (struct dir_slot){ cl, off };
                if (run == needed) {
                    return true;
                }
            } else {
                run = 0;
            }
        }
        prev = cl;
        uint32_t next = 0;
        if (!fat_get_entry(fs, cl, &next)) {
            return false;
        }
        if (next >= FAT32_EOC || next == 0) {
            break;
        }
        cl = next;
    }

    /* Extend directory by allocating a zeroed cluster (and another if needed). */
    while (run < needed) {
        uint32_t new_cl = fat_alloc_cluster(fs, prev, true);
        if (new_cl == 0) {
            return false;
        }
        prev = new_cl;
        for (uint32_t idx = 0; idx < entries_per_cl && run < needed; idx++) {
            out_slots[run++] = (struct dir_slot){ new_cl, idx * 32u };
        }
    }
    return true;
}

static bool fat_create_entry(struct fat32_fs *fs, uint32_t dir_cluster,
                             const char *name, uint8_t attr,
                             uint32_t first_cluster, uint32_t file_size,
                             struct found_entry *out) {
    size_t nlen = strlen(name);
    if (nlen == 0 || nlen > FAT32_MAX_LFN_LEN) {
        return false;
    }

    uint8_t sfn[11];
    if (!fat_generate_sfn(fs, dir_cluster, name, sfn)) {
        return false;
    }

    uint32_t lfn_count = (uint32_t)((nlen + 12u) / 13u);
    if (lfn_count > 10u) {
        return false;
    }
    uint32_t total_slots = lfn_count + 1u;
    struct dir_slot slots[FAT32_MAX_SLOTS];
    if (!fat_find_free_slots(fs, dir_cluster, total_slots, slots)) {
        return false;
    }

    uint8_t cksum = lfn_checksum(sfn);
    /* Write LFN entries in reverse order (last ordinal first with 0x40 flag). */
    for (uint32_t i = 0; i < lfn_count; i++) {
        uint32_t ord = lfn_count - i;
        struct fat32_lfn_entry lfn;
        memset(&lfn, 0xFF, sizeof(lfn));
        lfn.order = (uint8_t)(ord | ((i == 0) ? 0x40u : 0u));
        lfn.attr = ATTR_LFN;
        lfn.type = 0;
        lfn.checksum = cksum;
        lfn.fst_clus_lo = 0;

        uint32_t base = (ord - 1u) * 13u;
        uint16_t chars[13];
        for (int k = 0; k < 13; k++) {
            uint32_t idx = base + (uint32_t)k;
            if (idx < nlen) {
                chars[k] = (uint16_t)(unsigned char)name[idx];
            } else if (idx == nlen) {
                chars[k] = 0x0000u;
            } else {
                chars[k] = 0xFFFFu;
            }
        }
        for (int k = 0; k < 5; k++) lfn.name1[k] = chars[k];
        for (int k = 0; k < 6; k++) lfn.name2[k] = chars[5 + k];
        for (int k = 0; k < 2; k++) lfn.name3[k] = chars[11 + k];

        if (!fat_write_dir_entry(fs, slots[i].cluster, slots[i].offset,
                                 (const struct fat32_dirent *)&lfn)) {
            return false;
        }
    }

    uint16_t t = 0, d = 0;
    fat_get_now(&t, &d);

    struct fat32_dirent de;
    memset(&de, 0, sizeof(de));
    memcpy(de.name, sfn, 11);
    de.attr = attr;
    de.crt_time = t;
    de.crt_date = d;
    de.lst_acc_date = d;
    de.wrt_time = t;
    de.wrt_date = d;
    sfn_set_cluster(&de, first_cluster);
    de.file_size = file_size;

    struct dir_slot sfn_slot = slots[lfn_count];
    if (!fat_write_dir_entry(fs, sfn_slot.cluster, sfn_slot.offset, &de)) {
        return false;
    }

    if (out != NULL) {
        out->sfn_slot = sfn_slot;
        out->lfn_count = lfn_count;
        for (uint32_t i = 0; i < lfn_count; i++) {
            out->lfn_slots[i] = slots[i];
        }
        out->de = de;
        strcpy(out->name, name);
    }
    return true;
}

static void fat_mark_deleted(struct fat32_fs *fs, const struct found_entry *fe) {
    struct fat32_dirent de;
    for (uint32_t i = 0; i < fe->lfn_count; i++) {
        if (fat_read_dir_entry(fs, fe->lfn_slots[i].cluster, fe->lfn_slots[i].offset, &de)) {
            de.name[0] = 0xE5u;
            (void)fat_write_dir_entry(fs, fe->lfn_slots[i].cluster, fe->lfn_slots[i].offset, &de);
        }
    }
    if (fat_read_dir_entry(fs, fe->sfn_slot.cluster, fe->sfn_slot.offset, &de)) {
        de.name[0] = 0xE5u;
        (void)fat_write_dir_entry(fs, fe->sfn_slot.cluster, fe->sfn_slot.offset, &de);
    }
}

static bool fat_dir_is_empty(struct fat32_fs *fs, uint32_t dir_cluster) {
    uint32_t cl = dir_cluster;
    uint32_t entries_per_cl = fs->cluster_bytes / 32u;
    uint32_t limit = fs->total_clusters + 2u;

    while (valid_cluster(fs, cl) && limit-- > 0) {
        for (uint32_t idx = 0; idx < entries_per_cl; idx++) {
            struct fat32_dirent de;
            if (!fat_read_dir_entry(fs, cl, idx * 32u, &de)) {
                return false;
            }
            if (de.name[0] == 0x00u) return true;
            if (de.name[0] == 0xE5u || de.attr == ATTR_LFN || (de.attr & ATTR_VOLUME_ID)) {
                continue;
            }
            if (memcmp(de.name, ".          ", 11) == 0 ||
                memcmp(de.name, "..         ", 11) == 0) {
                continue;
            }
            return false;
        }
        uint32_t next = 0;
        if (!fat_get_entry(fs, cl, &next) || next >= FAT32_EOC || next == 0) break;
        cl = next;
    }
    return true;
}

static int64_t fat_resolve_path(struct fat32_fs *fs, const char *rel_path,
                                bool *out_is_root, struct found_entry *out_fe,
                                uint32_t *out_parent_cl) {
    if (rel_path == NULL || rel_path[0] == '\0' || strcmp(rel_path, "/") == 0) {
        if (out_is_root) *out_is_root = true;
        if (out_parent_cl) *out_parent_cl = fs->root_cluster;
        return 0;
    }
    if (out_is_root) *out_is_root = false;

    uint32_t cur_cl = fs->root_cluster;
    const char *p = rel_path;
    while (*p == '/') p++;

    for (;;) {
        char seg[VFS_NAME_MAX];
        size_t len = 0;
        while (*p != '\0' && *p != '/') {
            if (len + 1 >= VFS_NAME_MAX) {
                return -BRUNOS_ENAMETOOLONG;
            }
            seg[len++] = *p++;
        }
        seg[len] = '\0';
        while (*p == '/') p++;

        struct found_entry fe;
        if (!fat_find_in_dir(fs, cur_cl, seg, &fe)) {
            return -BRUNOS_ENOENT;
        }
        if (*p == '\0') {
            if (out_parent_cl) *out_parent_cl = cur_cl;
            if (out_fe) *out_fe = fe;
            return 0;
        }
        if ((fe.de.attr & ATTR_DIRECTORY) == 0) {
            return -BRUNOS_ENOTDIR;
        }
        cur_cl = sfn_cluster(&fe.de);
        if (cur_cl == 0) cur_cl = fs->root_cluster;
    }
}

static int64_t fat_resolve_parent(struct fat32_fs *fs, const char *rel_path,
                                  uint32_t *out_parent_cl, char out_leaf[VFS_NAME_MAX]) {
    if (rel_path == NULL || rel_path[0] == '\0' || strcmp(rel_path, "/") == 0) {
        return -BRUNOS_EINVAL;
    }
    uint32_t cur_cl = fs->root_cluster;
    const char *p = rel_path;
    while (*p == '/') p++;

    for (;;) {
        char seg[VFS_NAME_MAX];
        size_t len = 0;
        while (*p != '\0' && *p != '/') {
            if (len + 1 >= VFS_NAME_MAX) {
                return -BRUNOS_ENAMETOOLONG;
            }
            seg[len++] = *p++;
        }
        seg[len] = '\0';
        while (*p == '/') p++;

        if (*p == '\0') {
            if (len == 0 || strcmp(seg, ".") == 0 || strcmp(seg, "..") == 0) {
                return -BRUNOS_EINVAL;
            }
            *out_parent_cl = cur_cl;
            strcpy(out_leaf, seg);
            return 0;
        }

        struct found_entry fe;
        if (!fat_find_in_dir(fs, cur_cl, seg, &fe)) {
            return -BRUNOS_ENOENT;
        }
        if ((fe.de.attr & ATTR_DIRECTORY) == 0) {
            return -BRUNOS_ENOTDIR;
        }
        cur_cl = sfn_cluster(&fe.de);
        if (cur_cl == 0) cur_cl = fs->root_cluster;
    }
}

static struct fat32_node *fat_get_or_create_node(const struct found_entry *fe,
                                                 uint32_t parent_cl, bool is_root,
                                                 uint32_t root_cl) {
    if (!is_root) {
        for (struct fat32_node *n = g_open_nodes; n != NULL; n = n->next) {
            if (n->entry_cluster == fe->sfn_slot.cluster &&
                n->entry_offset == fe->sfn_slot.offset) {
                n->refcount++;
                return n;
            }
        }
    } else {
        for (struct fat32_node *n = g_open_nodes; n != NULL; n = n->next) {
            if (n->entry_cluster == 0 && n->first_cluster == root_cl) {
                n->refcount++;
                return n;
            }
        }
    }

    struct fat32_node *n = (struct fat32_node *)kmalloc(sizeof(struct fat32_node));
    if (n == NULL) {
        return NULL;
    }
    memset(n, 0, sizeof(*n));
    n->refcount = 1;
    if (is_root) {
        n->parent_cluster = root_cl;
        n->entry_cluster = 0;
        n->first_cluster = root_cl;
        n->attr = ATTR_DIRECTORY;
        strcpy(n->name, "/");
    } else {
        n->parent_cluster = parent_cl;
        n->entry_cluster = fe->sfn_slot.cluster;
        n->entry_offset = fe->sfn_slot.offset;
        n->first_cluster = sfn_cluster(&fe->de);
        n->size = fe->de.file_size;
        n->attr = fe->de.attr;
        memcpy(n->sfn, fe->de.name, 11);
        strcpy(n->name, fe->name);
    }
    n->next = g_open_nodes;
    g_open_nodes = n;
    return n;
}

static void fat_flush_node_meta(struct fat32_fs *fs, struct fat32_node *n) {
    if (n == NULL || n->entry_cluster == 0 || (n->attr & ATTR_DIRECTORY)) {
        return;
    }
    struct fat32_dirent de;
    if (!fat_read_dir_entry(fs, n->entry_cluster, n->entry_offset, &de)) {
        return;
    }
    uint16_t t = 0, d = 0;
    fat_get_now(&t, &d);
    sfn_set_cluster(&de, n->first_cluster);
    de.file_size = n->size;
    de.wrt_time = t;
    de.wrt_date = d;
    de.lst_acc_date = d;
    (void)fat_write_dir_entry(fs, n->entry_cluster, n->entry_offset, &de);
}

static void fat_release_node(struct fat32_fs *fs, struct fat32_node *node) {
    if (node == NULL) return;
    if (node->refcount > 0) node->refcount--;
    if (node->refcount > 0) return;

    fat_flush_node_meta(fs, node);

    struct fat32_node **pp = &g_open_nodes;
    while (*pp != NULL) {
        if (*pp == node) {
            *pp = node->next;
            break;
        }
        pp = &(*pp)->next;
    }
    kfree(node);
}

/* =========================================================================
 * VFS Operations
 * ========================================================================= */
static int64_t fat32_open_op(void *fs_data, const char *rel_path, uint32_t flags,
                             bool must_be_dir, struct vfs_file *out_file) {
    struct fat32_fs *fs = (struct fat32_fs *)fs_data;
    bool is_root = false;
    struct found_entry fe;
    uint32_t parent_cl = fs->root_cluster;

    int64_t rc = fat_resolve_path(fs, rel_path, &is_root, &fe, &parent_cl);
    if (rc == -BRUNOS_ENOENT) {
        if ((flags & VFS_O_CREAT) == 0 || must_be_dir) {
            return -BRUNOS_ENOENT;
        }
        char leaf[VFS_NAME_MAX];
        rc = fat_resolve_parent(fs, rel_path, &parent_cl, leaf);
        if (rc < 0) return rc;
        if (!fat_create_entry(fs, parent_cl, leaf, ATTR_ARCHIVE, 0, 0, &fe)) {
            return -BRUNOS_ENOMEM;
        }
        fat_sync_fs(fs);
        is_root = false;
    } else if (rc < 0) {
        return rc;
    }

    bool is_dir = is_root || ((fe.de.attr & ATTR_DIRECTORY) != 0);
    if (must_be_dir && !is_dir) {
        return -BRUNOS_ENOTDIR;
    }
    uint32_t acc = flags & VFS_O_ACCMODE;
    if (is_dir && (acc == VFS_O_WRONLY || acc == VFS_O_RDWR || (flags & VFS_O_TRUNC) != 0)) {
        return -BRUNOS_EISDIR;
    }

    struct fat32_node *node = fat_get_or_create_node(&fe, parent_cl, is_root, fs->root_cluster);
    if (node == NULL) {
        return -BRUNOS_ENOMEM;
    }

    if (!is_dir && (flags & VFS_O_TRUNC) != 0) {
        if (node->first_cluster != 0) {
            fat_free_chain(fs, node->first_cluster);
            node->first_cluster = 0;
        }
        node->size = 0;
        fat_flush_node_meta(fs, node);
        fat_sync_fs(fs);
    }

    struct fat32_handle *h = (struct fat32_handle *)kmalloc(sizeof(struct fat32_handle));
    if (h == NULL) {
        fat_release_node(fs, node);
        return -BRUNOS_ENOMEM;
    }
    memset(h, 0, sizeof(*h));
    h->node = node;
    h->dir_scan_cluster = is_dir ? node->first_cluster : 0;

    out_file->node = h;
    out_file->type = is_dir ? VFS_TYPE_DIR : VFS_TYPE_FILE;
    out_file->offset = ((flags & VFS_O_APPEND) != 0 && !is_dir) ? (uint64_t)node->size : 0;
    return 0;
}

static bool fat_seek_cluster(struct fat32_fs *fs, struct fat32_handle *h,
                             uint32_t target_idx, bool allocate, uint32_t *out_cluster) {
    struct fat32_node *n = h->node;
    if (n->first_cluster == 0) {
        if (!allocate) return false;
        uint32_t cl = fat_alloc_cluster(fs, 0, false);
        if (cl == 0) return false;
        n->first_cluster = cl;
        h->cur_cluster = cl;
        h->cur_cluster_idx = 0;
        h->cur_valid = true;
    }

    uint32_t cl = n->first_cluster;
    uint32_t idx = 0;
    if (h->cur_valid && target_idx >= h->cur_cluster_idx) {
        cl = h->cur_cluster;
        idx = h->cur_cluster_idx;
    }

    while (idx < target_idx) {
        uint32_t next = 0;
        if (!fat_get_entry(fs, cl, &next)) {
            return false;
        }
        if (next >= FAT32_EOC || next == 0) {
            if (!allocate) return false;
            next = fat_alloc_cluster(fs, cl, false);
            if (next == 0) return false;
        }
        cl = next;
        idx++;
    }

    h->cur_cluster = cl;
    h->cur_cluster_idx = idx;
    h->cur_valid = true;
    *out_cluster = cl;
    return true;
}

static int64_t fat32_read_op(struct vfs_file *file, void *buf, size_t len) {
    struct fat32_fs *fs = (struct fat32_fs *)file->fs_data;
    struct fat32_handle *h = (struct fat32_handle *)file->node;
    struct fat32_node *n = h->node;

    if (n->attr & ATTR_DIRECTORY) {
        return -BRUNOS_EISDIR;
    }
    if (file->offset >= (uint64_t)n->size || len == 0) {
        return 0;
    }

    uint64_t avail = (uint64_t)n->size - file->offset;
    size_t to_read = (avail < (uint64_t)len) ? (size_t)avail : len;
    uint8_t *dst = (uint8_t *)buf;
    size_t done = 0;
    uint8_t sec_buf[512];

    while (done < to_read) {
        uint32_t cl_idx = (uint32_t)(file->offset / fs->cluster_bytes);
        uint32_t off_in_cl = (uint32_t)(file->offset % fs->cluster_bytes);
        uint32_t sec_in_cl = off_in_cl / 512u;
        uint32_t off_in_sec = off_in_cl % 512u;

        uint32_t cl = 0;
        if (!fat_seek_cluster(fs, h, cl_idx, false, &cl)) {
            break;
        }
        uint64_t lba = cluster_to_lba(fs, cl) + sec_in_cl;
        size_t rem_in_req = to_read - done;

        /* Fast multi-sector direct read with contiguous cluster-run coalescing. */
        if (off_in_sec == 0 && rem_in_req >= 512u) {
            uint32_t max_secs = (uint32_t)(rem_in_req / 512u);
            if (max_secs > 128u) max_secs = 128u;
            uint32_t run_secs = fs->sectors_per_cluster - sec_in_cl;
            if (run_secs > max_secs) run_secs = max_secs;

            uint32_t cur_cl_idx = cl_idx;
            uint32_t last_cl = cl;
            while (run_secs < max_secs) {
                uint32_t next_cl = 0;
                if (!fat_seek_cluster(fs, h, cur_cl_idx + 1u, false, &next_cl)) {
                    break;
                }
                if (next_cl != last_cl + 1u) {
                    break;
                }
                last_cl = next_cl;
                cur_cl_idx++;
                uint32_t add = max_secs - run_secs;
                if (add > fs->sectors_per_cluster) add = fs->sectors_per_cluster;
                run_secs += add;
            }

            if (!blk_read_sectors(lba, run_secs, dst + done)) {
                return (done > 0) ? (int64_t)done : -BRUNOS_EINVAL;
            }
            size_t bytes = (size_t)run_secs * 512u;
            done += bytes;
            file->offset += bytes;
        } else {
            if (!blk_read_sectors(lba, 1, sec_buf)) {
                return (done > 0) ? (int64_t)done : -BRUNOS_EINVAL;
            }
            size_t avail_sec = 512u - off_in_sec;
            size_t chunk = (rem_in_req < avail_sec) ? rem_in_req : avail_sec;
            memcpy(dst + done, sec_buf + off_in_sec, chunk);
            done += chunk;
            file->offset += chunk;
        }
    }
    return (int64_t)done;
}

static int64_t fat32_write_op(struct vfs_file *file, const void *buf, size_t len) {
    struct fat32_fs *fs = (struct fat32_fs *)file->fs_data;
    struct fat32_handle *h = (struct fat32_handle *)file->node;
    struct fat32_node *n = h->node;

    if (n->attr & ATTR_DIRECTORY) {
        return -BRUNOS_EISDIR;
    }
    if (len == 0) {
        return 0;
    }
    if ((file->open_flags & VFS_O_APPEND) != 0) {
        file->offset = (uint64_t)n->size;
    }
    if (file->offset > 0xFFFFFFFFULL || (uint64_t)len > 0xFFFFFFFFULL - file->offset) {
        return -BRUNOS_ENOMEM;
    }

    const uint8_t *src = (const uint8_t *)buf;
    size_t done = 0;
    uint8_t sec_buf[512];

    while (done < len) {
        uint32_t cl_idx = (uint32_t)(file->offset / fs->cluster_bytes);
        uint32_t off_in_cl = (uint32_t)(file->offset % fs->cluster_bytes);
        uint32_t sec_in_cl = off_in_cl / 512u;
        uint32_t off_in_sec = off_in_cl % 512u;

        uint32_t cl = 0;
        if (!fat_seek_cluster(fs, h, cl_idx, true, &cl)) {
            if (done > 0) break;
            return -BRUNOS_ENOMEM;
        }
        uint64_t lba = cluster_to_lba(fs, cl) + sec_in_cl;
        size_t rem_in_req = len - done;

        if (off_in_sec == 0 && rem_in_req >= 512u) {
            uint32_t max_secs = (uint32_t)(rem_in_req / 512u);
            if (max_secs > 128u) max_secs = 128u;
            uint32_t run_secs = fs->sectors_per_cluster - sec_in_cl;
            if (run_secs > max_secs) run_secs = max_secs;

            uint32_t cur_cl_idx = cl_idx;
            uint32_t last_cl = cl;
            while (run_secs < max_secs) {
                uint32_t next_cl = 0;
                if (!fat_seek_cluster(fs, h, cur_cl_idx + 1u, true, &next_cl)) {
                    break;
                }
                if (next_cl != last_cl + 1u) {
                    break;
                }
                last_cl = next_cl;
                cur_cl_idx++;
                uint32_t add = max_secs - run_secs;
                if (add > fs->sectors_per_cluster) add = fs->sectors_per_cluster;
                run_secs += add;
            }

            if (!blk_write_sectors_noflush(lba, run_secs, src + done)) {
                fat_flush_node_meta(fs, n);
                fat_sync_fs(fs);
                return (done > 0) ? (int64_t)done : -BRUNOS_EINVAL;
            }
            size_t bytes = (size_t)run_secs * 512u;
            done += bytes;
            file->offset += bytes;
        } else {
            size_t avail_sec = 512u - off_in_sec;
            size_t chunk = (rem_in_req < avail_sec) ? rem_in_req : avail_sec;
            if (off_in_sec != 0 || chunk < 512u) {
                if (!blk_read_sectors(lba, 1, sec_buf)) {
                    memset(sec_buf, 0, sizeof(sec_buf));
                }
            }
            memcpy(sec_buf + off_in_sec, src + done, chunk);
            if (!blk_write_sectors_noflush(lba, 1, sec_buf)) {
                fat_flush_node_meta(fs, n);
                fat_sync_fs(fs);
                return (done > 0) ? (int64_t)done : -BRUNOS_EINVAL;
            }
            done += chunk;
            file->offset += chunk;
        }

        if (file->offset > (uint64_t)n->size) {
            n->size = (uint32_t)file->offset;
        }
    }

    fat_flush_node_meta(fs, n);
    fat_sync_fs(fs);
    return (int64_t)done;
}

static int64_t fat32_seek_op(struct vfs_file *file, int64_t offset, int whence) {
    struct fat32_handle *h = (struct fat32_handle *)file->node;
    struct fat32_node *n = h->node;

    if (n->attr & ATTR_DIRECTORY) {
        return -BRUNOS_EISDIR;
    }

    int64_t base = 0;
    switch (whence) {
    case VFS_SEEK_SET: base = 0; break;
    case VFS_SEEK_CUR: base = (int64_t)file->offset; break;
    case VFS_SEEK_END: base = (int64_t)n->size; break;
    default: return -BRUNOS_EINVAL;
    }
    if (offset < 0 && -offset > base) {
        return -BRUNOS_EINVAL;
    }
    if (offset > 0 && base > INT64_MAX - offset) {
        return -BRUNOS_EINVAL;
    }
    uint64_t new_off = (uint64_t)(base + offset);
    if (new_off != file->offset) {
        if ((new_off / g_fs.cluster_bytes) != (file->offset / g_fs.cluster_bytes)) {
            h->cur_valid = false;
        }
        file->offset = new_off;
    }
    return (int64_t)file->offset;
}

static int64_t fat32_close_op(struct vfs_file *file) {
    struct fat32_fs *fs = (struct fat32_fs *)file->fs_data;
    struct fat32_handle *h = (struct fat32_handle *)file->node;
    if (h != NULL) {
        fat_release_node(fs, h->node);
        kfree(h);
        file->node = NULL;
    }
    return 0;
}

static int64_t fat32_stat_op(void *fs_data, const char *rel_path, bool must_be_dir,
                             struct vfs_stat *out_stat) {
    struct fat32_fs *fs = (struct fat32_fs *)fs_data;
    bool is_root = false;
    struct found_entry fe;
    int64_t rc = fat_resolve_path(fs, rel_path, &is_root, &fe, NULL);
    if (rc < 0) return rc;

    bool is_dir = is_root || ((fe.de.attr & ATTR_DIRECTORY) != 0);
    if (must_be_dir && !is_dir) {
        return -BRUNOS_ENOTDIR;
    }
    out_stat->type = is_dir ? VFS_TYPE_DIR : VFS_TYPE_FILE;
    out_stat->size = is_dir ? 0 : (uint64_t)fe.de.file_size;
    return 0;
}

static int64_t fat32_readdir_op(struct vfs_file *file, struct vfs_dirent *out_entry) {
    struct fat32_fs *fs = (struct fat32_fs *)file->fs_data;
    struct fat32_handle *h = (struct fat32_handle *)file->node;
    struct fat32_node *n = h->node;

    if ((n->attr & ATTR_DIRECTORY) == 0) {
        return -BRUNOS_ENOTDIR;
    }

    uint32_t entries_per_cl = fs->cluster_bytes / 32u;
    char lfn_buf[FAT32_MAX_LFN_LEN + 1];
    uint8_t lfn_cksum = 0;
    bool lfn_active = false;

    while (valid_cluster(fs, h->dir_scan_cluster)) {
        while (h->dir_scan_idx < entries_per_cl) {
            uint32_t off = h->dir_scan_idx * 32u;
            h->dir_scan_idx++;
            struct fat32_dirent de;
            if (!fat_read_dir_entry(fs, h->dir_scan_cluster, off, &de)) {
                return 0;
            }
            if (de.name[0] == 0x00u) {
                h->dir_scan_cluster = 0;
                return 0;
            }
            if (de.name[0] == 0xE5u) {
                lfn_active = false;
                continue;
            }
            if (de.attr == ATTR_LFN) {
                const struct fat32_lfn_entry *lfn = (const struct fat32_lfn_entry *)&de;
                if (lfn->order & 0x40u) {
                    memset(lfn_buf, 0, sizeof(lfn_buf));
                    lfn_cksum = lfn->checksum;
                    lfn_active = true;
                } else if (!lfn_active || lfn->checksum != lfn_cksum) {
                    lfn_active = false;
                    continue;
                }
                lfn_extract_chars(lfn, lfn_buf, sizeof(lfn_buf));
                continue;
            }
            if (de.attr & ATTR_VOLUME_ID) {
                lfn_active = false;
                continue;
            }
            if (memcmp(de.name, ".          ", 11) == 0 ||
                memcmp(de.name, "..         ", 11) == 0) {
                lfn_active = false;
                continue;
            }

            if (lfn_active && lfn_checksum(de.name) == lfn_cksum && lfn_buf[0] != '\0') {
                strncpy(out_entry->name, lfn_buf, VFS_NAME_MAX - 1);
                out_entry->name[VFS_NAME_MAX - 1] = '\0';
            } else {
                sfn_to_name(de.name, out_entry->name);
            }
            out_entry->type = (de.attr & ATTR_DIRECTORY) ? VFS_TYPE_DIR : VFS_TYPE_FILE;
            out_entry->size = (de.attr & ATTR_DIRECTORY) ? 0 : (uint64_t)de.file_size;
            return 1;
        }

        uint32_t next = 0;
        if (!fat_get_entry(fs, h->dir_scan_cluster, &next) || next >= FAT32_EOC || next == 0) {
            h->dir_scan_cluster = 0;
            return 0;
        }
        h->dir_scan_cluster = next;
        h->dir_scan_idx = 0;
    }
    return 0;
}

static int64_t fat32_mkdir_op(void *fs_data, const char *rel_path) {
    struct fat32_fs *fs = (struct fat32_fs *)fs_data;
    uint32_t parent_cl = 0;
    char leaf[VFS_NAME_MAX];
    int64_t rc = fat_resolve_parent(fs, rel_path, &parent_cl, leaf);
    if (rc < 0) return rc;

    struct found_entry existing;
    if (fat_find_in_dir(fs, parent_cl, leaf, &existing)) {
        return -BRUNOS_EEXIST;
    }

    uint32_t new_cl = fat_alloc_cluster(fs, 0, true);
    if (new_cl == 0) {
        return -BRUNOS_ENOMEM;
    }

    uint16_t t = 0, d = 0;
    fat_get_now(&t, &d);

    struct fat32_dirent dot;
    memset(&dot, 0, sizeof(dot));
    memset(dot.name, ' ', 11);
    dot.name[0] = '.';
    dot.attr = ATTR_DIRECTORY;
    dot.crt_time = t; dot.crt_date = d; dot.lst_acc_date = d; dot.wrt_time = t; dot.wrt_date = d;
    sfn_set_cluster(&dot, new_cl);

    struct fat32_dirent dotdot;
    memset(&dotdot, 0, sizeof(dotdot));
    memset(dotdot.name, ' ', 11);
    dotdot.name[0] = '.'; dotdot.name[1] = '.';
    dotdot.attr = ATTR_DIRECTORY;
    dotdot.crt_time = t; dotdot.crt_date = d; dotdot.lst_acc_date = d; dotdot.wrt_time = t; dotdot.wrt_date = d;
    /* FAT32 spec: '..' pointing to root directory must store cluster 0. */
    sfn_set_cluster(&dotdot, (parent_cl == fs->root_cluster) ? 0u : parent_cl);

    if (!fat_write_dir_entry(fs, new_cl, 0, &dot) ||
        !fat_write_dir_entry(fs, new_cl, 32, &dotdot)) {
        fat_free_chain(fs, new_cl);
        return -BRUNOS_EINVAL;
    }

    if (!fat_create_entry(fs, parent_cl, leaf, ATTR_DIRECTORY, new_cl, 0, NULL)) {
        fat_free_chain(fs, new_cl);
        return -BRUNOS_ENOMEM;
    }
    fat_sync_fs(fs);
    return 0;
}

static int64_t fat32_unlink_op(void *fs_data, const char *rel_path, bool must_be_dir) {
    struct fat32_fs *fs = (struct fat32_fs *)fs_data;
    bool is_root = false;
    struct found_entry fe;
    int64_t rc = fat_resolve_path(fs, rel_path, &is_root, &fe, NULL);
    if (rc < 0) return rc;
    if (is_root) return -BRUNOS_EBUSY;

    bool is_dir = (fe.de.attr & ATTR_DIRECTORY) != 0;
    if (must_be_dir && !is_dir) {
        return -BRUNOS_ENOTDIR;
    }
    uint32_t cl = sfn_cluster(&fe.de);
    if (is_dir && !fat_dir_is_empty(fs, cl)) {
        return -BRUNOS_ENOTEMPTY;
    }

    for (struct fat32_node *n = g_open_nodes; n != NULL; n = n->next) {
        if (n->entry_cluster == fe.sfn_slot.cluster &&
            n->entry_offset == fe.sfn_slot.offset) {
            return -BRUNOS_EBUSY;
        }
    }

    fat_mark_deleted(fs, &fe);
    if (cl != 0) {
        fat_free_chain(fs, cl);
    } else {
        fat_sync_fs(fs);
    }
    return 0;
}

static int64_t fat32_rename_op(void *fs_data, const char *old_rel, bool old_must_be_dir,
                               const char *new_rel, bool new_must_be_dir) {
    struct fat32_fs *fs = (struct fat32_fs *)fs_data;
    bool old_is_root = false;
    struct found_entry old_fe;
    uint32_t old_parent_cl = 0;
    int64_t rc = fat_resolve_path(fs, old_rel, &old_is_root, &old_fe, &old_parent_cl);
    if (rc < 0) return rc;
    if (old_is_root) return -BRUNOS_EBUSY;

    bool is_dir = (old_fe.de.attr & ATTR_DIRECTORY) != 0;
    if (old_must_be_dir && !is_dir) return -BRUNOS_ENOTDIR;
    if (new_must_be_dir && !is_dir) return -BRUNOS_ENOTDIR;

    uint32_t new_parent_cl = 0;
    char new_leaf[VFS_NAME_MAX];
    rc = fat_resolve_parent(fs, new_rel, &new_parent_cl, new_leaf);
    if (rc < 0) return rc;

    if (old_parent_cl == new_parent_cl && strcmp(old_fe.name, new_leaf) == 0) {
        return 0;
    }

    struct found_entry dst_fe;
    if (fat_find_in_dir(fs, new_parent_cl, new_leaf, &dst_fe)) {
        bool same_entry = (dst_fe.sfn_slot.cluster == old_fe.sfn_slot.cluster &&
                           dst_fe.sfn_slot.offset == old_fe.sfn_slot.offset);
        if (!same_entry) {
            if ((dst_fe.de.attr & ATTR_DIRECTORY) != 0) {
                return -BRUNOS_EEXIST;
            }
            /* Replace existing destination file (e.g., DOOM temp.dsg -> doomsav0.dsg). */
            uint32_t dcl = sfn_cluster(&dst_fe.de);
            fat_mark_deleted(fs, &dst_fe);
            if (dcl != 0) fat_free_chain(fs, dcl);
        }
    }

    uint32_t first_cl = sfn_cluster(&old_fe.de);
    struct found_entry created;
    if (!fat_create_entry(fs, new_parent_cl, new_leaf, old_fe.de.attr,
                          first_cl, old_fe.de.file_size, &created)) {
        return -BRUNOS_ENOMEM;
    }

    fat_mark_deleted(fs, &old_fe);

    if (is_dir && old_parent_cl != new_parent_cl && valid_cluster(fs, first_cl)) {
        struct fat32_dirent dotdot;
        if (fat_read_dir_entry(fs, first_cl, 32, &dotdot) &&
            memcmp(dotdot.name, "..         ", 11) == 0) {
            sfn_set_cluster(&dotdot, (new_parent_cl == fs->root_cluster) ? 0u : new_parent_cl);
            (void)fat_write_dir_entry(fs, first_cl, 32, &dotdot);
        }
    }

    for (struct fat32_node *n = g_open_nodes; n != NULL; n = n->next) {
        if (n->entry_cluster == old_fe.sfn_slot.cluster &&
            n->entry_offset == old_fe.sfn_slot.offset) {
            n->parent_cluster = new_parent_cl;
            n->entry_cluster = created.sfn_slot.cluster;
            n->entry_offset = created.sfn_slot.offset;
            memcpy(n->sfn, created.de.name, 11);
            strcpy(n->name, new_leaf);
        }
    }
    fat_sync_fs(fs);
    return 0;
}

static const struct vfs_fs_ops g_fat32_ops = {
    .readonly    = false,
    .unlocked_io = false,
    .open        = fat32_open_op,
    .read        = fat32_read_op,
    .write       = fat32_write_op,
    .seek        = fat32_seek_op,
    .close       = fat32_close_op,
    .stat        = fat32_stat_op,
    .readdir     = fat32_readdir_op,
    .mkdir       = fat32_mkdir_op,
    .unlink      = fat32_unlink_op,
    .rename      = fat32_rename_op,
};

static bool try_parse_bpb_drive(int dev_idx, uint64_t part_lba,
                                struct fat32_fs *fs, char out_label[12]) {
    uint8_t sec[512];
    if (!blk_read_device(dev_idx, part_lba, 1, sec)) {
        return false;
    }
    if (sec[510] != 0x55u || sec[511] != 0xAAu) {
        return false;
    }
    const struct fat32_bpb *bpb = (const struct fat32_bpb *)sec;
    if (bpb->bytes_per_sector != 512u || bpb->sectors_per_cluster == 0 ||
        (bpb->sectors_per_cluster & (bpb->sectors_per_cluster - 1u)) != 0 ||
        bpb->num_fats == 0 || bpb->fat_size_16 != 0 || bpb->fat_size_32 == 0 ||
        bpb->root_entry_count != 0 || bpb->reserved_sectors == 0) {
        return false;
    }

    uint32_t total_sec = (bpb->total_sectors_16 != 0) ? bpb->total_sectors_16 : bpb->total_sectors_32;
    uint32_t data_start = (uint32_t)bpb->reserved_sectors + (uint32_t)bpb->num_fats * bpb->fat_size_32;
    if (total_sec <= data_start) {
        return false;
    }
    uint32_t data_sec = total_sec - data_start;
    uint32_t total_cl = data_sec / (uint32_t)bpb->sectors_per_cluster;
    if (total_cl < 65525u || bpb->root_cluster < 2u || bpb->root_cluster >= total_cl + 2u) {
        return false;
    }

    memset(fs, 0, sizeof(*fs));
    fs->part_lba = part_lba;
    fs->bytes_per_sector = 512u;
    fs->sectors_per_cluster = bpb->sectors_per_cluster;
    fs->cluster_bytes = 512u * bpb->sectors_per_cluster;
    fs->reserved_sectors = bpb->reserved_sectors;
    fs->num_fats = bpb->num_fats;
    fs->fat_size_sectors = bpb->fat_size_32;
    fs->fat_start_lba = bpb->reserved_sectors;
    fs->data_start_lba = data_start;
    fs->total_clusters = total_cl;
    fs->root_cluster = bpb->root_cluster;
    fs->fsinfo_sector = bpb->fs_info;
    fs->has_fsinfo = (bpb->fs_info > 0 && bpb->fs_info < bpb->reserved_sectors);
    fs->next_free_hint = 2u;

    /* Extract volume label strictly read-only: prefer root ATTR_VOLUME_ID entry, fallback BPB. */
    if (out_label != NULL) {
        memset(out_label, 0, 12);
        char bpb_lbl[12];
        memcpy(bpb_lbl, bpb->volume_label, 11);
        bpb_lbl[11] = '\0';
        for (int i = 10; i >= 0 && (bpb_lbl[i] == ' ' || bpb_lbl[i] == '\0'); i--) {
            bpb_lbl[i] = '\0';
        }

        bool found_root_lbl = false;
        uint64_t root_lba = cluster_to_lba(fs, fs->root_cluster);
        for (uint32_t s = 0; s < fs->sectors_per_cluster && !found_root_lbl; s++) {
            uint8_t rsec[512];
            if (!blk_read_device(dev_idx, root_lba + s, 1, rsec)) {
                break;
            }
            for (uint32_t off = 0; off < 512u; off += 32u) {
                const struct fat32_dirent *de = (const struct fat32_dirent *)(rsec + off);
                if (de->name[0] == 0x00u) {
                    s = fs->sectors_per_cluster;
                    break;
                }
                if (de->name[0] == 0xE5u || de->attr == ATTR_LFN) {
                    continue;
                }
                if (de->attr & ATTR_VOLUME_ID) {
                    memcpy(out_label, de->name, 11);
                    out_label[11] = '\0';
                    for (int i = 10; i >= 0 && (out_label[i] == ' ' || out_label[i] == '\0'); i--) {
                        out_label[i] = '\0';
                    }
                    found_root_lbl = true;
                    break;
                }
            }
        }
        if (!found_root_lbl && bpb_lbl[0] != '\0' && strcasecmp_ascii(bpb_lbl, "NO NAME") != 0) {
            strcpy(out_label, bpb_lbl);
        }
    }
    return true;
}

static bool fat32_probe_device_for_brunos64(int dev_idx, struct fat32_fs *fs,
                                            char out_label[12], bool *out_found_any_fat) {
    char lbl[12];
    memset(lbl, 0, sizeof(lbl));
    if (out_label) out_label[0] = '\0';
    if (out_found_any_fat) *out_found_any_fat = false;

    /* 1. Check superfloppy layout at LBA 0. */
    if (try_parse_bpb_drive(dev_idx, 0, fs, lbl)) {
        if (out_found_any_fat) *out_found_any_fat = true;
        if (out_label) strcpy(out_label, lbl);
        if (strcasecmp_ascii(lbl, "BRUNOS64") == 0) {
            return true;
        }
    }

    /* 2. Check MBR partitions (scan ALL 4 so P1 BRUNOS_SYS is skipped & P2 BRUNOS64 found!). */
    uint8_t mbr[512];
    if (!blk_read_device(dev_idx, 0, 1, mbr) || mbr[510] != 0x55u || mbr[511] != 0xAAu) {
        return false;
    }
    const struct mbr_part *parts = (const struct mbr_part *)(mbr + 446);
    struct fat32_fs tmp;
    for (int i = 0; i < 4; i++) {
        uint8_t ptype = parts[i].type;
        if ((ptype == 0x0Bu || ptype == 0x0Cu || ptype == 0x0Eu) && parts[i].lba_start > 0) {
            memset(lbl, 0, sizeof(lbl));
            if (try_parse_bpb_drive(dev_idx, (uint64_t)parts[i].lba_start, &tmp, lbl)) {
                if (out_found_any_fat) *out_found_any_fat = true;
                if (out_label && out_label[0] == '\0') {
                    strcpy(out_label, lbl);
                }
                if (strcasecmp_ascii(lbl, "BRUNOS64") == 0) {
                    *fs = tmp;
                    if (out_label) strcpy(out_label, lbl);
                    kprintf("[FAT32] Matched MBR partition %d (LBA %u, label='%s')\n",
                            i + 1, parts[i].lba_start, lbl);
                    return true;
                }
            }
        }
    }
    return false;
}

static void sync_dev_label(int dev_idx, const struct blk_device *bd,
                           const char *label, bool mounted_rw) {
    blk_set_label(dev_idx, label, mounted_rw);
    if (bd != NULL && bd->transport == BLK_TRANS_ATA) {
        ata_set_drive_label((int)(uintptr_t)bd->ctx, label, mounted_rw);
    }
}

void *fat32_mount(void) {
    int count = blk_device_count();
    if (count <= 0) {
        return NULL;
    }

    int chosen = -1;
    struct fat32_fs cand;
    for (int idx = 0; idx < count; idx++) {
        struct blk_device bd;
        if (!blk_get_device(idx, &bd)) {
            continue;
        }
        char label[12];
        bool any_fat = false;
        memset(label, 0, sizeof(label));
        if (fat32_probe_device_for_brunos64(idx, &cand, label, &any_fat)) {
            sync_dev_label(idx, &bd, label, true);
            chosen = idx;
            g_fs = cand;
            kprintf("[OK] Verified FAT32 volume label '%s' on %s %s (enabling RW)\n",
                    label, (bd.transport == BLK_TRANS_USB) ? "USB" : "ATA", bd.name);
            break;
        } else if (!any_fat) {
            sync_dev_label(idx, &bd, "non-FAT32", false);
            kprintf("[SAFE] Skipping %s (%s): not a FAT32 volume (left untouched)\n",
                    bd.name, bd.model[0] ? bd.model : "disk");
        } else {
            sync_dev_label(idx, &bd, label[0] ? label : "UNLABELED", false);
            kprintf("[SAFE] Skipping %s (%s, label='%s'): not labeled BRUNOS64 (left untouched)\n",
                    bd.name, bd.model[0] ? bd.model : "disk",
                    label[0] ? label : "<none>");
        }
    }

    if (chosen < 0) {
        return NULL;
    }

    /* Unlock writes ONLY on the verified BRUNOS64 device. */
    if (!blk_select_rw_device(chosen)) {
        return NULL;
    }

    /* Compute exact free cluster count & first free hint in fast 64-sector chunks. */
    uint32_t free_cnt = 0;
    uint32_t hint = 0;
    uint32_t end = g_fs.total_clusters + 2u;
    const uint32_t chunk_secs = 64u;
    uint8_t *fat_buf = (uint8_t *)kmalloc((size_t)chunk_secs * 512u);
    if (fat_buf != NULL) {
        uint32_t sec = 0;
        while (sec < g_fs.fat_size_sectors) {
            uint32_t nsec = g_fs.fat_size_sectors - sec;
            if (nsec > chunk_secs) nsec = chunk_secs;
            uint64_t lba = g_fs.part_lba + (uint64_t)g_fs.fat_start_lba + (uint64_t)sec;
            if (!blk_read_sectors(lba, nsec, fat_buf)) {
                kfree(fat_buf);
                return NULL;
            }
            uint32_t entries = nsec * 128u;
            uint32_t base_cl = sec * 128u;
            for (uint32_t i = 0; i < entries; i++) {
                uint32_t c = base_cl + i;
                if (c < 2u) continue;
                if (c >= end) break;
                uint32_t raw;
                memcpy(&raw, fat_buf + (size_t)i * 4u, 4);
                if ((raw & FAT32_MASK) == 0) {
                    free_cnt++;
                    if (hint == 0) hint = c;
                }
            }
            sec += nsec;
        }
        kfree(fat_buf);
    } else {
        for (uint32_t c = 2u; c < end; c++) {
            uint32_t val = 0;
            if (!fat_get_entry(&g_fs, c, &val)) {
                return NULL;
            }
            if (val == 0) {
                free_cnt++;
                if (hint == 0) hint = c;
            }
        }
    }
    g_fs.free_count = free_cnt;
    g_fs.next_free_hint = (hint != 0) ? hint : 2u;
    g_open_nodes = NULL;

    return &g_fs;
}

const struct vfs_fs_ops *fat32_ops(void) {
    return &g_fat32_ops;
}

uint64_t fat32_total_bytes(void *fs_data) {
    const struct fat32_fs *fs = (const struct fat32_fs *)fs_data;
    return (fs != NULL) ? ((uint64_t)fs->total_clusters * (uint64_t)fs->cluster_bytes) : 0;
}

uint64_t fat32_free_bytes(void *fs_data) {
    const struct fat32_fs *fs = (const struct fat32_fs *)fs_data;
    return (fs != NULL) ? ((uint64_t)fs->free_count * (uint64_t)fs->cluster_bytes) : 0;
}
