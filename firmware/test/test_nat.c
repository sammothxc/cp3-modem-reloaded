// Host tests for the SLIP framing and the gateway NAT/DHCP (nat.c, slip.c).
// Every rewritten packet is checked with a from-scratch checksum calculation.
#include <stdio.h>
#include <string.h>

#include "../src/nat.h"
#include "../src/slip.h"

static int fails, checks;
#define CHECK(cond, ...)                                \
    do {                                                \
        checks++;                                       \
        if (!(cond)) {                                  \
            fails++;                                    \
            printf("FAIL %s:%d: ", __FILE__, __LINE__); \
            printf(__VA_ARGS__);                        \
            printf("\n");                               \
        }                                               \
    } while (0)

#define IP(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (d))
#define WAN IP(192, 168, 1, 50)
#define WDNS IP(192, 168, 1, 1)
#define ELKS IP(10, 0, 2, 15)
#define SRV IP(93, 184, 216, 34)

static uint16_t g16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t g32(const uint8_t *p) { return (uint32_t)g16(p) << 16 | g16(p + 2); }
static void p16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8), p[1] = (uint8_t)v; }
static void p32(uint8_t *p, uint32_t v) { p16(p, v >> 16), p16(p + 2, v & 0xFFFF); }

static uint16_t csum(uint32_t s, const uint8_t *p, size_t n) {
    for (; n > 1; p += 2, n -= 2) s += g16(p);
    if (n) s += (uint32_t)p[0] << 8;
    while (s >> 16) s = (s & 0xFFFF) + (s >> 16);
    return (uint16_t)~s;
}

// true if IP header and TCP/UDP/ICMP checksums are all valid
static bool sums_ok(const uint8_t *pkt) {
    size_t ihl = (pkt[0] & 15) * 4u, tot = g16(pkt + 2);
    if (csum(0, pkt, ihl)) return false;
    const uint8_t *l4 = pkt + ihl;
    size_t n = tot - ihl;
    if (pkt[9] == 1) return csum(0, l4, n) == 0;
    if (pkt[9] == 17 && g16(l4 + 6) == 0) return true;
    uint32_t ps = g16(pkt + 12) + g16(pkt + 14) + g16(pkt + 16) + g16(pkt + 18) + pkt[9] + (uint32_t)n;
    return csum(ps, l4, n) == 0;
}

// Build a packet with valid checksums. TCP gets 20-byte header + opts, UDP 8, ICMP echo 8.
static size_t mk(uint8_t *pkt, uint8_t proto, uint32_t src, uint32_t dst, uint16_t sp, uint16_t dp,
                 uint8_t tcpflags, const uint8_t *opts, size_t optlen, const char *payload) {
    size_t pl = payload ? strlen(payload) : 0;
    size_t l4h = proto == 6 ? 20 + optlen : 8;
    size_t tot = 20 + l4h + pl;
    memset(pkt, 0, tot);
    pkt[0] = 0x45;
    p16(pkt + 2, tot);
    p16(pkt + 4, 0x1234);
    p16(pkt + 6, 0x4000);  // DF
    pkt[8] = 64;
    pkt[9] = proto;
    p32(pkt + 12, src);
    p32(pkt + 16, dst);
    p16(pkt + 10, csum(0, pkt, 20));
    uint8_t *l4 = pkt + 20;
    if (proto == 1) {
        l4[0] = 8;  // echo request
        p16(l4 + 4, sp);  // id
        p16(l4 + 6, dp);  // seq
    } else {
        p16(l4, sp);
        p16(l4 + 2, dp);
        if (proto == 6) {
            p32(l4 + 4, 1000);
            l4[12] = (uint8_t)((l4h / 4) << 4);
            l4[13] = tcpflags;
            p16(l4 + 14, 4380);
            if (optlen) memcpy(l4 + 20, opts, optlen);
        } else {
            p16(l4 + 4, l4h + pl);
        }
    }
    if (pl) memcpy(l4 + l4h, payload, pl);
    size_t n = tot - 20;
    uint8_t *ck = proto == 6 ? l4 + 16 : proto == 17 ? l4 + 6 : l4 + 2;
    if (proto == 1) {
        p16(ck, csum(0, l4, n));
    } else {
        uint32_t ps = g16(pkt + 12) + g16(pkt + 14) + g16(pkt + 16) + g16(pkt + 18) + proto + (uint32_t)n;
        uint16_t c = csum(ps, l4, n);
        p16(ck, proto == 17 && c == 0 ? 0xFFFF : c);
    }
    return tot;
}

static uint8_t pkt[GW_PKT_MAX];
static uint32_t now = 1000;

