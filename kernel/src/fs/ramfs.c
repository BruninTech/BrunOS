#include "fs/ramfs.h"

#include <stdbool.h>
#include <stdint.h>
#include "lib/string.h"
#include "mm/heap.h"
#include "uapi/syscall.h"

struct ramfs_node {
    uint32_t refcount; /* 1 for parent directory link + 1 per open struct vfs_file */
    uint32_t type;
    char name[VFS_NAME_MAX];
    uint8_t *data;
    uint64_t size;
    uint64_t capacity;
    struct ramfs_node *parent;
    struct ramfs_node *first_child;
    struct ramfs_node *next_sibling;
};

struct ramfs {
    struct ramfs_node *root;
};

static void node_release(struct ramfs_node *node) {
    if (node == NULL) {
        return;
    }
    if (node->refcount > 0) {
        node->refcount--;
    }
    if (node->refcount == 0) {
        if (node->data != NULL) {
            kfree(node->data);
            node->data = NULL;
        }
        kfree(node);
    }
}

static struct ramfs_node *alloc_node(uint32_t type, const char *name,
                                     struct ramfs_node *parent) {
    struct ramfs_node *n = (struct ramfs_node *)kmalloc(sizeof(struct ramfs_node));
    if (n == NULL) {
        return NULL;
    }
    memset(n, 0, sizeof(*n));
    n->refcount = 1;
    n->type = type;
    strncpy(n->name, name, VFS_NAME_MAX - 1);
    n->parent = parent;
    if (parent != NULL) {
        n->next_sibling = parent->first_child;
        parent->first_child = n;
    }
    return n;
}

static struct ramfs_node *find_child(struct ramfs_node *dir, const char *name) {
    if (dir == NULL || dir->type != VFS_TYPE_DIR) {
        return NULL;
    }
    struct ramfs_node *cur = dir->first_child;
    while (cur != NULL) {
        if (strcmp(cur->name, name) == 0) {
            return cur;
        }
        cur = cur->next_sibling;
    }
    return NULL;
}

static void detach_child(struct ramfs_node *parent, struct ramfs_node *target) {
    if (parent == NULL || target == NULL) {
        return;
    }
    struct ramfs_node **pp = &parent->first_child;
    while (*pp != NULL) {
        if (*pp == target) {
            *pp = target->next_sibling;
            target->next_sibling = NULL;
            target->parent = NULL;
            return;
        }
        pp = &(*pp)->next_sibling;
    }
}

static bool is_descendant_of(struct ramfs_node *node, struct ramfs_node *ancestor) {
    struct ramfs_node *cur = node;
    while (cur != NULL) {
        if (cur == ancestor) {
            return true;
        }
        cur = cur->parent;
    }
    return false;
}

static int64_t ramfs_lookup_parent(struct ramfs *fs, const char *rel_path,
                                   struct ramfs_node **out_parent,
                                   char out_leaf[VFS_NAME_MAX]) {
    if (rel_path == NULL || rel_path[0] == '\0' || strcmp(rel_path, "/") == 0) {
        return -BRUNOS_EINVAL;
    }

    struct ramfs_node *cur = fs->root;
    const char *p = rel_path;
    while (*p == '/') {
        p++;
    }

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

        while (*p == '/') {
            p++;
        }

        if (*p == '\0') {
            if (cur->type != VFS_TYPE_DIR) {
                return -BRUNOS_ENOTDIR;
            }
            *out_parent = cur;
            strcpy(out_leaf, seg);
            return 0;
        }

        if (cur->type != VFS_TYPE_DIR) {
            return -BRUNOS_ENOTDIR;
        }
        cur = find_child(cur, seg);
        if (cur == NULL) {
            return -BRUNOS_ENOENT;
        }
    }
}

