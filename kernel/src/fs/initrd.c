#include "fs/initrd.h"

#include <stdbool.h>
#include <stdint.h>
#include "lib/string.h"
#include "mm/heap.h"
#include "uapi/syscall.h"

struct ustar_header {
    char name[100];
    char mode[8];
    char uid[8];
    char gid[8];
    char size[12];
    char mtime[12];
    char chksum[8];
    char typeflag;
    char linkname[100];
    char magic[6];
    char version[2];
    char uname[32];
    char gname[32];
    char devmajor[8];
    char devminor[8];
    char prefix[155];
    char pad[12];
} __attribute__((packed));

struct initrd_node {
    uint32_t type;
    char name[VFS_NAME_MAX];
    const uint8_t *data;
    uint64_t size;
    struct initrd_node *parent;
    struct initrd_node *first_child;
    struct initrd_node *next_sibling;
};

struct initrd_fs {
    struct initrd_node *root;
};

static bool is_zero_block(const uint8_t *block) {
    for (size_t i = 0; i < 512; i++) {
        if (block[i] != 0) {
            return false;
        }
    }
    return true;
}

static uint64_t parse_octal(const char *s, size_t len) {
    uint64_t val = 0;
    for (size_t i = 0; i < len && s[i] != '\0'; i++) {
        char c = s[i];
        if (c == ' ' || c == '\t') {
            continue;
        }
        if (c < '0' || c > '7') {
            break;
        }
        val = (val << 3) | (uint64_t)(c - '0');
    }
    return val;
}

static struct initrd_node *find_child(struct initrd_node *dir, const char *name) {
    if (dir == NULL || dir->type != VFS_TYPE_DIR) {
        return NULL;
    }
    struct initrd_node *cur = dir->first_child;
    while (cur != NULL) {
        if (strcmp(cur->name, name) == 0) {
            return cur;
        }
        cur = cur->next_sibling;
    }
    return NULL;
}

static struct initrd_node *alloc_node(uint32_t type, const char *name,
                                      struct initrd_node *parent) {
    struct initrd_node *n = (struct initrd_node *)kmalloc(sizeof(struct initrd_node));
    if (n == NULL) {
        return NULL;
    }
    memset(n, 0, sizeof(*n));
    n->type = type;
    strncpy(n->name, name, VFS_NAME_MAX - 1);
    n->parent = parent;
    if (parent != NULL) {
        n->next_sibling = parent->first_child;
        parent->first_child = n;
    }
    return n;
}

static struct initrd_node *ensure_dir_path(struct initrd_node *root, const char *path) {
    struct initrd_node *cur = root;
    const char *p = path;
    while (*p != '\0') {
        while (*p == '/') p++;
        if (*p == '\0') break;

        char seg[VFS_NAME_MAX];
        size_t len = 0;
        while (*p != '\0' && *p != '/') {
            if (len + 1 >= VFS_NAME_MAX) {
                return NULL;
            }
            seg[len++] = *p++;
        }
        seg[len] = '\0';

        if (strcmp(seg, ".") == 0) {
            continue;
        }
        struct initrd_node *child = find_child(cur, seg);
        if (child == NULL) {
            child = alloc_node(VFS_TYPE_DIR, seg, cur);
            if (child == NULL) {
                return NULL;
            }
        } else if (child->type != VFS_TYPE_DIR) {
            return NULL;
        }
        cur = child;
    }
    return cur;
}

