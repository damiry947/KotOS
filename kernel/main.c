#include "types.h"
#include "ata.h"
#include "fat32.h"
#include "net.h"

static u8 cp866_of(u32 cp);
static int fb_console_active;
static int gui_running;
static int gui_installed;
static u32 con_x, con_y;
static void fb_console_putc(char c);
static void fb_console_clear(void);

#include "font866.h"

#define VGA_W 80
#define VGA_H 25
#define COM1 0x3F8

static volatile u16 *const vga = (volatile u16 *)0xB8000;
static u32 vrow = 0, vcol = 0;
static u8 vattr = 0x07;

static inline void outb(u16 port, u8 val)
{
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline u8 inb(u16 port)
{
    u8 r;
    __asm__ volatile("inb %1, %0" : "=a"(r) : "Nd"(port));
    return r;
}

static void serial_init(void)
{
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x80);
    outb(COM1 + 0, 0x03);
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);
    outb(COM1 + 2, 0xC7);
    outb(COM1 + 4, 0x0B);
}

static void serial_putc(char c)
{
    while (!(inb(COM1 + 5) & 0x20))
        ;
    outb(COM1, (u8)c);
}

static void vga_scroll(void)
{
    u32 i;
    for (i = 0; i < (VGA_W * (VGA_H - 1)); i++)
        vga[i] = vga[i + VGA_W];
    for (i = VGA_W * (VGA_H - 1); i < VGA_W * VGA_H; i++)
        vga[i] = (u16)(' ' | (vattr << 8));
}

static void vga_putc(char c)
{
    if (c == '\n') {
        vcol = 0;
        vrow++;
    } else if (c == '\r') {
        vcol = 0;
    } else if (c == '\b') {
        if (vcol) {
            vcol--;
            vga[vrow * VGA_W + vcol] = (u16)(' ' | (vattr << 8));
        }
    } else {
        vga[vrow * VGA_W + vcol] = (u16)((u8)c | (vattr << 8));
        vcol++;
        if (vcol >= VGA_W) {
            vcol = 0;
            vrow++;
        }
    }
    if (vrow >= VGA_H) {
        vga_scroll();
        vrow = VGA_H - 1;
    }
}

static void vga_clear(void)
{
    u32 i;
    if (fb_console_active) {
        fb_console_clear();
        return;
    }
    for (i = 0; i < VGA_W * VGA_H; i++)
        vga[i] = (u16)(' ' | (vattr << 8));
    vrow = 0;
    vcol = 0;
}

static void vga_set_attr(u8 a)
{
    vattr = a;
}

static void putc(char c)
{
    if (fb_console_active)
        fb_console_putc(c);
    else
        vga_putc(c);
    if (c == '\n')
        serial_putc('\r');
    serial_putc(c);
}

static void emit(u8 b)
{
    if (fb_console_active)
        fb_console_putc((char)b);
    else
        vga_putc((char)b);
}


static int utf8_cp(const char **ps)
{
    const unsigned char *s = (const unsigned char *)*ps;
    unsigned c = s[0];

    if (c < 0x80) {
        *ps += 1;
        return (int)c;
    }
    if ((c == 0xD0 || c == 0xD1) && s[1]) {
        *ps += 2;
        return (int)(((c & 0x1F) << 6) | (s[1] & 0x3F));
    }
    if (c == 0xE2 && s[1] == 0x80 && s[2]) {
        *ps += 3;
        if (s[2] == 0x94 || s[2] == 0x93)
            return 0x2014;
        if (s[2] == 0xA6)
            return 0x2026;
        return '?';
    }
    if (c == 0xC2 && s[1]) {
        *ps += 2;
        if (s[1] == 0xAB || s[1] == 0xBB)
            return 0x00AB;
        return '?';
    }
    *ps += 1;
    return '?';
}

static void puts(const char *s)
{
    while (*s) {
        const char *start = s;
        int cp = utf8_cp(&s);
        u8 code = (cp < 0x80) ? (u8)cp : cp866_of((u32)cp);
        emit(code);
        while (start < s) {
            serial_putc(*start);
            start++;
        }
    }
}

static void putu(u32 v)
{
    char b[11];
    int i = 10;
    b[10] = 0;
    if (!v) {
        putc('0');
        return;
    }
    while (v && i > 0) {
        b[--i] = (char)('0' + v % 10);
        v /= 10;
    }
    puts(&b[i]);
}


static u8 cp866_of(u32 cp)
{
    if (cp >= 0x0410 && cp <= 0x042F)
        return (u8)(0x80 + (cp - 0x0410));
    if (cp >= 0x0430 && cp <= 0x043F)
        return (u8)(0xA0 + (cp - 0x0430));
    if (cp >= 0x0440 && cp <= 0x044F)
        return (u8)(0xE0 + (cp - 0x0440));
    if (cp == 0x0401)
        return 0xF0;
    if (cp == 0x0451)
        return 0xF1;
    if (cp == 0x2014 || cp == 0x2013 || cp == 0x2212)
        return '-';
    if (cp == 0x00AB || cp == 0x00BB || cp == 0x201C || cp == 0x201D)
        return '"';
    if (cp == 0x2026)
        return '.';
    if (cp == 0x00A0)
        return ' ';
    return '?';
}

static void splash(void);
static void browser_fetch(void);
static void run_user(void);
static int gfx_init(void);
static void gui_run(void);
static void gui_start(void);

static int streq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static const char kbd_map[128] = {
    0, 27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
    '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
    0, 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    0, '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0,
    '*', 0, ' '
};

static const char kbd_map_shift[128] = {
    0, 27, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
    '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
    0, 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~',
    0, '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0,
    '*', 0, ' '
};

static int shift_down = 0;

static char kbd_getc(void)
{
    for (;;) {
        if (!(inb(0x64) & 1))
            continue;
        u8 sc = inb(0x60);
        if (sc == 0x2A || sc == 0x36) {
            shift_down = 1;
            continue;
        }
        if (sc == 0xAA || sc == 0xB6) {
            shift_down = 0;
            continue;
        }
        if (sc & 0x80)
            continue;
        char c = shift_down ? kbd_map_shift[sc] : kbd_map[sc];
        if (c)
            return c;
    }
}


static void cputs(u8 attr, const char *s)
{
    vga_set_attr(attr);
    puts(s);
}

static void msleep(u32 ms)
{
    volatile u32 i;
    while (ms--)
        for (i = 0; i < 200000; i++)
            ;
}

static void beep(u32 hz, u32 ms)
{
    u32 d = 1193180 / hz;
    outb(0x43, 0xB6);
    outb(0x42, d & 0xFF);
    outb(0x42, (d >> 8) & 0xFF);
    outb(0x61, inb(0x61) | 3);
    msleep(ms);
    outb(0x61, inb(0x61) & 0xFC);
}

static void splash(void)
{
    beep(784, 70);
    beep(1046, 110);
    putc('\n');
    cputs(0x0E, "   /\\_/\\     ");
    cputs(0x0B, "damir@kotos\n");
    cputs(0x0E, "  ( o.o )    ");
    cputs(0x08, "-----------------\n");
    cputs(0x0E, "   > ^ <     ");
    cputs(0x0A, "ОС     ");
    cputs(0x07, "KotOS 2.1\n");
    msleep(80);
    cputs(0x0E, "             ");
    cputs(0x0A, "Ядро   ");
    cputs(0x07, "native x86 (Multiboot)\n");
    msleep(80);
    cputs(0x0E, "             ");
    cputs(0x0A, "Оболочка ");
    cputs(0x07, "kotos-sh\n");
    msleep(80);
    vga_set_attr(0x0A);
    puts("Загрузка [");
    {
        int i;
        for (i = 0; i < 12; i++) {
            putc('#');
            msleep(30);
        }
    }
    puts("] OK\n");
    beep(1318, 90);
}

static char hist[8][64];
static int hist_n = 0;
static u32 boot_sec = 0;
static u32 mem_upper_kb;

#define KOTOS_VERSION "2.1"
#define CFG_FILE "kotos.conf"
#define CFG_CITY_MAX 24

typedef struct {
    const char *name;
    int offset;
} tz_city;

static const tz_city tz_cities[] = {
    { "Калининград", 120 },
    { "Москва", 180 },
    { "Самара", 240 },
    { "Екатеринбург", 300 },
    { "Омск", 360 },
    { "Красноярск", 420 },
    { "Иркутск", 480 },
    { "Якутск", 540 },
    { "Владивосток", 600 },
    { "Магадан", 660 },
    { "Петропавловск-Камчатский", 720 },
};
#define TZ_CITY_COUNT ((int)(sizeof(tz_cities) / sizeof(tz_cities[0])))

static int tz_offset_min = 180;
static char cfg_city[CFG_CITY_MAX] = "Москва";
static int cfg_mode = 0;
static int cfg_installed = 0;

static void local_time(int *h, int *m, int *s, int *dshift);
static u32 read_time_secs(void);

static char line[128];
static int line_len = 0;

static void prompt(void)
{
    vga_set_attr(0x0A);
    puts("kotos");
    vga_set_attr(0x07);
    puts("> ");
}

static void reboot(void)
{
    while (inb(0x64) & 0x02)
        ;
    outb(0x64, 0xFE);
}


#define FS_MAX 64
#define FS_NAME 24
#define FS_DATA 512

typedef struct {
    char name[FS_NAME];
    char data[FS_DATA];
    u32 size;
    int used;
    int is_dir;
    int parent;
} fsnode;

static fsnode fs[FS_MAX];
static int cwd = 0;

extern u32 mb_info;

static void str_copy(char *dst, const char *src, int max)
{
    int i = 0;
    while (src[i] && i < max - 1) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

static void fs_init(void)
{
    int i;
    for (i = 0; i < FS_MAX; i++)
        fs[i].used = 0;
    fs[0].used = 1;
    fs[0].is_dir = 1;
    fs[0].parent = -1;
    fs[0].size = 0;
    str_copy(fs[0].name, "/", FS_NAME);
    cwd = 0;
}

static int fs_find(int dir, const char *name)
{
    int i;
    if (!name || !*name)
        return -1;
    if (streq(name, "/"))
        return 0;
    for (i = 1; i < FS_MAX; i++)
        if (fs[i].used && fs[i].parent == dir && streq(fs[i].name, name))
            return i;
    return -1;
}

static int fs_create(int dir, const char *name, int is_dir)
{
    int i;
    if (!name || !*name || streq(name, ".") || streq(name, ".."))
        return -1;
    if (fs_find(dir, name) >= 0)
        return -1;
    for (i = 1; i < FS_MAX; i++) {
        if (!fs[i].used) {
            fs[i].used = 1;
            fs[i].is_dir = is_dir;
            fs[i].parent = dir;
            fs[i].size = 0;
            fs[i].data[0] = 0;
            str_copy(fs[i].name, name, FS_NAME);
            return i;
        }
    }
    return -1;
}

static int fs_has_children(int dir)
{
    int i;
    for (i = 1; i < FS_MAX; i++)
        if (fs[i].used && fs[i].parent == dir)
            return 1;
    return 0;
}

static void fs_remove(int dir, const char *name)
{
    int idx = fs_find(dir, name);
    if (idx <= 0) {
        puts("rm: no such file\n");
        return;
    }
    if (fs[idx].is_dir && fs_has_children(idx)) {
        puts("rm: directory not empty\n");
        return;
    }
    fs[idx].used = 0;
}

static void fs_ls(void)
{
    int i;
    for (i = 1; i < FS_MAX; i++) {
        if (fs[i].used && fs[i].parent == cwd) {
            puts(fs[i].name);
            if (fs[i].is_dir)
                putc('/');
            puts("  ");
        }
    }
    putc('\n');
}

static void fs_pwd(void)
{
    int chain[16];
    int n = 0, i;
    char buf[160];
    int pos = 0;
    int cur = cwd;

    while (cur > 0 && n < 16) {
        chain[n++] = cur;
        cur = fs[cur].parent;
    }
    buf[pos++] = '/';
    for (i = n - 1; i >= 0; i--) {
        const char *nm = fs[chain[i]].name;
        while (*nm && pos < (int)sizeof(buf) - 2)
            buf[pos++] = *nm++;
        if (i > 0 && pos < (int)sizeof(buf) - 2)
            buf[pos++] = '/';
    }
    buf[pos] = 0;
    puts(buf);
    putc('\n');
}

static int fs_cd(const char *name)
{
    int idx;
    if (!*name || streq(name, "/")) {
        cwd = 0;
        return 1;
    }
    if (streq(name, "..")) {
        if (fs[cwd].parent >= 0)
            cwd = fs[cwd].parent;
        return 1;
    }
    idx = fs_find(cwd, name);
    if (idx < 0 || !fs[idx].is_dir) {
        puts("cd: no such directory\n");
        return 0;
    }
    cwd = idx;
    return 1;
}

static void fs_cat(const char *name)
{
    int idx = fs_find(cwd, name);
    if (idx < 0 || fs[idx].is_dir) {
        puts("cat: no such file\n");
        return;
    }
    if (fs[idx].size)
        puts(fs[idx].data);
}

static void fs_write(const char *name, const char *text)
{
    int idx = fs_find(cwd, name);
    if (idx < 0)
        idx = fs_create(cwd, name, 0);
    if (idx < 0) {
        puts("echo: cannot create file\n");
        return;
    }
    if (fs[idx].is_dir) {
        puts("echo: is a directory\n");
        return;
    }
    str_copy(fs[idx].data, text, FS_DATA);
    fs[idx].size = 0;
    while (fs[idx].data[fs[idx].size])
        fs[idx].size++;
}


static int take_token(const char **pp, char *out, int max)
{
    const char *p = *pp;
    int n = 0;
    while (*p == ' ')
        p++;
    if (!*p) {
        out[0] = 0;
        return 0;
    }
    while (*p && *p != ' ' && n < max - 1)
        out[n++] = *p++;
    out[n] = 0;
    *pp = p;
    return 1;
}

static int str_contains(const char *hay, const char *needle)
{
    int i, j;
    if (!*needle)
        return 1;
    for (i = 0; hay[i]; i++) {
        for (j = 0; needle[j] && hay[i + j] == needle[j]; j++)
            ;
        if (!needle[j])
            return 1;
    }
    return 0;
}

static void fs_copy_file(const char *src, const char *dst)
{
    int si = fs_find(cwd, src), di;
    if (si < 0 || fs[si].is_dir) {
        puts("copy: no such file\n");
        return;
    }
    di = fs_find(cwd, dst);
    if (di < 0)
        di = fs_create(cwd, dst, 0);
    if (di < 0) {
        puts("copy: cannot create target\n");
        return;
    }
    if (fs[di].is_dir) {
        puts("copy: target is a directory\n");
        return;
    }
    str_copy(fs[di].data, fs[si].data, FS_DATA);
    fs[di].size = fs[si].size;
}

static void fs_move_file(const char *src, const char *dst)
{
    int si = fs_find(cwd, src), di;
    if (si < 0 || fs[si].is_dir) {
        puts("move: no such file\n");
        return;
    }
    if (streq(src, dst))
        return;
    di = fs_find(cwd, dst);
    if (di < 0)
        di = fs_create(cwd, dst, 0);
    if (di < 0 || fs[di].is_dir) {
        puts("move: cannot create target\n");
        return;
    }
    str_copy(fs[di].data, fs[si].data, FS_DATA);
    fs[di].size = fs[si].size;
    fs[si].used = 0;
}

static void fs_append_file(const char *name, const char *text)
{
    int idx = fs_find(cwd, name);
    u32 pos;
    if (idx < 0)
        idx = fs_create(cwd, name, 0);
    if (idx < 0 || fs[idx].is_dir) {
        puts("say: cannot write\n");
        return;
    }
    pos = fs[idx].size;
    if (pos && fs[idx].data[pos - 1] != '\n' && pos < FS_DATA - 1)
        fs[idx].data[pos++] = '\n';
    while (*text && pos < FS_DATA - 1)
        fs[idx].data[pos++] = *text++;
    fs[idx].data[pos] = 0;
    fs[idx].size = pos;
}

static int line_copy(const char *data, int *pos, char *out, int max)
{
    int n = 0, p = *pos;
    if (!data[p])
        return 0;
    while (data[p] && data[p] != '\n' && n < max - 1)
        out[n++] = data[p++];
    out[n] = 0;
    if (data[p] == '\n')
        p++;
    *pos = p;
    return 1;
}

static int fs_file_index(const char *name)
{
    int idx = fs_find(cwd, name);
    if (idx < 0 || fs[idx].is_dir) {
        puts("no such file\n");
        return -1;
    }
    return idx;
}

static void cmd_head(const char *name)
{
    int idx = fs_file_index(name);
    char buf[FS_DATA];
    int pos = 0, k = 0;
    if (idx < 0)
        return;
    while (k < 10 && line_copy(fs[idx].data, &pos, buf, FS_DATA)) {
        puts(buf);
        putc('\n');
        k++;
    }
}

static void cmd_tail(const char *name)
{
    int idx = fs_file_index(name);
    char buf[FS_DATA];
    int pos = 0, total = 0, skip;
    if (idx < 0)
        return;
    while (line_copy(fs[idx].data, &pos, buf, FS_DATA))
        total++;
    skip = total > 10 ? total - 10 : 0;
    pos = 0;
    while (line_copy(fs[idx].data, &pos, buf, FS_DATA)) {
        if (skip > 0) {
            skip--;
            continue;
        }
        puts(buf);
        putc('\n');
    }
}

static void cmd_count(const char *name)
{
    int idx = fs_file_index(name);
    u32 i, lines = 0, words = 0, bytes;
    int in_word = 0;
    if (idx < 0)
        return;
    bytes = fs[idx].size;
    for (i = 0; i < bytes; i++) {
        char c = fs[idx].data[i];
        if (c == '\n')
            lines++;
        if (c == ' ' || c == '\n' || c == '\t') {
            in_word = 0;
        } else if (!in_word) {
            in_word = 1;
            words++;
        }
    }
    if (bytes && fs[idx].data[bytes - 1] != '\n')
        lines++;
    putu(lines);
    putc(' ');
    putu(words);
    putc(' ');
    putu(bytes);
    puts(" lines words bytes\n");
}

static void cmd_grep(const char *pattern, const char *name)
{
    int idx = fs_file_index(name);
    char buf[FS_DATA];
    int pos = 0;
    if (idx < 0)
        return;
    while (line_copy(fs[idx].data, &pos, buf, FS_DATA)) {
        if (str_contains(buf, pattern)) {
            puts(buf);
            putc('\n');
        }
    }
}

static u8 cmos_read(u8 reg)
{
    outb(0x70, reg);
    return inb(0x71);
}

static u8 from_bcd(u8 v)
{
    return (u8)((v >> 4) * 10 + (v & 0x0F));
}

static void print2(u32 v)
{
    putc((char)('0' + (v / 10) % 10));
    putc((char)('0' + v % 10));
}

static u8 days_in_month(u8 mon, u8 year)
{
    static const u8 dim[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (mon < 1 || mon > 12)
        return 31;
    if (mon == 2 && ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0))
        return 29;
    return dim[mon - 1];
}

static void local_time(int *h, int *m, int *s, int *dshift)
{
    int t = (int)read_time_secs() + tz_offset_min * 60;
    int ds = 0;
    while (t < 0) {
        t += 86400;
        ds--;
    }
    while (t >= 86400) {
        t -= 86400;
        ds++;
    }
    *h = t / 3600;
    *m = (t / 60) % 60;
    *s = t % 60;
    *dshift = ds;
}

static void tz_label(char *out, int max)
{
    int off = tz_offset_min, a = off < 0 ? -off : off, i = 0;
    if (off < 0 && i < max - 1)
        out[i++] = '-';
    else if (i < max - 1)
        out[i++] = '+';
    out[i++] = (char)('0' + (a / 60) / 10);
    out[i++] = (char)('0' + (a / 60) % 10);
    out[i++] = ':';
    out[i++] = (char)('0' + (a % 60) / 10);
    out[i++] = (char)('0' + (a % 60) % 10);
    out[i] = 0;
}

static int cfg_put(char *buf, int pos, const char *s, int max)
{
    while (*s && pos < max - 1)
        buf[pos++] = *s++;
    buf[pos] = 0;
    return pos;
}

static int cfg_put_int(char *buf, int pos, int v, int max)
{
    char tmp[12];
    int n = 0, i;
    if (v < 0) {
        if (pos < max - 1)
            buf[pos++] = '-';
        v = -v;
    }
    if (!v)
        tmp[n++] = '0';
    while (v && n < 11) {
        tmp[n++] = (char)('0' + v % 10);
        v /= 10;
    }
    for (i = n - 1; i >= 0 && pos < max - 1; i--)
        buf[pos++] = tmp[i];
    buf[pos] = 0;
    return pos;
}

static void config_save(void)
{
    char buf[128];
    int pos = 0, saved = cwd;
    pos = cfg_put(buf, pos, "mode=", sizeof(buf));
    pos = cfg_put_int(buf, pos, cfg_mode, sizeof(buf));
    pos = cfg_put(buf, pos, "\ncity=", sizeof(buf));
    pos = cfg_put(buf, pos, cfg_city, sizeof(buf));
    pos = cfg_put(buf, pos, "\nutc=", sizeof(buf));
    cfg_put_int(buf, pos, tz_offset_min, sizeof(buf));
    cwd = 0;
    fs_write(CFG_FILE, buf);
    cwd = saved;
}

static const char *cfg_skip_digits(const char *p, int *out)
{
    int v = 0, sign = 1;
    if (*p == '-') {
        sign = -1;
        p++;
    } else if (*p == '+') {
        p++;
    }
    if (*p < '0' || *p > '9')
        return 0;
    while (*p >= '0' && *p <= '9') {
        v = v * 10 + (*p - '0');
        p++;
    }
    *out = v * sign;
    return p;
}

static void config_load(void)
{
    int idx = fs_find(0, CFG_FILE);
    const char *p;
    if (idx <= 0)
        return;
    p = fs[idx].data;
    while (*p) {
        if (p[0] == 'm' && p[1] == 'o' && p[2] == 'd' && p[3] == 'e' && p[4] == '=') {
            int v = 0;
            p = cfg_skip_digits(p + 5, &v);
            if (p)
                cfg_mode = v ? 1 : 0;
        } else if (p[0] == 'c' && p[1] == 'i' && p[2] == 't' && p[3] == 'y' && p[4] == '=') {
            int n = 0;
            p += 5;
            while (*p && *p != '\n' && n < CFG_CITY_MAX - 1)
                cfg_city[n++] = *p++;
            cfg_city[n] = 0;
        } else if (p[0] == 'u' && p[1] == 't' && p[2] == 'c' && p[3] == '=') {
            int v = 0;
            p = cfg_skip_digits(p + 4, &v);
            if (p && v >= -720 && v <= 840)
                tz_offset_min = v;
            else if (!p)
                break;
        }
        while (*p && *p != '\n')
            p++;
        if (*p == '\n')
            p++;
        if (!p)
            break;
    }
    cfg_installed = 1;
}

static void cmd_clock(void)
{
    u8 day = cmos_read(0x07), mon = cmos_read(0x08), year = cmos_read(0x09);
    u8 b = cmos_read(0x0B);
    int h, min, sec, ds;
    char lbl[8];
    if (!(b & 0x04)) {
        day = from_bcd(day); mon = from_bcd(mon); year = from_bcd(year);
    }
    local_time(&h, &min, &sec, &ds);
    while (ds > 0) {
        day++;
        if (day > days_in_month(mon, year)) {
            day = 1;
            mon++;
            if (mon > 12) {
                mon = 1;
                year++;
            }
        }
        ds--;
    }
    while (ds < 0) {
        if (day > 1) {
            day--;
        } else {
            mon = mon ? (u8)(mon - 1) : 12;
            day = days_in_month(mon, year);
            if (mon == 12)
                year--;
        }
        ds++;
    }
    puts("20");
    print2(year);
    putc('-');
    print2(mon);
    putc('-');
    print2(day);
    putc(' ');
    print2((u32)h);
    putc(':');
    print2((u32)min);
    putc(':');
    print2((u32)sec);
    puts(" UTC");
    tz_label(lbl, 8);
    puts(lbl);
    putc(' ');
    puts(cfg_city);
    putc('\n');
}


static u32 parse_num(const char *s)
{
    u32 v = 0;
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (u32)(*s - '0');
        s++;
    }
    return v;
}

