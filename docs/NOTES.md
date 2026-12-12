# Compaq Portable III — Internal Modem Replacement ("Modem Reloaded")

> **Repo layout (2026-12-11):** paths in older log entries are historical. The
> project is now `firmware/`, `hardware/` (was `hardware/modem-card/`) and `docs/`
> (scan, outline, and the Mega probe sketch, was `bench/vc2705_probe/`). The edge
> adapter (`hardware/edge-adapter/`) was dropped. GitHub:
> https://github.com/sammothxc/cp3-modem-reloaded (MIT).

Project log. Goal: a drop-in board for the Portable III internal modem slot
that gives the machine self-contained internet (WiFi) while looking like a
normal Hayes modem / COM port to DOS and ELKS.

## Host machine setup

- Compaq Portable III (286 @ 12 MHz)
- Gotek floppy emulator
- SD-to-IDE adapter, running ELKS

## Modem connector

- 12-position double-sided card edge = 24 contacts
- The modem plugs into a daughterboard that is hard to reach when installed.
  Probing on the machine would mean more disassembly. Avoid that unless the
  bench trace can't resolve something.
- Have an **original Compaq internal modem** to reverse engineer on the bench.

### Pin numbering convention (use this everywhere)

Hold the card component side toward you, edge contacts pointing down.

- **A1–A12**: component-side contacts, left to right
- **B1–B12**: solder-side contacts, B1 directly behind A1

## ✅ DECODED: modem slot pinout (bench-verified 2026-12-11)

