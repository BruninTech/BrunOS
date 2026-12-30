#include <brunos/fs.h>
#include <brunos/hwinfo.h>
#include <brunos/syscall.h>
#include <brunos/sysinfo.h>
#include <brunos/theme.h>
#include <brunos/time.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define LINE_MAX        256
#define HISTORY_MAX     64
#define MAX_ARGS        32
#define COMP_MAX        64
#define MAX_ENV_VARS    48
#define ENV_KEY_MAX     32
#define ENV_VAL_MAX     128
#define MAX_ALIASES     32
#define ALIAS_NAME_MAX  32
#define ALIAS_VAL_MAX   160
#define RC_PATH         "/disk/System/brunshrc"
#define HIST_PATH       "/disk/System/history"
#define RC_MAX_BYTES    16384u
#define RC_MAX_LINES    128

struct env_entry {
    bool used;
    char key[ENV_KEY_MAX];
    char val[ENV_VAL_MAX];
};

struct alias_entry {
    bool used;
    char name[ALIAS_NAME_MAX];
    char val[ALIAS_VAL_MAX];
};

static char g_cwd[VFS_PATH_MAX] = "/";
static char g_history[HISTORY_MAX][LINE_MAX];
static int  g_hist_count = 0;
static struct env_entry g_env[MAX_ENV_VARS];
static struct alias_entry g_aliases[MAX_ALIASES];
static int  g_last_status = 0;
static bool g_in_rc = false;

static const char *const g_builtins[] = {
    "help", "ls", "cd", "pwd", "cat", "echo", "mkdir", "rm",
    "cp", "mv", "clear", "mem", "fetch", "date", "hwinfo",
    "export", "unset", "env", "alias", "unalias", "history",
    "desktop", "exit", "reboot", NULL
};

static bool disk_is_mounted(void) {
    struct vfs_stat st;
    return (stat("/disk", &st) == 0 && st.type == VFS_TYPE_DIR);
}

static bool valid_ident_name(const char *s, bool allow_dash) {
    if (s == NULL || s[0] == '\0') return false;
    char c = s[0];
    if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_')) {
        return false;
    }
    for (int i = 1; s[i] != '\0'; i++) {
        c = s[i];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') || c == '_' || (allow_dash && c == '-');
        if (!ok) return false;
    }
    return true;
}

static const char *env_get(const char *key) {
    if (key == NULL) return NULL;
    for (int i = 0; i < MAX_ENV_VARS; i++) {
        if (g_env[i].used && strcmp(g_env[i].key, key) == 0) {
            return g_env[i].val;
        }
    }
    return NULL;
}

static bool env_set(const char *key, const char *val) {
    if (!valid_ident_name(key, false)) return false;
    for (int i = 0; i < MAX_ENV_VARS; i++) {
        if (g_env[i].used && strcmp(g_env[i].key, key) == 0) {
            strncpy(g_env[i].val, val ? val : "", ENV_VAL_MAX - 1);
            g_env[i].val[ENV_VAL_MAX - 1] = '\0';
            return true;
        }
    }
    for (int i = 0; i < MAX_ENV_VARS; i++) {
        if (!g_env[i].used) {
            g_env[i].used = true;
            strncpy(g_env[i].key, key, ENV_KEY_MAX - 1);
            g_env[i].key[ENV_KEY_MAX - 1] = '\0';
            strncpy(g_env[i].val, val ? val : "", ENV_VAL_MAX - 1);
            g_env[i].val[ENV_VAL_MAX - 1] = '\0';
            return true;
        }
    }
    return false;
}

static void env_unset(const char *key) {
    for (int i = 0; i < MAX_ENV_VARS; i++) {
        if (g_env[i].used && strcmp(g_env[i].key, key) == 0) {
            g_env[i].used = false;
            g_env[i].key[0] = '\0';
            g_env[i].val[0] = '\0';
            return;
        }
    }
}

static void env_init(void) {
    memset(g_env, 0, sizeof(g_env));
    (void)env_set("USER", "user");
    (void)env_set("HOST", "brunsh");
    (void)env_set("HOME", "/");
    (void)env_set("PWD", g_cwd);
    (void)env_set("PATH", "/initrd/bin:/initrd/tests");
    (void)env_set("PS1", "classic");
}

static const char *alias_get(const char *name) {
    for (int i = 0; i < MAX_ALIASES; i++) {
        if (g_aliases[i].used && strcmp(g_aliases[i].name, name) == 0) {
            return g_aliases[i].val;
        }
    }
    return NULL;
}

static bool alias_set(const char *name, const char *val) {
    if (!valid_ident_name(name, true)) return false;
    for (int i = 0; i < MAX_ALIASES; i++) {
        if (g_aliases[i].used && strcmp(g_aliases[i].name, name) == 0) {
            strncpy(g_aliases[i].val, val ? val : "", ALIAS_VAL_MAX - 1);
            g_aliases[i].val[ALIAS_VAL_MAX - 1] = '\0';
            return true;
        }
    }
    for (int i = 0; i < MAX_ALIASES; i++) {
        if (!g_aliases[i].used) {
            g_aliases[i].used = true;
            strncpy(g_aliases[i].name, name, ALIAS_NAME_MAX - 1);
            g_aliases[i].name[ALIAS_NAME_MAX - 1] = '\0';
            strncpy(g_aliases[i].val, val ? val : "", ALIAS_VAL_MAX - 1);
            g_aliases[i].val[ALIAS_VAL_MAX - 1] = '\0';
            return true;
        }
    }
    return false;
}

static bool alias_remove(const char *name) {
    for (int i = 0; i < MAX_ALIASES; i++) {
        if (g_aliases[i].used && strcmp(g_aliases[i].name, name) == 0) {
            g_aliases[i].used = false;
            g_aliases[i].name[0] = '\0';
            g_aliases[i].val[0] = '\0';
            return true;
        }
    }
    return false;
}

static void write_str(int fd, const char *s) {
    size_t len = strlen(s);
    if (len > 0) {
        (void)write(fd, s, len);
    }
}

static void write_char(int fd, char c) {
    (void)write(fd, &c, 1);
}

static void write_err(const char *cmd, const char *msg, int64_t err) {
    char buf[160];
    if (err < 0) {
        int n = snprintf(buf, sizeof(buf), "%s: %s (err=%ld)\n", cmd, msg, err);
        if (n > 0) (void)write(2, buf, (size_t)n);
    } else {
        int n = snprintf(buf, sizeof(buf), "%s: %s\n", cmd, msg);
        if (n > 0) (void)write(2, buf, (size_t)n);
    }
}

static void out_printf(int fd, const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    size_t len = (n >= 0 && (size_t)n < sizeof(buf)) ? (size_t)n : (sizeof(buf) - 1);
    (void)write(fd, buf, len);
}

static bool resolve_path(const char *input, char out[VFS_PATH_MAX]) {
    if (input == NULL || input[0] == '\0') {
        strcpy(out, g_cwd);
        return true;
    }

    char combined[VFS_PATH_MAX];
    if (input[0] == '/') {
        if (strlen(input) >= VFS_PATH_MAX) return false;
        strcpy(combined, input);
    } else {
        size_t clen = strlen(g_cwd);
        size_t ilen = strlen(input);
        size_t sep = (clen > 1) ? 1u : 0u;
        if (clen + sep + ilen >= VFS_PATH_MAX) return false;
        strcpy(combined, g_cwd);
        if (sep) strcat(combined, "/");
        strcat(combined, input);
    }

    /* Normalize //, ., .. */
    out[0] = '/';
    out[1] = '\0';
    size_t out_len = 1;
    const char *p = combined;
    while (*p != '\0') {
        while (*p == '/') p++;
        if (*p == '\0') break;
        const char *start = p;
        while (*p != '\0' && *p != '/') p++;
        size_t slen = (size_t)(p - start);
        if (slen == 1 && start[0] == '.') continue;
        if (slen == 2 && start[0] == '.' && start[1] == '.') {
            if (out_len > 1) {
                while (out_len > 1 && out[out_len - 1] != '/') out_len--;
                if (out_len > 1) out_len--;
                out[out_len] = '\0';
            }
            continue;
        }
        size_t need = (out_len > 1 ? 1u : 0u) + slen;
        if (out_len + need >= VFS_PATH_MAX) return false;
        if (out_len > 1) out[out_len++] = '/';
        memcpy(out + out_len, start, slen);
        out_len += slen;
        out[out_len] = '\0';
    }
    return true;
}

