// 8250 / 16550A register model. See uart8250.h.
// Rules for this file (it runs on core 1 from RAM):
//  - every function uses U8250_FN() so it is placed in RAM,
//  - no const lookup tables (they would live in flash), no library calls.
#include "uart8250.h"

#define FIFO_ON(u) ((u)->model == UART_MODEL_16550A && ((u)->fcr & 1))
#define DLAB(u) ((u)->lcr & 0x80)

static inline __attribute__((always_inline)) unsigned depth(const u8250_t *u) {
    return FIFO_ON(u) ? 16 : 1;
}

static inline __attribute__((always_inline)) unsigned rx_trigger(const u8250_t *u) {
    if (!FIFO_ON(u)) return 1;
    unsigned t = u->fcr >> 6;  // 0..3 -> 1, 4, 8, 14
    return t == 0 ? 1 : t == 1 ? 4 : t == 2 ? 8 : 14;
}

uint16_t U8250_FN(u8250_divisor)(const u8250_t *u) {
    return (uint16_t)(u->dll | (u->dlm << 8));
}

// Recompute the character time from the divisor and the LCR frame format.
static void U8250_FN(recalc)(u8250_t *u) {
    uint32_t div = u8250_divisor(u);
    if (div == 0) div = 65536;
    uint32_t bits = 1 + 5 + (u->lcr & 3) + ((u->lcr & 0x08) ? 1 : 0) + ((u->lcr & 0x04) ? 2 : 1);
    // 1.8432 MHz / 16 = 115200 baud at divisor 1; 1e6/115200 = 625/72
    u->char_real_us = (bits * div * 625u) / 72u;
    u->char_us = u->pace ? u->char_real_us : 0;
}

// MSR inputs as the PC sees them. In loopback they come from MCR:
// RTS->CTS, DTR->DSR, OUT1->RI, OUT2->DCD (matches the bench measurement).
static uint8_t U8250_FN(msr_inputs)(const u8250_t *u) {
    if (u->mcr & MCR_LOOP) {
        uint8_t m = u->mcr;
        return (uint8_t)(((m & MCR_RTS) ? MSR_CTS : 0) | ((m & MCR_DTR) ? MSR_DSR : 0) |
                         ((m & MCR_OUT1) ? MSR_RI : 0) | ((m & MCR_OUT2) ? MSR_DCD : 0));
    }
    return u->msr_in & 0xF0;
}

static void U8250_FN(msr_update)(u8250_t *u) {
    uint8_t now = msr_inputs(u), old = u->msr_cur, ch = now ^ old;
    if (ch & MSR_CTS) u->msr_delta |= 0x01;
    if (ch & MSR_DSR) u->msr_delta |= 0x02;
    if ((old & MSR_RI) && !(now & MSR_RI)) u->msr_delta |= 0x04;  // trailing edge of RI
    if (ch & MSR_DCD) u->msr_delta |= 0x08;
    u->msr_cur = now;
}

static void U8250_FN(rx_push)(u8250_t *u, uint8_t b) {
    if (u->rx_count >= depth(u)) {  // only possible in loopback
        u->lsr |= LSR_OE;
        return;
    }
    u->rxf[(u->rx_head + u->rx_count) & 15] = b;
    u->rx_count++;
    u->lsr |= LSR_DR;
    u->rx_last = u->now;
}

static void U8250_FN(rx_clear)(u8250_t *u) {
    u->rx_count = 0;
    u->rx_timeout = false;
    u->lsr &= (uint8_t)~LSR_DR;
}

static void U8250_FN(tx_clear)(u8250_t *u) {
    u->tx_count = 0;
    if (!(u->lsr & LSR_THRE)) {
        u->lsr |= LSR_THRE;
        u->thre_int = true;
    }
    if (!u->shift_busy) u->lsr |= LSR_TEMT;
}

void U8250_FN(u8250_reset)(u8250_t *u) {
    u->ier = 0;
    u->lcr = 0;
    u->mcr = 0;
    u->fcr = 0;
    u->lsr = LSR_THRE | LSR_TEMT;
    u->thre_int = false;
    u->rx_count = 0;
    u->rx_timeout = false;
    u->tx_count = 0;
    u->shift_busy = false;
    u->msr_cur = msr_inputs(u);
    u->msr_delta = 0;
    recalc(u);
}

