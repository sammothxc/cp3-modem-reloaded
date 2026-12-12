#!/usr/bin/env python3
"""Generate the modem card PCB (placement, outline, keep-outs, nets) from the schematic netlist.

Steps (run by make_pcb.sh):
  python3 gen_pcb.py place  -> compaq_p3_modem_card.kicad_pcb (placed, unrouted)
  python3 route.py          -> routes it (maze router), then calls finish_board(): GND pours,
                               stitching vias, silkscreen, save

Coordinates: mm, component side (F.Cu = A side of the slot) seen from the front, fingers
pointing down, origin = top-left corner of the card body. Outline from the user's caliper
measurements and the 600 DPI scan (docs/NOTES.md, "Card outline").
"""
import json
import os
import subprocess
import sys

import pcbnew
from kisexpr import parse

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = 'compaq_p3_modem_card'
PCB = os.path.join(HERE, f'{PROJECT}.kicad_pcb')
SCH = os.path.join(HERE, f'{PROJECT}.kicad_sch')
PRO = os.path.join(HERE, f'{PROJECT}.kicad_pro')
SYSLIB = '/usr/share/kicad/footprints'
MM = pcbnew.FromMM

# ---------------------------------------------------------------- outline
W, H = 142.6, 89.0                       # card body
TAB_X0, TAB_W, TAB_DEPTH = 13.3, 32.5, 14.5
NOTCH_W, NOTCH_H = 29.5, 10.6            # top-right corner
OUTLINE = [(0, 0), (W - NOTCH_W, 0), (W - NOTCH_W, NOTCH_H), (W, NOTCH_H), (W, H),
           (TAB_X0 + TAB_W, H), (TAB_X0 + TAB_W, H + TAB_DEPTH), (TAB_X0, H + TAB_DEPTH),
           (TAB_X0, H), (0, H)]
HOLE = (110.24, 82.78)                   # mounting hole centre (plated, GND on the original)

# fingers: centred on the tab, pads run to the tab edge (footprint origin = A1/B1 centre, edge at +3.5)
FINGER1_X = TAB_X0 + TAB_W / 2 - 5.5 * 2.54
FINGER_Y = H + TAB_DEPTH - 3.5

# ---------------------------------------------------------------- placement
PICO_X, PICO_Y = 92.075, 50.8              # pin 1; rot 90: pins 1-20 along +X at PICO_Y, USB to the left
ANT_X = PICO_X + 41.5                    # antenna region starts here (module "Keep Out" area)
BUF_Y = 71.12                            # 74LS245 pin-1 row (bus side faces the fingers)
U1_X, U2_X, U3_X = 8.89, 44.45, 80.01
J2_X, J2_Y = 16.8275, 86.36        # odd (A) row; B row 2.54 above; offset half a pitch from
                                         # the fingers so B traces pass between A-row pads

PLACE = {  # ref: (x, y, rotation)
    'J1': (FINGER1_X, FINGER_Y, 0),
    'J2': (J2_X, J2_Y, 90),
    'U1': (U1_X, BUF_Y, 90),
    'U2': (U2_X, BUF_Y, 90),
    'U3': (U3_X, BUF_Y, 90),
    'C1': (U1_X - 4.45, BUF_Y - 7.62, 270),   # 100n beside each 245's VCC pin
    'C2': (U2_X - 4.45, BUF_Y - 7.62, 270),
    'C3': (U3_X - 4.45, BUF_Y - 7.62, 270),
    'U4': (PICO_X, PICO_Y, 90),
    'D1': (85.09, 24.13, 180),                # slot +5V -> VSYS; cathode (pin 1) toward the Pico
    'C4': (92.71, 24.13, 0),                  # VSYS bulk
    'C5': (5.08, 86.36, 90),                  # +5V bulk near the fingers
    'R1': (110.49, 57.15, 0),                 # DATA_DIR pull-up
    'R2': (138.43, 15.24, 270),               # IRQ_OE_n pull-up (pin 2 toward GP17)
    'J3': (134.62, 22.86, 270),               # spare GPIO, pin 1 (+3V3) at the right
    'J4': (106.68, 27.94, 90),                # RUN header
    'H1': (HOLE[0], HOLE[1], 0),
}

