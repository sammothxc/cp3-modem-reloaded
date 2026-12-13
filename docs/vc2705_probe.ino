/*
 * vc2705_probe.ino
 *
 * Bench probe for the Hayes VC2705 host-interface chip on the Compaq Model 2661
 * (Hayes 320C2) internal modem for the Compaq Portable III.
 *
 * Board:   Arduino Mega 2560
 * Serial:  115200 baud. Any line ending works.
 * Wiring:  see docs/ORIGINAL_CARD.md, "Checking your own card". The card is OUT of the Compaq
 *          and powered from the Mega's 5V/GND, with series resistors on every
 *          signal lead.
 *
 * Working theory being tested: the VC2705 is an 8250/16450-compatible UART.
 *   data    = VC2705 pins 16-19, 21-24 (bit order unknown)
 *   address = VC2705 pins 5, 6, 7    (order unknown)
 *   control = VC2705 pins 13, 26, 29, 30, 36 = CS, /IOR, /IOW, RESET, IRQ
 *             (which is which, and the CS/RESET polarity, unknown)
 *
 * Commands (type a letter and press Enter):
 *   g  run everything (p, b, m, q, a, then print results)
 *   p  passive scan: which pins does the card drive on its own?
 *   b  brute-force which control pin is CS / IOR / IOW / RESET / IRQ
 *   m  map register addresses and data-bit order        (needs b or k)
 *   k  use the roles already verified on the bench (skips brute force)
 *   q  IRQ test                                          (needs m)
 *   a  AT test: send "AT", look for "OK"                (needs m)
 *   t  terminal passthrough to the modem; type ~ to exit (needs m)
 *   d  dump all 8 registers                              (needs b)
 *   r  print results summary
 *   s  safe: set every pin to high-impedance input
 *
 * "Pin-space" below means values as seen on the Mega's pins, before we know
 * the real bit/address order. Bit i of a pin-space byte = DATA_PINS[i].
 */

#include <Arduino.h>
#include <string.h>

// ---------------------------------------------------------------------------
// Wiring (must match docs/ORIGINAL_CARD.md)
// ---------------------------------------------------------------------------
const uint8_t DATA_PINS[8] = {22, 23, 24, 25, 26, 27, 28, 29};
const uint8_t DATA_VC[8]   = {16, 17, 18, 19, 21, 22, 23, 24};
const char* const DATA_EDGE[8] = {"B2", "A2", "B3", "A3", "B4", "A4", "B5", "A5"};

const uint8_t ADDR_PINS[3] = {40, 41, 42};
const uint8_t ADDR_VC[3]   = {5, 6, 7};
const char* const ADDR_EDGE[3] = {"B9", "A9", "B10"};

const uint8_t CTRL_PINS[5] = {30, 31, 32, 33, 34};
const uint8_t CTRL_VC[5]   = {13, 26, 29, 30, 36};
const char* const CTRL_EDGE[5] = {"B6", "A6", "B7", "A7", "B8"};

const char* const REG_NAME[8] = {"RBR/THR", "IER", "IIR/FCR", "LCR",
                                 "MCR", "LSR", "MSR", "SCR"};

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------
struct Roles {
  uint8_t cs, ior, iow, rst, irq;  // indexes into CTRL_PINS
  bool csHigh;                     // true = CS is active-high
  bool rstHigh;                    // true = RESET is active-high
};

Roles R;
bool haveRoles = false;

int8_t  regAt[8];   // regAt[pinAddr] = real 8250 register number (-1 = unknown)
uint8_t addrOf[8];  // addrOf[reg]    = pin-space address of that register
uint8_t bitPin[8];  // bitPin[k]      = pin-space data bit carrying real D<k>
uint8_t addrPin[3]; // addrPin[k]     = index into ADDR_PINS carrying real A<k>
bool haveMap = false;

int8_t irqActive = -1;   // -1 unknown, else the IRQ pin's active level
int8_t irqGated  = -1;   // -1 unknown, 0 no, 1 yes (gated by MCR OUT2)
int8_t atBaud    = -1;   // index into AT_DIVS of the rate that got "OK"

const uint16_t AT_DIVS[4]  = {48, 96, 384, 12};
const char* const AT_NAMES[4] = {"2400", "1200", "300", "9600"};

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------
uint8_t popcount8(uint8_t v) { uint8_t n = 0; while (v) { n += v & 1; v >>= 1; } return n; }
int8_t lowestBit(uint8_t v) { for (int8_t i = 0; i < 8; i++) if (v & (1 << i)) return i; return -1; }

void printHex2(uint8_t v) { Serial.print(F("0x")); if (v < 0x10) Serial.print('0'); Serial.print(v, HEX); }
void printBin8(uint8_t v) { for (int8_t i = 7; i >= 0; i--) Serial.print((v >> i) & 1); }

