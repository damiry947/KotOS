#ifndef KOTOS_NET_H
#define KOTOS_NET_H

#include "types.h"

#define NET_IP(a, b, c, d) \
    (((u32)(a) << 24) | ((u32)(b) << 16) | ((u32)(c) << 8) | (u32)(d))

/* Инициализация NIC (RTL8139). 1 — устройство найдено. */
int net_init(void);

int net_link_up(void);
void net_mac(u8 out[6]);
const char *net_driver_name(void);

/* Шлёт ARP-запрос и ждёт ответ; wa_ms — сколько ждать. 1 — ответ получен. */
int net_arp_probe(u32 ip, u32 wa_ms);
int net_rx_probe(void);
int net_ping(u32 ip);
int net_dhcp(void);
u32 net_dhcp_dbg(int i);
u32 net_local_ip(void);
u32 net_mask(void);
u32 net_gw(void);
u32 net_dbg_tcp(int i);
int net_http_get(u32 ip, u16 port, const char *path, u8 *out, u32 max);

/* Сырой кадр: 1 — отправлен. */
int net_send_frame(const u8 *frame, u32 len);

/* Разобрать один принятый кадр. Вызывать в цикле, пока 1. */
int net_poll_rx(void);
u32 net_dbg_tsd(void);
u32 net_dbg_rx(void);
u32 net_dbg_cbr(void);
u32 net_dbg_cr(void);
u32 net_dbg_rtl(int i);
u32 net_dbg_raw(u32 i);
u32 net_dbg_cmd(void);
u32 net_dbg_rdbal(void);
u32 net_dbg_rxaddr(void);
u32 net_dbg_rxpadr(void);
u32 net_dbg_rdlen(void);
u32 net_dbg_rctl(void);
u32 net_dbg_rdh(void);
u32 net_dbg_rdt(void);
u32 net_dbg_rxst(void);
u32 net_dbg_tx(void);
u32 net_dbg_txlast(void);
u32 net_dbg_cr0(void);
u32 net_dbg_cra(void);
u32 net_dbg_crb(void);

#endif