POWER_NETS = ('+5V', 'GND', '/VSYS', '+3V3')

# ---------------------------------------------------------------- helpers
def nl_find(n, k):
    return [c for c in n if isinstance(c, list) and c and c[0] == k]


def unq(s):
    return s[1:-1] if isinstance(s, str) and s.startswith('"') else s


def netlist():
    out = os.path.join(HERE, 'build', 'netlist.net')
    subprocess.run(['kicad-cli', 'sch', 'export', 'netlist', '-o', out, SCH], check=True,
                   capture_output=True)
    t = parse(open(out).read())[0]
    comps = {}
    for c in nl_find(nl_find(t, 'components')[0], 'comp'):
        d = {k[0]: unq(k[1]) for k in c[1:] if isinstance(k, list) and len(k) > 1 and isinstance(k[1], str)}
        comps[d['ref']] = d
    pins = {}
    for n in nl_find(nl_find(t, 'nets')[0], 'net'):
        name = unq(nl_find(n, 'name')[0][1])
        for node in nl_find(n, 'node'):
            pins[(unq(nl_find(node, 'ref')[0][1]), unq(nl_find(node, 'pin')[0][1]))] = name
    return comps, pins


def fp_load(fpid):
    lib, name = fpid.split(':')
    path = os.path.join(HERE, 'compaq_modem.pretty') if lib == 'compaq_modem' else \
        os.path.join(SYSLIB, f'{lib}.pretty')
    fp = pcbnew.FootprintLoad(path, name)
    fp.SetFPID(pcbnew.LIB_ID(lib, name))
    return fp


def poly_zone(board, pts, layers, net=None, rule=None, name=''):
    z = pcbnew.ZONE(board)
    ls = pcbnew.LSET()
    for l in layers:
        ls.AddLayer(l)
    z.SetLayerSet(ls)
    o = z.Outline()
    o.NewOutline()
    for x, y in pts:
        o.Append(MM(x), MM(y))
    o.Outline(0).SetClosed(True)
    if name:
        z.SetZoneName(name)
    if rule:
        z.SetIsRuleArea(True)
        z.SetDoNotAllowTracks('tracks' in rule)
        z.SetDoNotAllowVias('vias' in rule)
        z.SetDoNotAllowCopperPour('pour' in rule)
        z.SetDoNotAllowPads(False)
        z.SetDoNotAllowFootprints(False)
    else:
        z.SetNetCode(net.GetNetCode())
        z.SetLocalClearance(MM(0.3))
        z.SetMinThickness(MM(0.25))
        z.SetPadConnection(pcbnew.ZONE_CONNECTION_THERMAL)
        z.SetThermalReliefGap(MM(0.4))
        z.SetThermalReliefSpokeWidth(MM(0.5))
        z.SetIslandRemovalMode(pcbnew.ISLAND_REMOVAL_MODE_ALWAYS)
    board.Add(z)
    return z


def rect(x0, y0, x1, y1):
    return [(x0, y0), (x1, y0), (x1, y1), (x0, y1)]


def line(board, a, b, layer, width=0.1):
    s = pcbnew.PCB_SHAPE(board)
    s.SetShape(pcbnew.SHAPE_T_SEGMENT)
    s.SetStart(pcbnew.VECTOR2I(MM(a[0]), MM(a[1])))
    s.SetEnd(pcbnew.VECTOR2I(MM(b[0]), MM(b[1])))
    s.SetLayer(layer)
    s.SetWidth(MM(width))
    board.Add(s)


def text(board, s, x, y, size=1.2, layer=pcbnew.F_SilkS, rot=0, bold=False, justify='center'):
    t = pcbnew.PCB_TEXT(board)
    t.SetText(s)
    t.SetPosition(pcbnew.VECTOR2I(MM(x), MM(y)))
    t.SetLayer(layer)
    t.SetTextSize(pcbnew.VECTOR2I(MM(size), MM(size)))
    t.SetTextThickness(MM(size * (0.2 if bold else 0.15)))
    t.SetTextAngleDegrees(rot)
    if layer in (pcbnew.B_SilkS,):
        t.SetMirrored(True)
    t.SetHorizJustify({'left': pcbnew.GR_TEXT_H_ALIGN_LEFT, 'center': pcbnew.GR_TEXT_H_ALIGN_CENTER,
                       'right': pcbnew.GR_TEXT_H_ALIGN_RIGHT}[justify])
    board.Add(t)


