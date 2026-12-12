// Hardware abstraction used by the modem logic (modem.c).
// Implemented in hal_pico.c / net.c / config.c on the Pico, and by fakes in test/.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct modem_cfg modem_cfg_t;

// ---- DTE: the PC (through the emulated UART) plus the USB-serial mirror
int hal_dte_getc(void);                  // next byte from the PC, -1 if none
size_t hal_dte_space(void);              // bytes that can be sent to the PC now
void hal_dte_putc(uint8_t c);            // only call while space > 0
bool hal_dte_dtr(void);                  // DTR from the PC's MCR
bool hal_dte_reset_seen(void);           // PC bus RESET happened since the last call
void hal_dte_status(bool dcd, bool ri);  // modem-status inputs presented in the MSR
uint32_t hal_dte_baud(void);             // rate the PC programmed (for CONNECT messages)
void hal_uart_options(uint8_t model, bool pace);
// Binary mode (SLIP): the USB port stops mirroring the DTE and becomes a status
// console, read with hal_aux_getc / written with hal_aux_puts.
void hal_dte_binary(bool on);
int hal_aux_getc(void);
void hal_aux_puts(const char *s);

uint32_t hal_millis(void);
void hal_bus_stats(char *buf, size_t len);  // diagnostics for ATI9

// ---- TCP connection (one at a time)
enum { NET_IDLE, NET_CONNECTING, NET_CONNECTED, NET_FAILED, NET_CLOSED };
int hal_net_dial(const char *host, uint16_t port);  // 0 = started, <0 = error
int hal_net_state(void);
int hal_net_recv(uint8_t *buf, size_t max);         // bytes copied (0 if none)
size_t hal_net_send(const uint8_t *buf, size_t n);  // bytes accepted
void hal_net_hangup(void);

// ---- WiFi
enum { WIFI_DOWN, WIFI_JOINING, WIFI_UP, WIFI_FAILED, WIFI_NONET, WIFI_BADAUTH };
int hal_wifi_join(const char *ssid, const char *pass);  // async; 0 = started
int hal_wifi_state(char *ip, size_t iplen);             // WIFI_*, fills ip when UP

// ---- settings
void hal_save_config(const modem_cfg_t *c);

// ---- SLIP gateway (gateway.c + nat.c): IP packets to/from ELKS
#define HAL_PKT_MAX 1500
void hal_gw_start(void);
void hal_gw_stop(void);
void hal_gw_forwards(const uint16_t *ports, int n);  // inbound ports passed to ELKS
void hal_gw_send(const uint8_t *pkt, size_t len);     // packet from the PC
size_t hal_gw_recv(uint8_t *buf, size_t max);         // next packet for the PC, 0 if none
void hal_gw_stats(char *buf, size_t len);