void printCtrl(uint8_t idx) {
  Serial.print(F("VC2705 pin ")); Serial.print(CTRL_VC[idx]);
  Serial.print(F(" / edge "));    Serial.print(CTRL_EDGE[idx]);
  Serial.print(F(" / Mega "));    Serial.print(CTRL_PINS[idx]);
}

void printPinList(uint8_t mask) {
  bool first = true;
  for (uint8_t i = 0; i < 8; i++) if (mask & (1 << i)) {
    if (!first) Serial.print(F(", "));
    Serial.print(F("VC")); Serial.print(DATA_VC[i]);
    first = false;
  }
  if (first) Serial.print(F("(none)"));
}

// ---------------------------------------------------------------------------
// Pin control
// ---------------------------------------------------------------------------
void allSafe() {
  for (uint8_t i = 0; i < 8; i++) pinMode(DATA_PINS[i], INPUT);
  for (uint8_t i = 0; i < 3; i++) pinMode(ADDR_PINS[i], INPUT);
  for (uint8_t i = 0; i < 5; i++) pinMode(CTRL_PINS[i], INPUT);
}

// Set the level first, then switch to output, so there's no glitch.
inline void drive(uint8_t pin, bool level) {
  digitalWrite(pin, level ? HIGH : LOW);
  pinMode(pin, OUTPUT);
}

// Data bus released: inputs with pull-ups, so an undriven bus reads 0xFF.
void releaseData() {
  for (uint8_t i = 0; i < 8; i++) pinMode(DATA_PINS[i], INPUT_PULLUP);
}

void setAddr(uint8_t a) {
  for (uint8_t i = 0; i < 3; i++) drive(ADDR_PINS[i], (a >> i) & 1);
}

void applyIdle(const Roles& r) {
  releaseData();
  pinMode(CTRL_PINS[r.irq], INPUT);          // never drive the suspected IRQ output
  drive(CTRL_PINS[r.ior], HIGH);
  drive(CTRL_PINS[r.iow], HIGH);
  drive(CTRL_PINS[r.cs],  !r.csHigh);
  drive(CTRL_PINS[r.rst], !r.rstHigh);
  setAddr(0);
}

void pulseReset(const Roles& r, unsigned long holdMs, unsigned long settleMs) {
  digitalWrite(CTRL_PINS[r.rst], r.rstHigh ? HIGH : LOW);
  delay(holdMs);
  digitalWrite(CTRL_PINS[r.rst], r.rstHigh ? LOW : HIGH);
  delay(settleMs);
}

void busWrite(const Roles& r, uint8_t a, uint8_t v) {
  setAddr(a);
  for (uint8_t i = 0; i < 8; i++) drive(DATA_PINS[i], (v >> i) & 1);
  digitalWrite(CTRL_PINS[r.cs], r.csHigh ? HIGH : LOW);
  delayMicroseconds(1);
  digitalWrite(CTRL_PINS[r.iow], LOW);
  delayMicroseconds(2);
  digitalWrite(CTRL_PINS[r.iow], HIGH);
  delayMicroseconds(1);
  digitalWrite(CTRL_PINS[r.cs], r.csHigh ? LOW : HIGH);
  releaseData();
}

uint8_t busRead(const Roles& r, uint8_t a) {
  releaseData();
  setAddr(a);
  delayMicroseconds(30);                     // let the pull-ups float the bus to 0xFF
  digitalWrite(CTRL_PINS[r.cs], r.csHigh ? HIGH : LOW);
  delayMicroseconds(1);
  digitalWrite(CTRL_PINS[r.ior], LOW);
  delayMicroseconds(3);
  uint8_t v = 0;
  for (uint8_t i = 0; i < 8; i++) if (digitalRead(DATA_PINS[i])) v |= (1 << i);
  digitalWrite(CTRL_PINS[r.ior], HIGH);
  delayMicroseconds(1);
  digitalWrite(CTRL_PINS[r.cs], r.csHigh ? LOW : HIGH);
  return v;
}

// Real-register access, once the map is known.
uint8_t toPin(uint8_t real) {
  uint8_t p = 0;
  for (uint8_t k = 0; k < 8; k++) if (real & (1 << k)) p |= (1 << bitPin[k]);
  return p;
}
uint8_t toReal(uint8_t pin) {
  uint8_t r = 0;
  for (uint8_t k = 0; k < 8; k++) if (pin & (1 << bitPin[k])) r |= (1 << k);
  return r;
}
void    wrR(uint8_t reg, uint8_t v) { busWrite(R, addrOf[reg], toPin(v)); }
uint8_t rdR(uint8_t reg)            { return toReal(busRead(R, addrOf[reg])); }