# ---------------------------------------------------------------- project settings
def write_project_rules():
    """Netclasses and design rules go in the .kicad_pro (shared with the schematic)."""
    pro = json.load(open(PRO)) if os.path.exists(PRO) else {}
    base = dict(clearance=0.25, via_diameter=0.7, via_drill=0.35, microvia_diameter=0.3,
                microvia_drill=0.1, diff_pair_width=0.2, diff_pair_gap=0.25, diff_pair_via_gap=0.25,
                wire_width=6, bus_width=12, line_style=0, schematic_color='rgba(0, 0, 0, 0.000)',
                pcb_color='rgba(0, 0, 0, 0.000)', tuning_profile='')
    pro['net_settings'] = {
        'classes': [dict(base, name='Default', track_width=0.3, priority=2147483647),
                    dict(base, name='Power', track_width=0.6, priority=0)],
        'meta': {'version': 4},
        'net_colors': None,
        'netclass_assignments': None,
        'netclass_patterns': [{'netclass': 'Power', 'pattern': n} for n in POWER_NETS],
    }
    b = pro.setdefault('board', {}).setdefault('design_settings', {})
    b['rules'] = dict(min_clearance=0.2, min_track_width=0.2, min_via_diameter=0.6,
                      min_through_hole_diameter=0.3, min_copper_edge_clearance=0.5,
                      min_hole_to_hole=0.25, min_hole_clearance=0.25, min_silk_clearance=0.0,
                      solder_mask_to_copper_clearance=0.0, min_text_height=0.8,
                      min_text_thickness=0.08)
    pro.setdefault('meta', {'filename': f'{PROJECT}.kicad_pro', 'version': 3})
    json.dump(pro, open(PRO, 'w'), indent=2)
    # custom rules: the edge fingers run to the board edge on purpose
    open(os.path.join(HERE, f'{PROJECT}.kicad_dru'), 'w').write(
        '(version 1)\n'
        '(rule "Edge fingers run to the board edge"\n'
        '  (constraint edge_clearance (min 0mm))\n'
        '  (severity ignore)\n'
        '  (condition "A.memberOfFootprint(\'J1\') || B.memberOfFootprint(\'J1\')"))\n'
        '(rule "THT GND pads: one spoke per layer is enough"\n'
        '  (constraint min_resolved_spokes 1)\n'
        '  (condition "A.Pad_Type == \'Through-hole\' && A.NetName == \'GND\'"))\n')


# ---------------------------------------------------------------- build
def place():
    write_project_rules()
    comps, pins = netlist()
    board = pcbnew.NewBoard(PCB)
    board.SetCopperLayerCount(2)
    ds = board.GetDesignSettings()
    ds.SetBoardThickness(MM(1.6))

    nets = {}
    for name in sorted(set(pins.values())):
        ni = pcbnew.NETINFO_ITEM(board, name)
        board.Add(ni)
        nets[name] = ni

    for ref, c in sorted(comps.items()):
        fp = fp_load(c['footprint'])
        fp.SetReference(ref)
        fp.SetValue(c['value'])
        fp.SetPath(pcbnew.KIID_PATH('/' + c['tstamps']))
        x, y, rot = PLACE[ref]
        fp.SetPosition(pcbnew.VECTOR2I(MM(x), MM(y)))
        fp.SetOrientationDegrees(rot)
        board.Add(fp)
        for pad in fp.Pads():
            n = pins.get((ref, pad.GetNumber()))
            if n:
                pad.SetNet(nets[n])

    for a, b in zip(OUTLINE, OUTLINE[1:] + OUTLINE[:1]):
        line(board, a, b, pcbnew.Edge_Cuts, 0.1)

    both = (pcbnew.F_Cu, pcbnew.B_Cu)
    # Pico 2 W antenna: no copper at all between the pin rows, no pour/vias around it
    poly_zone(board, rect(ANT_X, PICO_Y - 17.78 + 1.6, W, PICO_Y - 1.6), both,
              rule=('tracks', 'vias', 'pour'), name='Antenna keep-out')
    poly_zone(board, rect(ANT_X, PICO_Y - 17.78 - 3.0, W, PICO_Y + 3.0), both,
              rule=('vias', 'pour'), name='Antenna: no pour')
    # No rule area on the finger tab: KiCad's Specctra (Freerouting) export turns a pour-only
    # rule area into a full keep-out, which walls off J1. The GND pours leave out the tab instead.

    j3 = board.FindFootprintByReference('J3')
    j3.Reference().SetPosition(pcbnew.VECTOR2I(MM(123.2), MM(25.6)))
    j3.Reference().SetTextAngleDegrees(0)
    pcbnew.SaveBoard(PCB, board)
    print('placed', len(comps), 'footprints,', len(nets), 'nets')