void U8250_FN(u8250_init)(u8250_t *u, ring_t *to_pc, ring_t *from_pc, uint8_t model, bool pace) {
    // no memset: keep core 1 clear of library code
    uint8_t *p = (uint8_t *)u;
    for (unsigned i = 0; i < sizeof *u; i++) p[i] = 0;
    u->to_pc = to_pc;
    u->from_pc = from_pc;
    u->model = model;
    u->pace = pace;
    u->dll = 12;  // 9600 until the PC programs it (the divisor is not reset by RESET)
    u->scr = 0;
    u->msr_in = MSR_CTS | MSR_DSR | MSR_DCD;
    u8250_reset(u);
}

uint8_t U8250_FN(u8250_iir)(const u8250_t *u) {
    uint8_t id;
    bool rx_avail = (u->lsr & LSR_DR) && (!FIFO_ON(u) || u->rx_count >= rx_trigger(u));
    if ((u->ier & 0x04) && (u->lsr & LSR_ERRS))
        id = 0x06;  // receiver line status
    else if ((u->ier & 0x01) && rx_avail)
        id = 0x04;  // received data available
    else if ((u->ier & 0x01) && u->rx_timeout)
        id = 0x0C;  // character timeout (16550 FIFO mode)
    else if ((u->ier & 0x02) && u->thre_int)
        id = 0x02;  // transmitter holding register empty
    else if ((u->ier & 0x08) && (u->msr_delta & 0x0F))
        id = 0x00;  // modem status
    else
        id = 0x01;  // nothing pending
    if (FIFO_ON(u)) id |= 0xC0;
    return id;
}

uint8_t U8250_FN(u8250_peek)(const u8250_t *u, unsigned addr) {
    switch (addr & 7) {
    case 0:
        if (DLAB(u)) return u->dll;
        return u->rx_count ? u->rxf[u->rx_head] : u->rbr;
    case 1:
        if (DLAB(u)) return u->dlm;
        return u->ier & 0x0F;
    case 2:
        return u8250_iir(u);
    case 3:
        return u->lcr;
    case 4:
        return u->mcr & 0x1F;
    case 5:
        return u->lsr;
    case 6:
        return (uint8_t)(u->msr_cur | (u->msr_delta & 0x0F));
    default:
        return u->model == UART_MODEL_16550A ? u->scr : 0xFF;  // 8250: no scratch register
    }
}

void U8250_FN(u8250_read_commit)(u8250_t *u, unsigned addr) {
    switch (addr & 7) {
    case 0:
        if (DLAB(u)) break;
        if (u->rx_count) {
            u->rbr = u->rxf[u->rx_head];
            u->rx_head = (u->rx_head + 1) & 15;
            u->rx_count--;
        }
        if (!u->rx_count) u->lsr &= (uint8_t)~LSR_DR;
        u->rx_timeout = false;
        u->rx_last = u->now;
        break;
    case 2:
        if ((u8250_iir(u) & 0x0F) == 0x02) u->thre_int = false;  // reading IIR clears THRE int
        break;
    case 5:
        u->lsr &= (uint8_t)~LSR_ERRS;
        break;
    case 6:
        u->msr_delta = 0;
        break;
    default:
        break;
    }
}

void U8250_FN(u8250_write)(u8250_t *u, unsigned addr, uint8_t v) {
    switch (addr & 7) {
    case 0:
        if (DLAB(u)) {
            u->dll = v;
            recalc(u);
            break;
        }
        if (u->tx_count < depth(u)) {
            u->txf[(u->tx_head + u->tx_count) & 15] = v;
            u->tx_count++;
        }  // else: overflow, the byte is lost (as on real hardware)
        u->lsr &= (uint8_t)~(LSR_THRE | LSR_TEMT);
        u->thre_int = false;
        break;
    case 1:
        if (DLAB(u)) {
            u->dlm = v;
            recalc(u);
            break;
        }
        {
            uint8_t old = u->ier;
            u->ier = v & 0x0F;
            // Enabling ETBEI while THR is empty raises the THRE interrupt at once
            if ((u->ier ^ old) & 0x02) u->thre_int = (u->ier & 0x02) && (u->lsr & LSR_THRE);
        }
        break;
    case 2:  // FCR (16550A only; the 8250 has nothing here)
        if (u->model != UART_MODEL_16550A) break;
        if ((v & 1) != (u->fcr & 1)) {  // enabling/disabling the FIFOs clears them
            rx_clear(u);
            tx_clear(u);
        }
        if (v & 1) {
            if (v & 0x02) rx_clear(u);
            if (v & 0x04) tx_clear(u);
            u->fcr = v & 0xC9;
        } else {
            u->fcr = 0;
        }
        break;
    case 3:
        u->lcr = v;
        recalc(u);
        break;
    case 4:
        u->mcr = v & 0x1F;
        msr_update(u);
        break;
    case 5: {  // factory-test write: LSR bits 0-5 are writable (bench-verified)
        uint8_t old = u->lsr;
        u->lsr = (uint8_t)((u->lsr & 0xC0) | (v & 0x3F));
        if ((v & LSR_THRE) && !(old & LSR_THRE)) u->thre_int = true;
        break;
    }
    case 6:  // MSR bits 0-3 are writable (bench-verified)
        u->msr_delta = v & 0x0F;
        break;
    default:
        if (u->model == UART_MODEL_16550A) u->scr = v;
        break;
    }
}