// ---------------------------------------------------------------------------
// p: passive scan
// ---------------------------------------------------------------------------
void scanRow(const char* group, uint8_t vc, const char* edge, uint8_t mega) {
  Serial.print(F("  ")); Serial.print(group);
  Serial.print(F("\tVC2705 pin ")); Serial.print(vc);
  Serial.print(F("\tedge ")); Serial.print(edge);
  Serial.print(F("\tMega ")); Serial.print(mega);
  Serial.print(F("\t-> ")); Serial.println(digitalRead(mega));
}

void passiveScan() {
  Serial.println(F("\n=== Passive scan (all signal pins INPUT_PULLUP) ==="));
  Serial.println(F("A pin reading 0 is being actively driven LOW by the card."));
  for (uint8_t i = 0; i < 8; i++) pinMode(DATA_PINS[i], INPUT_PULLUP);
  for (uint8_t i = 0; i < 3; i++) pinMode(ADDR_PINS[i], INPUT_PULLUP);
  for (uint8_t i = 0; i < 5; i++) pinMode(CTRL_PINS[i], INPUT_PULLUP);
  delay(20);
  for (uint8_t i = 0; i < 5; i++) scanRow("control", CTRL_VC[i], CTRL_EDGE[i], CTRL_PINS[i]);
  for (uint8_t i = 0; i < 3; i++) scanRow("address", ADDR_VC[i], ADDR_EDGE[i], ADDR_PINS[i]);
  for (uint8_t i = 0; i < 8; i++) scanRow("data   ", DATA_VC[i], DATA_EDGE[i], DATA_PINS[i]);
  allSafe();
}

// ---------------------------------------------------------------------------
// b: brute-force control roles
// ---------------------------------------------------------------------------
const uint8_t PATS[] = {0x55, 0xAA, 0x3C, 0xC3, 0x00};   // always ends on 0x00

bool fullRW(const Roles& r, uint8_t a) {
  bool ok = true;
  for (uint8_t i = 0; i < sizeof(PATS); i++) {
    busWrite(r, a, PATS[i]);
    if (busRead(r, a) != PATS[i]) ok = false;   // keep going so we end on 0x00
  }
  return ok;
}

uint8_t rwSet(const Roles& r) {
  uint8_t m = 0;
  for (uint8_t a = 0; a < 8; a++) if (fullRW(r, a)) m |= (1 << a);
  return m;
}

// LCR resets to 0x00 on a master reset. Scratch does not.
bool resetWorks(const Roles& r, uint8_t rw) {
  for (uint8_t a = 0; a < 8; a++) if (rw & (1 << a)) busWrite(r, a, 0x5A);
  pulseReset(r, 5, 5);
  bool any = false;
  for (uint8_t a = 0; a < 8; a++) if (rw & (1 << a)) if (busRead(r, a) == 0x00) any = true;
  for (uint8_t a = 0; a < 8; a++) if (rw & (1 << a)) busWrite(r, a, 0x00);
  return any;
}

struct Hit { Roles r; uint8_t rw; bool rstOk; };
const uint8_t MAX_HITS = 24;
Hit hits[MAX_HITS];
uint8_t nHits = 0;

void printHitShort(const Hit& h) {
  Serial.print(F("  CS=VC"));  Serial.print(CTRL_VC[h.r.cs]);  Serial.print(h.r.csHigh ? F("(H)") : F("(L)"));
  Serial.print(F(" IOR=VC"));  Serial.print(CTRL_VC[h.r.ior]);
  Serial.print(F(" IOW=VC"));  Serial.print(CTRL_VC[h.r.iow]);
  Serial.print(F(" RST=VC"));  Serial.print(CTRL_VC[h.r.rst]); Serial.print(h.r.rstHigh ? F("(H)") : F("(L)"));
  Serial.print(F(" IRQ=VC"));  Serial.print(CTRL_VC[h.r.irq]);
  Serial.print(F("  R/W addrs=")); printBin8(h.rw);
  Serial.print(F("  reset works: ")); Serial.println(h.rstOk ? F("yes") : F("no"));
}

void printRoles(const Roles& r) {
  Serial.print(F("  CS    (active ")); Serial.print(r.csHigh ? F("HIGH") : F("LOW "));
  Serial.print(F(") : ")); printCtrl(r.cs); Serial.println();
  Serial.print(F("  /IOR  (active LOW ) : ")); printCtrl(r.ior); Serial.println();
  Serial.print(F("  /IOW  (active LOW ) : ")); printCtrl(r.iow); Serial.println();
  Serial.print(F("  RESET (active ")); Serial.print(r.rstHigh ? F("HIGH") : F("LOW "));
  Serial.print(F(") : ")); printCtrl(r.rst); Serial.println();
  Serial.print(F("  IRQ   (output)      : ")); printCtrl(r.irq); Serial.println();
}

