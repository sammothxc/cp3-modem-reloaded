// SLIP gateway core (see nat.h).
//
// Checksums are updated incrementally (RFC 1624), never recomputed: a packet
// damaged on the serial line keeps a bad TCP/UDP checksum and the far end drops
// it, instead of the gateway "blessing" the damage with a fresh checksum.
#include "nat.h"

#include <stdbool.h>
#include <string.h>

typedef struct {
    uint8_t proto, flags;
    uint16_t lan_port;   // ELKS port (ICMP: echo id)
    uint16_t peer_port;  // remote port (ICMP: 0)
    uint16_t wan_port;   // our port on WiFi (ICMP: echo id)
    uint32_t lan_ip;     // ELKS address
    uint32_t peer_lan;   // remote address as ELKS sees it
    uint32_t peer_wan;   // remote address on WiFi (differs for the DNS forwarder)
    uint32_t last_ms;
} ent_t;

enum { F_USED = 1, F_FIN_LAN = 2, F_FIN_WAN = 4, F_RST = 8, F_SEEN_WAN = 16 };
enum { P_ICMP = 1, P_TCP = 6, P_UDP = 17 };

static ent_t tab[NAT_ENTRIES];
static uint32_t wan_ip, wan_dns, client_ip;
static uint16_t fwd[NAT_NFWD];
static uint16_t next_port;
nat_stats_t nat_stats;

// ------------------------------------------------------------------ bytes + checksums
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static void put16(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}
static uint32_t get32(const uint8_t *p) { return (uint32_t)get16(p) << 16 | get16(p + 2); }
static void put32(uint8_t *p, uint32_t v) {
    put16(p, v >> 16);
    put16(p + 2, v & 0xFFFF);
}

static uint32_t sum_bytes(uint32_t s, const uint8_t *p, size_t n) {
    for (; n > 1; p += 2, n -= 2) s += get16(p);
    if (n) s += (uint32_t)p[0] << 8;
    return s;
}
static uint16_t fold(uint32_t s) {
    while (s >> 16) s = (s & 0xFFFF) + (s >> 16);
    return (uint16_t)~s;
}

// RFC 1624 eqn. 3: HC' = ~(~HC + ~m + m')
static void adj16(uint8_t *ck, uint16_t old, uint16_t nw) {
    uint32_t s = (uint16_t)~get16(ck);
    s += (uint16_t)~old;
    s += nw;
    put16(ck, fold(s));
}
static void adj32(uint8_t *ck, uint32_t old, uint32_t nw) {
    adj16(ck, (uint16_t)(old >> 16), (uint16_t)(nw >> 16));
    adj16(ck, (uint16_t)old, (uint16_t)nw);
}

// ------------------------------------------------------------------ table
static uint32_t timeout_ms(const ent_t *e) {
    if (e->proto == P_ICMP) return 30000;
    if (e->proto == P_UDP) return 120000;
    if (e->flags & F_RST) return 5000;
    if ((e->flags & (F_FIN_LAN | F_FIN_WAN)) == (F_FIN_LAN | F_FIN_WAN)) return 10000;
    if (!(e->flags & F_SEEN_WAN)) return 60000;  // SYN sent, no answer yet
    return 2u * 3600u * 1000u;                   // idle telnet sessions stay up
}
static bool live(const ent_t *e, uint32_t now) {
    return (e->flags & F_USED) && now - e->last_ms < timeout_ms(e);
}

static bool is_fwd(uint16_t port) {
    for (int i = 0; i < NAT_NFWD; i++)
        if (fwd[i] && fwd[i] == port) return true;
    return false;
}

static ent_t *find_lan(uint8_t proto, uint32_t lip, uint16_t lport, uint32_t peer, uint16_t pport,
                       uint32_t now) {
    for (int i = 0; i < NAT_ENTRIES; i++) {
        ent_t *e = &tab[i];
        if (live(e, now) && e->proto == proto && e->lan_ip == lip && e->lan_port == lport &&
            e->peer_lan == peer && e->peer_port == pport)
            return e;
    }
    return NULL;
}

static ent_t *find_wan(uint8_t proto, uint16_t wport, uint32_t peer, uint16_t pport, uint32_t now) {
    for (int i = 0; i < NAT_ENTRIES; i++) {
        ent_t *e = &tab[i];
        if (live(e, now) && e->proto == proto && e->wan_port == wport && e->peer_wan == peer &&
            e->peer_port == pport)
            return e;
    }
    return NULL;
}

static bool port_used(uint8_t proto, uint16_t port, uint32_t now) {
    if (proto != P_ICMP && is_fwd(port)) return true;
    for (int i = 0; i < NAT_ENTRIES; i++)
        if (live(&tab[i], now) && tab[i].proto == proto && tab[i].wan_port == port) return true;
    return false;
}