static int64_t ramfs_lookup(struct ramfs *fs, const char *rel_path,
                            struct ramfs_node **out_node) {
    if (rel_path == NULL || rel_path[0] == '\0' || strcmp(rel_path, "/") == 0) {
        *out_node = fs->root;
        return 0;
    }

    struct ramfs_node *parent = NULL;
    char leaf[VFS_NAME_MAX];
    int64_t err = ramfs_lookup_parent(fs, rel_path, &parent, leaf);
    if (err < 0) {
        return err;
    }
    struct ramfs_node *child = find_child(parent, leaf);
    if (child == NULL) {
        return -BRUNOS_ENOENT;
    }
    *out_node = child;
    return 0;
}

static bool ramfs_ensure_capacity(struct ramfs_node *node, uint64_t needed) {
    if (needed <= node->capacity) {
        return true;
    }
    uint64_t new_cap = (node->capacity == 0) ? 64u : node->capacity;
    while (new_cap < needed) {
        if (new_cap > (UINT64_MAX / 2u)) {
            new_cap = needed;
            break;
        }
        new_cap *= 2u;
    }

    uint8_t *new_buf = (uint8_t *)krealloc(node->data, (size_t)new_cap);
    if (new_buf == NULL) {
        return false;
    }
    if (new_cap > node->capacity) {
        memset(new_buf + node->capacity, 0, (size_t)(new_cap - node->capacity));
    }
    node->data = new_buf;
    node->capacity = new_cap;
    return true;
}

void *ramfs_create(void) {
    struct ramfs *fs = (struct ramfs *)kmalloc(sizeof(struct ramfs));
    if (fs == NULL) {
        return NULL;
    }
    fs->root = alloc_node(VFS_TYPE_DIR, "", NULL);
    if (fs->root == NULL) {
        kfree(fs);
        return NULL;
    }
    return fs;
}

static int64_t ramfs_open_op(void *fs_data, const char *rel_path, uint32_t flags,
                             bool must_be_dir, struct vfs_file *out_file) {
    struct ramfs *fs = (struct ramfs *)fs_data;
    uint32_t acc = flags & VFS_O_ACCMODE;
    bool wants_write = (acc == VFS_O_WRONLY || acc == VFS_O_RDWR);

    struct ramfs_node *node = NULL;
    if (strcmp(rel_path, "/") == 0) {
        node = fs->root;
    } else {
        struct ramfs_node *parent = NULL;
        char leaf[VFS_NAME_MAX];
        int64_t err = ramfs_lookup_parent(fs, rel_path, &parent, leaf);
        if (err < 0) {
            return err;
        }
        node = find_child(parent, leaf);
        if (node == NULL) {
            if ((flags & VFS_O_CREAT) == 0) {
                return -BRUNOS_ENOENT;
            }
            if (must_be_dir) {
                return -BRUNOS_EISDIR;
            }
            node = alloc_node(VFS_TYPE_FILE, leaf, parent);
            if (node == NULL) {
                return -BRUNOS_ENOMEM;
            }
        }
    }

    if (must_be_dir && node->type != VFS_TYPE_DIR) {
        return -BRUNOS_ENOTDIR;
    }
    if (node->type == VFS_TYPE_DIR &&
        (wants_write || (flags & (VFS_O_TRUNC | VFS_O_CREAT)) != 0)) {
        return -BRUNOS_EISDIR;
    }

    if (node->type == VFS_TYPE_FILE && (flags & VFS_O_TRUNC) != 0) {
        if (node->data != NULL) {
            kfree(node->data);
            node->data = NULL;
        }
        node->size = 0;
        node->capacity = 0;
    }

    node->refcount++;
    out_file->node = node;
    out_file->type = node->type;
    out_file->offset = ((flags & VFS_O_APPEND) != 0 && node->type == VFS_TYPE_FILE)
                           ? node->size
                           : 0;
    out_file->readonly = false;
    return 0;
}

