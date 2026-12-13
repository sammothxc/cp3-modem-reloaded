// Host tests for the UART model. Expected values come from the bench run against
// the original card's VC2705 (docs/ORIGINAL_CARD.md, "Reference values") where noted.
#include <stdio.h>
#include <stdlib.h>

#include "../src/uart8250.h"

static int fails, checks;
#define CHECK(cond, ...)                                              \
    do {                                                              \
        checks++;                                                     \
        if (!(cond)) {                                                \
            fails++;                                                  \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);               \
            printf(__VA_ARGS__);                                      \
            printf("\n");                                             \
        }                                                             \
    } while (0)

static ring_t to_pc, from_pc;
static u8250_t U;
static uint32_t now;

static void fresh(uint8_t model, bool pace) {
    to_pc.head = to_pc.tail = 0;
    from_pc.head = from_pc.tail = 0;
    now = 1000;
    u8250_init(&U, &to_pc, &from_pc, model, pace);
    u8250_service(&U, now);
}
static void run(uint32_t us) {  // advance time in 10 us steps
    for (uint32_t t = 0; t < us; t += 10) u8250_service(&U, now += 10);
}

static void test_bench_values(void) {
    fresh(UART_MODEL_8250, false);
    // "Check IIR (expect 0x01): 0x01", "Check LSR (expect 0x60): 0x60"
    CHECK(u8250_peek(&U, 2) == 0x01, "IIR idle %02x", u8250_peek(&U, 2));
    CHECK(u8250_peek(&U, 5) == 0x60, "LSR idle %02x", u8250_peek(&U, 5));
    CHECK(u8250_peek(&U, 4) == 0x00, "MCR idle");
    CHECK(u8250_peek(&U, 7) == 0xFF, "no scratch: reg 7 reads 0xFF");
    // The original read MSR = 0xF0 (RI asserted at idle). We present CTS|DSR|DCD = 0xB0:
    // RI only while "ringing". Documented difference.
    CHECK(u8250_peek(&U, 6) == 0xB0, "MSR idle %02x", u8250_peek(&U, 6));

    // writable-bit masks: addr 2: 00, 4: 1F, 5: 3F, 6: 0F, 7: 00
    const unsigned addr[] = {2, 4, 5, 6, 7};
    const uint8_t mask[] = {0x00, 0x1F, 0x3F, 0x0F, 0x00};
    for (int i = 0; i < 5; i++) {
        fresh(UART_MODEL_8250, false);
        u8250_write(&U, addr[i], 0x00);
        uint8_t r0 = u8250_peek(&U, addr[i]);
        fresh(UART_MODEL_8250, false);
        u8250_write(&U, addr[i], 0xFF);
        uint8_t r1 = u8250_peek(&U, addr[i]);
        CHECK((uint8_t)(r0 ^ r1) == mask[i], "addr %u writable mask %02x, want %02x", addr[i],
              r0 ^ r1, mask[i]);
    }
    // LCR fully read/write
    fresh(UART_MODEL_8250, false);
    int lcr_ok = 1;
    for (int v = 0; v < 256; v++) {
        u8250_write(&U, 3, (uint8_t)v);
        if (u8250_peek(&U, 3) != v) lcr_ok = 0;
    }
    CHECK(lcr_ok, "LCR not fully R/W");
    // IER: bits 0-3 only
    fresh(UART_MODEL_8250, false);
    u8250_write(&U, 1, 0xFF);
    CHECK(u8250_peek(&U, 1) == 0x0F, "IER mask");
}

static void test_irq_gating(void) {
    // Bench: IER=0 OUT2=0 -> tri-state; IER=0 OUT2=1 -> low; IER=THRE OUT2=1 -> high
    fresh(UART_MODEL_8250, false);
    CHECK(!u8250_irq_enabled(&U), "IRQ should be tri-stated at reset");
    u8250_write(&U, 4, MCR_OUT2);
    CHECK(u8250_irq_enabled(&U) && !u8250_intr(&U), "OUT2=1 IER=0: driven low");
    u8250_write(&U, 1, 0x02);
    CHECK(u8250_intr(&U), "IER=THRE with empty THR: interrupt");
    CHECK(u8250_peek(&U, 2) == 0x02, "IIR = THRE (%02x)", u8250_peek(&U, 2));
    u8250_read(&U, 2);  // reading IIR clears the THRE interrupt
    CHECK(!u8250_intr(&U), "IIR read clears THRE int");
    u8250_write(&U, 4, 0);
    CHECK(!u8250_irq_enabled(&U), "OUT2=0: tri-state");
}