static bool initrd_insert_entry(struct initrd_node *root, const char *rel_path,
                                uint32_t type, const uint8_t *data, uint64_t size) {
    const char *p = rel_path;
    while (p[0] == '.' && p[1] == '/') {
        p += 2;
    }
    while (*p == '/') {
        p++;
    }
    size_t len = strlen(p);
    while (len > 0 && p[len - 1] == '/') {
        len--;
    }
    if (len == 0 || (len == 1 && p[0] == '.')) {
        return true;
    }
    if (len >= VFS_PATH_MAX) {
        return false;
    }

    char clean[VFS_PATH_MAX];
    memcpy(clean, p, len);
    clean[len] = '\0';

    /* Split parent dir and leaf name. */
    char *last_slash = NULL;
    for (char *c = clean; *c != '\0'; c++) {
        if (*c == '/') {
            last_slash = c;
        }
    }

    struct initrd_node *parent = root;
    const char *leaf = clean;
    if (last_slash != NULL) {
        *last_slash = '\0';
        parent = ensure_dir_path(root, clean);
        if (parent == NULL) {
            return false;
        }
        leaf = last_slash + 1;
    }

    if (strlen(leaf) == 0 || strlen(leaf) >= VFS_NAME_MAX) {
        return false;
    }

    struct initrd_node *existing = find_child(parent, leaf);
    if (existing != NULL) {
        if (type == VFS_TYPE_FILE) {
            existing->type = VFS_TYPE_FILE;
            existing->data = data;
            existing->size = size;
        }
        return true;
    }

    struct initrd_node *node = alloc_node(type, leaf, parent);
    if (node == NULL) {
        return false;
    }
    if (type == VFS_TYPE_FILE) {
        node->data = data;
        node->size = size;
    }
    return true;
}

static struct initrd_node *initrd_lookup(struct initrd_fs *fs, const char *rel_path) {
    if (rel_path == NULL || rel_path[0] == '\0' || strcmp(rel_path, "/") == 0) {
        return fs->root;
    }

    struct initrd_node *cur = fs->root;
    const char *p = rel_path;
    while (*p != '\0') {
        while (*p == '/') p++;
        if (*p == '\0') break;

        if (cur->type != VFS_TYPE_DIR) {
            return NULL;
        }
        char seg[VFS_NAME_MAX];
        size_t len = 0;
        while (*p != '\0' && *p != '/') {
            if (len + 1 >= VFS_NAME_MAX) {
                return NULL;
            }
            seg[len++] = *p++;
        }
        seg[len] = '\0';

        cur = find_child(cur, seg);
        if (cur == NULL) {
            return NULL;
        }
    }
    return cur;
}

static void free_tree(struct initrd_node *node) {
    if (node == NULL) {
        return;
    }
    struct initrd_node *child = node->first_child;
    while (child != NULL) {
        struct initrd_node *next = child->next_sibling;
        free_tree(child);
        child = next;
    }
    kfree(node);
}

