#include <brunos/gui.h>
#include <brunos/input.h>
#include <brunos/theme.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct brunos_theme g_theme;

/* Theme-adaptive flat Calculator palette */
#define BG       (g_theme.win_bg)
#define CARD     (g_theme.panel_bg)
#define HEADER   (g_theme.title_active)
#define ACCENT   (g_theme.accent)
#define BORDER   (g_theme.border_inactive)
#define BTN      (g_theme.btn_bg)
#define BTN_HOV  (theme_blend(g_theme.btn_bg, g_theme.text_primary, 12u))
#define BTN_ACT  (theme_blend(g_theme.btn_bg, g_theme.accent, 28u))
#define OP       (theme_blend(g_theme.btn_bg, g_theme.accent, 22u))
#define OP_HOV   (theme_blend(g_theme.btn_bg, g_theme.accent, 36u))
#define OP_ACT   (theme_blend(g_theme.btn_bg, g_theme.accent, 50u))
#define EQ_HOV   (theme_blend(g_theme.title_active, 0x00FFFFFFu, 15u))
#define EQ_ACT   (theme_blend(g_theme.title_active, 0x00000000u, 18u))
#define WHITE    (g_theme.btn_text)
#define FG       (g_theme.text_primary)
#define MUTED    (g_theme.text_muted)
#define ERR_COL  0x00DC2626u

#define WIN_W 300
#define WIN_H 410

#define DISP_X 13
#define DISP_Y 12
#define DISP_W 274
#define DISP_H 76

#define GRID_X 13
#define GRID_Y 102
#define BTN_W  64
#define BTN_H  44
#define GAP    6

enum btn_kind {
    KIND_NUM = 0,
    KIND_OP,
    KIND_EQ
};

enum btn_action {
    ACT_DIGIT = 0,
    ACT_DOT,
    ACT_ADD,
    ACT_SUB,
    ACT_MUL,
    ACT_DIV,
    ACT_EQ,
    ACT_CLR,
    ACT_CE,
    ACT_BKSP,
    ACT_SQRT,
    ACT_PCT,
    ACT_NEG
};

struct calc_btn {
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
    const char *label;
    enum btn_kind kind;
    enum btn_action action;
    char ch;
};

#define COL_X(c) (GRID_X + (c) * (BTN_W + GAP))
#define ROW_Y(r) (GRID_Y + (r) * (BTN_H + GAP))

static const struct calc_btn g_buttons[] = {
    /* Row 0: C, CE, Bksp, sqrt */
    { COL_X(0), ROW_Y(0), BTN_W, BTN_H, "C",    KIND_OP,  ACT_CLR,  0 },
    { COL_X(1), ROW_Y(0), BTN_W, BTN_H, "CE",   KIND_OP,  ACT_CE,   0 },
    { COL_X(2), ROW_Y(0), BTN_W, BTN_H, "Bksp", KIND_OP,  ACT_BKSP, 0 },
    { COL_X(3), ROW_Y(0), BTN_W, BTN_H, "sqrt", KIND_OP,  ACT_SQRT, 0 },

    /* Row 1: %, +/-, /, * */
    { COL_X(0), ROW_Y(1), BTN_W, BTN_H, "%",    KIND_OP,  ACT_PCT,  0 },
    { COL_X(1), ROW_Y(1), BTN_W, BTN_H, "+/-",  KIND_OP,  ACT_NEG,  0 },
    { COL_X(2), ROW_Y(1), BTN_W, BTN_H, "/",    KIND_OP,  ACT_DIV,  '/' },
    { COL_X(3), ROW_Y(1), BTN_W, BTN_H, "*",    KIND_OP,  ACT_MUL,  '*' },

    /* Row 2: 7, 8, 9, - */
    { COL_X(0), ROW_Y(2), BTN_W, BTN_H, "7",    KIND_NUM, ACT_DIGIT, '7' },
    { COL_X(1), ROW_Y(2), BTN_W, BTN_H, "8",    KIND_NUM, ACT_DIGIT, '8' },
    { COL_X(2), ROW_Y(2), BTN_W, BTN_H, "9",    KIND_NUM, ACT_DIGIT, '9' },
    { COL_X(3), ROW_Y(2), BTN_W, BTN_H, "-",    KIND_OP,  ACT_SUB,   '-' },

    /* Row 3: 4, 5, 6, + */
    { COL_X(0), ROW_Y(3), BTN_W, BTN_H, "4",    KIND_NUM, ACT_DIGIT, '4' },
    { COL_X(1), ROW_Y(3), BTN_W, BTN_H, "5",    KIND_NUM, ACT_DIGIT, '5' },
    { COL_X(2), ROW_Y(3), BTN_W, BTN_H, "6",    KIND_NUM, ACT_DIGIT, '6' },
    { COL_X(3), ROW_Y(3), BTN_W, BTN_H, "+",    KIND_OP,  ACT_ADD,   '+' },

    /* Row 4: 1, 2, 3, = (tall spanning rows 4-5) */
    { COL_X(0), ROW_Y(4), BTN_W, BTN_H, "1",    KIND_NUM, ACT_DIGIT, '1' },
    { COL_X(1), ROW_Y(4), BTN_W, BTN_H, "2",    KIND_NUM, ACT_DIGIT, '2' },
    { COL_X(2), ROW_Y(4), BTN_W, BTN_H, "3",    KIND_NUM, ACT_DIGIT, '3' },
    { COL_X(3), ROW_Y(4), BTN_W, BTN_H * 2 + GAP, "=", KIND_EQ, ACT_EQ, '=' },

    /* Row 5: 0 (double-wide), . */
    { COL_X(0), ROW_Y(5), BTN_W * 2 + GAP, BTN_H, "0", KIND_NUM, ACT_DIGIT, '0' },
    { COL_X(2), ROW_Y(5), BTN_W, BTN_H, ".",    KIND_NUM, ACT_DOT,   '.' },
};