void bruteForce() {
  Serial.println(F("\n=== Brute force: 120 role orders x 2 CS polarities x 2 RESET polarities ==="));
  nHits = 0;
  haveRoles = false;
  haveMap = false;
  uint16_t tried = 0;
  for (uint8_t irq = 0; irq < 5; irq++)
  for (uint8_t cs = 0; cs < 5; cs++) {
    if (cs == irq) continue;
    for (uint8_t ior = 0; ior < 5; ior++) {
      if (ior == irq || ior == cs) continue;
      for (uint8_t iow = 0; iow < 5; iow++) {
        if (iow == irq || iow == cs || iow == ior) continue;
        uint8_t rst = 10 - irq - cs - ior - iow;   // the one left over
        for (uint8_t pol = 0; pol < 4; pol++) {
          Roles r;
          r.cs = cs; r.ior = ior; r.iow = iow; r.rst = rst; r.irq = irq;
          r.csHigh = pol & 1;
          r.rstHigh = pol & 2;
          applyIdle(r);
          pulseReset(r, 2, 2);
          uint8_t rw = rwSet(r);
          if (++tried % 20 == 0) Serial.print('.');
          if (rw && nHits < MAX_HITS) {
            hits[nHits].r = r;
            hits[nHits].rw = rw;
            hits[nHits].rstOk = resetWorks(r, rw);
            nHits++;
          }
        }
      }
    }
  }
  allSafe();
  Serial.println();
  Serial.print(F("Tried ")); Serial.print(tried); Serial.print(F(" combinations, "));
  Serial.print(nHits); Serial.println(F(" worked:"));
  for (uint8_t i = 0; i < nHits; i++) printHitShort(hits[i]);

  if (nHits == 0) {
    Serial.println(F("\nNo combination could write and read back a register."));
    Serial.println(F("Check: power on VC2705 pins 40/20, every clip on the right leg, no bridged legs,"));
    Serial.println(F("resistors in line. If all good, the address/control grouping guess is probably"));
    Serial.println(F("wrong. Copy this output back to Claude."));
    return;
  }

  // Sort: hits where the reset pin really resets the chip first. Ranking alone
  // can be fooled (a floating RESET can look like it works), so tryMapAll()
  // falls back to the next candidate if mapping fails.
  for (uint8_t i = 1; i < nHits; i++)
    for (uint8_t j = i; j > 0 && hits[j].rstOk && !hits[j - 1].rstOk; j--) {
      Hit t = hits[j]; hits[j] = hits[j - 1]; hits[j - 1] = t;
    }
  R = hits[0].r;
  haveRoles = true;
  Serial.println(F("\nFirst candidate:"));
  printRoles(R);
}

// Roles verified on the bench 2026-12-11 (two identical runs plus AT->OK).
void useKnownRoles() {
  R.cs = 0;  R.irq = 1;  R.iow = 2;  R.ior = 3;  R.rst = 4;   // VC13, VC26, VC29, VC30, VC36
  R.csHigh = false;
  R.rstHigh = true;
  haveRoles = true;
  haveMap = false;
  Serial.println(F("\nUsing known roles:"));
  printRoles(R);
}

// ---------------------------------------------------------------------------
// m: map registers and data bits
// ---------------------------------------------------------------------------
bool mapFail(const __FlashStringHelper* why) {
  Serial.print(F("MAP FAILED: ")); Serial.println(why);
  haveMap = false;
  return false;
}

bool mapChip();   // defined below

// Try each brute-force candidate in order until one maps cleanly.
bool tryMapAll() {
  for (uint8_t i = 0; i < nHits; i++) {
    R = hits[i].r;
    haveRoles = true;
    if (i > 0) { Serial.print(F("\nTrying candidate ")); Serial.print(i + 1); Serial.println(F(":")); printRoles(R); }
    if (mapChip()) return true;
  }
  Serial.println(F("No candidate mapped. Copy this output back to Claude."));
  return false;
}

uint8_t readTwice(uint8_t a) {      // first read clears delta/error bits
  busRead(R, a);
  delayMicroseconds(200);
  return busRead(R, a);
}

