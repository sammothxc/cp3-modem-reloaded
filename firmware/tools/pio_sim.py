#!/usr/bin/env python3
"""Cycle-level simulation of the bus PIO programs against ISA-style 8250 bus cycles.

Runs the *assembled* instructions from build/bus.pio.h (so it tests what pioasm
actually produced) on a small PIO model: the 2-cycle input synchronizer, FIFOs,
side-set, autopush, and wrap. Around it:
  - a "PC" that does register reads/writes with configurable strobe widths,
  - the 74LS245 buffers (propagation delay in, output-enable delay out),
  - the DMA lookup (read SM RX -> table -> read SM TX) with a fixed latency,
  - a core-1 stand-in that drains the monitor/write FIFOs.

Checks: read data correct and stable before /IOR rises (reports the margin),
no drive fights, data released after the read, writes captured with the right
address/data, other cards' cycles (/CS high) ignored.

Usage: pio_sim.py build/bus.pio.h [--clk-mhz 150] [--ior-ns 500]
"""
import argparse, re, sys

ap = argparse.ArgumentParser()
ap.add_argument('header')
ap.add_argument('--clk-mhz', type=float, default=150.0)
ap.add_argument('--ior-ns', type=float, default=500.0, help='/IOR and /IOW low time')
ap.add_argument('--dma-cycles', type=int, default=8, help='DMA lookup latency in clocks')
ap.add_argument('--buf-in-ns', type=float, default=15.0, help='74LS245 propagation, bus->Pico')
ap.add_argument('--buf-oe-ns', type=float, default=40.0, help='74LS245 DIR turn-around, Pico->bus')
ap.add_argument('--setup-ns', type=float, default=30.0, help='data setup the PC needs before /IOR rises')
args = ap.parse_args()
NS = 1000.0 / args.clk_mhz  # ns per clock

# ------------------------------------------------------------------ load programs
src = open(args.header).read()
defs = {m.group(1): int(m.group(2)) for m in re.finditer(r'#define (\w+) (\d+)', src)}
progs = {}
for m in re.finditer(r'static const uint16_t (\w+)_program_instructions\[\] = \{(.*?)\};', src, re.S):
    progs[m.group(1)] = [int(x, 16) for x in re.findall(r'0x([0-9a-f]{4})', m.group(2))]
PIN_D0, PIN_A0, PIN_CS, PIN_IOR, PIN_IOW, PIN_DIR = (defs[k] for k in
    ('PIN_D0', 'PIN_A0', 'PIN_CS', 'PIN_IOR', 'PIN_IOW', 'PIN_DIR'))

# ------------------------------------------------------------------ PIO model
class SM:
    def __init__(self, name, in_base, out_base=0, out_count=0, sideset_pin=None, sideset_bits=0,
                 sideset_opt=False, jmp_pin=0, in_shift_right=False, autopush=False, push_thresh=32,
                 out_shift_right=True, fifo_depth=4):
        self.name = name
        self.prog = progs[name]
        self.wrap_target = defs[f'{name}_wrap_target']
        self.wrap = defs[f'{name}_wrap']
        self.pc = 0
        self.x = self.y = 0
        self.isr = self.isr_cnt = 0
        self.osr = 0
        self.osr_cnt = 32
        self.rx, self.tx = [], []
        self.depth = fifo_depth
        self.in_base, self.out_base, self.out_count = in_base, out_base, out_count
        self.ss_pin, self.ss_bits, self.ss_opt = sideset_pin, sideset_bits, sideset_opt
        self.jmp_pin = jmp_pin
        self.autopush, self.push_thresh = autopush, push_thresh
        self.out_values = 0  # pins this SM drives (value)
        self.out_dirs = 0    # pins this SM drives (direction 1 = output)
        self.side_value = 1

    def step(self, pins):
        ins = self.prog[self.pc]
        op = ins >> 13
        field = (ins >> 8) & 0x1F
        # side-set happens even if the instruction stalls
        if self.ss_bits:
            ss = field >> (5 - self.ss_bits)
            if not self.ss_opt:
                self.side_value = ss
            elif ss >> (self.ss_bits - 1):
                self.side_value = ss & ((1 << (self.ss_bits - 1)) - 1)
        arg1, arg2, idx = (ins >> 5) & 7, (ins >> 5) & 3, ins & 0x1F
        nxt = self.wrap_target if self.pc == self.wrap else self.pc + 1
        if op == 0:  # JMP
            cond = arg1
            take = (cond == 0 or (cond == 6 and (pins >> self.jmp_pin) & 1))
            assert cond in (0, 6), 'unsupported jmp condition'
            self.pc = idx if take else nxt
        elif op == 1:  # WAIT
            pol, src = (ins >> 7) & 1, arg2
            assert src == 0, 'only wait gpio supported'
            if ((pins >> idx) & 1) == pol:
                self.pc = nxt
        elif op == 2:  # IN
            n = idx or 32
            assert arg1 == 0, 'only in pins supported'
            data = (pins >> self.in_base) & ((1 << n) - 1)
            self.isr = ((self.isr << n) | data) & 0xFFFFFFFF  # shift left
            self.isr_cnt = min(32, self.isr_cnt + n)
            if self.autopush and self.isr_cnt >= self.push_thresh:
                if len(self.rx) < self.depth:
                    self.rx.append(self.isr)
                    self.isr = self.isr_cnt = 0
                else:
                    return  # stall
            self.pc = nxt
        elif op == 3:  # OUT
            n = idx or 32
            dest = arg1
            val = self.osr & ((1 << n) - 1)
            self.osr >>= n
            self.osr_cnt += n
            mask = ((1 << self.out_count) - 1) << self.out_base
            if dest == 0:
                self.out_values = (self.out_values & ~mask) | ((val << self.out_base) & mask)
            elif dest == 4:
                self.out_dirs = (self.out_dirs & ~mask) | ((val << self.out_base) & mask)
            else:
                raise AssertionError('unsupported out dest')
            self.pc = nxt
        elif op == 4:  # PUSH / PULL
            block = (ins >> 5) & 1
            if (ins >> 7) & 1 == 0:  # push
                if len(self.rx) >= self.depth:
                    if block:
                        return
                else:
                    self.rx.append(self.isr)
                self.isr = self.isr_cnt = 0
            else:  # pull
                if not self.tx:
                    if block:
                        return
                    self.osr = self.x
                else:
                    self.osr = self.tx.pop(0)
                self.osr_cnt = 0
            self.pc = nxt
        elif op == 5:  # MOV
            dest, opn, srcs = arg1, (ins >> 3) & 3, ins & 7
            v = {1: self.x, 2: self.y, 3: 0, 6: self.isr, 7: self.osr}[srcs]
            if opn == 1:
                v = ~v & 0xFFFFFFFF
            if dest == 1: self.x = v
            elif dest == 2: self.y = v
            elif dest == 6: self.isr, self.isr_cnt = v, 0
            elif dest == 7: self.osr, self.osr_cnt = v, 0
            else: raise AssertionError('unsupported mov dest')
            self.pc = nxt
        else:
            raise AssertionError(f'unsupported opcode {op}')