static int64_t ramfs_read_op(struct vfs_file *file, void *buf, size_t len) {
    struct ramfs_node *node = (struct ramfs_node *)file->node;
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

static int64_t ramfs_write_op(struct vfs_file *file, const void *buf, size_t len) {
    struct ramfs_node *node = (struct ramfs_node *)file->node;
    if (node->type == VFS_TYPE_DIR) {
        return -BRUNOS_EISDIR;
    }
    if (len == 0) {
        return 0;
    }
    if ((file->open_flags & VFS_O_APPEND) != 0) {
        file->offset = node->size;
    }
    if (file->offset > UINT64_MAX - (uint64_t)len) {
        return -BRUNOS_EINVAL;
    }
    uint64_t end = file->offset + (uint64_t)len;
    if (!ramfs_ensure_capacity(node, end)) {
        return -BRUNOS_ENOMEM;
    }
    if (file->offset > node->size) {
        memset(node->data + node->size, 0, (size_t)(file->offset - node->size));
    }
    memcpy(node->data + file->offset, buf, len);
    file->offset = end;
    if (end > node->size) {
        node->size = end;
    }
    return (int64_t)len;
}

static int64_t ramfs_seek_op(struct vfs_file *file, int64_t offset, int whence) {
    struct ramfs_node *node = (struct ramfs_node *)file->node;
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

static int64_t ramfs_close_op(struct vfs_file *file) {
    struct ramfs_node *node = (struct ramfs_node *)file->node;
    file->node = NULL;
    node_release(node);
    return 0;
}

static int64_t ramfs_stat_op(void *fs_data, const char *rel_path, bool must_be_dir,
                             struct vfs_stat *out_stat) {
    struct ramfs *fs = (struct ramfs *)fs_data;
    struct ramfs_node *node = NULL;
    int64_t err = ramfs_lookup(fs, rel_path, &node);
    if (err < 0) {
        return err;
    }
    if (must_be_dir && node->type != VFS_TYPE_DIR) {
        return -BRUNOS_ENOTDIR;
    }
    out_stat->type = node->type;
    out_stat->flags = 0;
    out_stat->size = (node->type == VFS_TYPE_FILE) ? node->size : 0;
    return 0;
}

static int64_t ramfs_readdir_op(struct vfs_file *file, struct vfs_dirent *out_entry) {
    struct ramfs_node *dir = (struct ramfs_node *)file->node;
    if (dir->type != VFS_TYPE_DIR) {
        return -BRUNOS_ENOTDIR;
    }

    struct ramfs_node *cur = dir->first_child;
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

static int64_t ramfs_mkdir_op(void *fs_data, const char *rel_path) {
    struct ramfs *fs = (struct ramfs *)fs_data;
    if (strcmp(rel_path, "/") == 0) {
        return -BRUNOS_EEXIST;
    }

    struct ramfs_node *parent = NULL;
    char leaf[VFS_NAME_MAX];
    int64_t err = ramfs_lookup_parent(fs, rel_path, &parent, leaf);
    if (err < 0) {
        return err;
    }
    if (find_child(parent, leaf) != NULL) {
        return -BRUNOS_EEXIST;
    }
    if (alloc_node(VFS_TYPE_DIR, leaf, parent) == NULL) {
        return -BRUNOS_ENOMEM;
    }
    return 0;
}

static int64_t ramfs_unlink_op(void *fs_data, const char *rel_path, bool must_be_dir) {
    struct ramfs *fs = (struct ramfs *)fs_data;
    if (strcmp(rel_path, "/") == 0) {
        return -BRUNOS_EBUSY;
    }

    struct ramfs_node *parent = NULL;
    char leaf[VFS_NAME_MAX];
    int64_t err = ramfs_lookup_parent(fs, rel_path, &parent, leaf);
    if (err < 0) {
        return err;
    }

    struct ramfs_node *node = find_child(parent, leaf);
    if (node == NULL) {
        return -BRUNOS_ENOENT;
    }
    if (must_be_dir && node->type != VFS_TYPE_DIR) {
        return -BRUNOS_ENOTDIR;
    }
    if (node->type == VFS_TYPE_DIR && node->first_child != NULL) {
        return -BRUNOS_ENOTEMPTY;
    }

    detach_child(parent, node);
    node_release(node);
    return 0;
}

static int64_t ramfs_rename_op(void *fs_data, const char *old_rel, bool old_must_be_dir,
                               const char *new_rel, bool new_must_be_dir) {
    struct ramfs *fs = (struct ramfs *)fs_data;
    if (strcmp(old_rel, "/") == 0 || strcmp(new_rel, "/") == 0) {
        return -BRUNOS_EBUSY;
    }

    struct ramfs_node *old_parent = NULL;
    struct ramfs_node *new_parent = NULL;
    char old_leaf[VFS_NAME_MAX];
    char new_leaf[VFS_NAME_MAX];

    int64_t err = ramfs_lookup_parent(fs, old_rel, &old_parent, old_leaf);
    if (err < 0) {
        return err;
    }
    err = ramfs_lookup_parent(fs, new_rel, &new_parent, new_leaf);
    if (err < 0) {
        return err;
    }

    struct ramfs_node *src = find_child(old_parent, old_leaf);
    if (src == NULL) {
        return -BRUNOS_ENOENT;
    }
    if (old_must_be_dir && src->type != VFS_TYPE_DIR) {
        return -BRUNOS_ENOTDIR;
    }
    if (src->type == VFS_TYPE_DIR && is_descendant_of(new_parent, src)) {
        return -BRUNOS_EINVAL;
    }

    struct ramfs_node *dst = find_child(new_parent, new_leaf);
    if (dst == src) {
        return 0;
    }
    if (new_must_be_dir && src->type != VFS_TYPE_DIR) {
        return -BRUNOS_ENOTDIR;
    }

    if (dst != NULL) {
        if (src->type == VFS_TYPE_DIR && dst->type != VFS_TYPE_DIR) {
            return -BRUNOS_ENOTDIR;
        }
        if (src->type != VFS_TYPE_DIR && dst->type == VFS_TYPE_DIR) {
            return -BRUNOS_EISDIR;
        }
        if (dst->type == VFS_TYPE_DIR && dst->first_child != NULL) {
            return -BRUNOS_ENOTEMPTY;
        }
        detach_child(new_parent, dst);
        node_release(dst);
    }

    detach_child(old_parent, src);
    strcpy(src->name, new_leaf);
    src->parent = new_parent;
    src->next_sibling = new_parent->first_child;
    new_parent->first_child = src;
    return 0;
}

static const struct vfs_fs_ops g_ramfs_ops = {
    .readonly = false,
    .open     = ramfs_open_op,
    .read     = ramfs_read_op,
    .write    = ramfs_write_op,
    .seek     = ramfs_seek_op,
    .close    = ramfs_close_op,
    .stat     = ramfs_stat_op,
    .readdir  = ramfs_readdir_op,
    .mkdir    = ramfs_mkdir_op,
    .unlink   = ramfs_unlink_op,
    .rename   = ramfs_rename_op
};

const struct vfs_fs_ops *ramfs_ops(void) {
    return &g_ramfs_ops;
}

static uint64_t ramfs_sum_node(const struct ramfs_node *node) {
    if (node == NULL) return 0;
    uint64_t total = (node->type == VFS_TYPE_FILE) ? node->size : 0;
    for (const struct ramfs_node *c = node->first_child; c != NULL; c = c->next_sibling) {
        total += ramfs_sum_node(c);
    }
    return total;
}

uint64_t ramfs_used_bytes(void *fs_data) {
    const struct ramfs *fs = (const struct ramfs *)fs_data;
    if (fs == NULL || fs->root == NULL) return 0;
    return ramfs_sum_node(fs->root);
}
