// Single-producer / single-consumer byte ring, safe between the two RP2350 cores
// (one core writes, the other reads). Also builds on a PC for the host tests.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RING_SIZE 4096u  // power of two
#define RING_FN static inline __attribute__((always_inline))

#if defined(__arm__)
#define RING_BARRIER() __asm volatile("dmb" ::: "memory")
#else
#define RING_BARRIER() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#endif

typedef struct {
    volatile uint32_t head;  // written by the producer only
    volatile uint32_t tail;  // written by the consumer only
    uint8_t buf[RING_SIZE];
} ring_t;

RING_FN uint32_t ring_count(const ring_t *r) { return r->head - r->tail; }
RING_FN uint32_t ring_space(const ring_t *r) { return RING_SIZE - (r->head - r->tail); }

RING_FN bool ring_put(ring_t *r, uint8_t b) {
    uint32_t h = r->head;
    if (h - r->tail >= RING_SIZE) return false;
    r->buf[h & (RING_SIZE - 1)] = b;
    RING_BARRIER();
    r->head = h + 1;
    return true;
}

RING_FN int ring_get(ring_t *r) {
    uint32_t t = r->tail;
    if (r->head == t) return -1;
    RING_BARRIER();
    uint8_t b = r->buf[t & (RING_SIZE - 1)];
    RING_BARRIER();
    r->tail = t + 1;
    return b;
}

// Consumer-side flush.
RING_FN void ring_drain(ring_t *r) { r->tail = r->head; }
