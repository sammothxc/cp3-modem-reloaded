#!/usr/bin/env python3
"""Generate the Compaq Portable III WiFi modem card schematic (KiCad 9).

Run:  python3 -I gen_schematic.py      (writes compaq_p3_modem_card.kicad_sch etc.)
Then: kicad-cli sch erc / export netlist to check it (verify_schematic.py does both).

Wiring is done with short wire stubs + net labels / power symbols on every pin,
so the netlist is fully defined by the NETS tables below.
"""
import json, math, os, sys, uuid

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from kisexpr import parse, dump, q, unq, child, children, flat_symbol, pins_of  # noqa: E402

PROJECT = 'compaq_p3_modem_card'
NSU = uuid.UUID('6f1c0a52-9d0e-4c55-a3b8-0e2b8c1d7a01')
uid = lambda *k: str(uuid.uuid5(NSU, '/'.join(map(str, k))))
ROOT = uid('root')
POWER_NETS = {'+5V', '+3V3', 'GND'}
STUB = 5.08

# ---------------------------------------------------------------- slot pinout
# Bench-verified (see docs/NOTES.md). Component side = A, solder side = B; B(n) is behind A(n).
EDGE = {
    'A1': ('+5V', '+5V'), 'A2': ('D1', 'BUS_D1'), 'A3': ('D3', 'BUS_D3'), 'A4': ('D5', 'BUS_D5'),
    'A5': ('D7', 'BUS_D7'), 'A6': ('IRQ', 'BUS_IRQ'), 'A7': ('~{IOR}', 'BUS_IOR_n'),
    'A8': ('NC', 'SLOT_A8'), 'A9': ('SA1', 'BUS_SA1'), 'A10': ('NC', 'SLOT_A10'),
    'A11': ('NC', 'SLOT_A11'), 'A12': ('GND', 'GND'),
    'B1': ('GND', 'GND'), 'B2': ('D0', 'BUS_D0'), 'B3': ('D2', 'BUS_D2'), 'B4': ('D4', 'BUS_D4'),
    'B5': ('D6', 'BUS_D6'), 'B6': ('~{CS}', 'BUS_CS_n'), 'B7': ('~{IOW}', 'BUS_IOW_n'),
    'B8': ('RESET', 'BUS_RESET'), 'B9': ('SA0', 'BUS_SA0'), 'B10': ('SA2', 'BUS_SA2'),
    'B11': ('NC', 'SLOT_B11'), 'B12': ('+5V', '+5V'),
}

# ------------------------------------------------- custom card-edge symbol
def edge_symbol_text(name='CardEdge_CompaqP3_Modem'):
    pins = []
    for n in range(1, 13):
        y = 13.97 - (n - 1) * 2.54
        for side, x, ang in (('A', -12.7, 0), ('B', 12.7, 180)):
            lbl = EDGE[f'{side}{n}'][0]
            pins.append(f'(pin passive line (at {x} {y:.2f} {ang}) (length 5.08) '
                        f'(name {q(lbl)} (effects (font (size 1.27 1.27)))) '
                        f'(number "{side}{n}" (effects (font (size 1.27 1.27)))))')
    return f'''(symbol "{name}" (pin_names (offset 1.016)) (exclude_from_sim no) (in_bom yes) (on_board yes)
  (property "Reference" "J" (at 0 19.05 0) (effects (font (size 1.27 1.27))))
  (property "Value" "{name}" (at 0 -19.05 0) (effects (font (size 1.27 1.27))))
  (property "Footprint" "compaq_modem:CardEdge_CompaqP3_Modem_2x12_P2.54mm" (at 0 -21.59 0) (effects (font (size 1.27 1.27)) (hide yes)))
  (property "Datasheet" "" (at 0 0 0) (effects (font (size 1.27 1.27)) (hide yes)))
  (property "Description" "Compaq Portable III internal-modem slot: 2x12 double-sided card-edge fingers, 2.54 mm pitch. A = component side, B = solder side, B(n) directly behind A(n)." (at 0 0 0) (effects (font (size 1.27 1.27)) (hide yes)))
  (symbol "{name}_0_1" (rectangle (start -7.62 16.51) (end 7.62 -16.51) (stroke (width 0.254) (type default)) (fill (type background))))
  (symbol "{name}_1_1" {' '.join(pins)})
  (embedded_fonts no))'''