#define NUM_BUTTONS ((int)(sizeof(g_buttons) / sizeof(g_buttons[0])))

struct calc_state {
    char   entry[32];
    char   expr[64];
    double acc;
    double last_rhs;
    char   pending_op;
    char   last_op;
    bool   has_last;
    bool   new_entry;
    bool   has_error;
};

static struct calc_state g_calc;
static int g_hover_idx = -1;
static int g_press_idx = -1;

static int is_bad_nan(double x) {
    return x != x;
}

static int is_bad_overflow(double x) {
    return fabs(x) > 1e300;
}

static double calc_sqrt(double x) {
    if (x <= 0.0) return 0.0;
    double scale = 1.0;
    double m = x;
    int guard = 0;
    while (m >= 4.0 && guard < 600) {
        m *= 0.25;
        scale *= 2.0;
        guard++;
    }
    while (m < 0.25 && guard < 1200) {
        m *= 4.0;
        scale *= 0.5;
        guard++;
    }
    return sqrt(m) * scale;
}

static void format_number(double v, char *buf, size_t size) {
    if (size == 0) return;
    if (v == 0.0) {
        snprintf(buf, size, "0");
        return;
    }

    int neg = (v < 0.0);
    double a = fabs(v);

    /* Scientific notation for very large or very small magnitudes */
    if (a >= 1e12 || a < 1e-6) {
        int exp = 0;
        double m = a;
        int guard = 0;
        while (m >= 10.0 && guard < 350) {
            m *= 0.1;
            exp++;
            guard++;
        }
        while (m < 1.0 && guard < 700) {
            m *= 10.0;
            exp--;
            guard++;
        }

        const uint64_t scale = 1000000ULL; /* 6 fractional digits */
        uint64_t scaled = (uint64_t)(m * (double)scale + 0.5);
        if (scaled >= 10ULL * scale) {
            scaled /= 10ULL;
            exp++;
        }
        uint64_t ip = scaled / scale;
        uint64_t fp = scaled % scale;

        char frac[16];
        int flen = 0;
        if (fp > 0) {
            snprintf(frac, sizeof(frac), "%06lu", (unsigned long)fp);
            flen = (int)strlen(frac);
            while (flen > 0 && frac[flen - 1] == '0') {
                frac[--flen] = '\0';
            }
        }
        char esign = (exp >= 0) ? '+' : '-';
        int aexp = (exp >= 0) ? exp : -exp;
        if (flen > 0) {
            snprintf(buf, size, "%s%lu.%se%c%02d",
                     neg ? "-" : "", (unsigned long)ip, frac, esign, aexp);
        } else {
            snprintf(buf, size, "%s%lue%c%02d",
                     neg ? "-" : "", (unsigned long)ip, esign, aexp);
        }
        return;
    }

    /* Fixed-point notation: 1e-6 <= a < 1e12 */
    uint64_t rough_ip = (uint64_t)a;
    int int_digits = 1;
    while (rough_ip >= 10ULL) {
        rough_ip /= 10ULL;
        int_digits++;
    }
    int max_frac = 12 - int_digits;
    if (max_frac < 0) max_frac = 0;
    if (max_frac > 9) max_frac = 9;

    uint64_t scale = 1ULL;
    for (int i = 0; i < max_frac; i++) {
        scale *= 10ULL;
    }

    uint64_t scaled = (uint64_t)(a * (double)scale + 0.5);
    if (scaled == 0ULL) {
        snprintf(buf, size, "0");
        return;
    }

    uint64_t ip = scaled / scale;
    uint64_t fp = scaled % scale;

    if (fp == 0ULL || max_frac == 0) {
        snprintf(buf, size, "%s%lu", neg ? "-" : "", (unsigned long)ip);
        return;
    }

    char frac[16];
    snprintf(frac, sizeof(frac), "%0*lu", max_frac, (unsigned long)fp);
    int flen = (int)strlen(frac);
    while (flen > 0 && frac[flen - 1] == '0') {
        frac[--flen] = '\0';
    }
    if (flen == 0) {
        snprintf(buf, size, "%s%lu", neg ? "-" : "", (unsigned long)ip);
    } else {
        snprintf(buf, size, "%s%lu.%s", neg ? "-" : "", (unsigned long)ip, frac);
    }
}