void *initrd_create(const void *tar_data, size_t tar_size,
                    const void *wad_data, size_t wad_size) {
    if (tar_data == NULL || tar_size < 512) {
        return NULL;
    }

    struct initrd_fs *fs = (struct initrd_fs *)kmalloc(sizeof(struct initrd_fs));
    if (fs == NULL) {
        return NULL;
    }
    fs->root = alloc_node(VFS_TYPE_DIR, "", NULL);
    if (fs->root == NULL) {
        kfree(fs);
        return NULL;
    }

    const uint8_t *base = (const uint8_t *)tar_data;
    size_t offset = 0;
    while (offset + 512 <= tar_size) {
        const uint8_t *blk = base + offset;
        if (is_zero_block(blk)) {
            break;
        }

        const struct ustar_header *hdr = (const struct ustar_header *)blk;
        if (memcmp(hdr->magic, "ustar", 5) != 0) {
            free_tree(fs->root);
            kfree(fs);
            return NULL;
        }

        uint64_t fsize = parse_octal(hdr->size, sizeof(hdr->size));
        offset += 512;

        uint64_t padded = (fsize + 511ULL) & ~511ULL;
        if (padded > tar_size - offset) {
            free_tree(fs->root);
            kfree(fs);
            return NULL;
        }

        char full_name[VFS_PATH_MAX];
        size_t pos = 0;
        if (hdr->prefix[0] != '\0') {
            size_t plen = 0;
            while (plen < sizeof(hdr->prefix) && hdr->prefix[plen] != '\0') {
                plen++;
            }
            if (plen + 1 >= sizeof(full_name)) {
                free_tree(fs->root);
                kfree(fs);
                return NULL;
            }
            memcpy(full_name, hdr->prefix, plen);
            pos = plen;
            full_name[pos++] = '/';
        }
        size_t nlen = 0;
        while (nlen < sizeof(hdr->name) && hdr->name[nlen] != '\0') {
            nlen++;
        }
        if (pos + nlen >= sizeof(full_name)) {
            free_tree(fs->root);
            kfree(fs);
            return NULL;
        }
        memcpy(full_name + pos, hdr->name, nlen);
        full_name[pos + nlen] = '\0';

        if (hdr->typeflag == '5') {
            if (!initrd_insert_entry(fs->root, full_name, VFS_TYPE_DIR, NULL, 0)) {
                free_tree(fs->root);
                kfree(fs);
                return NULL;
            }
        } else if (hdr->typeflag == '0' || hdr->typeflag == '\0') {
            if (!initrd_insert_entry(fs->root, full_name, VFS_TYPE_FILE, base + offset, fsize)) {
                free_tree(fs->root);
                kfree(fs);
                return NULL;
            }
        }

        offset += (size_t)padded;
    }

    /* Expose DOOM.WAD zero-copy directly inside /initrd/DOOM.WAD. */
    if (wad_data != NULL && wad_size > 0) {
        if (!initrd_insert_entry(fs->root, "DOOM.WAD", VFS_TYPE_FILE,
                                 (const uint8_t *)wad_data, (uint64_t)wad_size)) {
            free_tree(fs->root);
            kfree(fs);
            return NULL;
        }
    }

    return fs;
}

static int64_t initrd_open_op(void *fs_data, const char *rel_path, uint32_t flags,
                              bool must_be_dir, struct vfs_file *out_file) {
    struct initrd_fs *fs = (struct initrd_fs *)fs_data;
    uint32_t acc = flags & VFS_O_ACCMODE;
    if (acc != VFS_O_RDONLY || (flags & (VFS_O_CREAT | VFS_O_TRUNC)) != 0) {
        return -BRUNOS_EROFS;
    }

    struct initrd_node *node = initrd_lookup(fs, rel_path);
    if (node == NULL) {
        return -BRUNOS_ENOENT;
    }
    if (must_be_dir && node->type != VFS_TYPE_DIR) {
        return -BRUNOS_ENOTDIR;
    }

    out_file->node = node;
    out_file->type = node->type;
    out_file->offset = 0;
    out_file->readonly = true;
    return 0;
}

static int64_t initrd_read_op(struct vfs_file *file, void *buf, size_t len) {
    struct initrd_node *node = (struct initrd_node *)file->node;
    if (node->type == VFS_TYPE_DIR) {
        return -BRUNOS_EISDIR;
    }
    if (len == 0 || file->offset >= node->size) {
        return 0;
    }
    uint64_t avail = node->size - file->offset;
    size_t to_copy = (avail < (uint64_t)len) ? (size_t)avail : len;
    memcpy(buf, node->data + file->offset, to_copy);
    file->offset += (uint64_t)to_copy;
    return (int64_t)to_copy;
}

static int64_t initrd_write_op(struct vfs_file *file, const void *buf, size_t len) {
    (void)file;
    (void)buf;
    (void)len;
    return -BRUNOS_EROFS;
}

static int64_t initrd_seek_op(struct vfs_file *file, int64_t offset, int whence) {
    struct initrd_node *node = (struct initrd_node *)file->node;
    if (node->type == VFS_TYPE_DIR) {
        return -BRUNOS_EISDIR;
    }

    int64_t base = 0;
    switch (whence) {
    case VFS_SEEK_SET:
        base = 0;
        break;
    case VFS_SEEK_CUR:
        base = (int64_t)file->offset;
        break;
    case VFS_SEEK_END:
        base = (int64_t)node->size;
        break;
    default:
        return -BRUNOS_EINVAL;
    }

    if (offset < 0 && -offset > base) {
        return -BRUNOS_EINVAL;
    }
    if (offset > 0 && base > INT64_MAX - offset) {
        return -BRUNOS_EINVAL;
    }

    int64_t target = base + offset;
    if (target < 0) {
        return -BRUNOS_EINVAL;
    }
    file->offset = (uint64_t)target;
    return target;
}