EDGE_SYM = parse(edge_symbol_text())[0]


# ------------------------------------------------------------- the builder
class Sheet:
    def __init__(self):
        self.libsyms = {}      # lib_id -> node
        self.items = []
        self.expected = {}     # (ref, pin) -> net   (for verification)
        self.npwr = 0
        self.nflg = 0

    def lib(self, lib_id):
        if lib_id not in self.libsyms:
            lib, name = lib_id.split(':')
            node = EDGE_SYM if lib == 'compaq_modem' else flat_symbol(lib, name)
            node = [e for e in node]  # shallow copy
            node[1] = q(lib_id)
            self.libsyms[lib_id] = node
        return self.libsyms[lib_id]

    @staticmethod
    def xf(px, py, rot):
        a = math.radians(rot)
        rx = px * math.cos(a) - py * math.sin(a)
        ry = px * math.sin(a) + py * math.cos(a)
        return rx, -ry          # lib Y-up -> sheet Y-down

    def place(self, ref, lib_id, x, y, value=None, fp=None, unit=1, rot=0, nets=None, nc=(),
              hide_ref=False, hide_val=False, show_fp=False):
        nets = nets or {}
        node = self.lib(lib_id)
        pins = [p for p in pins_of(node) if p['unit'] in (0, unit)]
        nums = {p['num'] for p in pins}
        for k in list(nets) + list(nc):
            assert k in nums, f'{ref}: no pin {k} in unit {unit}'
        su = uid('sym', ref, unit)
        props = []
        for pr in children(node, 'property'):
            key = unq(pr[1]); val = unq(pr[2])
            if key == 'Reference': val = ref
            if key == 'Value' and value is not None: val = value
            if key == 'Footprint' and fp is not None: val = fp
            at = child(pr, 'at')
            dx, dy = self.xf(float(at[1]), float(at[2]), 0)
            eff = child(pr, 'effects')
            hidden = any(isinstance(e, list) and e[:2] == ['hide', 'yes'] for e in eff)
            if key == 'Reference' and hide_ref: hidden = True
            if key == 'Value' and hide_val: hidden = True
            if key == 'Footprint': hidden = not show_fp
            if key not in ('Reference', 'Value', 'Footprint', 'Datasheet', 'Description'):
                continue
            hid = ' (hide yes)' if hidden else ''
            pang = float(at[3]) if len(at) > 3 else 0
            props.append(f'(property {q(key)} {q(val)} (at {x+dx:.2f} {y+dy:.2f} {pang:g}) '
                         f'(effects (font (size 1.27 1.27)){hid}))')
        pin_uuids = ' '.join(f'(pin {q(p["num"])} (uuid {uid("pin", ref, unit, p["num"])}))' for p in pins)
        self.items.append(
            f'(symbol (lib_id {q(lib_id)}) (at {x} {y} {rot}) (unit {unit}) (exclude_from_sim no) '
            f'(in_bom {"no" if ref.startswith(("#", "H")) else "yes"}) (on_board {"no" if ref.startswith("#") else "yes"}) (dnp no) (uuid {su}) '
            + ' '.join(props) + ' ' + pin_uuids +
            f' (instances (project {q(PROJECT)} (path "/{ROOT}" (reference {q(ref)}) (unit {unit})))))')
        if ref.startswith('#'):
            return
        # group pins by location (stacked hidden pins share one connection point)
        groups = {}
        for p in pins:
            sx, sy = self.xf(p['x'], p['y'], rot)
            key = (round(x + sx, 2), round(y + sy, 2))
            groups.setdefault(key, []).append(p)
        for (px, py), ps in groups.items():
            netset = {nets[p['num']] for p in ps if p['num'] in nets}
            is_nc = any(p['num'] in nc for p in ps)
            assert len(netset) <= 1, (ref, [p['num'] for p in ps], netset)
            if is_nc:
                assert not netset, (ref, ps)
                self.items.append(f'(no_connect (at {px} {py}) (uuid {uid("nc", ref, unit, ps[0]["num"])}))')
                continue
            assert netset, f'{ref} pin(s) {[p["num"] for p in ps]} ({ps[0]["name"]}) unassigned'
            net = netset.pop()
            for p in ps:
                self.expected[(ref, p['num'])] = net
            # outward stub direction (sheet coords)
            d = (ps[0]['ang'] + 180 + rot) % 360
            vx, vy = round(math.cos(math.radians(d))), -round(math.sin(math.radians(d)))
            ex, ey = round(px + vx * STUB, 2), round(py + vy * STUB, 2)
            self.wire(px, py, ex, ey)
            self.attach(net, ex, ey, vx, vy)

    def wire(self, x1, y1, x2, y2):
        self.items.append(f'(wire (pts (xy {x1} {y1}) (xy {x2} {y2})) (stroke (width 0) (type default)) '
                          f'(uuid {uid("w", x1, y1, x2, y2)}))')

    def attach(self, net, x, y, vx, vy):
        """Put a power symbol or a net label at (x, y), pointing away along (vx, vy)."""
        if net in POWER_NETS and vx != 0:
            # sideways power symbols collide with neighbouring pins: use a global label instead
            ang = 0 if vx > 0 else 180
            self.items.append(f'(global_label {q(net)} (shape passive) (at {x} {y} {ang}) (fields_autoplaced yes) '
                              f'(effects (font (size 1.27 1.27)) (justify {"left" if ang == 0 else "right"})) '
                              f'(uuid {uid("glbl", net, x, y)}) '
                              f'(property "Intersheetrefs" "${{INTERSHEET_REFS}}" (at {x} {y} 0) '
                              f'(effects (font (size 1.27 1.27)) (hide yes))))')
        elif net in POWER_NETS:
            self.npwr += 1
            if net == 'GND':   # body points down at rot 0; rotation is CCW on screen
                rot = {(0, 1): 0, (1, 0): 90, (0, -1): 180, (-1, 0): 270}[(vx, vy)]
            else:              # +5V / +3V3 body points up at rot 0
                rot = {(0, -1): 0, (-1, 0): 90, (0, 1): 180, (1, 0): 270}[(vx, vy)]
            self.place(f'#PWR0{self.npwr:02d}', f'power:{net}', x, y, rot=rot, hide_ref=True)
        else:
            ang = {(1, 0): 0, (0, -1): 90, (-1, 0): 180, (0, 1): 270}[(vx, vy)]
            just = 'left' if ang in (0, 90) else 'right'
            self.items.append(f'(label {q(net)} (at {x} {y} {ang}) (effects (font (size 1.27 1.27)) '
                              f'(justify {just} bottom)) (uuid {uid("lbl", net, x, y)}))')

    def flag(self, net, x, y):
        """PWR_FLAG on a net: net symbol/label at (x,y), wire right, flag at the end."""
        self.nflg += 1
        if net in POWER_NETS:
            self.place(f'#PWR0{self.npwr + 1:02d}', f'power:{net}', x, y, hide_ref=True)
            self.npwr += 1
        else:
            self.items.append(f'(label {q(net)} (at {x} {y} 180) (effects (font (size 1.27 1.27)) '
                              f'(justify right bottom)) (uuid {uid("flbl", net)}))')
        self.wire(x, y, x + 10.16, y)
        self.place(f'#FLG0{self.nflg:02d}', 'power:PWR_FLAG', x + 10.16, y, hide_ref=True)

    def text(self, s, x, y, size=1.27):
        self.items.append(f'(text {q(s)} (exclude_from_sim no) (at {x} {y} 0) '
                          f'(effects (font (size {size} {size})) (justify left top)) (uuid {uid("t", x, y)}))')

    def write(self, path, title_block):
        libs = '\n'.join('\t\t' + dump(n, 2) for n in self.libsyms.values())
        body = '\n'.join('\t' + dump(parse(i)[0], 1) for i in self.items)
        out = (f'(kicad_sch\n\t(version 20250114)\n\t(generator "eeschema")\n\t(generator_version "9.0")\n'
               f'\t(uuid "{ROOT}")\n\t(paper "A3")\n\t{dump(parse(title_block)[0], 1)}\n'
               f'\t(lib_symbols\n{libs}\n\t)\n{body}\n'
               f'\t(sheet_instances (path "/" (page "1")))\n\t(embedded_fonts no)\n)\n')
        open(path, 'w').write(out)