static void set_error(const char *msg) {
    snprintf(g_calc.entry, sizeof(g_calc.entry), "%s", msg);
    g_calc.expr[0] = '\0';
    g_calc.acc = 0.0;
    g_calc.last_rhs = 0.0;
    g_calc.pending_op = 0;
    g_calc.last_op = 0;
    g_calc.has_last = false;
    g_calc.new_entry = true;
    g_calc.has_error = true;
}

static bool validate_value(double *v) {
    if (is_bad_nan(*v)) {
        set_error("Invalid input");
        return false;
    }
    if (is_bad_overflow(*v)) {
        set_error("Overflow");
        return false;
    }
    if (*v == 0.0) {
        *v = 0.0;
    }
    return true;
}

static double current_value(void) {
    if (g_calc.has_error) return 0.0;
    return strtod(g_calc.entry, NULL);
}

static bool apply_op(double a, double b, char op, double *out) {
    double r = 0.0;
    switch (op) {
    case '+': r = a + b; break;
    case '-': r = a - b; break;
    case '*': r = a * b; break;
    case '/':
        if (b == 0.0) {
            set_error("Cannot div by 0");
            return false;
        }
        r = a / b;
        break;
    default:
        r = b;
        break;
    }
    if (!validate_value(&r)) {
        return false;
    }
    *out = r;
    return true;
}

static void calc_clear_all(void) {
    strcpy(g_calc.entry, "0");
    g_calc.expr[0] = '\0';
    g_calc.acc = 0.0;
    g_calc.last_rhs = 0.0;
    g_calc.pending_op = 0;
    g_calc.last_op = 0;
    g_calc.has_last = false;
    g_calc.new_entry = true;
    g_calc.has_error = false;
}

static void calc_clear_entry(void) {
    if (g_calc.has_error) {
        calc_clear_all();
        return;
    }
    strcpy(g_calc.entry, "0");
    g_calc.new_entry = true;
}

static void calc_digit(char d) {
    if (g_calc.has_error) {
        calc_clear_all();
    }
    if (g_calc.new_entry) {
        if (g_calc.pending_op == 0) {
            g_calc.expr[0] = '\0';
            g_calc.has_last = false;
        }
        g_calc.entry[0] = d;
        g_calc.entry[1] = '\0';
        g_calc.new_entry = false;
        return;
    }
    if (strcmp(g_calc.entry, "0") == 0) {
        g_calc.entry[0] = d;
        g_calc.entry[1] = '\0';
        return;
    }
    if (strcmp(g_calc.entry, "-0") == 0) {
        g_calc.entry[0] = '-';
        g_calc.entry[1] = d;
        g_calc.entry[2] = '\0';
        return;
    }
    int digits = 0;
    size_t len = strlen(g_calc.entry);
    for (size_t i = 0; i < len; i++) {
        if (g_calc.entry[i] >= '0' && g_calc.entry[i] <= '9') {
            digits++;
        }
    }
    if (digits < 14 && len < 15) {
        g_calc.entry[len] = d;
        g_calc.entry[len + 1] = '\0';
    }
}