Found by driving the original card's VC2705 from an Arduino Mega
(sketch: `docs/vc2705_probe/`; the raw run logs aren't kept, the results are below).
To check whether another card behaves the same, run the sketch's `k`/`m`/`q`
commands and compare against **Reference values** below.
Two runs gave identical results, and the modem answered `AT` → `OK`, which
proves the whole map end to end.

Numbering: component side facing you, contacts down, A = component side,
B = solder side, 1 = left.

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

Facts about the slot:
- It's a **pre-decoded 8250 bus**. The motherboard supplies /CS for the COM
  port's 8-byte range, so the card does no address decoding.
- Data are odd bits on A and even bits on B. A0–A2 go straight to the UART
  register select.
- RESET is active high, like ISA RESET DRV, so it can drive a 16C550's MR
  directly.
- **IRQ is gated by MCR OUT2**: tri-state when OUT2=0, driven (low idle /
  high on interrupt) when OUT2=1. That's the standard PC COM-port behavior.
  The replacement must copy this (16C550 INTR → tri-state buffer such as a
  74HCT125, enabled by /OUT2), because the IRQ line is probably shared.
- The card uses +5V only. A8, A10, A11 and B11 are unused by this card and
  still unknown on the Compaq side.

### Reference values (original card, VC2705, after RESET)

| Reg (A2–A0) | Read at idle | Writable bits | Notes |
|---|---|---|---|
| 0 RBR/THR (DLAB=1: DLL) | — | — | |
| 1 IER (DLAB=1: DLM) | 0x00 | 0x0F | standard 8250 value; the map search relied on it, but it wasn't logged separately |
| 2 IIR | **0x01** | none (0x00) | 0x01 = no interrupt pending |
| 3 LCR | 0x00 | all (0xFF) | bit 7 = DLAB |
| 4 MCR | 0x00 | **0x1F** | DTR, RTS, OUT1, OUT2, LOOP |
| 5 LSR | **0x60** | **0x3F** | THRE + TEMT; bits 0–5 writable (factory test) |
| 6 MSR | **0xF0** | **0x0F** | CTS, DSR, RI, DCD all asserted at idle |
| 7 (scratch) | **0xFF** | none | no scratch register → software sees an 8250 |

- IRQ (slot A6): IER=0 with OUT2=1 → driven **low**. IER=THRE with OUT2=1 →
  driven **high**. OUT2=0 → **tri-state**.
- Loopback (MCR bit 4): DTR → MSR bit 5 (DSR), RTS → bit 4 (CTS), OUT1 →
  bit 6 (RI), OUT2 → bit 7 (DCD).
- AT answers at 1200 bps: `ATI0` 139, `ATI1` 000, `ATI2` OK, `ATI3`
  04-00001-13, `ATI4` 000, `ATI5`–`ATI7` OK, `AT&V` ERROR.

VC2705 behavior (8250-class, not 16450):
- **No scratch register.** Register 7 reads 0xFF (not driven). Software will
  detect it as an 8250. No FIFO.
- At idle, MSR reads 0xF0 (CTS, DSR, RI and DCD all asserted, as the
  8031/VC2705 present them). RI showing asserted at idle is odd. Note it.
- LSR bits 0–5 and MSR bits 0–3 are writable (8250 factory-test behavior).
- The serial link VC2705→8031 runs at the **PC-programmed baud rate**, and
  the 8031 autobauds on "AT". Answered OK at 1200. At 2400 the "AT<CR>" was
  echoed correctly but no OK came back, in both runs (open question: firmware
  timing? the first command after reset?). Retest with the terminal.

Original modem firmware responses (terminal, 1200 baud):
- `ATI0` → **`139`** (Hayes product code)
- `AT&V` → **`ERROR`** (the command isn't supported)
- `ATI1` → `000` · `ATI2` → (just `OK`) · `ATI3` → **`04-00001-13`** ·
  `ATI4` → `000` · `ATI5`–`ATI7` → (just `OK`)
  - ATI3 looks like a firmware/ROM ID (Hayes-style part number, maybe
    revision 13).
  - ATI1 "000" may be a ROM checksum field. ATI2 "OK" may be a ROM/RAM
    self-test result. Both are guesses.
  - ATI5–7 return a bare OK rather than ERROR, so the firmware seems to
    accept any ATIn and print nothing for undefined ones.
- Together with "OK at 1200 but not at 2400", this points to a **1200 bps
  Hayes Smartmodem-class firmware**, not a 2400. That's unconfirmed; ATI1
  and other ATIn codes could tell us more.
- Idea: the replacement's firmware could copy these exactly (ATI0 `139`,
  ATI3 `04-00001-13`, and so on) in case
  Compaq diagnostics or software identify the modem that way.

VC2705 pin map (custom 40-DIP): D0–D7 = 16,17,18,19,21,22,23,24 · A0–A2 =
5,6,7 · /CS = 13 · /IOW = 29 · /IOR = 30 · RESET = 36 · IRQ = 26 ·
GND = 2,3,15,20,28,34 · VCC = 4,8–12,14,40 · modem side (untraced) =
1,25,27,31,32,33,35,37,38,39.

**Consequence for the replacement board:** a standard 16C550 (or 16C450)
wired almost pin for pin, plus a '125 IRQ gate, plus the ESP on its serial
side. The ESP firmware has to autobaud (or the user fixes the rate), just as
the original 8031 does.

## Replacement board: build strategy (decided 2026-12-11)

Don't bet everything on one fab run. Build it in stages:

1. **Breadboard the core circuit (16C550 + IRQ gate + level shifting + ESP)
   and drive it from the Mega**, the same way we drove the VC2705. The probe
   sketch already speaks this exact bus (`k` roles + natural bit order). This
   proves the circuit and the ESP firmware with no PCB at all.
2. **At the same time, order a tiny "edge adapter" PCB**: gold fingers
   matching the slot on one end, a 2×12 header on the other, ribbon cable to
   the breadboard. Uses:
   - run the breadboard circuit in the real Compaq
   - probe the 4 unknown contacts (A8/A10/A11/B11) on the Compaq side
   - serve as the extender for any later debugging
   It's a trivial 2-layer board. Board thickness must match the original card.
3. **Final all-in-one card**, laid out only after steps 1–2 work, so one
   spin is likely enough.

**Making the edge adapter on the user's 3018 CNC (2026-12-11):**
Yes, it needs contacts on both faces. Three ways, simplest first:
- **A. Two single-sided 0.8 mm boards laminated back to back** (= 1.6 mm,
  match the original card's thickness). Mill each with the same outline
  program so they're identical, glue them flush in a square jig, and solder
  the ribbon wires straight onto pads on each face (12 per side). No header,
  no vias, no flip registration. The other end of the ribbon gets a 2×12 IDC
  connector.
- **B. True double-sided milling** with flip registration (alignment pins +
  mirror axis in FlatCAM). Works, but the header has a catch: there are no
  plated holes, so top-side traces have to be soldered on top under the
  header body. Use wire vias or solder the ribbon directly instead.
- **C. Have a fab make it.** Cheap, but adds shipping time.

Milled-finger gotchas:
- chamfer/file the leading edge so it doesn't damage the socket springs
- tin the bare copper (liquid tin is better than solder, which adds
  uneven thickness)
- front/back finger alignment within a few tenths of a mm; wide fingers help
- use height-map probing/autoleveling (e.g. Candle) for isolation routing
- FR4 dust is nasty: vacuum and a mask

**Decision (2026-12-11): the user will have a PCB fab make the edge adapter
too**, not the 3018. Less hassle than milling double-sided.

**Capturing the odd card outline:**
- Workstation resources: network flatbed **Canon TS7700** (SANE eSCL device
  `escl:https://192.168.8.105:443`, scannable from here with `scanimage`),
  plus PIL/numpy for tracing and Inkscape.
- Method: flatbed scan at **600 DPI**, **solder side down** (sits flat, so
  the outline is sharp), with a steel ruler beside the card for a scale
  check. Then a second scan component side down, for reference (jack
  position, tall parts). Claude traces the outline → KiCad Edge.Cuts and
  checks it against caliper numbers. (The solder-side scan is mirrored
  relative to the component-side view. Account for that.)
- Caliper checklist (ground truth to check the scan):
  - [ ] board thickness at the fingers
  - [ ] finger pitch: center of contact 1 to center of contact 12, ÷ 11
  - [ ] finger width, and finger length (board edge → end of copper)
  - [ ] distance from the end fingers to the nearest board edges
  - [ ] any keying notch: width, depth, position
  - [ ] mounting-hole diameters (the scan gives positions)
  - [ ] tallest component height on each side (incl. the RJ11 jack)

CNC vs fab for the FINAL card: DIP parts + an ESP dev board on headers is
millable. An ESP module footprint, TQFP parts and lots of vias without
plating is pushing a 3018. Plan: mill the adapter (and maybe a DIP
prototype), get the final card fabbed with plated vias and gold fingers.

### Card outline from the 600 DPI scan (2026-12-11)

Files in `reference/`:
- `solder_side_600dpi.png`: full-quality scan, solder side down, steel
  ruler in frame
- `solder_side_outline_overlay.png`: traced outline (red), holes (yellow)
  and finger centers on a quarter-size scan, for checking
- `card_outline_solder_view.json`: all numbers below, machine-readable

Scale check: the ruler's mm ticks give 23.653 px/mm along y (+0.13% vs
nominal 600 DPI). x uses nominal 600 DPI (not independently checked).
Expect roughly ±0.2 mm. Calipers are the authority for anything critical.

All values below are in the **solder-side view, as scanned**: origin at the
top-left of the board body, x right, y down, mm. For the component-side view
(what KiCad's top layer shows), mirror left-right.

- **Body**: 89.1–89.5 mm wide × 142.0–142.9 mm tall. That's almost exactly
  **3.50" × 5.625"**, so it was drawn on an inch grid.
- **Finger tab** on the right edge: y 13.30 → 46.02 (32.7 mm wide), sticking
  out to x = 103.67 (about 14.6 mm past the body edge).
- **Fingers**: 12 per side, **0.100" (2.54 mm) pitch** (measured 2.542).
  Centers at y = 15.62 … 43.59. About 1.35 mm wide (blurry; check with
  calipers). Gold runs from x ≈ 96.8 to the tab end (≈6.9 mm long). There's
  about 2.4 mm of margin from the end fingers to the tab edges.
- **Lower-left notch** (solder view): left edge steps in to x ≈ 10.6 mm from
  y = 113.05 down, then to 11.3 mm from y ≈ 129.3 to the bottom.
- **Small steps** (≤0.9 mm): top edge 0.36 mm lower for x < 15.24, bottom
  edge 0.87 mm higher for x > 60.96, right edge 0.46 mm further out above the
  tab than below it. They look real but don't matter. The new card should
  use the inner envelope at each step.
- **Mounting hole**: plated, ~6.7 mm pad, drill ≈3.2–3.5 mm, center
  (82.78, 110.24).
- **Dark ~2 mm spot** at (5.11, 5.31) near the top-left. It's *not*
  see-through in the scan, so it may not be a hole. Check.
- Also seen: a factory bodge wire (blue) on the solder side. Not relevant.

**Finger numbering vs the outline (to verify):** by our convention
(component side toward you, contacts down, 1 = left), position 1 should be
the finger **closest to the board's top edge** in the scan. On the solder
face that's B1 = GND. Check: that solder-side finger should beep to GND
(8031 pin 20).

### Card outline: CALIPER VALUES (user, 2026-12-11). These override the scan.

- **Body: 89.0 × 142.6 mm**
- **Finger tab: 32.5 mm wide, sticks out 14.5 mm**
- **Finger pitch: exactly 2.54 mm**
- **Only ONE notch** (the big one). All the other sub-mm "steps" were
  scanner noise.
- No component-side scan needed (tall parts everywhere), and the new design
  has **no phone jack**.
- Still from the scan only (±0.2 mm, confirm if critical): tab starts
  ≈13.3 mm from the long straight edge; notch ≈29.5 × 10.6 mm; mounting-hole
  center ≈6.2 mm from the tab-side edge and ≈110.2 mm from the long straight
  edge.

**Orientation picture (component side toward you, fingers pointing down):**
```
  +----------------------------------------+
  |.                                       |
  |                                        +------------+  <- notch
  |                                                     |
  |                      card body                      |
  |                                                     |
  |                                             (O)     |  <- mounting hole
  +-----+                  +----------------------------+
        | 1  2  3 ...  12  |   <- finger tab; 1 = leftmost
        +------------------+
```
- The tab sits toward the LEFT end of the bottom edge, and the notch is the
  top-RIGHT corner.
- The "." is the dark spot near the top-left corner.
- Contact 1 = leftmost finger = the one nearest the card's left edge.
  Front of it = A1 (+5V), back of it = B1 (GND).
- The number is a POSITION along the edge, and each position has two
  contacts: A<n> on the component side and B<n> on the solder side, directly
  behind each other. Seen from the solder side (fingers down), position 1 is
  the RIGHTMOST finger.

Physical measurements needed from the original card before ANY PCB:
- [ ] contact pitch (0.1" / 2.54 mm vs 0.156" / 3.96 mm?) and finger width/length
- [ ] board thickness (probably 1.6 mm / 0.062")
- [ ] card outline, mounting holes, keying notch position (if any)
- [ ] component height clearance in the bay; where the RJ11 opening is
- Easiest: a flatbed scan of both sides with a ruler in frame, plus caliper
  readings for pitch and thickness.

Tooling: KiCad is installed on the workstation (`kicad`, `kicad-cli`).

## Replacement board: schematic v0 (block level)

**Verify every pin number against the datasheet of the exact part bought.**
The 16C550 numbers below are for the standard 8250-family DIP-40 pinout.

1. **Edge connector**: pinout as decoded above.
2. **UART: 16C550 (TL16C550C or similar), at 5V**, so the PC side needs no
   level shifting.
   - D0–D7 (pins 1–8) ↔ edge data · A0/A1/A2 (pins 28/27/26) ↔ edge A0–A2
   - /CS2 (14) ← edge /CS · CS0 (12), CS1 (13) → +5V
   - /RD (22) ← edge /IOR, RD (21) → GND · /WR (19) ← edge /IOW, WR (18) → GND
   - /ADS (25) → GND (transparent address) · MR (35) ← edge RESET (both active high)
   - XTAL1/2 (16/17): **1.8432 MHz** crystal, so standard PC divisors work
   - RCLK (9) ← /BAUDOUT (15) (the standard tie)
   - DDIS, /TXRDY, /RXRDY not connected
3. **IRQ gate: 74HCT125**, A = INTR (30), /OE = /OUT2 (31), Y → edge IRQ.
   Tri-state when OUT2=0, matching the original (bench-verified).
4. **Level translation, serial side only**:
   - 5V → 3.3V (UART → ESP): SOUT, /RTS, /DTR, /OUT1, and /BAUDOUT (see 6)
     through a 74LVC125/LVC245 powered at 3.3V (LVC inputs tolerate 5V)
   - 3.3V → 5V (ESP → UART): SIN, /CTS, /DSR, /DCD, /RI direct, IF the chosen
     UART has TTL-level inputs at 5V (V_IH ≈ 2.0 V). Check the datasheet;
     otherwise use a 74AHCT/HCT buffer.
5. **ESP32 module with a u.FL antenna connector** (e.g. ESP32-WROOM-32UE,
   ESP32-C3-MINI-1U, or an S3 "U" variant) plus a 5V→3.3V LDO rated for
   ≥500 mA. Native-USB parts (C3/S3) can be flashed over USB-C, which could
   go out through the old RJ11 opening along with the antenna. Not chosen yet.
6. **Baud detection idea**: /BAUDOUT runs at 16× the PC-programmed baud rate.
   Feed it (level-shifted) to an ESP pin and measure it with the pulse
   counter, and the ESP always knows the exact rate the PC set, with no
   autobaud guessing.
7. Decoupling: 0.1 µF at every IC, plus bulk capacitance near the LDO
   (WiFi transmit peaks).

Open decisions: ESP variant · DIP vs PLCC/TQFP UART (check availability) ·
firmware base (Zimodem-like AT + SLIP for ELKS).

## Full replacement card: architecture v1 (2026-12-11)

User choices: **XIAO ESP32-C6** (has several already) · **hand-solder
everything** · **antenna and USB internal** · keep the **2×12 breakout**.

### XIAO ESP32-C6 facts (third-party pinout sources; confirm on the Seeed wiki)
- 11 GPIO on the edge pins (D0–D10), plus 4 JTAG pads on the back. **3.3V
  only, not 5V tolerant.**
- D0–D2 = GPIO0–2 · D3 = GPIO21 · D4 = GPIO22 · D5 = GPIO23 · D6 = GPIO16 (TX)
  · D7 = GPIO17 (RX) · D8 = GPIO19 · D9 = GPIO20 · D10 = GPIO18
- **The 5V pin = USB VBUS directly.** Feeding it from the slot while USB is
  plugged in would backfeed. → Feed it through a **Schottky diode** (1N5817).
- Antenna: onboard ceramic by default; u.FL selectable (GPIO3 low enables
  the switch, GPIO14 high = u.FL). Internal antenna means keep the default.
- No D pin is a C6 strapping pin (GPIO8/9/15), so all 11 are safe to use.

### Block design (all through-hole except the XIAO)
| Ref | Part | Job |
|---|---|---|
| U1 | 16C550, DIP-40, socketed (TL16C550BN / TL16C550CN / NS16C550A pulls) | The UART the PC sees |
| X1 | 1.8432 MHz oscillator can, 5V, DIP-8 | UART clock (standard PC divisors) |
| U2 | 74HCT125, DIP-14 | IRQ gate: A = INTR, /OE = /OUT2 → edge IRQ (tri-state like the original) |
| U3 | 74HCT245, DIP-20, at 5V | ESP (3.3V) → UART inputs: SIN, /CTS, /DSR, /DCD, /RI (HCT V_IH = 2.0V) |
| U4 | **74HC4050** (not HCT), DIP-16, at **3.3V** from the XIAO's 3V3 pin | UART (5V) → ESP: SOUT, /RTS, /DTR, /BAUDOUT, RESET, /OUT1 (4050 inputs tolerate > VCC) |
| M1 | XIAO ESP32-C6 on 2× 1×7 female headers | WiFi + AT/SLIP firmware |
| D1 | 1N5817 | slot +5V → XIAO 5V pin, no USB backfeed |
| RN1 | 10k pull-ups (to 3V3) on the ESP→UART lines | PC sees "inactive"/idle while the ESP boots |
| J1 | edge fingers (as the adapter) | slot |
| J2 | 2×12 header, pin 2n−1 = An, 2n = Bn | breakout / test point, all 24 contacts |
| C | 0.1µF per IC + osc, 10µF + 100µF on +5V, 10µF on 3V3 | decoupling |

### XIAO pin plan (draft)
| XIAO | GPIO | Signal | Direction |
|---|---|---|---|
| D7 | 17 | SOUT (UART TX data) | UART → ESP (U4) |
| D6 | 16 | SIN | ESP → UART (U3) |
| D0 | 0 | /RTS | UART → ESP |
| D1 | 1 | /DTR | UART → ESP |
| D2 | 2 | /BAUDOUT (16× baud, measured with the pulse counter) | UART → ESP |
| D9 | 20 | RESET (PC bus reset) | slot → ESP |
| D3 | 21 | /CTS | ESP → UART |
| D4 | 22 | /DCD | ESP → UART |
| D5 | 23 | /RI | ESP → UART |
| D8 | 19 | /DSR | ESP → UART |
| D10 | 18 | /OUT1 (spare, optional) | UART → ESP |

### UART part availability (web check 2026-12-11)
- TL16C550CN (PDIP-40): DigiKey says obsolete. Rochester Electronics and some
  brokers/Jameco still list it.
- **TL16C550BN (PDIP-40)** is listed at DigiKey and LCSC. The 16C550 pinout
  is standard across makers, but **check the exact datasheet before layout**.
- Fallback: NS16550AN / 16C550 pulls from the usual surplus sellers. Socket
  U1 either way.

### Still needed before PCB layout
- [ ] board thickness (calipers)
- [ ] notch exact size (scan says ≈29.5 × 10.6–11.3 mm; the user says it's
      one notch, so use calipers)
- [ ] maximum component height allowed on the component side (bay clearance)
- [ ] mounting-hole diameter + position (calipers)

## Option: FPGA instead of the discrete UART (2026-12-11)

The user has a **Vicharak Shrike-Lite**: RP2040 + Renesas **SLG47910V
ForgeFPGA** (1120 LUTs, 1120 FFs, 32 kb BRAM, 50 MHz internal osc + PLL,
19 GPIO on the chip). Vicharak docs say:
- headers expose **14 FPGA I/O + 23 RP2040 I/O, all 3.3V only** ("more than
  3.3 V can permanently damage the board")
- FPGA↔RP2040 internal links: EN→GPIO13, PWR→GPIO12, FPGA3→GPIO2 (SCLK),
  FPGA4→GPIO1 (SS), FPGA5→GPIO3 (SI), FPGA6→GPIO0 (SO/CONFIG),
  FPGA18→GPIO14, FPGA17→GPIO15. FPGA 17/18 are ALSO on the header through
  0 Ω resistors. Six of these links are usable as I/O after configuration.
- power: 5V via USB-C or the 5V header pin, **"do not power both ways at
  once"**, so use a Schottky from the slot and don't plug in USB while it's
  installed
- a **Shrike-fi** variant exists: **ESP32-S3 + the same FPGA**, 24 MCU I/O +
  14 FPGA I/O, two USB-C. Availability is unclear (not on sale as of this check).

Pin budget for an FPGA bus interface: D0–D7 + A0–A2 + /CS + /IOR + /IOW =
**14 = exactly the FPGA header count**. RESET and IRQ are slow, so they go to
the MCU instead.

Level shifting comes back (5V bus, 3.3V FPGA):
- 74LVC245 #1: data bus. /OE ← /CS, DIR ← /IOR, so no FPGA pins are spent
  on direction control.
- 74LVC245 #2: A0–A2, /CS, /IOR, /IOW, RESET in (1 spare)
- 74LVC1G125 (or LVC125): IRQ out, tri-state, 5V-tolerant when off
- LVC parts are SOIC/TSSOP/SOT only. No DIP.

Options compared:
| | Parts on the card | Programming | Notes |
|---|---|---|---|
| v1 discrete | 16C550 + osc + HCT125 + HCT245 + HC4050 + XIAO + diode + pull-ups | ESP only | Obsolete DIP UART; known-good architecture |
| **A: Shrike-Lite + XIAO** | Shrike + XIAO + 2× LVC245 + LVC1G125 + diode | FPGA gateware + RP2040 + ESP | Uses parts the user owns; 0 spare FPGA pins; 3 chips to program |
| **B: Shrike-fi** | Shrike-fi + 2× LVC245 + LVC1G125 + diode | FPGA + ESP32-S3 | Fewest parts, one board does everything; availability? |
| C: RP2040 PIO bus (no FPGA) | Shrike/Pico + XIAO + buffers | RP2040 + ESP | The PicoGUS-style approach; the FPGA goes unused |

FPGA wins: no obsolete UART, a true 16550 FIFO (fits in BRAM), and the
"serial" link to the ESP can run at any fixed fast rate (the PC's divisor is
just a number passed along). That makes the BAUDOUT trick unnecessary.
Risks: the FPGA is SRAM-configured by the MCU at boot, so it must be
configured **before the BIOS probes COM ports at POST**. Read-path timing on
the 12 MHz 286 bus is fine with combinational reads. Toolchain: Renesas Go
Configure / ForgeFPGA Workshop.

Validation path: the Mega bench harness (5V, same bus) can drive a
breadboarded Shrike + LVC245s before any PCB exists.

## Key open question: bus interface or serial interface?

| | A) Serial-level | B) Decoded bus |
|---|---|---|
| UART location | Motherboard | On the modem card |
| Edge carries | TXD, RXD, RTS, CTS, DTR, DSR, DCD, RI (TTL), power, maybe speaker/detect | D0–D7, A0–A2, chip select, IOR, IOW, IRQ, RESET, power |
| Replacement board | ESP + 5V↔3.3V level shifter | 16C550 UART + ESP on its serial side |
| Difficulty | Easier | A bit more work |

What gives it away on the card:
- 8250 / 16450 / 16550 / 82C50 → UART on card → **B**
- 74LS245 → data bus buffer → **B**
- 74LS138 / 74LS688 / PAL → card does its own address decode (if missing, the
  motherboard probably supplies a chip select)
- Modem chipset (Rockwell / Sierra / Exar / AMD): check the controller's
  datasheet for whether the host interface is serial or parallel
- 1488 / 1489 / MAX232 → RS-232 levels → **A** (unlikely here)

## Software plan (mostly existing pieces)

- No driver RE expected. The OS sees a standard 8250/16450 COM port with AT commands.
- Possible exception: a Compaq-specific power-enable or modem-detect line
  driven by a proprietary I/O register. Check during the edge trace.
- ESP firmware options:
  - **Zimodem**: Hayes WiFi modem for telnet BBSes (`ATDT host:port`)
  - **esp_slip_router** (martin-ger, ESP8266): SLIP ↔ WiFi router for real TCP/IP
  - Custom: AT mode by default, plus a command to switch into SLIP
- ELKS: `ktcp` supports SLIP/CSLIP over serial. That gives telnet, ftp, httpd, etc.
- Baud rate: a FIFO-less 16450 on a 12 MHz 286 is probably reliable only at
  about 19200–38400. A 16550 helps.

## Hardware gotchas

- ESP GPIOs are not 5V-tolerant → level shifting (74LVC245 / TXS0108 / 74AHCT)
- WiFi TX peaks around 300–500 mA → check the slot's +5V budget, use a proper LDO or buck
- Possible metal shielding → use a u.FL antenna module; route the antenna (and
  maybe USB for flashing) out through the old RJ11 hole

## If on-machine probing is ever needed

- Build a short ribbon-cable extender with a 12-position double-sided edge
  socket to bring the connector out of the machine.

---

## Data collected

### Original modem: label / part number

- Compaq sticker: **Model 2661**
- Silkscreen: **Hayes Model 320C2**
- FCC ID: **CNT9D92661** (the "2661" matches the Compaq model number)
- Search terms for docs: "Hayes 320C2", "Compaq 2661 modem", the FCC ID.
  The FCC database probably has nothing online from 1987, but it's worth a look.

### Original modem: chip list

Reference designators (U#) not recorded yet.

| Ref | Markings (full) | Package | What it is (best guess) | Notes |
|---|---|---|---|---|
| | P8031AH | 40-DIP | **Intel 8031**: 8051-family MCU with no internal ROM, runs from external EPROM | The modem's brain. Runs the Hayes AT command firmware. |
| | D87C64 | 28-DIP (cerdip) | **Intel 87C64**: 8K×8 CMOS EPROM *with on-chip address latch* (made to sit directly on the 8031's multiplexed bus) | Holds the AT firmware. Can be dumped. NOT a plain 2764 pinout, so check programmer support before reading it. |
| | Hayes 40-00084 | 28-DIP | Hayes custom part | Unknown. Trace it. |
| | Hayes 003 8704 | 8-DIP | Hayes-labeled 8-pin part | Guess: serial EEPROM for stored profiles (AT&W), or an op-amp/audio part. Trace it. 8704 = date code, 1987 week 4. |
| | Hayes 40-00086 | 24-DIP | Hayes custom part | Unknown. Trace it. |
| | Sierra Semiconductor **SC11001CN**, 8702 | 24-DIP | Sierra modem IC: **modem datapump / analog front end** | 8702 = date code. CN = plastic DIP. Gets replaced by the ESP anyway, so the details only matter for curiosity. |
| | Hayes VC2705-0001 40-00115 | 40-DIP | Hayes custom ASIC (the "VC" prefix may mean a VLSI Technology gate array) | **Prime suspect for the host interface.** A 40-pin custom chip on a Hayes internal modem is a strong hint for an 8250-compatible UART emulation sitting on the PC bus. |

**Takeaways (2026-11-15):**
- This is a **Hayes-designed** modem (Hayes made it for Compaq): 8031 + firmware EPROM + custom gate arrays + Sierra modem chip.
- No 74LS245, no discrete 8250/16450, no RS-232 drivers.
- The 8031 talks to the modem side, so it doesn't touch the PC bus directly.
  Whatever the PC sees comes from one of the custom chips.
- Leading hypothesis: **interface B (decoded bus)**, with the VC2705 40-pin
  ASIC acting as the 8250-compatible UART seen by the PC. Not confirmed. The
  edge trace will settle it:
  - ~8 edge pins going to the VC2705 that act like a data bus → bus interface
  - only ~2–8 signal pins, going to the 8031's serial pins (P3.0 RXD = pin 10,
    P3.1 TXD = pin 11) or other port pins → serial interface
- Software RE fallback: the 87C64 firmware can be dumped and disassembled
  (8051 code) to see how the 8031 drives the custom chips. Probably not needed.

### Original modem: edge-pin trace

**First pass, 2026-11-15 (chip-level only, pin numbers not recorded yet):**
- Top edge (A side): **9** contacts go to the VC2705 (some may be GND),
  **3** go to no chip
- Bottom edge (B side): **11** contacts go to the VC2705, **1** goes to no chip
- Total: **20 to the VC2705, 4 to no chip**, and none to the 8031, EPROM,
  Sierra chip or other Hayes chips
- The board is multilayer with ground pour on both outer layers, so traces
  can't be followed by eye. Everything has to be continuity-probed.

**Interpretation:** This confirms the **bus interface (B)**. The VC2705 is
the PC-facing chip, almost certainly an 8250/16450-compatible UART emulation.
A minimal 8250-style bus is D0–D7, A0–A2, CS, IOR, IOW, IRQ and RESET, which
is 16 signals. 16 signals plus about 4 grounds = 20, which fits exactly. The 4
non-chip contacts are probably power (+5V, ±12V) and/or speaker audio.

**Correction, 2026-11-15:** The outer layers are **top = GND plane** and
**bottom = VCC (+5V) plane**, not ground on both. Of the 20 contacts that
reached the VC2705, **4 are power: one GND and one VCC on each side** (A and
B). Exact contact numbers not recorded yet. They "reached the VC2705" only
through its supply pins.

So the real breakdown is:
- **4 power contacts**: 2× GND, 2× +5V (one of each per side)
- **16 signal contacts to the VC2705**, which exactly matches the 16-signal
  minimal 8250 bus (D0–D7, A0–A2, CS, IOR, IOW, IRQ, RESET). Strong confirmation.
- **4 contacts to no chip**: still unknown. Candidates are ±12V, speaker
  audio, or unused/reserved.

Ground and +5V reference points for probing:
- 8031 (40-DIP): pin 20 = GND, pin 40 = +5V
- 87C64 (28-DIP): pin 14 = GND, pin 28 = +5V

**Full trace, 2026-11-15:**

| Edge | VC2705 pin | Group / hypothesis | Notes | **Decoded signal (bench-verified 2026-12-11)** |
|---|---|---|---|---|
| A1 | — | **+5V** | VCC plane | **+5V** |
| A2 | 17 | data bus | | **D1** |
| A3 | 19 | data bus | | **D3** |
| A4 | 22 | data bus | | **D5** |
| A5 | 24 | data bus | | **D7** |
| A6 | 26 | control (CS/IOR/IOW/IRQ/RESET?) | | **IRQ** (out, active high, OUT2-gated tri-state) |
| A7 | 30 | control | | **/IOR** |
| A8 | — | **NC on card** | goes nowhere found | NC on card |
| A9 | 6 | address (A0–A2?) | | **A1** |
| A10 | — | **NC on card** | | NC on card |
| A11 | — | **NC on card** | | NC on card |
| A12 | — | **GND** | GND plane | **GND** |
| B1 | — | **GND** | GND plane | **GND** |
| B2 | 16 | data bus | | **D0** |
| B3 | 18 | data bus | | **D2** |
| B4 | 21 | data bus | | **D4** |
| B5 | 23 | data bus | | **D6** |
| B6 | 13 | control | | **/CS** (active low) |
| B7 | 29 | control | | **/IOW** |
| B8 | 36 | control | | **RESET** (active high) |
| B9 | 5 | address (A0–A2?) | | **A0** |
| B10 | 7 | address (A0–A2?) | | **A2** |
| B11 | — | **NC on card** | | NC on card |
| B12 | — | **+5V** | VCC plane | **+5V** |

Power is mirrored: GND at A12/B1, +5V at A1/B12. A card inserted backwards
would short +5V to GND, so the replacement board should be keyed or clearly marked.

**VC2705 pinout so far (40-DIP):**
- GND: 2, 3, 15, 20, 28, 34
- VCC: 4, 8, 9, 10, 11, 12, 14, 40 (many tied pins suggest a gate array
  with unused inputs or config straps)
- To edge (16): 5, 6, 7, 13, 16, 17, 18, 19, 21, 22, 23, 24, 26, 29, 30, 36
- **Not yet traced (10): 1, 25, 27, 31, 32, 33, 35, 37, 38, 39.** These must be
  everything on the modem side (serial to the 8031, modem-control lines,
  clock). That's far too few for a parallel link to the 8031 bus, so the
  VC2705 almost certainly talks to the 8031 **serially**. In other words,
  it's a UART: PC bus on one side, serial to the 8031 on the other.

**Does it match an off-the-shelf pinout?** No. An 8250/16450/16550 has
D0–D7 on pins 1–8, and here pins 2–3 are GND and 4 and 8 are VCC. It's a
Hayes/VLSI gate array with its own pinout that is (presumably) functionally
8250-compatible.

**Analysis of groupings:**
- **Data bus D0–D7 = VC2705 pins 16–19 + 21–24** (8 contiguous pins
  straddling GND pin 20). On the edge they're the interleaved block
  B2, A2, B3, A3, B4, A4, B5, A5. Bit order is unknown; most likely
  16→24 or 24→16 in order.
- **Address A0–A2 = probably pins 5, 6, 7** (B9, A9, B10): a contiguous
  triplet. Order unknown.
- **Control = pins 13, 26, 29, 30, 36** (B6, A6, B7, A7, B8): CS, IOR, IOW,
  IRQ and RESET in some order. A7/B7 → 30/29 is an adjacent pair, so maybe IOR/IOW.
- Card is **+5V only**. A8, A10, A11, B11 aren't used by this card. They
  probably carry something on the Compaq side (±12V? other IRQ? speaker?)
  that this modem ignores.

**Why exact bit order matters:** On the replacement board, the PC's D0 has to
go to the 16C550's D0, and so on. The good news is that the 16C550 has both
polarities of chip select (CS0, CS1, /CS2) and read/write strobes
(DISTR//DISTR, DOSTR//DOSTR), so we only need each control pin's *identity*.
Polarity can be handled by choosing which pin to wire.

**Planned identification method (no Compaq disassembly):** Power the card on
the bench (+5V on A1/B12, GND on A12/B1) and drive the edge from a 5V Arduino
(Uno/Nano/Mega). Put 1k series resistors on the control lines in case we
accidentally drive the IRQ output.
1. Brute-force control roles (5 pins → CS/IOR/IOW/RESET/IRQ = 120 permutations)
   by writing and reading back register patterns (LCR and scratch are fully
   read/write).
2. Use known reset values to recover bit/address order: IIR = 0x01,
   LSR = 0x60, IER writable bits 0–3 only, MCR writable bits 0–4 only, and
   MCR loopback mapping DTR/RTS/OUT1/OUT2 → MSR bits 5/4/6/7.
3. Final confirmation: the 8031 firmware runs on the card, so send "AT\r"
   and expect "OK". This only works if the data-bit order is correct.

**Crystal (2026-12-11):** One crystal on the card, marked **"14745.6 TEW 7A"**
= **14.7456 MHz** (TEW = maker, 7A = date/lot code).
- 14.7456 MHz = exactly **8 × 1.8432 MHz**, the standard PC UART clock.
  This strongly supports the theory that the VC2705 is an 8250-compatible UART.
  (Divide by 8 inside the VC2705 → 1.8432 MHz → the PC's standard divisors
  give the right baud rates.)
- It's also a classic 8051 crystal: with timer 1 in mode 2, it gives exact
  standard baud rates (2400, 9600, etc.). It likely clocks the 8031 *and*
  feeds the VC2705, either directly or from the 8031's XTAL2.
- To check: probe the crystal leads to 8031 pins 18/19 (XTAL) and to the 10
  untraced VC2705 pins.

**Bench-test protection plan (2026-12-11):**
- The Arduino's internal pull-ups are NOT a replacement for series resistors.
  They limit nothing when the pin is an OUTPUT.
- Only the pins the VC2705 could drive need series resistors: **8 data + 5
  control = 13**. The 3 address pins (5, 6, 7) are chip inputs and can be
  driven directly.
- Any value from **220 Ω to 2.2 kΩ** is fine (common starter-kit values like
  220/330/470/1k all work). Avoid ≥4.7k in case the VC2705 has TTL-style inputs.
- Fallback with no resistors: drive "open-drain style" (1 = INPUT_PULLUP,
  0 = OUTPUT LOW), and first find the IRQ output passively (with INPUT_PULLUP
  on all control pins, a pin that reads LOW is being driven by the chip).
  Lower risk, but not zero.

### Bench-test wiring: Arduino Mega → VC2705 (fly leads on IC legs)

The card is OUT of the Compaq. Leads clip directly onto VC2705 legs, not the
card edge. "R" = series resistor (220 Ω–2.2 kΩ) between the lead and the Mega.

| VC2705 pin | Edge contact | Group | Series R? | Mega pin |
|---|---|---|---|---|
| 5  | B9  | address | no  | 40 |
| 6  | A9  | address | no  | 41 |
| 7  | B10 | address | no  | 42 |
| 13 | B6  | control | **R** | 30 |
| 16 | B2  | data    | **R** | 22 |
| 17 | A2  | data    | **R** | 23 |
| 18 | B3  | data    | **R** | 24 |
| 19 | A3  | data    | **R** | 25 |
| 20 | —   | **GND** | no  | GND |
| 21 | B4  | data    | **R** | 26 |
| 22 | A4  | data    | **R** | 27 |
| 23 | B5  | data    | **R** | 28 |
| 24 | A5  | data    | **R** | 29 |
| 26 | A6  | control | **R** | 31 |
| 29 | B7  | control | **R** | 32 |
| 30 | A7  | control | **R** | 33 |
| 36 | B8  | control | **R** | 34 |
| 40 | —   | **+5V** | no  | 5V |

- Data on Mega 22–29 (all of PORTA), control on 30–34, address on 40–42.
  Mega pins 0/1 (USB serial) and 13 (LED) are left free.
- Power: Mega 5V → VC2705 pin 40, Mega GND → VC2705 pin 20. A second GND
  lead (e.g. 8031 pin 20) is a good idea. Estimated card draw is roughly
  150–300 mA (the NMOS 8031 is the main load), which is OK from USB. If the
  Mega browns out or resets, use a bench 5V supply instead and keep the
  grounds common.
- Attach the clips with everything unpowered. Pins 16–19 and 21–24 sit
  beside GND pin 20, so check that no clip bridges two legs.

- Update 2026-12-11: the user found enough resistors for **all** signal leads.
  Address leads with resistors are fine too.

### Bench-test sketch: `bench/vc2705_probe/vc2705_probe.ino`

Arduino Mega, serial monitor at 115200. Type `g` to run everything:
1. `p` passive scan: which pins the card drives on its own
2. `b` brute force: 120 role orders × CS polarity × RESET polarity. A
   combination passes if registers can be written and read back. Hits where
   the RESET pin really clears LCR are preferred.
3. `m` map: find LCR via the DLAB effect, then IER/RBR, MCR, IIR and LSR from
   known reset values and writable-bit masks. That gives the address-pin
   order. Data-bit order comes from those masks plus MCR loopback
   (DTR→DSR, RTS→CTS, OUT1→RI, OUT2→DCD).
4. `q` IRQ test: is the pin active-high, and is it gated by OUT2?
5. `a` AT test: sends `AT<CR>` at 2400/1200/300/9600 and looks for `OK`
6. `r` results block to paste back. `t` is a terminal passthrough (`~` exits).

Compiled OK against the Arduino AVR core (atmega2560): ~17 KB flash, ~1.2 KB RAM.

**Design note: the baud rate between the 16C550 and the ESP.** On the
replacement board, the DOS/ELKS software sets the UART's baud divisor, so the
serial line to the ESP runs at whatever rate the software chose. The ESP
needs either autobaud or a fixed rate that we document and configure. The
original card avoids this because the VC2705 is custom. Decide later.

Cheap extra checks before that:
- Is there a **crystal** near the VC2705? What frequency? 1.8432 MHz is the
  classic UART clock.
- Trace VC2705 pins 1, 25, 27, 31, 32, 33, 35, 37, 38, 39 to the 8031
  (pin 10 = RXD, 11 = TXD, 12/13 = INT0/INT1, 1–8 = P1.x, 18/19 = XTAL).

## Log

- **2026-11-15**: Project started. Worked out the RE strategy: mostly hardware
  RE, little to no software RE. Have an original modem card to trace on the
  bench. Next: chip list, then edge-pin trace.
- **2026-11-15**: Chip list recorded. It's a Hayes design (8031 + 87C64 +
  Hayes custom chips + Sierra modem chip). Leading hypothesis: bus interface
  through the VC2705 40-pin ASIC. Next: edge-pin trace, starting with power
  and then the VC2705.
- **2026-11-15**: Card IDs recorded: Compaq Model 2661, Hayes Model 320C2,
  FCC ID CNT9D92661. Sierra chip is SC11001CN. User is tracing edge contacts now.
- **2026-11-15**: First-pass edge trace: 20 contacts go to the VC2705, 4 go to
  no chip. **Bus interface confirmed** (the VC2705 acts as the UART). Next:
  map each edge contact to a VC2705 pin number, find the grounds, and identify
  the 4 non-chip contacts.
- **2026-11-15**: Correction: top layer = GND, bottom layer = +5V. 4 of the
  20 "VC2705" contacts are power (1 GND + 1 VCC per side). That leaves exactly
  **16 signal contacts**, matching a minimal 8250 bus.
- **2026-11-15**: Full edge trace recorded (see table). Power: GND A12/B1,
  +5V A1/B12. 4 contacts unused (A8, A10, A11, B11). VC2705 is not an
  off-the-shelf pinout. Likely data = pins 16–19/21–24, address = 5–7,
  control = 13/26/29/30/36. Only 10 VC2705 pins remain for the modem side,
  so it talks to the 8031 serially and is effectively a UART. Next: check for
  a crystal, optionally trace the remaining 10 pins, then run an Arduino
  bench test to identify the control lines and bit order.
- **2026-12-11**: Crystal is 14.7456 MHz (= 8 × 1.8432 MHz UART clock).
  Further support for the UART theory. Decided bench-test protection: 13
  series resistors, 220 Ω–2.2 kΩ, on the data and control pins. Internal
  pull-ups are only a fallback. Open item: baud matching between the 16C550
  and the ESP on the new board.
- **2026-12-11**: User has an Arduino Mega and will clip fly leads onto VC2705
  legs. Wiring table recorded (data → Mega 22–29, control → 30–34, address →
  40–42, power on VC2705 pins 20/40). Next: bench-test sketch matching this map.
- **2026-12-11**: User has resistors for all leads. Wrote the bench sketch
  `bench/vc2705_probe/vc2705_probe.ino` (compiles). Next: wire up, run `g`,
  paste the output back.
- **2026-12-11**: Flashed vc2705_probe to the Mega (/dev/ttyACM0, avrdude
  `-c wiring`, verified). The sketch boots and prints its menu. No probe
  commands sent yet. Waiting for the user to confirm the wiring.
- **2026-12-11**: **Bench test succeeded (2 identical runs).** Full slot
  pinout decoded (see the "DECODED" section). Data and address are in natural
  order. /CS is active low, RESET active high, IRQ active high and OUT2-gated.
  The VC2705 is 8250-class (no scratch). The modem answered AT→OK at 1200 baud
  (2400 echoed but no OK). Fixed the sketch's IRQ-gating verdict (run 1
  wrongly said "not gated"; the raw readings show it IS gated) and reflashed.
  Next: retest 2400 in the terminal, find out what the Compaq puts on
  A8/A10/A11/B11, then start the replacement-board schematic.
- **2026-12-11**: Sketch update: brute-force candidates are now tried in
  order if mapping fails (one run picked a false positive with RESET/IRQ
  swapped and a floating RESET). Added the `k` command to load the verified
  roles. Terminal: ATI0 → "139", AT&V → ERROR. The modem is probably a
  1200 bps Hayes-class design.
- **2026-12-11**: ATI1–7: I1 000, I2 OK, I3 04-00001-13, I4 000, I5–7 bare OK.
- **2026-12-11**: Started the replacement-board design. Strategy: breadboard
  the circuit and test it with the Mega as the "PC", order a small edge-adapter
  PCB in parallel, then do the final card. Schematic v0 block plan written.
  Need physical measurements of the original card.
- **2026-12-11**: The user has a 3018 CNC. Plan: mill the edge adapter
  in-house (preferred method: two 0.8 mm single-sided boards laminated back
  to back, ribbon soldered directly). The final card still goes to a fab.
- **2026-12-11**: Decided to have a fab make the edge adapter too. Plan to
  capture the card outline with a 600 DPI flatbed scan (the user's Canon
  TS7700 is reachable from the workstation) plus caliper checks.
- **2026-12-11**: Scanned the card (solder side) at 600 DPI on the Canon
  TS7700 from the workstation. Traced the outline: body ≈3.50"×5.625", tab
  32.7 mm, 12 fingers at 0.100" pitch, mounting hole at (82.8, 110.2) mm.
  Files in reference/. To verify: calipers, which finger is position 1, the
  top-left spot. The project folder is not a git repo yet; the user wants
  the scan shared.
- **2026-12-11**: Caliper values from the user: 89.0 × 142.6 mm body, tab
  32.5 wide × 14.5 out, 2.54 mm pitch, only one notch. No phone jack on the
  new design. Added an orientation picture to explain contact 1.
- **2026-12-11**: User confirmed position 1: front→+5V, back→GND (as
  expected). Position 12 should be front→GND (pin 20), back→+5V (pin 40).
  **Edge adapter rev A drawn** in `hardware/edge-adapter/`. It's generated
  by `gen_adapter.py` (KiCad 9 pcbnew API). DRC: 0 violations, 0 unconnected
  (one custom rule lets the fingers touch the edge). Gerbers + drill zipped.
  J2 2×12 IDC: pin 2n−1 = An, pin 2n = Bn. Body 118×25 mm, reaching the
  original mounting hole (NPTH 3.5). Before ordering: measure the board
  thickness (assumed 1.6 mm).
- **2026-12-11**: **Decision: skip ordering the standalone adapter and design
  the full replacement card.** Keep the 2×12 header on it as a test point /
  breakout (all 24 contacts, same J2 mapping: pin 2n−1 = An, 2n = Bn). The
  adapter design stays in hardware/edge-adapter/ as a reference and fallback.
- **2026-12-11**: Full-card architecture v1: XIAO ESP32-C6, all-DIP
  hand-solder design (16C550 + osc + 74HCT125 IRQ gate + 74HCT245 3.3→5V +
  74HC4050 5→3.3V + Schottky into the XIAO's 5V), internal antenna/USB, 2×12
  breakout kept. Waiting on the user's OK + measurements before the schematic.
- **2026-12-11**: User asked to cut the part count and proposed the Shrike-Lite
  (SLG47910 FPGA). Analysis: 14 FPGA header pins = exactly the bus
  (D0–7, A0–2, /CS, /IOR, /IOW). RESET/IRQ go to the RP2040. Level shifters
  are still needed (2× LVC245 + LVC1G125). Options A (Shrike-Lite + XIAO),
  B (Shrike-fi = ESP32-S3 + FPGA), C (RP2040 PIO). Waiting for the user's pick.
- **2026-12-11**: **Decision: Option B, the Shrike-fi** (ESP32-S3 + SLG47910
  ForgeFPGA). The user is ordering one from store.vicharak.in. It replaces
  the XIAO and the RP2040. Card parts: Shrike-fi + 2× 74LVC245 + 74LVC1G125 +
  Schottky + decoupling + 2×12 breakout. FPGA = bus + 8250/16550 register
  emulation (14 pins). ESP32-S3 = RESET in, IRQ out, AT/SLIP firmware, FPGA
  config. While it ships: Shrike-fi pinout and dimensions, gateware with a
  simulation testbench, card measurements.

- **2026-12-11**: Shrike-fi docs read. Sources: the Vicharak pinout SVG, the
  designator PDF, and the v1_r0.3 schematic PDF at
  github.com/vicharak-in/shrike/tree/main/hardware/shrike-fi/kicad/v1_r0.3.
  The schematic is image-only, so I rendered it and read it by eye.
  - Two 1×19 headers at 2.54 mm (PZ254-1-19-Z-8.5). Row spacing isn't
    published; it needs calipers.
  - Left header J5: 1 5V, 2 3V3, 3 GND, 4–11 ESP IO0–7, 12 ESP IO14, 13 GND,
    14 F_IO17, 15 F_IO18, 16 F_IO0, 17 F_IO1, 18 F_IO7, 19 GND.
  - Right header J4: 1 5V, 2 3V3, 3 GND, 4–7 ESP IO48/47/46/45,
    8–12 IO38/37/36/35/34, 13 IO33, 14 IO29, 15 IO18, 16 IO17, 17 IO16,
    18 IO15, 19 GND.
  - FPGA I/O reach the main headers on only **5 pins** (F_IO0/1/7/17/18). The
    other 8 bus pins have to come from the 2×6 PMOD J6 (F_IO8–15), which ships
    unpopulated (DNP). F_IO16 is the LED through 1k. F_IO2 is the 50 MHz
    oscillator input. F_IO3–6 are the config SPI to ESP IO10–13, reusable
    afterwards as the FPGA↔ESP link. ESP IO8/IO9 drive FPGA PWR/EN.
  - So the 14 bus signals use the 5 header pins + 8 PMOD pins + 1 more. That
    is tight, and the last one would have to be the LED pin.
  - Power: a TPS2113A mux feeds an AP2112K-3.3 LDO (600 mA) and an SL6206
    1.1 V core LDO. There's a CH9102X USB-UART on one USB-C and native USB on
    the other. Vicharak still warns not to power it from USB and the 5V pin at
    the same time.
  - Offloading bus pins to the ESP32: no. The ESP32 can't answer an /IOR read
    in the ~100–200 ns an 8250 has. Only the slow signals (RESET, IRQ) belong
    on the ESP32, which is already the plan.
- **2026-12-11**: User: the Shrike-fi is **$40 shipped**. They asked for
  cheaper options. **They have not ordered it yet**, and the schematic is on
  hold until they pick. Options I gave them:
  1. **Raspberry Pi Pico W / Pico 2 W** (about $6–7 list). PIO does the bus,
     the same approach as PicoGUS and PicoMEM, which run on real ISA. The
     on-board CYW43439 gives WiFi. One module replaces both the FPGA and the
     ESP32. Pins needed: D0–7, A0–2, /CS, /IOR, /IOW, RESET, IRQ, IRQ_OE =
     17 of 26 GPIO. Still keep 2× LVC245 + LVC125 for the 5V bus and Ioff.
     Downside: no Zimodem; the AT/SLIP firmware is written on lwIP.
  2. **Shrike-Lite + XIAO ESP32-C6, both already owned** ($0 extra). This is
     option A. It has two modules, and the RP2040 PIO could do the bus
     without needing the FPGA.
  3. Discrete 16C550 + XIAO C6 (the v1 design). It has the most parts.
- **2026-12-11**: **Decision: Raspberry Pi Pico 2 W** (user ordering). It
  replaces the Shrike-fi, which would have cost $40 shipped. The PIO does the
  bus, the CYW43439 does WiFi, and the "gateware" becomes PIO programs + C.
  The 2 W was chosen over the W for 520 KB RAM (lwIP + buffers), faster
  M33 cores, and 12 PIO state machines.
- **2026-12-11**: The user has 74LS245 DIPs. They have no 74x125. Other parts
  on hand: LS 00/02/04/08/32/47/86/90/138/245 and HC
  00/02/04/08/14/32/128/164/165/595. **Buffers are 3× 74LS245 at 5V.** U3 is a
  245 used as a 1-bit tri-state IRQ gate. None of the other parts on hand
  has a tri-state output except the HC595, and that needs a serial interface.
  LS245 high outputs reach ~3.4V+, so **this board requires the Pico 2 W
  (RP2350 GPIO are 5V tolerant while powered); an RP2040 Pico W must not be
  fitted.**
- **2026-12-11**: **Schematic rev A drawn**: `hardware/modem-card/`. It is
  generated by `gen_schematic.py` and checked by `verify_schematic.py`
  (kicad-cli netlist vs expected: 164 pins / 51 nets OK, ERC 8 warnings, all
  of them unused 245 inputs tied to GND). Key choices:
  - U1 (data) /OE = buffered /CS in hardware, so a crashed firmware can't jam
    the Compaq bus. DIR comes from Pico GP15, with R1 4.7k pull-up to 3V3
    (default bus→Pico).
  - U2 = always-on inputs (SA0–2, /CS, /IOR, /IOW, RESET).
  - U3 = IRQ: A0 = IRQ_LVL (GP16), /OE = IRQ_OE_n (GP17), R2 4.7k pull-up
    (off by default).
  - Pico pins: GP0–7 = D0–7, GP8–10 = SA0–2, GP11 = /CS, GP12 = /IOR,
    GP13 = /IOW, GP14 = RESET. GP0–10 are contiguous so PIO can capture data +
    address in one `in`.
  - Power: slot +5V → 1N5817 → VSYS. Pico 3V3 feeds only the pull-ups and J3.
    The 4.7k pull-ups are ≤4.7k on purpose, to override the RP2350 E9
    pull-down latch erratum.
  - J2 = 2×12 breakout. J3 = spare GPIO 18–22/26–28 + UART1 (GP20/21). SW1 =
    RUN reset. H1 = M3 hole at the original position.
  - Pico AGND is left NC (ADC unused). The KiCad Pico symbol marks GND and
    AGND both as power_out, which ERC flags if they're joined.
  - Card-edge footprint created: compaq_modem.pretty, pads A1..B12, origin =
    finger 1, edge at y = +3.5.
- **2026-12-11**: Q&A:
  - The Pico 2 W has **no reset button**, only BOOTSEL, so SW1 (RUN) stays.
    It matters on this card because the slot powers the Pico, so unplugging
    USB doesn't reset it. Flash mode: hold BOOTSEL, tap SW1.
  - "245N" = plastic DIP package (e.g. SN74LS245N). Same part.
- **2026-12-11**: **Firmware v0.1.0 written** in `firmware/` (Pico SDK 2.2.0
  from `~/.pico-sdk`, board pico2_w). It builds cleanly (UF2 ~687 KB).
  - **Reads are served by PIO + DMA, with no CPU in the path.**
    1. bus_read builds the address (regtab >> 3) << 3 | SA.
    2. DMA A writes that into DMA B's read-address trigger.
    3. B copies the byte into the TX FIFO and re-arms A.
    4. PIO drives D0–7 and sets DATA_DIR low.
    The data is valid ~170 ns after /IOR falls.
  - bus_rdmon tells core 1 which register was read, for the side effects.
  - bus_write samples while /IOW is low and pushes the last sample at the
    rising edge, with /CS in bit 11 so other cards' writes can be filtered.
  - Core 1 runs the UART model from RAM only. tools/check_ram_only.py follows
    every branch from core1_main in the ELF; result OK. This keeps the bus
    alive during AT&W flash erases.
  - Modem: AT set + ATI0–7 copied from the original card (ATI8 = version,
    ATI9 = bus stats incl. a "late" counter), ATDT host:port, phonebook, +++
    with guard time, telnet IAC handling, &C/&D, DCD/DTR, and the PC bus
    RESET reloads the profile. WiFi via AT+SSID/AT+PASS/AT+WIFI. Settings go
    in the last flash sector with a CRC. USB serial = a second terminal on the
    same modem (WiFi setup before installing). Debug log on UART1 (GP20/21).
  - Defaults: 16550A model (AT+UART=8250 for exact original behavior), pacing
    at the PC's baud on, &C0 (DCD on, like the original idle MSR), &D2.
  - Tests:
    - test/: 101 host checks (UART model checked against the bench
      measurements: IIR 01, LSR 60, writable masks 00/1F/3F/0F/00, reg 7 =
      FF, OUT2 gating, loopback map; plus AT interpreter, escape, telnet,
      DTR, remote close).
    - tools/pio_sim.py runs the assembled PIO on a cycle-level model with
      LS245 delays: OK, 303 ns read margin at a 500 ns /IOR, works down to
      ~200 ns.
  - Known difference: MSR idle reads 0xB0 (no RI), not the original's 0xF0.
  - **Bench test plan before the PCB**: the Arduino Mega sketch drives the
    Pico directly through 1k resistors. Mega 22–29 → GP0–7, 40–42 → GP8–10,
    30 → GP11 (/CS), 33 → GP12 (/IOR), 32 → GP13 (/IOW), 34 → GP14 (RESET),
    31 ← GP16 (IRQ). Power the Pico first. Run k, m, q, a, t.
  - Not done: SLIP/PPP gateway for ELKS ktcp, incoming calls, and a timing
    check on the real machine (ATI9 "late" should stay 0).
- **2026-12-11**: **SLIP gateway written (firmware v0.2.0).** Dial mode was not
  changed (user: "don't do dial mode just yet").
  - **ELKS facts it relies on** (read from ghaerr/elks master source, not
    tested):
    - ktcp defaults to gateway 10.0.2.2 and netmask 255.255.255.0. With no
      LOCALIP it uses DHCP (DISCOVER→OFFER→REQUEST→ACK; it uses the mask and
      router options and ignores DNS and lease).
    - The SLIP MTU is 1024, so the advertised MSS is 984. Frames have END
      before and after.
    - CSLIP is compiled out (`CSLIP 0`).
    - ktcp sets CLOCAL and ignores DCD/DTR/RTS. It can't send a dial string.
    - `net start slip [baud] [dev]`; defaults in net.cfg are ttyS0 at 38400.
    - The resolver uses **TCP** to 208.67.222.222 unless DNSIP is set.
  - **Design**:
    - The SLIP side copies QEMU user networking: gateway 10.0.2.2 (answers
      ping), DNS forwarder 10.0.2.3, and DHCP hands out 10.0.2.15.
    - nat.c is portable: NAPT for TCP/UDP/ping with ports 0x8000–0xBFFF.
      lwIP keeps 0xC000+, and the Pico's own DNS lookups were switched off
      random ports.
    - Checksums use RFC 1624 incremental updates, so line damage stays
      detectable.
    - MSS clamped to 984, 64 entries with LRU replacement.
    - AT+FWD forwards up to 4 inbound ports to ELKS.
    - gateway.c: an lwIP IP4 input hook takes the replies; outgoing packets
      go through netif->output (etharp). 8-packet queue toward ELKS.
    - Commands: AT+SLIP starts it now; AT+SLIP=1 (with &W) starts it at
      power-on, PC reset and ATZ. Leave with +++ (guard time) or "+++" on
      USB. ATO resumes, ATH stops. DTR is ignored in SLIP mode.
    - The USB port becomes a status console in SLIP mode (Enter = stats).
  - **Checks**:
    - Host tests: 196 checks pass (uart8250 50, modem 81, nat 65). The NAT
      tests verify every rewritten packet with an independent checksum
      calculation.
    - The firmware builds clean.
    - The disassembly shows ip4_input calling gw_ip4_input_hook.
    - Core 1 is still RAM-only; PIO sim OK; bss 90 KB.
  - Least certain: whether ktcp's DHCP works over SLIP (chaddr unknown, our
    server ignores it). The fallback is LOCALIP=10.0.2.15 in /bootopts.
  - Not done: ICMP error translation (traceroute), CSLIP, and incoming calls
    in dial mode.
- **2026-12-11**: **Card PCB outline: cut to 99.5 × 99.5 mm** (user: fab price jumps above
  100 × 100).
  - The finger tab is unchanged. The body is cut to 99.5 mm wide (from the left edge) and
    its top edge moved down 4.0 mm, so the tab is included in the 99.5 mm height.
  - The notch and the original mounting hole (x = 110 mm) fall outside the cut. H1 was
    removed from the schematic and the board, so **the card is held only by the slot**.
  - The user hand-placed the parts packed into the finger corner, saved in KiCad. A backup
    is at build/compaq_p3_modem_card.user_layout_backup.kicad_pcb.
  - pcb_outline.py redraws the outline and the antenna keep-outs from U4's real position.
  - Other changes:
    - Board: 1.6 mm thick.
    - SW1 became J4, a 1×2 RUN header (jumper it to reset).
    - Ceramic caps now use a 2.5 mm lead pitch.
    - The user confirmed: H1's pad beeped to GND, the "dark spot" is a solder artifact, no
      height limits, all parts THT at 2.54 mm, and whether the Pico is socketed is decided
      later (the THT footprint works either way).
  - Schematic: 164 pins OK. DRC with schematic parity: clean apart from one silkscreen
    overlap.
  - Autorouting with the downloaded Freerouting jar was blocked by the permission
    classifier. Plan: an in-house maze router.
- **2026-12-11**: The user redid the layout with the **Pico antenna at the right edge, the edge
  nearest the outside of the case**. Antenna tip at x = 96.9 mm on the 99.5 mm board.
  - snap_grid.py put every part except J1 on the 0.635 mm routing grid (moves ≤ 0.32 mm).
  - C5 moved one more step left to clear J2.
  - pcb_outline.py restored the antenna keep-outs.
  - DRC + schematic parity: clean (only the U4 "differs from library" warning).
  - Backup of the user's layout as saved: build/compaq_p3_modem_card.user_layout2_backup.kicad_pcb
- **2026-12-11**: **Four M2 mounting holes** (user: the card is smaller than the OEM one, so it'll
  sit in 3D-printed brackets).
  - H1–H4 are MountingHole_2.2mm_M2_Pad (plated, tied to GND), 3.5 mm in from each corner of the
    body. They're in the schematic (excluded from the BOM). pcb_outline.py places them, and
    snap_grid.py leaves them alone.
  - The URL text on the front silkscreen moved 4.5 mm right to clear H1.
- **2026-12-11**: **Back-side silkscreen art** from the user's `hardware/silkscreen-art.svg`
  ("COMPAQ PORTABLE III MODEM" in Retronoid over "RELOADED" in Xcelsion Chrome Italic).
  - `hardware/silk_art.py` turns the SVG's text into outlines with Inkscape (both fonts must be
    installed), flattens the curves, mirrors the result so it reads right from the back, and
    places filled polygons on B.Silkscreen in a group called "back-art". Re-running replaces it.
  - Placed at 1.6× (63.3 × 9.1 mm), centred at card (61.4, 73.3): the empty strip between the
    resistors/diode and J2. At 1.0× about 23% of the art is thinner than a typical 0.15 mm
    minimum silkscreen line; at 1.6× it's about 10% (mostly RELOADED's chrome stripes, which may
    print slightly broken).