# ================================================================ the design
S = Sheet()
FP_DIP20 = 'Package_DIP:DIP-20_W7.62mm'
FP_DIP14 = 'Package_DIP:DIP-14_W7.62mm'
FP_C = 'Capacitor_THT:C_Disc_D5.0mm_W2.5mm_P2.50mm'
FP_CP = 'Capacitor_THT:CP_Radial_D6.3mm_P2.50mm'
FP_R = 'Resistor_THT:R_Axial_DIN0207_L6.3mm_D2.5mm_P10.16mm_Horizontal'

# --- J1: slot edge fingers, J2: 2x12 breakout (pin 2n-1 = An, 2n = Bn)
S.place('J1', 'compaq_modem:CardEdge_CompaqP3_Modem', 50.8, 63.5, value='Compaq P3 modem slot',
        nets={k: v[1] for k, v in EDGE.items()})
S.place('J2', 'Connector_Generic:Conn_02x12_Odd_Even', 50.8, 134.62, value='Slot breakout',
        fp='Connector_PinHeader_2.54mm:PinHeader_2x12_P2.54mm_Vertical',
        nets={**{str(2 * n - 1): EDGE[f'A{n}'][1] for n in range(1, 13)},
              **{str(2 * n): EDGE[f'B{n}'][1] for n in range(1, 13)}})