static const char *path_basename(const char *path) {
    const char *base = path;
    for (const char *p = path; *p != '\0'; p++) {
        if (*p == '/' && p[1] != '\0') base = p + 1;
    }
    return base;
}

static const char *accent_ansi_from_rgb(uint32_t c) {
    int r = (int)((c >> 16) & 0xFFu);
    int g = (int)((c >> 8) & 0xFFu);
    int b = (int)(c & 0xFFu);
    if (r > g + 40 && r > b + 40) return "\x1b[91m";
    if (g > r + 40 && g > b + 40) return "\x1b[92m";
    if (r > b + 40 && g > b + 40) return "\x1b[93m";
    if (b > r + 40 && g > r + 40) return "\x1b[96m";
    if (r > g + 40 && b > g + 40) return "\x1b[95m";
    return "\x1b[94m";
}

static void theme_prompt_colors(const char **out_user, const char **out_path) {
    struct brunos_theme th;
    (void)theme_get(&th);
    if (th.id == THEME_ID_LIGHT) {
        *out_user = "\x1b[34m";
        *out_path = "\x1b[36m";
    } else if (th.id == THEME_ID_LUNA) {
        *out_user = "\x1b[92m";
        *out_path = "\x1b[94m";
    } else if (th.id == THEME_ID_CUSTOM) {
        *out_user = accent_ansi_from_rgb(th.accent);
        *out_path = accent_ansi_from_rgb(th.border_active);
    } else {
        *out_user = "\x1b[96m";
        *out_path = "\x1b[94m";
    }
}

static void append_str(char *dst, size_t cap, size_t *pos, const char *s) {
    if (s == NULL) return;
    while (*s != '\0' && *pos + 1 < cap) {
        dst[(*pos)++] = *s++;
    }
    dst[*pos] = '\0';
}

static void format_prompt(char buf[VFS_PATH_MAX + 128]) {
    const char *ps1 = env_get("PS1");
    if (ps1 == NULL || ps1[0] == '\0') ps1 = "classic";

    const char *tmpl = ps1;
    if (strcmp(ps1, "classic") == 0)      tmpl = "%u@%h:%d$ ";
    else if (strcmp(ps1, "minimal") == 0) tmpl = "%d $ ";
    else if (strcmp(ps1, "timed") == 0)   tmpl = "[%t] %u@%h:%d$ ";
    else if (strcmp(ps1, "arrow") == 0)   tmpl = "%u@%h %d -> ";

    const char *col_u = "\x1b[96m";
    const char *col_d = "\x1b[94m";
    theme_prompt_colors(&col_u, &col_d);

    const char *user = env_get("USER"); if (user == NULL) user = "user";
    const char *host = env_get("HOST"); if (host == NULL) host = "brunsh";

    size_t pos = 0;
    size_t cap = VFS_PATH_MAX + 128;
    buf[0] = '\0';
    for (const char *p = tmpl; *p != '\0' && pos + 1 < cap; p++) {
        if (*p == '%' && p[1] != '\0') {
            p++;
            if (*p == 'u') {
                append_str(buf, cap, &pos, col_u);
                append_str(buf, cap, &pos, user);
                append_str(buf, cap, &pos, "\x1b[0m");
            } else if (*p == 'h') {
                append_str(buf, cap, &pos, col_u);
                append_str(buf, cap, &pos, host);
                append_str(buf, cap, &pos, "\x1b[0m");
            } else if (*p == 'd') {
                append_str(buf, cap, &pos, col_d);
                append_str(buf, cap, &pos, g_cwd);
                append_str(buf, cap, &pos, "\x1b[0m");
            } else if (*p == 't') {
                struct brunos_time_info ti;
                char tbuf[16];
                if (time_get(&ti) == 0) {
                    (void)snprintf(tbuf, sizeof(tbuf), "%02u:%02u", ti.hour, ti.minute);
                } else {
                    strcpy(tbuf, "00:00");
                }
                append_str(buf, cap, &pos, tbuf);
            } else if (*p == '?') {
                char ebuf[16];
                (void)snprintf(ebuf, sizeof(ebuf), "%d", g_last_status);
                append_str(buf, cap, &pos, ebuf);
            } else if (*p == '%') {
                buf[pos++] = '%';
                buf[pos] = '\0';
            } else {
                buf[pos++] = *p;
                buf[pos] = '\0';
            }
        } else {
            buf[pos++] = *p;
            buf[pos] = '\0';
        }
    }
}

static void redraw_line(const char *prompt, const char *line, int len, int cursor) {
    write_char(1, '\r');
    write_str(1, prompt);
    if (len > 0) {
        (void)write(1, line, (size_t)len);
    }
    write_str(1, "\x1b[K");
    if (cursor < len) {
        out_printf(1, "\x1b[%dD", len - cursor);
    }
}

static void history_save(void) {
    if (!disk_is_mounted()) return;
    (void)mkdir("/disk/System");
    int64_t fd = open(HIST_PATH, O_CREAT | O_WRONLY | O_TRUNC);
    if (fd < 0) return;
    for (int i = 0; i < g_hist_count; i++) {
        size_t len = strlen(g_history[i]);
        if (len > 0) {
            (void)write((int)fd, g_history[i], len);
            (void)write((int)fd, "\n", 1);
        }
    }
    close((int)fd);
}

static void history_add_internal(const char *line, bool persist) {
    if (line[0] == '\0') return;
    if (g_hist_count > 0 && strcmp(g_history[g_hist_count - 1], line) == 0) {
        return;
    }
    if (g_hist_count == HISTORY_MAX) {
        for (int i = 0; i < HISTORY_MAX - 1; i++) {
            strcpy(g_history[i], g_history[i + 1]);
        }
        g_hist_count--;
    }
    strncpy(g_history[g_hist_count], line, LINE_MAX - 1);
    g_history[g_hist_count][LINE_MAX - 1] = '\0';
    g_hist_count++;
    if (persist) {
        history_save();
    }
}

static void history_add(const char *line) {
    history_add_internal(line, !g_in_rc);
}

static void history_load(void) {
    if (!disk_is_mounted()) return;
    int64_t fd = open(HIST_PATH, O_RDONLY);
    if (fd < 0) return;
    char *buf = (char *)malloc(RC_MAX_BYTES + 1u);
    if (buf == NULL) {
        close((int)fd);
        return;
    }
    size_t got = 0;
    while (got < RC_MAX_BYTES) {
        int64_t n = read((int)fd, buf + got, RC_MAX_BYTES - got);
        if (n <= 0) break;
        got += (size_t)n;
    }
    close((int)fd);
    buf[got] = '\0';

    char *p = buf;
    while (*p != '\0') {
        char *ln = p;
        while (*p != '\0' && *p != '\n' && *p != '\r') p++;
        if (*p != '\0') {
            *p++ = '\0';
            while (*p == '\n' || *p == '\r') p++;
        }
        if (ln[0] != '\0') {
            history_add_internal(ln, false);
        }
    }
    free(buf);
}

static int read_byte(void) {
    uint8_t b = 0;
    int64_t r = read(0, &b, 1);
    if (r == 1) return (int)b;
    return -1;
}

struct comp_item {
    char name[VFS_NAME_MAX];
    bool is_dir;
};

static int add_comp(struct comp_item *items, int count, const char *name, bool is_dir) {
    if (count >= COMP_MAX) return count;
    for (int i = 0; i < count; i++) {
        if (strcmp(items[i].name, name) == 0) return count;
    }
    strncpy(items[count].name, name, VFS_NAME_MAX - 1);
    items[count].name[VFS_NAME_MAX - 1] = '\0';
    items[count].is_dir = is_dir;
    return count + 1;
}

