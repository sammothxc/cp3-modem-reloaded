// Slot bus: GPIO/PIO/DMA setup and the core 1 loop that runs the UART model.
//
// Core 1 must never touch flash (core 0 erases a flash sector to save settings),
// so everything it runs is placed in RAM: core1_main and the u8250_* functions
// (see U8250_FN), plus forced-inline helpers. tools/check_ram_only.sh verifies
// this on the built ELF.
#include "bus.h"

#include "bus.pio.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/structs/sio.h"
#include "hardware/timer.h"
#include "pico/multicore.h"
#include "uart8250.h"

#define BUS_PIO pio0
enum { SM_RD = 0, SM_MON = 1, SM_WR = 2 };

ring_t ring_to_pc, ring_from_pc;
bus_shared_t bus_shared;

static u8250_t U;
// Register values the DMA serves PC reads from. Address must be 8-byte aligned:
// the PIO builds the read address as (base >> 3) << 3 | register.
static volatile uint8_t regtab[8] __attribute__((aligned(8)));

#define FORCE_INLINE static inline __attribute__((always_inline))

FORCE_INLINE bool rx_empty(unsigned sm) {
    return BUS_PIO->fstat & (1u << (PIO_FSTAT_RXEMPTY_LSB + sm));
}

// IRQ to the slot: U3 is enabled by IRQ_OE_N. The Pico also tri-states its own
// IRQ_LVL pin while disabled, so the OUT2 gating can be bench-tested without U3.
FORCE_INLINE void irq_out(void) {
    if (u8250_irq_enabled(&U)) {
        if (u8250_intr(&U))
            sio_hw->gpio_set = 1u << PIN_IRQ_LVL;
        else
            sio_hw->gpio_clr = 1u << PIN_IRQ_LVL;
        sio_hw->gpio_oe_set = 1u << PIN_IRQ_LVL;
        sio_hw->gpio_clr = 1u << PIN_IRQ_OE_N;  // level first, then enable
    } else {
        sio_hw->gpio_set = 1u << PIN_IRQ_OE_N;  // tri-state first
        sio_hw->gpio_oe_clr = 1u << PIN_IRQ_LVL;
    }
}

FORCE_INLINE void publish(void) {
    u8250_fill_table(&U, regtab);
    irq_out();
}

// Handle everything the PIO captured. Returns true if the UART state changed.
// More than one access queued means the PC may have read a register before the
// previous access's side effects reached the table: counted in bus_shared.late.
FORCE_INLINE bool drain_bus(void) {
    bool changed = false;
    unsigned n = 0;
    while (!rx_empty(SM_WR)) {
        uint32_t s = BUS_PIO->rxf[SM_WR];
        if (!(s & (1u << 11))) {  // bit 11 = /CS at the time of the write
            u8250_write(&U, (s >> 8) & 7, (uint8_t)s);
            bus_shared.writes++;
            changed = true;
            n++;
        }
    }
    while (!rx_empty(SM_MON)) {
        u8250_read_commit(&U, BUS_PIO->rxf[SM_MON] & 7);
        bus_shared.reads++;
        changed = true;
        n++;
    }
    if (n > 1) bus_shared.late++;
    if (changed) publish();
    return changed;
}

static void __not_in_flash_func(core1_main)(void) {
    uint32_t opt_seen = bus_shared.opt_seq;
    bool in_reset = false;
    for (;;) {
        drain_bus();

        bool changed = false;
        if (sio_hw->gpio_in & (1u << PIN_RESET)) {  // slot RESET is active high
            if (!in_reset) {
                in_reset = true;
                bus_shared.reset_count++;
            }
            u8250_reset(&U);
            changed = true;
        } else {
            in_reset = false;
        }
        if (bus_shared.opt_seq != opt_seen) {
            opt_seen = bus_shared.opt_seq;
            u8250_set_options(&U, bus_shared.opt_model, bus_shared.opt_pace);
            changed = true;
        }
        if (bus_shared.msr_in != U.msr_in) {
            u8250_set_msr_inputs(&U, bus_shared.msr_in);
            changed = true;
        }
        if (changed) publish();

        drain_bus();  // keep bus latency low: check again before the timers
        if (u8250_service(&U, timer_hw->timerawl)) publish();
        bus_shared.mcr = U.mcr;
        bus_shared.divisor = u8250_divisor(&U);
    }
}

