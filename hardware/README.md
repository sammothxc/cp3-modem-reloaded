# Compaq Portable III WiFi modem card (rev A)

A replacement for the internal Hayes modem card. It emulates the original card's
8250 UART on the modem slot and bridges it to WiFi with a Raspberry Pi Pico 2 W.
Every part is through-hole.

- `compaq_p3_modem_card.kicad_sch`: the schematic. It is **generated**, so edit
  `gen_schematic.py` rather than the .kicad_sch, then re-run it.
- `verify_schematic.py`: exports the netlist with kicad-cli and compares every
  pin against `expected_netlist.json`. It also runs ERC.
  Last result: 168 pins OK. ERC shows 8 warnings, all intentional:
  unused 74LS245 inputs (U2 A7, U3 A1–A7) are tied to GND.
- `compaq_p3_modem_card.kicad_pcb`: the board, **placed by hand in KiCad and
  routed with Freerouting**. 99.5 × 99.5 mm including the finger tab (under the
  fab's 100 × 100 mm price break), 2 layers, 1.6 mm. DRC + schematic parity: clean
  (only the U4 "differs from library" warning).
- `pcb_outline.py`: redraws the outline, the four M2 corner holes and the Pico
  antenna keep-outs on the saved board, without moving parts.
- `snap_grid.py`: nudges parts onto the 0.635 mm routing grid (≤ 0.32 mm moves).
- `silk_art.py`: puts `silkscreen-art.svg` on the top silkscreen (1.82×, between
  D1 and the right edge). Inkscape turns its text into outlines, so the fonts
  (Retronoid, Xcelsion Chrome Italic) must be installed. `--side back` mirrors it
  onto the solder side.
- `finish_pcb.py`: after routing, adds the GND pours (card body only, not the
  finger tab) and GND stitching vias on a 7.62 mm lattice, kept off the silkscreen.
- `gen_pcb.py`: the original generator. `place` would overwrite the hand
  layout, so it refuses to run if the board exists.

Layout flow: move parts in KiCad, save and close → `snap_grid.py` →
`pcb_outline.py` → `silk_art.py` → route with Freerouting in KiCad, save and
close → `finish_pcb.py` → DRC.

Don't add a rule area on the finger tab. KiCad's Specctra export (used for
Freerouting) turns even a pour-only rule area into a full keep-out, and the
fingers can't be reached.

Fab files:

```
kicad-cli pcb export gerbers --layers F.Cu,B.Cu,F.Silkscreen,B.Silkscreen,F.Mask,B.Mask,Edge.Cuts \
    --subtract-soldermask -o build/fab/ compaq_p3_modem_card.kicad_pcb
kicad-cli pcb export drill --format excellon --excellon-separate-th -o build/fab/ compaq_p3_modem_card.kicad_pcb
```

Order: 2 layers, 1.6 mm FR4, 1 oz, ENIG preferred for the edge fingers (HASL
works), 45° bevel on the finger edge optional. Smallest drill 0.35 mm (vias).
- `compaq_modem.kicad_sym` / `compaq_modem.pretty/`: the project library (slot
  card-edge symbol and footprint).
- `build/`: schematic PDF/PNG, netlist, ERC/DRC reports, renders, `fab/` Gerbers + drill files.

```
python3 -I gen_schematic.py && python3 -I verify_schematic.py
kicad-cli sch export pdf -o build/schematic.pdf compaq_p3_modem_card.kicad_sch
```

## How it works

| Block | Part | Job |
|---|---|---|
| J1 | card-edge fingers | modem slot: pre-decoded 8250 bus (see docs/NOTES.md for the pinout) |
| U2 | 74LS245 @ 5V | bus → Pico, always enabled: SA0–2, /CS, /IOR, /IOW, RESET |
| U1 | 74LS245 @ 5V | D0–7 transceiver. **/OE = buffered /CS** (hardware), DIR = Pico GP15 |
| U3 | 74LS245 @ 5V | IRQ output as a 1-bit tri-state buffer (A0→B0, /OE = IRQ_OE_n); tri-stated unless the firmware enables it (OUT2). Other channels unused |
| U4 | Pico 2 W | PIO answers the bus cycles; C code handles the 8250 registers, AT commands, SLIP and WiFi |
| D1 | 1N5817 | slot +5V → Pico VSYS (USB can stay plugged in) |
| J2 | 2×12 header | breakout of all 24 slot contacts: pin 2n−1 = An, 2n = Bn |
| J3 | 1×10 header | spare GPIO (GP18–22, 26–28) + 3V3/GND. GP20/21 = UART1 debug console |
| J4 | 1×2 header | Pico reset: short RUN to GND (jumper or tweezers) |

Safety properties built into the hardware:
- U1 can only drive the Compaq data bus while /CS is low, so even a crashed
  firmware can't jam the bus during other devices' cycles.
- R1 holds DIR at bus→Pico, and R2 holds the IRQ gate off, until the firmware
  takes over.

## Pico pin map

| GPIO | Net | | GPIO | Net |
|---|---|---|---|---|
| GP0–7 | PD0–7 (data via U1) | | GP14 | PRESET (bus RESET, active high) |
| GP8–10 | PA0–2 (SA0–2) | | GP15 | DATA_DIR (U1 DIR: 1 = bus→Pico, 0 = Pico→bus) |
| GP11 | PCS_n | | GP16 | IRQ_LVL |
| GP12 | PIOR_n | | GP17 | IRQ_OE_n (0 = drive IRQ onto the bus) |
| GP13 | PIOW_n | | GP18–22, 26–28 | J3 spare |

GP0–GP10 are contiguous so one PIO `in pins, 11` captures data + address on a
write. GP23/24/25/29 are used inside the Pico 2 W for the WiFi chip.

## Requirements and gotchas

- **Use a Pico 2 W (RP2350), not a Pico W (RP2040).** The 74LS245 outputs
  reach about 3.4V or more, and only the RP2350's GPIOs are 5V tolerant (while
  powered).
- U3 is a third 74LS245 because one was on hand. A 74HCT125/74LS125 would do the
  same job in a smaller package if the schematic is changed.
- Current from the slot +5V: three LS245s (up to ~90 mA each) + the Pico 2 W
  (up to a few hundred mA during WiFi bursts).
- Slot contacts A8, A10, A11 and B11 had no connection on the original card,
  and their function on the Compaq side is unknown. They go to J2 only.

## BOM (all through-hole)

| Ref | Value | Footprint | Notes |
|---|---|---|---|
| U1, U2, U3 | 74LS245 | DIP-20 | on hand |
| U4 | Raspberry Pi Pico 2 W | Pico THT (2×20, 17.78 mm rows) | ordered; on pin headers or sockets |
| D1 | 1N5817 / 1N5819 | DO-41, 10.16 mm | must be Schottky |
| C1–C3 | 100 nF | disc, 2.5 mm pitch | one per 245 |
| C4, C5 | 47 µF ≥10 V | radial 6.3 mm, 2.5 mm pitch | 22–100 µF is fine |
| R1, R2 | 4.7 kΩ | axial, 10.16 mm | 1k–4.7k OK |
| J4 | 1×2 pin header | 2.54 mm | RUN / reset |
| J2 | 2×12 pin header | 2.54 mm | breakout / test point |
| J3 | 1×10 pin header | 2.54 mm | |
| H1–H4 | M2 plated holes (GND) | 2.2 mm drill | body corners, for 3D-printed brackets (the card is shorter than the original, so its M3 hole is gone) |