static int collect_dir_matches(const char *dir_path, const char *prefix,
                               struct comp_item *items, int count, bool strip_elf) {
    int64_t fd = open(dir_path, O_RDONLY);
    if (fd < 0) return count;

    size_t plen = strlen(prefix);
    struct vfs_dirent ent;
    while (readdir((int)fd, &ent) == 1) {
        char candidate[VFS_NAME_MAX];
        strncpy(candidate, ent.name, VFS_NAME_MAX - 1);
        candidate[VFS_NAME_MAX - 1] = '\0';
        if (strip_elf) {
            size_t clen = strlen(candidate);
            if (clen > 4 && strcmp(candidate + clen - 4, ".elf") == 0) {
                candidate[clen - 4] = '\0';
            }
        }
        if (strncmp(candidate, prefix, plen) == 0) {
            count = add_comp(items, count, candidate, ent.type == VFS_TYPE_DIR);
        }
    }
    close((int)fd);
    return count;
}

static void handle_tab_completion(const char *prompt, char *line, int *len, int *cursor) {
    int tok_start = *cursor;
    while (tok_start > 0 && line[tok_start - 1] != ' ') {
        tok_start--;
    }
    int tok_len = *cursor - tok_start;
    char tok[VFS_PATH_MAX];
    if (tok_len < 0 || (uint32_t)tok_len >= VFS_PATH_MAX) return;
    memcpy(tok, line + tok_start, (size_t)tok_len);
    tok[tok_len] = '\0';

    bool is_first_word = true;
    for (int i = 0; i < tok_start; i++) {
        if (line[i] != ' ') {
            is_first_word = false;
            break;
        }
    }

    static struct comp_item items[COMP_MAX];
    int count = 0;
    const char *slash = strrchr(tok, '/');
    char dir_prefix[VFS_PATH_MAX];
    char leaf_prefix[VFS_NAME_MAX];
    dir_prefix[0] = '\0';

    if (slash != NULL) {
        size_t dplen = (size_t)(slash - tok + 1);
        memcpy(dir_prefix, tok, dplen);
        dir_prefix[dplen] = '\0';
        strncpy(leaf_prefix, slash + 1, VFS_NAME_MAX - 1);
        leaf_prefix[VFS_NAME_MAX - 1] = '\0';

        char raw_dir[VFS_PATH_MAX];
        if (dplen == 1 && tok[0] == '/') {
            strcpy(raw_dir, "/");
        } else {
            memcpy(raw_dir, tok, dplen - 1);
            raw_dir[dplen - 1] = '\0';
        }
        char abs_dir[VFS_PATH_MAX];
        if (!resolve_path(raw_dir, abs_dir)) return;
        count = collect_dir_matches(abs_dir, leaf_prefix, items, count, false);
    } else if (is_first_word) {
        strncpy(leaf_prefix, tok, VFS_NAME_MAX - 1);
        leaf_prefix[VFS_NAME_MAX - 1] = '\0';
        size_t plen = strlen(leaf_prefix);
        for (int i = 0; g_builtins[i] != NULL; i++) {
            if (strncmp(g_builtins[i], leaf_prefix, plen) == 0) {
                count = add_comp(items, count, g_builtins[i], false);
            }
        }
        count = collect_dir_matches("/initrd/bin", leaf_prefix, items, count, true);
        count = collect_dir_matches("/initrd/tests", leaf_prefix, items, count, true);
        count = collect_dir_matches(g_cwd, leaf_prefix, items, count, false);
    } else {
        strncpy(leaf_prefix, tok, VFS_NAME_MAX - 1);
        leaf_prefix[VFS_NAME_MAX - 1] = '\0';
        count = collect_dir_matches(g_cwd, leaf_prefix, items, count, false);
    }

    if (count == 0) {
        return;
    }

    /* Compute longest common prefix across matches. */
    size_t lcp = strlen(items[0].name);
    for (int i = 1; i < count; i++) {
        size_t j = 0;
        while (j < lcp && items[0].name[j] == items[i].name[j]) j++;
        lcp = j;
    }

    size_t base_len = strlen(leaf_prefix);
    if (lcp > base_len || count == 1) {
        char insert[VFS_NAME_MAX + 2];
        size_t ins_len = 0;
        for (size_t i = base_len; i < lcp && ins_len < VFS_NAME_MAX; i++) {
            insert[ins_len++] = items[0].name[i];
        }
        if (count == 1) {
            insert[ins_len++] = items[0].is_dir ? '/' : ' ';
        }
        if (*len + (int)ins_len < LINE_MAX - 1) {
            memmove(line + *cursor + ins_len, line + *cursor, (size_t)(*len - *cursor));
            memcpy(line + *cursor, insert, ins_len);
            *len += (int)ins_len;
            *cursor += (int)ins_len;
            line[*len] = '\0';
            redraw_line(prompt, line, *len, *cursor);
        }
        return;
    }

    /* Multiple matches with no further common prefix: display candidates. */
    write_char(1, '\n');
    for (int i = 0; i < count; i++) {
        out_printf(1, "%s%s  ", items[i].name, items[i].is_dir ? "/" : "");
    }
    write_char(1, '\n');
    redraw_line(prompt, line, *len, *cursor);
}

static bool read_line(char *line) {
    char prompt[VFS_PATH_MAX + 128];
    format_prompt(prompt);
    write_str(1, prompt);

    int len = 0;
    int cursor = 0;
    int hist_idx = g_hist_count;
    char draft[LINE_MAX];
    draft[0] = '\0';
    line[0] = '\0';

    for (;;) {
        int ch = read_byte();
        if (ch < 0) {
            return false;
        }

        if (ch == '\n' || ch == '\r') {
            write_char(1, '\n');
            line[len] = '\0';
            return true;
        }
        if (ch == 0x03) { /* Ctrl+C */
            write_str(1, "^C\n");
            line[0] = '\0';
            return true;
        }
        if (ch == 0x0C) { /* Ctrl+L */
            write_str(1, "\x1b[2J\x1b[H");
            redraw_line(prompt, line, len, cursor);
            continue;
        }
        if (ch == '\t') {
            handle_tab_completion(prompt, line, &len, &cursor);
            continue;
        }
        if (ch == '\b' || ch == 0x7F) {
            if (cursor > 0) {
                if (cursor == len) {
                    cursor--;
                    len--;
                    line[len] = '\0';
                    write_str(1, "\b \b");
                } else {
                    memmove(line + cursor - 1, line + cursor, (size_t)(len - cursor));
                    cursor--;
                    len--;
                    line[len] = '\0';
                    redraw_line(prompt, line, len, cursor);
                }
            }
            continue;
        }
        if (ch == 0x1B) {
            int c1 = read_byte();
            if (c1 < 0) return false;
            if (c1 == '[') {
                int c2 = read_byte();
                if (c2 < 0) return false;
                if (c2 == 'A') { /* Up arrow */
                    if (g_hist_count > 0 && hist_idx > 0) {
                        if (hist_idx == g_hist_count) {
                            strncpy(draft, line, LINE_MAX - 1);
                            draft[LINE_MAX - 1] = '\0';
                        }
                        hist_idx--;
                        strcpy(line, g_history[hist_idx]);
                        len = (int)strlen(line);
                        cursor = len;
                        redraw_line(prompt, line, len, cursor);
                    }
                } else if (c2 == 'B') { /* Down arrow */
                    if (hist_idx < g_hist_count) {
                        hist_idx++;
                        if (hist_idx == g_hist_count) {
                            strcpy(line, draft);
                        } else {
                            strcpy(line, g_history[hist_idx]);
                        }
                        len = (int)strlen(line);
                        cursor = len;
                        redraw_line(prompt, line, len, cursor);
                    }
                } else if (c2 == 'C') { /* Right arrow */
                    if (cursor < len) {
                        cursor++;
                        write_str(1, "\x1b[C");
                    }
                } else if (c2 == 'D') { /* Left arrow */
                    if (cursor > 0) {
                        cursor--;
                        write_str(1, "\x1b[D");
                    }
                } else if (c2 == 'H') { /* Home */
                    if (cursor > 0) {
                        cursor = 0;
                        redraw_line(prompt, line, len, cursor);
                    }
                } else if (c2 == 'F') { /* End */
                    if (cursor < len) {
                        cursor = len;
                        redraw_line(prompt, line, len, cursor);
                    }
                } else if (c2 == '3') { /* Delete: \x1b[3~ */
                    int c3 = read_byte();
                    if (c3 < 0) return false;
                    if (c3 == '~' && cursor < len) {
                        memmove(line + cursor, line + cursor + 1, (size_t)(len - cursor - 1));
                        len--;
                        line[len] = '\0';
                        redraw_line(prompt, line, len, cursor);
                    }
                }
            }
            continue;
        }

        /* Printable ASCII (0x20..0x7E) or Latin-1 ABNT2 accent (0xA0..0xFF). */
        if ((ch >= 0x20 && ch <= 0x7E) || (ch >= 0xA0 && ch <= 0xFF)) {
            if (len < LINE_MAX - 1) {
                if (cursor == len) {
                    line[len++] = (char)ch;
                    cursor++;
                    line[len] = '\0';
                    write_char(1, (char)ch);
                } else {
                    memmove(line + cursor + 1, line + cursor, (size_t)(len - cursor));
                    line[cursor] = (char)ch;
                    cursor++;
                    len++;
                    line[len] = '\0';
                    redraw_line(prompt, line, len, cursor);
                }
            }
        }
    }
}

