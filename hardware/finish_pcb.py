#!/usr/bin/env python3
"""After routing (Freerouting in KiCad): GND pours on both layers + GND stitching vias.

  python3 finish_pcb.py

- Pours cover the card body only, not the finger tab. (A pour-only rule area on the tab
  would be exported to Freerouting as a full keep-out, so the pour outline leaves it out.)
- The antenna areas from pcb_outline.py keep the pour and vias away from the Pico's antenna.
- Stitching vias go on a 7.62 mm lattice wherever a via fits with clearance to every other
  net's copper and hole, and not under silkscreen (logo, texts, part outlines). After filling, vias that don't land in the pour on BOTH layers are
  removed again.
- Re-running replaces the previous pours and stitching vias (vias marked by a 0.7 mm GND via
  that touches no track; routed GND vias always touch a track).
"""
import os
import sys

import pcbnew
import shapely
from shapely.geometry import LineString, Point, Polygon, box

HERE = os.path.dirname(os.path.abspath(__file__))
PCB = os.path.join(HERE, 'compaq_p3_modem_card.kicad_pcb')
MM, TO = pcbnew.FromMM, pcbnew.ToMM
TAB_DEPTH = 14.5        # finger tab depth below the body, see pcb_outline.py
CLR = 0.25              # board clearance rule
VIA_D, VIA_DRILL = 0.7, 0.35
PITCH = 7.62            # stitching lattice
EDGE_MARGIN = 1.0


def poly_of(sps):
    out = []
    for k in range(sps.OutlineCount()):
        o = sps.Outline(k)
        pts = [(TO(o.CPoint(i).x), TO(o.CPoint(i).y)) for i in range(o.PointCount())]
        if len(pts) >= 3:
            out.append(Polygon(pts).buffer(0))
    return shapely.union_all(out)


