#!/usr/bin/env python3
"""Link random objects with link816 and check where everything went.

Every symbol must have the alignment it asked for, no two may overlap, and the
output must hold the symbol's own bytes at the address the map gives.

usage: linkfuzz.py SEED COUNT WORKERS      e.g. linkfuzz.py 1 200 4
"""
import json, os, random, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

ROOT = os.environ.get('W65_TC') or os.path.join(os.path.dirname(os.path.abspath(__file__)), '../..')
CLANG = ROOT + '/tools/llvm-mos-build/bin/clang'


def one(seed):
    r = random.Random(seed)
    multi = r.random() < .5
    syms = {}       # name -> (kind, id, size, align)
    ident = 0x1101
    files = []
    for o in range(r.randint(2, 5)):
        lines = []
        for _ in range(r.randint(2, 7)):
            ident += 1
            kind = r.choice(['data', 'rodata', 'bss', 'text', 'text'] + (['pin', 'far', 'farbss'] if multi else []))
            al = r.choice((1, 1, 2, 4, 16, 64, 256))
            n = r.choice((1, 3, 7, 20, 101))
            name = f'{kind}_{ident:x}'
            at = f'aligned({al})'
            if kind in ('text', 'pin'):
                sec = f', section(".text.seg{r.randint(1, 3)}")' if kind == 'pin' else ''
                lines.append(f'__attribute__((used, noinline, {at}{sec})) int {name}(void) {{ return {ident}; }}')
                n = 2
            else:
                sec = {'far': ', section(".data.far")', 'farbss': ', section(".bss.far")'}.get(kind, '')
                init = '' if 'bss' in kind else f' = {{{{{ident}}}, 1}}'
                const = 'const ' if kind == 'rodata' else ''
                # Packed, with an odd size, so that nothing is aligned by luck.
                lines.append(f'{const}__attribute__((used, {at}{sec})) struct {{ int v[{n}]; char odd; }} '
                             f'__attribute__((packed)) {name}{init};')
                n = 2 * n + 1
            syms[name] = (kind, ident, n, al)
        files.append('\n'.join(lines) + '\n')
    with tempfile.TemporaryDirectory() as d:
        objs = []
        for i, text in enumerate(files):
            with open(f'{d}/{i}.c', 'w') as f:
                f.write(text)
            c = subprocess.run([CLANG, '--target=w65816', '-O1', '-w', '-ffunction-sections',
                                *(['-fdata-sections'] if r.random() < .5 else []),
                                '-c', f'{d}/{i}.c', '-o', f'{d}/{i}.o'], capture_output=True, text=True)
            if c.returncode:
                return seed, ['compile: ' + c.stderr[:300]]
            objs.append(f'{d}/{i}.o')
        tb = r.choice((0, 0x1000, 0x1003))
        cmd = [ROOT + '/tools/link816', '-o', d + '/o.bin', '--text-base', hex(tb), '--no-gc-sections',
               '--map', d + '/o.map']
        if multi:
            cmd += ['--segment-cap', '0x1000', '--manifest', d + '/o.json']
        if r.random() < .3:
            cmd += ['--rodata-base', hex(r.randrange(0x3000, 0x6000))]
        if r.random() < .3:
            cmd += ['--bss-base', hex(r.randrange(0x7000, 0x9000))]
        l = subprocess.run(cmd + objs, capture_output=True, text=True)
        if l.returncode:
            return seed, ['link: ' + l.stderr[:300]]
        images = [(tb, open(d + '/o.bin', 'rb').read())]
        if multi:
            for k, s in enumerate(json.load(open(d + '/o.json'))['segments'][1:], 2):
                images.append((int(s['base'], 16), open(f'{d}/o.seg{k}.bin', 'rb').read()))
        addr = {}
        for line in open(d + '/o.map'):
            p = line.split(' = ')
            if len(p) == 2:
                addr[p[0]] = int(p[1], 16)
    bad, spans = [], []
    for name, (kind, ident, n, al) in syms.items():
        a = addr.get(name)
        if a is None:
            bad.append(f'{name} is not in the map'); continue
        if a % al:
            bad.append(f'{name} at {a:#x} is not aligned to {al}')
        spans.append((a, a + n, name))
        if kind == 'bss':
            if not addr['__bss_start'] <= a < a + n <= addr['__bss_end']:
                bad.append(f'{name} at {a:#x} is outside bss')
            continue
        img = next((im[a - b:] for b, im in images if b <= a < b + len(im)), b'')
        want = b'\0\0' if kind == 'farbss' else ident.to_bytes(2, 'little')
        if kind in ('text', 'pin'):
            ok = b'\xa9' + want in img[:8]      # lda #ident
        else:
            ok = img[:2] == want
        if not ok:
            bad.append(f'{name} at {a:#x} holds {img[:8].hex()}')
    spans.sort()
    bad += [f'{x[2]} and {y[2]} overlap' for x, y in zip(spans, spans[1:]) if x[1] > y[0]]
    return seed, bad


if __name__ == '__main__':
    s, n, w = map(int, sys.argv[1:4])
    failed = 0
    with ThreadPoolExecutor(w) as e:
        for seed, bad in e.map(one, range(s, s + n)):
            if bad:
                failed += 1
                print(seed, bad[:4], flush=True)
    print(f'{n} links, {failed} wrong')
    sys.exit(failed != 0)