bool mapChip() {
  if (!haveRoles) { Serial.println(F("Run 'b' first.")); return false; }
  Serial.println(F("\n=== Mapping registers and data bits ==="));
  haveMap = false;
  for (uint8_t i = 0; i < 8; i++) { regAt[i] = -1; bitPin[i] = 0xFF; }

  applyIdle(R);
  pulseReset(R, 10, 50);

  // 1. Fully read/write addresses (LCR, plus SCR on a 16450).
  uint8_t rw = rwSet(R);
  Serial.print(F("Fully R/W addresses (pin-space): ")); printBin8(rw); Serial.println();

  // 2. LCR is the one whose bit 7 (DLAB) makes two more addresses R/W (DLL/DLM).
  //    0xFF sets DLAB whatever the bit order is.
  int8_t L = -1;
  uint8_t pair = 0;
  for (uint8_t a = 0; a < 8 && L < 0; a++) {
    if (!(rw & (1 << a))) continue;
    busWrite(R, a, 0xFF);
    uint8_t nw = 0;
    for (uint8_t b = 0; b < 8; b++) {
      if (b == a || (rw & (1 << b))) continue;
      if (fullRW(R, b)) nw |= (1 << b);
    }
    busWrite(R, a, 0x00);
    if (popcount8(nw) == 2) { L = a; pair = nw; }
  }
  if (L < 0) return mapFail(F("could not find LCR (no DLAB effect seen)"));

  // 3. Of that pair, IER keeps exactly 4 bits with DLAB=0. The other is RBR/THR.
  int8_t I = -1, R0 = -1;
  uint8_t ierMask = 0;
  for (uint8_t b = 0; b < 8; b++) {
    if (!(pair & (1 << b))) continue;
    busWrite(R, b, 0xFF);
    uint8_t m1 = busRead(R, b);
    busWrite(R, b, 0x00);
    uint8_t m0 = busRead(R, b);
    if (I < 0 && popcount8(m1) == 4 && m0 == 0) { I = b; ierMask = m1; }
    else R0 = b;
  }
  if (I < 0 || R0 < 0) return mapFail(F("could not tell IER from RBR/THR"));

  int8_t S = -1;
  uint8_t rest = rw & ~(1 << L);
  if (popcount8(rest) == 1) S = lowestBit(rest);
  else if (popcount8(rest) > 1) Serial.println(F("note: more than one extra R/W address"));

  regAt[R0] = 0; regAt[I] = 1; regAt[L] = 3;
  if (S >= 0) regAt[S] = 7;

  // 4. Slow known baud rate: divisor 0xFF (bit-order-proof) -> ~450 baud.
  busWrite(R, L, 0xFF);       // DLAB on
  busWrite(R, R0, 0xFF);      // DLL
  busWrite(R, I, 0x00);       // DLM
  busWrite(R, L, 0x00);       // DLAB off
  busWrite(R, I, 0x00);       // IER = 0

  // 5. Drain the receiver (the modem may echo our junk) and let TX finish.
  unsigned long t0 = millis();
  while (millis() - t0 < 600) { busRead(R, R0); delay(1); }

  uint8_t remaining = 0xFF & ~((1 << R0) | (1 << I) | (1 << L) | (S >= 0 ? (1 << S) : 0));
  uint8_t rv[8] = {0}, wm[8] = {0};
  for (uint8_t a = 0; a < 8; a++) if (remaining & (1 << a)) rv[a] = readTwice(a);
  for (uint8_t a = 0; a < 8; a++) if (remaining & (1 << a)) {
    busWrite(R, a, 0xFF);
    uint8_t w1 = busRead(R, a);
    busWrite(R, a, 0x00);
    uint8_t w0 = busRead(R, a);
    wm[a] = w1 & ~w0;
  }

  Serial.println(F("Remaining addresses: read value / writable bits"));
  for (uint8_t a = 0; a < 8; a++) if (remaining & (1 << a)) {
    Serial.print(F("  addr ")); Serial.print(a); Serial.print(F(": "));
    printBin8(rv[a]); Serial.print(F(" / ")); printBin8(wm[a]); Serial.println();
  }

  // MCR: 5 writable bits, including IER's 4.
  int8_t M = -1;
  for (uint8_t a = 0; a < 8; a++)
    if ((remaining & (1 << a)) && M < 0 && popcount8(wm[a]) == 5 && (wm[a] & ierMask) == ierMask) M = a;
  if (M < 0) return mapFail(F("could not find MCR"));
  uint8_t mcrMask = wm[M];

  // IIR: reads 0x01 with IER=0, i.e. a single bit that is one of IER's bits.
  int8_t IIa = -1;
  for (uint8_t a = 0; a < 8; a++)
    if ((remaining & (1 << a)) && a != M && IIa < 0 && popcount8(rv[a]) == 1 && (rv[a] & ierMask)) IIa = a;
  if (IIa < 0) return mapFail(F("could not find IIR"));

  // LSR: 0x60 (two bits outside MCR's mask) AND loses bits right after a THR write.
  int8_t LSa = -1;
  for (uint8_t a = 0; a < 8 && LSa < 0; a++) {
    if (!(remaining & (1 << a)) || a == M || a == IIa) continue;
    if (popcount8(rv[a]) != 2 || (rv[a] & mcrMask)) continue;
    busWrite(R, R0, 0x00);                 // start transmitting a character
    uint8_t v = busRead(R, a);
    delay(60);                             // let it finish (~22 ms at ~450 baud)
    if (popcount8(v) < 2) LSa = a;
  }
  if (LSa < 0) return mapFail(F("could not find LSR"));

  regAt[M] = 4; regAt[IIa] = 2; regAt[LSa] = 5;

  // Data bits we can place directly.
  uint8_t b0  = rv[IIa];
  uint8_t mid = ierMask & ~b0;                     // real bits 1..3, order TBD
  uint8_t b4  = mcrMask & ~ierMask;
  uint8_t p56 = rv[LSa];                           // real bits 5,6, order TBD
  uint8_t b7  = (uint8_t)~(mcrMask | p56);
  if (popcount8(b4) != 1 || popcount8(b7) != 1 || popcount8(mid) != 3)
    return mapFail(F("bit groups inconsistent"));
  bitPin[0] = lowestBit(b0);
  bitPin[4] = lowestBit(b4);
  bitPin[7] = lowestBit(b7);

  // Address-pin order: find which pin carries each real A<k>.
  for (uint8_t k = 0; k < 3; k++) {
    int8_t found = -1;
    for (uint8_t j = 0; j < 3; j++) {
      bool ok = true;
      for (uint8_t a = 0; a < 8; a++)
        if (regAt[a] >= 0 && (((a >> j) & 1) != ((regAt[a] >> k) & 1))) ok = false;
      if (ok) {
        if (found >= 0) return mapFail(F("address order ambiguous"));
        found = j;
      }
    }
    if (found < 0) return mapFail(F("address order inconsistent"));
    addrPin[k] = found;
  }
  for (uint8_t reg = 0; reg < 8; reg++) {
    uint8_t a = 0;
    for (uint8_t k = 0; k < 3; k++) if (reg & (1 << k)) a |= (1 << addrPin[k]);
    addrOf[reg] = a;
    regAt[a] = reg;
  }

  // 6. Loopback: MCR bit -> MSR bit.  DTR(0)->DSR(5) RTS(1)->CTS(4) OUT1(2)->RI(6) OUT2(3)->DCD(7)
  uint8_t loopBit = 1 << bitPin[4];
  uint8_t msrA = addrOf[6];

  busWrite(R, M, loopBit | (1 << bitPin[0]));       // DTR
  uint8_t v = readTwice(msrA) & p56;
  if (popcount8(v) != 1) { busWrite(R, M, 0); return mapFail(F("loopback DTR->DSR failed")); }
  bitPin[5] = lowestBit(v);
  bitPin[6] = lowestBit(p56 & ~v);

  for (uint8_t p = 0; p < 8; p++) {
    if (!(mid & (1 << p))) continue;
    busWrite(R, M, loopBit | (1 << p));
    uint8_t m = readTwice(msrA);
    if      (m & (1 << bitPin[4])) bitPin[1] = p;   // RTS -> CTS
    else if (m & (1 << bitPin[6])) bitPin[2] = p;   // OUT1 -> RI
    else if (m & (1 << bitPin[7])) bitPin[3] = p;   // OUT2 -> DCD
  }
  busWrite(R, M, 0x00);

  uint8_t seen = 0;
  for (uint8_t k = 0; k < 8; k++) { if (bitPin[k] > 7) return mapFail(F("loopback left a bit unresolved")); seen |= 1 << bitPin[k]; }
  if (seen != 0xFF) return mapFail(F("bit map is not a permutation"));

  haveMap = true;

  // 7. Sanity checks with the real map.
  pulseReset(R, 10, 50);
  uint8_t iir = rdR(2), lsr = rdR(5);
  wrR(3, 0x03); uint8_t lcr = rdR(3); wrR(3, 0x00);
  Serial.print(F("Check IIR (expect 0x01): ")); printHex2(iir); Serial.println();
  Serial.print(F("Check LSR (expect 0x60): ")); printHex2(lsr); Serial.println();
  Serial.print(F("Check LCR write 0x03   : ")); printHex2(lcr); Serial.println();
  if (S >= 0) {
    wrR(7, 0xA5); uint8_t s = rdR(7); wrR(7, 0x00);
    Serial.print(F("Check SCR write 0xA5   : ")); printHex2(s); Serial.println(F("  (scratch present: 16450-style)"));
  } else {
    Serial.println(F("No scratch register (8250-style)."));
  }
  Serial.println(F("Map OK."));
  return true;
}

