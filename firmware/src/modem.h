// Hayes-style AT command interpreter, "dial a host over WiFi" data path, and SLIP gateway mode.
#pragma once
#include <stdint.h>

#include "hal.h"

#define MODEM_NSREG 16
#define MODEM_NPHONE 4
#define MODEM_CFG_MAGIC 0x50334D44u  // "P3MD"
#define MODEM_CFG_VERSION 2
#define MODEM_NFWD 4

#ifndef FW_VERSION
#define FW_VERSION "dev"
#endif

struct modem_cfg {
    uint32_t magic;
    uint16_t version, size;
    uint8_t echo, verbose, quiet, xlevel;
    uint8_t dcd_mode;    // &C: 0 = DCD always on, 1 = DCD follows the connection
    uint8_t dtr_mode;    // &D: 0 = ignore, 1 = drop to command mode, 2 = hang up
    uint8_t telnet;      // 0 = raw TCP, 1 = telnet, 2 = telnet only on port 23
    uint8_t uart_model;  // UART_MODEL_8250 / UART_MODEL_16550A
    uint8_t pace;        // pace bytes at the PC's baud rate
    uint8_t slip_auto;   // AT+SLIP=1: start the SLIP gateway at power-on / PC reset / ATZ
    uint8_t reserved[2];
    uint8_t sreg[MODEM_NSREG];
    char ssid[33];
    char pass[65];
    char phone[MODEM_NPHONE][64];  // AT&Zn=host:port, dialled with ATDSn
    uint16_t fwd[MODEM_NFWD];      // AT+FWD=n,port: inbound ports forwarded to ELKS in SLIP mode
    uint32_t crc;
};

void modem_defaults(modem_cfg_t *c);
void modem_init(const modem_cfg_t *c);  // c = settings loaded from flash
void modem_poll(void);                  // call often from the main loop
