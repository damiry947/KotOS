#include "../../kernel/font866.h"

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long u64;

static inline void outb(u16 p, u8 v) { __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(p)); }
static inline u8 inb(u16 p) { u8 r; __asm__ volatile("inb %1, %0" : "=a"(r) : "Nd"(p)); return r; }
static inline void outw(u16 p, u16 v) { __asm__ volatile("outw %0, %1" : : "a"(v), "Nd"(p)); }
static inline u16 inw(u16 p) { u16 r; __asm__ volatile("inw %1, %0" : "=a"(r) : "Nd"(p)); return r; }
static inline void outl(u16 p, u32 v) { __asm__ volatile("outl %0, %1" : : "a"(v), "Nd"(p)); }
static inline u32 inl(u16 p) { u32 r; __asm__ volatile("inl %1, %0" : "=a"(r) : "Nd"(p)); return r; }

static u32 *fb;
static u32 fw, fh, pitch, cx, cy;
static u32 fg = 0xE6EDF3, bg = 0x0B0F14;

#define CON_COLS 78
#define CON_ROWS 26
#define PANEL_H 40

static u8 conbuf[CON_ROWS][CON_COLS];
static u32 con_ox = 52, con_oy = 106;

#define KEY_UP 0x1001
#define KEY_DOWN 0x1002

#define APP_TERM 0
#define APP_FILES 1
#define APP_BROWSER 2
#define APP_ABOUT 3
#define APP_COUNT 4

#define UI_BG1 0x0A1020
#define UI_BG2 0x151F38
#define UI_PANEL 0x0E1626
#define UI_LINE 0x24304A
#define UI_ACCENT 0x38BDF8
#define UI_ACCENT2 0x8B5CF6
#define UI_OK 0x34D399
#define UI_TEXT 0xE8EEF7
#define UI_MUTED 0x93A4BE
#define UI_WIN 0x101A2C
#define UI_TITLE 0x1B2740

typedef struct { int x, y, w, h, vis; const char *title; int kind; int min; int max; } win_t;

static win_t wins[APP_COUNT] = {
    { 80, 96, 660, 430, 1, "Терминал", APP_TERM },
    { 770, 88, 240, 330, 0, "Файлы", APP_FILES },
    { 220, 150, 690, 460, 0, "Браузер", APP_BROWSER },
    { 762, 470, 248, 210, 0, "О системе", APP_ABOUT }
};
static int order[APP_COUNT] = { APP_FILES, APP_BROWSER, APP_ABOUT, APP_TERM };
static int drag_win = -1, drag_dx, drag_dy, mouse_prev, drag_tick;
static int start_open;
static char bpath[64] = "start";
static char bpage[2048];
static int bscroll;
static int fsel;

static void draw_scene(void);
static void app_files(win_t *w);
static int files_enter(void);

static void serial_init(void)
{
    outb(0x3F8 + 1, 0x00); outb(0x3F8 + 3, 0x80);
    outb(0x3F8 + 0, 0x03); outb(0x3F8 + 1, 0x00);
    outb(0x3F8 + 3, 0x03); outb(0x3F8 + 2, 0xC7);
    outb(0x3F8 + 4, 0x0B);
}

static void sport(char c)
{
    while (!(inb(0x3F8 + 5) & 0x20)) ;
    outb(0x3F8, (u8)c);
}

static void pci_check(void)
{
    u8 dev;
    for (dev = 0; dev < 32; dev++) {
        u32 id;
        outl(0xCF8, 0x80000000u | ((u32)dev << 11));
        id = inl(0xCFC);
        if ((id & 0xFFFF) == 0x1234 && (id >> 16) == 0x1111) {
            outl(0xCF8, 0x80000000u | ((u32)dev << 11) | 0x04);
            outl(0xCFC, inl(0xCFC) | 0x2 | 0x4);
            outl(0xCF8, 0x80000000u | ((u32)dev << 11) | 0x10);
            fb = (u32 *)(inl(0xCFC) & 0xFFFFFFF0u);
            return;
        }
    }
}

static void vbe_w(u16 idx, u16 val) { outw(0x1CE, idx); outw(0x1CF, val); }

static int fb_init(void)
{
    u16 id;
    fb = 0;
    outw(0x1CE, 0);
    id = inw(0x1CF);
    if ((id & 0xFFF0) != 0xB0C0)
        return 0;
    pci_check();
    if (!fb)
        fb = (u32 *)0xFD000000u;
    vbe_w(4, 0);
    vbe_w(1, 1024);
    vbe_w(2, 768);
    vbe_w(3, 32);
    vbe_w(4, 0x41);
    fw = 1024; fh = 768; pitch = 4096;
    return 1;
}

static u8 cp866(u32 cp);

static u8 cp866(u32 cp);

static u32 px_get(u32 x, u32 y)
{
    if (x < fw && y < fh)
        return fb[(y * pitch + x * 4) / 4];
    return 0;
}

static void px(u32 x, u32 y, u32 c)
{
    if (x < fw && y < fh)
        fb[(y * pitch + x * 4) / 4] = c;
}

static void fill32(u32 x, u32 y, u32 w, u32 h, u32 c)
{
    u32 r, i, x1 = x + w, y1 = y + h;
    if (x1 > fw) x1 = fw;
    if (y1 > fh) y1 = fh;
    for (r = y; r < y1; r++) {
        u32 *p = (u32 *)((u8 *)fb + r * pitch) + x;
        for (i = x; i < x1; i++)
            *p++ = c;
    }
}

static void rect(u32 x, u32 y, u32 w, u32 h, u32 c)
{
    if (x < fw && y < fh)
        fill32(x, y, w, h, c);
}