// ---------------------------------------------------------------------------
// q: IRQ test
// ---------------------------------------------------------------------------
void irqTest() {
  if (!haveMap) { Serial.println(F("Run 'm' first.")); return; }
  Serial.println(F("\n=== IRQ test (pin read with pull-up) ==="));
  uint8_t ip = CTRL_PINS[R.irq];
  pinMode(ip, INPUT_PULLUP);
  wrR(1, 0x00); wrR(4, 0x00); delay(2); int s0 = digitalRead(ip);
  wrR(4, 0x08);               delay(2); int s1 = digitalRead(ip);   // OUT2 on
  wrR(1, 0x02);               delay(2); int s2 = digitalRead(ip);   // + THRE interrupt
  wrR(4, 0x00);               delay(2); int s3 = digitalRead(ip);   // OUT2 off
  wrR(1, 0x00);
  pinMode(ip, INPUT);
  Serial.print(F("  IER=0    OUT2=0 : ")); Serial.println(s0);
  Serial.print(F("  IER=0    OUT2=1 : ")); Serial.println(s1);
  Serial.print(F("  IER=THRE OUT2=1 : ")); Serial.println(s2);
  Serial.print(F("  IER=THRE OUT2=0 : ")); Serial.println(s3);
  if (s1 != s2) {
    irqActive = s2;
    // With only a pull-up available, a tri-stated pin reads 1. If turning OUT2
    // on changes the idle (no-interrupt) level, the output is gated by OUT2:
    // tri-state when OUT2=0, driven when OUT2=1, like a standard PC COM port.
    irqGated = (s0 != s1) ? 1 : 0;
    Serial.print(F("IRQ confirmed, active ")); Serial.print(s2 ? F("HIGH") : F("LOW"));
    Serial.println(irqGated ? F(", gated by MCR OUT2 (tri-state when OUT2=0, like a standard PC COM port).")
                            : F(", NOT gated by OUT2."));
  } else {
    Serial.println(F("IRQ pin did not respond. Copy this output back to Claude."));
  }
}