def main():
    b = pcbnew.LoadBoard(PCB)
    gnd = b.FindNet('GND')
    keep = []

    # remove previous pours and stitching vias
    tracks = [t for t in b.GetTracks() if t.GetClass() == 'PCB_TRACK']
    ends = {(t.GetStart().x, t.GetStart().y) for t in tracks} | {(t.GetEnd().x, t.GetEnd().y) for t in tracks}
    for z in list(b.Zones()):
        if not z.GetIsRuleArea() and z.GetZoneName().startswith('GND'):
            b.Remove(z)
            keep.append(z)
    for v in [t for t in b.GetTracks() if t.GetClass() == 'PCB_VIA']:
        if v.GetNetname() == 'GND' and (v.GetPosition().x, v.GetPosition().y) not in ends:
            b.Remove(v)
            keep.append(v)

    bb = b.GetBoardEdgesBoundingBox()
    x0, y0, x1, y1 = TO(bb.GetLeft()), TO(bb.GetTop()), TO(bb.GetRight()), TO(bb.GetBottom())
    body = box(x0, y0, x1, y1 - TAB_DEPTH)

    for layer, name in ((pcbnew.F_Cu, 'GND top'), (pcbnew.B_Cu, 'GND bottom')):
        z = pcbnew.ZONE(b)
        z.SetLayer(layer)
        o = z.Outline()
        o.NewOutline()
        for x, y in list(body.exterior.coords)[:-1]:
            o.Append(MM(x), MM(y))
        o.Outline(0).SetClosed(True)
        z.SetZoneName(name)
        z.SetNetCode(gnd.GetNetCode())
        z.SetLocalClearance(MM(0.3))
        z.SetMinThickness(MM(0.25))
        z.SetPadConnection(pcbnew.ZONE_CONNECTION_THERMAL)
        z.SetThermalReliefGap(MM(0.4))
        z.SetThermalReliefSpokeWidth(MM(0.5))
        z.SetIslandRemovalMode(pcbnew.ISLAND_REMOVAL_MODE_ALWAYS)
        b.Add(z)

    # copper of other nets, per layer, and every hole
    other = {pcbnew.F_Cu: [], pcbnew.B_Cu: []}
    holes = []
    for fp in b.GetFootprints():
        for p in fp.Pads():
            for L in other:
                if p.IsOnLayer(L) and p.GetNetname() != 'GND':
                    other[L].append(poly_of(p.GetEffectivePolygon(L, pcbnew.ERROR_INSIDE)))
            if p.GetDrillSizeX() > 0:
                holes.append(Point(TO(p.GetPosition().x), TO(p.GetPosition().y)).buffer(TO(p.GetDrillSizeX()) / 2))
    for t in b.GetTracks():
        if t.GetNetname() == 'GND' and t.GetClass() == 'PCB_TRACK':
            continue
        if t.GetClass() == 'PCB_VIA':
            c = Point(TO(t.GetPosition().x), TO(t.GetPosition().y))
            holes.append(c.buffer(TO(t.GetDrillValue()) / 2))
            if t.GetNetname() != 'GND':
                for L in other:
                    other[L].append(c.buffer(TO(t.GetWidth(pcbnew.F_Cu)) / 2))
            continue
        g = LineString([(TO(t.GetStart().x), TO(t.GetStart().y)), (TO(t.GetEnd().x), TO(t.GetEnd().y))])
        other[t.GetLayer()].append(g.buffer(TO(t.GetWidth()) / 2))
    blocked = shapely.union_all(other[pcbnew.F_Cu] + other[pcbnew.B_Cu]).buffer(CLR + VIA_D / 2 + 0.05)
    blocked = blocked.union(shapely.union_all(holes).buffer(VIA_D / 2 + 0.3))
    for z in b.Zones():
        if z.GetIsRuleArea() and z.GetDoNotAllowVias():
            blocked = blocked.union(poly_of(z.Outline()).buffer(VIA_D / 2))
    silk = []  # keep vias off the silkscreen so it prints clean
    for d in b.GetDrawings():
        if d.GetLayer() in (pcbnew.F_SilkS, pcbnew.B_SilkS):
            r = d.GetBoundingBox()
            silk.append(box(TO(r.GetLeft()), TO(r.GetTop()), TO(r.GetRight()), TO(r.GetBottom())))
    for fp in b.GetFootprints():
        r = fp.GetBoundingBox(False)  # body/silk outline, without texts
        silk.append(box(TO(r.GetLeft()), TO(r.GetTop()), TO(r.GetRight()), TO(r.GetBottom())))
        for t in (fp.Reference(), fp.Value()):
            if t.IsVisible() and t.GetLayer() in (pcbnew.F_SilkS, pcbnew.B_SilkS):
                r = t.GetBoundingBox()
                silk.append(box(TO(r.GetLeft()), TO(r.GetTop()), TO(r.GetRight()), TO(r.GetBottom())))
    blocked = blocked.union(shapely.union_all(silk).buffer(VIA_D / 2 + 0.2))
    allowed = body.buffer(-EDGE_MARGIN - VIA_D / 2).difference(blocked)

    vias = []
    x = x0 + PITCH / 2
    while x < x1:
        y = y0 + PITCH / 2
        while y < y1:
            if allowed.contains(Point(x, y)):
                v = pcbnew.PCB_VIA(b)
                v.SetPosition(pcbnew.VECTOR2I(MM(round(x / 0.635) * 0.635), MM(round(y / 0.635) * 0.635)))
                if allowed.contains(Point(TO(v.GetPosition().x), TO(v.GetPosition().y))):
                    v.SetWidth(MM(VIA_D))
                    v.SetDrill(MM(VIA_DRILL))
                    v.SetNet(gnd)
                    b.Add(v)
                    vias.append(v)
            y += PITCH
        x += PITCH

    filler = pcbnew.ZONE_FILLER(b)
    filler.Fill(b.Zones())
    # keep only vias that sit in the filled pour on both layers
    zones = [z for z in b.Zones() if not z.GetIsRuleArea() and z.GetZoneName().startswith('GND')]
    dropped = 0
    for v in vias:
        p = v.GetPosition()
        if not all(z.GetFilledPolysList(z.GetLayer()).Contains(p) for z in zones):
            b.Remove(v)
            keep.append(v)
            dropped += 1
    if dropped:
        filler.Fill(b.Zones())
    pcbnew.SaveBoard(PCB, b)
    print(f'GND pours on both layers; {len(vias) - dropped} stitching vias ({dropped} dropped: not in both pours)')
    sys.stdout.flush()
    os._exit(0)  # skip SWIG teardown of removed items


if __name__ == '__main__':
    main()