# --- U2: input buffer, bus -> Pico, always enabled (74LS245 @ 5V)
S.place('U2', '74xx:74LS245', 139.7, 63.5, value='74LS245', fp=FP_DIP20, nets={
    '2': 'BUS_SA0', '3': 'BUS_SA1', '4': 'BUS_SA2', '5': 'BUS_CS_n', '6': 'BUS_IOR_n',
    '7': 'BUS_IOW_n', '8': 'BUS_RESET', '9': 'GND',
    '18': 'PA0', '17': 'PA1', '16': 'PA2', '15': 'PCS_n', '14': 'PIOR_n', '13': 'PIOW_n', '12': 'PRESET',
    '1': '+5V', '19': 'GND', '20': '+5V', '10': 'GND'}, nc=['11'])

# --- U1: data transceiver. Enabled only while /CS is low (hardware); DIR from the Pico.
S.place('U1', '74xx:74LS245', 139.7, 137.16, value='74LS245', fp=FP_DIP20, nets={
    **{str(2 + i): f'BUS_D{i}' for i in range(8)},
    **{str(18 - i): f'PD{i}' for i in range(8)},
    '1': 'DATA_DIR', '19': 'PCS_n', '20': '+5V', '10': 'GND'})

# --- U3: IRQ output buffer (tri-state like the original's OUT2 gating). A third 74LS245 is
#     used as a one-bit tri-state buffer (on hand; a 74HCT125/74LS125 would also do the job).
S.place('U3', '74xx:74LS245', 203.2, 182.88, value='74LS245', fp=FP_DIP20, nets={
    '2': 'IRQ_LVL', '18': 'BUS_IRQ', '1': '+5V', '19': 'IRQ_OE_n', '20': '+5V', '10': 'GND',
    **{str(p): 'GND' for p in range(3, 10)}}, nc=[str(p) for p in range(11, 18)])

