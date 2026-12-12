// SLIP gateway core: NAT between the SLIP link (ELKS) and WiFi, plus the small
// services ELKS expects on its link: DHCP, ping to the gateway, a DNS forwarder.
// Portable (host-testable): works on raw IPv4 packets in byte buffers.
//
// Address plan (same as QEMU user networking, which ELKS's defaults assume):
//   10.0.2.2   gateway (ktcp's default GATEWAY), answers ping
//   10.0.2.3   DNS forwarder: TCP/UDP port 53 is redirected to the WiFi network's DNS server
//   10.0.2.15  address handed out by DHCP (any static 10.0.2.x address also works)
// Addresses are host-order uint32 (10.0.2.2 = 0x0A000202).
#pragma once
#include <stddef.h>
#include <stdint.h>

#define GW_NET 0x0A000200u
#define GW_MASK 0xFFFFFF00u
#define GW_IP 0x0A000202u
#define GW_DNS_IP 0x0A000203u
#define GW_CLIENT_IP 0x0A00020Fu
#define GW_MTU 1024      // ELKS ktcp SLIP_MTU: larger packets toward ELKS are dropped, TCP MSS is clamped
#define GW_PKT_MAX 1500  // buffer size for one packet
#define NAT_ENTRIES 64
#define NAT_NFWD 4
#define NAT_PORT_LO 0x8000u  // outside lwIP's own ephemeral range (0xC000+)
#define NAT_PORT_HI 0xBFFFu

enum { NAT_DROP, NAT_WAN, NAT_LAN, NAT_PASS };

typedef struct {
    uint32_t lan_in;   // packets from ELKS
    uint32_t wan_out;  // ... forwarded to WiFi
    uint32_t wan_in;   // packets from WiFi translated for ELKS
    uint32_t local;    // answered by the gateway itself (DHCP, ping)
    uint32_t dropped;
} nat_stats_t;

extern nat_stats_t nat_stats;

void nat_init(void);
void nat_set_wan(uint32_t wan_ip, uint32_t wan_dns);  // 0 = WiFi down / unknown
void nat_set_forwards(const uint16_t *ports, int n);  // inbound TCP+UDP ports sent to ELKS (0 = unused)

// Packet from ELKS. Rewritten in place; *len updated.
//   NAT_WAN: send to WiFi (destination = bytes 16..19)
//   NAT_LAN: a reply for ELKS (DHCP, ping)
//   NAT_DROP
int nat_from_lan(uint8_t *pkt, size_t *len, size_t cap, uint32_t now_ms);

// Packet from WiFi. NAT_LAN: rewritten for ELKS. NAT_PASS: not ours, give it to
// the local IP stack untouched. NAT_DROP: ours but undeliverable (too big).
int nat_from_wan(uint8_t *pkt, size_t *len, uint32_t now_ms);

int nat_active(uint32_t now_ms);  // live translation entries
uint32_t nat_client_ip(void);     // ELKS's address (learned from its packets)
