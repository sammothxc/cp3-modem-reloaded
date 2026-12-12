#!/usr/bin/env python3
"""Set the board outline and keep-out areas on the saved board, keeping the part placement.

The placement is now done by hand in KiCad (the user's layout, 2026-12-11); this script only
redraws Edge.Cuts and the rule areas. Outline: the original card's finger tab, with the body
cut down so the whole board (tab included) fits in 99.5 x 99.5 mm (PCB fab price break at
100 x 100). The original card's mounting hole (x = 110 mm) is outside the cut and was dropped.

Coordinates are relative to the card's original top-left corner, which is wherever the
existing tab says it is (tab left edge = 13.3 mm, body bottom edge = 89.0 mm).
"""
import os
import sys

import pcbnew

HERE = os.path.dirname(os.path.abspath(__file__))
PCB = os.path.join(HERE, 'compaq_p3_modem_card.kicad_pcb')
MM, TO = pcbnew.FromMM, pcbnew.ToMM

BOX = 99.5                          # max board size, both directions
TAB_X0, TAB_W, TAB_DEPTH, BODY_BOTTOM = 13.3, 32.5, 14.5, 89.0
LEFT, RIGHT = 0.0, BOX
TOP = BODY_BOTTOM + TAB_DEPTH - BOX  # 4.0
HOLE_INSET = 3.5                    # M2 hole centres from the body edges


def hole_tstamps():
    """Symbol UUIDs of H1-H4 from the schematic netlist, so the footprints link to them."""
    import subprocess
    from kisexpr import parse
    out = os.path.join(HERE, 'build', 'netlist.net')
    subprocess.run(['kicad-cli', 'sch', 'export', 'netlist', '-o', out,
                    os.path.join(HERE, 'compaq_p3_modem_card.kicad_sch')], check=True,
                   capture_output=True)
    t = parse(open(out).read())[0]
    comps = [c for c in t if isinstance(c, list) and c and c[0] == 'components'][0]
    res = {}
    for c in comps[1:]:
        d = {k[0]: k[1].strip('"') for k in c[1:] if isinstance(k, list) and len(k) == 2
             and isinstance(k[1], str)}
        res[d['ref']] = d['tstamps']
    return res


