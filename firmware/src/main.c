// Compaq Portable III WiFi modem card firmware (Raspberry Pi Pico 2 W).
//
// core 1: slot bus + 8250/16550 model (bus.c, uart8250.c), RAM only
// core 0: AT interpreter (modem.c), WiFi/TCP (net.c), settings (config.c)
// Debug log: UART1 on GP20 (TX) / GP21 (RX), 115200 8N1, header J3.
#include <stdarg.h>
#include <stdio.h>

#include "bus.h"
#include "hardware/uart.h"
#include "modem.h"
#include "pico/cyw43_arch.h"
#include "pico/stdlib.h"

void config_load(modem_cfg_t *c);

static void dbg(const char *fmt, ...) {
    char b[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    uart_puts(uart1, b);
    uart_puts(uart1, "\r\n");
}

int main(void) {
    static modem_cfg_t cfg;
    config_load(&cfg);
    // The UART must answer before the BIOS probes the COM ports: bus first.
    bus_init(cfg.uart_model, cfg.pace);

    uart_init(uart1, 115200);
    gpio_set_function(20, UART_FUNCSEL_NUM(uart1, 20));
    gpio_set_function(21, UART_FUNCSEL_NUM(uart1, 21));
    stdio_init_all();  // USB serial = a second terminal on the same modem
    dbg("p3modem " FW_VERSION " up, UART model %s", cfg.uart_model ? "16550A" : "8250");

    if (cyw43_arch_init()) {
        dbg("cyw43 init failed");
    } else {
        cyw43_arch_enable_sta_mode();
    }
    modem_init(&cfg);

    int last_wifi = -1;
    for (;;) {
        cyw43_arch_poll();
        modem_poll();
        char ip[20] = "";
        int w = hal_wifi_state(ip, sizeof ip);
        if (w != last_wifi) {
            dbg("wifi state %d %s (bus: %lu reads, %lu writes)", w, ip,
                (unsigned long)bus_shared.reads, (unsigned long)bus_shared.writes);
            last_wifi = w;
        }
    }
}
