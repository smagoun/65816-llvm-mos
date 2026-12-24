#!/usr/bin/env python3
"""asmfuzz.py SEED COUNT [CONFIGS] [WORKERS] - random inline asm with "a", "x", "y", "r" and "m" operands, against values worked out here."""
import random, sys
from concurrent.futures import ThreadPoolExecutor
import iigs
CFG = {'O0': ['-O0'], 'O1': ['-O1'], 'O2': ['-O2'], 'Os': ['-Os'], 'O2basic': ['-O2', '-mllvm', '-regalloc=basic']}
M = 0xffff
OPS = {'clc\\n adc': lambda a, b: a + b & M, 'sec\\n sbc': lambda a, b: a - b & M, 'eor': lambda a, b: a ^ b, 'ora': lambda a, b: a | b, 'and': lambda a, b: a & b}

def fn(r, n):
    """One function: its source, its arguments and what it returns."""
    env, name = {}, f'f{n}'                       # C lvalue -> value
    args = [r.randrange(65536) for _ in range(4)]
    body = []
    for i, a in enumerate(args):
        env[f'p{i}'] = a
    loc = r.randrange(1, 5)
    for i in range(loc):
        v = r.randrange(65536); env[f'l{i}'] = v ^ args[0]
        body.append(f'unsigned l{i} = {v}u ^ p0;')
    vals = [r.randrange(65536) for _ in range(4)]
    body.append('unsigned a[4]; unsigned *h = heap; s.u = p1; s.v = p2; g = p3;')
    env.update({'s.u': args[1], 's.v': args[2], 'g': args[3]})
    for i, v in enumerate(vals):
        env[f'a[i{i}]'] = v ^ args[1]; env[f'h[i{i}]'] = v ^ args[2]
        body.append(f'a[i{i}] = {v}u ^ p1; h[i{i}] = {v}u ^ p2;')
    names = list(env)
    for _ in range(r.randrange(1, 5)):
        k = r.randrange(1, 6)
        src = [r.choice(names) for _ in range(k)]
        out = r.choice([x for x in names if x not in src] or names)
        cons, code, used = [], [], set()
        first = r.random() < .5                   # is the first value in A already?
        okind = r.choice(['=m', '=&r', '=a', '+m'])
        acc, kinds, pairs = None, [], (okind[1:] == 'm')
        for j, x in enumerate(src):
            kind = 'a' if j == 0 and first else r.choice('mmmrrxy')
            if kind in 'xy' and kind in used: kind = 'm'
            if kind == 'm' and pairs == 5: kind = 'r'
            pairs += kind == 'm'; used.add(kind); kinds.append(kind); cons.append(f'"{kind}"({x})')
        # X and Y go through scratch words, first of all so that A is free
        pre, scratch = '', []
        for j, kind in enumerate(kinds):
            if kind in 'xy': pre += f'st{kind} tmp{kind}\\n '
        for j, (x, kind) in enumerate(zip(src, kinds), 1):
            ref = f'tmp{kind}' if kind in 'xy' else f'%{j}'
            if j == 1:
                if kind != 'a': code.append(f'lda {ref}')
                acc = env[x]
            else:
                op = r.choice(list(OPS)); acc = OPS[op](acc, env[x]); code.append(f'{op} {ref}')
        if okind == '+m':
            code.append('clc\\n adc %0'); acc = acc + env[out] & M
        if okind != '=a': code.append('sta %0')
        clob = ['"memory"'] * (r.random() < .3)
        if okind != '=a' and not first: clob.append('"a"')
        # An input register that is also an output has to be a "0" operand.
        text = pre + '\\n '.join(code)
        body.append(f'__asm__ volatile("{text}" : "{okind}"({out}) : {", ".join(cons)}{" : " + ", ".join(clob) if clob else ""});')
        env[out] = acc
        if r.random() < .3:
            body.append(f'g = touch(g);'); env['g'] = env['g'] + 1 & M
    ret = 0
    mix = []
    for x in names:
        ret = (ret * 3 ^ env[x]) & M; mix.append(f'r = r * 3 ^ {x};')
    src = f'N unsigned {name}(unsigned p0, unsigned p1, unsigned p2, unsigned p3, int i0, int i1, int i2, int i3) {{\n  ' + '\n  '.join(body) + '\n  unsigned r = 0; ' + ' '.join(mix) + ' return r; }\n'
    return src, f'{name}({", ".join(f"{a}u" for a in args)}, 0, 1, 2, 3)', ret

def program(seed):
    r = random.Random(seed)
    fs = [fn(r, i) for i in range(3)]
    return ('#include <stdio.h>\n#include <stdlib.h>\n#define N __attribute__((noinline))\nunsigned g, tmpx, tmpy, *heap; struct { int pad; unsigned u, v; } s;\n'
            'N unsigned touch(unsigned x) { return x + 1; }\n' + ''.join(f[0] for f in fs) +
            'int main(void) { unsigned v; int bad = 0; heap = malloc(8);\n' +
            ''.join(f'  v = {c}; if (v != {want}u) {{ printf("f{i} %u want {want}\\n", v); bad = 1; }}\n' for i, (_, c, want) in enumerate(fs)) +
            '  if (!bad) printf("OK\\n"); return bad; }\n')

def one(job):
    seed, cfg = job
    p = f'{iigs.S}/w/asm{seed}_{cfg}'
    open(p + '.c', 'w').write(program(seed))
    rc, text = iigs.compile(p + '.c', p + '.o', CFG[cfg] + ['-w'])
    if rc: return seed, cfg, 'COMPILE', next((l for l in text.splitlines() if 'rror' in l), text)[:150]
    rc, text = iigs.link([p + '.o'], p)
    if rc: return seed, cfg, 'LINK', text[:150]
    rc, text, _ = iigs.run(p, 10)
    iigs.clean(p)
    return seed, cfg, 'ok' if rc == 0 and text.strip() == 'OK' else 'WRONG', text.strip()[:150]

if __name__ == '__main__':
    seed, count = int(sys.argv[1]), int(sys.argv[2])
    cfgs = (sys.argv[3] if len(sys.argv) > 3 else 'O0,O1,O2,Os,O2basic').split(',')
    with ThreadPoolExecutor(int(sys.argv[4]) if len(sys.argv) > 4 else 4) as pool:
        res = list(pool.map(one, [(s, c) for s in range(seed, seed + count) for c in cfgs]))
    for x in res:
        if x[2] != 'ok': print(*x)
    print(f'{len(res)} builds of 3 functions, {sum(x[2] != "ok" for x in res)} bad')
