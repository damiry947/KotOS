/*
 * RTL8139 + минимальный ARP для KotOS.
 * Собственный код, GPL-3.0.
 */

#include "net.h"

extern void paging_map_mmio(u32 addr);
extern void net_trace(const char *s);
extern void net_trace_u32(u32 v);
extern u32 paging_mmio_entry(u32 addr);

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

static inline u16 ninw(u16 p)
{
    u16 r;
    __asm__ volatile("inw %1, %0" : "=a"(r) : "Nd"(p));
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
static void tcp_input(const u8 *f, u32 n);
static void udp_input(const u8 *f, u32 n);
static int arp_reply;
static u32 arp_ip;
static u8 arp_mac[6];
static int ping_reply;
static u32 n_ip6, n_tcp_in;
static u32 my_mask = NET_IP(255, 255, 255, 0);
static u32 my_gw = NET_IP(10, 0, 2, 2);
static const u32 dhcp_xid = 0x3903F326u;
static int dhcp_type;
static u32 n_udp_in, n_dhcp_hdr, n_rx_frames, n_rx_last;
static u32 dhcp_ck, dhcp_len, dhcp_op;
static u32 dhcp_seen[8];
static u32 dhcp_o0, dhcp_o1, dhcp_o2, dhcp_o3;
static u32 dhcp_off, dhcp_hdr4;
static u32 dhcp_yiaddr, dhcp_mask, dhcp_gw;

static u8 rxbuf[8192 + 16] __attribute__((aligned(16)));
static u8 txbuf[2048] __attribute__((aligned(16)));
static u16 rx_off;
static u32 last_tsd, rx_count, last_cbr;
static u8 cr_before, cr_a, cr_b;

static u32 pci_cfg(u8 dev, u8 off)
{
    noutl(0xCF8, 0x80000000u | ((u32)dev << 11) | (off & 0xFC));
    return ninl(0xCFC);
}

static void pci_cmd_w(u8 dev, u16 v)
{
    noutl(0xCF8, 0x80000000u | ((u32)dev << 11) | 0x04);
    noutw(0xCFC, v);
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
            pci_cmd_w(dev, (u16)(cmd | 0x05));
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


/* ---------- e1000 (MMIO + DMA-кольца) ---------- */

#define E_CTRL   0x0000
#define E_STATUS 0x0008
#define E_RCTL   0x0100
#define E_TCTL   0x0400
#define E_RDBAL  0x2800
#define E_RDBAH  0x2804
#define E_RDLEN  0x2808
#define E_RDH    0x2810
#define E_RDT    0x2818
#define E_TDBAL  0x3800
#define E_TDBAH  0x3804
#define E_TDLEN  0x3808
#define E_TDH    0x3810
#define E_TDT    0x3818
#define E_RAL    0x5400
#define E_RAH    0x5404

#define E_RX_DESC 32
#define E_TX_DESC 8
#define E_BUF_SZ  2048

static u32 e_mmio;
static u8 e_dev;
static int e_ready;
static u8 e_mac[6];
static int e_rtl;   /* 1 — работает RTL8139, 0 — e1000 */

struct e_desc {
    u32 addr_lo;
    u32 addr_hi;
    u16 len;
    u8 csum;
    u8 cmd;
    u8 status;
    u8 css;
    u16 special;
};

static struct e_desc e_rx[E_RX_DESC + 1];
static struct e_desc *e_rxp;
static struct e_desc e_tx[E_TX_DESC] __attribute__((aligned(4096)));
static u8 e_rxbuf[E_RX_DESC * E_BUF_SZ + 16];
static u8 *e_rxbp;
static u8 e_txbuf[E_TX_DESC * E_BUF_SZ + 16];
static u8 *e_txbp;
static u16 e_rx_cur, e_tx_cur;
static u32 e_tx_ok, e_tx_last;

static inline u32 erd(u32 reg) { return *(volatile u32 *)(e_mmio + reg); }
static inline void ewr(u32 reg, u32 v) { *(volatile u32 *)(e_mmio + reg) = v; }

static int e1000_find(void)
{
    u8 dev;
    for (dev = 0; dev < 32; dev++) {
        u32 id = pci_cfg(dev, 0x00);
        u16 vend = (u16)(id & 0xFFFF);
        u16 did = (u16)(id >> 16);
        if (vend == 0x8086 && (did == 0x100E || did == 0x100F ||
                               did == 0x10D3 || did == 0x153A)) {
            u32 bar = pci_cfg(dev, 0x10) & 0xFFFFFFF0u;
            u32 bar_hi = pci_cfg(dev, 0x14);
            u32 cmd = pci_cfg(dev, 0x04);
            pci_cmd_w(dev, (u16)((cmd | 0x06) & ~0x01u));
            cmd = pci_cfg(dev, 0x04);
            net_trace("CMD=");
            net_trace_u32(cmd);
            if (!bar)
                return 0;
            e_mmio = bar;
            e_dev = dev;
            net_trace("BAR0=");
            net_trace_u32(bar);
            net_trace("BAR1=");
            net_trace_u32(bar_hi);
            paging_map_mmio(bar);
            net_trace("PDE=");
            net_trace_u32(paging_mmio_entry(bar));
            net_trace("STATUS=");
            net_trace_u32(erd(E_STATUS));
            return 1;
        }
    }
    return 0;
}

static void e1000_read_mac(void)
{
    u32 ral = erd(E_RAL), rah = erd(E_RAH);
    e_mac[0] = (u8)ral;
    e_mac[1] = (u8)(ral >> 8);
    e_mac[2] = (u8)(ral >> 16);
    e_mac[3] = (u8)(ral >> 24);
    e_mac[4] = (u8)rah;
    e_mac[5] = (u8)(rah >> 8);
}

static int e1000_init(void)
{
    int i;

    if (e_ready)
        return 1;
    net_trace("[e1000] найдено\n");
    if (!e1000_find())
        return 0;

    ewr(E_CTRL, erd(E_CTRL) | 0x04000000u);
    for (i = 0; i < 1000000; i++)
        if (!(erd(E_CTRL) & 0x04000000u))
            break;

    ewr(E_CTRL, erd(E_CTRL) | 0x00000040u); /* SLU: link up */
    net_trace("CTRL=");
    net_trace_u32(erd(E_CTRL));
    net_trace("[e1000] сброс ок\n");
    e1000_read_mac();
    /* RAR0: адрес валиден + приём юникаста */
    ewr(E_RAL, (u32)e_mac[0] | ((u32)e_mac[1] << 8) |
               ((u32)e_mac[2] << 16) | ((u32)e_mac[3] << 24));
    ewr(E_RAH, ((u32)e_mac[4] | ((u32)e_mac[5] << 8)) | 0x80000000u);

    e_rxp = (struct e_desc *)(((u32)e_rx + 15u) & ~15u);
    e_rxbp = (u8 *)(((u32)e_rxbuf + 15u) & ~15u);
    e_txbp = (u8 *)(((u32)e_txbuf + 15u) & ~15u);
    for (i = 0; i < E_RX_DESC; i++) {
        e_rxp[i].addr_lo = (u32)(e_rxbp + (u32)i * E_BUF_SZ);
        e_rxp[i].addr_hi = 0;
        e_rxp[i].status = 0;
    }
    ewr(E_RDBAL, (u32)e_rxp);
    ewr(E_RDBAH, 0);
    ewr(E_RDLEN, E_RX_DESC * sizeof(struct e_desc));
    ewr(E_RDH, 0);
    ewr(E_RCTL, 0x0400801Au); /* EN|UPE|MPE|BAM|SECRC — promisc */
    ewr(E_RDT, E_RX_DESC - 1);
    net_trace("RCTL1=");
    net_trace_u32(erd(E_RCTL));
    net_trace("[e1000] RX ок\n");

    for (i = 0; i < E_TX_DESC; i++) {
        e_tx[i].addr_lo = (u32)(e_txbp + (u32)i * E_BUF_SZ);
        e_tx[i].addr_hi = 0;
        e_tx[i].status = 1;
    }
    ewr(E_TDBAL, (u32)e_tx);
    ewr(E_TDBAH, 0);
    ewr(E_TDLEN, sizeof e_tx);
    ewr(E_TDH, 0);
    ewr(E_TDT, 0);
    ewr(E_TCTL, 0x0004000Au);

    e_rx_cur = 0;
    e_tx_cur = 0;
    e_ready = 1;
    net_trace("[e1000] готов\n");
    return 1;
}

static int e1000_send(const u8 *frame, u32 len)
{
    struct e_desc *d;
    u32 i;

    if (len > E_BUF_SZ)
        return 0;
    if (!(e_tx[e_tx_cur].status & 1))
        return 0;
    d = &e_tx[e_tx_cur];
    for (i = 0; i < len; i++)
        e_txbp[(u32)e_tx_cur * E_BUF_SZ + i] = frame[i];
    d->len = (u16)len;
    d->csum = 0;
    d->css = 0;
    d->special = 0;
    d->status = 0;
    d->cmd = 0x0B; /* EOP | IFCS | RS */
    ewr(E_TDT, (e_tx_cur + 1) % E_TX_DESC);
    for (i = 0; i < 1000000; i++)
        if (e_tx[e_tx_cur].status & 1) {
            e_tx_ok++;
            break;
        }
    e_tx_last = (u32)d->status;
    e_tx_cur = (u16)((e_tx_cur + 1) % E_TX_DESC);
    return 1;
}

static int e1000_poll(void)
{
    struct e_desc *d = &e_rxp[e_rx_cur];
    u16 len, i;

    if (!(d->status & 1))
        return 0;
    len = d->len;
    n_rx_frames++;
    n_rx_last = len;
    if (len >= 42 && len <= E_BUF_SZ) {
        u8 *f = e_rxbp + (u32)e_rx_cur * E_BUF_SZ;
        if (f[12] == 0x08 && f[13] == 0x06) {
            u16 op = (u16)((f[20] << 8) | f[21]);
            if (op == 2) {
                int k;
                arp_reply = 1;
                for (k = 0; k < 6; k++)
                    arp_mac[k] = f[22 + k];
                arp_ip = ((u32)f[28] << 24) | ((u32)f[29] << 16) |
                         ((u32)f[30] << 8) | f[31];
            }
        }
        if (f[12] == 0x08 && f[13] == 0x00 && f[23] == 1 && f[34] == 0)
            ping_reply = 1;
        if (f[12] == 0x08 && f[13] == 0x00 && f[23] == 6) {
            n_ip6++;
            tcp_input(f, len);
        }
        if (f[12] == 0x08 && f[13] == 0x00 && f[23] == 17)
            udp_input(f, len);
    }
    d->status = 0;
    ewr(E_RDT, e_rx_cur);
    e_rx_cur = (u16)((e_rx_cur + 1) % E_RX_DESC);
    (void)i;
    return 1;
}

int net_init(void)
{
    u32 t;

    if (ready)
        return 1;
    if (!find_nic()) {
        if (e1000_init()) {
            e_rtl = 0;
            ready = 1;
            for (t = 0; t < 6; t++)
                mac[t] = e_mac[t];
            return 1;
        }
        return 0;
    }
    e_rtl = 1;

    cr_before = ninb(io + R_CR);
    (void)cr_before;
    noutb(io + R_CR, 0x00);
    delay_loop(200000);
    cr_a = ninb(io + R_CR);

    noutb(io + R_CONFIG1, 0x00);
    noutw(io + R_IMR, 0x0005);
    noutl(io + R_RBSTART, (u32)rxbuf);
    net_trace("2imr="); net_trace_u32(ninb(io + R_CR));
    noutl(io + 0x40, 0x03000700); /* TxConfig: IFG 3, DMA burst 7 */
    noutl(io + R_RCR, 0x00000087);
    net_trace("3rcr="); net_trace_u32(ninb(io + R_CR));
    net_trace("4tsd="); net_trace_u32(ninb(io + R_CR));
    noutl(io + R_TSD0, 0);
    rx_off = 0;
    net_trace("5capr="); net_trace_u32(ninb(io + R_CR));
    noutw(io + R_CAPR, (u16)0xFFF0);
    noutb(io + R_CR, CR_TE | CR_RE);
    delay_loop(50000);
    cr_b = ninb(io + R_CR);
    if (ninb(io + R_CR) & CR_RST) {
        noutb(io + R_CR, 0x00);
        delay_loop(200000);
        noutb(io + R_CR, CR_TE | CR_RE);
        delay_loop(50000);
    }

    for (t = 0; t < 6; t++)
        mac[t] = ninb(io + R_IDR0 + t);

    noutw(io + 0x3C, 0x0010);
    delay_loop(1000);
    net_trace("IMR=");
    net_trace_u32(ninw(io + 0x3C));
    net_trace("CR=");
    net_trace_u32(ninb(io + R_CR));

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
    if (!ready) return "нет";
    return e_rtl ? "rtl8139" : "e1000";
}

u32 net_dbg_tsd(void) { return last_tsd; }
u32 net_dbg_rx(void) { return rx_count; }
u32 net_dbg_cbr(void) { return last_cbr; }
u32 net_dbg_cr(void) { return ninb(io + R_CR); }
u32 net_dbg_rtl(int i)
{
    if (!e_rtl || !ready)
        return 0;
    if (i == 0) return ninl(io + R_RCR);
    if (i == 1) return ninw(io + 0x3E);
    if (i == 2) return ninw(io + R_CBR);
    if (i == 3) return ninw(io + R_CAPR);
    return 0;
}
u32 net_dbg_raw(u32 i) { return (u32)((u8 *)e_rxp)[i]; }
u32 net_dbg_cmd(void) { return pci_cfg(e_dev, 0x04); }
u32 net_dbg_rdbal(void) { return erd(E_RDBAL); }
u32 net_dbg_rxaddr(void) { return (u32)e_rx; }
u32 net_dbg_rxpadr(void) { return (u32)e_rxp; }
u32 net_dbg_rdlen(void) { return erd(E_RDLEN); }
u32 net_dbg_rctl(void) { return erd(E_RCTL); }
u32 net_dbg_rdh(void) { return erd(E_RDH); }
u32 net_dbg_rdt(void) { return erd(E_RDT); }
u32 net_dbg_rxst(void) { return (erd(E_RDH) << 8) | (u32)(e_rxp[0].status); }
u32 net_dbg_tx(void) { return e_tx_ok; }
u32 net_dbg_txlast(void) { return e_tx_last; }
u32 net_dbg_cr0(void) { return cr_before; }
u32 net_dbg_cra(void) { return cr_a; }
u32 net_dbg_crb(void) { return cr_b; }

int net_send_frame(const u8 *frame, u32 len)
{
    u32 i;

    if (!ready || len > sizeof txbuf)
        return 0;
    if (!e_rtl)
        return e1000_send(frame, len);
    for (i = 0; i < len; i++)
        txbuf[i] = frame[i];

    {
        static u16 tx_idx;
        u16 reg = (u16)(tx_idx * 4);
        u32 st = 0;

        noutl(io + 0x20 + reg, (u32)txbuf);
        noutl(io + 0x10 + reg, len & 0x1FFF);
        for (i = 0; i < 100000; i++) {
            st = ninl(io + 0x10 + reg);
            if (st & 0x8000)
                break;
        }
        last_tsd = st;
        tx_idx = (u16)((tx_idx + 1) & 3);
        return (st & 0x8000) ? 1 : 0;
    }
}

int net_poll_rx(void)
{
    u16 cbr, len;
    u8 *p;
    u16 status;

    if (!ready)
        return 0;
    if (!e_rtl)
        return e1000_poll();
    cbr = ninw(io + R_CBR);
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
            if (op == 2) {
                int k;
                arp_reply = 1;
                for (k = 0; k < 6; k++)
                    arp_mac[k] = f[22 + k];
                arp_ip = ((u32)f[28] << 24) | ((u32)f[29] << 16) |
                         ((u32)f[30] << 8) | f[31];
            }
        }
        if (f[12] == 0x08 && f[13] == 0x00 && f[23] == 1 && f[34] == 0)
            ping_reply = 1;
        if (f[12] == 0x08 && f[13] == 0x00 && f[23] == 6) {
            n_ip6++;
            tcp_input(f, len);
        }
        if (f[12] == 0x08 && f[13] == 0x00 && f[23] == 17)
            udp_input(f, len);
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


static u16 ip_sum(const u8 *p, int n)
{
    u32 sum = 0;
    int i;
    for (i = 0; i + 1 < n; i += 2)
        sum += (u32)((p[i] << 8) | p[i + 1]);
    if (n & 1)
        sum += (u32)p[n - 1] << 8;
    while (sum >> 16)
        sum = (sum & 0xFFFF) + (sum >> 16);
    return (u16)~sum;
}

/* Отправляет UDP на 10.0.2.2:9 broadcast-кадром и ждёт любой входящий. */
int net_rx_probe(void)
{
    u8 f[64];
    u32 i;

    if (!ready)
        return 0;
    for (i = 0; i < 64; i++)
        f[i] = 0;
    for (i = 0; i < 6; i++)
        f[i] = 0xFF;
    for (i = 0; i < 6; i++)
        f[6 + i] = mac[i];
    f[12] = 0x08; f[13] = 0x00;
    /* IPv4 */
    f[14] = 0x45;
    f[16] = 0x00; f[17] = 32;          /* total = 20 + 8 + 4 */
    f[18] = 0x12; f[19] = 0x34;
    f[22] = 64;                        /* TTL */
    f[23] = 17;                        /* UDP */
    f[26] = 10; f[27] = 0; f[28] = 2; f[29] = 15;
    f[30] = 10; f[31] = 0; f[32] = 2; f[33] = 2;
    {
        u16 c = ip_sum(f + 14, 20);
        f[24] = (u8)(c >> 8);
        f[25] = (u8)c;
    }
    /* UDP */
    f[34] = 0x04; f[35] = 0xD2;        /* 1234 */
    f[36] = 0x00; f[37] = 0x09;        /* 9 */
    f[38] = 0x00; f[39] = 12;
    f[40] = 0; f[41] = 0;
    f[42] = 'K'; f[43] = 'O';

    net_send_frame(f, 44);
    for (i = 0; i < 100000; i++) {
        while (net_poll_rx())
            return 1;
    }
    return 0;
}


/* ---------- минимальный TCP-клиент ---------- */

static u32 t_seq, t_ack;
static u16 t_sport, t_rport;
static u32 t_rip;
static int t_syn_ok, t_fin;
static u8 t_rx[2048];
static u32 t_rxlen;

static u16 csum16(const u8 *p, int n)
{
    u32 sum = 0;
    int i;
    for (i = 0; i + 1 < n; i += 2)
        sum += (u32)((p[i] << 8) | p[i + 1]);
    if (n & 1)
        sum += (u32)p[n - 1] << 8;
    while (sum >> 16)
        sum = (sum & 0xFFFF) + (sum >> 16);
    return (u16)~sum;
}

static u16 tcp_csum(const u8 *seg, int n, u32 src, u32 dst)
{
    u8 ph[12];
    u32 sum = 0;
    int i;

    ph[0] = (u8)(src >> 24); ph[1] = (u8)(src >> 16);
    ph[2] = (u8)(src >> 8);  ph[3] = (u8)src;
    ph[4] = (u8)(dst >> 24); ph[5] = (u8)(dst >> 16);
    ph[6] = (u8)(dst >> 8);  ph[7] = (u8)dst;
    ph[8] = 0; ph[9] = 6;
    ph[10] = (u8)(n >> 8); ph[11] = (u8)n;

    for (i = 0; i + 1 < n; i += 2)
        sum += (u32)((seg[i] << 8) | seg[i + 1]);
    if (n & 1)
        sum += (u32)seg[n - 1] << 8;
    for (i = 0; i < 12; i += 2)
        sum += (u32)((ph[i] << 8) | ph[i + 1]);
    while (sum >> 16)
        sum = (sum & 0xFFFF) + (sum >> 16);
    return (u16)~sum;
}

static int tcp_send(u8 flags, const u8 *data, u32 len)
{
    u8 f[14 + 20 + 20 + 256];
    u32 i, total = 20 + 20 + len;
    u16 sum;

    if (len > 256)
        return 0;
    for (i = 0; i < 54 + len; i++)
        f[i] = 0;
    for (i = 0; i < 6; i++)
        f[i] = arp_mac[i];
    for (i = 0; i < 6; i++)
        f[6 + i] = mac[i];
    f[12] = 0x08; f[13] = 0x00;
    f[14] = 0x45;
    f[16] = (u8)(total >> 8); f[17] = (u8)total;
    f[18] = (u8)(t_seq >> 8); f[19] = (u8)t_seq;
    f[22] = 64; f[23] = 6;
    f[26] = (u8)(my_ip >> 24); f[27] = (u8)(my_ip >> 16);
    f[28] = (u8)(my_ip >> 8); f[29] = (u8)my_ip;
    f[30] = (u8)(t_rip >> 24); f[31] = (u8)(t_rip >> 16);
    f[32] = (u8)(t_rip >> 8); f[33] = (u8)t_rip;
    sum = ip_sum(f + 14, 20);
    f[24] = (u8)(sum >> 8); f[25] = (u8)sum;

    f[34] = (u8)(t_sport >> 8); f[35] = (u8)t_sport;
    f[36] = (u8)(t_rport >> 8); f[37] = (u8)t_rport;
    f[38] = (u8)(t_seq >> 24); f[39] = (u8)(t_seq >> 16);
    f[40] = (u8)(t_seq >> 8); f[41] = (u8)t_seq;
    f[42] = (u8)(t_ack >> 24); f[43] = (u8)(t_ack >> 16);
    f[44] = (u8)(t_ack >> 8); f[45] = (u8)t_ack;
    f[46] = 0x50; f[47] = flags;
    f[48] = 0x20; f[49] = 0x00;
    f[50] = 0; f[51] = 0; f[52] = 0; f[53] = 0;
    for (i = 0; i < len; i++)
        f[54 + i] = data[i];

    sum = tcp_csum(f + 34, 20 + len, my_ip, t_rip);
    f[50] = (u8)(sum >> 8); f[51] = (u8)sum;

    return net_send_frame(f, 54 + len);
}

static void tcp_input(const u8 *f, u32 n)
{
    u32 ihl, off, seq, ack, plen;
    u8 flags;
    const u8 *t;

    if (n < 54)
        return;
    ihl = (u32)(f[14] & 0x0F) * 4;
    if (f[23] != 6)
        return;
    off = 14 + ihl;
    if (n < off + 20)
        return;
    if (((u16)((f[off + 2] << 8) | f[off + 3])) != t_sport)
        return;
    seq = ((u32)f[off + 4] << 24) | ((u32)f[off + 5] << 16) |
          ((u32)f[off + 6] << 8) | f[off + 7];
    ack = ((u32)f[off + 8] << 24) | ((u32)f[off + 9] << 16) |
          ((u32)f[off + 10] << 8) | f[off + 11];
    flags = f[off + 13];
    plen = n - off - 20;
    n_tcp_in++;

    t = f + off + 20;
    if ((flags & 0x12) == 0x12) { /* SYN|ACK */
        t_ack = seq + 1;
        t_syn_ok = 1;
        return;
    }
    if (plen && t_rxlen + plen <= sizeof t_rx) {
        u32 i;
        for (i = 0; i < plen; i++)
            t_rx[t_rxlen + i] = t[i];
        t_rxlen += plen;
        t_ack = seq + plen;
        (void)ack;
    }
    if (flags & 0x01)
        t_fin = 1;
}

int net_http_get(u32 ip, u16 port, const char *path, u8 *out, u32 max)
{
    char req[128];
    u32 i, t, n = 0;

    if (!ready || !arp_reply)
        return 0;
    t_rip = ip;
    t_rport = port;
    t_sport = 40000 + (u16)(arp_ip & 0x3F);
    t_seq = 0x10000;
    t_ack = 0;
    t_syn_ok = 0;
    t_fin = 0;
    t_rxlen = 0;

    tcp_send(0x02, 0, 0);
    for (t = 0; t < 3000 && !t_syn_ok; t++) {
        while (net_poll_rx())
            ;
        delay_loop(500);
    }
    if (!t_syn_ok)
        return 0;

    t_seq = 0x10001;
    tcp_send(0x10, 0, 0);

    {
        const char *p = "GET ";
        const char *h = " HTTP/1.0\r\nHost: 10.0.2.2\r\n\r\n";
        u32 k = 0;
        while (*p) req[k++] = *p++;
        while (*path) req[k++] = *path++;
        while (*h) req[k++] = *h++;
        req[k] = 0;
        n = k;
    }
    tcp_send(0x18, (const u8 *)req, n);
    t_seq += n;

    for (t = 0; t < 8000 && !t_fin && t_rxlen < max; t++) {
        while (net_poll_rx())
            ;
        delay_loop(500);
    }
    for (i = 0; i < t_rxlen && i < max; i++)
        out[i] = t_rx[i];
    return t_rxlen < max ? t_rxlen : max;
}


/* ---------- UDP и DHCP ---------- */

static int udp_send(u32 dst, const u8 *dmac, u16 sport, u16 dport,
                    const u8 *data, u32 len)
{
    u8 f[14 + 20 + 8 + 700];
    u32 i, total = 8 + len;
    u16 sum;

    if (!ready || len > 700)
        return 0;
    for (i = 0; i < 42 + len; i++)
        f[i] = 0;
    for (i = 0; i < 6; i++)
        f[i] = dmac[i];
    for (i = 0; i < 6; i++)
        f[6 + i] = mac[i];
    f[12] = 0x08; f[13] = 0x00;
    f[14] = 0x45;
    f[16] = (u8)((20 + total) >> 8); f[17] = (u8)(20 + total);
    f[22] = 64; f[23] = 17;
    f[26] = (u8)(my_ip >> 24); f[27] = (u8)(my_ip >> 16);
    f[28] = (u8)(my_ip >> 8); f[29] = (u8)my_ip;
    f[30] = (u8)(dst >> 24); f[31] = (u8)(dst >> 16);
    f[32] = (u8)(dst >> 8); f[33] = (u8)dst;
    sum = ip_sum(f + 14, 20);
    f[24] = (u8)(sum >> 8); f[25] = (u8)sum;
    f[34] = (u8)(sport >> 8); f[35] = (u8)sport;
    f[36] = (u8)(dport >> 8); f[37] = (u8)dport;
    f[38] = (u8)(total >> 8); f[39] = (u8)total;
    for (i = 0; i < len; i++)
        f[42 + i] = data[i];
    return net_send_frame(f, 42 + len);
}

static void dhcp_input(const u8 *d, u32 n)
{
    u32 i, xid;
    u8 type = 0;

    if (n < 240 || d[0] != 2)
        return;
    xid = ((u32)d[4] << 24) | ((u32)d[5] << 16) | ((u32)d[6] << 8) | d[7];
    if (xid != dhcp_xid)
        return;
    n_dhcp_hdr++;
    dhcp_len = n;
    dhcp_op = d[0];
    if (n > 239)
        dhcp_ck = ((u32)d[236] << 24) | ((u32)d[237] << 16) |
                  ((u32)d[238] << 8) | d[239];
    if (!(d[236] == 63 && d[237] == 130 && d[238] == 83 && d[239] == 99))
        return;
    dhcp_yiaddr = ((u32)d[16] << 24) | ((u32)d[17] << 16) |
                  ((u32)d[18] << 8) | d[19];
    dhcp_o0 = ((u32)d[240] << 24) | ((u32)d[241] << 16) |
              ((u32)d[242] << 8) | d[243];
    dhcp_o1 = ((u32)d[244] << 24) | ((u32)d[245] << 16) |
              ((u32)d[246] << 8) | d[247];
    dhcp_o2 = ((u32)d[248] << 24) | ((u32)d[249] << 16) |
              ((u32)d[250] << 8) | d[251];
    dhcp_o3 = ((u32)d[252] << 24) | ((u32)d[253] << 16) |
              ((u32)d[254] << 8) | d[255];
    dhcp_hdr4 = ((u32)d[0] << 24) | ((u32)d[1] << 16) |
                ((u32)d[2] << 8) | d[3];
    dhcp_off = 0;
    {
        u32 j;
        for (j = 0; j + 2 < n; j++) {
            if (d[j] == 0x35 && d[j + 1] == 1 && d[j + 2] >= 1 && d[j + 2] <= 8) {
                dhcp_off = j;
                break;
            }
        }
    }
    i = 240;
    while (i < n) {
        u8 opt = d[i];
        u8 ol;
        if (opt == 255)
            break;
        if (opt == 0) { i++; continue; }
        if (i + 1 >= n)
            break;
        ol = d[i + 1];
        if (i + 2 + ol > n)
            break;
        if (opt == 53 && ol == 1)
            type = d[i + 2];
        else if (opt == 1 && ol == 4)
            dhcp_mask = ((u32)d[i + 2] << 24) | ((u32)d[i + 3] << 16) |
                        ((u32)d[i + 4] << 8) | d[i + 5];
        else if (opt == 3 && ol >= 4)
            dhcp_gw = ((u32)d[i + 2] << 24) | ((u32)d[i + 3] << 16) |
                      ((u32)d[i + 4] << 8) | d[i + 5];
        i = (u32)(i + 2 + ol);
    }
    if (type && type < 8)
        dhcp_seen[type]++;
    if (type)
        dhcp_type = (int)type;
}

static void udp_input(const u8 *f, u32 n)
{
    n_udp_in++;
    u32 ihl, off, sport, dport, plen;
    const u8 *d;

    if (n < 42)
        return;
    ihl = (u32)(f[14] & 0x0F) * 4;
    if (f[23] != 17)
        return;
    off = 14 + ihl;
    if (n < off + 8)
        return;
    sport = ((u32)f[off] << 8) | f[off + 1];
    dport = ((u32)f[off + 2] << 8) | f[off + 3];
    plen = n - off - 8;
    d = f + off + 8;
    if (sport == 67 && dport == 68)
        dhcp_input(d, plen);
}

static u32 dhcp_build(u8 *b, u8 msgtype, u32 req_ip, int with_req)
{
    u32 i;

    for (i = 0; i < 300; i++)
        b[i] = 0;
    b[0] = 1; b[1] = 1; b[2] = 6;
    b[4] = (u8)(dhcp_xid >> 24); b[5] = (u8)(dhcp_xid >> 16);
    b[6] = (u8)(dhcp_xid >> 8); b[7] = (u8)dhcp_xid;
    b[10] = 0x80; b[11] = 0x00;
    for (i = 0; i < 6; i++)
        b[28 + i] = mac[i];
    b[236] = 63; b[237] = 130; b[238] = 83; b[239] = 99;
    i = 240;
    b[i++] = 53; b[i++] = 1; b[i++] = msgtype;
    if (with_req) {
        b[i++] = 50; b[i++] = 4;
        b[i++] = (u8)(req_ip >> 24); b[i++] = (u8)(req_ip >> 16);
        b[i++] = (u8)(req_ip >> 8);  b[i++] = (u8)req_ip;
    }
    b[i++] = 55; b[i++] = 3; b[i++] = 1; b[i++] = 3; b[i++] = 6;
    b[i++] = 255;
    return i;
}

int net_dhcp(void)
{
    u8 pkt[300];
    u8 bc[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    u32 len, t;

    if (!ready)
        return 0;
    for (t = 0; t < 2000000; t++)
        __asm__ volatile("inb $0x80, %%al" ::: "al");

    len = dhcp_build(pkt, 1, 0, 0);
    {
        int round;
        for (round = 0; round < 4 && dhcp_type != 2; round++) {
            dhcp_type = 0;
            udp_send(NET_IP(255, 255, 255, 255), bc, 68, 67, pkt, len);
            for (t = 0; t < 8000 && dhcp_type != 2; t++) {
                while (net_poll_rx())
                    ;
                delay_loop(500);
            }
        }
    }
    if (dhcp_type != 2)
        return 0;

    dhcp_type = 0;
    len = dhcp_build(pkt, 3, dhcp_yiaddr, 1);
    udp_send(NET_IP(255, 255, 255, 255), bc, 68, 67, pkt, len);
    for (t = 0; t < 3000 && dhcp_type != 5; t++) {
        while (net_poll_rx())
            ;
        delay_loop(500);
    }
    if (dhcp_type != 5)
        return 0;

    my_ip = dhcp_yiaddr;
    if (dhcp_mask)
        my_mask = dhcp_mask;
    if (dhcp_gw)
        my_gw = dhcp_gw;
    arp_reply = 0;
    return 1;
}

u32 net_dhcp_dbg(int i)
{
    if (i == 0) return n_udp_in;
    if (i == 1) return n_dhcp_hdr;
    if (i == 2) return (u32)dhcp_type;
    if (i == 3) return n_rx_frames;
    if (i == 4) return n_rx_last;
    if (i == 5) return dhcp_ck;
    if (i == 6) return dhcp_len;
    if (i == 7) return dhcp_seen[2];
    if (i == 8) return dhcp_seen[5];
    if (i == 9) return dhcp_seen[1];
    if (i == 10) return dhcp_o0;
    if (i == 11) return dhcp_o1;
    if (i == 12) return dhcp_o2;
    if (i == 13) return dhcp_o3;
    if (i == 14) return dhcp_off;
    if (i == 15) return dhcp_hdr4;
    return 0;
}

u32 net_local_ip(void) { return my_ip; }
u32 net_mask(void) { return my_mask; }
u32 net_gw(void) { return my_gw; }

int net_ping(u32 ip)
{
    u8 f[64];
    u32 i, t;
    u16 sum;

    if (!ready || !arp_reply)
        return 0;
    for (i = 0; i < 14 + 20 + 12; i++)
        f[i] = 0;
    for (i = 0; i < 6; i++)
        f[i] = arp_mac[i];
    for (i = 0; i < 6; i++)
        f[6 + i] = mac[i];
    f[12] = 0x08; f[13] = 0x00;
    f[14] = 0x45;
    f[16] = 0; f[17] = 32;
    f[18] = 0x77; f[19] = 0x01;
    f[22] = 64;
    f[23] = 1;
    f[26] = (u8)(my_ip >> 24); f[27] = (u8)(my_ip >> 16);
    f[28] = (u8)(my_ip >> 8);  f[29] = (u8)my_ip;
    f[30] = (u8)(ip >> 24); f[31] = (u8)(ip >> 16);
    f[32] = (u8)(ip >> 8);  f[33] = (u8)ip;
    sum = ip_sum(f + 14, 20);
    f[24] = (u8)(sum >> 8); f[25] = (u8)sum;
    f[34] = 8; f[35] = 0; f[36] = 0; f[37] = 0;
    f[38] = 0x12; f[39] = 0x34; f[40] = 0; f[41] = 1;
    sum = ip_sum(f + 34, 8);
    f[36] = (u8)(sum >> 8); f[37] = (u8)sum;

    ping_reply = 0;
    if (!net_send_frame(f, 42))
        return 0;
    for (t = 0; t < 4000; t++) {
        while (net_poll_rx())
            ;
        if (ping_reply)
            return 1;
        delay_loop(500);
    }
    return 0;
}

u32 net_dbg_tcp(int i)
{
    if (i == 0) return n_ip6;
    if (i == 1) return n_tcp_in;
    if (i == 2) return (u32)t_syn_ok;
    if (i == 3) return (u32)t_rxlen;
    if (i == 4) return (u32)e_rx_cur;
    return 0;
}

int net_arp_probe(u32 ip, u32 wa_ms)
{
    u8 f[64];
    u32 i, target = ip;
    u32 t;

    if (!net_init())
        return 0;
    if (!e_rtl) {
        u32 c = pci_cfg(e_dev, 0x04);
        pci_cmd_w(e_dev, (u16)(c | 0x06));
    }
    arp_reply = 0;

    for (i = 0; i < 6; i++)
        f[i] = 0xFF;
    for (i = 0; i < 6; i++)
        f[6 + i] = mac[i];
    f[12] = 0x08; f[13] = 0x06;
    f[14] = 0x00; f[15] = 0x01;
    f[16] = 0x08; f[17] = 0x00;
    f[18] = 6;
    f[19] = 4;
    f[20] = 0x00; f[21] = 0x01;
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

    if (!e_rtl) {
        delay_loop(40000000); /* ждём снятия flush-timer после init */
        ewr(E_RCTL, 0);
        ewr(E_RDBAL, (u32)e_rxp);
        ewr(E_RDBAH, 0);
        ewr(E_RDLEN, E_RX_DESC * 16);
        ewr(E_RDH, 0);
        ewr(E_RCTL, 0x0400801Au);
        ewr(E_RDT, E_RX_DESC - 1);
        delay_loop(40000000);
        net_trace("pre send: RCTL=");
        net_trace_u32(erd(E_RCTL));
        net_trace("CMD=");
        net_trace_u32(pci_cfg(e_dev, 0x04));
    }
    {
        int round;
        for (round = 0; round < 5; round++) {
            if (!net_send_frame(f, 42))
                return 0;
            for (t = 0; t < wa_ms / 5 + 1; t++) {
                while (net_poll_rx())
                    ;
                if (arp_reply)
                    return 1;
                delay_loop(2000);
            }
        }
    }
    (void)rd32;
    return 0;
}