TABLE_BASE = 0x20001230  # 8-byte aligned, like regtab
table = [0xA0 + i for i in range(8)]  # distinctive values per register

rd = SM('bus_read', PIN_A0, PIN_D0, 8, sideset_pin=PIN_DIR, sideset_bits=2, sideset_opt=True,
        jmp_pin=PIN_CS)
rd.x = TABLE_BASE >> 3
mon = SM('bus_rdmon', PIN_A0, jmp_pin=PIN_CS, autopush=True, push_thresh=3, fifo_depth=8)
wr = SM('bus_write', PIN_D0, jmp_pin=PIN_IOW, fifo_depth=8)
sms = [rd, mon, wr]

# ------------------------------------------------------------------ bus + buffers
cycle = 0
cpu = dict(a=0, cs=1, ior=1, iow=1, data=None)  # data None = PC not driving
hist = []          # bus-side signals at each cycle (for the input delay)
dma_q = []         # (ready_cycle, value)
dir_low_since = None
driven_ok_since = None  # cycle since which the bus has carried the Pico's value
problems = []
mon_log, wr_log, read_log = [], [], []
min_margin = [1e9]
IN_DELAY = max(1, round(args.buf_in_ns / NS))
OE_DELAY = round(args.buf_oe_ns / NS)


def bus_value():
    """Data on the slot bus right now."""
    pico_drive = (rd.out_dirs >> PIN_D0) & 0xFF == 0xFF and rd.side_value == 0
    if pico_drive and dir_low_since is not None and cycle - dir_low_since >= OE_DELAY:
        return (rd.out_values >> PIN_D0) & 0xFF, True
    return cpu['data'], False


def tick():
    global cycle, dir_low_since
    # bus-side pin word as seen by the PC side
    word = (cpu['a'] << PIN_A0) | (cpu['cs'] << PIN_CS) | (cpu['ior'] << PIN_IOR) | (cpu['iow'] << PIN_IOW)
    d = cpu['data'] if cpu['data'] is not None else 0xFF
    word |= d << PIN_D0
    hist.append(word)
    # what the Pico pins see: buffer delay + 2-cycle input synchronizer
    seen = hist[-1 - IN_DELAY - 2] if len(hist) > IN_DELAY + 2 else hist[0]
    # Pico-side data pins: when the Pico drives them, it reads its own value
    if (rd.out_dirs >> PIN_D0) & 0xFF:
        seen = (seen & ~(0xFF << PIN_D0)) | (rd.out_values & (0xFF << PIN_D0))
    for sm in sms:
        sm.step(seen)
    # drive fight on the Pico side of U1: Pico driving while U1 drives toward the Pico
    if (rd.out_dirs >> PIN_D0) & 0xFF and rd.side_value == 1 and not cpu['cs']:
        problems.append(f'cycle {cycle}: Pico drives D0-7 while U1 points bus->Pico')
    if rd.side_value == 0:
        if dir_low_since is None:
            dir_low_since = cycle
    else:
        dir_low_since = None
    # DMA: read SM RX -> table -> read SM TX
    if rd.rx:
        addr = rd.rx.pop(0)
        assert addr >> 3 == TABLE_BASE >> 3, f'bad DMA address {addr:#x}'
        dma_q.append((cycle + args.dma_cycles, table[addr & 7]))
    while dma_q and dma_q[0][0] <= cycle and len(rd.tx) < 4:
        rd.tx.append(dma_q.pop(0)[1] * 0x01010101)
    # core 1 stand-in
    while mon.rx:
        mon_log.append(mon.rx.pop(0) & 7)
    while wr.rx:
        s = wr.rx.pop(0) & 0xFFF
        wr_log.append(s)
    cycle += 1


