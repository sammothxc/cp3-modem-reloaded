// 8250 / 16550A UART register model, seen from the PC side of the modem slot.
//
// Portable C (no Pico SDK), so it can be unit-tested on a PC (see test/).
// On the Pico it runs on core 1. Every function here is placed in RAM so that
// core 1 never touches flash: core 0 may be erasing flash to save settings.
//
// The "serial line" side is two byte rings:
//   to_pc   : bytes the modem sends to the PC (they appear in RBR)
//   from_pc : bytes the PC wrote to THR (the modem / AT interpreter reads them)
//
// Behaviour matches the original card's Hayes VC2705 as measured on the bench
// (docs/ORIGINAL_CARD.md) when model = UART_MODEL_8250: no scratch register (reads 0xFF),
// IIR idle 0x01, LSR idle 0x60, IER bits 0-3, MCR bits 0-4, LSR bits 0-5 and
// MSR bits 0-3 writable, IRQ gated by OUT2.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "ring.h"

#ifdef PICO_BUILD
#include "pico.h"
#define U8250_FN(f) __not_in_flash_func(f)
#else
#define U8250_FN(f) f
#endif

enum { UART_MODEL_8250 = 0, UART_MODEL_16550A = 1 };

// LSR
#define LSR_DR 0x01
#define LSR_OE 0x02
#define LSR_PE 0x04
#define LSR_FE 0x08
#define LSR_BI 0x10
#define LSR_THRE 0x20
#define LSR_TEMT 0x40
#define LSR_ERRS 0x1E
// MCR
#define MCR_DTR 0x01
#define MCR_RTS 0x02
#define MCR_OUT1 0x04
#define MCR_OUT2 0x08
#define MCR_LOOP 0x10
// MSR (inputs live in bits 4-7)
#define MSR_CTS 0x10
#define MSR_DSR 0x20
#define MSR_RI 0x40
#define MSR_DCD 0x80

typedef struct {
    uint8_t model;  // UART_MODEL_*
    bool pace;      // move bytes at the PC-programmed baud rate (false = as fast as possible)

    uint8_t ier, lcr, mcr, lsr, msr_delta, scr, dll, dlm, fcr;
    uint8_t msr_in;    // modem-side status inputs, MSR bit positions 4-7
    uint8_t msr_cur;   // inputs as currently seen (loopback-aware), bits 4-7
    bool thre_int;     // THR-empty interrupt pending
    bool rx_timeout;   // 16550 character-timeout interrupt pending
    uint8_t rbr;       // last byte read from RBR (an empty 8250 RBR repeats it)

    uint8_t rxf[16], rx_head, rx_count;
    uint8_t txf[16], tx_head, tx_count;
    bool shift_busy;   // transmitter shift register in use

    uint32_t char_real_us;  // one character time at the programmed rate/format
    uint32_t char_us;       // pacing interval (0 when pacing is off)
    uint32_t now, rx_next, tx_next, rx_last;

    ring_t *to_pc, *from_pc;
} u8250_t;

void u8250_init(u8250_t *u, ring_t *to_pc, ring_t *from_pc, uint8_t model, bool pace);
void u8250_reset(u8250_t *u);                         // RESET pin (master reset)
uint8_t u8250_peek(const u8250_t *u, unsigned addr);  // value a read returns, no side effects
void u8250_read_commit(u8250_t *u, unsigned addr);    // side effects of that read
void u8250_write(u8250_t *u, unsigned addr, uint8_t v);
bool u8250_service(u8250_t *u, uint32_t now_us);      // move bytes, run timers; true if state changed
void u8250_set_options(u8250_t *u, uint8_t model, bool pace);
void u8250_set_msr_inputs(u8250_t *u, uint8_t msr_bits);
uint8_t u8250_iir(const u8250_t *u);
uint16_t u8250_divisor(const u8250_t *u);
void u8250_fill_table(const u8250_t *u, volatile uint8_t table[8]);

static inline __attribute__((always_inline)) uint8_t u8250_read(u8250_t *u, unsigned addr) {
    uint8_t v = u8250_peek(u, addr);
    u8250_read_commit(u, addr);
    return v;
}
// INTR output of the UART.
static inline __attribute__((always_inline)) bool u8250_intr(const u8250_t *u) { return !(u8250_iir(u) & 1); }
// The card drives the slot IRQ line only while OUT2 is set (and not in loopback).
static inline __attribute__((always_inline)) bool u8250_irq_enabled(const u8250_t *u) {
    return (u->mcr & MCR_OUT2) && !(u->mcr & MCR_LOOP);
}
