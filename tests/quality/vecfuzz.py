#!/usr/bin/env python3
"""Random operations on GCC vectors, checked against the host compiler.

usage: vecfuzz.py SEED COUNT CFGS WORKERS      e.g. vecfuzz.py 1 40 O0,O1,O2,Os 4
"""
import os, random, re, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import iigs

TYPES = {'c': ('signed char', 8, 1), 'uc': ('unsigned char', 8, 0),
         's': ('short', 16, 1), 'us': ('unsigned short', 16, 0),
         'i': ('int32_t', 32, 1), 'ui': ('uint32_t', 32, 0)}
FUNCS = 12


def gen(seed):
    r = random.Random(seed)
    out = ['#include <stdio.h>', '#include <stdint.h>', '#define N __attribute__((noinline))']
    body = []
    for k in range(FUNCS):
        name, bits, sg = TYPES[r.choice(list(TYPES))]
        n = r.choice((2, 4, 8))
        out.append(f'typedef {name} V{k} __attribute__((vector_size({n * bits // 8})));')
        top = (1 << (bits - 1)) - 1

        def const(vals):
            return f'((V{k}){{' + ','.join(str(v) for v in vals) + '})'
        pows = [1 << i for i in range(bits - 1)]
        small = [v for v in range(1, 100)] + ([-v for v in range(1, 100)] if sg else [])
        negs = pows + ([-p for p in pows] if sg else [])
        div = lambda: const([r.choice(r.choice((pows, pows[:3], negs, small))) for _ in range(n)])
        splat = lambda: const([r.choice(negs + small)] * n)
        sh = lambda: const([r.randrange(bits) for _ in range(n)])
        cmpop = lambda: r.choice(('<', '<=', '>', '>=', '==', '!='))
        e = r.choice((
            lambda: f'*a / {div()}', lambda: f'*a % {div()}', lambda: f'*a / {div()}',
            lambda: f'*a % {div()}', lambda: f'*a / {splat()}', lambda: f'*a % {splat()}',
            lambda: f'*a * {div()} + *b', lambda: f'(*a >> {sh()}) ^ *b', lambda: f'*a << {sh()}',
            lambda: f'(V{k})(*a {cmpop()} *b) & *a', lambda: f'(V{k})(*a {cmpop()} {div()})',
            lambda: f'((V{k})(*a {cmpop()} *b) & *a) | (~(V{k})(*a {cmpop()} *b) & *b)',
            lambda: f'(*a - *b) * *a', lambda: f'-*a / {div()}', lambda: f'~*a | *b'))()
        out += [f'#ifndef SKIP{k}', f'N void f{k}(V{k} *r, V{k} *a, V{k} *b) {{ *r = {e}; }}', '#endif']
        for w in 'ab':
            vals = [r.choice((0, 1, 2, top, r.randint(0, top))) * (r.choice((1, -1)) if sg else 1)
                    for _ in range(n)]
            if w == 'b' and r.random() < .5:
                vals[0] = va[0]
            va = vals
            out.append(f'V{k} {w}{k} = {{' + ','.join(str(v) for v in vals) + '};')
        body.append(f'#ifndef SKIP{k}\n{{ V{k} r; int i; f{k}(&r, &a{k}, &b{k}); printf("{k}:"); for (i = 0; i < {n}; i++) '
                    f'printf(" %ld", (long)(int32_t)r[i]); printf("\\n"); }}\n#endif')
    return '\n'.join(out + ['int main(void) {'] + body + ['return 0; }', ''])


def one(job):
    seed, cfgs = job
    p = f'{iigs.S}/w/vf{seed}'
    with open(p + '.c', 'w') as f:
        f.write(src := gen(seed))
    subprocess.run(['/usr/bin/clang', '-O0', '-fwrapv', '-w', p + '.c', '-o', p + '.host'], check=True)
    want = subprocess.run([p + '.host'], capture_output=True, text=True).stdout.strip()
    res = []
    for c in cfgs:
        skip = []
        while True:     # leave out functions that run out of registers (B1)
            rc = iigs.compile(p + '.c', p + c + '.o', ['-' + c, '-fwrapv', '-w'] + [f'-DSKIP{k}' for k in skip])
            more = re.findall(r"ran out of registers during register allocation in function 'f(\d+)'", str(rc[1]))
            if not rc[0] or not set(more) - set(skip):
                break
            skip += more
        if skip:
            res.append((c, 'B1', [src.split(f'void f{k}(')[1].split('= ')[1].split(';')[0] for k in skip]))
        if rc[0]:
            res.append((c, 'compile', str(rc[1])[-150:])); continue
        l = iigs.link([p + c + '.o'], p + c)
        if l[0]:
            res.append((c, 'link', l[1][:80])); continue
        got = iigs.run(p + c, 30)
        lines = [(w, g) for w, g in zip([w for w in want.split('\n') if w.split(':')[0] not in skip],
                                              got[1].strip().split('\n')) if w.strip() != g.strip()]
        if got[0] or lines:
            res.append((c, 'WRONG', got[0], lines[:3]))
        iigs.clean(p + c)
    return seed, res


if __name__ == '__main__':
    s, n, cfgs, w = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3].split(','), int(sys.argv[4])
    bad = b1 = 0
    with ThreadPoolExecutor(w) as e:
        for seed, res in e.map(one, [(i, cfgs) for i in range(s, s + n)]):
            b1 += sum(len(r[2]) for r in res if r[1] == 'B1')
            if any(r[1] != 'B1' for r in res):
                bad += 1
                print(seed, res, flush=True)
    print(f'{n} programs, {FUNCS} vector operations each, at {",".join(cfgs)}: {bad} with a difference; '
          f'{b1} functions left out, out of registers')