def main():
    b = pcbnew.LoadBoard(PCB)
    # find the card origin from the existing tab (the vertical Edge.Cuts lines below the body)
    edges = [d for d in b.GetDrawings() if d.GetLayer() == pcbnew.Edge_Cuts]
    ys = [max(TO(d.GetStart().y), TO(d.GetEnd().y)) for d in edges]
    tab_bottom = max(ys)
    tab_xs = sorted({round(TO(d.GetStart().x), 3) for d in edges
                     if max(TO(d.GetStart().y), TO(d.GetEnd().y)) == tab_bottom
                     and d.GetStart().x == d.GetEnd().x})
    ox = tab_xs[0] - TAB_X0
    oy = tab_bottom - BODY_BOTTOM - TAB_DEPTH
    print(f'card origin at ({ox:.3f}, {oy:.3f})')

    removed = []  # keep removed items alive until exit (SWIG double-free otherwise)
    for d in edges:
        b.Remove(d)
        removed.append(d)
    for z in list(b.Zones()):
        # 'Finger tab: no pour' is removed for good: the Specctra export makes it a full keep-out
        if z.GetIsRuleArea() and z.GetZoneName().startswith(('Antenna', 'Finger tab')):
            b.Remove(z)
            removed.append(z)
    for fp in list(b.GetFootprints()):
        if fp.GetReference() in ('H1', 'H2', 'H3', 'H4'):  # re-added below
            b.Remove(fp)
            removed.append(fp)

    pts = [(LEFT, TOP), (RIGHT, TOP), (RIGHT, BODY_BOTTOM), (TAB_X0 + TAB_W, BODY_BOTTOM),
           (TAB_X0 + TAB_W, BODY_BOTTOM + TAB_DEPTH), (TAB_X0, BODY_BOTTOM + TAB_DEPTH),
           (TAB_X0, BODY_BOTTOM), (LEFT, BODY_BOTTOM)]
    for (x0, y0), (x1, y1) in zip(pts, pts[1:] + pts[:1]):
        s = pcbnew.PCB_SHAPE(b)
        s.SetShape(pcbnew.SHAPE_T_SEGMENT)
        s.SetStart(pcbnew.VECTOR2I(MM(ox + x0), MM(oy + y0)))
        s.SetEnd(pcbnew.VECTOR2I(MM(ox + x1), MM(oy + y1)))
        s.SetLayer(pcbnew.Edge_Cuts)
        s.SetWidth(MM(0.1))
        b.Add(s)

    # M2 plated mounting holes (GND), 3.5 mm in from each body corner, for 3D-printed brackets
    tstamps = hole_tstamps()
    gnd = b.FindNet('GND')
    for ref, (hx, hy) in zip(('H1', 'H2', 'H3', 'H4'),
                             ((LEFT + HOLE_INSET, TOP + HOLE_INSET),
                              (RIGHT - HOLE_INSET, TOP + HOLE_INSET),
                              (LEFT + HOLE_INSET, BODY_BOTTOM - HOLE_INSET),
                              (RIGHT - HOLE_INSET, BODY_BOTTOM - HOLE_INSET))):
        fp = pcbnew.FootprintLoad('/usr/share/kicad/footprints/MountingHole.pretty',
                                  'MountingHole_2.2mm_M2_Pad')
        fp.SetFPID(pcbnew.LIB_ID('MountingHole', 'MountingHole_2.2mm_M2_Pad'))
        fp.SetReference(ref)
        fp.SetValue('M2')
        fp.SetPath(pcbnew.KIID_PATH('/' + tstamps[ref]))
        fp.SetPosition(pcbnew.VECTOR2I(MM(ox + hx), MM(oy + hy)))
        fp.Reference().SetVisible(False)
        fp.Value().SetVisible(False)
        b.Add(fp)
        for pad in fp.Pads():
            pad.SetNet(gnd)

    # Pico 2 W antenna: the module's last ~8 mm (footprint "Keep Out" area), from U4's
    # actual position. Assumes rotation 90 (USB to the left, antenna to the right).
    u4 = b.FindFootprintByReference('U4')
    assert round(u4.GetOrientationDegrees()) == 90, 'antenna keep-out assumes U4 at 90 degrees'
    p1 = [p for p in u4.Pads() if p.GetNumber() == '1'][0].GetPosition()
    px, py = TO(p1.x), TO(p1.y)
    ant0, ant_end = px + 41.5, px + 49.7

    def rule(x0, y0, x1, y1, name, tracks):
        z = pcbnew.ZONE(b)
        ls = pcbnew.LSET()
        ls.AddLayer(pcbnew.F_Cu)
        ls.AddLayer(pcbnew.B_Cu)
        z.SetLayerSet(ls)
        o = z.Outline()
        o.NewOutline()
        for x, y in ((x0, y0), (x1, y0), (x1, y1), (x0, y1)):
            o.Append(MM(x), MM(y))
        o.Outline(0).SetClosed(True)
        z.SetZoneName(name)
        z.SetIsRuleArea(True)
        z.SetDoNotAllowTracks(tracks)
        z.SetDoNotAllowVias(True)
        z.SetDoNotAllowCopperPour(True)
        z.SetDoNotAllowPads(False)
        z.SetDoNotAllowFootprints(False)
        b.Add(z)

    rule(ant0, py - 17.78 + 1.6, ant_end + 2.0, py - 1.6, 'Antenna keep-out', True)
    rule(ant0, py - 17.78 - 3.0, ant_end + 3.0, py + 3.0, 'Antenna: no pour', False)

    pcbnew.SaveBoard(PCB, b)
    bb = b.GetBoardEdgesBoundingBox()
    print(f'outline {TO(bb.GetWidth()) - 0.1:.2f} x {TO(bb.GetHeight()) - 0.1:.2f} mm; '
          f'antenna end at x = {ant_end - ox:.1f} mm (card coords)')


if __name__ == '__main__':
    main()
    sys.stdout.flush()
    os._exit(0)  # skip SWIG teardown of the removed items