void bus_init(uint8_t model, bool pace) {
    // IRQ output tri-stated before anything else (R2 also holds it off)
    gpio_init(PIN_IRQ_OE_N);
    gpio_put(PIN_IRQ_OE_N, 1);
    gpio_set_dir(PIN_IRQ_OE_N, GPIO_OUT);
    gpio_init(PIN_IRQ_LVL);  // input (hi-Z) until OUT2 enables the IRQ
    gpio_put(PIN_IRQ_LVL, 0);
    gpio_disable_pulls(PIN_IRQ_LVL);

    // Inputs from U2. Pulls off: the 74LS245 always drives them.
    for (uint p = PIN_A0; p <= PIN_RESET; p++) {
        gpio_init(p);
        gpio_set_dir(p, GPIO_IN);
        gpio_disable_pulls(p);
    }
    for (uint p = PIN_D0; p < PIN_D0 + 8; p++) {
        pio_gpio_init(BUS_PIO, p);
        gpio_disable_pulls(p);
    }
    pio_gpio_init(BUS_PIO, PIN_DIR);

    u8250_init(&U, &ring_to_pc, &ring_from_pc, model, pace);
    bus_shared.opt_model = model;
    bus_shared.opt_pace = pace;
    bus_shared.msr_in = U.msr_in;
    u8250_fill_table(&U, regtab);

    pio_sm_claim(BUS_PIO, SM_RD);
    pio_sm_claim(BUS_PIO, SM_MON);
    pio_sm_claim(BUS_PIO, SM_WR);
    uint off_rd = pio_add_program(BUS_PIO, &bus_read_program);
    uint off_mon = pio_add_program(BUS_PIO, &bus_rdmon_program);
    uint off_wr = pio_add_program(BUS_PIO, &bus_write_program);

    // read state machine
    pio_sm_config c = bus_read_program_get_default_config(off_rd);
    sm_config_set_in_pins(&c, PIN_A0);
    sm_config_set_in_shift(&c, false, false, 32);
    sm_config_set_out_pins(&c, PIN_D0, 8);
    sm_config_set_out_shift(&c, true, false, 32);
    sm_config_set_sideset_pins(&c, PIN_DIR);
    sm_config_set_jmp_pin(&c, PIN_CS);
    pio_sm_init(BUS_PIO, SM_RD, off_rd, &c);
    pio_sm_set_pins_with_mask(BUS_PIO, SM_RD, 1u << PIN_DIR, 1u << PIN_DIR);  // bus -> Pico
    pio_sm_set_pindirs_with_mask(BUS_PIO, SM_RD, 1u << PIN_DIR, (1u << PIN_DIR) | (0xFFu << PIN_D0));
    pio_sm_put(BUS_PIO, SM_RD, (uint32_t)regtab >> 3);  // X = table address >> 3
    pio_sm_exec(BUS_PIO, SM_RD, pio_encode_pull(false, true));
    pio_sm_exec(BUS_PIO, SM_RD, pio_encode_mov(pio_x, pio_osr));

    // read monitor
    c = bus_rdmon_program_get_default_config(off_mon);
    sm_config_set_in_pins(&c, PIN_A0);
    sm_config_set_in_shift(&c, false, true, 3);
    sm_config_set_jmp_pin(&c, PIN_CS);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_RX);
    pio_sm_init(BUS_PIO, SM_MON, off_mon, &c);

    // write state machine
    c = bus_write_program_get_default_config(off_wr);
    sm_config_set_in_pins(&c, PIN_D0);
    sm_config_set_in_shift(&c, false, false, 32);
    sm_config_set_jmp_pin(&c, PIN_IOW);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_RX);
    pio_sm_init(BUS_PIO, SM_WR, off_wr, &c);

    // DMA: A takes "table address + reg" from the read SM and writes it into B's
    // read-address trigger; B copies that byte into the read SM's TX FIFO and re-arms A.
    int cha = dma_claim_unused_channel(true);
    int chb = dma_claim_unused_channel(true);
    dma_channel_config ca = dma_channel_get_default_config(cha);
    channel_config_set_transfer_data_size(&ca, DMA_SIZE_32);
    channel_config_set_read_increment(&ca, false);
    channel_config_set_write_increment(&ca, false);
    channel_config_set_dreq(&ca, pio_get_dreq(BUS_PIO, SM_RD, false));
    channel_config_set_high_priority(&ca, true);
    dma_channel_config cb = dma_channel_get_default_config(chb);
    channel_config_set_transfer_data_size(&cb, DMA_SIZE_8);
    channel_config_set_read_increment(&cb, false);
    channel_config_set_write_increment(&cb, false);
    channel_config_set_chain_to(&cb, cha);
    channel_config_set_high_priority(&cb, true);
    dma_channel_configure(chb, &cb, &BUS_PIO->txf[SM_RD], regtab, 1, false);
    dma_channel_configure(cha, &ca, &dma_hw->ch[chb].al3_read_addr_trig, &BUS_PIO->rxf[SM_RD], 1,
                          true);

    pio_set_sm_mask_enabled(BUS_PIO, (1u << SM_RD) | (1u << SM_MON) | (1u << SM_WR), true);
    multicore_launch_core1(core1_main);
}