- **2026-12-11**: **Repo set up**: github.com/sammothxc/cp3-modem-reloaded (MIT).
  - Layout: `firmware/`, `hardware/` (was hardware/modem-card), `docs/` (these notes, the scan
    and outline, the Mega probe sketch). The edge-adapter idea was dropped.
  - The raw bench logs were dropped (user: good docs are enough). Their results are in the
    **Reference values** table near the top, so others can compare their own card.
  - First commit c779e59 pushed.
- **2026-12-11**: The user moved some parts again (U3 now left of U1, C1–C3 under the 245s,
  R1/R2/D1 in a row). snap_grid.py re-snapped them; pcb_outline.py restored the holes and
  keep-outs. DRC + parity clean before routing. Pre-routing backup:
  hardware/build/pre_route_backup.kicad_pcb.
- **2026-12-11**: **Logo moved to the top silkscreen** (user had cleared a spot on top for it,
  between R1/R2/D1 and J2). silk_art.py now defaults to the front, unmirrored, 1.6×, centred at
  card (61.4, 73.3); `--side back` still works. DRC + parity clean, 117 unrouted connections.
  - Then scaled up to **1.75× (69.2 × 9.9 mm), centred at card (63.6, 73.3)**: the widest that
    fits between D1 and the right edge with about 1 mm to spare on each side.
  - The user then moved R1/R2/D1 2.7 mm left (re-snapped to the grid), and the logo grew to
    **1.82× (72.0 × 10.3 mm), centred at card (62.41, 73.3)**. About 8% of it is thinner than
    0.15 mm (the chrome stripes in RELOADED).