static void calc_dot(void) {
    if (g_calc.has_error) {
        calc_clear_all();
    }
    if (g_calc.new_entry) {
        if (g_calc.pending_op == 0) {
            g_calc.expr[0] = '\0';
            g_calc.has_last = false;
        }
        strcpy(g_calc.entry, "0.");
        g_calc.new_entry = false;
        return;
    }
    if (strchr(g_calc.entry, '.') == NULL) {
        size_t len = strlen(g_calc.entry);
        if (len < 14) {
            g_calc.entry[len] = '.';
            g_calc.entry[len + 1] = '\0';
        }
    }
}

static void calc_backspace(void) {
    if (g_calc.has_error) {
        calc_clear_all();
        return;
    }
    if (g_calc.new_entry) {
        return;
    }
    size_t len = strlen(g_calc.entry);
    if (len <= 1) {
        strcpy(g_calc.entry, "0");
        return;
    }
    g_calc.entry[len - 1] = '\0';
    if (g_calc.entry[0] == '\0' || strcmp(g_calc.entry, "-") == 0) {
        strcpy(g_calc.entry, "0");
    }
}

static void calc_negate(void) {
    if (g_calc.has_error) return;
    if (strcmp(g_calc.entry, "0") == 0) return;

    if (g_calc.entry[0] == '-') {
        size_t len = strlen(g_calc.entry);
        memmove(g_calc.entry, g_calc.entry + 1, len);
    } else {
        size_t len = strlen(g_calc.entry);
        if (len + 1 < sizeof(g_calc.entry)) {
            memmove(g_calc.entry + 1, g_calc.entry, len + 1);
            g_calc.entry[0] = '-';
        }
    }
    if (g_calc.new_entry && g_calc.pending_op == 0) {
        g_calc.acc = current_value();
    }
}

static void calc_percent(void) {
    if (g_calc.has_error) return;
    double v = current_value();
    if (g_calc.pending_op == '+' || g_calc.pending_op == '-') {
        v = g_calc.acc * (v / 100.0);
    } else {
        v = v / 100.0;
    }
    if (!validate_value(&v)) return;
    format_number(v, g_calc.entry, sizeof(g_calc.entry));
    g_calc.new_entry = true;
}

static void calc_do_sqrt(void) {
    if (g_calc.has_error) return;
    double v = current_value();
    if (v < 0.0) {
        set_error("Invalid input");
        return;
    }
    char vbuf[32];
    format_number(v, vbuf, sizeof(vbuf));
    double r = calc_sqrt(v);
    if (!validate_value(&r)) return;

    if (g_calc.pending_op != 0) {
        char abuf[32];
        format_number(g_calc.acc, abuf, sizeof(abuf));
        snprintf(g_calc.expr, sizeof(g_calc.expr), "%s %c sqrt(%s)",
                 abuf, g_calc.pending_op, vbuf);
    } else {
        snprintf(g_calc.expr, sizeof(g_calc.expr), "sqrt(%s)", vbuf);
        g_calc.acc = r;
        g_calc.has_last = false;
    }
    format_number(r, g_calc.entry, sizeof(g_calc.entry));
    g_calc.new_entry = true;
}

static void calc_operator(char op) {
    if (g_calc.has_error) return;
    double v = current_value();
    if (g_calc.pending_op != 0 && !g_calc.new_entry) {
        double res = 0.0;
        if (!apply_op(g_calc.acc, v, g_calc.pending_op, &res)) {
            return;
        }
        g_calc.acc = res;
        format_number(res, g_calc.entry, sizeof(g_calc.entry));
    } else {
        g_calc.acc = v;
    }
    g_calc.pending_op = op;
    g_calc.new_entry = true;
    g_calc.has_last = false;

    char abuf[32];
    format_number(g_calc.acc, abuf, sizeof(abuf));
    snprintf(g_calc.expr, sizeof(g_calc.expr), "%s %c", abuf, op);
}

