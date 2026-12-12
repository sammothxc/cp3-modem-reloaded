// SLIP gateway glue on the Pico: lwIP input hook, packet output to WiFi, and the
// queue of packets waiting to go down the SLIP link. The NAT itself is nat.c.
// Everything runs on core 0 (lwIP poll mode), so no locking is needed.
#include <stdio.h>
#include <string.h>

#include "gw_hooks.h"
#include "hal.h"
#include "lwip/dns.h"
#include "lwip/ip4_addr.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "nat.h"
#include "pico/cyw43_arch.h"

_Static_assert(HAL_PKT_MAX == GW_PKT_MAX, "packet buffer sizes must match");

#define QN 8  // ELKS's TCP window is 4380 bytes: ~5 full packets in flight
static struct {
    uint16_t len;
    uint8_t d[GW_MTU];
} q[QN];
static unsigned q_head, q_count, q_drops;
static bool active;
static uint8_t buf[GW_PKT_MAX];

static struct netif *sta(void) { return &cyw43_state.netif[CYW43_ITF_STA]; }

static bool wan_up(void) {
    struct netif *n = sta();
    return netif_is_up(n) && netif_is_link_up(n) && !ip4_addr_isany_val(*netif_ip4_addr(n));
}

static void refresh_wan(void) {
    uint32_t ip = 0, dns = 0;
    if (wan_up()) {
        ip = lwip_ntohl(ip4_addr_get_u32(netif_ip4_addr(sta())));
        const ip_addr_t *d = dns_getserver(0);
        if (d) dns = lwip_ntohl(ip4_addr_get_u32(ip_2_ip4(d)));
    }
    nat_set_wan(ip, dns);
}

static void enqueue(const uint8_t *p, size_t len) {
    if (q_count == QN || len > GW_MTU) {
        q_drops++;
        return;
    }
    unsigned i = (q_head + q_count) % QN;
    memcpy(q[i].d, p, len);
    q[i].len = (uint16_t)len;
    q_count++;
}

void hal_gw_start(void) {
    nat_init();
    q_head = q_count = q_drops = 0;
    refresh_wan();
    active = true;
}

void hal_gw_stop(void) {
    active = false;
    q_count = 0;
}

void hal_gw_forwards(const uint16_t *ports, int n) { nat_set_forwards(ports, n); }

void hal_gw_send(const uint8_t *pkt, size_t len) {
    if (!active || len > sizeof buf) return;
    memcpy(buf, pkt, len);
    refresh_wan();
    int r = nat_from_lan(buf, &len, sizeof buf, hal_millis());
    if (r == NAT_LAN) {
        enqueue(buf, len);
    } else if (r == NAT_WAN) {
        struct pbuf *p = pbuf_alloc(PBUF_IP, (u16_t)len, PBUF_RAM);  // room for the Ethernet header
        if (!p) {
            nat_stats.dropped++;
            return;
        }
        pbuf_take(p, buf, (u16_t)len);
        ip4_addr_t dst;
        memcpy(&dst.addr, buf + 16, 4);  // already network order
        struct netif *n = sta();
        if (n->output(n, p, &dst) != ERR_OK) nat_stats.dropped++;  // etharp_output: ARP + router
        pbuf_free(p);
    }
}

size_t hal_gw_recv(uint8_t *out, size_t max) {
    if (!q_count) return 0;
    size_t n = q[q_head].len;
    if (n > max) n = 0;  // can't happen (max = HAL_PKT_MAX); drop it
    else memcpy(out, q[q_head].d, n);
    q_head = (q_head + 1) % QN;
    q_count--;
    return n;
}

// Called by lwIP for every IPv4 packet from WiFi, before its own processing.
// Return 1 = consumed (we free the pbuf), 0 = lwIP handles it as usual.
int gw_ip4_input_hook(struct pbuf *p, struct netif *inp) {
    if (!active || inp != sta() || p->tot_len < 20 || p->tot_len > sizeof buf) return 0;
    uint8_t h[20];
    if (pbuf_copy_partial(p, h, 20, 0) != 20) return 0;
    if (h[9] != 1 && h[9] != 6 && h[9] != 17) return 0;  // ICMP, TCP, UDP only
    if (memcmp(h + 16, &netif_ip4_addr(inp)->addr, 4) != 0) return 0;
    size_t len = pbuf_copy_partial(p, buf, p->tot_len, 0);
    refresh_wan();
    int r = nat_from_wan(buf, &len, hal_millis());
    if (r == NAT_PASS) return 0;
    if (r == NAT_LAN) enqueue(buf, len);
    pbuf_free(p);
    return 1;
}

void hal_gw_stats(char *out, size_t len) {
    uint32_t c = nat_client_ip();
    snprintf(out, len,
             "slip: %s, ELKS %lu.%lu.%lu.%lu, %d conns, from ELKS %lu, to WiFi %lu, "
             "to ELKS %lu, local %lu, dropped %lu+%u",
             active ? (wan_up() ? "on" : "on (WiFi down)") : "off", (unsigned long)(c >> 24),
             (unsigned long)(c >> 16 & 255), (unsigned long)(c >> 8 & 255),
             (unsigned long)(c & 255), active ? nat_active(hal_millis()) : 0,
             (unsigned long)nat_stats.lan_in, (unsigned long)nat_stats.wan_out,
             (unsigned long)nat_stats.wan_in, (unsigned long)nat_stats.local,
             (unsigned long)nat_stats.dropped, q_drops);
}