static void test_loopback(void) {
    fresh(UART_MODEL_8250, false);
    u8250_write(&U, 4, MCR_LOOP | MCR_RTS);
    CHECK((u8250_peek(&U, 6) & 0xF0) == MSR_CTS, "loop RTS->CTS");
    u8250_write(&U, 4, MCR_LOOP | MCR_DTR);
    CHECK((u8250_peek(&U, 6) & 0xF0) == MSR_DSR, "loop DTR->DSR");
    u8250_write(&U, 4, MCR_LOOP | MCR_OUT1);
    CHECK((u8250_peek(&U, 6) & 0xF0) == MSR_RI, "loop OUT1->RI");
    u8250_write(&U, 4, MCR_LOOP | MCR_OUT2);
    CHECK((u8250_peek(&U, 6) & 0xF0) == MSR_DCD, "loop OUT2->DCD");
    CHECK(!u8250_irq_enabled(&U), "no bus IRQ in loopback");
    u8250_write(&U, 0, 0x5A);
    run(100);
    CHECK(u8250_peek(&U, 5) & LSR_DR, "loopback byte received");
    CHECK(u8250_read(&U, 0) == 0x5A, "loopback data");
    CHECK(ring_count(&from_pc) == 0, "loopback must not reach the modem");
}

static void test_data_flow(void) {
    fresh(UART_MODEL_8250, false);
    u8250_write(&U, 1, 0x01);  // RX interrupt
    ring_put(&to_pc, 'O');
    ring_put(&to_pc, 'K');
    run(20);
    CHECK(u8250_peek(&U, 2) == 0x04, "IIR rx data (%02x)", u8250_peek(&U, 2));
    CHECK(u8250_read(&U, 0) == 'O', "first byte");
    run(20);
    CHECK(u8250_read(&U, 0) == 'K', "second byte");
    run(20);
    CHECK(!(u8250_peek(&U, 5) & LSR_DR), "drained");
    CHECK(u8250_peek(&U, 2) == 0x01, "no int");

    u8250_write(&U, 0, 'A');
    CHECK(!(u8250_peek(&U, 5) & LSR_THRE), "THRE clear after write");
    run(20);
    CHECK(ring_get(&from_pc) == 'A', "byte reached the modem");
    CHECK(u8250_peek(&U, 5) & LSR_THRE, "THRE set again");
}

static void test_dlab(void) {
    fresh(UART_MODEL_8250, false);
    u8250_write(&U, 3, 0x83);
    u8250_write(&U, 0, 0x60);  // 1200 baud
    u8250_write(&U, 1, 0x00);
    CHECK(u8250_peek(&U, 0) == 0x60 && u8250_peek(&U, 1) == 0, "DLL/DLM");
    u8250_write(&U, 3, 0x03);
    CHECK(u8250_divisor(&U) == 96, "divisor 96");
    CHECK(U.char_real_us == 8333, "1200 8N1 char time %u", U.char_real_us);
    u8250_reset(&U);
    CHECK(u8250_divisor(&U) == 96, "RESET keeps the divisor");
}

static void test_pacing(void) {
    fresh(UART_MODEL_8250, true);
    u8250_write(&U, 3, 0x83);
    u8250_write(&U, 0, 12);  // 9600
    u8250_write(&U, 3, 0x03);
    ring_put(&to_pc, '1');
    ring_put(&to_pc, '2');
    run(20);
    CHECK(u8250_read(&U, 0) == '1', "paced 1st");
    run(500);
    CHECK(!(u8250_peek(&U, 5) & LSR_DR), "2nd byte must wait one character time");
    run(600);
    CHECK(u8250_read(&U, 0) == '2', "paced 2nd");
}

static void test_16550(void) {
    fresh(UART_MODEL_16550A, false);
    CHECK(u8250_peek(&U, 2) == 0x01, "FIFO off: IIR 01");
    u8250_write(&U, 7, 0x55);
    CHECK(u8250_peek(&U, 7) == 0x55, "scratch works");
    u8250_write(&U, 2, 0xC7);  // enable, clear both, trigger 14
    CHECK((u8250_peek(&U, 2) & 0xC0) == 0xC0, "FIFO detected as 16550A");
    u8250_write(&U, 1, 0x01);
    for (int i = 0; i < 20; i++) ring_put(&to_pc, (uint8_t)('a' + i));
    run(200);
    CHECK(U.rx_count == 16, "FIFO filled to 16 (%u)", U.rx_count);
    CHECK((u8250_peek(&U, 2) & 0x0F) == 0x04, "rx trigger int");
    for (int i = 0; i < 16; i++) u8250_read(&U, 0);
    run(200);
    CHECK(U.rx_count == 4, "rest delivered (%u)", U.rx_count);
    CHECK((u8250_peek(&U, 2) & 0x0F) == 0x0C || (u8250_peek(&U, 2) & 0x0F) == 0x01,
          "below trigger");
    run(20000);  // > 4 character times at 9600
    CHECK((u8250_peek(&U, 2) & 0x0F) == 0x0C, "char timeout int (%02x)", u8250_peek(&U, 2));
    u8250_read(&U, 0);
    CHECK((u8250_peek(&U, 2) & 0x0F) != 0x0C, "timeout cleared by RBR read");
}

int main(void) {
    test_bench_values();
    test_irq_gating();
    test_loopback();
    test_data_flow();
    test_dlab();
    test_pacing();
    test_16550();
    printf("uart8250: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