static void expand_env_vars(const char *src, char *dst, size_t cap) {
    size_t pos = 0;
    char quote = 0;
    dst[0] = '\0';

    for (const char *p = src; *p != '\0' && pos + 1 < cap; ) {
        if (*p == '\'' && quote != '"') {
            quote = (quote == '\'') ? 0 : '\'';
            dst[pos++] = *p++;
            continue;
        }
        if (*p == '"' && quote != '\'') {
            quote = (quote == '"') ? 0 : '"';
            dst[pos++] = *p++;
            continue;
        }
        if (*p == '$' && quote != '\'') {
            if (p[1] == '?') {
                char ebuf[16];
                (void)snprintf(ebuf, sizeof(ebuf), "%d", g_last_status);
                append_str(dst, cap, &pos, ebuf);
                p += 2;
                continue;
            }
            if (p[1] == '{') {
                const char *s = p + 2;
                const char *e = strchr(s, '}');
                if (e != NULL && e > s && (size_t)(e - s) < ENV_KEY_MAX) {
                    char key[ENV_KEY_MAX];
                    size_t klen = (size_t)(e - s);
                    memcpy(key, s, klen);
                    key[klen] = '\0';
                    const char *val = env_get(key);
                    if (val != NULL) append_str(dst, cap, &pos, val);
                    p = e + 1;
                    continue;
                }
            } else if ((p[1] >= 'A' && p[1] <= 'Z') ||
                       (p[1] >= 'a' && p[1] <= 'z') || p[1] == '_') {
                char key[ENV_KEY_MAX];
                size_t klen = 0;
                p++;
                while (((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
                        (*p >= '0' && *p <= '9') || *p == '_') && klen + 1 < ENV_KEY_MAX) {
                    key[klen++] = *p++;
                }
                key[klen] = '\0';
                const char *val = env_get(key);
                if (val != NULL) append_str(dst, cap, &pos, val);
                continue;
            }
        }
        dst[pos++] = *p++;
    }
    dst[pos] = '\0';
}

static void expand_aliases(const char *src, char *dst, size_t cap) {
    char work[LINE_MAX * 2];
    strncpy(work, src, sizeof(work) - 1);
    work[sizeof(work) - 1] = '\0';

    char visited[4][ALIAS_NAME_MAX];
    int vcnt = 0;

    for (int hop = 0; hop < 4; hop++) {
        char *p = work;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0' || *p == '\'' || *p == '"') break;
        char *end = p;
        while (*end != '\0' && *end != ' ' && *end != '\t' && *end != '>') end++;
        size_t nlen = (size_t)(end - p);
        if (nlen == 0 || nlen >= ALIAS_NAME_MAX) break;

        char name[ALIAS_NAME_MAX];
        memcpy(name, p, nlen);
        name[nlen] = '\0';

        /* Do not expand alias definitions themselves */
        if (strcmp(name, "alias") == 0 || strcmp(name, "unalias") == 0) break;

        bool seen = false;
        for (int i = 0; i < vcnt; i++) {
            if (strcmp(visited[i], name) == 0) { seen = true; break; }
        }
        if (seen) break;

        const char *rep = alias_get(name);
        if (rep == NULL) break;

        strncpy(visited[vcnt++], name, ALIAS_NAME_MAX - 1);
        visited[vcnt - 1][ALIAS_NAME_MAX - 1] = '\0';

        char next[LINE_MAX * 2];
        size_t pos = 0;
        next[0] = '\0';
        append_str(next, sizeof(next), &pos, rep);
        append_str(next, sizeof(next), &pos, end);
        strcpy(work, next);
    }

    strncpy(dst, work, cap - 1);
    dst[cap - 1] = '\0';
}

static int parse_command(const char *line, char *buf, size_t buf_cap,
                         char *argv[MAX_ARGS + 1],
                         char **redir_path, bool *redir_append) {
    *redir_path = NULL;
    *redir_append = false;
    int argc = 0;
    const char *p = line;
    size_t pos = 0;

    while (*p != '\0') {
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0') break;

        if (*p == '>') {
            *redir_append = (p[1] == '>');
            p += (*redir_append) ? 2 : 1;
            while (*p == ' ' || *p == '\t') p++;
            if (*p == '\0') break;
            if (pos >= buf_cap) break;
            *redir_path = buf + pos;
            char quote = 0;
            while (*p != '\0' && (quote != 0 || (*p != ' ' && *p != '\t' && *p != '>'))) {
                if (quote == 0 && (*p == '\'' || *p == '"')) {
                    quote = *p++;
                    continue;
                }
                if (quote != 0 && *p == quote) {
                    quote = 0;
                    p++;
                    continue;
                }
                if (pos + 1 < buf_cap) {
                    buf[pos++] = *p;
                }
                p++;
            }
            if (pos < buf_cap) buf[pos++] = '\0';
            else buf[buf_cap - 1] = '\0';
            continue;
        }

        if (argc >= MAX_ARGS) break;
        if (pos >= buf_cap) break;
        argv[argc++] = buf + pos;
        char quote = 0;
        while (*p != '\0' && (quote != 0 || (*p != ' ' && *p != '\t' && *p != '>'))) {
            if (quote == 0 && (*p == '\'' || *p == '"')) {
                quote = *p++;
                continue;
            }
            if (quote != 0 && *p == quote) {
                quote = 0;
                p++;
                continue;
            }
            if (pos + 1 < buf_cap) {
                buf[pos++] = *p;
            }
            p++;
        }
        if (pos < buf_cap) buf[pos++] = '\0';
        else buf[buf_cap - 1] = '\0';
    }

    argv[argc] = NULL;
    return argc;
}

static void cmd_help(int out_fd) {
    write_str(out_fd,
        "BrunOS Shell (brunsh)\n"
        "Commands:\n"
        "  help                Show this help\n"
        "  ls [path]           List directory contents\n"
        "  cd [path]           Change current directory\n"
        "  pwd                 Print current directory\n"
        "  cat <file>...       Print file contents\n"
        "  echo [args...]      Print text (supports > and >>)\n"
        "  mkdir <dir>...      Create directory\n"
        "  rm <path>...        Remove file or empty directory\n"
        "  cp <src> <dst>      Copy file\n"
        "  mv <src> <dst>      Move or rename file/directory\n"
        "  clear               Clear screen\n"
        "  mem                 Show memory usage\n"
        "  fetch               Show system summary\n"
        "  date                Show current date, time, timezone and RTC mode\n"
        "  hwinfo              Show CPU, RAM, display, storage and PCI hardware\n"
        "  export [KEY=VAL..]  Set/list environment variables ($VAR, ${VAR}, $?)\n"
        "  unset <KEY>...      Remove environment variable(s)\n"
        "  env                 Print environment variables\n"
        "  alias [name='cmd']  List or define command alias\n"
        "  unalias <name>...   Remove alias(es)\n"
        "  history             Show command history (/disk/System/history)\n"
        "  desktop             Return to the GUI desktop\n"
        "  exit [code]         Exit the shell\n"
        "  reboot              Reboot the system\n"
        "  <prog> [args...]    Run ELF from /initrd/bin or /initrd/tests\n"
        "PS1 presets: classic, minimal, timed, arrow | Tokens: %u %h %d %t %? %\n"
        "Startup: /disk/System/brunshrc (auto-run when /disk is mounted)\n"
        "Keys: Arrows (edit/history), Home/End, Del, Tab (complete), Ctrl+C (kill), Ctrl+L (clear), F2 (ABNT2/US)\n");
}

