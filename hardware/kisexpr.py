"""Tiny S-expression reader/writer for KiCad files, plus library-symbol helpers."""
import copy, re

SYMDIR = '/usr/share/kicad/symbols'


def parse(text):
    toks = re.findall(r'\(|\)|"(?:[^"\\]|\\.)*"|[^\s()"]+', text)
    stack = [[]]
    for t in toks:
        if t == '(':
            stack.append([])
        elif t == ')':
            l = stack.pop()
            stack[-1].append(l)
        else:
            stack[-1].append(t)
    return stack[0]


def dump(x, ind=0):
    if not isinstance(x, list):
        return x
    if not any(isinstance(e, list) for e in x):
        return '(' + ' '.join(x) + ')'
    head = []
    i = 0
    while i < len(x) and not isinstance(x[i], list):
        head.append(x[i]); i += 1
    pad = '\t' * (ind + 1)
    lines = ['(' + ' '.join(head)]
    for e in x[i:]:
        lines.append(pad + dump(e, ind + 1))
    return '\n'.join(lines) + '\n' + '\t' * ind + ')'


def q(s):
    return '"' + str(s).replace('\\', '\\\\').replace('"', '\\"').replace('\n', '\\n') + '"'


def unq(s):
    return s[1:-1].replace('\\"', '"').replace('\\\\', '\\') if s.startswith('"') else s


def child(node, key):
    return next((e for e in node if isinstance(e, list) and e and e[0] == key), None)


def children(node, key):
    return [e for e in node if isinstance(e, list) and e and e[0] == key]


_cache = {}


def lib_symbols(lib):
    if lib not in _cache:
        tree = parse(open(f'{SYMDIR}/{lib}.kicad_sym').read())[0]
        _cache[lib] = {unq(e[1]): e for e in children(tree, 'symbol')}
    return _cache[lib]


def flat_symbol(lib, name, syms=None):
    """Return the symbol with any (extends ...) resolved, still named `name`."""
    syms = syms or lib_symbols(lib)
    node = copy.deepcopy(syms[name])
    ext = child(node, 'extends')
    if not ext:
        return node
    pname = unq(ext[1])
    parent = flat_symbol(lib, pname, syms)
    props = children(node, 'property')
    out = ['symbol', q(name)]
    for e in parent[2:]:
        if isinstance(e, list) and e[0] == 'property':
            continue
        if isinstance(e, list) and e[0] == 'symbol':
            e = copy.deepcopy(e)
            e[1] = q(unq(e[1]).replace(pname, name, 1))
        out.append(e)
    idx = next(i for i, e in enumerate(out) if isinstance(e, list) and e[0] == 'symbol')
    out[idx:idx] = props
    return out


def pins_of(node):
    out = []
    for sub in children(node, 'symbol'):
        unit = int(re.match(r'.*_(\d+)_(\d+)$', unq(sub[1])).group(1))
        for p in children(sub, 'pin'):
            at = child(p, 'at')
            hide = any(e == 'hide' or (isinstance(e, list) and e[:2] == ['hide', 'yes']) for e in p)
            out.append(dict(unit=unit, x=float(at[1]), y=float(at[2]), ang=int(float(at[3])),
                            name=unq(child(p, 'name')[1]), num=unq(child(p, 'number')[1]),
                            type=p[1], hidden=hide))
    return out
