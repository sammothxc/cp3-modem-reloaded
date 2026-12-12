// SLIP framing (RFC 1055), as used by ELKS ktcp: END before and after each packet.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SLIP_END 0xC0
#define SLIP_ESC 0xDB
#define SLIP_ESC_END 0xDC
#define SLIP_ESC_ESC 0xDD

typedef struct {
    uint8_t *buf;
    size_t cap, len;
    bool esc, bad;
} slip_dec_t;

typedef struct {
    const uint8_t *p;
    size_t len, pos;
    int state;
    uint8_t pending;
} slip_enc_t;

void slip_dec_init(slip_dec_t *d, uint8_t *buf, size_t cap);
// Feed one byte. Returns the packet length when a packet is complete, else 0.
// Empty frames and frames that overflow the buffer are dropped.
size_t slip_dec(slip_dec_t *d, uint8_t c);

void slip_enc_start(slip_enc_t *e, const uint8_t *pkt, size_t len);
int slip_enc_next(slip_enc_t *e);  // next byte to send, -1 when the packet is done