static void cmd_ls(int argc, char **argv, int out_fd) {
    char target[VFS_PATH_MAX];
    const char *arg = (argc > 1) ? argv[1] : g_cwd;
    if (!resolve_path(arg, target)) {
        write_err("ls", "path too long", -1);
        return;
    }

    struct vfs_stat st;
    int64_t r = stat(target, &st);
    if (r < 0) {
        write_err("ls", target, r);
        return;
    }
    if (st.type == VFS_TYPE_FILE) {
        out_printf(out_fd, "%s  %lu B\n", path_basename(target), st.size);
        return;
    }

    int64_t fd = open(target, O_RDONLY);
    if (fd < 0) {
        write_err("ls", target, fd);
        return;
    }

    struct vfs_dirent ent;
    int count = 0;
    while ((r = readdir((int)fd, &ent)) == 1) {
        if (ent.type == VFS_TYPE_DIR) {
            out_printf(out_fd, "  \x1b[96m%s/\x1b[0m\n", ent.name);
        } else {
            out_printf(out_fd, "  %s  \x1b[90m(%lu B)\x1b[0m\n", ent.name, ent.size);
        }
        count++;
    }
    close((int)fd);
    if (count == 0) {
        write_str(out_fd, "  (empty)\n");
    }
}

static void cmd_cd(int argc, char **argv) {
    char target[VFS_PATH_MAX];
    const char *home = env_get("HOME");
    const char *arg = (argc > 1) ? argv[1] : ((home && home[0]) ? home : "/");
    if (!resolve_path(arg, target)) {
        write_err("cd", "path too long", -1);
        g_last_status = 1;
        return;
    }

    struct vfs_stat st;
    int64_t r = stat(target, &st);
    if (r < 0) {
        write_err("cd", target, r);
        g_last_status = 1;
        return;
    }
    if (st.type != VFS_TYPE_DIR) {
        write_err("cd", "not a directory", -BRUNOS_ENOTDIR);
        g_last_status = 1;
        return;
    }
    strcpy(g_cwd, target);
    (void)env_set("PWD", g_cwd);
    g_last_status = 0;
}

static void cmd_cat(int argc, char **argv, int out_fd) {
    if (argc < 2) {
        write_err("cat", "usage: cat <file>...", -1);
        return;
    }
    uint8_t buf[512];
    for (int i = 1; i < argc; i++) {
        char path[VFS_PATH_MAX];
        if (!resolve_path(argv[i], path)) {
            write_err("cat", "path too long", -1);
            continue;
        }
        int64_t fd = open(path, O_RDONLY);
        if (fd < 0) {
            write_err("cat", argv[i], fd);
            continue;
        }
        int64_t n;
        while ((n = read((int)fd, buf, sizeof(buf))) > 0) {
            (void)write(out_fd, buf, (size_t)n);
        }
        if (n < 0) {
            write_err("cat", argv[i], n);
        }
        close((int)fd);
    }
}

static void cmd_cp(int argc, char **argv) {
    if (argc != 3) {
        write_err("cp", "usage: cp <src> <dst>", -1);
        return;
    }
    char src[VFS_PATH_MAX], dst[VFS_PATH_MAX];
    if (!resolve_path(argv[1], src) || !resolve_path(argv[2], dst)) {
        write_err("cp", "path too long", -1);
        return;
    }

    struct vfs_stat dst_st;
    if (stat(dst, &dst_st) == 0 && dst_st.type == VFS_TYPE_DIR) {
        const char *base = path_basename(src);
        size_t sep = (strlen(dst) > 1) ? 1u : 0u;
        if (strlen(dst) + sep + strlen(base) >= VFS_PATH_MAX) {
            write_err("cp", "destination path too long", -1);
            return;
        }
        if (sep) strcat(dst, "/");
        strcat(dst, base);
    }

    int64_t sfd = open(src, O_RDONLY);
    if (sfd < 0) {
        write_err("cp", argv[1], sfd);
        return;
    }
    int64_t dfd = open(dst, O_CREAT | O_WRONLY | O_TRUNC);
    if (dfd < 0) {
        close((int)sfd);
        write_err("cp", argv[2], dfd);
        return;
    }

    uint8_t buf[512];
    int64_t n;
    while ((n = read((int)sfd, buf, sizeof(buf))) > 0) {
        int64_t w = write((int)dfd, buf, (size_t)n);
        if (w != n) {
            write_err("cp", "write failed", w);
            break;
        }
    }
    close((int)sfd);
    close((int)dfd);
}

static void cmd_mv(int argc, char **argv) {
    if (argc != 3) {
        write_err("mv", "usage: mv <src> <dst>", -1);
        return;
    }
    char src[VFS_PATH_MAX], dst[VFS_PATH_MAX];
    if (!resolve_path(argv[1], src) || !resolve_path(argv[2], dst)) {
        write_err("mv", "path too long", -1);
        return;
    }

    struct vfs_stat dst_st;
    if (stat(dst, &dst_st) == 0 && dst_st.type == VFS_TYPE_DIR) {
        const char *base = path_basename(src);
        size_t sep = (strlen(dst) > 1) ? 1u : 0u;
        if (strlen(dst) + sep + strlen(base) >= VFS_PATH_MAX) {
            write_err("mv", "destination path too long", -1);
            return;
        }
        if (sep) strcat(dst, "/");
        strcat(dst, base);
    }

    int64_t r = rename(src, dst);
    if (r < 0) {
        write_err("mv", argv[1], r);
    }
}

static void cmd_mem(int out_fd) {
    struct brunos_sysinfo info;
    if (sysinfo(&info) < 0) {
        write_err("mem", "sysinfo failed", -1);
        return;
    }

    uint64_t total_mib = (info.total_pages * info.page_size) / (1024ULL * 1024ULL);
    uint64_t free_mib  = (info.free_pages  * info.page_size) / (1024ULL * 1024ULL);
    uint64_t used_pages = info.total_pages - info.free_pages;
    uint64_t used_mib  = (used_pages * info.page_size) / (1024ULL * 1024ULL);

    out_printf(out_fd,
        "Physical Memory:\n"
        "  Total : %lu MiB (%lu pages)\n"
        "  Used  : %lu MiB (%lu pages)\n"
        "  Free  : %lu MiB (%lu pages)\n"
        "Kernel Heap:\n"
        "  Total : %lu KiB (%lu B)\n"
        "  Used  : %lu B\n"
        "  Free  : %lu B\n",
        total_mib, info.total_pages,
        used_mib, used_pages,
        free_mib, info.free_pages,
        info.heap_total / 1024ULL, info.heap_total,
        info.heap_used, info.heap_free);
}

static void fmt_bytes_short(uint64_t bytes, char *out, size_t cap) {
    if (bytes >= (1024ULL * 1024ULL * 1024ULL)) {
        uint64_t tenths = (bytes * 10ULL) / (1024ULL * 1024ULL * 1024ULL);
        (void)snprintf(out, cap, "%lu.%lu GiB", tenths / 10ULL, tenths % 10ULL);
    } else if (bytes >= (1024ULL * 1024ULL)) {
        uint64_t tenths = (bytes * 10ULL) / (1024ULL * 1024ULL);
        (void)snprintf(out, cap, "%lu.%lu MiB", tenths / 10ULL, tenths % 10ULL);
    } else if (bytes >= 1024ULL) {
        uint64_t k = bytes / 1024ULL;
        (void)snprintf(out, cap, "%lu KiB", k);
    } else {
        (void)snprintf(out, cap, "%lu B", bytes);
    }
}

static void fmt_uptime_ff(uint64_t ms, char *out, size_t cap) {
    uint64_t secs = ms / 1000ULL;
    uint64_t hrs = secs / 3600ULL;
    uint64_t mins = (secs % 3600ULL) / 60ULL;
    uint64_t s = secs % 60ULL;
    if (hrs > 0) {
        (void)snprintf(out, cap, "%lu %s, %lu %s, %lu %s",
                       hrs, (hrs == 1) ? "hour" : "hours",
                       mins, (mins == 1) ? "min" : "mins",
                       s, (s == 1) ? "sec" : "secs");
    } else if (mins > 0) {
        (void)snprintf(out, cap, "%lu %s, %lu %s",
                       mins, (mins == 1) ? "min" : "mins",
                       s, (s == 1) ? "sec" : "secs");
    } else {
        (void)snprintf(out, cap, "%lu %s", s, (s == 1) ? "sec" : "secs");
    }
}

