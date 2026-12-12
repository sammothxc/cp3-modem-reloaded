#!/usr/bin/env python3
"""Check that core 1's code never touches flash.

Core 0 erases a flash sector when settings are saved (AT&W). XIP is off during
the erase, so core 1 must run entirely from RAM. Starting at core1_main, this
follows every call/branch in the disassembly and fails if any reachable code,
or any literal-pool address it loads, lies in flash (0x10000000-0x11ffffff).
Usage: check_ram_only.py build/p3modem.elf
"""
import re, subprocess, sys

elf = sys.argv[1]
OBJDUMP = sys.argv[2] if len(sys.argv) > 2 else 'arm-none-eabi-objdump'
dis = subprocess.run([OBJDUMP, '-d', '--no-show-raw-insn', elf], capture_output=True, text=True,
                     check=True).stdout

funcs = {}   # name -> (addr, [lines])
cur = None
for line in dis.splitlines():
    m = re.match(r'^([0-9a-f]{8}) <(.+)>:$', line)
    if m:
        cur = m.group(2)
        funcs[cur] = (int(m.group(1), 16), [])
    elif cur and line.strip():
        funcs[cur][1].append(line)
by_addr = {a: n for n, (a, _) in funcs.items()}

def in_flash(a):
    return 0x10000000 <= a < 0x12000000

root = next(n for n in funcs if n == 'core1_main' or n.endswith('core1_main'))
todo, seen, bad = [root], set(), []
while todo:
    f = todo.pop()
    if f in seen:
        continue
    seen.add(f)
    addr, lines = funcs[f]
    if in_flash(addr):
        bad.append(f'{f} is in flash ({addr:#x})')
        continue
    for l in lines:
        m = re.search(r'\s(bl|blx|b\.w|b|bx)\s+([0-9a-f]+) <([^>+]+)', l)
        if m:
            tgt = int(m.group(2), 16)
            if in_flash(tgt):
                bad.append(f'{f}: branch to flash: {l.strip()}')
            elif m.group(3) != f and m.group(3) in funcs:
                todo.append(m.group(3))
        m = re.search(r'\.word\s+0x([0-9a-f]{8})', l)
        if m and in_flash(int(m.group(1), 16)):
            bad.append(f'{f}: literal flash address: {l.strip()}')

print('core 1 reachable functions:', ', '.join(sorted(seen)))
if bad:
    print('FLASH ACCESS FROM CORE 1:')
    print('\n'.join('  ' + b for b in bad))
    sys.exit(1)
print('OK: core 1 code is RAM-only')