static void glyph_c(u32 x, u32 y, u8 code, u32 f, u32 b)
{
    u32 r, i;
    if (x + 8 <= fw && y + 16 <= fh) {
        for (r = 0; r < 16; r++) {
            u8 bits = font866[(u32)code * 16 + r];
            u32 *p = (u32 *)((u8 *)fb + (y + r) * pitch) + x;
            for (i = 0; i < 8; i++)
                p[i] = (bits & (0x80 >> i)) ? f : b;
        }
        return;
    }
    for (r = 0; r < 16; r++) {
        u8 bits = font866[(u32)code * 16 + r];
        for (i = 0; i < 8; i++)
            px(x + i, y + r, (bits & (0x80 >> i)) ? f : b);
    }
}

static void glyph(u32 x, u32 y, u8 code)
{
    glyph_c(x, y, code, fg, bg);
}

static void draw_text(u32 x, u32 y, const char *s, u32 f, u32 b)
{
    u32 i = 0;
    while (*s) {
        glyph_c(x + i * 8, y, (u8)*s++, f, b);
        i++;
    }
}

static u8 cmos_read(u8 r)
{
    outb(0x70, r);
    return inb(0x71);
}

static u8 bcd2(u8 v)
{
    return (u8)((v >> 4) * 10 + (v & 15));
}

static u32 read_secs(void)
{
    u8 h = cmos_read(0x04), m = cmos_read(0x02), sec = cmos_read(0x00);
    u8 b = cmos_read(0x0B);
    if (!(b & 0x04)) { h = bcd2(h); m = bcd2(m); sec = bcd2(sec); }
    return (u32)h * 3600 + m * 60 + sec;
}

static void draw_utf8(u32 x, u32 y, const char *s, u32 f, u32 b)
{
    u32 i = 0;
    while (*s) {
        u8 c = (u8)*s++;
        if (c < 0x80)
            glyph_c(x + i * 8, y, c, f, b);
        else if ((c == 0xD0 || c == 0xD1) && *s) {
            u8 c2 = (u8)*s++;
            glyph_c(x + i * 8, y, cp866(((c & 0x1F) << 6) | (c2 & 0x3F)), f, b);
        }
        i++;
    }
}

static u32 mix(u32 a, u32 b, u32 t)
{
    u32 ar = (a >> 16) & 255, ag = (a >> 8) & 255, ab = a & 255;
    u32 br = (b >> 16) & 255, bgc = (b >> 8) & 255, bb = b & 255;
    u32 r = (ar * (255 - t) + br * t) / 255;
    u32 g = (ag * (255 - t) + bgc * t) / 255;
    u32 bl = (ab * (255 - t) + bb * t) / 255;
    return (r << 16) | (g << 8) | bl;
}

static void round_rect(u32 x, u32 y, u32 w, u32 h, u32 c, u32 r)
{
    u32 i;
    if (w < 2 * r || h < 2 * r) {
        rect(x, y, w, h, c);
        return;
    }
    rect(x + r, y, w - 2 * r, h, c);
    rect(x, y + r, r, h - 2 * r, c);
    rect(x + w - r, y + r, r, h - 2 * r, c);
    for (i = 0; i < r; i++) {
        u32 d = r - i;
        rect(x + d, y + i, w - 2 * d, 1, c);
        rect(x + d, y + h - 1 - i, w - 2 * d, 1, c);
    }
}

#define TASKBAR_H 44

static void draw_clock(void)
{
    u8 h = cmos_read(0x04), m = cmos_read(0x02), sec = cmos_read(0x00);
    u8 b = cmos_read(0x0B);
    char t[9];
    if (!(b & 0x04)) { h = bcd2(h); m = bcd2(m); sec = bcd2(sec); }
    t[0] = (char)('0' + h / 10); t[1] = (char)('0' + h % 10); t[2] = ':';
    t[3] = (char)('0' + m / 10); t[4] = (char)('0' + m % 10); t[5] = ':';
    t[6] = (char)('0' + sec / 10); t[7] = (char)('0' + sec % 10); t[8] = 0;
    draw_text(fw - 92, fh - 30, t, UI_TEXT, 0x0E1626);
}

static void win_rect(int i, int *x, int *y, int *w, int *h)
{
    win_t *k = &wins[i];
    if (k->max) { *x = 0; *y = 0; *w = (int)fw; *h = (int)fh - TASKBAR_H; }
    else { *x = k->x; *y = k->y; *w = k->w; *h = k->h; }
}

static const char *app_name(int i)
{
    return i == APP_TERM ? "Терминал" : i == APP_FILES ? "Файлы" :
           i == APP_BROWSER ? "Браузер" : "Система";
}

static u32 app_color(int i)
{
    return i == APP_TERM ? UI_ACCENT : i == APP_FILES ? UI_OK :
           i == APP_BROWSER ? UI_ACCENT2 : 0xF59E0B;
}

static void draw_taskbar(void)
{
    int i, x = 116;
    rect(0, fh - TASKBAR_H, fw, TASKBAR_H, 0x0E1626);
    rect(0, fh - TASKBAR_H, fw, 1, UI_LINE);
    round_rect(8, fh - TASKBAR_H + 6, 96, 32, start_open ? UI_ACCENT : 0x16213A, 8);
    round_rect(14, fh - TASKBAR_H + 12, 20, 20, UI_ACCENT, 6);
    draw_text(20, fh - TASKBAR_H + 16, "K", 0x06121F, UI_ACCENT);
    draw_utf8(42, fh - TASKBAR_H + 16, "Пуск", start_open ? 0x06121F : UI_TEXT,
              start_open ? UI_ACCENT : 0x16213A);
    for (i = 0; i < APP_COUNT; i++) {
        u32 c;
        if (!wins[i].vis) continue;
        c = (order[APP_COUNT - 1] == i && !wins[i].min) ? 0x1D2B47 : 0x141F35;
        round_rect((u32)x, fh - TASKBAR_H + 8, 150, 28, c, 8);
        round_rect((u32)(x + 8), fh - TASKBAR_H + 14, 16, 16, app_color(i), 5);
        draw_utf8((u32)(x + 30), fh - TASKBAR_H + 14, app_name(i), UI_TEXT, c);
        x += 158;
    }
    draw_clock();
}