static const char *pci_vendor_name(uint16_t vid) {
    switch (vid) {
    case 0x8086: return "Intel";
    case 0x10DE: return "NVIDIA";
    case 0x1002: return "AMD";
    case 0x1234: return "QEMU";
    case 0x1AF4: return "VirtIO";
    case 0x15AD: return "VMware";
    case 0x1B36: return "Red Hat";
    default:     return "PCI";
    }
}

static bool format_gpu_name(const struct brunos_hwinfo *hw, char *out, size_t cap) {
    for (uint32_t i = 0; i < hw->pci_count; i++) {
        const struct brunos_pci_entry *p = &hw->pci[i];
        if (p->class_code != 0x03u) continue;
        if (p->vendor_id == 0x8086 && p->device_id == 0x0A16) {
            (void)snprintf(out, cap, "Intel HD Graphics 4400");
        } else if (p->vendor_id == 0x1234 && p->device_id == 0x1111) {
            (void)snprintf(out, cap, "QEMU Standard VGA");
        } else if (p->vendor_id == 0x1AF4 && p->device_id == 0x1050) {
            (void)snprintf(out, cap, "VirtIO GPU");
        } else if (p->vendor_id == 0x15AD && p->device_id == 0x0405) {
            (void)snprintf(out, cap, "VMware SVGA II");
        } else if (p->vendor_id == 0x1B36 && p->device_id == 0x0100) {
            (void)snprintf(out, cap, "QEMU QXL VGA");
        } else {
            (void)snprintf(out, cap, "%s Display [%04X:%04X]",
                           pci_vendor_name(p->vendor_id), p->vendor_id, p->device_id);
        }
        return true;
    }
    return false;
}

static bool format_audio_name(const struct brunos_hwinfo *hw, char *out, size_t cap) {
    if (hw->ac97_ok) {
        (void)snprintf(out, cap, "Intel ICH AC97 (%u Hz)", hw->ac97_rate);
        return true;
    }
    if (hw->noaudio) {
        return false;
    }
    for (uint32_t i = 0; i < hw->pci_count; i++) {
        const struct brunos_pci_entry *p = &hw->pci[i];
        if (p->class_code == 0x04u && (p->subclass == 0x01u || p->subclass == 0x03u)) {
            (void)snprintf(out, cap, "%s %s [%04X:%04X]",
                           pci_vendor_name(p->vendor_id),
                           (p->subclass == 0x03u) ? "HD Audio" : "AC97",
                           p->vendor_id, p->device_id);
            return true;
        }
    }
    return false;
}

static void strip_brand_at(const char *brand, char *out, size_t cap) {
    size_t len = 0;
    for (const char *p = brand; *p != '\0' && len + 1 < cap; p++) {
        if (*p == '@') {
            break;
        }
        out[len++] = *p;
    }
    while (len > 0 && out[len - 1] == ' ') {
        len--;
    }
    out[len] = '\0';
}

static void cmd_fetch(int out_fd) {
    struct brunos_sysinfo info;
    if (sysinfo(&info) < 0) {
        write_err("fetch", "sysinfo failed", -1);
        return;
    }

    struct brunos_hwinfo *hw = (struct brunos_hwinfo *)malloc(sizeof(*hw));
    if (hw == NULL) {
        write_err("fetch", "out of memory", -1);
        return;
    }
    if (hwinfo_get(hw) < 0) {
        free(hw);
        write_err("fetch", "hwinfo failed", -1);
        return;
    }

    static const char *const logo_lines[5] = {
        "\x1b[97m####### \x1b[0m",
        "\x1b[97m##    ##\x1b[0m",
        "\x1b[96m####### \x1b[0m",
        "\x1b[94m##    ##\x1b[0m",
        "\x1b[94m####### \x1b[0m",
    };

    char lines[20][144];
    int nlines = 0;

    const char *fuser = env_get("USER"); if (!fuser || !fuser[0]) fuser = "user";
    const char *fhost = env_get("HOST"); if (!fhost || !fhost[0]) fhost = "brunsh";
    char hdr[96];
    (void)snprintf(hdr, sizeof(hdr), "%s@%s", fuser, fhost);
    size_t hlen = strlen(hdr);
    char uline[96];
    if (hlen >= sizeof(uline)) hlen = sizeof(uline) - 1;
    memset(uline, '-', hlen);
    uline[hlen] = '\0';

    (void)snprintf(lines[nlines++], sizeof(lines[0]), "\x1b[1;96m%s\x1b[0m", hdr);
    (void)snprintf(lines[nlines++], sizeof(lines[0]), "%s", uline);
    (void)snprintf(lines[nlines++], sizeof(lines[0]),
                   "\x1b[94mOS\x1b[0m: BrunOS x86_64");
    (void)snprintf(lines[nlines++], sizeof(lines[0]),
                   "\x1b[94mKernel\x1b[0m: BrunOS %s",
                   hw->kernel_version[0] ? hw->kernel_version : "0.1.0");

    char upbuf[64];
    fmt_uptime_ff(info.uptime_ms, upbuf, sizeof(upbuf));
    (void)snprintf(lines[nlines++], sizeof(lines[0]),
                   "\x1b[94mUptime\x1b[0m: %s", upbuf);
    (void)snprintf(lines[nlines++], sizeof(lines[0]),
                   "\x1b[94mShell\x1b[0m: brunsh");
    (void)snprintf(lines[nlines++], sizeof(lines[0]),
                   "\x1b[94mDisplay\x1b[0m: %lux%lu @ %ubpp",
                   hw->fb_width, hw->fb_height, hw->fb_bpp);

    if (hw->gui_active) {
        struct brunos_theme th;
        (void)theme_get(&th);
        (void)snprintf(lines[nlines++], sizeof(lines[0]),
                       "\x1b[94mDesktop\x1b[0m: BrunOS Desktop (%s)", theme_name(th.id));
        (void)snprintf(lines[nlines++], sizeof(lines[0]),
                       "\x1b[94mWM\x1b[0m: BrunOS Compositor");
    }

    char cpu_clean[56];
    strip_brand_at(hw->cpu_brand, cpu_clean, sizeof(cpu_clean));
    if (cpu_clean[0] == '\0') {
        strncpy(cpu_clean, hw->cpu_vendor, sizeof(cpu_clean) - 1);
        cpu_clean[sizeof(cpu_clean) - 1] = '\0';
    }
    if (hw->cpu_mhz > 0) {
        uint32_t ghz_w = hw->cpu_mhz / 1000u;
        uint32_t ghz_f = (hw->cpu_mhz % 1000u) / 10u;
        (void)snprintf(lines[nlines++], sizeof(lines[0]),
                       "\x1b[94mCPU\x1b[0m: %s (%u) @ %u.%02u GHz",
                       cpu_clean, hw->logical_cpus, ghz_w, ghz_f);
    } else {
        (void)snprintf(lines[nlines++], sizeof(lines[0]),
                       "\x1b[94mCPU\x1b[0m: %s (%u)",
                       cpu_clean, hw->logical_cpus);
    }

    char gpubuf[64];
    if (format_gpu_name(hw, gpubuf, sizeof(gpubuf))) {
        (void)snprintf(lines[nlines++], sizeof(lines[0]),
                       "\x1b[94mGPU\x1b[0m: %s", gpubuf);
    }

    uint64_t total_bytes = hw->total_pages * hw->page_size;
    uint64_t used_bytes  = (hw->total_pages >= hw->free_pages)
                           ? ((hw->total_pages - hw->free_pages) * hw->page_size) : 0;
    uint64_t mem_pct = (total_bytes > 0) ? ((used_bytes * 100ULL) / total_bytes) : 0;
    char mb_used[24], mb_tot[24];
    fmt_bytes_short(used_bytes, mb_used, sizeof(mb_used));
    fmt_bytes_short(total_bytes, mb_tot, sizeof(mb_tot));
    (void)snprintf(lines[nlines++], sizeof(lines[0]),
                   "\x1b[94mMemory\x1b[0m: %s / %s (\x1b[92m%lu%%\x1b[0m)",
                   mb_used, mb_tot, mem_pct);

    for (uint32_t i = 0; i < hw->fs_count && nlines < 16; i++) {
        const struct brunos_fs_entry *fe = &hw->fs[i];
        char du[24], dt[24];
        fmt_bytes_short(fe->used_bytes, du, sizeof(du));
        fmt_bytes_short(fe->total_bytes, dt, sizeof(dt));
        uint64_t pct = (fe->total_bytes > 0)
                       ? ((fe->used_bytes * 100ULL) / fe->total_bytes) : 0;
        const char *pcol = (pct >= 85) ? "\x1b[91m" : ((pct >= 50) ? "\x1b[93m" : "\x1b[92m");
        (void)snprintf(lines[nlines++], sizeof(lines[0]),
                       "\x1b[94mDisk (%s)\x1b[0m: %s / %s (%s%lu%%\x1b[0m) - %s",
                       fe->mount, du, dt, pcol, pct, fe->fstype);
    }

    char audiobuf[64];
    if (nlines < 17 && format_audio_name(hw, audiobuf, sizeof(audiobuf))) {
        (void)snprintf(lines[nlines++], sizeof(lines[0]),
                       "\x1b[94mAudio\x1b[0m: %s", audiobuf);
    }

    /* Blank separator + 2 rows of 8 ANSI color palette blocks */
    lines[nlines++][0] = '\0';
    (void)snprintf(lines[nlines++], sizeof(lines[0]),
                   "\x1b[40m   \x1b[41m   \x1b[42m   \x1b[43m   "
                   "\x1b[44m   \x1b[45m   \x1b[46m   \x1b[47m   \x1b[0m");
    (void)snprintf(lines[nlines++], sizeof(lines[0]),
                   "\x1b[100m   \x1b[101m   \x1b[102m   \x1b[103m   "
                   "\x1b[104m   \x1b[105m   \x1b[106m   \x1b[107m   \x1b[0m");

    int total_rows = (nlines > 5) ? nlines : 5;
    for (int r = 0; r < total_rows; r++) {
        const char *left = (r < 5) ? logo_lines[r] : "        ";
        const char *right = (r < nlines) ? lines[r] : "";
        out_printf(out_fd, "%s   %s\n", left, right);
    }

    free(hw);
}