def finish_board(board):
    gnd = board.FindNet('GND')
    pts = OUTLINE
    poly_zone(board, pts, (pcbnew.F_Cu,), net=gnd, name='GND top')
    poly_zone(board, pts, (pcbnew.B_Cu,), net=gnd, name='GND bottom')

    S = pcbnew.F_SilkS
    text(board, 'Compaq Portable III WiFi modem card', 40, 6, 1.6, bold=True)
    text(board, 'rev A  2026-12', 40, 8.6, 1.0)
    text(board, 'Raspberry Pi Pico 2 W ONLY (RP2350). An RP2040 Pico W will be damaged.',
         PICO_X + 24, PICO_Y - 22.5, 0.9)
    text(board, 'USB', PICO_X - 4.5, PICO_Y - 8.9, 1.0, rot=90)
    text(board, 'antenna: keep clear', ANT_X + 4, PICO_Y + 3.9, 0.8)
    text(board, 'A (odd)', J2_X - 2.6, J2_Y, 0.8, justify='right')
    text(board, 'B (even)', J2_X - 2.6, J2_Y - 2.54, 0.8, justify='right')
    text(board, 'slot breakout: pin 2n-1 = An, 2n = Bn', J2_X + 14, J2_Y - 5.0, 0.8)
    text(board, '+3V3 GP18 GP19 TX1 RX1 GP22 GP26 GP27 GP28 GND', 123.2, 19.5, 0.7)
    text(board, 'RUN', 106.68 - 2.3, 27.94 + 1.27, 0.8, rot=90)
    text(board, 'short = reset', 101.6, 27.94 + 1.27, 0.7, rot=90)
    text(board, 'U1 data', U1_X + 11.43, BUF_Y + 3.0, 0.8)
    text(board, 'U2 bus inputs', U2_X + 11.43, BUF_Y + 3.0, 0.8)
    text(board, 'U3 IRQ gate', U3_X + 11.43, BUF_Y + 3.0, 0.8)
    text(board, 'B side (solder side)', TAB_X0 + TAB_W / 2, H + 4.3, 1.0, layer=pcbnew.B_SilkS)
    text(board, 'Compaq P3 modem card rev A', 71, 6, 1.4, layer=pcbnew.B_SilkS)
    for n in (1, 12):  # finger numbers both sides
        x = FINGER1_X + (n - 1) * 2.54
        text(board, f'A{n}', x, H + 4.3, 0.8)
        text(board, f'B{n}', x, H + 6.3 if n == 1 else H + 6.3, 0.8, layer=pcbnew.B_SilkS)
    fab = ('FAB: 2 layers, 1.6 mm FR4, 1 oz, HASL or ENIG. Edge fingers on the tab run to the '
           'board edge (optional 45 deg bevel).')
    text(board, fab, W / 2, -3, 1.0, layer=pcbnew.Cmts_User)

    pcbnew.ZONE_FILLER(board).Fill(board.Zones())
    pcbnew.SaveBoard(PCB, board)
    print('routed board saved:', len(board.GetTracks()), 'track/via items')


if __name__ == '__main__':
    if sys.argv[1] == 'place':
        if os.path.exists(PCB) and '--force' not in sys.argv:
            sys.exit('refusing: the board exists and is laid out by hand in KiCad '
                     '(use pcb_outline.py / snap_grid.py, or --force to start over)')
        place()