# --- U4: Raspberry Pi Pico 2 W (RP2350: GPIO are 5V tolerant while powered; required for 74LS245 outputs)
gp_pin = {0: '1', 1: '2', 2: '4', 3: '5', 4: '6', 5: '7', 6: '9', 7: '10', 8: '11', 9: '12',
          10: '14', 11: '15', 12: '16', 13: '17', 14: '19', 15: '20', 16: '21', 17: '22',
          18: '24', 19: '25', 20: '26', 21: '27', 22: '29', 26: '31', 27: '32', 28: '34'}
GPIO = {**{i: f'PD{i}' for i in range(8)}, 8: 'PA0', 9: 'PA1', 10: 'PA2', 11: 'PCS_n',
        12: 'PIOR_n', 13: 'PIOW_n', 14: 'PRESET', 15: 'DATA_DIR', 16: 'IRQ_LVL', 17: 'IRQ_OE_n',
        18: 'GP18', 19: 'GP19', 20: 'GP20_TX1', 21: 'GP21_RX1', 22: 'GP22',
        26: 'GP26', 27: 'GP27', 28: 'GP28'}
S.place('U4', 'MCU_Module:RaspberryPi_Pico_W', 254, 101.6, value='Pico 2 W',
        fp='Module:RaspberryPi_Pico_Common_THT', nets={
            **{gp_pin[g]: n for g, n in GPIO.items()},
            '30': 'PICO_RUN', '39': 'VSYS', '36': '+3V3',
            **{p: 'GND' for p in ('3', '8', '13', '18', '23', '28', '38')}},
        nc=['37', '40', '35', '33'])   # 3V3_EN, VBUS, ADC_VREF, AGND (ADC unused)

# --- J3: spare GPIO / debug UART header, J4: Pico reset (short the pins with a jumper or tweezers)
S.place('J3', 'Connector_Generic:Conn_01x10', 330.2, 101.6, value='Spare GPIO',
        fp='Connector_PinHeader_2.54mm:PinHeader_1x10_P2.54mm_Vertical', nets={
            '1': '+3V3', '2': 'GP18', '3': 'GP19', '4': 'GP20_TX1', '5': 'GP21_RX1',
            '6': 'GP22', '7': 'GP26', '8': 'GP27', '9': 'GP28', '10': 'GND'})
S.place('J4', 'Connector_Generic:Conn_01x02', 330.2, 68.58, value='RUN',
        fp='Connector_PinHeader_2.54mm:PinHeader_1x02_P2.54mm_Vertical',
        nets={'1': 'PICO_RUN', '2': 'GND'})

# --- power: slot +5V -> Schottky -> VSYS (USB on the Pico may stay plugged in)
PY = 220.98
S.place('D1', 'Device:D_Schottky', 50.8, PY, rot=180, value='1N5817',
        fp='Diode_THT:D_DO-41_SOD81_P10.16mm_Horizontal', nets={'2': '+5V', '1': 'VSYS'})
S.place('C4', 'Device:C_Polarized', 76.2, PY, value='47u', fp=FP_CP, nets={'1': 'VSYS', '2': 'GND'})
S.place('C5', 'Device:C_Polarized', 93.98, PY, value='47u', fp=FP_CP, nets={'1': '+5V', '2': 'GND'})
for i, x in enumerate((109.22, 121.92, 134.62), 1):   # one per 245
    S.place(f'C{i}', 'Device:C', x, PY, value='100n', fp=FP_C, nets={'1': '+5V', '2': 'GND'})
S.place('R1', 'Device:R', 154.94, PY, value='4.7k', fp=FP_R, nets={'1': '+3V3', '2': 'DATA_DIR'})
S.place('R2', 'Device:R', 170.18, PY, value='4.7k', fp=FP_R, nets={'1': '+3V3', '2': 'IRQ_OE_n'})
# M2 plated holes in the 4 body corners for 3D-printed brackets (the original's M3 hole is
# outside the 100 x 100 mm cut). Plated and on GND, like the original card's hole.
for i, x in enumerate((223.52, 236.22, 248.92, 261.62), 1):
    S.place(f'H{i}', 'Mechanical:MountingHole_Pad', x, PY, value='M2',
            fp='MountingHole:MountingHole_2.2mm_M2_Pad', nets={'1': 'GND'})