- **2026-12-11**: **Routing: the user will run Freerouting from KiCad.** My own maze router
  reached 46–49 of 51 nets per pass but didn't converge without rip-up-and-reroute (deleted). After Freerouting, I add the GND pours + stitching vias, run DRC,
  and export Gerbers.
- **2026-12-11**: **Freerouting couldn't reach the fingers.** The "Finger tab: no pour" rule area
  (meant only to keep the GND pour off the tab) is exported by KiCad's Specctra DSN writer as a
  full keep-out on both layers, so all 24 J1 fingers were walled off. Fix: no rule area on the
  tab. gen_pcb.py no longer makes it, pcb_outline.py deletes it, and the GND pours will be drawn
  to leave out the tab. (The antenna areas export correctly: a keep-out and a via keep-out.)
- **2026-12-11**: **Board routed** (Freerouting, run by the user in KiCad).
  - 448 track segments (320 at 0.3 mm signal, 128 at 0.6 mm power), 30 vias, 0 unconnected.
  - One clearance nick: a /PD7 bend on B.Cu came 0.2479 mm from U4 pin 8's chamfered GND pad
    (rule 0.25). That bend was moved 0.05 mm.
  - finish_pcb.py: GND pours on both layers over the card body (not the finger tab), 41
    stitching vias on a 7.62 mm lattice (kept off the silkscreen).
  - Two "starved thermal" errors (J2 pin 23, U4 pin 28 on the back pour: only 1 of 4 spokes).
    Both pads also connect fully on the front pour, so a DRC rule now accepts 1 spoke on
    through-hole GND pads. KiCad needs `(constraint min_resolved_spokes 1)`; the `(min 1)`
    form made it silently ignore the whole .kicad_dru (the finger edge-clearance errors came
    back).
  - **DRC + schematic parity: clean**, apart from the U4 "differs from library" warning.
  - Fab output: hardware/build/fab/ and build/cp3-modem-reloaded-revA-gerbers.zip. Outline
    99.5 × 99.5 mm. PTH drills: 0.35 mm ×71 (vias), 0.8 ×74, 1.0 ×76, 1.1 ×2 (D1), 2.2 ×4 (M2).
    No NPTH.
  - 1:1 print check sheet: hardware/build/print_1to1_top.pdf, outlines only to save ink (board
    edge, F.Fab part outlines, pad outlines and holes). Page set to US Letter (the A4 sheet got
    shrunk by "fit to page").
    `kicad-cli pcb export pdf --layers Edge.Cuts,F.Fab --sketch-pads-on-fab-layers --drill-shape-opt 2 --mode-single --black-and-white`
  - **The user's printer prints slightly under 1:1.** Check the print against known distances: M2
    hole centres 92.5 mm across and 78.0 mm down, finger A1→A12 centres 27.94 mm. Then print at
    100 × true ÷ measured %.
  - Backups: build/freerouted_backup.kicad_pcb (straight from Freerouting).