static bool try_resolve_exec(const char *cmd, char out[VFS_PATH_MAX]) {
    struct vfs_stat st;
    if (strchr(cmd, '/') != NULL) {
        if (!resolve_path(cmd, out)) return false;
        return (stat(out, &st) == 0 && st.type == VFS_TYPE_FILE);
    }

    static const char *const dirs[] = { "/initrd/bin/", "/initrd/tests/", NULL };
    for (int i = 0; dirs[i] != NULL; i++) {
        (void)snprintf(out, VFS_PATH_MAX, "%s%s.elf", dirs[i], cmd);
        if (stat(out, &st) == 0 && st.type == VFS_TYPE_FILE) return true;
        (void)snprintf(out, VFS_PATH_MAX, "%s%s", dirs[i], cmd);
        if (stat(out, &st) == 0 && st.type == VFS_TYPE_FILE) return true;
    }

    if (resolve_path(cmd, out) && stat(out, &st) == 0 && st.type == VFS_TYPE_FILE) {
        return true;
    }
    return false;
}

static void execute_line(char *raw_line) {
    char aliased[LINE_MAX * 2];
    char expanded[LINE_MAX * 2];
    /* Skip blank / comment lines */
    const char *trim = raw_line;
    while (*trim == ' ' || *trim == '\t') trim++;
    if (*trim == '\0' || *trim == '#') return;

    expand_aliases(trim, aliased, sizeof(aliased));
    expand_env_vars(aliased, expanded, sizeof(expanded));

    char parsed[LINE_MAX * 2 + MAX_ARGS];
    char *argv[MAX_ARGS + 1];
    char *redir_path = NULL;
    bool redir_append = false;
    int argc = parse_command(expanded, parsed, sizeof(parsed), argv, &redir_path, &redir_append);
    if (argc == 0) return;

    int out_fd = 1;
    int opened_redir = -1;
    if (redir_path != NULL) {
        char rpath[VFS_PATH_MAX];
        if (!resolve_path(redir_path, rpath)) {
            write_err("redir", "path too long", -1);
            g_last_status = 1;
            return;
        }
        uint32_t flags = O_CREAT | O_WRONLY | (redir_append ? O_APPEND : O_TRUNC);
        int64_t rfd = open(rpath, flags);
        if (rfd < 0) {
            write_err("redir", redir_path, rfd);
            g_last_status = 1;
            return;
        }
        opened_redir = (int)rfd;
        out_fd = opened_redir;
    }

    const char *cmd = argv[0];
    if (strcmp(cmd, "help") == 0) {
        cmd_help(out_fd);
        g_last_status = 0;
    } else if (strcmp(cmd, "ls") == 0) {
        cmd_ls(argc, argv, out_fd);
        g_last_status = 0;
    } else if (strcmp(cmd, "cd") == 0) {
        cmd_cd(argc, argv);
    } else if (strcmp(cmd, "pwd") == 0) {
        out_printf(out_fd, "%s\n", g_cwd);
        g_last_status = 0;
    } else if (strcmp(cmd, "cat") == 0) {
        cmd_cat(argc, argv, out_fd);
        g_last_status = 0;
    } else if (strcmp(cmd, "echo") == 0) {
        for (int i = 1; i < argc; i++) {
            if (i > 1) write_char(out_fd, ' ');
            write_str(out_fd, argv[i]);
        }
        write_char(out_fd, '\n');
        g_last_status = 0;
    } else if (strcmp(cmd, "env") == 0) {
        for (int i = 0; i < MAX_ENV_VARS; i++) {
            if (g_env[i].used) {
                out_printf(out_fd, "%s=%s\n", g_env[i].key, g_env[i].val);
            }
        }
        g_last_status = 0;
    } else if (strcmp(cmd, "export") == 0) {
        if (argc == 1) {
            for (int i = 0; i < MAX_ENV_VARS; i++) {
                if (g_env[i].used) {
                    out_printf(out_fd, "export %s='%s'\n", g_env[i].key, g_env[i].val);
                }
            }
            g_last_status = 0;
        } else {
            g_last_status = 0;
            for (int i = 1; i < argc; i++) {
                char *eq = strchr(argv[i], '=');
                if (eq == NULL) {
                    write_err("export", "usage: export KEY=VAL", -1);
                    g_last_status = 1;
                    continue;
                }
                *eq = '\0';
                if (!env_set(argv[i], eq + 1)) {
                    write_err("export", "invalid name or env full", -1);
                    g_last_status = 1;
                }
            }
        }
    } else if (strcmp(cmd, "unset") == 0) {
        for (int i = 1; i < argc; i++) {
            env_unset(argv[i]);
        }
        g_last_status = 0;
    } else if (strcmp(cmd, "alias") == 0) {
        if (argc == 1) {
            for (int i = 0; i < MAX_ALIASES; i++) {
                if (g_aliases[i].used) {
                    out_printf(out_fd, "alias %s='%s'\n", g_aliases[i].name, g_aliases[i].val);
                }
            }
            g_last_status = 0;
        } else {
            g_last_status = 0;
            for (int i = 1; i < argc; i++) {
                char *eq = strchr(argv[i], '=');
                if (eq == NULL) {
                    const char *v = alias_get(argv[i]);
                    if (v != NULL) {
                        out_printf(out_fd, "alias %s='%s'\n", argv[i], v);
                    } else {
                        write_err("alias", "not found", -BRUNOS_ENOENT);
                        g_last_status = 1;
                    }
                    continue;
                }
                *eq = '\0';
                if (!alias_set(argv[i], eq + 1)) {
                    write_err("alias", "invalid name or table full", -1);
                    g_last_status = 1;
                }
            }
        }
    } else if (strcmp(cmd, "unalias") == 0) {
        g_last_status = 0;
        for (int i = 1; i < argc; i++) {
            if (!alias_remove(argv[i])) {
                write_err("unalias", argv[i], -BRUNOS_ENOENT);
                g_last_status = 1;
            }
        }
    } else if (strcmp(cmd, "history") == 0) {
        for (int i = 0; i < g_hist_count; i++) {
            out_printf(out_fd, "%3d  %s\n", i + 1, g_history[i]);
        }
        g_last_status = 0;
    } else if (strcmp(cmd, "mkdir") == 0) {
        g_last_status = 0;
        if (argc < 2) { write_err("mkdir", "usage: mkdir <dir>...", -1); g_last_status = 1; }
        for (int i = 1; i < argc; i++) {
            char path[VFS_PATH_MAX];
            if (!resolve_path(argv[i], path)) {
                write_err("mkdir", "path too long", -1);
                g_last_status = 1;
                continue;
            }
            int64_t r = mkdir(path);
            if (r < 0) { write_err("mkdir", argv[i], r); g_last_status = 1; }
        }
    } else if (strcmp(cmd, "rm") == 0) {
        g_last_status = 0;
        if (argc < 2) { write_err("rm", "usage: rm <path>...", -1); g_last_status = 1; }
        for (int i = 1; i < argc; i++) {
            char path[VFS_PATH_MAX];
            if (!resolve_path(argv[i], path)) {
                write_err("rm", "path too long", -1);
                g_last_status = 1;
                continue;
            }
            int64_t r = unlink(path);
            if (r < 0) { write_err("rm", argv[i], r); g_last_status = 1; }
        }
    } else if (strcmp(cmd, "cp") == 0) {
        cmd_cp(argc, argv);
        g_last_status = 0;
    } else if (strcmp(cmd, "mv") == 0) {
        cmd_mv(argc, argv);
        g_last_status = 0;
    } else if (strcmp(cmd, "clear") == 0) {
        write_str(out_fd, "\x1b[2J\x1b[H");
        g_last_status = 0;
    } else if (strcmp(cmd, "mem") == 0) {
        cmd_mem(out_fd);
        g_last_status = 0;
    } else if (strcmp(cmd, "fetch") == 0) {
        cmd_fetch(out_fd);
        g_last_status = 0;
    } else if (strcmp(cmd, "date") == 0) {
        struct brunos_time_info ti;
        if (time_get(&ti) < 0) {
            write_err("date", "time_get failed", -1);
            g_last_status = 1;
        } else {
            int32_t mag = (ti.tz_offset_min < 0) ? -ti.tz_offset_min : ti.tz_offset_min;
            out_printf(out_fd, "%04u-%02u-%02u %02u:%02u:%02u (UTC%c%02d:%02d, RTC=%s)\n"
                               "HW RTC: %04u-%02u-%02u %02u:%02u:%02u\n",
                       ti.year, ti.month, ti.day, ti.hour, ti.minute, ti.second,
                       (ti.tz_offset_min < 0) ? '-' : '+',
                       mag / 60, mag % 60,
                       ti.rtc_local ? "LOCAL" : "UTC",
                       ti.hw_year, ti.hw_month, ti.hw_day,
                       ti.hw_hour, ti.hw_minute, ti.hw_second);
            g_last_status = 0;
        }
    } else if (strcmp(cmd, "hwinfo") == 0) {
        struct brunos_hwinfo *hw = (struct brunos_hwinfo *)malloc(sizeof(*hw));
        if (hw == NULL || hwinfo_get(hw) < 0) {
            write_err("hwinfo", "failed to query hardware info", -1);
            g_last_status = 1;
        } else {
            uint64_t tot_mib = (hw->total_pages * hw->page_size) / (1024ULL * 1024ULL);
            uint64_t hi_mib  = (hw->above_4g_pages * hw->page_size) / (1024ULL * 1024ULL);
            out_printf(out_fd, "CPU     : %s (%s, %u logical CPUs)\n",
                       hw->cpu_brand, hw->cpu_vendor, hw->logical_cpus);
            out_printf(out_fd, "RAM     : %lu MiB total (%lu MiB >4G, %lu memmap entries)\n",
                       tot_mib, hi_mib, hw->memmap_entries);
            out_printf(out_fd, "Display : %lux%lux%u pitch=%lu B PAT=%s\n",
                       hw->fb_width, hw->fb_height, hw->fb_bpp, hw->fb_pitch,
                       hw->fb_pat_wc ? "WC" : "off");
            out_printf(out_fd, "Storage : %s (%u ATA drive(s))\n",
                       hw->disk_status, hw->ata_count);
            out_printf(out_fd, "PCI     : %u device(s)\n", hw->pci_count);
            for (uint32_t i = 0; i < hw->pci_count; i++) {
                const struct brunos_pci_entry *p = &hw->pci[i];
                out_printf(out_fd, "  %02X:%02X.%u  %04X:%04X  %02X:%02X  IRQ=%3u  %s\n",
                           p->bus, p->slot, p->func, p->vendor_id, p->device_id,
                           p->class_code, p->subclass, p->irq_line,
                           hwinfo_pci_class_name(p->class_code, p->subclass));
            }
            g_last_status = 0;
        }
        if (hw != NULL) free(hw);
    } else if (strcmp(cmd, "desktop") == 0) {
        int64_t r = sys_desktop();
        if (r == -BRUNOS_EBUSY) {
            write_str(out_fd, "You're already in the desktop. Nice try.\n");
            g_last_status = 0;
        } else if (r < 0) {
            write_err("desktop", "failed", r);
            g_last_status = 1;
        } else {
            exit(0);
        }
    } else if (strcmp(cmd, "exit") == 0) {
        if (g_in_rc) {
            write_err("brunshrc", "ignoring 'exit' inside startup script", -1);
            g_last_status = 0;
        } else {
            int code = (argc > 1) ? atoi(argv[1]) : 0;
            if (opened_redir >= 0) {
                close(opened_redir);
            }
            exit(code);
        }
    } else if (strcmp(cmd, "reboot") == 0) {
        if (g_in_rc) {
            write_err("brunshrc", "ignoring 'reboot' inside startup script", -1);
            g_last_status = 0;
        } else {
            write_str(1, "Rebooting BrunOS...\n");
            (void)reboot();
        }
    } else {
        char exec_path[VFS_PATH_MAX];
        if (!try_resolve_exec(cmd, exec_path)) {
            write_err("brunsh", "command not found", -BRUNOS_ENOENT);
            g_last_status = 127;
        } else {
            int64_t pid = spawn(exec_path, (const char *const *)argv);
            if (pid < 0) {
                write_err(cmd, "spawn failed", pid);
                g_last_status = 126;
            } else {
                int status = 0;
                (void)waitpid((uint64_t)pid, &status);
                g_last_status = status;
                if (status == -130) {
                    write_str(1, "^C\n");
                } else if (status != 0) {
                    out_printf(2, "[exit %d]\n", status);
                }
            }
        }
    }

    if (opened_redir >= 0) {
        close(opened_redir);
    }
}