static u32 read_time_secs(void)
{
    u8 h = cmos_read(0x04), m = cmos_read(0x02), sec = cmos_read(0x00);
    u8 b = cmos_read(0x0B);
    if (!(b & 0x04)) {
        h = from_bcd(h);
        m = from_bcd(m);
        sec = from_bcd(sec);
    }
    return (u32)h * 3600 + (u32)m * 60 + sec;
}

static int str_less(const char *a, const char *b)
{
    while (*a && *a != '\n' && *b && *b != '\n') {
        if (*a != *b)
            return (unsigned char)*a < (unsigned char)*b;
        a++;
        b++;
    }
    return (*a == 0 || *a == '\n') && !(*b == 0 || *b == '\n');
}

static void tree_walk(int dir, int depth)
{
    int i, k;
    for (i = 1; i < FS_MAX; i++) {
        if (!fs[i].used || fs[i].parent != dir)
            continue;
        for (k = 0; k < depth; k++)
            puts("  ");
        puts(fs[i].name);
        if (fs[i].is_dir)
            putc('/');
        putc('\n');
        if (fs[i].is_dir && depth < 4)
            tree_walk(i, depth + 1);
    }
}

static void find_walk(int dir, const char *needle, int depth)
{
    int i, k;
    for (i = 1; i < FS_MAX; i++) {
        if (!fs[i].used || fs[i].parent != dir)
            continue;
        if (str_contains(fs[i].name, needle)) {
            for (k = 0; k < depth; k++)
                puts("  ");
            puts(fs[i].name);
            if (fs[i].is_dir)
                putc('/');
            putc('\n');
        }
        if (fs[i].is_dir && depth < 4)
            find_walk(i, needle, depth + 1);
    }
}

static void cmd_stat(const char *name)
{
    int idx = fs_find(cwd, name);
    if (idx <= 0) {
        puts("stat: no such entry\n");
        return;
    }
    puts("name: ");
    puts(fs[idx].name);
    puts("\ntype: ");
    puts(fs[idx].is_dir ? "directory" : "file");
    puts("\nsize: ");
    putu(fs[idx].size);
    puts(" bytes\n");
}

static void cmd_sort(const char *name)
{
    int idx = fs_file_index(name);
    int offs[64], n = 0, i, j, off = 0;
    if (idx < 0)
        return;
    while (fs[idx].data[off] && n < 64) {
        offs[n++] = off;
        while (fs[idx].data[off] && fs[idx].data[off] != '\n')
            off++;
        if (fs[idx].data[off] == '\n')
            off++;
    }
    for (i = 0; i < n; i++)
        for (j = 0; j + 1 < n - i; j++)
            if (str_less(fs[idx].data + offs[j + 1], fs[idx].data + offs[j])) {
                int t = offs[j];
                offs[j] = offs[j + 1];
                offs[j + 1] = t;
            }
    for (i = 0; i < n; i++) {
        const char *p = fs[idx].data + offs[i];
        while (*p && *p != '\n')
            putc(*p++);
        putc('\n');
    }
}

static void cmd_rev(const char *name)
{
    int idx = fs_file_index(name);
    char buf[FS_DATA];
    int pos = 0, len, i;
    if (idx < 0)
        return;
    while (line_copy(fs[idx].data, &pos, buf, FS_DATA)) {
        len = 0;
        while (buf[len])
            len++;
        for (i = len - 1; i >= 0; i--)
            putc(buf[i]);
        putc('\n');
    }
}

static void cmd_hex(const char *name)
{
    int idx = fs_file_index(name);
    u32 i, lim;
    static const char hx[] = "0123456789abcdef";
    if (idx < 0)
        return;
    lim = fs[idx].size < 64 ? fs[idx].size : 64;
    for (i = 0; i < lim; i++) {
        u8 b = (u8)fs[idx].data[i];
        putc(hx[b >> 4]);
        putc(hx[b & 15]);
        putc(' ');
        if ((i + 1) % 16 == 0)
            putc('\n');
    }
    putc('\n');
}

static void cmd_seq(const char *arg)
{
    u32 n = parse_num(arg), i;
    if (n > 200)
        n = 200;
    for (i = 1; i <= n; i++) {
        putu(i);
        putc('\n');
    }
}

static void cmd_uptime(void)
{
    u32 now = read_time_secs();
    u32 diff = now >= boot_sec ? now - boot_sec : now + 86400 - boot_sec;
    puts("up ");
    putu(diff / 60);
    puts(" min ");
    putu(diff % 60);
    puts(" sec\n");
}

static void cmd_sleep(const char *arg)
{
    u32 n = parse_num(arg);
    u32 target;
    if (!n)
        return;
    if (n > 10)
        n = 10;
    target = (read_time_secs() + n) % 86400;
    while (read_time_secs() != target)
        ;
}

static const char *const known_cmds[] = {
    "help", "about", "os", "gui", "install", "version", "clear", "reboot", "halt",
    "look", "ls", "dir", "go", "cd", "where", "pwd", "newdir", "mkdir",
    "newfile", "touch", "show", "cat", "say", "echo", "del", "rm",
    "copy", "cp", "move", "mv", "dropdir", "rmdir", "rename", "ren",
    "append", "top", "head", "bottom", "tail", "count", "wc",
    "findtext", "grep", "find", "tree", "sort", "rev", "hex", "seq",
    "stat", "du", "clock", "date", "uptime", "vars", "env", "host",
    "hostname", "me", "id", "ok", "true", "nope", "false", "mem",
    "free", "sysinfo", "uname", "who", "whoami", "history", "which",
    "sleep", "user", "userspace", "exit", "poweroff",
    "disk", "memmap", "tz", "timezone", "fat", "fls", "fcat", "fput", "net", 0
};

static void cmd_which(const char *name)
{
    int i;
    for (i = 0; known_cmds[i]; i++) {
        if (streq(known_cmds[i], name)) {
            puts(name);
            puts(": built-in\n");
            return;
        }
    }
    puts("which: not found\n");
}

static int console_readline(char *buf, int max)
{
    int n = 0;
    for (;;) {
        char c = kbd_getc();
        if (c == '\n' || c == '\r') {
            putc('\n');
            buf[n] = 0;
            return n;
        }
        if (c == '\b') {
            if (n) {
                n--;
                putc('\b');
            }
            continue;
        }
        if (c >= ' ' && c < 127 && n < max - 1) {
            buf[n++] = c;
            putc(c);
        }
    }
}

static void show_settings(void)
{
    char lbl[8];
    tz_label(lbl, 8);
    puts("  режим: ");
    puts(cfg_mode ? "графический" : "терминальный");
    puts("\n  город: ");
    puts(cfg_city);
    puts("\n  UTC:   ");
    puts(lbl);
    puts(" (");
    putu((u32)(tz_offset_min < 0 ? -tz_offset_min : tz_offset_min));
    puts(tz_offset_min < 0 ? " мин назад)\n" : " мин)\n");
    puts("  конфиг: /");
    puts(CFG_FILE);
    puts(cfg_installed ? " (установлено)\n" : " (по умолчанию)\n");
}

static void print_cities(void)
{
    int i;
    for (i = 0; i < TZ_CITY_COUNT; i++) {
        char lbl[8];
        int saved = tz_offset_min;
        tz_offset_min = tz_cities[i].offset;
        tz_label(lbl, 8);
        tz_offset_min = saved;
        puts("  ");
        putu((u32)(i + 1));
        puts(") ");
        puts(tz_cities[i].name);
        puts("  UTC");
        puts(lbl);
        putc('\n');
    }
}

static void installer(void)
{
    char buf[32];
    int choice;

    puts("\n=== Установка KotOS " KOTOS_VERSION " ===\n");
    puts("Режим запуска:\n  1) терминал\n  2) графический интерфейс\n");
    puts("Выбор [1/2]: ");
    console_readline(buf, sizeof(buf));
    cfg_mode = (buf[0] == '2') ? 1 : 0;

    puts("\nГород (часовой пояс):\n");
    print_cities();
    puts("Номер города [1-");
    putu((u32)TZ_CITY_COUNT);
    puts("], Enter — Москва, 0 — ввести UTC вручную: ");
    console_readline(buf, sizeof(buf));
    choice = (int)parse_num(buf);
    if (choice >= 1 && choice <= TZ_CITY_COUNT) {
        tz_offset_min = tz_cities[choice - 1].offset;
        str_copy(cfg_city, tz_cities[choice - 1].name, CFG_CITY_MAX);
    } else if (choice == 0 && buf[0] == '0') {
        int v;
        puts("Смещение UTC в минутах, например 180 или -300: ");
        console_readline(buf, sizeof(buf));
        if (cfg_skip_digits(buf, &v) && v >= -720 && v <= 840) {
            tz_offset_min = v;
            str_copy(cfg_city, "UTC вручную", CFG_CITY_MAX);
        } else {
            puts("Некорректное значение, оставляю текущее.\n");
        }
    }

    puts("\nПроверьте настройки:\n");
    show_settings();
    puts("Записать и продолжить? [Y/n]: ");
    console_readline(buf, sizeof(buf));
    if (buf[0] == 'n' || buf[0] == 'N') {
        puts("Установка отменена, настройки не изменены.\n");
        return;
    }
    cfg_installed = 1;
    config_save();
    puts("\nГотово. Настройки сохранены в RAMFS (/");
    puts(CFG_FILE);
    puts(").\n");
    puts("Они действуют до перезагрузки: диск пока только читается.\n");
    if (cfg_mode) {
        puts("Запускаю графический интерфейс...\n");
        gui_start();
    } else {
        puts("Дальше — терминал. Команда gui запустит графику вручную.\n");
    }
}