static void calc_equals(void) {
    if (g_calc.has_error) {
        calc_clear_all();
        return;
    }
    if (g_calc.pending_op != 0) {
        double lhs = g_calc.acc;
        double rhs = current_value();
        char op = g_calc.pending_op;
        double res = 0.0;
        if (!apply_op(lhs, rhs, op, &res)) {
            return;
        }
        char lbuf[32], rbuf[32];
        format_number(lhs, lbuf, sizeof(lbuf));
        format_number(rhs, rbuf, sizeof(rbuf));
        snprintf(g_calc.expr, sizeof(g_calc.expr), "%s %c %s =", lbuf, op, rbuf);
        g_calc.last_op = op;
        g_calc.last_rhs = rhs;
        g_calc.has_last = true;
        g_calc.acc = res;
        g_calc.pending_op = 0;
        format_number(res, g_calc.entry, sizeof(g_calc.entry));
        g_calc.new_entry = true;
    } else if (g_calc.has_last && g_calc.last_op != 0) {
        double lhs = current_value();
        double rhs = g_calc.last_rhs;
        char op = g_calc.last_op;
        double res = 0.0;
        if (!apply_op(lhs, rhs, op, &res)) {
            return;
        }
        char lbuf[32], rbuf[32];
        format_number(lhs, lbuf, sizeof(lbuf));
        format_number(rhs, rbuf, sizeof(rbuf));
        snprintf(g_calc.expr, sizeof(g_calc.expr), "%s %c %s =", lbuf, op, rbuf);
        g_calc.acc = res;
        format_number(res, g_calc.entry, sizeof(g_calc.entry));
        g_calc.new_entry = true;
    }
}

static void dispatch_button(const struct calc_btn *b) {
    switch (b->action) {
    case ACT_DIGIT: calc_digit(b->ch); break;
    case ACT_DOT:   calc_dot(); break;
    case ACT_ADD:   calc_operator('+'); break;
    case ACT_SUB:   calc_operator('-'); break;
    case ACT_MUL:   calc_operator('*'); break;
    case ACT_DIV:   calc_operator('/'); break;
    case ACT_EQ:    calc_equals(); break;
    case ACT_CLR:   calc_clear_all(); break;
    case ACT_CE:    calc_clear_entry(); break;
    case ACT_BKSP:  calc_backspace(); break;
    case ACT_SQRT:  calc_do_sqrt(); break;
    case ACT_PCT:   calc_percent(); break;
    case ACT_NEG:   calc_negate(); break;
    }
}

/* Draw 2x scaled bitmap text using font8x16_glyph() for crisp bold digits */
static void draw_text_2x(const struct win_info *win, int32_t x, int32_t y,
                         const char *s, uint32_t fg, uint32_t bg) {
    if (win == NULL || win->buffer == 0 || s == NULL) return;
    uint32_t *fb = (uint32_t *)(uintptr_t)win->buffer;
    uint32_t stride = win->width;
    int32_t cx = x;

    while (*s != '\0') {
        const uint8_t *glyph = font8x16_glyph(*s++);
        for (int32_t row = 0; row < FONT_HEIGHT; row++) {
            uint8_t bits = glyph[row];
            for (int32_t sy = 0; sy < 2; sy++) {
                int32_t py = y + row * 2 + sy;
                if (py < 0 || py >= (int32_t)win->height) continue;
                uint32_t *line = fb + (int64_t)py * stride;
                for (int32_t col = 0; col < FONT_WIDTH; col++) {
                    uint32_t color = (bits & (0x80u >> col)) ? fg : bg;
                    int32_t px = cx + col * 2;
                    if (px >= 0 && px < (int32_t)win->width) line[px] = color;
                    if (px + 1 >= 0 && px + 1 < (int32_t)win->width) line[px + 1] = color;
                }
            }
        }
        cx += FONT_WIDTH * 2;
    }
}