- **2026-12-11**: Silkscreen "v1" → **"Rev A, 12-11-2026"**, to match the schematic and docs (lettered
  revisions for boards, version numbers for firmware). DRC + parity still clean. Fab zip regenerated:
  hardware/build/cp3-modem-reloaded-revA-gerbers.zip (outline 99.50 × 99.50 mm). **Sent to the fab.**
- **2026-12-11**: **Rev A ordered from PCBWay** (in review). 5 pcs, 100 × 100 mm, 2 layers, FR-4 TG150,
  1.6 mm, 1 oz, red mask / white silk, edge connector with 45° bevel, tented vias, paid to remove the
  order number (no "WayWayWay" marker needed). Shipping DHL. Quote before review: $5 boards + $26.55
  shipping (final price after PCBWay's review; the edge connector/bevel may add to it).
- **2026-12-12**: PCBWay engineering question (order W927546AS1M5): the Gerbers have soldermask
  bridges between the edge fingers, which flake off on insertion. **Answer: option B**, a full
  mask opening over the finger area out to the board edge, no bridges, and mask kept on the traces
  above the fingers. Checked: no copper between the fingers (no pour on the tab). Each finger's trace
  jogs ≤ 0.4 mm above the finger top, and BUS_D1 has a via 0.6 mm above it. Exposing those would
  only bare the finger's own net.
  - Rev B: in the J1 footprint, make one mask opening over the whole finger row (to the edge)
    instead of a per-pad opening. Also start the jogs/vias ≥ 1 mm above the finger tops.