static int new_port(uint8_t proto, uint32_t now) {
    for (unsigned tries = 0; tries <= NAT_PORT_HI - NAT_PORT_LO; tries++) {
        uint16_t p = next_port;
        next_port = (uint16_t)(next_port >= NAT_PORT_HI ? NAT_PORT_LO : next_port + 1u);
        if (!port_used(proto, p, now)) return p;
    }
    return -1;
}

static ent_t *alloc(uint32_t now) {  // a free or expired slot, else the least recently used
    ent_t *best = &tab[0];
    for (int i = 0; i < NAT_ENTRIES; i++) {
        if (!live(&tab[i], now)) return &tab[i];
        if (now - tab[i].last_ms > now - best->last_ms) best = &tab[i];
    }
    return best;
}

// ------------------------------------------------------------------ TCP details
static void clamp_mss(uint8_t *t, size_t tlen) {
    size_t doff = (size_t)(t[12] >> 4) * 4;
    if (doff < 20 || doff > tlen) return;
    for (size_t i = 20; i < doff;) {
        uint8_t k = t[i];
        if (k == 0) break;
        if (k == 1) {
            i++;
            continue;
        }
        if (i + 1 >= doff) break;
        uint8_t l = t[i + 1];
        if (l < 2 || i + l > doff) break;
        if (k == 2 && l == 4) {
            uint16_t m = get16(t + i + 2), lim = GW_MTU - 40;
            if (m > lim) {
                put16(t + i + 2, lim);
                if ((i + 2) & 1)  // value straddles 16-bit words: adjust byte-swapped
                    adj16(t + 16, (uint16_t)(m << 8 | m >> 8), (uint16_t)(lim << 8 | lim >> 8));
                else
                    adj16(t + 16, m, lim);
            }
        }
        i += l;
    }
}

static void tcp_track(ent_t *e, uint8_t *t, size_t tlen, uint8_t fin_flag) {
    uint8_t f = t[13];
    if (f & 0x04) e->flags |= F_RST;
    if (f & 0x01) e->flags |= fin_flag;
    if (f & 0x02) {
        clamp_mss(t, tlen);
        e->flags &= (uint8_t)~(F_FIN_LAN | F_FIN_WAN | F_RST);  // a new connection on a reused tuple
    }
}

// ------------------------------------------------------------------ local services
static int echo_reply(uint8_t *pkt, size_t *plen, size_t len, uint8_t *icmp) {
    uint32_t s = get32(pkt + 12), d = get32(pkt + 16);
    put32(pkt + 12, d);  // swapping the addresses leaves the header checksum valid
    put32(pkt + 16, s);
    adj16(icmp + 2, (uint16_t)(8 << 8 | icmp[1]), icmp[1]);
    icmp[0] = 0;
    *plen = len;
    nat_stats.local++;
    return NAT_LAN;
}

// Minimal DHCP server: DISCOVER -> OFFER, REQUEST -> ACK, always 10.0.2.15.
// (ktcp asks for mask/router/DNS/lease; it uses mask and router.)
static int dhcp(uint8_t *pkt, size_t *plen, size_t cap, const uint8_t *udp, size_t ulen) {
    const uint8_t *b = udp + 8;
    size_t blen = ulen - 8;
    if (ulen < 8 + 240 || b[0] != 1 || get32(b + 236) != 0x63825363u) return NAT_DROP;
    int type = 0;
    for (size_t i = 240; i < blen;) {
        uint8_t k = b[i];
        if (k == 255) break;
        if (k == 0) {
            i++;
            continue;
        }
        if (i + 1 >= blen || i + 2 + b[i + 1] > blen) break;
        if (k == 53 && b[i + 1] >= 1) type = b[i + 2];
        i += 2u + b[i + 1];
    }
    uint8_t reply = type == 1 ? 2 : type == 3 ? 5 : 0;
    if (!reply) return NAT_DROP;

    uint8_t xid[4], flags[2], giaddr[4], chaddr[16];  // copy before overwriting the buffer
    memcpy(xid, b + 4, 4);
    memcpy(flags, b + 10, 2);
    memcpy(giaddr, b + 24, 4);
    memcpy(chaddr, b + 28, 16);

    const size_t blen_out = 300, ulen_out = 8 + blen_out, tot = 20 + ulen_out;
    if (cap < tot) return NAT_DROP;
    memset(pkt, 0, tot);
    pkt[0] = 0x45;
    put16(pkt + 2, tot);
    pkt[8] = 64;
    pkt[9] = P_UDP;
    put32(pkt + 12, GW_IP);
    put32(pkt + 16, 0xFFFFFFFFu);
    put16(pkt + 10, fold(sum_bytes(0, pkt, 20)));

    uint8_t *u = pkt + 20, *o = u + 8;
    put16(u, 67);
    put16(u + 2, 68);
    put16(u + 4, ulen_out);
    o[0] = 2;  // BOOTREPLY
    o[1] = 1;
    o[2] = 6;
    memcpy(o + 4, xid, 4);
    memcpy(o + 10, flags, 2);
    put32(o + 16, GW_CLIENT_IP);  // yiaddr
    memcpy(o + 24, giaddr, 4);
    memcpy(o + 28, chaddr, 16);
    put32(o + 236, 0x63825363u);
    uint8_t *p = o + 240;
    *p++ = 53, *p++ = 1, *p++ = reply;
    *p++ = 54, *p++ = 4, put32(p, GW_IP), p += 4;
    *p++ = 51, *p++ = 4, put32(p, 86400), p += 4;
    *p++ = 1, *p++ = 4, put32(p, GW_MASK), p += 4;
    *p++ = 3, *p++ = 4, put32(p, GW_IP), p += 4;
    *p++ = 6, *p++ = 4, put32(p, GW_DNS_IP), p += 4;
    *p = 255;

    uint32_t s = sum_bytes(0, pkt + 12, 8) + P_UDP + ulen_out;
    uint16_t ck = fold(sum_bytes(s, u, ulen_out));
    put16(u + 6, ck ? ck : 0xFFFF);
    if (reply == 5) client_ip = GW_CLIENT_IP;
    *plen = tot;
    nat_stats.local++;
    return NAT_LAN;
}