static void draw_calc(const struct win_info *win) {
    gfx_fill_rect(win, 0, 0, (int32_t)win->width, (int32_t)win->height, BG);
    gfx_fill_rect(win, 0, 0, (int32_t)win->width, 2, HEADER);

    /* Display card */
    gfx_fill_rect(win, DISP_X, DISP_Y, DISP_W, DISP_H, CARD);
    gfx_draw_border(win, DISP_X, DISP_Y, DISP_W, DISP_H, BORDER);

    /* Expression line (muted, right-aligned) */
    if (g_calc.expr[0] != '\0') {
        int32_t max_chars = (DISP_W - 20) / FONT_WIDTH;
        const char *expr = g_calc.expr;
        int32_t elen = (int32_t)strlen(expr);
        if (elen > max_chars) {
            expr += (elen - max_chars);
            elen = max_chars;
        }
        int32_t ex = DISP_X + DISP_W - 10 - elen * FONT_WIDTH;
        gfx_draw_text(win, ex, DISP_Y + 9, expr, MUTED, CARD);
    }

    /* Main display value (2x bold font when it fits, else 1x) */
    const char *text = g_calc.entry;
    int32_t tlen = (int32_t)strlen(text);
    uint32_t fg = g_calc.has_error ? ERR_COL : WHITE;
    int32_t max_2x = (DISP_W - 20) / (FONT_WIDTH * 2);

    if (!g_calc.has_error && tlen <= max_2x) {
        int32_t tx = DISP_X + DISP_W - 10 - tlen * (FONT_WIDTH * 2);
        draw_text_2x(win, tx, DISP_Y + 34, text, fg, CARD);
    } else {
        int32_t max_1x = (DISP_W - 20) / FONT_WIDTH;
        if (tlen > max_1x) {
            text += (tlen - max_1x);
            tlen = max_1x;
        }
        int32_t tx = DISP_X + DISP_W - 10 - tlen * FONT_WIDTH;
        gfx_draw_text(win, tx, DISP_Y + 42, text, fg, CARD);
    }

    /* Button grid */
    for (int i = 0; i < NUM_BUTTONS; i++) {
        const struct calc_btn *b = &g_buttons[i];
        uint32_t fill;
        uint32_t bdr = BORDER;
        uint32_t text_col = WHITE;

        if (b->kind == KIND_EQ) {
            if (i == g_press_idx) fill = EQ_ACT;
            else if (i == g_hover_idx) fill = EQ_HOV;
            else fill = HEADER;
            bdr = ACCENT;
        } else if (b->kind == KIND_OP) {
            if (i == g_press_idx) fill = OP_ACT;
            else if (i == g_hover_idx) fill = OP_HOV;
            else fill = OP;
            text_col = (b->action == ACT_CLR || b->action == ACT_CE) ? ACCENT : FG;
            if (b->ch != 0 && g_calc.pending_op == b->ch && g_calc.new_entry) {
                bdr = ACCENT;
                text_col = WHITE;
            }
        } else {
            if (i == g_press_idx) fill = BTN_ACT;
            else if (i == g_hover_idx) fill = BTN_HOV;
            else fill = BTN;
        }

        gfx_fill_rect(win, b->x, b->y, b->w, b->h, fill);
        gfx_draw_border(win, b->x, b->y, b->w, b->h, bdr);

        int32_t llen = (int32_t)strlen(b->label);
        int32_t lx = b->x + (b->w - llen * FONT_WIDTH) / 2;
        int32_t ly = b->y + (b->h - FONT_HEIGHT) / 2;
        gfx_draw_text(win, lx, ly, b->label, text_col, fill);
    }

    /* Outer window border */
    gfx_draw_border(win, 0, 0, (int32_t)win->width, (int32_t)win->height, BORDER);
}

static int hit_test_button(int32_t mx, int32_t my) {
    for (int i = 0; i < NUM_BUTTONS; i++) {
        const struct calc_btn *b = &g_buttons[i];
        if (mx >= b->x && mx < b->x + b->w && my >= b->y && my < b->y + b->h) {
            return i;
        }
    }
    return -1;
}

