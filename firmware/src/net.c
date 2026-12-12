// WiFi + one TCP connection, using lwIP's raw API in poll mode
// (everything runs in the core 0 main loop via cyw43_arch_poll()).
#include <string.h>

#include "hal.h"
#include "lwip/dns.h"
#include "lwip/ip_addr.h"
#include "lwip/pbuf.h"
#include "lwip/tcp.h"
#include "pico/cyw43_arch.h"

static struct tcp_pcb *pcb;
static int nstate = NET_IDLE;
static struct pbuf *rxq;  // received, not yet given to the PC (flow control: not yet tcp_recved)
static ip_addr_t daddr;
static uint16_t dport;
static uintptr_t dial_gen;  // ignores DNS answers for an abandoned dial

int hal_wifi_join(const char *ssid, const char *pass) {
    uint32_t auth = pass[0] ? CYW43_AUTH_WPA2_MIXED_PSK : CYW43_AUTH_OPEN;
    return cyw43_arch_wifi_connect_async(ssid, pass[0] ? pass : NULL, auth) == 0 ? 0 : -1;
}

int hal_wifi_state(char *ip, size_t iplen) {
    switch (cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA)) {
    case CYW43_LINK_UP:
        if (ip && iplen) {
            strncpy(ip, ip4addr_ntoa(netif_ip4_addr(&cyw43_state.netif[CYW43_ITF_STA])), iplen - 1);
            ip[iplen - 1] = 0;
        }
        return WIFI_UP;
    case CYW43_LINK_JOIN:
    case CYW43_LINK_NOIP:
        return WIFI_JOINING;
    case CYW43_LINK_FAIL:
        return WIFI_FAILED;
    case CYW43_LINK_NONET:
        return WIFI_NONET;
    case CYW43_LINK_BADAUTH:
        return WIFI_BADAUTH;
    default:
        return WIFI_DOWN;
    }
}

static err_t on_connected(void *arg, struct tcp_pcb *p, err_t err) {
    (void)arg, (void)p;
    nstate = err == ERR_OK ? NET_CONNECTED : NET_FAILED;
    return ERR_OK;
}

static err_t on_recv(void *arg, struct tcp_pcb *p, struct pbuf *pb, err_t err) {
    (void)arg, (void)p;
    if (!pb) {  // remote closed; queued data is still delivered
        nstate = NET_CLOSED;
        return ERR_OK;
    }
    if (err != ERR_OK) {
        pbuf_free(pb);
        return ERR_OK;
    }
    if (rxq)
        pbuf_cat(rxq, pb);
    else
        rxq = pb;
    return ERR_OK;
}

static void on_err(void *arg, err_t err) {
    (void)arg, (void)err;
    pcb = NULL;  // lwIP already freed it
    nstate = nstate == NET_CONNECTING ? NET_FAILED : NET_CLOSED;
}

static void start_connect(void) {
    pcb = tcp_new_ip_type(IP_GET_TYPE(&daddr));
    if (!pcb) {
        nstate = NET_FAILED;
        return;
    }
    tcp_arg(pcb, NULL);
    tcp_err(pcb, on_err);
    tcp_recv(pcb, on_recv);
    tcp_nagle_disable(pcb);  // interactive: send keystrokes right away
    if (tcp_connect(pcb, &daddr, dport, on_connected) != ERR_OK) {
        tcp_abort(pcb);
        pcb = NULL;
        nstate = NET_FAILED;
    }
}

static void on_dns(const char *name, const ip_addr_t *addr, void *arg) {
    (void)name;
    if (nstate != NET_CONNECTING || (uintptr_t)arg != dial_gen) return;
    if (!addr) {
        nstate = NET_FAILED;
        return;
    }
    daddr = *addr;
    start_connect();
}

int hal_net_dial(const char *host, uint16_t port) {
    hal_net_hangup();
    dport = port;
    nstate = NET_CONNECTING;
    err_t e = dns_gethostbyname(host, &daddr, on_dns, (void *)dial_gen);
    if (e == ERR_OK)
        start_connect();  // literal IP or cached name
    else if (e != ERR_INPROGRESS)
        nstate = NET_FAILED;
    return 0;
}

int hal_net_state(void) { return nstate; }

int hal_net_recv(uint8_t *buf, size_t max) {
    if (!rxq) return 0;
    if (max > rxq->tot_len) max = rxq->tot_len;
    if (max > 0xFFFF) max = 0xFFFF;
    u16_t n = pbuf_copy_partial(rxq, buf, (u16_t)max, 0);
    rxq = pbuf_free_header(rxq, n);
    if (pcb && n) tcp_recved(pcb, n);
    return n;
}

size_t hal_net_send(const uint8_t *buf, size_t n) {
    if (nstate != NET_CONNECTED || !pcb) return 0;
    size_t room = tcp_sndbuf(pcb);
    if (n > room) n = room;
    if (!n || tcp_write(pcb, buf, (u16_t)n, TCP_WRITE_FLAG_COPY) != ERR_OK) return 0;
    tcp_output(pcb);
    return n;
}

void hal_net_hangup(void) {
    if (pcb) {
        tcp_arg(pcb, NULL);
        tcp_recv(pcb, NULL);
        tcp_err(pcb, NULL);
        if (tcp_close(pcb) != ERR_OK) tcp_abort(pcb);
        pcb = NULL;
    }
    if (rxq) {
        pbuf_free(rxq);
        rxq = NULL;
    }
    nstate = NET_IDLE;
    dial_gen++;
}