// ------------------------------------------------------------------ API
void nat_init(void) {
    memset(tab, 0, sizeof tab);
    memset(&nat_stats, 0, sizeof nat_stats);
    client_ip = GW_CLIENT_IP;
    next_port = NAT_PORT_LO;
}

void nat_set_wan(uint32_t ip, uint32_t dns) {
    if (ip != wan_ip) memset(tab, 0, sizeof tab);  // new WiFi address: old mappings are dead
    wan_ip = ip;
    wan_dns = dns;
}

void nat_set_forwards(const uint16_t *ports, int n) {
    for (int i = 0; i < NAT_NFWD; i++) fwd[i] = i < n ? ports[i] : 0;
}

uint32_t nat_client_ip(void) { return client_ip; }

int nat_active(uint32_t now) {
    int n = 0;
    for (int i = 0; i < NAT_ENTRIES; i++) n += live(&tab[i], now);
    return n;
}

// Common checks. Returns the header length, or 0 if the packet is unusable.
static size_t ip_check(const uint8_t *pkt, size_t *len) {
    if (*len < 20 || (pkt[0] >> 4) != 4) return 0;
    size_t ihl = (size_t)(pkt[0] & 15) * 4, tot = get16(pkt + 2);
    if (ihl < 20 || tot < ihl || tot > *len) return 0;
    if (fold(sum_bytes(0, pkt, ihl)) != 0) return 0;
    *len = tot;  // drop link padding
    return ihl;
}

static int drop(void) {
    nat_stats.dropped++;
    return NAT_DROP;
}

