#!/usr/bin/env python3
"""Snap every footprint except the edge fingers (J1) so its pin 1 lies on the 0.635 mm routing
grid (moves of at most 0.32 mm). Pins on 2.54 mm pitch then all land on the grid, which lets the
router pass one track between adjacent pins."""
import os
import sys

import pcbnew

HERE = os.path.dirname(os.path.abspath(__file__))
PCB = os.path.join(HERE, 'compaq_p3_modem_card.kicad_pcb')
G = pcbnew.FromMM(0.635)

b = pcbnew.LoadBoard(PCB)
for fp in b.GetFootprints():
    if fp.GetReference() == 'J1' or fp.GetReference().startswith('H'):  # fingers fixed by the tab; holes by the edges
        continue
    p1 = sorted(fp.Pads(), key=lambda p: (len(p.GetNumber()), p.GetNumber()))[0].GetPosition()
    dx = round(p1.x / G) * G - p1.x
    dy = round(p1.y / G) * G - p1.y
    if dx or dy:
        fp.Move(pcbnew.VECTOR2I(dx, dy))
        print(f'{fp.GetReference():4} moved {pcbnew.ToMM(dx):+.3f} {pcbnew.ToMM(dy):+.3f} mm')
pcbnew.SaveBoard(PCB, b)
sys.stdout.flush()
os._exit(0)
