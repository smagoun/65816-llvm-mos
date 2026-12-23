#!/usr/bin/env python3
"""runRepros.py [CONFIG,...] - build and run repro/*.c under iix. A repro passes when it prints PASS and exits 0."""
import glob, os, re, sys
from concurrent.futures import ThreadPoolExecutor
import iigs
HERE = os.path.dirname(os.path.abspath(__file__))
CFG = {'O0': ['-O0'], 'O1': ['-O1'], 'O2': ['-O2'], 'Os': ['-Os'], 'O2basic': ['-O2', '-mllvm', '-regalloc=basic']}

def one(job):
    src, cfg = job
    out = f'{iigs.S}/w/repro_{os.path.basename(src)[:-2]}_{cfg}'
    rc, text = iigs.compile(src, out + '.o', CFG[cfg])
    if rc:
        why = re.search(r'ran out of registers|copyPhysReg unhandled|error: .*', text)
        return 'COMPILE', why.group(0)[:90] if why else str(rc)
    rc, text = iigs.link([out + '.o'], out)
    if rc:
        why = re.search(r'undefined.*?symbol.*|undefined.*', text)
        return 'LINK', (why.group(0) if why else text)[:90]
    rc, text, _ = iigs.run(out, 6)
    iigs.clean(out)
    if 'Unable to find executable' in text:
        return 'NORUN', text.strip()
    if rc == 'timeout':
        return 'HANG', ''
    return ('ok' if rc == 0 and text.startswith('PASS') else 'WRONG'), text.strip()[:170]

if __name__ == '__main__':
    cfgs = (sys.argv[1] if len(sys.argv) > 1 else 'O0,O1,O2,Os,O2basic').split(',')
    srcs = sorted(glob.glob(HERE + '/repro/*.c'))
    jobs = [(s, c) for s in srcs for c in cfgs]
    with ThreadPoolExecutor(3) as pool:
        res = dict(zip(jobs, pool.map(one, jobs)))
    print(f'{"":28}' + ''.join(f'{c:9}' for c in cfgs))
    for s in srcs:
        print(f'{os.path.basename(s)[:-2]:28}' + ''.join(f'{res[s, c][0]:9}' for c in cfgs))
    print()
    for s in srcs:
        for c in cfgs:
            if res[s, c][0] != 'ok':
                print(os.path.basename(s)[:2], c, *res[s, c])