static void draw_desktop_icons(void)
{
    int i;
    for (i = 0; i < APP_COUNT; i++) {
        int x = 26, y = 26 + i * 104;
        round_rect((u32)x, (u32)y, 56, 56, 0x16213A, 14);
        round_rect((u32)(x + 14), (u32)(y + 14), 28, 28, app_color(i), 8);
        round_rect((u32)(x - 8), (u32)(y + 62), 72, 20, 0x0C1424, 6);
        draw_utf8((u32)(x - 2), (u32)(y + 66), app_name(i), UI_TEXT, 0x0C1424);
    }
}

static int menu_height(void) { return APP_COUNT * 48 + 86; }

static void draw_start_menu(void)
{
    int i, h = menu_height();
    int y = (int)fh - TASKBAR_H - h - 8;
    round_rect(8, (u32)y, 300, (u32)h, 0x0C1424, 16);
    draw_text(24, (u32)(y + 14), "KotOS x64 2.0", UI_ACCENT, 0x0C1424);
    for (i = 0; i < APP_COUNT; i++) {
        int ry = y + 44 + i * 48;
        round_rect(22, (u32)(ry + 8), 26, 26, app_color(i), 8);
        draw_utf8(58, (u32)(ry + 6), app_name(i), UI_TEXT, 0x0C1424);
        draw_utf8(58, (u32)(ry + 24),
                  i == APP_TERM ? "шелл и команды" : i == APP_FILES ? "RAMFS" :
                  i == APP_BROWSER ? "локальные страницы" : "версия 2.0",
                  UI_MUTED, 0x0C1424);
    }
    rect(20, (u32)(y + h - 36), 276, 1, UI_LINE);
    draw_utf8(24, (u32)(y + h - 26), "Перезагрузка", UI_MUTED, 0x0C1424);
}

static int start_btn_hit(int x, int y)
{
    return x >= 8 && x < 104 && y >= (int)fh - TASKBAR_H + 6 && y < (int)fh - TASKBAR_H + 38;
}

static int icon_hit(int x, int y)
{
    int i;
    for (i = 0; i < APP_COUNT; i++) {
        int ix = 26, iy = 26 + i * 104;
        if (x >= ix - 8 && x < ix + 64 && y >= iy && y < iy + 86) return i;
    }
    return -1;
}

static int task_hit(int x, int y)
{
    int i, tx = 116;
    if (y < (int)fh - TASKBAR_H + 4 || y >= (int)fh - 4) return -1;
    for (i = 0; i < APP_COUNT; i++) {
        if (!wins[i].vis) continue;
        if (x >= tx && x < tx + 150) return i;
        tx += 158;
    }
    return -1;
}

static int menu_hit(int x, int y)
{
    int i, h = menu_height();
    int my = (int)fh - TASKBAR_H - h - 8;
    if (x < 8 || x >= 308 || y < my || y >= my + h) return -1;
    if (y >= my + h - 40) return APP_COUNT;
    i = (y - (my + 44)) / 48;
    if (y >= my + 44 && i >= 0 && i < APP_COUNT) return i;
    return -1;
}

static const char *browser_start_page =
    "# KotOS x64 2.0\n"
    "\n"
    "Свой браузер: локальные страницы и файлы RAMFS.\n"
    "\n"
    "## Что умеет\n"
    "- окна с тенями и кнопками\n"
    "- панель задач и меню Пуск\n"
    "- свой движок страниц\n"
    "\n"
    "Открой Файлы и нажми Enter на файле.\n";

static int page_wrap(u32 x, u32 y, int maxc, const char *s, u32 f, u32 b)
{
    char line[128];
    int n = 0, chars = 0;
    while (*s) {
        unsigned char c = (unsigned char)*s;
        int len = (c < 0x80) ? 1 : ((c == 0xD0 || c == 0xD1) ? 2 : 1);
        if (chars >= maxc) {
            line[n] = 0;
            draw_utf8(x, y, line, f, b);
            y += 18;
            n = 0;
            chars = 0;
        }
        line[n++] = *s;
        if (len == 2 && s[1])
            line[n++] = s[1];
        s += len;
        chars++;
    }
    line[n] = 0;
    if (n) {
        draw_utf8(x, y, line, f, b);
        y += 18;
    }
    return (int)y;
}

static void browser_draw(win_t *w)
{
    u32 x = (u32)w->x + 14;
    u32 y = (u32)w->y + 50;
    int maxc = (w->w - 40) / 8;
    const char *p = bpage;

    round_rect(x, y, (u32)w->w - 28, 26, 0x16213A, 8);
    draw_text(x + 8, y + 5, bpath, UI_MUTED, 0x16213A);
    y += 40;
    while (*p) {
        char ln[200];
        int n = 0;
        while (*p && *p != '\n' && n < 199)
            ln[n++] = *p++;
        ln[n] = 0;
        if (*p == '\n')
            p++;
        if (ln[0] == '#') {
            const char *t = ln + (ln[1] == '#' ? 2 : 1);
            while (*t == ' ')
                t++;
            y = (u32)page_wrap(x + 8, y + 4, maxc - 2, t, UI_ACCENT, UI_WIN);
            y += 4;
        } else if (ln[0] == '-') {
            rect(x + 4, y + 6, 4, 4, UI_ACCENT2);
            y = (u32)page_wrap(x + 16, y, maxc - 4, ln + 1, UI_TEXT, UI_WIN);
        } else if (!ln[0]) {
            y += 8;
        } else {
            y = (u32)page_wrap(x + 8, y, maxc - 2, ln, UI_TEXT, UI_WIN);
        }
        if (y > (u32)(w->y + w->h - 12))
            break;
    }
}