static void run_brunshrc(void) {
    if (g_in_rc || !disk_is_mounted()) return;
    int64_t fd = open(RC_PATH, O_RDONLY);
    if (fd < 0) return;

    char *buf = (char *)malloc(RC_MAX_BYTES + 1u);
    if (buf == NULL) {
        close((int)fd);
        return;
    }
    size_t got = 0;
    while (got < RC_MAX_BYTES) {
        int64_t n = read((int)fd, buf + got, RC_MAX_BYTES - got);
        if (n <= 0) break;
        got += (size_t)n;
    }
    close((int)fd);
    buf[got] = '\0';

    g_in_rc = true;
    int lines_run = 0;
    char *p = buf;
    while (*p != '\0' && lines_run < RC_MAX_LINES) {
        char *ln = p;
        while (*p != '\0' && *p != '\n' && *p != '\r') p++;
        if (*p != '\0') {
            *p++ = '\0';
            while (*p == '\n' || *p == '\r') p++;
        }
        while (*ln == ' ' || *ln == '\t') ln++;
        if (*ln == '\0' || *ln == '#') continue;
        lines_run++;
        execute_line(ln);
    }
    g_in_rc = false;
    free(buf);
}

int main(void) {
    (void)sys_sigint_ignore(1);
    env_init();
    history_load();
    run_brunshrc();

    write_str(1, "\x1b[96mBrunOS\x1b[0m shell (\x1b[94mbrunsh\x1b[0m). Type 'help' for commands.\n\n");

    char line[LINE_MAX];
    while (read_line(line)) {
        if (line[0] != '\0') {
            history_add(line);
            execute_line(line);
        }
    }
    return 0;
}