static void cmd_tz(const char *arg)
{
    int i, v;
    while (*arg == ' ')
        arg++;
    if (!*arg) {
        show_settings();
        return;
    }
    if (*arg == '+' || *arg == '-' || (*arg >= '0' && *arg <= '9')) {
        const char *p;
        int sign = 1, h = 0, m = 0;
        p = arg;
        if (*p == '-') {
            sign = -1;
            p++;
        } else if (*p == '+') {
            p++;
        }
        if (*p < '0' || *p > '9') {
            puts("tz: формат +HH:MM или +HH\n");
            return;
        }
        h = (int)parse_num(p);
        while (*p >= '0' && *p <= '9')
            p++;
        if (*p == ':')
            m = (int)parse_num(p + 1);
        v = sign * (h * 60 + m);
    } else {
        for (i = 0; i < TZ_CITY_COUNT; i++) {
            if (streq(tz_cities[i].name, arg)) {
                v = tz_cities[i].offset;
                str_copy(cfg_city, tz_cities[i].name, CFG_CITY_MAX);
                tz_offset_min = v;
                config_save();
                show_settings();
                return;
            }
        }
        puts("tz: неизвестный город\n");
        return;
    }
    if (v < -720 || v > 840) {
        puts("tz: смещение вне диапазона -12:00..+14:00\n");
        return;
    }
    tz_offset_min = v;
    str_copy(cfg_city, "UTC вручную", CFG_CITY_MAX);
    config_save();
    show_settings();
}

static void gui_start(void)
{
    if (gui_running) {
        puts("GUI уже запущен\n");
        return;
    }
    if (gfx_init()) {
        gui_installed = 1;
        gui_run();
    } else {
        puts("VBE недоступен, GUI не запустить\n");
    }
}


static void put_hex2(u8 v)
{
    static const char hx[] = "0123456789abcdef";
    putc(hx[v >> 4]);
    putc(hx[v & 15]);
}


static int net_verbose;

void net_trace(const char *s)
{
    if (net_verbose)
        puts(s);
}

void net_trace_u32(u32 v)
{
    if (!net_verbose)
        return;
    putu(v);
    putc('\n');
}

static void cmd_netdebug(void)
{
    net_verbose = !net_verbose;
    puts(net_verbose ? "netdebug: вкл\n" : "netdebug: выкл\n");
}

static void cmd_net(void)
{
    u8 m[6];
    int i, ok;
    puts("net: init...\n");
    if (!net_init()) {
        puts("Сеть: нет\n");
        puts("Адаптер не найден (RTL8139)\n");
        return;
    }
    puts("Сеть: ");
    puts(net_driver_name());
    putc('\n');
    net_mac(m);
    puts("MAC: ");
    for (i = 0; i < 6; i++) {
        put_hex2(m[i]);
        if (i < 5) putc(':');
    }
    putc('\n');
    puts("IP:  10.0.2.15 (static)\n");
    puts("Шлюз 10.0.2.2: ");
    ok = net_arp_probe(NET_IP(10, 0, 2, 2), 1500);
    puts(ok ? "ARP ответил\n" : "нет ответа\n");
}


static int calc_err;
static int calc_sum(const char **p);

static void calc_skip(const char **p)
{
    while (**p == ' ')
        (*p)++;
}

static int calc_atom(const char **p)
{
    int v;

    calc_skip(p);
    if (**p == '(') {
        (*p)++;
        v = calc_sum(p);
        calc_skip(p);
        if (**p == ')')
            (*p)++;
        else
            calc_err = 1;
        return v;
    }
    if (**p == '-') {
        (*p)++;
        return -calc_atom(p);
    }
    if (**p == '+') {
        (*p)++;
        return calc_atom(p);
    }
    if (**p >= '0' && **p <= '9') {
        v = 0;
        while (**p >= '0' && **p <= '9') {
            v = v * 10 + (**p - '0');
            (*p)++;
        }
        return v;
    }
    calc_err = 1;
    return 0;
}

static int calc_mul(const char **p)
{
    int v = calc_atom(p);
    for (;;) {
        char c;
        calc_skip(p);
        c = **p;
        if (c == '*') {
            (*p)++;
            v *= calc_atom(p);
        } else if (c == '/') {
            int d;
            (*p)++;
            d = calc_atom(p);
            if (!d) {
                calc_err = 2;
                return 0;
            }
            v /= d;
        } else if (c == '%') {
            int d;
            (*p)++;
            d = calc_atom(p);
            if (!d) {
                calc_err = 2;
                return 0;
            }
            v %= d;
        } else {
            return v;
        }
    }
}

static int calc_sum(const char **p)
{
    int v = calc_mul(p);
    for (;;) {
        char c;
        calc_skip(p);
        c = **p;
        if (c == '+') {
            (*p)++;
            v += calc_mul(p);
        } else if (c == '-') {
            (*p)++;
            v -= calc_mul(p);
        } else {
            return v;
        }
    }
}

static int calc_eval(const char *s, int *ok)
{
    const char *p = s;
    int v;
    calc_err = 0;
    v = calc_sum(&p);
    calc_skip(&p);
    if (*p)
        calc_err = 1;
    *ok = calc_err ? 0 : 1;
    return v;
}

static void cmd_calc(const char *a0)
{
    const char *a = a0;
    int ok;
    int v;

    while (*a == ' ')
        a++;
    if (!*a) {
        puts("calc <выражение>, например: calc (2+3)*4\n");
        return;
    }
    v = calc_eval(a, &ok);
    if (!ok) {
        puts(calc_err == 2 ? "Деление на ноль\n" : "Ошибка в выражении\n");
        return;
    }
    if (v < 0) {
        putc('-');
        putu((u32)(-v));
    } else {
        putu((u32)v);
    }
    putc('\n');
}

static char bpage[4096];

static void cmd_bpage(void)
{
    u32 i;

    browser_fetch();
    puts("bpage: ");
    for (i = 0; i < 300 && bpage[i]; i++) {
        if (bpage[i] != '\r')
            putc(bpage[i]);
    }
    putc('\n');
}

static void put_ip(u32 ip)
{
    putu((ip >> 24) & 255); putc('.');
    putu((ip >> 16) & 255); putc('.');
    putu((ip >> 8) & 255); putc('.');
    putu(ip & 255);
}

static void cmd_dhcp(void)
{
    puts("dhcp...\n");
    if (!net_init()) {
        puts("Сеть: нет\n");
        return;
    }
    if (!net_dhcp()) {
        puts("DHCP: нет ответа\n");
        return;
    }
    puts("IP:  "); put_ip(net_local_ip()); putc('\n');
    puts("Маска: "); put_ip(net_mask()); putc('\n');
    puts("Шлюз:  "); put_ip(net_gw()); putc('\n');
}

static void cmd_wget(void)
{
    static u8 buf[512];
    u32 n, i;

    puts("wget 10.0.2.2:8000/ ...\n");
    if (!net_init()) {
        puts("Сеть: нет\n");
        return;
    }
    if (!net_arp_probe(NET_IP(10, 0, 2, 2), 2000)) {
        puts("ARP: нет ответа\n");
        return;
    }
    n = net_http_get(NET_IP(10, 0, 2, 2), 8000, "/", buf, (u32)sizeof buf - 1);
    if (!n) {
        puts("HTTP: нет ответа  tcp_in=");
        putu(net_dbg_tcp(0));
        puts(" parsed=");
        putu(net_dbg_tcp(1));
        puts(" syn=");
        putu(net_dbg_tcp(2));
        puts("\n");
        return;
    }
    buf[n] = 0;
    puts("HTTP: ");
    putu(n);
    puts(" байт\n");
    for (i = 0; i < n && i < 200; i++) {
        if (buf[i] != '\r')
            putc(buf[i]);
    }
    putc('\n');
}

static void cmd_disk(void)
{
    char model[41];
    u8 sec[512];
    u32 i, sectors;
    if (!ata_info(model, sizeof model, &sectors)) {
        puts("диск не найден\n");
        return;
    }
    puts("Модель: ");
    puts(model);
    putc('\n');
    puts("Секторов (LBA28): ");
    putu(sectors);
    putc('\n');
    if (!ata_read_sectors(0, 1, sec)) {
        puts("чтение сектора 0 не удалось\n");
        return;
    }
    puts("Сектор 0: ");
    for (i = 0; i < 16; i++) {
        put_hex2(sec[i]);
        putc(' ');
    }
    putc('\n');
    puts("ASCII:   ");
    for (i = 0; i < 16; i++) {
        u8 b = sec[i];
        putc((b >= 32 && b < 127) ? (char)b : '.');
    }
    putc('\n');
}

static int fat_mount(void)
{
    static int mounted;
    if (mounted)
        return 1;
    if (!fat32_init())
        return 0;
    mounted = 1;
    return 1;
}

static int name_eq_ci(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'a' && ca <= 'z')
            ca = (char)(ca - 'a' + 'A');
        if (cb >= 'a' && cb <= 'z')
            cb = (char)(cb - 'a' + 'A');
        if (ca != cb)
            return 0;
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static u32 fat_lookup(u32 dir, const char *name, fat32_entry_t *out)
{
    fat32_entry_t ents[32];
    int n = fat32_list_dir(dir, ents, 32), i;
    for (i = 0; i < n; i++) {
        if (name_eq_ci(ents[i].name, name)) {
            if (out)
                *out = ents[i];
            return ents[i].first_cluster;
        }
    }
    return 0;
}

/* Разбирает путь: cluster каталога-родителя и имя последнего элемента. */
static int fat_resolve(const char *path, u32 *dir_out, char *last, int last_len)
{
    u32 dir = fat32_root_cluster();
    char seg[FAT32_MAX_NAME];
    const char *p = path;

    while (*p == '/')
        p++;
    last[0] = 0;
    if (!*p) {
        *dir_out = dir;
        return 1;
    }
    for (;;) {
        int n = 0;
        while (*p && *p != '/') {
            if (n < FAT32_MAX_NAME - 1)
                seg[n++] = *p;
            p++;
        }
        seg[n] = 0;
        while (*p == '/')
            p++;
        if (!*p) {
            str_copy(last, seg, last_len);
            *dir_out = dir;
            return 1;
        }
        {
            fat32_entry_t e;
            u32 c = fat_lookup(dir, seg, &e);
            if (!c || !e.is_dir)
                return 0;
            dir = c;
        }
    }
}

static void cmd_fat(void)
{
    fat32_entry_t ents[16];
    int n;
    if (!fat_mount()) {
        puts("fat: раздел FAT32 не найден\n");
        return;
    }
    puts("FAT32 смонтирован, корневой кластер ");
    putu(fat32_root_cluster());
    putc('\n');
    n = fat32_list_dir(fat32_root_cluster(), ents, 16);
    puts("Записей в корне: ");
    putu((u32)n);
    putc('\n');
}

static void cmd_fls(const char *arg)
{
    u32 dir, cluster;
    char last[FAT32_MAX_NAME];
    fat32_entry_t ents[64];
    int n, i;
    if (!fat_mount()) {
        puts("fls: раздел FAT32 не найден\n");
        return;
    }
    if (!fat_resolve(arg[0] ? arg : "/", &dir, last, sizeof last)) {
        puts("fls: путь не найден\n");
        return;
    }
    cluster = dir;
    if (last[0]) {
        cluster = fat_lookup(dir, last, 0);
        if (!cluster) {
            puts("fls: каталог не найден\n");
            return;
        }
    }
    n = fat32_list_dir(cluster, ents, 64);
    for (i = 0; i < n; i++) {
        puts(ents[i].name);
        if (ents[i].is_dir)
            putc('/');
        else {
            puts("  ");
            putu(ents[i].size);
        }
        putc('\n');
    }
}

static void cmd_fcat(const char *arg)
{
    u32 dir, cluster;
    char last[FAT32_MAX_NAME];
    fat32_entry_t e;
    static u8 buf[4096];
    u32 n, i;
    if (!arg[0]) {
        puts("fcat: usage: fcat <файл>\n");
        return;
    }
    if (!fat_mount()) {
        puts("fcat: раздел FAT32 не найден\n");
        return;
    }
    if (!fat_resolve(arg, &dir, last, sizeof last) || !last[0]) {
        puts("fcat: путь не найден\n");
        return;
    }
    cluster = fat_lookup(dir, last, &e);
    if (!cluster || e.is_dir) {
        puts("fcat: файл не найден\n");
        return;
    }
    n = fat32_read_file(cluster, e.size, buf, sizeof buf - 1);
    buf[n] = 0;
    for (i = 0; i < n; i++)
        putc((buf[i] >= 32 || buf[i] == '\n' || buf[i] == '\t') ? (char)buf[i] : '.');
    if (n && buf[n - 1] != '\n')
        putc('\n');
}

static void cmd_fput(const char *arg)
{
    char path[FAT32_MAX_NAME * 2];
    char last[FAT32_MAX_NAME];
    const char *p = arg;
    u32 dir, len = 0;
    if (!take_token(&p, path, sizeof path) || !*p) {
        puts("fput: usage: fput <файл> <текст>\n");
        return;
    }
    while (*p == ' ')
        p++;
    if (!fat_mount()) {
        puts("fput: раздел FAT32 не найден\n");
        return;
    }
    if (!fat_resolve(path, &dir, last, sizeof last) || !last[0]) {
        puts("fput: путь не найден\n");
        return;
    }
    while (p[len])
        len++;
    if (fat32_write_file(dir, last, (const u8 *)p, len))
        puts("fput: записано\n");
    else
        puts("fput: не удалось записать\n");
}

static void fat_selftest(int do_write)
{
    fat32_entry_t ents[16];
    static u8 buf[256];
    int n, i;
    puts("[fat] монтирование: ");
    if (!fat32_init()) {
        puts("ошибка\n");
        return;
    }
    puts("ok, корень ");
    putu(fat32_root_cluster());
    putc('\n');
    n = fat32_list_dir(fat32_root_cluster(), ents, 16);
    puts("[fat] записей: ");
    putu((u32)n);
    putc('\n');
    for (i = 0; i < n; i++) {
        puts("  ");
        puts(ents[i].name);
        if (ents[i].is_dir) {
            putc('/');
        } else {
            puts("  ");
            putu(ents[i].size);
        }
        putc('\n');
    }
    for (i = 0; i < n; i++) {
        if (!ents[i].is_dir && ents[i].size) {
            u32 r = fat32_read_file(ents[i].first_cluster, ents[i].size, buf, sizeof buf - 1);
            buf[r] = 0;
            puts("[fat] читаю ");
            puts(ents[i].name);
            puts(": ");
            puts((char *)buf);
            putc('\n');
            break;
        }
    }
    if (do_write) {
        static const char wdata[] = "zapis iz KotOS\n";
        u32 r;
        puts("[fat] пишу WRITE.TXT: ");
        if (!fat32_write_file(fat32_root_cluster(), "WRITE.TXT",
                              (const u8 *)wdata, sizeof wdata - 1)) {
            puts("ошибка\n");
            return;
        }
        puts("ok\n");
        r = fat_lookup(fat32_root_cluster(), "WRITE.TXT", 0);
        if (!r) {
            puts("[fat] WRITE.TXT не виден после записи\n");
            return;
        }
        r = fat32_read_file(r, sizeof wdata - 1, buf, sizeof buf - 1);
        buf[r] = 0;
        puts("[fat] обратно: ");
        puts((char *)buf);
        putc('\n');
    }
}

static u32 mmap_total_kb(void)
{
    u32 addr, len, p, end, total = 0;
    if (!mb_info || !(*(volatile u32 *)mb_info & 0x40))
        return 0;
    len = *(volatile u32 *)(mb_info + 44);
    addr = *(volatile u32 *)(mb_info + 48);
    p = addr;
    end = addr + len;
    while (p + 24 <= end) {
        u32 size = *(volatile u32 *)p;
        u32 len_lo = *(volatile u32 *)(p + 12);
        u32 type = *(volatile u32 *)(p + 20);
        if (type == 1)
            total += len_lo >> 10;
        p += size + 4;
    }
    return total;
}

static void cmd_memmap(void)
{
    u32 addr, len, p, end;
    if (!mb_info || !(*(volatile u32 *)mb_info & 0x40)) {
        puts("карта памяти недоступна\n");
        return;
    }
    len = *(volatile u32 *)(mb_info + 44);
    addr = *(volatile u32 *)(mb_info + 48);
    p = addr;
    end = addr + len;
    while (p + 24 <= end) {
        u32 size = *(volatile u32 *)p;
        u32 base_lo = *(volatile u32 *)(p + 4);
        u32 len_lo = *(volatile u32 *)(p + 12);
        u32 type = *(volatile u32 *)(p + 20);
        if (!len_lo) {
            p += size + 4;
            continue;
        }
        puts("  база ");
        putu(base_lo >> 10);
        puts(" КБ, размер ");
        putu(len_lo >> 10);
        puts(" КБ — ");
        puts(type == 1 ? "доступно" : "зарезервировано");
        putc('\n');
        p += size + 4;
    }
    puts("Итого доступно: ");
    putu(mmap_total_kb() / 1024);
    puts(" МБ\n");
}

