#!/usr/bin/env python3
"""Put silkscreen-art.svg on the board's silkscreen as filled polygons.

  python3 silk_art.py [--side front|back] [--x MM --y MM] [--scale S] [--check]

- Text in the SVG may stay live text: Inkscape converts it to outlines first (the fonts must
  be installed on this machine).
- Default side is front (F.Silkscreen; the user cleared a spot on the top for it). With
  --side back the art is mirrored, because B.Silkscreen is drawn as seen from the front;
  seen from the back, it then reads normally.
- --x/--y: centre of the art in card coordinates (mm from the card's original top-left
  corner, as in pcb_outline.py). --scale: 1 = the SVG's own mm size.
- Re-running replaces the previous art (group "back-art").
- Reports features thinner than the fab's minimum silkscreen line (0.15 mm), which may print
  broken or not at all.
"""
import argparse
import os
import re
import subprocess
import sys

import pcbnew
from shapely.geometry import Polygon
from shapely.ops import unary_union

HERE = os.path.dirname(os.path.abspath(__file__))
PCB = os.path.join(HERE, 'compaq_p3_modem_card.kicad_pcb')
SVG = os.path.join(HERE, 'silkscreen-art.svg')
FLAT = os.path.join(HERE, 'build', 'art_paths.svg')
CARD_ORIGIN = (74.094, 46.213)   # card (0,0) on the board, see pcb_outline.py
MIN_LINE = 0.15                  # typical fab minimum silkscreen line width, mm
MM = pcbnew.FromMM


def subpaths(d):
    """Flatten SVG path data (M L H V Q Z, absolute and relative) into closed point lists."""
    toks = re.findall(r'[MmLlHhVvQqZz]|-?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?', d)
    i, cmd = 0, None
    x = y = sx = sy = 0.0
    cur, out = [], []

    def num():
        nonlocal i
        v = float(toks[i])
        i += 1
        return v

    while i < len(toks):
        if re.match(r'[A-Za-z]', toks[i]):
            cmd = toks[i]
            i += 1
            if cmd in 'Zz':
                if len(cur) > 2:
                    out.append(cur)
                cur = []
                x, y = sx, sy
                continue
        rel = cmd.islower()
        c = cmd.upper()
        if c == 'M':
            dx, dy = num(), num()
            x, y = (x + dx, y + dy) if rel else (dx, dy)
            if len(cur) > 2:
                out.append(cur)
            cur = [(x, y)]
            sx, sy = x, y
            cmd = 'l' if rel else 'L'  # further pairs are line-tos
        elif c == 'L':
            dx, dy = num(), num()
            x, y = (x + dx, y + dy) if rel else (dx, dy)
            cur.append((x, y))
        elif c == 'H':
            v = num()
            x = x + v if rel else v
            cur.append((x, y))
        elif c == 'V':
            v = num()
            y = y + v if rel else v
            cur.append((x, y))
        elif c == 'Q':
            cx, cy, ex, ey = num(), num(), num(), num()
            if rel:
                cx, cy, ex, ey = x + cx, y + cy, x + ex, y + ey
            for k in range(1, 7):
                t = k / 6
                cur.append(((1 - t) ** 2 * x + 2 * (1 - t) * t * cx + t * t * ex,
                            (1 - t) ** 2 * y + 2 * (1 - t) * t * cy + t * t * ey))
            x, y = ex, ey
        else:
            raise ValueError(f'unsupported path command {cmd}')
    if len(cur) > 2:
        out.append(cur)
    return out


def art_geometry():
    subprocess.run(['inkscape', SVG, '--export-text-to-path', '--export-plain-svg',
                    f'--export-filename={FLAT}'], check=True, capture_output=True)
    s = open(FLAT).read()
    if 'transform=' in s:
        sys.exit('art has SVG transforms; apply them in Inkscape (Path > Object to Path) first')
    shapes = []
    for d in re.findall(r'\sd="([^"]*)"', s):
        g = None
        for ring in subpaths(d):  # even-odd fill: holes in letters cancel out
            p = Polygon(ring).buffer(0)
            g = p if g is None else g.symmetric_difference(p)
        if g is not None:
            shapes.append(g)
    return unary_union(shapes)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--side', choices=('front', 'back'), default='front')
    ap.add_argument('--x', type=float, default=62.41, help='art centre, card coords (mm)')
    ap.add_argument('--y', type=float, default=73.3)
    ap.add_argument('--scale', type=float, default=1.82)
    ap.add_argument('--check', action='store_true', help='only report size and thin features')
    a = ap.parse_args()

    g = art_geometry()
    minx, miny, maxx, maxy = g.bounds
    w, h = (maxx - minx) * a.scale, (maxy - miny) * a.scale
    thin = g.area - g.buffer(-MIN_LINE / 2 / a.scale).buffer(MIN_LINE / 2 / a.scale).area
    print(f'art {w:.1f} x {h:.1f} mm at scale {a.scale}; {thin / g.area * 100:.1f}% of its area '
          f'is in features thinner than {MIN_LINE} mm')
    if a.check:
        return

    cx, cy = (minx + maxx) / 2, (miny + maxy) / 2
    ox, oy = CARD_ORIGIN[0] + a.x, CARD_ORIGIN[1] + a.y

    sx = -1 if a.side == 'back' else 1  # mirror X on the back so it reads from that side
    layer = pcbnew.B_SilkS if a.side == 'back' else pcbnew.F_SilkS

    def to_board(px, py):
        return pcbnew.VECTOR2I(MM(ox + sx * (px - cx) * a.scale), MM(oy + (py - cy) * a.scale))

    b = pcbnew.LoadBoard(PCB)
    removed = []
    for grp in list(b.Groups()):
        if grp.GetName() == 'back-art':
            for item in list(grp.GetItems()):
                b.Remove(item)
                removed.append(item)
            b.Remove(grp)
            removed.append(grp)
    grp = pcbnew.PCB_GROUP(b)
    grp.SetName('back-art')
    b.Add(grp)
    polys = getattr(g, 'geoms', [g])
    for p in polys:
        sps = pcbnew.SHAPE_POLY_SET()
        sps.NewOutline()
        for px, py in list(p.exterior.coords)[:-1]:
            v = to_board(px, py)
            sps.Append(v.x, v.y)
        for k, hole in enumerate(p.interiors):
            sps.NewHole()
            for px, py in list(hole.coords)[:-1]:
                v = to_board(px, py)
                sps.Append(v.x, v.y, 0, k)
        shp = pcbnew.PCB_SHAPE(b)
        shp.SetShape(pcbnew.SHAPE_T_POLY)
        shp.SetPolyShape(sps)
        shp.SetFilled(True)
        shp.SetWidth(0)
        shp.SetLayer(layer)
        b.Add(shp)
        grp.AddItem(shp)
    pcbnew.SaveBoard(PCB, b)
    print(f'placed {len(polys)} polygons on {pcbnew.LayerName(layer)}, centred at card ({a.x}, {a.y})')
    sys.stdout.flush()
    os._exit(0)  # skip SWIG teardown of removed items


if __name__ == '__main__':
    main()