// ---------------------------------------------------------------------------
// a: AT test
// ---------------------------------------------------------------------------
void setBaud(uint16_t d) {
  wrR(3, 0x80);
  wrR(0, d & 0xFF);
  wrR(1, d >> 8);
  wrR(3, 0x03);               // 8N1
}

bool sendByte(uint8_t c) {
  unsigned long t = millis();
  while (!(rdR(5) & 0x20)) if (millis() - t > 200) return false;
  wrR(0, c);
  return true;
}

void printEscaped(uint8_t c) {
  if (c == '\r') Serial.print(F("<CR>"));
  else if (c == '\n') Serial.print(F("<LF>"));
  else if (c >= 32 && c < 127) Serial.write(c);
  else { Serial.print('<'); printHex2(c); Serial.print('>'); }
}

bool atTest() {
  if (!haveMap) { Serial.println(F("Run 'm' first.")); return false; }
  Serial.println(F("\n=== AT test ==="));
  Serial.println(F("Resetting and waiting 2.5 s in case the 8031 is reset too..."));
  applyIdle(R);
  pulseReset(R, 20, 2500);
  atBaud = -1;
  for (uint8_t i = 0; i < 4; i++) {
    setBaud(AT_DIVS[i]);
    wrR(1, 0x00);
    wrR(4, 0x03);                                   // DTR + RTS
    unsigned long t = millis();
    while (millis() - t < 300) { if (rdR(5) & 1) rdR(0); }
    Serial.print(F("  ")); Serial.print(AT_NAMES[i]); Serial.print(F(" baud: sent AT<CR>, got: "));
    const char* cmd = "AT\r";
    bool sent = true;
    for (const char* p = cmd; *p; p++) if (!sendByte(*p)) sent = false;
    if (!sent) Serial.print(F("[TX timeout] "));
    char resp[48];
    uint8_t n = 0;
    t = millis();
    while (millis() - t < 1500) {
      if (rdR(5) & 1) {
        uint8_t c = rdR(0);
        printEscaped(c);
        if (n < sizeof(resp) - 1) resp[n++] = c;
      }
    }
    resp[n] = 0;
    if (n == 0) Serial.print(F("(nothing)"));
    Serial.println();
    if (strstr(resp, "OK")) { atBaud = i; break; }
  }
  if (atBaud >= 0) {
    Serial.print(F("SUCCESS: modem answered OK at ")); Serial.print(AT_NAMES[atBaud]); Serial.println(F(" baud."));
    Serial.println(F("Type 't' for a terminal (try ATI0, ATI3, AT&V)."));
    return true;
  }
  Serial.println(F("No OK. Copy this output back to Claude."));
  return false;
}