static void app_about(win_t *w)
{
    u32 x = (u32)w->x + 16, y = (u32)w->y + 54;
    draw_utf8(x, y, "KotOS x64 2.0", UI_ACCENT, UI_WIN);
    y += 26;
    draw_utf8(x, y, "Своё ядро, long mode.", UI_TEXT, UI_WIN);
    y += 22;
    draw_utf8(x, y, "Шелл, RAMFS, GUI, Linux ABI.", UI_TEXT, UI_WIN);
    y += 22;
    draw_utf8(x, y, "Окна, док, меню, браузер.", UI_TEXT, UI_WIN);
}

static void draw_close_btn(u32 x, u32 y)
{
    int i;
    round_rect(x, y, 20, 20, 0x2A1B22, 6);
    for (i = 5; i < 15; i++) {
        px(x + i, y + i, 0xF87171);
        px(x + 19 - i, y + i, 0xF87171);
    }
}

static void draw_min_btn(u32 x, u32 y, int active)
{
    round_rect(x, y, 20, 20, active ? 0x1D2B47 : 0x22304A, 6);
    rect(x + 5, y + 10, 10, 2, UI_TEXT);
}

static void term_origin(void)
{
    int wx, wy, ww, wh;
    win_rect(APP_TERM, &wx, &wy, &ww, &wh);
    con_ox = (u32)wx + 10;
    con_oy = (u32)wy + 48;
}

static void draw_terminal_cells(void)
{
    u32 r, c;
    int wx, wy, ww, wh;
    win_rect(APP_TERM, &wx, &wy, &ww, &wh);
    term_origin();
    for (r = 0; r < CON_ROWS; r++) {
        if ((u32)(wy + 48) + r * 16 + 16 > (u32)(wy + wh - 6)) break;
        for (c = 0; c < CON_COLS; c++)
            glyph_c(con_ox + c * 8, con_oy + r * 16, conbuf[r][c], fg, UI_WIN);
    }
}

static void draw_win(win_t *w)
{
    int x, y, ww, hh, focused;
    win_rect(w->kind, &x, &y, &ww, &hh);
    focused = order[APP_COUNT - 1] == w->kind && !start_open && !w->min;
    round_rect((u32)(x + 6), (u32)(y + 8), (u32)ww, (u32)hh, 0x05080F, 14);
    round_rect((u32)x, (u32)y, (u32)ww, (u32)hh, UI_WIN, 14);
    round_rect((u32)x, (u32)y, (u32)ww, 42, UI_TITLE, 14);
    rect((u32)x, (u32)(y + 28), (u32)ww, 14, UI_TITLE);
    rect((u32)(x + 12), (u32)(y + 41), (u32)(ww - 24), 1, focused ? UI_ACCENT : UI_LINE);
    round_rect((u32)(x + 14), (u32)(y + 12), 18, 18, app_color(w->kind), 5);
    draw_utf8((u32)(x + 40), (u32)(y + 13), w->title, UI_TEXT, UI_TITLE);
    draw_close_btn((u32)(x + ww - 30), (u32)(y + 11));
    draw_min_btn((u32)(x + ww - 58), (u32)(y + 11), focused);
    round_rect((u32)(x + ww - 86), (u32)(y + 12), 18, 18, focused ? 0x1D2B47 : 0x22304A, 5);
    rect((u32)(x + ww - 82), (u32)(y + 17), 10, 8, UI_WIN);
    rect((u32)(x + ww - 82), (u32)(y + 17), 10, 2, UI_TEXT);
    if (w->kind == APP_TERM) draw_terminal_cells();
    else if (w->kind == APP_FILES) app_files(w);
    else if (w->kind == APP_BROWSER) browser_draw(w);
    else app_about(w);
    if (!w->max) {
        int g;
        for (g = 0; g < 3; g++) {
            rect((u32)(x + ww - 16 + g * 4), (u32)(y + hh - 16), 3, 3, UI_MUTED);
            rect((u32)(x + ww - 16), (u32)(y + hh - 16 + g * 4), 3, 3, UI_MUTED);
        }
    }
}

static void draw_scene(void)
{
    u32 y, x;
    int k, i;
    for (y = 0; y < fh; y++) {
        u32 c = mix(UI_BG1, UI_BG2, y * 255 / fh);
        u32 *row = (u32 *)((u8 *)fb + y * pitch);
        for (x = 0; x < fw; x++) row[x] = c;
    }
    draw_desktop_icons();
    for (k = 0; k < APP_COUNT; k++) {
        i = order[k];
        if (wins[i].vis && !wins[i].min) draw_win(&wins[i]);
    }
    draw_taskbar();
    if (start_open) draw_start_menu();
}

static int hit_win(int x, int y)
{
    int k, i;
    for (k = APP_COUNT - 1; k >= 0; k--) {
        int wx, wy, ww, wh;
        i = order[k];
        if (!wins[i].vis || wins[i].min) continue;
        win_rect(i, &wx, &wy, &ww, &wh);
        if (x >= wx && x < wx + ww && y >= wy && y < wy + wh) return i;
    }
    return -1;
}