def run_ns(ns):
    for _ in range(max(1, round(ns / NS))):
        tick()


def io_read(addr, cs=True):
    cpu.update(a=addr, cs=0 if cs else 1, data=None)
    run_ns(90)                       # address / CS setup before the command
    cpu['ior'] = 0
    n = round(args.ior_ns / NS)
    setup = round(args.setup_ns / NS)
    val_hist = []
    for i in range(n):
        tick()
        val_hist.append(bus_value())
    # the PC latches at the rising edge; data must be valid `setup` before it
    v, by_pico = val_hist[-1]
    if cs:
        stable_from = None
        for i in range(len(val_hist) - 1, -1, -1):
            if val_hist[i] == (table[addr], True):
                stable_from = i
            else:
                break
        if stable_from is None or not by_pico or v != table[addr]:
            problems.append(f'read {addr}: PC got {v} (pico={by_pico}), want {table[addr]:#x}')
        else:
            margin_ns = (n - stable_from) * NS - args.setup_ns
            min_margin[0] = min(min_margin[0], margin_ns)
            if margin_ns < 0:
                problems.append(f'read {addr}: data valid only {(n - stable_from) * NS:.0f} ns before /IOR rose')
        read_log.append(v)
    else:
        if by_pico:
            problems.append(f'read with /CS high: Pico drove the bus')
    cpu['ior'] = 1
    run_ns(30)
    cpu['cs'] = 1
    run_ns(150)
    if bus_value()[1] or (rd.out_dirs >> PIN_D0) & 0xFF:
        problems.append(f'read {addr}: D0-7 still driven 180 ns after /IOR rose')


def io_write(addr, data, cs=True):
    cpu.update(a=addr, cs=0 if cs else 1, data=None)
    run_ns(90)
    cpu['iow'] = 0
    run_ns(40)
    cpu['data'] = data              # ISA: write data valid shortly after the command starts
    run_ns(args.ior_ns - 40)
    cpu['iow'] = 1
    run_ns(25)                      # data hold after /IOW rises
    cpu['data'] = None
    run_ns(5)
    cpu['cs'] = 1
    run_ns(150)


# ------------------------------------------------------------------ scenario
run_ns(200)
ops = []
for a in range(8):
    io_read(a); ops.append(('r', a))
io_write(3, 0x83); io_write(0, 0x0C); io_write(1, 0x00); io_write(3, 0x03)
io_read(5); ops.append(('r', 5))
io_read(2, cs=False)              # another card's read
io_write(4, 0x5A, cs=False)       # another card's write
io_write(7, 0x55)
for _ in range(3):
    io_read(0); ops.append(('r', 0))  # back-to-back RBR reads
run_ns(300)

want_mon = [a for t, a in ops]
if mon_log != want_mon:
    problems.append(f'read monitor saw {mon_log}, want {want_mon}')
mine = [(s >> 8 & 7, s & 0xFF) for s in wr_log if not s >> 11 & 1]
foreign = [s for s in wr_log if s >> 11 & 1]
want_wr = [(3, 0x83), (0, 0x0C), (1, 0x00), (3, 0x03), (7, 0x55)]
if mine != want_wr:
    problems.append(f'writes captured {mine}, want {want_wr}')
if len(foreign) != 1:
    problems.append(f'expected 1 foreign write sample (CS high, filtered by core 1), got {len(foreign)}')

print(f'clock {args.clk_mhz:g} MHz, /IOR,/IOW low {args.ior_ns:g} ns, DMA {args.dma_cycles} clk, '
      f'LS245 in {args.buf_in_ns:g} ns / turn-around {args.buf_oe_ns:g} ns, PC setup {args.setup_ns:g} ns')
print(f'{len(read_log)} reads, {len(mine)} writes, {len(foreign)} foreign writes filtered, '
      f'worst read margin {min_margin[0]:.0f} ns')
if problems:
    print('PROBLEMS:')
    for p in problems:
        print('  ' + p)
    sys.exit(1)
print('OK')
