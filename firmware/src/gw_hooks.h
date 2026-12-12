// lwIP hook: the SLIP gateway claims NAT traffic before the IP stack sees it.
#pragma once
struct pbuf;
struct netif;
int gw_ip4_input_hook(struct pbuf *p, struct netif *inp);
#define LWIP_HOOK_IP4_INPUT(p, inp) gw_ip4_input_hook((p), (inp))