static void focus_win(int i)
{
    int k, pos = -1;
    for (k = 0; k < APP_COUNT; k++)
        if (order[k] == i)
            pos = k;
    if (pos < 0 || pos == APP_COUNT - 1)
        return;
    for (k = pos; k + 1 < APP_COUNT; k++)
        order[k] = order[k + 1];
    order[APP_COUNT - 1] = i;
}

static void str_copy(char *d, const char *s, int max);

static void open_app(int i)
{
    if (i < 0 || i >= APP_COUNT) return;
    wins[i].vis = 1;
    wins[i].min = 0;
    focus_win(i);
    start_open = 0;
    if (i == APP_BROWSER && !bpage[0]) {
        str_copy(bpath, "start", sizeof bpath);
        str_copy(bpage, browser_start_page, sizeof bpage);
    }
    if (i == APP_TERM) term_origin();
}

static int mouse_cycle, mouse_buttons, mouse_dx, mouse_dy;
static u8 mouse_pkt[3];
static int mx = 512, my = 384;
static u32 cbg[19][12];
static int csaved;

static const unsigned char cursor_bmp_local[19][12] = {
    {1,0,0,0,0,0,0,0,0,0,0,0},{1,1,0,0,0,0,0,0,0,0,0,0},
    {1,0,1,0,0,0,0,0,0,0,0,0},{1,0,0,1,0,0,0,0,0,0,0,0},
    {1,0,0,0,1,0,0,0,0,0,0,0},{1,0,0,0,0,1,0,0,0,0,0,0},
    {1,0,0,0,0,0,1,0,0,0,0,0},{1,0,0,0,0,0,0,1,0,0,0,0},
    {1,0,0,0,0,0,0,0,1,0,0,0},{1,0,0,0,0,0,0,0,0,1,0,0},
    {1,0,0,0,0,0,0,0,0,0,1,0},{1,0,0,0,0,0,1,1,1,1,1,0},
    {1,0,0,0,1,0,1,0,0,0,0,0},{1,0,0,1,0,1,0,1,0,0,0,0},
    {1,0,1,0,0,1,0,1,0,0,0,0},{1,1,0,0,0,0,1,0,1,0,0,0},
    {1,0,0,0,0,0,1,0,1,0,0,0},{0,0,0,0,0,0,0,1,0,1,0,0},
    {0,0,0,0,0,0,0,1,0,1,0,0}
};

static void cursor_draw(void)
{
    int j, i;
    for (j = 0; j < 19; j++)
        for (i = 0; i < 12; i++)
            cbg[j][i] = px_get((u32)(mx + i - 1), (u32)(my + j - 1));
    for (j = 0; j < 19; j++)
        for (i = 0; i < 12; i++) {
            if (!cursor_bmp_local[j][i]) continue;
            px((u32)(mx + i - 1), (u32)(my + j - 1), 0x000000);
            px((u32)(mx + i), (u32)(my + j), 0xFFFFFF);
        }
    csaved = 1;
}

static void cursor_erase(void)
{
    int j, i;
    if (!csaved) return;
    for (j = 0; j < 19; j++)
        for (i = 0; i < 12; i++)
            px((u32)(mx + i - 1), (u32)(my + j - 1), cbg[j][i]);
    csaved = 0;
}

static void mouse_init(void)
{
    u8 st;
    int t;
    for (t = 0; t < 100000 && (inb(0x64) & 2); t++) ;
    outb(0x64, 0xA8);
    for (t = 0; t < 100000 && (inb(0x64) & 2); t++) ;
    outb(0x64, 0x20);
    for (t = 0; t < 100000 && !(inb(0x64) & 1); t++) ;
    st = inb(0x60);
    st |= 0x02; st &= (u8)~0x20;
    for (t = 0; t < 100000 && (inb(0x64) & 2); t++) ;
    outb(0x64, 0x60);
    for (t = 0; t < 100000 && (inb(0x64) & 2); t++) ;
    outb(0x60, st);
    for (t = 0; t < 100000 && (inb(0x64) & 2); t++) ;
    outb(0x64, 0xD4);
    for (t = 0; t < 100000 && (inb(0x64) & 2); t++) ;
    outb(0x60, 0xF4);
    for (t = 0; t < 100000 && (inb(0x64) & 1); t++)
        (void)inb(0x60);
    mouse_cycle = 0;
}

static int mouse_poll(void)
{
    u8 st, d;
    int dx, dy;
    if (!(inb(0x64) & 1)) return 0;
    st = inb(0x64);
    if (!(st & 0x20)) return 0;
    d = inb(0x60);
    if (mouse_cycle == 0 && ((d & 0x08) == 0 || (d & 0x80))) return 0;
    mouse_pkt[mouse_cycle++] = d;
    if (mouse_cycle < 3) return 0;
    mouse_cycle = 0;
    dx = mouse_pkt[1]; dy = mouse_pkt[2];
    if (mouse_pkt[0] & 0x10) dx -= 256;
    if (mouse_pkt[0] & 0x20) dy -= 256;
    mouse_dx = dx; mouse_dy = dy;
    mouse_buttons = mouse_pkt[0] & 7;
    return 1;
}

static u8 cp866(u32 cp)
{
    if (cp >= 0x410 && cp <= 0x42F) return (u8)(0x80 + (cp - 0x410));
    if (cp >= 0x430 && cp <= 0x43F) return (u8)(0xA0 + (cp - 0x430));
    if (cp >= 0x440 && cp <= 0x44F) return (u8)(0xE0 + (cp - 0x440));
    if (cp == 0x401) return 0xF0;
    if (cp == 0x451) return 0xF1;
    return '?';
}