static void run_command(const char *cmd)
{
    char verb[24], arg1[FS_NAME], arg2[FS_NAME];
    const char *arg, *p;
    int i = 0, n = 0;

    while (cmd[i] == ' ')
        i++;
    while (cmd[i] && cmd[i] != ' ' && n < 23)
        verb[n++] = cmd[i++];
    verb[n] = 0;
    while (cmd[i] == ' ')
        i++;
    arg = cmd + i;
    if (!*verb)
        return;

    if (streq(verb, "help")) {
        puts("Файлы: look go where newdir newfile show say del copy move dropdir\n");
        puts("       rename append\n");
        puts("Текст: top bottom count findtext sort rev hex seq find tree\n");
        puts("Система: clock uptime vars host me ok nope mem sysinfo who\n");
        puts("         which stat du history sleep user exit\n");
        puts("Прочее: os gui install version clear reboot halt\n");
        puts("Установка: install <gui|list>\n");
        puts("Диск/память: disk, memmap\n");
        puts("FAT32: fat, fls, fcat, fput\n");
        puts("Сеть: net\n");
    } else if (streq(verb, "about")) {
        puts("KotOS — реальная ОС с собственным ядром, без Linux.\n");
    } else if (streq(verb, "os")) {
        splash();
    } else if (streq(verb, "gui")) {
        gui_start();
    } else if (streq(verb, "install")) {
        char sub[FS_NAME];
        const char *ap = arg;
        int have = take_token(&ap, sub, FS_NAME);
        if (!have) {
            installer();
        } else if (streq(sub, "list") || streq(sub, "status")) {
            puts("Компоненты:\n  gui  [");
            puts(gui_installed ? "установлен" : "не установлен");
            puts("]\nНастройки:\n");
            show_settings();
        } else if (streq(sub, "gui")) {
            cfg_mode = 1;
            cfg_installed = 1;
            config_save();
            gui_start();
        } else if (streq(sub, "text")) {
            cfg_mode = 0;
            cfg_installed = 1;
            config_save();
            puts("Режим запуска: терминал\n");
        } else if (streq(sub, "reset")) {
            cfg_mode = 0;
            cfg_installed = 0;
            tz_offset_min = 180;
            str_copy(cfg_city, "Москва", CFG_CITY_MAX);
            config_save();
            puts("Настройки сброшены.\n");
        } else {
            puts("Неизвестный компонент: ");
            puts(sub);
            putc('\n');
            puts("Использование: install [gui|text|list|status|reset]\n");
        }
    } else if (streq(verb, "tz") || streq(verb, "timezone")) {
        cmd_tz(arg);
    } else if (streq(verb, "version")) {
        puts("KotOS " KOTOS_VERSION ", собственное ядро (x86, Multiboot), сборка " __DATE__ "\n");
    } else if (streq(verb, "clear")) {
        vga_clear();
    } else if (streq(verb, "reboot")) {
        puts("Перезагрузка...\n");
        reboot();
    } else if (streq(verb, "halt")) {
        puts("Остановлено.\n");
        for (;;)
            __asm__ volatile("cli; hlt");
    } else if (streq(verb, "look") || streq(verb, "ls") || streq(verb, "dir")) {
        fs_ls();
    } else if (streq(verb, "go") || streq(verb, "cd")) {
        fs_cd(arg);
    } else if (streq(verb, "where") || streq(verb, "pwd")) {
        fs_pwd();
    } else if (streq(verb, "newdir") || streq(verb, "mkdir")) {
        if (!*arg || fs_create(cwd, arg, 1) < 0)
            puts("newdir: cannot create directory\n");
    } else if (streq(verb, "newfile") || streq(verb, "touch")) {
        if (!*arg)
            puts("newfile: missing name\n");
        else if (fs_find(cwd, arg) < 0 && fs_create(cwd, arg, 0) < 0)
            puts("newfile: cannot create file\n");
    } else if (streq(verb, "show") || streq(verb, "cat")) {
        if (!*arg)
            puts("show: missing name\n");
        else
            fs_cat(arg);
    } else if (streq(verb, "del") || streq(verb, "rm")) {
        if (!*arg)
            puts("del: missing name\n");
        else
            fs_remove(cwd, arg);
    } else if (streq(verb, "dropdir") || streq(verb, "rmdir")) {
        int idx = fs_find(cwd, arg);
        if (idx <= 0 || !fs[idx].is_dir)
            puts("dropdir: no such directory\n");
        else if (fs_has_children(idx))
            puts("dropdir: directory not empty\n");
        else
            fs[idx].used = 0;
    } else if (streq(verb, "copy") || streq(verb, "cp")) {
        p = arg;
        if (!take_token(&p, arg1, FS_NAME) || !take_token(&p, arg2, FS_NAME))
            puts("copy: usage: copy <src> <dst>\n");
        else
            fs_copy_file(arg1, arg2);
    } else if (streq(verb, "move") || streq(verb, "mv")) {
        p = arg;
        if (!take_token(&p, arg1, FS_NAME) || !take_token(&p, arg2, FS_NAME))
            puts("move: usage: move <src> <dst>\n");
        else
            fs_move_file(arg1, arg2);
    } else if (streq(verb, "top") || streq(verb, "head")) {
        cmd_head(arg);
    } else if (streq(verb, "bottom") || streq(verb, "tail")) {
        cmd_tail(arg);
    } else if (streq(verb, "count") || streq(verb, "wc")) {
        cmd_count(arg);
    } else if (streq(verb, "findtext") || streq(verb, "grep")) {
        p = arg;
        if (!take_token(&p, arg1, FS_DATA) || !take_token(&p, arg2, FS_NAME))
            puts("findtext: usage: findtext <text> <file>\n");
        else
            cmd_grep(arg1, arg2);
    } else if (streq(verb, "say") || streq(verb, "echo")) {
        const char *gt = arg;
        int append = 0;
        while (*gt) {
            if (gt[0] == '>' && gt[1] == '>') {
                append = 1;
                break;
            }
            if (gt[0] == '>')
                break;
            gt++;
        }
        if (*gt == '>') {
            char text[FS_DATA], fname[FS_NAME];
            int t = 0, f = 0;
            const char *q = arg;
            const char *stop = gt;
            while (q < stop) {
                if (!(*q == ' ' && t == 0) && t < FS_DATA - 1)
                    text[t++] = *q;
                q++;
            }
            while (t > 0 && text[t - 1] == ' ')
                t--;
            text[t] = 0;
            q = gt + (append ? 2 : 1);
            while (*q == ' ')
                q++;
            while (*q && *q != ' ' && f < FS_NAME - 1)
                fname[f++] = *q++;
            fname[f] = 0;
            if (!f)
                puts("say: missing file name\n");
            else if (append)
                fs_append_file(fname, text);
            else
                fs_write(fname, text);
        } else {
            puts(arg);
            putc('\n');
        }
    } else if (streq(verb, "clock") || streq(verb, "date")) {
        cmd_clock();
    } else if (streq(verb, "vars") || streq(verb, "env")) {
        puts("HOME=/root\nPATH=/bin\nSHELL=/bin/sh\nTERM=linux\n");
    } else if (streq(verb, "host") || streq(verb, "hostname")) {
        puts("kotos\n");
    } else if (streq(verb, "me") || streq(verb, "id")) {
        puts("uid=0(root) gid=0(root)\n");
    } else if (streq(verb, "ok") || streq(verb, "true")) {
        return;
    } else if (streq(verb, "nope") || streq(verb, "false")) {
        return;
    } else if (streq(verb, "mem") || streq(verb, "free")) {
        u32 total = mmap_total_kb();
        puts("Memory: ");
        putu(total ? total : 1024 + mem_upper_kb);
        puts(" KB total (");
        puts(total ? "mmap" : "mem_upper");
        puts(")\n");
    } else if (streq(verb, "sysinfo") || streq(verb, "uname")) {
        puts("KotOS 2.1 i386 Multiboot\n");
    } else if (streq(verb, "who") || streq(verb, "whoami")) {
        puts("root\n");
    } else if (streq(verb, "rename") || streq(verb, "ren")) {
        p = arg;
        if (!take_token(&p, arg1, FS_NAME) || !take_token(&p, arg2, FS_NAME)) {
            puts("rename: usage: rename <src> <dst>\n");
        } else {
            int si = fs_find(cwd, arg1);
            if (si <= 0 || fs_find(cwd, arg2) >= 0)
                puts("rename: cannot rename\n");
            else
                str_copy(fs[si].name, arg2, FS_NAME);
        }
    } else if (streq(verb, "append") || streq(verb, "app")) {
        p = arg;
        if (!take_token(&p, arg1, FS_NAME) || !*p)
            puts("append: usage: append <file> <text>\n");
        else {
            while (*p == ' ')
                p++;
            fs_append_file(arg1, p);
        }
    } else if (streq(verb, "stat") || streq(verb, "info")) {
        cmd_stat(arg);
    } else if (streq(verb, "du") || streq(verb, "size")) {
        int idx = fs_find(cwd, arg);
        if (idx <= 0) {
            puts("du: no such entry\n");
        } else {
            putu(fs[idx].size);
            puts(" bytes\n");
        }
    } else if (streq(verb, "tree")) {
        puts("./\n");
        tree_walk(cwd, 1);
    } else if (streq(verb, "find")) {
        find_walk(cwd, arg, 0);
    } else if (streq(verb, "sort")) {
        cmd_sort(arg);
    } else if (streq(verb, "rev")) {
        cmd_rev(arg);
    } else if (streq(verb, "hex")) {
        cmd_hex(arg);
    } else if (streq(verb, "seq")) {
        cmd_seq(arg);
    } else if (streq(verb, "uptime")) {
        cmd_uptime();
    } else if (streq(verb, "history")) {
        int start = hist_n > 8 ? hist_n - 8 : 0, h;
        for (h = start; h < hist_n; h++) {
            puts(hist[h % 8]);
            putc('\n');
        }
    } else if (streq(verb, "which")) {
        cmd_which(arg);
    } else if (streq(verb, "sleep")) {
        cmd_sleep(arg);
    } else if (streq(verb, "fat")) {
        cmd_fat();
    } else if (streq(verb, "fls")) {
        cmd_fls(arg);
    } else if (streq(verb, "fcat")) {
        cmd_fcat(arg);
    } else if (streq(verb, "fput")) {
        cmd_fput(arg);
    } else if (streq(verb, "net")) {
        cmd_net();
    } else if (streq(verb, "wget")) {
        cmd_wget();
    } else if (streq(verb, "bpage")) {
        cmd_bpage();
    } else if (streq(verb, "netdebug")) {
        cmd_netdebug();
    } else if (streq(verb, "dhcp")) {
        cmd_dhcp();
    } else if (streq(verb, "calc")) {
        cmd_calc(arg);
    } else if (streq(verb, "disk")) {
        cmd_disk();
    } else if (streq(verb, "memmap")) {
        cmd_memmap();
    } else if (streq(verb, "user") || streq(verb, "userspace") || streq(verb, "ring3")) {
        run_user();
    } else if (streq(verb, "exit") || streq(verb, "poweroff")) {
        puts("Bye.\n");
        for (;;)
            __asm__ volatile("cli; hlt");
    } else {
        puts("Неизвестная команда: ");
        puts(verb);
        putc('\n');
    }
}
static void shell(void)
{
    for (;;) {
        char c = kbd_getc();
        if (c == '\n') {
            putc('\n');
            line[line_len] = 0;
            run_command(line);
            if (line[0]) {
                str_copy(hist[hist_n % 8], line, 64);
                hist_n++;
            }
            line_len = 0;
            prompt();
        } else if (c == '\b') {
            if (line_len) {
                line_len--;
                putc('\b');
            }
        } else if (c >= ' ' && c < 127 && line_len < 127) {
            line[line_len++] = c;
            putc(c);
        }
    }
}


static void puthex(u32 v);

static inline void outw(u16 port, u16 val)
{
    __asm__ volatile("outw %0, %1" : : "a"(val), "Nd"(port));
}

static inline void outl(u16 port, u32 val)
{
    __asm__ volatile("outl %0, %1" : : "a"(val), "Nd"(port));
}

static inline u32 inl(u16 port)
{
    u32 r;
    __asm__ volatile("inl %1, %0" : "=a"(r) : "Nd"(port));
    return r;
}

static inline u16 inw(u16 port)
{
    u16 r;
    __asm__ volatile("inw %1, %0" : "=a"(r) : "Nd"(port));
    return r;
}

#define VBE_IDX 0x1CE
#define VBE_DAT 0x1CF

static void vbe_w(u16 idx, u16 val)
{
    outw(VBE_IDX, idx);
    outw(VBE_DAT, val);
}

static u16 vbe_r(u16 idx)
{
    outw(VBE_IDX, idx);
    return inw(VBE_DAT);
}

static u32 *fb;
static u32 fb_w, fb_h, fb_pitch;
static u32 fb_addr;

static u32 pci_read32(u8 bus, u8 dev, u8 fn, u8 off)
{
    outl(0xCF8, 0x80000000u | ((u32)bus << 16) | ((u32)dev << 11) |
                     ((u32)fn << 8) | (off & 0xFC));
    return inl(0xCFC);
}

static void pci_write32(u8 bus, u8 dev, u8 fn, u8 off, u32 val)
{
    outl(0xCF8, 0x80000000u | ((u32)bus << 16) | ((u32)dev << 11) |
                     ((u32)fn << 8) | (off & 0xFC));
    outl(0xCFC, val);
}

static u32 pci_find_vga_lfb(void)
{
    u8 dev;
    for (dev = 0; dev < 32; dev++) {
        u32 id = pci_read32(0, dev, 0, 0x00);
        u16 vendor = (u16)(id & 0xFFFF);
        u16 device = (u16)(id >> 16);
        if (vendor == 0x1234 && (device == 0x1111 || device == 0x1112)) {
            u32 cmd = pci_read32(0, dev, 0, 0x04);
            pci_write32(0, dev, 0, 0x04, cmd | 0x2 | 0x4);
            return pci_read32(0, dev, 0, 0x10) & 0xFFFFFFF0u;
        }
    }
    return 0;
}

void paging_map_mmio(u32 addr);

static int gfx_mb_init(void)
{
    volatile u32 *m = (volatile u32 *)mb_info;
    u32 addr, pitch, w, h, bpp, type;
    if (!m || !(m[0] & (1u << 12)))
        return 0;
    addr = m[22];
    pitch = m[24];
    w = m[25];
    h = m[26];
    bpp = m[27];
    type = m[28];
    if (type != 1 || bpp != 32 || !addr || w < 640 || h < 480 || pitch < w * 4)
        return 0;
    paging_map_mmio(addr);
    fb = (u32 *)addr;
    fb_addr = addr;
    fb_w = w;
    fb_h = h;
    fb_pitch = pitch;
    return 1;
}

static int gfx_init(void)
{
    u32 bar;
    u16 id;
    if (gfx_mb_init())
        return 1;
    id = vbe_r(0);
    if ((id & 0xFFF0) != 0xB0C0)
        return 0;
    bar = pci_find_vga_lfb();
    puts("VGA BAR0: ");
    puthex(bar);
    putc('\n');
    if (!bar)
        bar = 0xE0000000u;
    vbe_w(4, 0);
    vbe_w(1, 1024);
    vbe_w(2, 768);
    vbe_w(3, 32);
    vbe_w(4, 0x41);
    fb = (u32 *)bar;
    fb_addr = bar;
    fb_w = 1024;
    fb_h = 768;
    fb_pitch = 1024 * 4;
    return 1;
}

static int dmg_on, dmg_x0, dmg_y0, dmg_x1, dmg_y1;

static void dmg_set(int x, int y, int w, int h)
{
    dmg_on = 1;
    dmg_x0 = x < 0 ? 0 : x;
    dmg_y0 = y < 0 ? 0 : y;
    dmg_x1 = (x + w) > (int)fb_w ? (int)fb_w : x + w;
    dmg_y1 = (y + h) > (int)fb_h ? (int)fb_h : y + h;
}

static void dmg_all(void)
{
    dmg_on = 0;
}

static void px(u32 x, u32 y, u32 c)
{
    if (x >= fb_w || y >= fb_h)
        return;
    if (dmg_on && ((int)x < dmg_x0 || (int)y < dmg_y0 ||
                   (int)x >= dmg_x1 || (int)y >= dmg_y1))
        return;
    fb[(y * fb_pitch + x * 4) / 4] = c;
}

static void rect(u32 x, u32 y, u32 w, u32 h, u32 c)
{
    u32 i, j;
    for (j = 0; j < h; j++)
        for (i = 0; i < w; i++)
            px(x + i, y + j, c);
}