// ---------------------------------------------------------------- tests
static void test_slip(void) {
    uint8_t in[] = {1, SLIP_END, 2, SLIP_ESC, 3, SLIP_END};
    slip_enc_t e;
    slip_enc_start(&e, in, sizeof in);
    uint8_t wire[32];
    size_t n = 0;
    int b;
    while ((b = slip_enc_next(&e)) >= 0) wire[n++] = (uint8_t)b;
    uint8_t want[] = {SLIP_END, 1, SLIP_ESC, SLIP_ESC_END, 2, SLIP_ESC, SLIP_ESC_ESC, 3,
                      SLIP_ESC, SLIP_ESC_END, SLIP_END};
    CHECK(n == sizeof want && !memcmp(wire, want, n), "SLIP encode with escapes, END before/after");

    uint8_t buf[16];
    slip_dec_t d;
    slip_dec_init(&d, buf, sizeof buf);
    size_t got = 0;
    for (size_t i = 0; i < n; i++) {
        size_t r = slip_dec(&d, wire[i]);
        if (r) got = r;
    }
    CHECK(got == sizeof in && !memcmp(buf, in, got), "SLIP decode round trip");

    slip_dec_init(&d, buf, 4);
    size_t r = 0;
    for (int i = 0; i < 10; i++) r |= slip_dec(&d, 'x');
    r |= slip_dec(&d, SLIP_END);
    CHECK(r == 0, "oversized frame dropped");
    slip_dec(&d, 'a');
    CHECK(slip_dec(&d, SLIP_END) == 1, "decoder recovers after an oversized frame");
    CHECK(slip_dec(&d, SLIP_END) == 0, "empty frame ignored");
}

static void test_tcp_nat(void) {
    nat_init();
    nat_set_wan(WAN, WDNS);
    uint8_t mss[] = {2, 4, 0x05, 0xB4};  // MSS 1460
    size_t len = mk(pkt, 6, ELKS, SRV, 1025, 80, 0x02, mss, 4, NULL);
    int r = nat_from_lan(pkt, &len, sizeof pkt, now);
    CHECK(r == NAT_WAN, "SYN goes to WiFi (%d)", r);
    CHECK(g32(pkt + 12) == WAN && g32(pkt + 16) == SRV, "source rewritten to the WiFi address");
    uint16_t wport = g16(pkt + 20);
    CHECK(wport >= NAT_PORT_LO && wport <= NAT_PORT_HI, "port mapped into NAT range (%u)", wport);
    CHECK(g16(pkt + 42) == GW_MTU - 40, "MSS clamped to %u (got %u)", GW_MTU - 40, g16(pkt + 42));
    CHECK(sums_ok(pkt), "checksums valid after SNAT + MSS clamp");

    // SYN-ACK from the server
    len = mk(pkt, 6, SRV, WAN, 80, wport, 0x12, mss, 4, NULL);
    r = nat_from_wan(pkt, &len, now + 50);
    CHECK(r == NAT_LAN, "SYN-ACK goes to ELKS (%d)", r);
    CHECK(g32(pkt + 16) == ELKS && g16(pkt + 22) == 1025 && g32(pkt + 12) == SRV,
          "destination rewritten back to ELKS:1025");
    CHECK(g16(pkt + 42) == GW_MTU - 40, "server MSS clamped too");
    CHECK(sums_ok(pkt), "checksums valid after DNAT");

    // data both ways reuses the entry
    len = mk(pkt, 6, ELKS, SRV, 1025, 80, 0x18, NULL, 0, "GET / HTTP/1.0\r\n\r\n");
    CHECK(nat_from_lan(pkt, &len, sizeof pkt, now + 100) == NAT_WAN && g16(pkt + 20) == wport,
          "same connection, same port");
    CHECK(sums_ok(pkt), "data packet checksums valid");
    CHECK(nat_active(now + 100) == 1, "one entry");

    // a different source port gets a different mapping
    len = mk(pkt, 6, ELKS, SRV, 1026, 80, 0x02, NULL, 0, NULL);
    nat_from_lan(pkt, &len, sizeof pkt, now + 100);
    CHECK(g16(pkt + 20) != wport, "second connection gets another port");

    // a packet from a stranger to the mapped port: wrong peer -> not ours
    len = mk(pkt, 6, IP(1, 2, 3, 4), WAN, 80, wport, 0x02, NULL, 0, NULL);
    CHECK(nat_from_wan(pkt, &len, now + 100) == NAT_PASS, "unknown peer passed to lwIP");
    len = mk(pkt, 6, SRV, WAN, 80, 50000, 0x10, NULL, 0, NULL);
    CHECK(nat_from_wan(pkt, &len, now + 100) == NAT_PASS, "lwIP's own port passed");
    len = mk(pkt, 6, SRV, IP(192, 168, 1, 99), 80, wport, 0x10, NULL, 0, NULL);
    CHECK(nat_from_wan(pkt, &len, now + 100) == NAT_PASS, "other destination passed");

    // corruption survives translation (incremental checksum update)
    len = mk(pkt, 6, ELKS, SRV, 1025, 80, 0x18, NULL, 0, "hello");
    pkt[len - 1] ^= 0x20;  // flipped bit on the serial line
    nat_from_lan(pkt, &len, sizeof pkt, now + 200);
    CHECK(!sums_ok(pkt), "damaged payload still fails its checksum after NAT");

    // FIN both ways -> short timeout; RST -> shorter
    len = mk(pkt, 6, ELKS, SRV, 1025, 80, 0x11, NULL, 0, NULL);
    nat_from_lan(pkt, &len, sizeof pkt, now + 300);
    len = mk(pkt, 6, SRV, WAN, 80, wport, 0x11, NULL, 0, NULL);
    nat_from_wan(pkt, &len, now + 300);
    CHECK(nat_active(now + 300 + 9000) == 2, "closed connection kept 10 s");
    CHECK(nat_active(now + 300 + 11000) == 1, "closed connection expires after 10 s");
    CHECK(nat_active(now + 100 + 59000) == 1 && nat_active(now + 100 + 61000) == 0,
          "unanswered SYN expires after 60 s");
}