int nat_from_lan(uint8_t *pkt, size_t *plen, size_t cap, uint32_t now) {
    nat_stats.lan_in++;
    size_t len = *plen, ihl = ip_check(pkt, &len);
    if (!ihl) return drop();
    uint8_t proto = pkt[9], *l4 = pkt + ihl;
    size_t l4len = len - ihl;
    uint32_t src = get32(pkt + 12), dst = get32(pkt + 16);

    if (proto == P_UDP && l4len >= 8 && get16(l4 + 2) == 67) {  // DHCP (src may be 0.0.0.0)
        int r = dhcp(pkt, plen, cap, l4, l4len);
        return r == NAT_DROP ? drop() : r;
    }
    if (get16(pkt + 6) & 0x3FFF) return drop();  // fragments: ktcp never sends them
    if ((src & GW_MASK) == GW_NET && (src & 0xFF) != 0 && (src & 0xFF) != 0xFF && src != GW_IP &&
        src != GW_DNS_IP)
        client_ip = src;
    else
        return drop();  // not from the SLIP subnet

    uint32_t peer_wan = dst;
    if (dst == GW_IP || dst == GW_DNS_IP) {
        if (proto == P_ICMP && l4len >= 8 && l4[0] == 8) return echo_reply(pkt, plen, len, l4);
        if (dst == GW_DNS_IP && (proto == P_TCP || proto == P_UDP) && l4len >= 4 &&
            get16(l4 + 2) == 53 && wan_dns)
            peer_wan = wan_dns;
        else
            return drop();
    } else if ((dst & GW_MASK) == GW_NET || dst >= 0xE0000000u || dst == 0) {
        return drop();  // other link addresses, broadcast, multicast
    }
    if (!wan_ip) return drop();

    uint16_t lport, pport = 0;
    uint8_t *ck;
    if (proto == P_TCP && l4len >= 20) {
        lport = get16(l4), pport = get16(l4 + 2), ck = l4 + 16;
    } else if (proto == P_UDP && l4len >= 8) {
        lport = get16(l4), pport = get16(l4 + 2), ck = l4 + 6;
    } else if (proto == P_ICMP && l4len >= 8 && l4[0] == 8) {
        lport = get16(l4 + 4), ck = l4 + 2;
    } else {
        return drop();
    }

    ent_t *e = find_lan(proto, src, lport, dst, pport, now);
    if (!e) {
        int wp = new_port(proto, now);
        if (wp < 0) return drop();
        e = alloc(now);
        *e = (ent_t){.proto = proto,
                     .flags = F_USED,
                     .lan_port = lport,
                     .peer_port = pport,
                     .wan_port = (uint16_t)wp,
                     .lan_ip = src,
                     .peer_lan = dst,
                     .peer_wan = peer_wan};
    }
    e->last_ms = now;

    bool pseudo = proto != P_ICMP && !(proto == P_UDP && get16(ck) == 0);  // UDP csum 0 = none
    put32(pkt + 12, wan_ip);
    adj32(pkt + 10, src, wan_ip);
    if (pseudo) adj32(ck, src, wan_ip);
    if (e->peer_wan != dst) {
        put32(pkt + 16, e->peer_wan);
        adj32(pkt + 10, dst, e->peer_wan);
        if (pseudo) adj32(ck, dst, e->peer_wan);
    }
    put16(proto == P_ICMP ? l4 + 4 : l4, e->wan_port);
    if (pseudo || proto == P_ICMP) adj16(ck, lport, e->wan_port);
    if (proto == P_UDP && pseudo && get16(ck) == 0) put16(ck, 0xFFFF);
    if (proto == P_TCP) tcp_track(e, l4, l4len, F_FIN_LAN);

    *plen = len;
    nat_stats.wan_out++;
    return NAT_WAN;
}

int nat_from_wan(uint8_t *pkt, size_t *plen, uint32_t now) {
    size_t len = *plen, ihl = ip_check(pkt, &len);
    if (!ihl || !wan_ip || get32(pkt + 16) != wan_ip) return NAT_PASS;
    if (get16(pkt + 6) & 0x3FFF) return NAT_PASS;  // fragments: lwIP reassembles (and drops) them
    uint8_t proto = pkt[9], *l4 = pkt + ihl;
    size_t l4len = len - ihl;
    uint32_t src = get32(pkt + 12);

    ent_t *e = NULL;
    uint8_t *ck = NULL, *portp = NULL;
    if ((proto == P_TCP && l4len >= 20) || (proto == P_UDP && l4len >= 8)) {
        uint16_t sport = get16(l4), dport = get16(l4 + 2);
        ck = proto == P_TCP ? l4 + 16 : l4 + 6;
        portp = l4 + 2;
        e = find_wan(proto, dport, src, sport, now);
        if (!e && is_fwd(dport) && (proto == P_UDP || (l4[13] & 0x12) == 0x02)) {  // new inbound
            e = alloc(now);
            *e = (ent_t){.proto = proto,
                         .flags = F_USED,
                         .lan_port = dport,
                         .peer_port = sport,
                         .wan_port = dport,
                         .lan_ip = client_ip,
                         .peer_lan = src,
                         .peer_wan = src};
        }
    } else if (proto == P_ICMP && l4len >= 8 && l4[0] == 0) {  // echo reply
        ck = l4 + 2;
        portp = l4 + 4;
        e = find_wan(proto, get16(portp), src, 0, now);
    }
    if (!e) return NAT_PASS;
    if (len > GW_MTU) return drop();  // can't go down the SLIP link (TCP avoids this via MSS)
    e->last_ms = now;
    e->flags |= F_SEEN_WAN;

    bool pseudo = proto != P_ICMP && !(proto == P_UDP && get16(ck) == 0);
    put32(pkt + 16, e->lan_ip);
    adj32(pkt + 10, wan_ip, e->lan_ip);
    if (pseudo) adj32(ck, wan_ip, e->lan_ip);
    if (e->peer_lan != src) {  // DNS forwarder: the answer appears to come from 10.0.2.3
        put32(pkt + 12, e->peer_lan);
        adj32(pkt + 10, src, e->peer_lan);
        if (pseudo) adj32(ck, src, e->peer_lan);
    }
    uint16_t old = get16(portp);
    put16(portp, e->lan_port);
    if (pseudo || proto == P_ICMP) adj16(ck, old, e->lan_port);
    if (proto == P_UDP && pseudo && get16(ck) == 0) put16(ck, 0xFFFF);
    if (proto == P_TCP) tcp_track(e, l4, l4len, F_FIN_WAN);

    *plen = len;
    nat_stats.wan_in++;
    return NAT_LAN;
}