static void term_redraw_cell(u32 col, u32 row)
{
    if (!wins[0].vis) return;
    term_origin();
    glyph_c(con_ox + col * 8, con_oy + row * 16, conbuf[row][col], fg, bg);
}

static void term_scroll(void)
{
    u32 r, c;
    for (r = 0; r + 1 < CON_ROWS; r++)
        for (c = 0; c < CON_COLS; c++)
            conbuf[r][c] = conbuf[r + 1][c];
    for (c = 0; c < CON_COLS; c++)
        conbuf[CON_ROWS - 1][c] = ' ';
    if (wins[0].vis)
        draw_terminal_cells();
}

static void putc_c(u8 c)
{
    if (c == '\n') { cx = 0; cy++; }
    else if (c == '\b') {
        if (cx) { cx--; conbuf[cy][cx] = ' '; term_redraw_cell(cx, cy); }
        return;
    } else {
        conbuf[cy][cx] = c;
        term_redraw_cell(cx, cy);
        cx++;
        if (cx >= CON_COLS) { cx = 0; cy++; }
    }
    if (cy >= CON_ROWS) { term_scroll(); cy = CON_ROWS - 1; }
}

static void puts_c(const char *s)
{
    while (*s) {
        u8 c = (u8)*s++;
        if (c < 0x80) { putc_c(c); sport((char)c); }
        else if ((c == 0xD0 || c == 0xD1) && *s) {
            u8 c2 = (u8)*s++;
            putc_c(cp866(((c & 0x1F) << 6) | (c2 & 0x3F)));
            sport((char)c); sport((char)c2);
        } else sport('?');
    }
}

static int streq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static void clear_screen(void)
{
    u32 r, c;
    for (r = 0; r < CON_ROWS; r++)
        for (c = 0; c < CON_COLS; c++)
            conbuf[r][c] = ' ';
    cx = 0; cy = 0;
    if (wins[0].vis)
        draw_terminal_cells();
}

static int kbd_poll(void)
{
    static const char kmap[128] = {
        0, 27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
        '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
        0, 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
        0, '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0,
        '*', 0, ' '
    };
    static const char kmap_s[128] = {
        0, 27, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
        '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
        0, 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~',
        0, '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0,
        '*', 0, ' '
    };
    static int shift;
    u8 sc, st;
    char c;
    st = inb(0x64);
    if (!(st & 1) || (st & 0x20))
        return -1;
    sc = inb(0x60);
    if (sc == 0x2A || sc == 0x36) { shift = 1; return -1; }
    if (sc == 0xAA || sc == 0xB6) { shift = 0; return -1; }
    if (sc & 0x80)
        return -1;
    if (sc == 0x48)
        return 0x1001;
    if (sc == 0x50)
        return 0x1002;
    c = shift ? kmap_s[sc] : kmap[sc];
    return c ? (int)(u8)c : -1;
}


#define FS_MAX 16
#define FS_NAME 24
#define FS_DATA 256

static struct {
    char name[FS_NAME];
    char data[FS_DATA];
    u32 size;
    int used;
} fs[FS_MAX];

static void str_copy(char *d, const char *s, int max)
{
    int i = 0;
    while (s[i] && i < max - 1) { d[i] = s[i]; i++; }
    d[i] = 0;
}

static void fs_init(void)
{
    int i;
    for (i = 0; i < FS_MAX; i++)
        fs[i].used = 0;
}

static int fs_find(const char *name)
{
    int i;
    for (i = 1; i < FS_MAX; i++)
        if (fs[i].used && streq(fs[i].name, name))
            return i;
    return -1;
}

static int fs_create(const char *name)
{
    int i;
    if (!*name || fs_find(name) >= 0)
        return -1;
    for (i = 1; i < FS_MAX; i++) {
        if (!fs[i].used) {
            fs[i].used = 1;
            fs[i].size = 0;
            fs[i].data[0] = 0;
            str_copy(fs[i].name, name, FS_NAME);
            return i;
        }
    }
    return -1;
}

static void fs_look(void)
{
    int i, n = 0;
    for (i = 1; i < FS_MAX; i++) {
        if (fs[i].used) {
            puts_c(fs[i].name);
            puts_c("  ");
            n++;
        }
    }
    if (!n)
        puts_c("(пусто)");
    putc_c('\n');
    sport('\n');
}

static void fs_show(const char *name)
{
    int i = fs_find(name);
    if (i < 0) {
        puts_c("show: нет файла\n");
        return;
    }
    puts_c(fs[i].data);
    putc_c('\n');
    sport('\n');
}

static void fs_write(const char *name, const char *text, int append)
{
    int i = fs_find(name);
    u32 pos;
    if (i < 0)
        i = fs_create(name);
    if (i < 0) {
        puts_c("say: не создать файл\n");
        return;
    }
    pos = append ? fs[i].size : 0;
    if (append && pos && fs[i].data[pos - 1] != '\n' && pos < FS_DATA - 1)
        fs[i].data[pos++] = '\n';
    while (*text && pos < FS_DATA - 1)
        fs[i].data[pos++] = *text++;
    fs[i].data[pos] = 0;
    fs[i].size = pos;
}

static void fs_del(const char *name)
{
    int i = fs_find(name);
    if (i < 0) {
        puts_c("del: нет файла\n");
        return;
    }
    fs[i].used = 0;
}

