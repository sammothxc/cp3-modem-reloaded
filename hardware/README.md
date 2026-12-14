# Hardware

## Main PCB Components
| Block | Part | Job |
| --- | --- | --- |
| J1 | card-edge fingers | modem slot: pre-decoded 8250 bus (see docs/ORIGINAL_CARD.md for the pinout) |
| U2 | 74LS245 @ 5V | bus -> Pico, always enabled: SA0-2, /CS, /IOR, /IOW, RESET |
| U1 | 74LS245 @ 5V | D0-7 transceiver. /OE = buffered /CS (hardware), DIR = Pico GP15 |
| U3 | 74LS245 @ 5V | IRQ output as a 1-bit tri-state buffer (A0 -> B0, /OE = IRQ_OE_n); tri-stated unless the firmware enables it (OUT2). Other channels unused |
| U4 | Pico 2 W | PIO answers the bus cycles; C code handles the 8250 registers, AT commands, SLIP and WiFi |
| D1 | 1N5817 | slot +5V -> Pico VSYS (USB can stay plugged in) |
| J2 | 2×12 header | breakout of all 24 slot contacts: pin 2n−1 = An, 2n = Bn |
| J3 | 1×10 header | spare GPIO (GP18-22, 26-28) + 3V3/GND. GP20/21 = UART1 debug console |
| J4 | 1×2 header | Pico reset: short RUN to GND (jumper or tweezers) |

- U1 can only drive the Compaq data bus while /CS is low, so even a crashed
  firmware can't jam the bus during other devices' cycles.
- R1 holds DIR at bus -> Pico, and R2 holds the IRQ gate off, until the firmware
  takes over.
- Use a Pico 2 W (RP2350), not a Pico W (RP2040). The 74LS245 outputs
  reach about 3.4V or more, and only the RP2350's GPIOs are 5V tolerant (while
  powered).
- Slot contacts A8, A10, A11 and B11 had no connection on the original card,
  and their function on the Compaq side is unknown. They go to J2 only.
  

## Pico pin map

GP0-GP10 are contiguous so one PIO `in pins, 11` captures data + address on a
write. GP23/24/25/29 are used inside the Pico 2 W for the WiFi chip.

| GPIO | Net |  | GPIO | Net |
| --- | --- | --- | --- | --- |
| GP0-7 | PD0-7 (data via U1) |  | GP14 | PRESET (bus RESET, active high) |
| GP8-10 | PA0-2 (SA0-2) |  | GP15 | DATA_DIR (U1 DIR: 1 = bus -> Pico, 0 = Pico -> bus) |
| GP11 | PCS_n |  | GP16 | IRQ_LVL |
| GP12 | PIOR_n |  | GP17 | IRQ_OE_n (0 = drive IRQ onto the bus) |
| GP13 | PIOW_n |  | GP18-22, 26-28 | J3 spare |

## BOM (all through-hole)

| Ref | Value | Footprint | Notes |
| --- | --- | --- | --- |
| U1, U2, U3 | 74LS245 | DIP-20 | on hand |
| U4 | Raspberry Pi Pico 2 W | Pico THT (2x20, 17.78 mm rows) | ordered; on pin headers or sockets |
| D1 | 1N5817 / 1N5819 | DO-41, 10.16 mm | must be Schottky |
| C1-C3 | 100 nF | disc, 2.5 mm pitch | one per 245 |
| C4, C5 | 47 uF >10 V | radial 6.3 mm, 2.5 mm pitch | 22-100 uF works |
| R1, R2 | 4.7 kΩ | axial, 10.16 mm | 1k-4.7k works |
| J4 | 1x2 pin header | 2.54 mm | RUN / reset |
| J2 | 2x12 pin header | 2.54 mm | breakout / test point |
| J3 | 1x10 pin header | 2.54 mm |  |
| H1-H4 | M2 plated holes (GND) | 2.2 mm drill | body corners, for 3D-printed brackets (the card is shorter than the original, so its M3 hole is gone) |