S.flag('+5V', 269.24, PY + 2.54)
S.flag('VSYS', 269.24, PY + 15.24)

S.text('Compaq Portable III WiFi modem card. Rev A, 2026-12-11.\n'
       'Bus side: 5V TTL from the modem slot (pre-decoded 8250 bus, see docs/NOTES.md).', 264.16, 160.02, 1.8)
S.text('U2: bus inputs to the Pico, always on.\n'
       'U1: data transceiver. /OE = buffered /CS (hardware), so it can only drive the\n'
       '   Compaq data bus while the PC is accessing this card. DIR comes from the Pico\n'
       '   (GP15). R1 holds it at bus->Pico until the firmware takes over; the firmware\n'
       '   pulls it low only during an /IOR read.\n'
       'U3: IRQ buffer (74LS245 used as a 1-bit tri-state gate). IRQ is tri-stated unless the\n'
       '   firmware pulls IRQ_OE_n low (8250 OUT2 behaviour). A 74HCT125 would also do.\n'
       'The 74LS245 high outputs (~3.4V) need the Pico 2 W (RP2350 GPIO are 5V tolerant).\n'
       '   Do NOT fit an original Pico W (RP2040).\n'
       'Power: slot +5V -> D1 (Schottky) -> VSYS. The Pico has its own VBUS->VSYS\n'
       '   Schottky, so USB can be plugged in at the same time.\n'
       'J2: pin 2n-1 = An, pin 2n = Bn (all 24 slot contacts).\n'
       'A8/A10/A11/B11: no connection on the original card; their Compaq-side\n'
       '   function is unknown. They go to J2 only.\n'
       'J3: spare GPIO. GP20/GP21 = UART1 TX/RX for a debug console.', 264.16, 170.18)

TB = ('(title_block (title "Compaq Portable III WiFi modem card") (date "2026-12-11") (rev "A") '
      '(comment 1 "Raspberry Pi Pico 2 W + 3x 74LS245, all through-hole") '
      '(comment 2 "Slot pinout bench-verified against the original Hayes card (VC2705 UART)"))')

if __name__ == '__main__':
    S.write(os.path.join(HERE, f'{PROJECT}.kicad_sch'), TB)
    # project library for the card-edge symbol
    open(os.path.join(HERE, 'compaq_modem.kicad_sym'), 'w').write(
        '(kicad_symbol_lib\n\t(version 20241209)\n\t(generator "gen_schematic.py")\n\t(generator_version "9.0")\n\t'
        + dump(parse(edge_symbol_text())[0], 1) + '\n)\n')
    open(os.path.join(HERE, 'sym-lib-table'), 'w').write(
        '(sym_lib_table\n\t(version 7)\n\t(lib (name "compaq_modem") (type "KiCad") '
        '(uri "${KIPRJMOD}/compaq_modem.kicad_sym") (options "") (descr "Compaq P3 modem card"))\n)\n')
    open(os.path.join(HERE, 'fp-lib-table'), 'w').write(
        '(fp_lib_table\n\t(version 7)\n\t(lib (name "compaq_modem") (type "KiCad") '
        '(uri "${KIPRJMOD}/compaq_modem.pretty") (options "") (descr "Compaq P3 modem card"))\n)\n')
    pro = os.path.join(HERE, f'{PROJECT}.kicad_pro')
    if not os.path.exists(pro):
        json.dump({'meta': {'filename': f'{PROJECT}.kicad_pro', 'version': 1}}, open(pro, 'w'), indent=2)
    json.dump({f'{r}:{p}': n for (r, p), n in sorted(S.expected.items())},
              open(os.path.join(HERE, 'expected_netlist.json'), 'w'), indent=1)
    print('wrote', PROJECT, 'with', len(S.expected), 'connected pins')