// ---------------------------------------------------------------------------
// t: terminal
// ---------------------------------------------------------------------------
void terminal() {
  if (!haveMap) { Serial.println(F("Run 'm' first.")); return; }
  if (atBaud < 0) { Serial.println(F("(no AT success yet, using 2400 baud)")); setBaud(48); }
  else setBaud(AT_DIVS[atBaud]);
  wrR(4, 0x03);
  Serial.println(F("\n=== Terminal. Type commands and press Enter. Type ~ to exit. ==="));
  while (true) {
    if (Serial.available()) {
      char c = Serial.read();
      if (c == '~') break;
      if (c == '\r') continue;
      if (c == '\n') c = '\r';
      sendByte(c);
    }
    if (rdR(5) & 1) Serial.write(rdR(0));
  }
  Serial.println(F("\n(left terminal)"));
}

// ---------------------------------------------------------------------------
// d: dump
// ---------------------------------------------------------------------------
void dump() {
  if (!haveRoles) { Serial.println(F("Run 'b' first.")); return; }
  Serial.println(F("\n=== Register dump (reading RBR/LSR/MSR/IIR can clear flags) ==="));
  for (uint8_t a = 0; a < 8; a++) {
    uint8_t v = busRead(R, a);
    Serial.print(F("  pin-addr ")); Serial.print(a);
    Serial.print(F(": pin-space ")); printHex2(v); Serial.print(' '); printBin8(v);
    if (haveMap) {
      Serial.print(F("  = ")); Serial.print(REG_NAME[regAt[a]]);
      Serial.print(F(" ")); printHex2(toReal(v));
    }
    Serial.println();
  }
}

// ---------------------------------------------------------------------------
// r: results
// ---------------------------------------------------------------------------
void printResults() {
  Serial.println(F("\n================ RESULTS (paste this to Claude) ================"));
  if (!haveRoles) { Serial.println(F("No roles found yet.")); return; }
  Serial.println(F("Control:"));
  printRoles(R);
  if (irqActive >= 0) {
    Serial.print(F("  IRQ active ")); Serial.print(irqActive ? F("HIGH") : F("LOW"));
    Serial.println(irqGated ? F(", gated by OUT2") : F(", not gated by OUT2"));
  }
  if (!haveMap) { Serial.println(F("Address/data map not found yet.")); return; }
  Serial.println(F("Address:"));
  for (uint8_t k = 0; k < 3; k++) {
    uint8_t j = addrPin[k];
    Serial.print(F("  A")); Serial.print(k);
    Serial.print(F(" = VC2705 pin ")); Serial.print(ADDR_VC[j]);
    Serial.print(F(" / edge ")); Serial.print(ADDR_EDGE[j]);
    Serial.print(F(" / Mega ")); Serial.println(ADDR_PINS[j]);
  }
  Serial.println(F("Data:"));
  for (uint8_t k = 0; k < 8; k++) {
    uint8_t j = bitPin[k];
    Serial.print(F("  D")); Serial.print(k);
    Serial.print(F(" = VC2705 pin ")); Serial.print(DATA_VC[j]);
    Serial.print(F(" / edge ")); Serial.print(DATA_EDGE[j]);
    Serial.print(F(" / Mega ")); Serial.println(DATA_PINS[j]);
  }
  Serial.print(F("AT test: "));
  if (atBaud >= 0) { Serial.print(F("OK at ")); Serial.print(AT_NAMES[atBaud]); Serial.println(F(" baud")); }
  else Serial.println(F("not passed (yet)"));
  Serial.println(F("================================================================"));
}

// ---------------------------------------------------------------------------
void printHelp() {
  Serial.println(F("\nVC2705 probe. Commands:"));
  Serial.println(F("  g  run everything      p  passive scan     b  find control roles"));
  Serial.println(F("  m  map regs/bits       q  IRQ test         a  AT test"));
  Serial.println(F("  t  terminal (~ exits)  d  dump registers   r  results   s  safe"));
  Serial.println(F("  k  use known (bench-verified) roles instead of brute force"));
}

void runAll() {
  passiveScan();
  bruteForce();
  if (!haveRoles) return;
  if (!tryMapAll()) return;
  irqTest();
  atTest();
  printResults();
}

void setup() {
  allSafe();
  Serial.begin(115200);
  delay(200);
  printHelp();
}

void loop() {
  if (!Serial.available()) return;
  char c = Serial.read();
  switch (c) {
    case 'g': case 'G': runAll(); break;
    case 'p': case 'P': passiveScan(); break;
    case 'b': case 'B': bruteForce(); break;
    case 'm': case 'M': mapChip(); break;
    case 'k': case 'K': useKnownRoles(); break;
    case 'q': case 'Q': irqTest(); break;
    case 'a': case 'A': atTest(); break;
    case 't': case 'T': terminal(); break;
    case 'd': case 'D': dump(); break;
    case 'r': case 'R': printResults(); break;
    case 's': case 'S': allSafe(); Serial.println(F("All pins high-impedance.")); break;
    case '\r': case '\n': case ' ': break;
    default: printHelp();
  }
}
