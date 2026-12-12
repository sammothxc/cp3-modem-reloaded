#include "slip.h"

void slip_dec_init(slip_dec_t *d, uint8_t *buf, size_t cap) {
    d->buf = buf;
    d->cap = cap;
    d->len = 0;
    d->esc = d->bad = false;
}

size_t slip_dec(slip_dec_t *d, uint8_t c) {
    if (c == SLIP_END) {
        size_t n = d->bad ? 0 : d->len;
        d->len = 0;
        d->esc = d->bad = false;
        return n;
    }
    if (d->esc) {
        d->esc = false;
        if (c == SLIP_ESC_END)
            c = SLIP_END;
        else if (c == SLIP_ESC_ESC)
            c = SLIP_ESC;
        // anything else: protocol violation, keep the byte (RFC 1055 behaviour)
    } else if (c == SLIP_ESC) {
        d->esc = true;
        return 0;
    }
    if (d->len < d->cap)
        d->buf[d->len++] = c;
    else
        d->bad = true;
    return 0;
}

void slip_enc_start(slip_enc_t *e, const uint8_t *pkt, size_t len) {
    e->p = pkt;
    e->len = len;
    e->pos = 0;
    e->state = 0;
}

int slip_enc_next(slip_enc_t *e) {
    switch (e->state) {
    case 0:  // leading END flushes any line noise at the receiver
        e->state = 1;
        return SLIP_END;
    case 1: {
        if (e->pos >= e->len) {
            e->state = 3;
            return SLIP_END;
        }
        uint8_t c = e->p[e->pos++];
        if (c == SLIP_END || c == SLIP_ESC) {
            e->pending = c == SLIP_END ? SLIP_ESC_END : SLIP_ESC_ESC;
            e->state = 2;
            return SLIP_ESC;
        }
        return c;
    }
    case 2:
        e->state = 1;
        return e->pending;
    default:
        return -1;
    }
}