void U8250_FN(u8250_set_msr_inputs)(u8250_t *u, uint8_t msr_bits) {
    u->msr_in = msr_bits & 0xF0;
    msr_update(u);
}

bool U8250_FN(u8250_service)(u8250_t *u, uint32_t now) {
    u->now = now;
    bool changed = false;

    // transmitter: shift register finishes, then THR/FIFO -> shift register
    if (u->shift_busy && (int32_t)(now - u->tx_next) >= 0) {
        u->shift_busy = false;
        if (!u->tx_count) {
            u->lsr |= LSR_TEMT;
            changed = true;
        }
    }
    if (!u->shift_busy && u->tx_count) {
        uint8_t b = u->txf[u->tx_head];
        bool ok = true;
        if (u->mcr & MCR_LOOP)
            rx_push(u, b);
        else
            ok = ring_put(u->from_pc, b);  // full ring = flow control: THRE stays clear
        if (ok) {
            changed = true;
            u->tx_head = (u->tx_head + 1) & 15;
            u->tx_count--;
            u->shift_busy = true;
            u->tx_next = now + u->char_us;
            if (!u->tx_count) {
                u->lsr |= LSR_THRE;
                u->thre_int = true;
            }
        }
    }

    // receiver: one byte per character time, never overrunning (we hold the rest)
    if (!(u->mcr & MCR_LOOP) && u->rx_count < depth(u) && (int32_t)(now - u->rx_next) >= 0) {
        int c = ring_get(u->to_pc);
        if (c >= 0) {
            changed = true;
            rx_push(u, (uint8_t)c);
            u->rx_next = now + u->char_us;
        }
    }

    // 16550 character timeout: data below the trigger level, idle for 4 character times
    if (FIFO_ON(u) && u->rx_count && !u->rx_timeout && u->rx_count < rx_trigger(u) &&
        (now - u->rx_last) >= 4 * u->char_real_us) {
        u->rx_timeout = true;
        changed = true;
    }
    return changed;
}

void U8250_FN(u8250_set_options)(u8250_t *u, uint8_t model, bool pace) {
    if (model != u->model) {
        u->model = model;
        u->fcr = 0;  // FIFOs off; a driver re-detects the chip anyway
        if (u->rx_count > 1) u->rx_count = 1;
        if (u->tx_count > 1) u->tx_count = 1;
    }
    u->pace = pace;
    recalc(u);
}

// Read values for all 8 registers, for the DMA lookup table the PIO serves reads from.
// (Straight-line version of u8250_peek for all 8 registers: this runs after every bus access.)
void U8250_FN(u8250_fill_table)(const u8250_t *u, volatile uint8_t table[8]) {
    if (DLAB(u)) {
        table[0] = u->dll;
        table[1] = u->dlm;
    } else {
        table[0] = u->rx_count ? u->rxf[u->rx_head] : u->rbr;
        table[1] = u->ier & 0x0F;
    }
    table[2] = u8250_iir(u);
    table[3] = u->lcr;
    table[4] = u->mcr & 0x1F;
    table[5] = u->lsr;
    table[6] = (uint8_t)(u->msr_cur | (u->msr_delta & 0x0F));
    table[7] = u->model == UART_MODEL_16550A ? u->scr : 0xFF;
}