static bool handle_key(const struct win_event *ev) {
    /* Let Alt/Ctrl shortcuts pass untouched */
    if (ev->modifiers & (KEY_MOD_CTRL | KEY_MOD_ALT)) {
        return false;
    }

    /* Check translated ASCII character first (handles shifted keys cleanly) */
    char ch = (char)ev->ch;
    if (ch >= '0' && ch <= '9') {
        calc_digit(ch);
        return true;
    }
    switch (ch) {
    case '.':
    case ',':
        calc_dot();
        return true;
    case '+':
        calc_operator('+');
        return true;
    case '-':
        calc_operator('-');
        return true;
    case '*':
    case 'x':
    case 'X':
        calc_operator('*');
        return true;
    case '/':
        calc_operator('/');
        return true;
    case '=':
        calc_equals();
        return true;
    case '\b':
        calc_backspace();
        return true;
    case 'c':
    case 'C':
        calc_clear_all();
        return true;
    case '%':
        calc_percent();
        return true;
    case 'r':
    case 'R':
        calc_do_sqrt();
        return true;
    case 'n':
    case 'N':
        calc_negate();
        return true;
    default:
        break;
    }

    /* Fallback to raw keycode for numpad and control keys */
    switch (ev->keycode) {
    case KEY_0:
    case KEY_KP_0: calc_digit('0'); return true;
    case KEY_1:
    case KEY_KP_1: calc_digit('1'); return true;
    case KEY_2:
    case KEY_KP_2: calc_digit('2'); return true;
    case KEY_3:
    case KEY_KP_3: calc_digit('3'); return true;
    case KEY_4:
    case KEY_KP_4: calc_digit('4'); return true;
    case KEY_5:
    case KEY_KP_5: calc_digit('5'); return true;
    case KEY_6:
    case KEY_KP_6: calc_digit('6'); return true;
    case KEY_7:
    case KEY_KP_7: calc_digit('7'); return true;
    case KEY_8:
    case KEY_KP_8: calc_digit('8'); return true;
    case KEY_9:
    case KEY_KP_9: calc_digit('9'); return true;

    case KEY_DOT:
    case KEY_KP_DOT:
    case KEY_ABNT_KP_DOT:
        calc_dot();
        return true;

    case KEY_KP_PLUS:  calc_operator('+'); return true;
    case KEY_KP_MINUS: calc_operator('-'); return true;
    case KEY_KP_STAR:  calc_operator('*'); return true;
    case KEY_KP_SLASH:
    case KEY_ABNT_SLASH:
        calc_operator('/');
        return true;

    case KEY_ENTER:
    case KEY_KP_ENTER:
        calc_equals();
        return true;

    case KEY_BACKSPACE:
        calc_backspace();
        return true;

    case KEY_ESC:
    case KEY_C:
        calc_clear_all();
        return true;

    case KEY_DELETE:
        calc_clear_entry();
        return true;

    case KEY_R:
        calc_do_sqrt();
        return true;

    case KEY_N:
        calc_negate();
        return true;

    default:
        return false;
    }
}

int main(void) {
    (void)theme_get(&g_theme);
    struct win_info win;
    if (win_create(360, 140, WIN_W, WIN_H, "Calculator", &win) < 0) {
        return 1;
    }

    calc_clear_all();
    draw_calc(&win);
    (void)win_present(win.id, NULL);

    for (;;) {
        struct win_event ev;
        int64_t r = win_wait_event(win.id, &ev, 80);
        if (r < 0) break;
        struct brunos_theme nt;
        if (theme_get(&nt) == 0 && nt.generation != g_theme.generation) {
            g_theme = nt;
            draw_calc(&win);
            (void)win_present(win.id, NULL);
        }
        if (r == 0) continue;

        bool dirty = false;
        if (ev.type == WIN_EV_CLOSE) {
            break;
        } else if (ev.type == WIN_EV_KEY_DOWN) {
            dirty = handle_key(&ev);
        } else if (ev.type == WIN_EV_MOUSE_MOVE) {
            int hit = hit_test_button(ev.mouse_x, ev.mouse_y);
            if (hit != g_hover_idx) {
                g_hover_idx = hit;
                dirty = true;
            }
        } else if (ev.type == WIN_EV_MOUSE_DOWN && (ev.changed & MOUSE_BTN_LEFT)) {
            int hit = hit_test_button(ev.mouse_x, ev.mouse_y);
            g_hover_idx = hit;
            g_press_idx = hit;
            if (hit >= 0) {
                dispatch_button(&g_buttons[hit]);
            }
            dirty = true;
        } else if (ev.type == WIN_EV_MOUSE_UP && (ev.changed & MOUSE_BTN_LEFT)) {
            if (g_press_idx >= 0) {
                g_press_idx = -1;
                dirty = true;
            }
        } else if (ev.type == WIN_EV_FOCUS_OUT) {
            if (g_press_idx >= 0 || g_hover_idx >= 0) {
                g_press_idx = -1;
                g_hover_idx = -1;
                dirty = true;
            }
        }

        if (dirty) {
            draw_calc(&win);
            (void)win_present(win.id, NULL);
        }
    }

    (void)win_destroy(win.id);
    return 0;
}