static void test_mss_odd_offset(void) {
    nat_init();
    nat_set_wan(WAN, WDNS);
    uint8_t opts[] = {1, 2, 4, 0x05, 0xB4, 1, 1, 0};  // NOP, MSS at odd offset, NOPs, EOL
    size_t len = mk(pkt, 6, ELKS, SRV, 2000, 23, 0x02, opts, sizeof opts, NULL);
    nat_from_lan(pkt, &len, sizeof pkt, now);
    CHECK(g16(pkt + 43) == GW_MTU - 40, "odd-offset MSS clamped (%u)", g16(pkt + 43));
    CHECK(sums_ok(pkt), "checksum valid after odd-offset clamp");
}

static void test_udp_icmp(void) {
    nat_init();
    nat_set_wan(WAN, WDNS);
    // UDP through the DNS forwarder 10.0.2.3 -> WiFi DNS server
    size_t len = mk(pkt, 17, ELKS, GW_DNS_IP, 3000, 53, 0, NULL, 0, "query");
    CHECK(nat_from_lan(pkt, &len, sizeof pkt, now) == NAT_WAN, "DNS query forwarded");
    CHECK(g32(pkt + 16) == WDNS && g32(pkt + 12) == WAN, "10.0.2.3 redirected to the WiFi DNS server");
    CHECK(sums_ok(pkt), "UDP checksum valid");
    uint16_t wport = g16(pkt + 20);
    len = mk(pkt, 17, WDNS, WAN, 53, wport, 0, NULL, 0, "answer");
    CHECK(nat_from_wan(pkt, &len, now + 20) == NAT_LAN, "DNS answer to ELKS");
    CHECK(g32(pkt + 12) == GW_DNS_IP && g32(pkt + 16) == ELKS && g16(pkt + 22) == 3000,
          "answer appears to come from 10.0.2.3");
    CHECK(sums_ok(pkt), "UDP checksum valid on the way back");

    // TCP DNS (what ELKS's resolver uses) through the forwarder
    len = mk(pkt, 6, ELKS, GW_DNS_IP, 1030, 53, 0x02, NULL, 0, NULL);
    CHECK(nat_from_lan(pkt, &len, sizeof pkt, now) == NAT_WAN && g32(pkt + 16) == WDNS,
          "TCP DNS forwarded");
    len = mk(pkt, 6, ELKS, GW_DNS_IP, 1031, 80, 0x02, NULL, 0, NULL);
    CHECK(nat_from_lan(pkt, &len, sizeof pkt, now) == NAT_DROP, "other ports on 10.0.2.3 dropped");

    // UDP without checksum stays without
    len = mk(pkt, 17, ELKS, SRV, 3001, 9999, 0, NULL, 0, "x");
    p16(pkt + 26, 0);
    nat_from_lan(pkt, &len, sizeof pkt, now);
    CHECK(g16(pkt + 26) == 0, "UDP checksum 0 left alone");

    // ping through NAT
    len = mk(pkt, 1, ELKS, SRV, 0x0101, 1, 0, NULL, 0, "pingdata");
    CHECK(nat_from_lan(pkt, &len, sizeof pkt, now) == NAT_WAN, "ping forwarded");
    CHECK(sums_ok(pkt), "ICMP checksum valid");
    uint16_t id = g16(pkt + 24);
    len = mk(pkt, 1, SRV, WAN, id, 1, 0, NULL, 0, "pingdata");
    pkt[20] = 0;  // echo reply
    p16(pkt + 22, 0);
    p16(pkt + 22, csum(0, pkt + 20, len - 20));
    CHECK(nat_from_wan(pkt, &len, now + 30) == NAT_LAN && g16(pkt + 24) == 0x0101 &&
              g32(pkt + 16) == ELKS,
          "ping reply back to ELKS with its id");
    CHECK(sums_ok(pkt), "ICMP reply checksum valid");

    // ping the gateway itself
    len = mk(pkt, 1, ELKS, GW_IP, 7, 1, 0, NULL, 0, "abc");
    CHECK(nat_from_lan(pkt, &len, sizeof pkt, now) == NAT_LAN, "ping 10.0.2.2 answered locally");
    CHECK(pkt[20] == 0 && g32(pkt + 12) == GW_IP && g32(pkt + 16) == ELKS && sums_ok(pkt),
          "valid echo reply from 10.0.2.2");

    // too big for the SLIP link
    static const char big[1100] = {[0 ... 1098] = 'x'};
    len = mk(pkt, 17, ELKS, SRV, 3002, 7777, 0, NULL, 0, "q");
    nat_from_lan(pkt, &len, sizeof pkt, now);
    len = mk(pkt, 17, SRV, WAN, 7777, g16(pkt + 20), 0, NULL, 0, big);
    CHECK(nat_from_wan(pkt, &len, now) == NAT_DROP, "packet over the SLIP MTU dropped");

    // junk
    len = mk(pkt, 6, ELKS, SRV, 1, 2, 0x02, NULL, 0, NULL);
    pkt[10] ^= 1;
    CHECK(nat_from_lan(pkt, &len, sizeof pkt, now) == NAT_DROP, "bad IP header checksum dropped");
    len = mk(pkt, 6, ELKS, IP(10, 0, 2, 7), 1, 2, 0x02, NULL, 0, NULL);
    CHECK(nat_from_lan(pkt, &len, sizeof pkt, now) == NAT_DROP, "link-local destination dropped");
    len = mk(pkt, 6, IP(172, 16, 0, 1), SRV, 1, 2, 0x02, NULL, 0, NULL);
    CHECK(nat_from_lan(pkt, &len, sizeof pkt, now) == NAT_DROP, "source outside 10.0.2.0/24 dropped");
    nat_set_wan(0, 0);
    len = mk(pkt, 6, ELKS, SRV, 1, 2, 0x02, NULL, 0, NULL);
    CHECK(nat_from_lan(pkt, &len, sizeof pkt, now) == NAT_DROP, "WiFi down: dropped");
}

