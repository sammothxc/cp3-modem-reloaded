# The original modem card and the modem slot

The original modem card was reverse-engineered on the bench, without opening the Compaq.
Everything the replacement relies on is here. If you have an original card too, the last
section shows how to check whether yours behaves the same.

## The original card

- Compaq sticker **Model 2661**, silkscreen **Hayes Model 320C2**, FCC ID **CNT9D92661**.
- A Hayes design, from 1987:
  - **Intel P8031AH** MCU running the AT firmware from a **D87C64** EPROM.
  - **Sierra SC11001CN** modem chip.
  - Hayes custom parts: 40-00084, 40-00086, and an 8-pin "003".
  - **Hayes VC2705-0001**, a 40-pin custom chip. This is the only chip wired to the slot.
- Crystal: **14.7456 MHz**, which is 8 × 1.8432 MHz, the standard PC UART clock.
- The VC2705 is an 8250-compatible UART. The PC side is on the slot. Its serial side talks to
  the 8031, at the baud rate the PC programs, and the 8031 autobauds on "AT".
- It runs on +5V only, with a GND plane on the component side and a +5V plane on the solder side.

## Slot pinout

Numbering: hold the card component side toward you, contacts pointing down.
A = component side, B = solder side, 1 = left. B(n) is directly behind A(n).

| # | A side (component) | B side (solder) |
|---|---|---|
| 1  | +5V | GND |
| 2  | D1 | D0 |
| 3  | D3 | D2 |
| 4  | D5 | D4 |
| 5  | D7 | D6 |
| 6  | IRQ (output, active high) | /CS (active low) |
| 7  | /IOR | /IOW |
| 8  | NC on card | RESET (active high) |
| 9  | A1 | A0 |
| 10 | NC on card | A2 |
| 11 | NC on card | NC on card |
| 12 | GND | +5V |

- It's a **pre-decoded 8250 bus**. The motherboard supplies /CS for the COM port's 8-byte
  range, so the card does no address decoding. A0–A2 go straight to the UART register select.
- **IRQ is gated by MCR OUT2**: tri-state when OUT2 = 0, and driven when OUT2 = 1 (low at idle,
  high on interrupt). That's standard PC COM-port behavior, and the line is probably shared.
- RESET is active high, like ISA RESET DRV.
- Power is mirrored (+5V at A1/B12, GND at A12/B1), so a card **inserted backwards shorts +5V
  to GND**.
- A8, A10, A11 and B11 aren't connected on the original card. Their function on the Compaq side
  is unknown, and the replacement brings them out on its J2 header.

## Reference values (original card, VC2705, after RESET)

| Reg (A2–A0) | Read at idle | Writable bits | Notes |
|---|---|---|---|
| 0 RBR/THR (DLAB=1: DLL) | — | — | |
| 1 IER (DLAB=1: DLM) | 0x00 | 0x0F | standard 8250 value; relied on by the map search, not logged separately |
| 2 IIR | **0x01** | none | no interrupt pending |
| 3 LCR | 0x00 | all (0xFF) | bit 7 = DLAB |
| 4 MCR | 0x00 | **0x1F** | DTR, RTS, OUT1, OUT2, LOOP |
| 5 LSR | **0x60** | **0x3F** | THRE + TEMT; bits 0–5 writable (8250 factory-test behavior) |
| 6 MSR | **0xF0** | **0x0F** | CTS, DSR, RI and DCD all asserted at idle |
| 7 (scratch) | **0xFF** | none | no scratch register, so software detects an 8250. No FIFO |

- IRQ (A6): with OUT2 = 0 it's **tri-state**. With OUT2 = 1 and IER = 0 it's driven **low**.
  With OUT2 = 1 and IER = THRE it's driven **high**.
- Loopback (MCR bit 4): DTR → MSR bit 5 (DSR), RTS → bit 4 (CTS), OUT1 → bit 6 (RI),
  OUT2 → bit 7 (DCD).
- AT answers at 1200 bps:

  | Command | Answer |
  |---|---|
  | `ATI0` | `139` |
  | `ATI1` | `000` |
  | `ATI2` | `OK` |
  | `ATI3` | `04-00001-13` |
  | `ATI4` | `000` |
  | `ATI5`–`ATI7` | `OK` |
  | `AT&V` | `ERROR` |

  It answered at 1200 but not at 2400, so it's probably a 1200 bps Smartmodem-class firmware.
  The replacement firmware copies these answers.

## Checking your own card

[`vc2705_probe.ino`](vc2705_probe.ino) is an Arduino Mega sketch. It drives the card's VC2705
directly through fly leads clipped onto the chip's legs, with the card **out of the computer**.
(The Arduino IDE will offer to put the sketch in a folder of the same name. Let it.)

Put a series resistor (220 Ω–2.2 kΩ) on every signal lead, in case a pin you drive turns out to
be one of the chip's outputs. Attach everything unpowered, and check that no clip bridges two
legs: pins 16–19 and 21–24 sit beside GND pin 20.

| VC2705 pin | Slot contact | Signal | Mega pin |
|---|---|---|---|
| 5  | B9  | A0 | 40 |
| 6  | A9  | A1 | 41 |
| 7  | B10 | A2 | 42 |
| 13 | B6  | /CS | 30 |
| 16 | B2  | D0 | 22 |
| 17 | A2  | D1 | 23 |
| 18 | B3  | D2 | 24 |
| 19 | A3  | D3 | 25 |
| 20 | —   | GND | GND |
| 21 | B4  | D4 | 26 |
| 22 | A4  | D5 | 27 |
| 23 | B5  | D6 | 28 |
| 24 | A5  | D7 | 29 |
| 26 | A6  | IRQ | 31 |
| 29 | B7  | /IOW | 32 |
| 30 | A7  | /IOR | 33 |
| 36 | B8  | RESET | 34 |
| 40 | —   | +5V | 5V |

The card draws roughly 150–300 mA, which USB power can usually handle. If the Mega browns out,
use a bench 5V supply with the grounds connected.

Open the serial monitor at 115200 baud and type `g` to run every test:

| Command | Test |
|---|---|
| `p` | Passive scan: which pins the card drives on its own |
| `b` | Brute force: finds which pin is CS/IOR/IOW/RESET/IRQ, and their polarities |
| `m` | Map: works out the address and data bit order from the reset values and writable-bit masks |
| `q` | IRQ test: checks the IRQ polarity and the OUT2 gating |
| `a` | AT test: sends `AT<CR>` at several baud rates and looks for `OK` |
| `r` | Results block |
| `t` | Terminal passthrough (`~` exits) |

Compare what you get with the tables above. If your card differs, please open an issue with the
`r` output.
