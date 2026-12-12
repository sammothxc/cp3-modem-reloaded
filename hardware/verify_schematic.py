#!/usr/bin/env python3
"""Export the netlist with kicad-cli and check it against expected_netlist.json; run ERC."""
import json, os, subprocess, sys, collections
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
from kisexpr import parse, unq, child, children
SCH = os.path.join(HERE, 'compaq_p3_modem_card.kicad_sch')
OUT = os.path.join(HERE, 'build'); os.makedirs(OUT, exist_ok=True)
net = os.path.join(OUT, 'netlist.net')
subprocess.run(['kicad-cli', 'sch', 'export', 'netlist', '-o', net, SCH], check=True, capture_output=True)
tree = parse(open(net).read())[0]
actual = {}
for n in children(child(tree, 'nets'), 'net'):
    name = unq(child(n, 'name')[1])
    for nd in children(n, 'node'):
        actual[(unq(child(nd, 'ref')[1]), unq(child(nd, 'pin')[1]))] = name
exp = {tuple(k.split(':')): v for k, v in json.load(open(os.path.join(HERE, 'expected_netlist.json'))).items()}
bad = 0
# every expected pin must be in a KiCad net, and expected nets must map 1:1 onto KiCad nets
e2a = collections.defaultdict(set); a2e = collections.defaultdict(set)
for k, en in exp.items():
    an = actual.get(k)
    if an is None or an.startswith('unconnected'):
        print('NOT CONNECTED:', k, 'expected', en); bad += 1; continue
    e2a[en].add(an); a2e[an].add(en)
for en, s in e2a.items():
    if len(s) > 1: print('SPLIT net', en, '->', s); bad += 1
for an, s in a2e.items():
    if len(s) > 1: print('SHORT', an, '<-', s); bad += 1
for k, an in actual.items():
    if k not in exp and not an.startswith('unconnected') and not k[0].startswith('#'):
        print('UNEXPECTED connection', k, an); bad += 1
nets = collections.Counter(actual[k] for k in exp)
singles = [n for n, c in nets.items() if c == 1]
print(f'{len(exp)} pins, {len(e2a)} nets checked; single-pin nets: {singles}')
erc = os.path.join(OUT, 'erc.json')
subprocess.run(['kicad-cli', 'sch', 'erc', '--format', 'json', '--severity-all', '-o', erc, SCH], capture_output=True)
v = [x for s in json.load(open(erc))['sheets'] for x in s['violations']]
for x in v:
    print(f"ERC {x['severity']}: {x['type']}: {x['description']} :: " + '; '.join(i['description'] for i in x['items']))
print('NETLIST', 'OK' if bad == 0 else f'{bad} PROBLEMS', '| ERC', len(v), 'violations')
sys.exit(1 if bad else 0)