static void test_forward_and_learn(void) {
    nat_init();
    nat_set_wan(WAN, WDNS);
    uint16_t f[] = {80, 0, 0, 0};
    nat_set_forwards(f, 4);
    // ELKS configured statically as 10.0.2.20: learned from its first packet
    size_t len = mk(pkt, 1, IP(10, 0, 2, 20), GW_IP, 1, 1, 0, NULL, 0, NULL);
    nat_from_lan(pkt, &len, sizeof pkt, now);
    CHECK(nat_client_ip() == IP(10, 0, 2, 20), "ELKS address learned");
    len = mk(pkt, 6, IP(192, 168, 1, 77), WAN, 40000, 80, 0x02, NULL, 0, NULL);
    CHECK(nat_from_wan(pkt, &len, now) == NAT_LAN, "SYN to forwarded port goes to ELKS");
    CHECK(g32(pkt + 16) == IP(10, 0, 2, 20) && g16(pkt + 22) == 80 && sums_ok(pkt),
          "forwarded to 10.0.2.20:80");
    len = mk(pkt, 6, IP(10, 0, 2, 20), IP(192, 168, 1, 77), 80, 40000, 0x12, NULL, 0, NULL);
    CHECK(nat_from_lan(pkt, &len, sizeof pkt, now) == NAT_WAN && g16(pkt + 20) == 80,
          "ELKS's answer leaves from port 80");
    len = mk(pkt, 6, IP(192, 168, 1, 78), WAN, 40000, 80, 0x10, NULL, 0, NULL);
    CHECK(nat_from_wan(pkt, &len, now) == NAT_PASS, "non-SYN to forwarded port without a connection: not ours");
    len = mk(pkt, 6, IP(192, 168, 1, 77), WAN, 40000, 81, 0x02, NULL, 0, NULL);
    CHECK(nat_from_wan(pkt, &len, now) == NAT_PASS, "unforwarded port: not ours");
}

