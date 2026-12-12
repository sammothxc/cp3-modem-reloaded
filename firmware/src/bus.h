// Slot bus: PIO + DMA register reads, core 1 UART model, IRQ output.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "ring.h"

#define PIN_IRQ_LVL 16  // U3 A0: IRQ level
#define PIN_IRQ_OE_N 17 // U3 /OE: 0 = drive IRQ onto the slot

extern ring_t ring_to_pc;    // core 0 -> PC
extern ring_t ring_from_pc;  // PC -> core 0

typedef struct {
    // core 1 -> core 0
    volatile uint8_t mcr;
    volatile uint16_t divisor;
    volatile uint32_t reset_count;
    volatile uint32_t reads, writes;
    volatile uint32_t late;  // accesses that queued up behind another (see bus.c)
    // core 0 -> core 1
    volatile uint8_t msr_in;
    volatile uint8_t opt_model, opt_pace;
    volatile uint32_t opt_seq;
} bus_shared_t;

extern bus_shared_t bus_shared;

// Set up GPIO, PIO, DMA and start core 1. Call first thing at boot so the BIOS finds the UART.
void bus_init(uint8_t model, bool pace);