static int64_t initrd_close_op(struct vfs_file *file) {
    (void)file;
    return 0;
}

static int64_t initrd_stat_op(void *fs_data, const char *rel_path, bool must_be_dir,
                              struct vfs_stat *out_stat) {
    struct initrd_fs *fs = (struct initrd_fs *)fs_data;
    struct initrd_node *node = initrd_lookup(fs, rel_path);
    if (node == NULL) {
        return -BRUNOS_ENOENT;
    }
    if (must_be_dir && node->type != VFS_TYPE_DIR) {
        return -BRUNOS_ENOTDIR;
    }
    out_stat->type = node->type;
    out_stat->flags = VFS_STAT_READONLY;
    out_stat->size = (node->type == VFS_TYPE_FILE) ? node->size : 0;
    return 0;
}

static int64_t initrd_readdir_op(struct vfs_file *file, struct vfs_dirent *out_entry) {
    struct initrd_node *dir = (struct initrd_node *)file->node;
    if (dir->type != VFS_TYPE_DIR) {
        return -BRUNOS_ENOTDIR;
    }

    struct initrd_node *cur = dir->first_child;
    uint64_t idx = 0;
    while (cur != NULL && idx < file->offset) {
        cur = cur->next_sibling;
        idx++;
    }
    if (cur == NULL) {
        return 0;
    }

    out_entry->type = cur->type;
    out_entry->reserved = 0;
    out_entry->size = (cur->type == VFS_TYPE_FILE) ? cur->size : 0;
    strncpy(out_entry->name, cur->name, VFS_NAME_MAX - 1);
    out_entry->name[VFS_NAME_MAX - 1] = '\0';
    file->offset++;
    return 1;
}

static int64_t initrd_mkdir_op(void *fs_data, const char *rel_path) {
    (void)fs_data;
    (void)rel_path;
    return -BRUNOS_EROFS;
}

static int64_t initrd_unlink_op(void *fs_data, const char *rel_path, bool must_be_dir) {
    (void)fs_data;
    (void)rel_path;
    (void)must_be_dir;
    return -BRUNOS_EROFS;
}

static int64_t initrd_rename_op(void *fs_data, const char *old_rel, bool old_must_be_dir,
                                const char *new_rel, bool new_must_be_dir) {
    (void)fs_data;
    (void)old_rel;
    (void)old_must_be_dir;
    (void)new_rel;
    (void)new_must_be_dir;
    return -BRUNOS_EROFS;
}

static const struct vfs_fs_ops g_initrd_ops = {
    .readonly = true,
    .open     = initrd_open_op,
    .read     = initrd_read_op,
    .write    = initrd_write_op,
    .seek     = initrd_seek_op,
    .close    = initrd_close_op,
    .stat     = initrd_stat_op,
    .readdir  = initrd_readdir_op,
    .mkdir    = initrd_mkdir_op,
    .unlink   = initrd_unlink_op,
    .rename   = initrd_rename_op
};

const struct vfs_fs_ops *initrd_ops(void) {
    return &g_initrd_ops;
}

static uint64_t initrd_sum_node(const struct initrd_node *node) {
    if (node == NULL) return 0;
    uint64_t total = (node->type == VFS_TYPE_FILE) ? node->size : 0;
    for (const struct initrd_node *c = node->first_child; c != NULL; c = c->next_sibling) {
        total += initrd_sum_node(c);
    }
    return total;
}

uint64_t initrd_used_bytes(void *fs_data) {
    const struct initrd_fs *fs = (const struct initrd_fs *)fs_data;
    if (fs == NULL || fs->root == NULL) return 0;
    return initrd_sum_node(fs->root);
}