static void frame(u32 x, u32 y, u32 w, u32 h, u32 c, u32 t)
{
    rect(x, y, w, t, c);
    rect(x, y + h - t, w, t, c);
    rect(x, y, t, h, c);
    rect(x + w - t, y, t, h, c);
}


#define CON_MAX_ROWS 48
#define CON_MAX_COLS 128

static struct {
    u32 ox, oy, cols, rows, cx, cy, fg, bg;
    u8 buf[CON_MAX_ROWS][CON_MAX_COLS];
} con;

static void draw_glyph(u32 x, u32 y, u8 code, u32 fg, u32 bg)
{
    u32 r, b;
    if (x + 8 <= fb_w && y + 16 <= fb_h) {
        for (r = 0; r < 16; r++) {
            u8 bits = font866[(u32)code * 16 + r];
            u32 *p = (u32 *)((u8 *)fb + (y + r) * fb_pitch) + x;
            for (b = 0; b < 8; b++)
                p[b] = (bits & (0x80 >> b)) ? fg : bg;
        }
        return;
    }
    for (r = 0; r < 16; r++) {
        u8 bits = font866[(u32)code * 16 + r];
        for (b = 0; b < 8; b++)
            px(x + b, y + r, (bits & (0x80 >> b)) ? fg : bg);
    }
}

static void con_draw_cell(u32 cx, u32 cy, u8 ch)
{
    draw_glyph(con.ox + cx * 8, con.oy + cy * 16, ch, con.fg, con.bg);
}

static void con_redraw(void)
{
    u32 x, y;
    for (y = 0; y < con.rows; y++)
        for (x = 0; x < con.cols; x++)
            con_draw_cell(x, y, con.buf[y][x]);
}

static void con_clear(void)
{
    u32 x, y;
    if (!con.cols || !con.rows)
        return;
    rect(con.ox, con.oy, con.cols * 8, con.rows * 16, con.bg);
    for (y = 0; y < con.rows; y++)
        for (x = 0; x < con.cols; x++)
            con.buf[y][x] = ' ';
    con.cx = 0;
    con.cy = 0;
}

static void con_scroll(void)
{
    u32 x, y;
    for (y = 0; y + 1 < con.rows; y++)
        for (x = 0; x < con.cols; x++)
            con.buf[y][x] = con.buf[y + 1][x];
    for (x = 0; x < con.cols; x++)
        con.buf[con.rows - 1][x] = ' ';
    con_redraw();
}

static void fb_console_putc(char c)
{
    u8 u = (u8)c;
    if (u == '\n') {
        con.cx = 0;
        con.cy++;
    } else if (u == '\r') {
        con.cx = 0;
    } else if (u == '\b') {
        if (con.cx) {
            con.cx--;
            con.buf[con.cy][con.cx] = ' ';
            con_draw_cell(con.cx, con.cy, ' ');
        }
        return;
    } else {
        con.buf[con.cy][con.cx] = u;
        con_draw_cell(con.cx, con.cy, u);
        con.cx++;
        if (con.cx >= con.cols) {
            con.cx = 0;
            con.cy++;
        }
    }
    if (con.cy >= con.rows) {
        con_scroll();
        con.cy = con.rows - 1;
    }
}

static void fb_console_clear(void)
{
    con_clear();
}

static void console_setup(u32 ox, u32 oy, u32 cols, u32 rows)
{
    con.ox = ox;
    con.oy = oy;
    con.cols = cols;
    con.rows = rows;
    con.fg = 0xE6EDF3;
    con.bg = 0x0B0F14;
    con_clear();
}

static void draw_text(u32 x, u32 y, const char *s, u32 fg, u32 bg)
{
    u32 i = 0;
    while (*s) {
        int cp = utf8_cp(&s);
        u8 code = (cp < 0x80) ? (u8)cp : cp866_of((u32)cp);
        draw_glyph(x + i * 8, y, code, fg, bg);
        i++;
    }
}

static void desktop(void)
{
    u32 x, y;
    for (y = 0; y < fb_h; y++) {
        u32 k = y * 255 / fb_h;
        u32 c = 0x000000 | ((8 + k / 6) << 16) | ((12 + k / 4) << 8) | (24 + k / 3);
        for (x = 0; x < fb_w; x++)
            px(x, y, c);
    }
    rect(0, 0, fb_w, 36, 0x141C26);
    rect(0, 36, fb_w, 1, 0x2A3A4A);
    rect(16, 8, 20, 20, 0x22D3EE);
    rect(46, 8, 20, 20, 0x4ADE80);
    rect(fb_w - 150, 8, 130, 20, 0x1E2A36);

    rect(160, 130, 560, 380, 0x0E141B);
    frame(160, 130, 560, 380, 0x2A3A4A, 2);
    rect(160, 130, 560, 34, 0x2563EB);
    rect(672, 138, 12, 12, 0xF87171);
    rect(690, 138, 12, 12, 0xFBBF24);
    rect(708, 138, 12, 12, 0x4ADE80);

    rect(180, 190, 520, 14, 0x1F2A37);
    rect(180, 216, 300, 10, 0x18222E);
    rect(180, 240, 420, 10, 0x18222E);
    rect(180, 264, 360, 10, 0x18222E);
    rect(180, 300, 240, 28, 0x2563EB);
    rect(180, 350, 200, 120, 0x101820);
    frame(180, 350, 200, 120, 0x2A3A4A, 1);
    rect(400, 350, 300, 120, 0x101820);
    frame(400, 350, 300, 120, 0x2A3A4A, 1);
}

static const unsigned char cursor_bmp[19][12] = {
    {1,0,0,0,0,0,0,0,0,0,0,0},
    {1,1,0,0,0,0,0,0,0,0,0,0},
    {1,0,1,0,0,0,0,0,0,0,0,0},
    {1,0,0,1,0,0,0,0,0,0,0,0},
    {1,0,0,0,1,0,0,0,0,0,0,0},
    {1,0,0,0,0,1,0,0,0,0,0,0},
    {1,0,0,0,0,0,1,0,0,0,0,0},
    {1,0,0,0,0,0,0,1,0,0,0,0},
    {1,0,0,0,0,0,0,0,1,0,0,0},
    {1,0,0,0,0,0,0,0,0,1,0,0},
    {1,0,0,0,0,0,0,0,0,0,1,0},
    {1,0,0,0,0,0,1,1,1,1,1,0},
    {1,0,0,0,1,0,1,0,0,0,0,0},
    {1,0,0,1,0,1,0,1,0,0,0,0},
    {1,0,1,0,0,1,0,1,0,0,0,0},
    {1,1,0,0,0,0,1,0,1,0,0,0},
    {1,0,0,0,0,0,1,0,1,0,0,0},
    {0,0,0,0,0,0,0,1,0,1,0,0},
    {0,0,0,0,0,0,0,1,0,1,0,0}
};

#define APP_TERM 0
#define APP_FILES 1
#define APP_BROWSER 2
#define APP_ABOUT 3
#define APP_CALC 4
#define APP_SETTINGS 5
#define APP_COUNT 6

static u32 UI_BG1 = 0x0A1020;
static u32 UI_BG2 = 0x151F38;
#define UI_PANEL 0x0E1626
#define UI_LINE 0x24304A
static u32 UI_ACCENT = 0x38BDF8;
static u32 UI_ACCENT2 = 0x8B5CF6;
#define UI_OK 0x34D399
#define UI_TEXT 0xE8EEF7
#define UI_MUTED 0x93A4BE
#define UI_WIN 0x101A2C
#define UI_TITLE 0x1B2740

typedef struct {
    int x, y, w, h;
    const char *title;
    int visible;
    int kind;
    int minimized;
    int maximized;
} kotwin;

static kotwin wins[APP_COUNT];
static int zorder[APP_COUNT] = {0, 1, 2, 3, 4, 5};
static int start_open;
static int menu_sel;

static fat32_entry_t fents[32];
static int fcount, fsel, fready;

static char bpath[64] = "start";
static int bscroll;

static char term_line[128];
static int term_len;
static int mouse_x = 512, mouse_y = 384;
static int mouse_dx, mouse_dy, mouse_buttons, mouse_cycle;
static u8 mouse_pkt[3];
static u32 cur_bg[20][13];
static int cur_saved;

static u32 px_get(u32 x, u32 y)
{
    if (x >= fb_w || y >= fb_h)
        return 0;
    return fb[(y * fb_pitch + x * 4) / 4];
}

static void cursor_draw(void)
{
    int j, i;
    for (j = 0; j < 20; j++)
        for (i = 0; i < 13; i++)
            cur_bg[j][i] = px_get((u32)(mouse_x + i - 1), (u32)(mouse_y + j - 1));
    for (j = 0; j < 19; j++)
        for (i = 0; i < 12; i++) {
            if (!cursor_bmp[j][i])
                continue;
            px((u32)(mouse_x + i - 1), (u32)(mouse_y + j - 1), 0x000000);
            px((u32)(mouse_x + i), (u32)(mouse_y + j), 0xFFFFFF);
        }
    cur_saved = 1;
}

static void cursor_erase(void)
{
    int j, i;
    if (!cur_saved)
        return;
    for (j = 0; j < 20; j++)
        for (i = 0; i < 13; i++)
            px((u32)(mouse_x + i - 1), (u32)(mouse_y + j - 1), cur_bg[j][i]);
    cur_saved = 0;
}

static void mouse_wait_write(void)
{
    int t = 100000;
    while (t-- > 0 && (inb(0x64) & 2))
        ;
}

static void mouse_wait_read(void)
{
    int t = 100000;
    while (t-- > 0 && !(inb(0x64) & 1))
        ;
}

static void mouse_init(void)
{
    u8 st;
    mouse_wait_write(); outb(0x64, 0xA8);
    mouse_wait_write(); outb(0x64, 0x20);
    mouse_wait_read();  st = inb(0x60);
    st |= 0x02;
    st &= (u8)~0x20;
    mouse_wait_write(); outb(0x64, 0x60);
    mouse_wait_write(); outb(0x60, st);
    mouse_wait_write(); outb(0x64, 0xD4);
    mouse_wait_write(); outb(0x60, 0xF4);
    {
        int guard = 1000;
        while (guard-- > 0 && (inb(0x64) & 1)) {
            u8 st = inb(0x64);
            if (!(st & 0x20))
                break;
            (void)inb(0x60);
        }
    }
    mouse_cycle = 0;
}

static int mouse_poll(void)
{
    u8 st, d;
    int dx, dy;
    if (!(inb(0x64) & 1))
        return 0;
    st = inb(0x64);
    if (!(st & 0x20))
        return 0;
    d = inb(0x60);
    if (mouse_cycle == 0 && !(d & 0x08))
        return 0;
    mouse_pkt[mouse_cycle++] = d;
    if (mouse_cycle < 3)
        return 0;
    mouse_cycle = 0;
    dx = mouse_pkt[1];
    dy = mouse_pkt[2];
    if (mouse_pkt[0] & 0x10)
        dx -= 256;
    if (mouse_pkt[0] & 0x20)
        dy -= 256;
    mouse_dx = dx;
    mouse_dy = dy;
    mouse_buttons = mouse_pkt[0] & 7;
    return 1;
}

static int clip_x0, clip_y0, clip_x1, clip_y1;

static void clip_reset(void)
{
    clip_x0 = 0;
    clip_y0 = 0;
    clip_x1 = (int)fb_w;
    clip_y1 = (int)fb_h;
}

static void win_rect(int i, int *x, int *y, int *w, int *h);

static int hit_window(int x, int y)
{
    int k, i;
    for (k = APP_COUNT - 1; k >= 0; k--) {
        i = zorder[k];
        if (!wins[i].visible || wins[i].minimized)
            continue;
        {
            int wx, wy, ww, wh;
            win_rect(i, &wx, &wy, &ww, &wh);
            if (x >= wx && x < wx + ww && y >= wy && y < wy + wh)
                return i;
        }
    }
    return -1;
}

static void focus(int i)
{
    int k, pos = -1;
    for (k = 0; k < APP_COUNT; k++)
        if (zorder[k] == i)
            pos = k;
    if (pos < 0 || pos == APP_COUNT - 1)
        return;
    for (k = pos; k + 1 < APP_COUNT; k++)
        zorder[k] = zorder[k + 1];
    zorder[APP_COUNT - 1] = i;
}