static void test_table_full(void) {
    nat_init();
    nat_set_wan(WAN, WDNS);
    for (int i = 0; i < NAT_ENTRIES + 10; i++) {
        size_t len = mk(pkt, 17, ELKS, SRV, (uint16_t)(5000 + i), 53, 0, NULL, 0, "q");
        nat_from_lan(pkt, &len, sizeof pkt, now + (uint32_t)i);
    }
    CHECK(nat_active(now + 100) == NAT_ENTRIES, "table full, oldest evicted");
    size_t len = mk(pkt, 17, ELKS, SRV, 5000 + NAT_ENTRIES + 9, 53, 0, NULL, 0, "q");
    nat_from_lan(pkt, &len, sizeof pkt, now + 100);
    CHECK(nat_active(now + 100) == NAT_ENTRIES, "newest still mapped (reused)");
    nat_set_wan(IP(192, 168, 1, 51), WDNS);
    CHECK(nat_active(now + 100) == 0, "WiFi address change clears the table");
}

static size_t dhcp_msg(uint8_t *p, uint8_t type) {
    char body[300] = {0};
    uint8_t *b = (uint8_t *)body;
    b[0] = 1, b[1] = 1, b[2] = 6;
    p32(b + 4, 0xCAFEBABE);
    p16(b + 10, 0x8000);
    p32(b + 236, 0x63825363);
    uint8_t *o = b + 240;
    *o++ = 53, *o++ = 1, *o++ = type;
    *o++ = 55, *o++ = 4, *o++ = 1, *o++ = 3, *o++ = 6, *o++ = 51;
    *o = 255;
    size_t len = mk(p, 17, 0, 0xFFFFFFFF, 68, 67, 0, NULL, 0, NULL);
    memcpy(p + 28, body, 300);
    p16(p + 2, 328);
    p16(p + 24, 308);
    p16(p + 10, 0);
    p16(p + 10, csum(0, p, 20));
    p16(p + 26, 0);
    (void)len;
    return 328;
}

static int opt(const uint8_t *b, int k) {  // offset of option k's value in a BOOTP body, -1 if absent
    for (int i = 240; i < 300 && b[i] != 255;) {
        if (b[i] == 0) { i++; continue; }
        if (b[i] == k) return i + 2;
        i += 2 + b[i + 1];
    }
    return -1;
}

static void test_dhcp(void) {
    nat_init();
    nat_set_wan(WAN, WDNS);
    size_t len = dhcp_msg(pkt, 1);
    CHECK(nat_from_lan(pkt, &len, sizeof pkt, now) == NAT_LAN, "DISCOVER answered");
    const uint8_t *b = pkt + 28;
    CHECK(sums_ok(pkt), "OFFER checksums valid");
    CHECK(g16(pkt + 20) == 67 && g16(pkt + 22) == 68 && g32(pkt + 16) == 0xFFFFFFFF, "OFFER 67 -> 68, broadcast");
    CHECK(b[0] == 2 && g32(b + 4) == 0xCAFEBABE && g32(b + 16) == GW_CLIENT_IP, "OFFER: xid kept, yiaddr 10.0.2.15");
    int t = opt(b, 53), r = opt(b, 3), m = opt(b, 1), sid = opt(b, 54);
    CHECK(t > 0 && b[t] == 2, "message type OFFER");
    CHECK(r > 0 && g32(b + r) == GW_IP && m > 0 && g32(b + m) == GW_MASK, "router 10.0.2.2, mask /24");
    CHECK(sid > 0 && g32(b + sid) == GW_IP, "server id");
    len = dhcp_msg(pkt, 3);
    CHECK(nat_from_lan(pkt, &len, sizeof pkt, now) == NAT_LAN && pkt[28 + opt(pkt + 28, 53)] == 5,
          "REQUEST -> ACK");
    len = dhcp_msg(pkt, 7);
    CHECK(nat_from_lan(pkt, &len, sizeof pkt, now) == NAT_DROP, "RELEASE ignored");
}

int main(void) {
    test_slip();
    test_tcp_nat();
    test_mss_odd_offset();
    test_udp_icmp();
    test_forward_and_learn();
    test_table_full();
    test_dhcp();
    printf("nat: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
