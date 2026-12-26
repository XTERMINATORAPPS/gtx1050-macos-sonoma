#!/usr/bin/env python3
# check.py <nvrm-accel.o> <tables.json.gz> [other objects of the same kext]: refuses the accelerator unless every function table in it matches the tables
# read from macOS 14.8.2 (23J126) and every outside name it uses is one that macOS lets a kext use. kmutil does not check this.
import gzip, json, re, struct, sys

def method(n):   # a method's name without its class, so Apple's version and an override compare equal
    m = re.match(r'__ZN(K?)(\d+)', n)
    return m[1] + n[m.end() + int(m[2]):] if m else n

def plain(n):    # ... and without the parameter types
    m = re.match(r'K?(\d+)', method(n))
    return method(n)[m.end():m.end() + int(m[1])] if m else n

def symbols(path):
    b = open(path, 'rb').read()
    p = 32
    for _ in range(struct.unpack_from('<I', b, 16)[0]):
        c, s = struct.unpack_from('<2I', b, p)
        if c == 2:
            o, n, st, _ = struct.unpack_from('<4I', b, p + 8)
            for i in range(n):
                x, t, _, _, v = struct.unpack_from('<IBBHQ', b, o + 16 * i)
                if not t & 0xe0: yield b[st + x:b.index(b'\0', st + x)].decode(), t, v
        p += s

def main(path, tables, others):
    want = json.load(gzip.open(tables, 'rt'))
    b = open(path, 'rb').read()
    if struct.unpack_from('<I', b)[0] != 0xfeedfacf: sys.exit('   not a 64-bit object')
    p, sects, st = 32, [], None
    for _ in range(struct.unpack_from('<I', b, 16)[0]):
        c, s = struct.unpack_from('<2I', b, p)
        if c == 2: st = struct.unpack_from('<4I', b, p + 8)
        if c == 0x19:
            for i in range(struct.unpack_from('<I', b, p + 64)[0]):
                sects.append(struct.unpack_from('<2Q4I', b, p + 72 + 80 * i + 32))
        p += s
    S = []
    for i in range(st[1]):
        x, t, _, _, v = struct.unpack_from('<IBBHQ', b, st[0] + 16 * i)
        S.append((b[st[2] + x:b.index(b'\0', st[2] + x)].decode(), t, v))
    here = {v: n for n, t, v in S if t & 0xe == 0xe and not t & 0xe0}
    rel = {}
    for ad, sz, off, al, ro, nr in sects:
        for i in range(nr):
            a, x = struct.unpack_from('<iI', b, ro + 8 * i)
            if (x >> 25) & 3 == 3 and (x >> 28) & 15 == 0:
                rel[ad + a] = S[x & 0xffffff][0] if (x >> 27) & 1 else here.get(struct.unpack_from('<Q', b, off + a)[0], '?')
    where = {n: v for n, t, v in S if t & 0xe == 0xe}
    wrong, slots = [], 0
    for cls, table in want['tables'].items():
        a = where.get('__ZTV%d%s' % (len(cls), cls))
        if a is None: wrong.append('%s: no table' % cls); continue
        a += 16
        for i, names in enumerate(table):
            got = rel.get(a + 8 * i); slots += 1
            if got is None: wrong.append('%s: ends at %d of %d' % (cls, i, len(table))); break
            if got not in names and plain(got) not in [plain(n) for n in names]:
                wrong.append('%s slot %d: %s instead of %s' % (cls, i, got, names[0]))
        else:
            if a + 8 * len(table) in rel: wrong.append('%s: more than %d entries' % (cls, len(table)))
    ok = set(want['names'])
    every = list(symbols(path)) + [x for o in others for x in symbols(o)]
    own = {n for n, t, v in every if t & 0xe}
    outside = sorted({n for n, t, v in every if t & 0xe == 0 and v == 0} - own)
    # IOPCIFamily's own; linked in by the compiler's kext support code
    skip = ('___cxa_atexit', '___dso_handle')
    missing = [n for n in outside if n not in ok and n not in skip and not n.startswith(('__ZN11IOPCIDevice', '__ZNK11IOPCIDevice', '__ZTV11IOPCIDevice'))]
    for x in wrong[:12]: print('   table ' + x)
    for x in missing[:12]: print('   not available: ' + x)
    if wrong or missing: sys.exit('   %d wrong entries, %d missing names' % (len(wrong), len(missing)))
    print('   %d tables, %d entries and %d outside names match your macOS' % (len(want['tables']), slots, len(outside)))

main(sys.argv[1], sys.argv[2], sys.argv[3:])