static u32 mix(u32 a, u32 b, u32 t)
{
    u32 ar = (a >> 16) & 255, ag = (a >> 8) & 255, ab = a & 255;
    u32 br = (b >> 16) & 255, bg = (b >> 8) & 255, bb = b & 255;
    u32 r = (ar * (255 - t) + br * t) / 255;
    u32 g = (ag * (255 - t) + bg * t) / 255;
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

static void glyph_s(u32 x, u32 y, u8 code, u32 fg, u32 bg, u32 sc)
{
    u32 r, b;
    for (r = 0; r < 16; r++) {
        u8 bits = font866[(u32)code * 16 + r];
        for (b = 0; b < 8; b++) {
            u32 gx = x + b * sc, gy = y + r * sc;
            if ((int)gx < clip_x0 || (int)gy < clip_y0 ||
                (int)gx >= clip_x1 || (int)gy >= clip_y1)
                continue;
            rect(gx, gy, sc, sc, (bits & (0x80 >> b)) ? fg : bg);
        }
    }
}

static void draw_text_s(u32 x, u32 y, const char *s, u32 fg, u32 bg, u32 sc)
{
    u32 cx = x;
    while (*s) {
        int cp = utf8_cp(&s);
        u8 code = (cp < 0x80) ? (u8)cp : cp866_of((u32)cp);
        glyph_s(cx, y, code, fg, bg, sc);
        cx += 8 * sc;
    }
}

static u32 draw_wrapped(u32 x, u32 y, u32 maxw, const char *s, u32 fg, u32 bg, u32 sc)
{
    u32 cx = x;
    u32 lh = 16 * sc;
    while (*s) {
        int cp = utf8_cp(&s);
        u8 code = (cp < 0x80) ? (u8)cp : cp866_of((u32)cp);
        if (cx + 8 * sc > x + maxw) {
            cx = x;
            y += lh;
        }
        glyph_s(cx, y, code, fg, bg, sc);
        cx += 8 * sc;
    }
    return y + lh;
}

static u32 text_w8(const char *s, u32 sc)
{
    u32 n = 0;
    while (*s) {
        utf8_cp(&s);
        n += 8 * sc;
    }
    return n;
}

#define TASKBAR_H 44

static void draw_clock(void)
{
    int h, m, s, ds;
    char t[9];
    local_time(&h, &m, &s, &ds);
    (void)ds;
    t[0] = (char)('0' + h / 10); t[1] = (char)('0' + h % 10); t[2] = ':';
    t[3] = (char)('0' + m / 10); t[4] = (char)('0' + m % 10); t[5] = ':';
    t[6] = (char)('0' + s / 10); t[7] = (char)('0' + s % 10); t[8] = 0;
    draw_text(fb_w - 92, fb_h - 30, t, UI_TEXT, 0x0E1626);
}

static void win_rect(int i, int *x, int *y, int *w, int *h)
{
    kotwin *k = &wins[i];
    if (k->maximized) {
        *x = 0; *y = 0;
        *w = (int)fb_w;
        *h = (int)fb_h - TASKBAR_H;
    } else {
        *x = k->x; *y = k->y;
        *w = k->w; *h = k->h;
    }
}

static const char *app_name(int i)
{
    return i == APP_TERM ? "Терминал" :
           i == APP_FILES ? "Файлы" :
           i == APP_BROWSER ? "Браузер" :
           i == APP_CALC ? "Калькулятор" :
           i == APP_SETTINGS ? "Настройки" : "Система";
}

static u32 app_color(int i)
{
    return i == APP_TERM ? UI_ACCENT :
           i == APP_FILES ? UI_OK :
           i == APP_BROWSER ? UI_ACCENT2 :
           i == APP_CALC ? 0x60A5FA :
           i == APP_SETTINGS ? 0x2DD4BF : 0xF59E0B;
}

static void draw_taskbar(void)
{
    int i, x = 116;
    clip_reset();
    rect(0, fb_h - TASKBAR_H, fb_w, TASKBAR_H, 0x0E1626);
    rect(0, fb_h - TASKBAR_H, fb_w, 1, UI_LINE);
    round_rect(8, fb_h - TASKBAR_H + 6, 96, 32, start_open ? UI_ACCENT : 0x16213A, 8);
    round_rect(14, fb_h - TASKBAR_H + 12, 20, 20, UI_ACCENT, 6);
    draw_text(20, fb_h - TASKBAR_H + 16, "K", 0x06121F, UI_ACCENT);
    draw_text(42, fb_h - TASKBAR_H + 16, "Пуск",
              start_open ? 0x06121F : UI_TEXT, start_open ? UI_ACCENT : 0x16213A);

    for (i = 0; i < APP_COUNT; i++) {
        u32 c;
        int active = wins[i].visible && (zorder[APP_COUNT - 1] == i) && !wins[i].minimized;
        int hover = mouse_x >= x && mouse_x < x + 130 &&
                    mouse_y >= (int)(fb_h - TASKBAR_H + 6) &&
                    mouse_y < (int)(fb_h - TASKBAR_H + 38);
        c = active ? 0x1D2B47 : hover ? 0x1A2740 : 0x121C30;
        round_rect((u32)x, fb_h - TASKBAR_H + 6, 130, 32, c, 8);
        round_rect((u32)(x + 8), fb_h - TASKBAR_H + 14, 16, 16, app_color(i), 5);
        draw_text((u32)(x + 28), fb_h - TASKBAR_H + 14, app_name(i),
                  active ? UI_TEXT : 0x9FB0C9, c);
        if (wins[i].visible)
            rect((u32)(x + 12), fb_h - 3, 106, 2, UI_ACCENT);
        x += 136;
    }
    draw_clock();
}

static void draw_desktop_icons(void)
{
    int i;
    for (i = 0; i < APP_COUNT; i++) {
        int x = 26, y = 26 + i * 104, tw;
        const char *nm = app_name(i);
        int hov = mouse_x >= x - 8 && mouse_x < x + 64 && mouse_y >= y && mouse_y < y + 86;
        tw = (int)text_w8(nm, 1);
        if (tw > 84)
            tw = 84;
        round_rect((u32)(x - 2), (u32)(y - 2), 60, 60, hov ? 0x1E2C48 : 0x16213A, 14);
        round_rect((u32)(x + 14), (u32)(y + 14), 28, 28, app_color(i), 8);
        {
            int lw = tw + 12;
            if (lw < 56)
                lw = 56;
            round_rect((u32)(x + 28 - lw / 2), (u32)(y + 62), (u32)lw, 20, 0x0C1424, 6);
            draw_text((u32)(x + 28 - tw / 2), (u32)(y + 66), nm, UI_TEXT, 0x0C1424);
        }
    }
}

static int menu_height(void)
{
    return APP_COUNT * 48 + 86;
}

static void draw_start_menu(void)
{
    int i, h = menu_height();
    int y = (int)fb_h - TASKBAR_H - h - 8;
    clip_reset();
    round_rect(8, (u32)y, 300, (u32)h, 0x0C1424, 16);
    draw_text(24, (u32)(y + 14), "KotOS 2.1", UI_ACCENT, 0x0C1424);
    for (i = 0; i < APP_COUNT; i++) {
        int ry = y + 44 + i * 48;
        if (i == menu_sel)
            round_rect(16, (u32)(ry + 2), 268, 42, 0x1B2A44, 10);
        round_rect(22, (u32)(ry + 8), 26, 26, app_color(i), 8);
        draw_text(58, (u32)(ry + 6), app_name(i), UI_TEXT, 0x0C1424);
        draw_text(58, (u32)(ry + 24),
                  i == APP_TERM ? "шелл и команды" :
                  i == APP_FILES ? "диск FAT32" :
                  i == APP_BROWSER ? "локальные страницы" :
                  i == APP_CALC ? "арифметика" : "версия 2.1",
                  UI_MUTED, 0x0C1424);
    }
    rect(20, (u32)(y + h - 36), 276, 1, UI_LINE);
    if (menu_sel == APP_COUNT)
        round_rect(16, (u32)(y + h - 40), 268, 32, 0x1B2A44, 10);
    draw_text(24, (u32)(y + h - 26), "Перезагрузка", UI_MUTED, 0x0C1424);
}

static int start_btn_hit(int x, int y)
{
    return x >= 8 && x < 104 && y >= (int)fb_h - TASKBAR_H + 6 &&
           y < (int)fb_h - TASKBAR_H + 38;
}

static int icon_hit(int x, int y)
{
    int i;
    for (i = 0; i < APP_COUNT; i++) {
        int ix = 26, iy = 26 + i * 104;
        if (x >= ix - 8 && x < ix + 64 && y >= iy && y < iy + 86)
            return i;
    }
    return -1;
}

static int task_hit(int x, int y)
{
    int i, tx = 116;
    if (y < (int)fb_h - TASKBAR_H + 4 || y >= (int)fb_h - 4)
        return -1;
    for (i = 0; i < APP_COUNT; i++) {
        if (x >= tx && x < tx + 130)
            return i;
        tx += 136;
    }
    return -1;
}

static int menu_hit(int x, int y)
{
    int i, h = menu_height();
    int my = (int)fb_h - TASKBAR_H - h - 8;
    if (x < 8 || x >= 308 || y < my || y >= my + h)
        return -1;
    if (y >= my + h - 40)
        return APP_COUNT;
    i = (y - (my + 44)) / 48;
    if (y >= my + 44 && i >= 0 && i < APP_COUNT)
        return i;
    return -1;
}

static void files_refresh(void)
{
    fcount = 0;
    fsel = 0;
    if (fat_mount())
        fcount = fat32_list_dir(fat32_root_cluster(), fents, 32);
    fready = 1;
}

static void app_files(int i)
{
    kotwin *w = &wins[i];
    int k;
    u32 x = (u32)w->x + 14, y = (u32)w->y + 50;
    if (!fready)
        files_refresh();
    draw_text(x, y, "FAT32, корень", UI_MUTED, UI_WIN);
    y += 24;
    if (!fcount) {
        draw_text(x, y + 8, "файлов нет или диск не найден", UI_MUTED, UI_WIN);
        return;
    }
    for (k = 0; k < fcount && k < 12; k++) {
        u32 bg = (k == fsel) ? 0x1D2B47 : UI_WIN;
        if (k == fsel)
            round_rect(x - 6, y - 2, (u32)w->w - 24, 22, bg, 6);
        draw_text(x, y, fents[k].name, fents[k].is_dir ? UI_ACCENT : UI_TEXT, bg);
        if (!fents[k].is_dir) {
            u32 sz = fents[k].size, d = 1;
            char num[12];
            int n = 0;
            while (sz >= 10) {
                num[n++] = (char)('0' + sz % 10);
                sz /= 10;
                d++;
            }
            num[n++] = (char)('0' + sz);
            num[n] = 0;
            {
                char rev[12];
                int j;
                for (j = 0; j < n; j++)
                    rev[j] = num[n - 1 - j];
                rev[n] = 0;
                draw_text(x + (u32)w->w - 90, y, rev, UI_MUTED, bg);
            }
        }
        y += 24;
    }
}

static const char *browser_start_page =
    "# KotOS 2.1\n"
    "\n"
    "Свой браузер: локальные страницы и файлы.\n"
    "\n"
    "## Что умеет\n"
    "- окна с тенями и кнопками\n"
    "- меню и док\n"
    "- файлы на FAT32\n"
    "- свой движок страниц\n"
    "\n"
    "## Сеть\n"
    "Нажми R — загрузить http://10.0.2.2:8000/\n"
    "\n"
    "## Подсказка\n"
    "Открой Файлы и нажми Enter на текстовом файле — он откроется здесь.\n";


static int html_tag_is(const char *t, u32 n, const char *name)
{
    u32 i;
    for (i = 0; name[i]; i++)
        if (i >= n || (t[i] | 32) != name[i])
            return 0;
    return i == n;
}

static void html_put(char *dst, u32 cap, u32 *l, char ch)
{
    if (*l + 1 < cap)
        dst[(*l)++] = ch;
}

static void html_nl(char *dst, u32 cap, u32 *l)
{
    if (*l && dst[*l - 1] != '\n')
        html_put(dst, cap, l, '\n');
}

static void html_to_text(const char *src, u32 n, char *dst, u32 cap)
{
    u32 i = 0, l = 0;
    int skip = 0, block = 0;
    while (i < n) {
        if (src[i] == '<') {
            u32 j = i + 1, tn = 0;
            char name[12];
            int closing = 0;
            if (j < n && src[j] == '/') { closing = 1; j++; }
            while (j < n && src[j] != '>' && tn < 11 &&
                   src[j] != ' ' && src[j] != '\n' && src[j] != '\r') {
                char ch = src[j++];
                name[tn++] = (ch >= 'A' && ch <= 'Z') ? (char)(ch + 32) : ch;
            }
            while (j < n && src[j] != '>')
                j++;
            i = (j < n) ? j + 1 : n;
            if (html_tag_is(name, tn, "head") || html_tag_is(name, tn, "script") ||
                html_tag_is(name, tn, "style")) {
                skip = closing ? 0 : 1;
                continue;
            }
            if (skip)
                continue;
            if (html_tag_is(name, tn, "h1") || html_tag_is(name, tn, "h2") ||
                html_tag_is(name, tn, "h3") || html_tag_is(name, tn, "h4")) {
                html_nl(dst, cap, &l);
                html_put(dst, cap, &l, '#');
                if (!closing && l > 0 && (name[1] == '1' || name[1] == '2'))
                    html_put(dst, cap, &l, '#');
                html_put(dst, cap, &l, ' ');
                block = 1;
                continue;
            }
            if (html_tag_is(name, tn, "p") || html_tag_is(name, tn, "div") ||
                html_tag_is(name, tn, "br") || html_tag_is(name, tn, "tr") ||
                html_tag_is(name, tn, "title")) {
                html_nl(dst, cap, &l);
                block = 1;
                continue;
            }
            if (html_tag_is(name, tn, "li")) {
                html_nl(dst, cap, &l);
                if (!closing) {
                    html_put(dst, cap, &l, '-');
                    html_put(dst, cap, &l, ' ');
                }
                block = 1;
                continue;
            }
            continue;
        }
        if (skip) { i++; continue; }
        if (src[i] == '&') {
            if (i + 4 < n && src[i + 1] == 'a' && src[i + 2] == 'm' && src[i + 3] == 'p') {
                html_put(dst, cap, &l, '&'); i += 5; continue;
            }
            if (i + 3 < n && src[i + 1] == 'l' && src[i + 2] == 't') {
                html_put(dst, cap, &l, '<'); i += 4; continue;
            }
            if (i + 3 < n && src[i + 1] == 'g' && src[i + 2] == 't') {
                html_put(dst, cap, &l, '>'); i += 4; continue;
            }
            if (i + 5 < n && src[i + 1] == 'n' && src[i + 2] == 'b') {
                html_put(dst, cap, &l, ' '); i += 6; continue;
            }
            i++;
            continue;
        }
        if (src[i] == '\r' || src[i] == '\n' || src[i] == '\t' || src[i] == ' ') {
            if (l && dst[l - 1] != ' ' && dst[l - 1] != '\n') {
                html_put(dst, cap, &l, ' ');
                block = 0;
            } else if (!l && block == 0) {
                block = 0;
            }
            i++;
            continue;
        }
        html_put(dst, cap, &l, src[i++]);
    }
    dst[l] = 0;
}

static void browser_fetch(void)
{
    static u8 raw[2048];
    u32 n, i, k = 0, l;

    str_copy(bpage, "# Сеть\n\nПодключение к 10.0.2.2:8000...\n", sizeof bpage);
    if (!net_init()) {
        str_copy(bpage, "# Нет сети\n\nАдаптер не найден.\n", sizeof bpage);
        return;
    }
    if (!net_arp_probe(NET_IP(10, 0, 2, 2), 1500)) {
        str_copy(bpage, "# Нет сети\n\nARP не ответил.\n", sizeof bpage);
        return;
    }
    n = net_http_get(NET_IP(10, 0, 2, 2), 8000, "/", raw, (u32)sizeof raw - 1);
    if (!n) {
        str_copy(bpage, "# Нет ответа\n\nHTTP-сервер молчит.\n", sizeof bpage);
        return;
    }
    raw[n] = 0;
    for (i = 0; i + 3 < n; i++) {
        if (raw[i] == '\r' && raw[i + 1] == '\n' &&
            raw[i + 2] == '\r' && raw[i + 3] == '\n') {
            k = i + 4;
            break;
        }
    }
    if (!k) {
        str_copy(bpage, "# Ответ без тела\n", sizeof bpage);
        return;
    }
    {
        char tmp[4096];
        html_to_text((const char *)raw + k, n - k, tmp, sizeof tmp);
        str_copy(bpage, "# 10.0.2.2:8000\n\n", sizeof bpage);
        l = 0;
        while (bpage[l])
            l++;
        for (i = 0; tmp[i] && l < sizeof bpage - 1; i++)
            bpage[l++] = tmp[i];
        bpage[l] = 0;
    }
}

static void browser_load(const char *path)
{
    str_copy(bpath, path, sizeof bpath);
    bscroll = 0;
    if (!path[0] || streq(path, "start")) {
        str_copy(bpath, "start", sizeof bpath);
        str_copy(bpage, browser_start_page, sizeof bpage);
        return;
    }
    {
        char name[FAT32_MAX_NAME];
        u32 dir, cl;
        fat32_entry_t e;
        if (fat_mount() && fat_resolve(path, &dir, name, sizeof name) && name[0]) {
            cl = fat_lookup(dir, name, &e);
            if (cl && !e.is_dir) {
                u32 n = fat32_read_file(cl, e.size, (u8 *)bpage, sizeof bpage - 1);
                bpage[n] = 0;
                return;
            }
        }
        str_copy(bpage, "# Не найдено\n\nФайл не открылся или пуст.\n", sizeof bpage);
    }
}

static void browser_draw(int i)
{
    kotwin *w = &wins[i];
    u32 x = (u32)w->x + 14;
    u32 y = (u32)w->y + 50;
    u32 maxw = (u32)w->w - 28;
    const char *p;
    int cy;

    round_rect(x, y, maxw, 26, 0x16213A, 8);
    draw_text(x + 8, y + 5, bpath, UI_MUTED, 0x16213A);
    y += 38;
    round_rect(x, y, maxw, (u32)w->h - (y - (u32)w->y) - 10, 0x0B1322, 8);

    p = bpage;
    cy = (int)y + 8 - bscroll;
    while (*p) {
        char ln[300];
        int n = 0;
        while (*p && *p != '\n' && n < 299)
            ln[n++] = *p++;
        ln[n] = 0;
        if (*p == '\n')
            p++;
        if (ln[0] == '#') {
            int sc = (ln[1] == '#') ? 1 : 2;
            const char *t = ln + (ln[1] == '#' ? 2 : 1);
            u32 nx = x + 12;
            while (*t == ' ')
                t++;
            if (sc == 1)
                rect(nx, (u32)cy + 2, 3, 14, UI_ACCENT2);
            cy = (int)draw_wrapped(nx + (sc == 1 ? 10 : 0), (u32)cy,
                                   maxw - 30, t, UI_ACCENT, 0x0B1322, (u32)sc) + 4;
        } else if (ln[0] == '-') {
            rect(x + 14, (u32)cy + 7, 4, 4, UI_ACCENT2);
            cy = (int)draw_wrapped(x + 26, (u32)cy, maxw - 44, ln + 1,
                                   UI_TEXT, 0x0B1322, 1) + 2;
        } else if (!ln[0]) {
            cy += 8;
        } else {
            cy = (int)draw_wrapped(x + 12, (u32)cy, maxw - 24, ln,
                                   UI_TEXT, 0x0B1322, 1) + 2;
        }
    }
}

static void ip_str(u32 ip, char *o)
{
    int k = 0, j;
    for (j = 3; j >= 0; j--) {
        u32 v = (ip >> (j * 8)) & 255u;
        char t[4];
        int n = 0;
        if (!v)
            t[n++] = '0';
        while (v) {
            t[n++] = (char)('0' + (v % 10));
            v /= 10;
        }
        while (n)
            o[k++] = t[--n];
        if (j)
            o[k++] = '.';
    }
    o[k] = 0;
}


static char calc_buf[64];

static void int_str(int v, char *o)
{
    char t[12];
    int n = 0, k = 0;
    unsigned int u = (v < 0) ? (unsigned int)(-v) : (unsigned int)v;
    if (!u)
        t[n++] = '0';
    while (u) {
        t[n++] = (char)('0' + u % 10);
        u /= 10;
    }
    if (v < 0)
        o[k++] = '-';
    while (n)
        o[k++] = t[--n];
    o[k] = 0;
}

static void calc_take(char ch)
{
    int ok, v, l = 0, r;
    char out[24];

    if (ch == 'C' || ch == 'c') {
        calc_buf[0] = 0;
        return;
    }
    if (ch == '=' || ch == '\n' || ch == '\r') {
        if (!calc_buf[0])
            return;
        v = calc_eval(calc_buf, &ok);
        if (!ok) {
            str_copy(calc_buf, calc_err == 2 ? "деление на 0" : "ошибка", sizeof calc_buf);
        } else {
            int_str(v, out);
            str_copy(calc_buf, out, sizeof calc_buf);
        }
        return;
    }
    if (ch == 'x')
        ch = '*';
    while (calc_buf[l])
        l++;
    if (l + 1 < (int)sizeof calc_buf) {
        calc_buf[l] = ch;
        calc_buf[l + 1] = 0;
        r = l + 1;
    }
    (void)r;
}

static const char calc_lbl[18] = { 'C', '(', ')', '/',
                                   '7', '8', '9', '*',
                                   '4', '5', '6', '-',
                                   '1', '2', '3', '+',
                                   '0', '=' };

static void calc_mouse(int rx, int ry)
{
    int pad = 12, gap = 8, bw, bh = 42, top = 116, col, row;
    int w = wins[APP_CALC].w;

    bw = (w - 2 * pad - 3 * gap) / 4;
    if (rx < pad || rx >= pad + 4 * bw + 3 * gap)
        return;
    if (ry < top || ry >= top + 5 * bh + 4 * gap)
        return;
    col = (rx - pad) / (bw + gap);
    row = (ry - top) / (bh + gap);
    if (col > 3 || row > 4)
        return;
    if (row == 4)
        calc_take(col < 2 ? '0' : '=');
    else
        calc_take(calc_lbl[row * 4 + col]);
}

static void app_calc(int i)
{
    kotwin *k = &wins[i];
    int x = k->x, y = k->y, w = k->w;
    int pad = 12, gap = 8, bw, bh = 42, top = y + 116, col, row, l;
    char disp[64];
    u32 cw = UI_WIN;

    bw = (w - 2 * pad - 3 * gap) / 4;
    round_rect((u32)(x + pad), (u32)(y + 52), (u32)(w - 2 * pad), 52, 0x0B1220, 10);
    l = 0;
    while (calc_buf[l] && l < 30) {
        disp[l] = calc_buf[l];
        l++;
    }
    disp[l] = 0;
    if (!l) {
        disp[0] = '0';
        disp[1] = 0;
        l = 1;
    }
    draw_text((u32)(x + w - pad - 10 - l * 8), (u32)(y + 68), disp, UI_TEXT, cw);

    for (row = 0; row < 5; row++) {
        for (col = 0; col < 4; col++) {
            int bx, by, bwid;
            char lab[2];
            u32 bg;

            if (row == 4 && col == 1)
                continue;
            if (row == 4 && col == 3)
                continue;
            bwid = bw;
            if (row == 4 && col == 0)
                bwid = bw * 2 + gap;
            if (row == 4 && col == 2)
                bwid = bw * 2 + gap;
            bx = x + pad + col * (bw + gap);
            by = top + row * (bh + gap);
            bg = (row == 0 && col == 0) ? 0x7F1D1D :
                 (row == 4 && col == 2) ? 0x14532D :
                 (col == 3 || row == 0) ? 0x1E293B : 0x22304A;
            round_rect((u32)bx, (u32)by, (u32)bwid, (u32)bh, bg, 10);
            lab[0] = (row == 4 && col == 0) ? '0' :
                     (row == 4 && col == 2) ? '=' : calc_lbl[row * 4 + col];
            lab[1] = 0;
            draw_text((u32)(bx + bwid / 2 - 4), (u32)(by + 13), lab, UI_TEXT, bg);
        }
    }
}

static void app_about(int i)
{
    kotwin *w = &wins[i];
    u32 x = (u32)w->x + 16, y = (u32)w->y + 54;
    draw_text(x, y, "KotOS 2.1", UI_ACCENT, UI_WIN);
    y += 26;
    draw_text(x, y, "Своё ядро, без Linux.", UI_TEXT, UI_WIN);
    y += 22;
    draw_text(x, y, "Ring 3, RAMFS, FAT32, GUI.", UI_TEXT, UI_WIN);
    y += 22;
    draw_text(x, y, "Окна, док, меню, браузер.", UI_TEXT, UI_WIN);
    y += 30;
    y += 22;
    if (net_link_up()) {
        char ip[16];
        draw_text(x, y, "Сеть: ", UI_MUTED, UI_WIN);
        draw_text(x + 52, y, net_driver_name(), UI_TEXT, UI_WIN);
        y += 22;
        ip_str(net_local_ip(), ip);
        draw_text(x, y, "IP: ", UI_MUTED, UI_WIN);
        draw_text(x + 36, y, ip, UI_TEXT, UI_WIN);
        y += 22;
        ip_str(net_gw(), ip);
        draw_text(x, y, "Шлюз: ", UI_MUTED, UI_WIN);
        draw_text(x + 56, y, ip, UI_TEXT, UI_WIN);
    } else {
        draw_text(x, y, "Сеть: net или dhcp", UI_MUTED, UI_WIN);
    }
    y += 26;
    draw_text(x, y, "Сборка " __DATE__, UI_MUTED, UI_WIN);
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

static int theme_sel;
static const char *theme_name(int t)
{
    return t == 0 ? "Ночная синяя" :
           t == 1 ? "Изумруд" :
           t == 2 ? "Закат" : "Графит";
}

static void apply_theme(int t)
{
    if (t == 0) {
        UI_ACCENT = 0x38BDF8; UI_ACCENT2 = 0x8B5CF6;
        UI_BG1 = 0x0A1020; UI_BG2 = 0x151F38;
    } else if (t == 1) {
        UI_ACCENT = 0x34D399; UI_ACCENT2 = 0x22D3EE;
        UI_BG1 = 0x06170F; UI_BG2 = 0x0E2A20;
    } else if (t == 2) {
        UI_ACCENT = 0xF97316; UI_ACCENT2 = 0xFB7185;
        UI_BG1 = 0x1A0E0A; UI_BG2 = 0x2A1712;
    } else {
        UI_ACCENT = 0x94A3B8; UI_ACCENT2 = 0x64748B;
        UI_BG1 = 0x0B0B10; UI_BG2 = 0x191922;
    }
    theme_sel = t;
}

static u32 theme_swatch(int t)
{
    return t == 0 ? 0x38BDF8 : t == 1 ? 0x34D399 : t == 2 ? 0xF97316 : 0x94A3B8;
}

static void app_settings(int i)
{
    int x = wins[i].x, y = wins[i].y, w = wins[i].w, t;
    int ry = y + 58;
    draw_text((u32)(x + 18), (u32)ry, "Оформление", UI_TEXT, UI_WIN);
    ry += 24;
    for (t = 0; t < 4; t++) {
        if (t == theme_sel)
            round_rect((u32)(x + 12), (u32)(ry - 4), (u32)(w - 24), 40, 0x1B2A44, 8);
        round_rect((u32)(x + 20), (u32)(ry + 4), 22, 22, theme_swatch(t), 7);
        draw_text((u32)(x + 52), (u32)(ry + 2), theme_name(t), UI_TEXT, UI_WIN);
        draw_text((u32)(x + 52), (u32)(ry + 18),
                  t == theme_sel ? "выбрана" : "Enter — применить", UI_MUTED, UI_WIN);
        ry += 46;
    }
    draw_text((u32)(x + 18), (u32)(y + wins[i].h - 28),
              "Стрелки: выбор, Enter: применить", UI_MUTED, UI_WIN);
}

static void draw_window(int i)
{
    kotwin *k = &wins[i];
    int x, y, w, h, focused;
    win_rect(i, &x, &y, &w, &h);
    focused = (zorder[APP_COUNT - 1] == i) && !start_open && !k->minimized;

    round_rect((u32)(x + 6), (u32)(y + 8), (u32)w, (u32)h, 0x05080F, 14);
    round_rect((u32)x, (u32)y, (u32)w, (u32)h, UI_WIN, 14);
    round_rect((u32)x, (u32)y, (u32)w, 42, UI_TITLE, 14);
    rect((u32)x, (u32)(y + 28), (u32)w, 14, UI_TITLE);
    rect((u32)(x + 12), (u32)(y + 41), (u32)(w - 24), 1,
         focused ? UI_ACCENT : UI_LINE);

    round_rect((u32)(x + 14), (u32)(y + 12), 18, 18, app_color(k->kind), 5);
    draw_text((u32)(x + 40), (u32)(y + 13), k->title, UI_TEXT, UI_TITLE);

    draw_close_btn((u32)(x + w - 30), (u32)(y + 11));
    draw_min_btn((u32)(x + w - 58), (u32)(y + 11), focused);
    round_rect((u32)(x + w - 86), (u32)(y + 12), 18, 18, focused ? 0x1D2B47 : 0x22304A, 5);
    rect((u32)(x + w - 82), (u32)(y + 17), 10, 8, UI_WIN);
    rect((u32)(x + w - 82), (u32)(y + 17), 10, 2, UI_TEXT);

    clip_x0 = x + 8;
    clip_y0 = y + 44;
    clip_x1 = x + w - 8;
    clip_y1 = y + h - 8;

    if (k->kind == APP_TERM) {
        con.ox = (u32)x + 10;
        con.oy = (u32)y + 48;
        con_redraw();
    } else if (k->kind == APP_FILES) {
        app_files(i);
    } else if (k->kind == APP_BROWSER) {
        browser_draw(i);
    } else if (k->kind == APP_CALC) {
        app_calc(i);
    } else if (k->kind == APP_SETTINGS) {
        app_settings(i);
    } else {
        app_about(i);
    }
    clip_reset();

    if (!k->maximized) {
        int g;
        for (g = 0; g < 3; g++)
            rect((u32)(x + w - 16 + g * 4), (u32)(y + h - 16), 3, 3, UI_MUTED);
        for (g = 0; g < 3; g++)
            rect((u32)(x + w - 16), (u32)(y + h - 16 + g * 4), 3, 3, UI_MUTED);
    }
}

static void scene(void)
{
    u32 x, y;
    int k, i;
    clip_reset();
    {
        u32 y0 = dmg_on ? (u32)dmg_y0 : 0;
        u32 y1 = dmg_on ? (u32)dmg_y1 : fb_h;
        u32 x0 = dmg_on ? (u32)dmg_x0 : 0;
        u32 x1 = dmg_on ? (u32)dmg_x1 : fb_w;
        for (y = y0; y < y1; y++) {
            u32 c = mix(UI_BG1, UI_BG2, y * 255 / fb_h);
            u32 *row = (u32 *)((u8 *)fb + y * fb_pitch);
            for (x = x0; x < x1; x++)
                row[x] = c;
        }
    }
    draw_desktop_icons();
    for (k = 0; k < APP_COUNT; k++) {
        i = zorder[k];
        if (wins[i].visible && !wins[i].minimized)
            draw_window(i);
    }
    draw_taskbar();
    if (start_open)
        draw_start_menu();
    cur_saved = 0;
}

static void open_app(int i)
{
    if (i < 0 || i >= APP_COUNT)
        return;
    wins[i].visible = 1;
    wins[i].minimized = 0;
    focus(i);
    start_open = 0;
    if (i == APP_FILES) {
        fready = 0;
        files_refresh();
    }
    if (i == APP_BROWSER && !bpage[0])
        browser_load("start");
    if (i == APP_TERM) {
        con.ox = (u32)wins[i].x + 10;
        con.oy = (u32)wins[i].y + 48;
    }
}

#define KEY_UP 0x1001
#define KEY_DOWN 0x1002

static int kbd_poll(void)
{
    u8 st, sc;
    char c;
    if (!(inb(0x64) & 1))
        return -1;
    st = inb(0x64);
    if (st & 0x20)
        return -1;
    sc = inb(0x60);
    if (sc == 0x2A || sc == 0x36) { shift_down = 1; return -1; }
    if (sc == 0xAA || sc == 0xB6) { shift_down = 0; return -1; }
    if (sc & 0x80)
        return -1;
    if (sc == 0x48)
        return KEY_UP;
    if (sc == 0x50)
        return KEY_DOWN;
    if (sc == 0x0F)
        return '\t';
    c = shift_down ? kbd_map_shift[sc] : kbd_map[sc];
    return c ? (int)(u8)c : -1;
}

static void gui_open_anim(void)
{
    int t;
    u32 x0 = (u32)wins[APP_TERM].x, y0 = (u32)wins[APP_TERM].y;
    u32 w0 = (u32)wins[APP_TERM].w, h0 = (u32)wins[APP_TERM].h;
    for (t = 1; t <= 6; t++) {
        u32 w = w0 * (u32)t / 6, h = h0 * (u32)t / 6;
        u32 x = x0 + (w0 - w) / 2, y = y0 + (h0 - h) / 2;
        scene();
        round_rect(x, y, w, h, UI_WIN, 12);
        round_rect(x, y, w, 40, UI_TITLE, 12);
        rect(x + 14, y + 14, 46, 4, UI_ACCENT);
        cursor_draw();
        msleep(18);
    }
}

static void gui_run(void)
{
    int dragging = -1, ddx = 0, ddy = 0, last = -1, c, drag_tick = 0, click_latch = 0;
    int resizing = -1, rdx = 0, rdy = 0;
    int i;

    gui_running = 1;
    wins[APP_TERM].x = 80; wins[APP_TERM].y = 70;
    wins[APP_TERM].w = 660; wins[APP_TERM].h = 430;
    wins[APP_TERM].title = "Терминал"; wins[APP_TERM].visible = 1; wins[APP_TERM].kind = APP_TERM;
    wins[APP_FILES].x = 780; wins[APP_FILES].y = 70;
    wins[APP_FILES].w = 230; wins[APP_FILES].h = 330;
    wins[APP_FILES].title = "Файлы"; wins[APP_FILES].visible = 0; wins[APP_FILES].kind = APP_FILES;
    wins[APP_BROWSER].x = 240; wins[APP_BROWSER].y = 140;
    wins[APP_BROWSER].w = 700; wins[APP_BROWSER].h = 460;
    wins[APP_BROWSER].title = "Браузер"; wins[APP_BROWSER].visible = 0; wins[APP_BROWSER].kind = APP_BROWSER;
    wins[APP_ABOUT].x = 760; wins[APP_ABOUT].y = 430;
    wins[APP_ABOUT].w = 320; wins[APP_ABOUT].h = 300;
    wins[APP_ABOUT].title = "О системе"; wins[APP_ABOUT].visible = 0; wins[APP_ABOUT].kind = APP_ABOUT;
    wins[APP_CALC].x = 700; wins[APP_CALC].y = 90;
    wins[APP_CALC].w = 300; wins[APP_CALC].h = 380;
    wins[APP_CALC].title = "Калькулятор"; wins[APP_CALC].visible = 0; wins[APP_CALC].kind = APP_CALC;
    wins[APP_SETTINGS].x = 420; wins[APP_SETTINGS].y = 120;
    wins[APP_SETTINGS].w = 380; wins[APP_SETTINGS].h = 320;
    wins[APP_SETTINGS].title = "Настройки"; wins[APP_SETTINGS].visible = 0;
    wins[APP_SETTINGS].kind = APP_SETTINGS;
    for (i = 0; i < APP_COUNT; i++) {
        wins[i].minimized = 0;
        wins[i].maximized = 0;
    }

    zorder[0] = APP_FILES;
    zorder[1] = APP_BROWSER;
    zorder[2] = APP_ABOUT;
    zorder[3] = APP_CALC;
    zorder[4] = APP_TERM;

    start_open = 0;
    browser_load("start");
    mouse_init();
    console_setup((u32)wins[APP_TERM].x + 10, (u32)wins[APP_TERM].y + 48, 78, 22);
    term_len = 0;
    beep(660, 50);
    beep(880, 60);
    gui_open_anim();
    focus(APP_TERM);
    prompt();
    scene();
    cursor_draw();

    for (;;) {
        int redraw = 0;

        if (mouse_poll()) {
            cursor_erase();
            mouse_x += mouse_dx;
            mouse_y -= mouse_dy;
            if (mouse_x < 0) mouse_x = 0;
            if (mouse_y < 0) mouse_y = 0;
            if (mouse_x > (int)fb_w - 1) mouse_x = (int)fb_w - 1;
            if (mouse_y > (int)fb_h - 1) mouse_y = (int)fb_h - 1;

            if (mouse_buttons & 1) {
                if (!click_latch) {
                    click_latch = 1;
                    if (start_open) {
                        int h = menu_hit(mouse_x, mouse_y);
                        if (h >= 0 && h < APP_COUNT)
                            open_app(h);
                        else if (h == APP_COUNT) {
                            beep(440, 80);
                            reboot();
                        } else {
                            start_open = 0;
                        }
                    } else if (start_btn_hit(mouse_x, mouse_y)) {
                        start_open = 1;
                        menu_sel = 0;
                    } else if (mouse_y >= (int)fb_h - TASKBAR_H) {
                        int t = task_hit(mouse_x, mouse_y);
                        if (t >= 0) {
                            if (wins[t].visible && zorder[APP_COUNT - 1] == t &&
                                !wins[t].minimized)
                                wins[t].minimized = 1;
                            else
                                open_app(t);
                        }
                    } else {
                        int ic = icon_hit(mouse_x, mouse_y);
                        if (ic >= 0) {
                            open_app(ic);
                        } else {
                            int w = hit_window(mouse_x, mouse_y);
                            if (w >= 0) {
                                int wx, wy, ww, wh;
                                win_rect(w, &wx, &wy, &ww, &wh);
                                focus(w);
                                if (wins[w].kind == APP_CALC && mouse_y > wy + 42 &&
                                    mouse_y < wy + wh - 20 && mouse_x < wx + ww - 20)
                                    calc_mouse(mouse_x - wx, mouse_y - wy);
                                if (mouse_x >= wx + ww - 32 && mouse_y < wy + 36) {
                                    wins[w].visible = 0;
                                } else if (mouse_x >= wx + ww - 60 && mouse_x < wx + ww - 34 &&
                                           mouse_y < wy + 36) {
                                    wins[w].minimized = 1;
                                } else if (mouse_x >= wx + ww - 88 && mouse_x < wx + ww - 62 &&
                                           mouse_y < wy + 36) {
                                    wins[w].maximized = !wins[w].maximized;
                                } else if (!wins[w].maximized &&
                                           mouse_x >= wx + ww - 20 && mouse_y >= wy + wh - 20) {
                                    resizing = w;
                                    rdx = wx + ww - mouse_x;
                                    rdy = wy + wh - mouse_y;
                                } else if (mouse_y < wy + 42 && !wins[w].maximized) {
                                    dragging = w;
                                    ddx = mouse_x - wins[w].x;
                                    ddy = mouse_y - wins[w].y;
                                }
                            }
                        }
                    }
                    redraw = 1;
                } else if (dragging >= 0) {
                    wins[dragging].x = mouse_x - ddx;
                    wins[dragging].y = mouse_y - ddy;
                    if (wins[dragging].x < 0) wins[dragging].x = 0;
                    if (wins[dragging].y < 0) wins[dragging].y = 0;
                    if (wins[dragging].x + wins[dragging].w > (int)fb_w)
                        wins[dragging].x = (int)fb_w - wins[dragging].w;
                    if (wins[dragging].y + wins[dragging].h > (int)fb_h - TASKBAR_H)
                        wins[dragging].y = (int)fb_h - TASKBAR_H - wins[dragging].h;
                    if (dragging == APP_TERM) {
                        con.ox = (u32)wins[dragging].x + 10;
                        con.oy = (u32)wins[dragging].y + 48;
                    }
                    drag_tick++;
                    redraw = 1;
                } else if (resizing >= 0) {
                    int nw = mouse_x + rdx - wins[resizing].x;
                    int nh = mouse_y + rdy - wins[resizing].y;
                    if (nw < 320) nw = 320;
                    if (nh < 200) nh = 200;
                    wins[resizing].w = nw;
                    wins[resizing].h = nh;
                    redraw = 1;
                }
            } else {
                click_latch = 0;
                if (dragging >= 0) {
                    int dx = wins[dragging].x, dy = wins[dragging].y;
                    int dw = wins[dragging].w, dh = wins[dragging].h;
                    int mh = (int)fb_h - TASKBAR_H;
                    if (dy <= 6) {
                        wins[dragging].x = 0;
                        wins[dragging].y = 0;
                        wins[dragging].w = (int)fb_w;
                        wins[dragging].h = mh;
                    } else if (dx <= 6) {
                        wins[dragging].x = 0;
                        wins[dragging].y = 0;
                        wins[dragging].w = (int)fb_w / 2;
                        wins[dragging].h = mh;
                    } else if (dx + dw >= (int)fb_w - 6) {
                        wins[dragging].x = (int)fb_w / 2;
                        wins[dragging].y = 0;
                        wins[dragging].w = (int)fb_w / 2;
                        wins[dragging].h = mh;
                    }
                    if (dragging == APP_TERM) {
                        con.ox = (u32)wins[dragging].x + 10;
                        con.oy = (u32)wins[dragging].y + 48;
                    }
                    dragging = -1;
                    resizing = -1;
                    redraw = 1;
                } else if (resizing >= 0) {
                    resizing = -1;
                    redraw = 1;
                }
            }
            if (redraw)
                scene();
            cursor_draw();
        }

        c = kbd_poll();
        if (c >= 0) {
            int top = zorder[APP_COUNT - 1];
            if (!wins[top].visible || wins[top].minimized)
                top = -1;
            if (start_open) {
                if (c == KEY_UP) {
                    if (menu_sel > 0) menu_sel--;
                    scene();
                    continue;
                }
                if (c == KEY_DOWN) {
                    if (menu_sel < APP_COUNT) menu_sel++;
                    scene();
                    continue;
                }
                if (c == '\n') {
                    int sel = menu_sel;
                    start_open = 0;
                    if (sel < APP_COUNT)
                        open_app(sel);
                    else
                        reboot();
                    scene();
                    continue;
                }
            }
            if (c == 27) {
                if (start_open)
                    start_open = 0;
                else if (top == APP_TERM)
                    break;
                scene();
                continue;
            }
            if (c == '\t') {
                int k, cur = APP_COUNT - 1, nx = -1;
                for (k = APP_COUNT - 1; k >= 0; k--)
                    if (wins[zorder[k]].visible && !wins[zorder[k]].minimized) {
                        cur = k;
                        break;
                    }
                for (k = 1; k <= APP_COUNT; k++) {
                    int idx = zorder[(cur + k) % APP_COUNT];
                    if (wins[idx].visible) {
                        nx = idx;
                        break;
                    }
                }
                if (nx >= 0)
                    open_app(nx);
                scene();
                continue;
            }
            if (top == APP_TERM) {
                if (c == '\n') {
                    putc('\n');
                    term_line[term_len] = 0;
                    run_command(term_line);
                    term_len = 0;
                    prompt();
                } else if (c == '\b') {
                    if (term_len) {
                        term_len--;
                        putc('\b');
                    }
                } else if (c >= 32 && c < 127 && term_len < 127) {
                    term_line[term_len++] = (char)c;
                    putc((char)c);
                }
            } else if (top == APP_FILES) {
                if (c == KEY_UP && fsel > 0)
                    fsel--;
                else if (c == KEY_DOWN && fsel + 1 < fcount)
                    fsel++;
                else if (c == '\n' && fcount && !fents[fsel].is_dir) {
                    browser_load(fents[fsel].name);
                    open_app(APP_BROWSER);
                }
            } else if (top == APP_BROWSER) {
                if (c == KEY_UP && bscroll > 0)
                    bscroll -= 24;
                else if (c == KEY_DOWN)
                    bscroll += 24;
                else if (c == 'r' || c == 'R') {
                    browser_fetch();
                    bscroll = 0;
                }
            } else if (top == APP_SETTINGS) {
                if (c == KEY_UP && theme_sel > 0)
                    theme_sel--;
                else if (c == KEY_DOWN && theme_sel < 3)
                    theme_sel++;
                else if (c == '\n')
                    apply_theme(theme_sel);
            } else if (top == APP_CALC) {
                if ((c >= '0' && c <= '9') || c == '+' || c == '-' ||
                    c == '*' || c == '/' || c == '(' || c == ')')
                    calc_take((char)c);
                else if (c == '\n' || c == '=')
                    calc_take('=');
                else if (c == 'c' || c == 'C')
                    calc_take('C');
            }
            if (top >= 0) {
                int wx = wins[top].x, wy = wins[top].y;
                int ww = wins[top].w, wh = wins[top].h;
                dmg_set(wx - 4, wy - 4, ww + 8, wh + 8);
                scene();
                dmg_all();
            } else {
                scene();
            }
        }

        c = (int)read_time_secs();
        if (c != last) {
            last = c;
            draw_clock();
        }
    }

    cursor_erase();
    beep(440, 90);
    gui_running = 0;
    console_setup(0, 0, fb_w / 8, fb_h / 16);
    vga_clear();
    splash();
}

extern u32 mb_magic;
extern u32 mb_info;

static int cmdline_has(const char *cmd, const char *key)
{
    int klen = 0;
    if (!cmd)
        return 0;
    while (key[klen])
        klen++;
    while (*cmd) {
        int i = 0;
        while (*cmd == ' ')
            cmd++;
        while (i < klen && cmd[i] == key[i])
            i++;
        if (i == klen && (cmd[i] == 0 || cmd[i] == ' '))
            return 1;
        while (*cmd && *cmd != ' ')
            cmd++;
    }
    return 0;
}

static void puthex(u32 v)
{
    static const char h[] = "0123456789ABCDEF";
    int i;
    puts("0x");
    for (i = 28; i >= 0; i -= 4)
        putc(h[(v >> i) & 15]);
}


struct regs {
    u32 edi, esi, ebp, esp, ebx, edx, ecx, eax;
};

struct gdt_entry {
    u16 limit_low;
    u16 base_low;
    u8 base_mid;
    u8 access;
    u8 gran;
    u8 base_high;
} __attribute__((packed));

struct gdt_ptr {
    u16 limit;
    u32 base;
} __attribute__((packed));

struct idt_entry {
    u16 off_low;
    u16 sel;
    u8 zero;
    u8 type;
    u16 off_high;
} __attribute__((packed));

struct idt_ptr {
    u16 limit;
    u32 base;
} __attribute__((packed));

struct tss {
    u32 prev;
    u32 esp0, ss0, esp1, ss1, esp2, ss2, cr3, eip, eflags;
    u32 eax, ecx, edx, ebx, esp, ebp, esi, edi;
    u32 es, cs, ss, ds, fs, gs, ldt;
    u16 trap, iomap;
} __attribute__((packed));

extern void gdt_load(struct gdt_ptr *);
extern void tss_load(void);
extern void idt_load(struct idt_ptr *);
extern void enter_user(u32 entry, u32 stack);
extern void user_exit(void);
extern void isr80_stub(void);
extern void isr_default(void);
extern u8 user_blob_start[], user_blob_end[];

static struct gdt_entry gdt[6];
static struct gdt_ptr gp;
static struct tss tss;
static u8 kstack[8192] __attribute__((aligned(16)));

static u32 pgdir[1024] __attribute__((aligned(4096)));
static u32 pt_kernel[1024] __attribute__((aligned(4096)));
static u32 pt_user[1024] __attribute__((aligned(4096)));
static u32 pt_lfb_e[1024] __attribute__((aligned(4096)));
static u32 pt_lfb_f[1024] __attribute__((aligned(4096)));
static int paging_enabled;

void exception_panic(void)
{
    puts("\nKERNEL EXCEPTION - halted\n");
    for (;;)
        __asm__ volatile("cli; hlt");
}

void syscall_handler(struct regs *r)
{
    switch (r->eax) {
    case 1: {
        const char *p = (const char *)r->ecx;
        u32 n = r->edx, i;
        for (i = 0; i < n && p[i]; i++)
            putc(p[i]);
        r->eax = n;
        break;
    }
    case 2:
        user_exit();
        break;
    case 3:
        r->eax = (u32)kbd_getc();
        break;
    default:
        r->eax = (u32)-1;
        break;
    }
}

static void gdt_set(int i, u32 base, u32 limit, u8 access, u8 gran)
{
    gdt[i].base_low = (u16)(base & 0xFFFF);
    gdt[i].base_mid = (u8)((base >> 16) & 0xFF);
    gdt[i].base_high = (u8)((base >> 24) & 0xFF);
    gdt[i].limit_low = (u16)(limit & 0xFFFF);
    gdt[i].gran = (u8)(((limit >> 16) & 0x0F) | (gran & 0xF0));
    gdt[i].access = access;
}

static void kernel_gdt_init(void)
{
    u32 i;
    gdt_set(0, 0, 0, 0, 0);
    gdt_set(1, 0, 0xFFFFF, 0x9A, 0xCF);
    gdt_set(2, 0, 0xFFFFF, 0x92, 0xCF);
    gdt_set(3, 0, 0xFFFFF, 0xFA, 0xCF);
    gdt_set(4, 0, 0xFFFFF, 0xF2, 0xCF);

    for (i = 0; i < sizeof(tss); i++)
        ((u8 *)&tss)[i] = 0;
    tss.ss0 = 0x10;
    tss.esp0 = (u32)kstack + sizeof(kstack);
    tss.iomap = sizeof(tss);

    gdt_set(5, (u32)&tss, sizeof(tss) - 1, 0x89, 0x00);
    gp.limit = sizeof(gdt) - 1;
    gp.base = (u32)gdt;
    gdt_load(&gp);
    tss_load();
}

static struct idt_entry idt[256];
static struct idt_ptr idtp;

static void idt_set(int i, u32 handler, u8 type)
{
    idt[i].off_low = (u16)(handler & 0xFFFF);
    idt[i].off_high = (u16)((handler >> 16) & 0xFFFF);
    idt[i].sel = 0x08;
    idt[i].zero = 0;
    idt[i].type = type;
}

static void kernel_idt_init(void)
{
    int i;
    for (i = 0; i < 256; i++)
        idt_set(i, (u32)isr_default, 0x8E);
    idt_set(0x80, (u32)isr80_stub, 0xEE);
    idtp.limit = sizeof(idt) - 1;
    idtp.base = (u32)idt;
    idt_load(&idtp);
}

u32 paging_mmio_entry(u32 addr)
{
    return pgdir[addr >> 22];
}

void paging_map_mmio(u32 addr)
{
    u32 idx = addr >> 22;
    pgdir[idx] = (addr & 0xFFC00000u) | 0x83;
    __asm__ volatile("mov %%cr3, %%eax; mov %%eax, %%cr3" ::: "eax", "memory");
}

static void paging_init(void)
{
    u32 i, cr0;
    for (i = 0; i < 1024; i++) {
        pt_kernel[i] = i * 0x1000 | 3;
        pt_user[i] = (0x400000 + i * 0x1000) | 7;
        pt_lfb_e[i] = (0xE0000000 + i * 0x1000) | 3;
        pt_lfb_f[i] = (0xFD000000 + i * 0x1000) | 3;
    }
    for (i = 0; i < 1024; i++)
        pgdir[i] = 0;
    pgdir[0] = (u32)pt_kernel | 3;
    pgdir[1] = (u32)pt_user | 7;
    pgdir[0xE0000000u >> 22] = (u32)pt_lfb_e | 3;
    pgdir[0xFD000000u >> 22] = (u32)pt_lfb_f | 3;
    __asm__ volatile("mov %0, %%cr3" : : "r"((u32)pgdir) : "memory");
    {
        u32 cr4;
        __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
        cr4 |= 0x10u; /* PSE: 4-МБ страницы */
        __asm__ volatile("mov %0, %%cr4" : : "r"(cr4) : "memory");
    }
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 |= 0x80000000u;
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0) : "memory");
    paging_enabled = 1;
}