static void app_files(win_t *w)
{
    int i, row = 0;
    u32 x = (u32)w->x + 14, y = (u32)w->y + 52;
    draw_utf8(x, y, "RAMFS", UI_MUTED, UI_WIN);
    y += 26;
    for (i = 1; i < FS_MAX; i++) {
        u32 c;
        if (!fs[i].used)
            continue;
        c = (row == fsel) ? 0x1D2B47 : UI_WIN;
        if (row == fsel)
            round_rect(x - 6, y - 2, (u32)w->w - 24, 22, c, 6);
        draw_text(x, y, fs[i].name, UI_TEXT, c);
        y += 24;
        row++;
        if (y > (u32)(w->y + w->h - 24))
            break;
    }
    if (!row)
        draw_utf8(x, y, "пусто: newfile <имя>", UI_MUTED, UI_WIN);
}

static int files_enter(void)
{
    int i, row = 0;
    for (i = 1; i < FS_MAX; i++) {
        if (!fs[i].used)
            continue;
        if (row == fsel) {
            str_copy(bpath, fs[i].name, sizeof bpath);
            str_copy(bpage, fs[i].data, sizeof bpage);
            bscroll = 0;
            open_app(APP_BROWSER);
            return 1;
        }
        row++;
    }
    return 0;
}

static int next_tok(const char **pp, char *out, int max)
{
    const char *p = *pp;
    int n = 0;
    while (*p == ' ') p++;
    if (!*p) { out[0] = 0; return 0; }
    while (*p && *p != ' ' && n < max - 1)
        out[n++] = *p++;
    out[n] = 0;
    *pp = p;
    return 1;
}

static void run_cmd(const char *s)
{
    char v[16], a[FS_NAME];
    const char *p = s;
    int have = next_tok(&p, v, 16);

    if (!have)
        return;
    if (streq(v, "help")) {
        puts_c("Команды: help, about, clear, look, newfile, show, del, linux,\n");
        puts_c("         say <текст> > <файл>, say <текст> >> <файл>\n");
    } else if (streq(v, "about")) {
        puts_c("KotOS x64 — 64-битное ядро, C payload + RAMFS.\n");
    } else if (streq(v, "clear")) {
        clear_screen();
    } else if (streq(v, "linux") || streq(v, "exec")) {
        linuxabi_exec();
    } else if (streq(v, "look")) {
        fs_look();
    } else if (streq(v, "newfile")) {
        if (!next_tok(&p, a, FS_NAME) || fs_create(a) < 0)
            puts_c("newfile: не создать\n");
    } else if (streq(v, "show")) {
        if (!next_tok(&p, a, FS_NAME))
            puts_c("show: нужно имя\n");
        else
            fs_show(a);
    } else if (streq(v, "del")) {
        if (!next_tok(&p, a, FS_NAME))
            puts_c("del: нужно имя\n");
        else
            fs_del(a);
    } else if (streq(v, "say") || streq(v, "echo")) {
        const char *gt = p;
        int append = 0;
        while (*gt) {
            if (gt[0] == '>' && gt[1] == '>') { append = 1; break; }
            if (gt[0] == '>') break;
            gt++;
        }
        if (*gt == '>') {
            char text[FS_DATA], fname[FS_NAME];
            int t = 0, f = 0;
            const char *q = p;
            while (q < gt) {
                if (!(*q == ' ' && t == 0) && t < FS_DATA - 1)
                    text[t++] = *q;
                q++;
            }
            while (t > 0 && text[t - 1] == ' ')
                t--;
            text[t] = 0;
            q = gt + (append ? 2 : 1);
            while (*q == ' ') q++;
            while (*q && *q != ' ' && f < FS_NAME - 1)
                fname[f++] = *q++;
            fname[f] = 0;
            if (!f)
                puts_c("say: нужно имя файла\n");
            else
                fs_write(fname, text, append);
        } else {
            while (*p == ' ') p++;
            puts_c(p);
            putc_c('\n');
            sport('\n');
        }
    } else {
        puts_c("Неизвестно: ");
        puts_c(v);
        putc_c('\n');
        sport('\n');
    }
}

static unsigned long mb_info_addr;

void kputc(u8 c) { putc_c(c); }
void kputs(const char *s) { puts_c(s); }
void kserial_char(char c) { sport(c); }

static void print_modules(void)
{
    u32 *mbi = (u32 *)mb_info_addr;
    u32 count, addr, i;
    if (!mbi) {
        puts_c("mb: no info\n");
        return;
    }
    count = mbi[5];
    addr = mbi[6];
    puts_c("mb modules: ");
    putc_c((u8)('0' + count));
    puts_c("\n");
    for (i = 0; i < count && i < 8; i++) {
        u32 *m = (u32 *)(unsigned long)addr;
        u32 st = m[0], en = m[1];
        puts_c("  mod ");
        putc_c((u8)('0' + i));
        puts_c(": ");
        puts_c("0x");
        {
            char hx[9];
            int k;
            for (k = 0; k < 8; k++)
                hx[k] = "0123456789ABCDEF"[(st >> (28 - k * 4)) & 15];
            hx[8] = 0;
            puts_c(hx);
        }
        puts_c("-0x");
        {
            char hx[9];
            int k;
            for (k = 0; k < 8; k++)
                hx[k] = "0123456789ABCDEF"[(en >> (28 - k * 4)) & 15];
            hx[8] = 0;
            puts_c(hx);
        }
        puts_c("\n");
        addr += 16;
    }
}

