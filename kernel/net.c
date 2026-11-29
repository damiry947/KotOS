/*
 * RTL8139 + минимальный ARP для KotOS.
 * Собственный код, GPL-3.0.
 */

#include "net.h"

#define R_IDR0     0x00
#define R_TSD0     0x10
#define R_TSAD0    0x20
#define R_RBSTART  0x30
#define R_CR       0x37
#define R_CAPR     0x38
#define R_CBR      0x3A
#define R_IMR      0x3C
#define R_RCR      0x44
#define R_CONFIG1  0x52

#define CR_BUFE 0x01
#define CR_TE   0x04
#define CR_RE   0x08
#define CR_RST  0x10

static inline void noutb(u16 p, u8 v)
{
    __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(p));
}

static inline u8 ninb(u16 p)
{
    u8 r;
    __asm__ volatile("inb %1, %0" : "=a"(r) : "Nd"(p));
    return r;
}

static inline void noutl(u16 p, u32 v)
{
    __asm__ volatile("outl %0, %1" : : "a"(v), "Nd"(p));
}

static inline u32 ninl(u16 p)
{
    u32 r;
    __asm__ volatile("inl %1, %0" : "=a"(r) : "Nd"(p));
    return r;
}

static inline void noutw(u16 p, u16 v)
{
    __asm__ volatile("outw %0, %1" : : "a"(v), "Nd"(p));
}

static u16 io;
static u8 mac[6];
static int ready;
static u32 my_ip = NET_IP(10, 0, 2, 15);
static int arp_reply;

static u8 rxbuf[8192 + 16] __attribute__((aligned(16)));
static u8 txbuf[2048] __attribute__((aligned(16)));
static u16 rx_off;
static u32 last_tsd, rx_count, last_cbr;

static u32 pci_cfg(u8 dev, u8 off)
{
    noutl(0xCF8, 0x80000000u | ((u32)dev << 11) | (off & 0xFC));
    return ninl(0xCFC);
}

static void pci_cfg_w(u8 dev, u8 off, u32 v)
{
    noutl(0xCF8, 0x80000000u | ((u32)dev << 11) | (off & 0xFC));
    noutl(0xCFC, v);
}

static int find_nic(void)
{
    u8 dev;
    for (dev = 0; dev < 32; dev++) {
        u32 id = pci_cfg(dev, 0x00);
        if ((id & 0xFFFF) == 0x10EC && (id >> 16) == 0x8139) {
            u32 cmd = pci_cfg(dev, 0x04);
            pci_cfg_w(dev, 0x04, cmd | 0x05);
            io = (u16)(pci_cfg(dev, 0x10) & 0xFFFC);
            return io ? 1 : 0;
        }
    }
    return 0;
}

static void delay_loop(u32 n)
{
    while (n--)
        (void)ninb(0x80);
}

int net_init(void)
{
    u32 t;

    if (ready)
        return 1;
    if (!find_nic())
        return 0;

    noutb(io + R_CR, 0x00);
    delay_loop(20000);

    noutb(io + R_CONFIG1, 0x00);
    noutb(io + R_IMR, 0x00);
    noutl(io + R_RCR, 0x0000008F);
    noutl(io + R_TSD0, 0);
    noutl(io + R_RBSTART, (u32)rxbuf);
    rx_off = 0;
    noutw(io + R_CAPR, 0);
    noutb(io + R_CR, CR_TE | CR_RE);
    delay_loop(50000);
    if (ninb(io + R_CR) & CR_RST) {
        noutb(io + R_CR, 0x00);
        delay_loop(200000);
        noutb(io + R_CR, CR_TE | CR_RE);
        delay_loop(50000);
    }

    for (t = 0; t < 6; t++)
        mac[t] = ninb(io + R_IDR0 + t);

    ready = 1;
    return 1;
}

int net_link_up(void)
{
    return ready;
}

void net_mac(u8 out[6])
{
    int i;
    for (i = 0; i < 6; i++)
        out[i] = mac[i];
}

const char *net_driver_name(void)
{
    return ready ? "rtl8139" : "нет";
}

u32 net_dbg_tsd(void) { return last_tsd; }
u32 net_dbg_rx(void) { return rx_count; }
u32 net_dbg_cbr(void) { return last_cbr; }
u32 net_dbg_cr(void) { return ninb(io + R_CR); }

int net_send_frame(const u8 *frame, u32 len)
{
    u32 i;

    if (!ready || len > sizeof txbuf)
        return 0;
    for (i = 0; i < len; i++)
        txbuf[i] = frame[i];
    noutl(io + R_TSAD0, (u32)txbuf);
    noutl(io + R_TSD0, len & 0x1FFF);
    for (i = 0; i < 1000000; i++) {
        u32 st = ninl(io + R_TSD0);
        last_tsd = st;
        if (st & 0x8000) {
            last_tsd = st;
            return 1;
        }
        if (st & 0x4000)
            return 0;
    }
    last_tsd = ninl(io + R_TSD0);
    return 0;
}

int net_poll_rx(void)
{
    u16 cbr, len;
    u8 *p;
    u16 status;

    if (!ready)
        return 0;
    cbr = (u16)(ninl(io + R_CBR) & 0xFFFF);
    last_cbr = cbr;
    if (cbr == rx_off)
        return 0;

    p = rxbuf + rx_off;
    status = (u16)(p[0] | (p[1] << 8));
    len = (u16)(p[2] | (p[3] << 8));
    if ((status & 0x01) && len >= 42 && len <= 1600) {
        u8 *f = p + 4;
        if (f[12] == 0x08 && f[13] == 0x06) {
            u16 op = (u16)((f[20] << 8) | f[21]);
            if (op == 2)
                arp_reply = 1;
        }
    }
    rx_off = (u16)((rx_off + len + 4 + 3) & ~3u);
    noutw(io + R_CAPR, (u16)(rx_off - 16));
    rx_count++;
    return 1;
}

static u32 rd32(const u8 *p)
{
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
}

static void wr16(u8 *p, u16 v)
{
    p[0] = (u8)v;
    p[1] = (u8)(v >> 8);
}

int net_arp_probe(u32 ip, u32 wa_ms)
{
    u8 f[64];
    u32 i, target = ip;
    u32 t;

    if (!net_init())
        return 0;
    arp_reply = 0;

    for (i = 0; i < 6; i++)
        f[i] = 0xFF;
    for (i = 0; i < 6; i++)
        f[6 + i] = mac[i];
    wr16(f + 12, 0x0806);
    wr16(f + 14, 0x0001);
    wr16(f + 16, 0x0800);
    f[18] = 6;
    f[19] = 4;
    wr16(f + 20, 0x0001);
    for (i = 0; i < 6; i++)
        f[22 + i] = mac[i];
    f[28] = (u8)(my_ip >> 24);
    f[29] = (u8)(my_ip >> 16);
    f[30] = (u8)(my_ip >> 8);
    f[31] = (u8)my_ip;
    for (i = 0; i < 6; i++)
        f[32 + i] = 0;
    f[38] = (u8)(target >> 24);
    f[39] = (u8)(target >> 16);
    f[40] = (u8)(target >> 8);
    f[41] = (u8)target;

    if (!net_send_frame(f, 42))
        return 0;

    for (t = 0; t < wa_ms; t++) {
        while (net_poll_rx())
            ;
        if (arp_reply)
            return 1;
        delay_loop(2000);
    }
    (void)rd32;
    return 0;
}
