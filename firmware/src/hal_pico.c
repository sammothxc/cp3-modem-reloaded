// HAL glue on the Pico: the DTE side (PC via the emulated UART + USB-serial mirror).
#include <stdio.h>

#include "bus.h"
#include "hal.h"
#include "hardware/sync.h"
#include "pico/stdio_usb.h"
#include "pico/stdlib.h"
#include "uart8250.h"

static bool binary;  // SLIP mode: USB is a separate status console

static int usb_getc(void) {
    int c = getchar_timeout_us(0);
    return c == PICO_ERROR_TIMEOUT ? -1 : (c & 0xFF);
}

// Input from the PC's THR first, then from the USB serial port (bench testing).
int hal_dte_getc(void) {
    int c = ring_get(&ring_from_pc);
    if (c >= 0 || binary) return c;
    return usb_getc();
}

void hal_dte_binary(bool on) { binary = on; }
int hal_aux_getc(void) { return binary ? usb_getc() : -1; }
void hal_aux_puts(const char *s) {
    if (!stdio_usb_connected()) return;
    while (*s) putchar_raw(*s++);
}

size_t hal_dte_space(void) { return ring_space(&ring_to_pc); }

// Output goes to the PC and is mirrored to USB serial when a host is connected.
void hal_dte_putc(uint8_t c) {
    ring_put(&ring_to_pc, c);
    if (!binary && stdio_usb_connected()) putchar_raw(c);
}

bool hal_dte_dtr(void) { return bus_shared.mcr & MCR_DTR; }

bool hal_dte_reset_seen(void) {
    static uint32_t seen;
    uint32_t r = bus_shared.reset_count;
    bool s = r != seen;
    seen = r;
    return s;
}

void hal_dte_status(bool dcd, bool ri) {
    bus_shared.msr_in = MSR_CTS | MSR_DSR | (dcd ? MSR_DCD : 0) | (ri ? MSR_RI : 0);
}

uint32_t hal_dte_baud(void) {
    uint32_t d = bus_shared.divisor;
    return d ? 115200u / d : 0;
}

void hal_uart_options(uint8_t model, bool pace) {
    bus_shared.opt_model = model;
    bus_shared.opt_pace = pace;
    __dmb();
    bus_shared.opt_seq++;
}

uint32_t hal_millis(void) { return to_ms_since_boot(get_absolute_time()); }

void hal_bus_stats(char *buf, size_t len) {
    snprintf(buf, len, "bus: %lu reads, %lu writes, %lu late, %lu resets, divisor %u",
             (unsigned long)bus_shared.reads, (unsigned long)bus_shared.writes,
             (unsigned long)bus_shared.late, (unsigned long)bus_shared.reset_count,
             (unsigned)bus_shared.divisor);
}