void kmain64(unsigned long mb_info)
{
    char line[64];
    mb_info_addr = mb_info;
    int n = 0;
    int c;
    int drag_l = -1, ddx = 0, ddy = 0;
    int resize_l = -1, rdx = 0, rdy = 0;

    serial_init();
    fs_init();
    linuxabi_init((u64)mb_info);
    if (!fb_init()) {
        puts_c("KotOS x64: VBE unavailable\n");
        for (;;) __asm__ volatile("hlt");
    }
    outb(0x21, 0xFF);
    outb(0xA1, 0xFF);
    mouse_init();
    clear_screen();
    if (!bpage[0]) {
        str_copy(bpath, "start", sizeof bpath);
        str_copy(bpage, browser_start_page, sizeof bpage);
    }
    term_origin();
    draw_scene();
    cursor_draw();
    cx = 0; cy = 0;
    puts_c("KotOS x64 2.0\n");
    puts_c("Framebuffer console works\n");
    puts_c("Консоль x64 работает\n\n");
    print_modules();
    puts_c("Введите help.\n\n");
    puts_c("x64> ");

    {
        int last = -1;
        for (;;) {
            if (mouse_poll()) {
                int btn = mouse_buttons & 1;
                cursor_erase();
                mx += mouse_dx;
                my -= mouse_dy;
                if (mx < 0) mx = 0;
                if (my < 0) my = 0;
                if (mx > (int)fw - 1) mx = (int)fw - 1;
                if (my > (int)fh - 1) my = (int)fh - 1;

                if (btn && !mouse_prev) {
                    if (start_open) {
                        int h = menu_hit(mx, my);
                        if (h >= 0 && h < APP_COUNT) open_app(h);
                        else if (h == APP_COUNT) { sport('\n'); outb(0x64, 0xFE); }
                        else start_open = 0;
                    } else if (start_btn_hit(mx, my)) {
                        start_open = 1;
                    } else if (my >= (int)fh - TASKBAR_H) {
                        int t = task_hit(mx, my);
                        if (t >= 0) {
                            if (order[APP_COUNT - 1] == t && !wins[t].min) wins[t].min = 1;
                            else { wins[t].min = 0; focus_win(t); }
                        }
                    } else {
                        int ic = icon_hit(mx, my);
                        if (ic >= 0) open_app(ic);
                        else {
                            int k = hit_win(mx, my);
                            if (k >= 0) {
                                win_t *w = &wins[k];
                                int wx, wy, ww, wh;
                                win_rect(k, &wx, &wy, &ww, &wh);
                                focus_win(k);
                                if (mx >= wx + ww - 32 && my < wy + 36) w->vis = 0;
                                else if (mx >= wx + ww - 60 && mx < wx + ww - 34 && my < wy + 36) w->min = 1;
                                else if (mx >= wx + ww - 88 && mx < wx + ww - 62 && my < wy + 36) w->max = !w->max;
                                else if (!w->max && mx >= wx + ww - 20 && my >= wy + wh - 20) {
                                    resize_l = k;
                                    rdx = wx + ww - mx;
                                    rdy = wy + wh - my;
                                } else if (my < wy + 42 && !w->max) {
                                    drag_l = k;
                                    ddx = mx - w->x;
                                    ddy = my - w->y;
                                }
                            }
                        }
                    }
                    draw_scene();
                }
                if (!btn) {
                    if (drag_l >= 0 || resize_l >= 0) {
                        drag_l = -1;
                        resize_l = -1;
                        draw_scene();
                    }
                } else if (drag_l >= 0) {
                    win_t *w = &wins[drag_l];
                    w->x = mx - ddx;
                    w->y = my - ddy;
                    if (w->x < 0) w->x = 0;
                    if (w->y < 0) w->y = 0;
                    if (w->x + w->w > (int)fw) w->x = (int)fw - w->w;
                    if (w->y + w->h > (int)fh - TASKBAR_H) w->y = (int)fh - TASKBAR_H - w->h;
                    if (drag_l == APP_TERM) term_origin();
                    draw_scene();
                } else if (resize_l >= 0) {
                    int nw = mx + rdx - wins[resize_l].x;
                    int nh = my + rdy - wins[resize_l].y;
                    if (nw < 320) nw = 320;
                    if (nh < 200) nh = 200;
                    wins[resize_l].w = nw;
                    wins[resize_l].h = nh;
                    draw_scene();
                }
                mouse_prev = btn;
                cursor_draw();
            }
            {
                int sec = (int)read_secs();
                if (sec != last) { last = sec; draw_clock(); }
            }
            c = kbd_poll();
            if (c < 0) continue;
            {
                int top = order[APP_COUNT - 1];
                if (!wins[top].vis || wins[top].min) top = -1;
                if (c == 27) {
                    if (start_open) { start_open = 0; draw_scene(); }
                    continue;
                }
                if (top == APP_TERM) {
                    if (c == '\n') {
                        putc_c('\n');
                        sport('\n');
                        line[n] = 0;
                        run_cmd(line);
                        n = 0;
                        puts_c("x64> ");
                    } else if (c == '\b') {
                        if (n) { n--; putc_c('\b'); sport('\b'); }
                    } else if (c >= 32 && c < 127 && n < 63) {
                        line[n++] = (char)c;
                        putc_c((u8)c);
                        sport((char)c);
                    }
                } else if (top == APP_FILES) {
                    if (c == 0x1001 && fsel > 0) fsel--;
                    else if (c == 0x1002) fsel++;
                    else if (c == '\n') files_enter();
                } else if (top == APP_BROWSER) {
                    if (c == 0x1001 && bscroll > 0) bscroll -= 18;
                    else if (c == 0x1002) bscroll += 18;
                }
                draw_scene();
            }
        }
    }
}

__attribute__((section(".text.entry"), noreturn))
void start64(unsigned long mb_info)
{
    kmain64(mb_info);
    for (;;)
        __asm__ volatile("hlt");
}