static void run_user(void)
{
    u32 len = (u32)(user_blob_end - user_blob_start);
    u32 i;
    u8 *dst = (u8 *)0x400000;
    if (!paging_enabled) {
        puts("user: paging is off\n");
        return;
    }
    if (!len || len > 0x3F0000) {
        puts("user: bad program size\n");
        return;
    }
    for (i = 0; i < len; i++)
        dst[i] = user_blob_start[i];
    puts("Ring 3 program at 0x400000. Enter to exit.\n");
    enter_user(0x400000, 0x7FF000);
    puts("User program exited, back to kernel.\n");
}

void kmain(void)
{
    const char *cmdline = 0;
    serial_init();
    puts("MB magic: ");
    puthex(mb_magic);
    putc('\n');
    if (mb_magic == 0x2BADB002 && mb_info) {
        volatile u32 *mbi = (volatile u32 *)mb_info;
        u32 flags = mbi[0];
        puts("MB flags: ");
        puthex(flags);
        putc('\n');
        if (flags & 0x4)
            cmdline = (const char *)(*(volatile u32 *)(mb_info + 16));
        if (cmdline && *cmdline) {
            puts("cmdline: ");
            puts(cmdline);
            putc('\n');
        }
        if (flags & 0x1000) {
            u32 pitch = *(volatile u32 *)(mb_info + 96);
            u32 w = *(volatile u32 *)(mb_info + 100);
            u32 h = *(volatile u32 *)(mb_info + 104);
            u32 bpp = *(volatile u32 *)(mb_info + 108);
            u32 addr_lo = *(volatile u32 *)(mb_info + 88);
            puts("FB addr: ");
            puthex(addr_lo);
            puts(" pitch: ");
            putu(pitch);
            puts(" size: ");
            putu(w);
            putc('x');
            putu(h);
            puts(" bpp: ");
            putu(bpp);
            putc('\n');
        } else {
            puts("FB: no video mode\n");
        }
    }

    serial_init();
    vga_clear();

    fs_init();
    config_load();
    boot_sec = read_time_secs();
    if (mb_info)
        mem_upper_kb = *(volatile u32 *)(mb_info + 8);
    kernel_gdt_init();
    kernel_idt_init();
    paging_init();
    if (gfx_init()) {
        fb_console_active = 1;
        console_setup(0, 0, fb_w / 8, fb_h / 16);
    }
    splash();

    if (cmdline_has(cmdline, "fat=2"))
        fat_selftest(1);
    else if (cmdline_has(cmdline, "fat=1"))
        fat_selftest(0);

    if (!cmdline_has(cmdline, "install=0") &&
        (cmdline_has(cmdline, "install=1") || cmdline_has(cmdline, "install")))
        installer();

    if (!cmdline_has(cmdline, "gui=0") &&
        (cmdline_has(cmdline, "gui=1") || (cfg_installed && cfg_mode == 1))) {
        gui_start();
        return;
    }

    puts("Введите help для списка команд.\n\n");
    prompt();

    shell();
}
