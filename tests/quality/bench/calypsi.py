#!/usr/bin/env python3
"""calypsi.py [speed|coremark|size [WORKERS [-v]]] - this compiler against Calypsi's cc65816.

speed  the programs in benchmarks/, timed to the cycle in MAME (1.023 MHz)
coremark  one iteration of CoreMark, timed the same way
size   bytes of code and constants: benchmarks/, compare/, CoreMark, Lua

Each compiler runs in two modes. "near" is 16-bit pointers into the data bank:
-mllvm -w65816-dbr-safe-ptrs here, the small data model for Calypsi. "far" is
24-bit pointers: the default here, the large data model for Calypsi. Both use
-O2 / -O 2 --speed. CALYPSI is the directory with cc65816 (default: the PATH).
"""
import glob, math, os, re, struct, sys
from concurrent.futures import ThreadPoolExecutor
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path[:0] = [HERE + '/..', HERE + '/../mame']; sys.dont_write_bytecode = True
import iigs
from mrun import run
ROOT, W = iigs.T, iigs.S + '/w/cal_'
CAL = os.environ.get('CALYPSI', ''); CAL += '/' if CAL else ''
HZ = 1.023                                         # as in the older scripts
OURS = {'near': ['-O2', '-mllvm', '-w65816-dbr-safe-ptrs'], 'far': ['-O2']}
CALY = {'near': ['--code-model=small', '--data-model=small'], 'far': ['--code-model=large', '--data-model=large']}
CLIB = {'near': 'clib-sc-sd-double64.a', 'far': 'clib-lc-ld-double64.a'}
PUBLISHED = 'dotProduct bsearch sumOfSquares bubbleSort strLen djb2Hash popcount strcpy memcmp fib'.split()
# name: declarations, call, what to compare between the compilers (default: the call)
B = {
 'sumOfSquares': ('unsigned long sumOfSquares(unsigned short);', 'sumOfSquares(50)'),
 'fib': ('unsigned short fib(unsigned short);', 'fib(10)'),
 'strcpy': ('char *mystrcpy(char *, const char *); static char dst[16];', 'mystrcpy(dst, "hello world!")', 'dst[0] * 256 + dst[11] + dst[12]'),
 'memcmp': ('int mymemcmp(const void *, const void *, unsigned);', 'mymemcmp("hello", "hello", 5)'),
 'bsearch': ('int bsearch(const int *, int, int); static const int arr[] = {1,2,3,4,5,6,7,8};', 'bsearch(arr, 8, 5)'),
 'dotProduct': ('long dotProduct(const short *, const short *, unsigned); static const short va[] = {1,2,3,4}; static const short vb[] = {5,6,7,8};', 'dotProduct(va, vb, 4)'),
 'popcount': ('int popcount(unsigned long);', 'popcount(0x12345678UL)'),
 'bubbleSort': ('void bubbleSort(short *, unsigned short); static short bs[16] = {7,3,1,9,4,5,8,2,6,0,15,11,13,10,14,12};', '(bubbleSort(bs, 16), 0)', 'bs[0] + bs[5] * 16 + bs[15] * 256'),
 'strLen': ('unsigned short strLen(const char *);', 'strLen("The quick brown fox jumps over the lazy dog!")'),
 'djb2Hash': ('unsigned long djb2Hash(const char *);', 'djb2Hash("hello world")'),
 'crc32': ('unsigned long crc32(const unsigned char *, unsigned);', 'crc32((const unsigned char *)"hello", 5)'),
 'globalArrSum': ('unsigned short globalArrSum(unsigned short);', 'globalArrSum(50)'),
 'globalArrFill': ('void globalArrFill(unsigned short); extern unsigned short globalArrF[100];', '(globalArrFill(50), 0)', 'globalArrF[0] + globalArrF[49]'),
 'globalArr8Sum': ('unsigned short globalArr8Sum(unsigned short);', 'globalArr8Sum(50)'),
 'mandelbrot': ('unsigned long mandTile(void);', 'mandTile()'),
 'particles': ('unsigned long particleStep(void);', 'particleStep()'),
 'dadd': ('double dadd(double, double); volatile double da = 1.5, db = 2.25;', '0', 'dadd(da, db)'),
 'dmul': ('double dmul(double, double); volatile double da = 1.5, db = 2.25;', '0', 'dmul(da, db) * 16'),
 'ddiv': ('double ddiv(double, double); volatile double da = 1.5, db = 2.25;', '0', 'ddiv(da, db) * 65536'),
}
SCM = """(define memories
  '((memory Code (address (#x1000 . #x9FFF)) (section code farcode cdata cfar idata ifar switch data_init_table))
    (memory Bss  (address (#xA000 . #xBFFF)) (section stack data zdata far zfar heap))
    (memory Near (address (#x020000 . #x02FFFF)) (section znear))
    (memory Dp   (address (#x0000 . #x00FF)) (section (registers ztiny)))
    (memory Vec  (address (#xFF00 . #xFFFF)) (section (reset #xFFFC)))
    (block stack (size #x800)) (block heap (size #x100))
    (base-address _DirectPageStart Dp 0) (base-address _NearBaseAddress Near 0)))
"""

def wrapper(name, iters):
    decl, call, *check = B[name]
    if name in ('dadd', 'dmul', 'ddiv'):
        work = f'dsink = {name}(da, db);'
    else:
        work = f'sink = (unsigned long)({call});'
    return f"""#ifdef __CALYPSI__
#define FAR __far
#define TASK __task
#else
#define FAR
#define TASK
#endif
{decl}
volatile unsigned long sink; volatile double dsink;
#define R(a, t) (*(volatile t FAR *)(a))
TASK int main(void) {{
    for (int w = 0; w < {min(iters, 5)}; w++) {work}
    sink = (unsigned long)({check[0] if check else call});    /* near mode has no 32-bit store to another bank */
    R(0x025010, unsigned short) = (unsigned short)sink; R(0x025012, unsigned short) = (unsigned short)(sink >> 16);
    R(0x025000, unsigned short) = 0xa1a1;
    for (int i = 0; i < {iters}; i++) {work}
    R(0x025002, unsigned short) = 0xa2a2;
    for (;;) ;
}}
"""

def must(r, what):
    if r[0]: raise SystemExit(f'{what}: {r[1][:600]}')

def speed(job):
    name, who, mode = job; p = f'{W}{name}_{who}_{mode}'; src = f'{ROOT}/benchmarks/{name}.c'
    iters = {'mandelbrot': 1, 'particles': 4, 'fib': 4, 'bubbleSort': 4}.get(name, 20)
    open(p + '.c', 'w').write(wrapper(name, iters))
    if who == 'ours':
        for s, o in ((p + '.c', p + 'w.o'), (src, p + '.o')): must(iigs.compile(s, o, OURS[mode]), p)
        libs = [f'{ROOT}/runtime/{x}.o' for x in ('crt0', 'libgcc', 'softDouble', 'softFloat', 'libc')]
        must(iigs.sh([ROOT + '/tools/link816', '-o', p + '.raw', '--text-base', '0x1000', libs[0], p + 'w.o', p + '.o', *libs[1:]], 60), p)
        entry, emu = 0x1000, 0
    else:
        for s, o in ((p + '.c', p + 'w.o'), (src, p + '.o')): must(cal(s, o, mode), p)
        open(p + '.scm', 'w').write(SCM)
        must(iigs.sh([CAL + 'ln65816', p + '.scm', p + 'w.o', p + '.o', '-o', p + '.bin', '--output-format', 'raw', '--raw-multiple-memories',
                      '--rtattr', 'exit=simplified', '--list-file', p + '.lst', CLIB[mode]], 60, cwd=iigs.S + '/w'), p)
        entry, emu = int(re.search(r'__program_start = ([0-9a-f]+)', open(p + '.lst').read())[1], 16), 1
    rc, out = run(p + '.raw', 'apple2gs', 60 if name == 'mandelbrot' else 12, [(0x025010, 4)], entry=entry, emulation=emu)
    us, mem = re.search(r'us=([\d.]+)', out), re.search(r'MEM 025010 (\w{8})', out)
    return (float(us[1]) * HZ / iters, mem[1]) if us and mem else (None, out[-200:])

def cal(src, obj, mode, extra=(), small=False):
    return iigs.sh([CAL + 'cc65816', '-O', '2', '--space' if small else '--speed', '--64bit-doubles', *(CALY[mode] if not extra else CALY[mode][1:]), *extra, '--list-file', obj[:-2] + '.lst', '-c', src, '-o', obj], 90)

PORT = r"""
#include "coremark.h"
#include <stdarg.h>
#ifdef __CALYPSI__
#define FAR __far
#else
#define FAR
#endif
#define R(a) (*(volatile unsigned short FAR *)(a))
volatile ee_s32 seed1_volatile = 0, seed2_volatile = 0, seed3_volatile = 0x66, seed4_volatile = ITERATIONS, seed5_volatile = 0;
ee_u32 default_num_contexts = 1;
static unsigned at; static volatile unsigned crc[5];
void start_time(void) { R(0x025000) = 0xa1a1; }
void stop_time(void) { R(0x025002) = 0xa2a2; }
CORE_TICKS get_time(void) { return 1; }
secs_ret time_in_secs(CORE_TICKS t) { return t; }
void portable_init(core_portable *p, int *c, char *v[]) { p->portable_id = 1; }
void portable_fini(core_portable *p) { R(0x025010) = crc[0]; R(0x025012) = crc[1]; R(0x025014) = crc[2]; R(0x025016) = crc[3]; R(0x025018) = crc[4]; R(0x025004) = 0xa2a2; }
int ee_printf(const char *f, ...) {                /* keeps the CRCs, and notes an ERROR */
    va_list ap; va_start(ap, f);
    if (f[0] == '[' && f[4] == 'c') { (void)va_arg(ap, int); unsigned v = va_arg(ap, unsigned); if (at < 4) crc[at++] = v; }
    if (f[0] == '[' && f[4] == 'E') crc[4] = 0xbad;
    va_end(ap); return 0;
}
"""

def coremark(job):
    who, mode = job; d = f'{W}cm_{who}_{mode}'; os.makedirs(d, exist_ok=True)
    head = open(CM + '/core_portme.h').read()
    for a, b in (('HAS_FLOAT      1', 'HAS_FLOAT 0'), ('typedef double             secs_ret', 'typedef ee_u32 secs_ret'), ('HAS_STDIO      1', 'HAS_STDIO 0'), ('HAS_PRINTF     1', 'HAS_PRINTF 0')):
        assert a in head; head = head.replace(a, b)
    open(d + '/core_portme.h', 'w').write(head.replace('#endif /* CORE_PORTME_H */', 'int ee_printf(const char *, ...);\n#endif')); open(d + '/port.c', 'w').write(PORT)
    flags = ['-I' + d, '-I' + CM + '/coremark-src', '-DITERATIONS=1', '-DPERFORMANCE_RUN=1']; objs = []
    # Calypsi 5.19 loses this counter: its 32-bit multiply destroys the register it is in. The loop is setup, not timed.
    text = open(CM + '/coremark-src/core_matrix.c').read(); a = '    ee_u32  i = 0, j = 0;\n    if (seed == 0)'; assert text.count(a) == 1
    open(d + '/core_matrix.c', 'w').write(text.replace(a, a.replace('ee_u32  i = 0, j = 0;', 'volatile ee_u32 i = 0; ee_u32 j = 0;')))
    for s in [f'{d if x == "core_matrix" else CM + "/coremark-src"}/{x}.c' for x in CORE] + [d + '/port.c']:
        o = d + '/' + os.path.basename(s)[:-2] + '.o'; objs.append(o)
        must(iigs.compile(s, o, OURS[mode] + flags) if who == 'ours' else cal(s, o, mode, ['--code-model=large'] + flags), s)
    if who == 'ours':
        must(iigs.sh([ROOT + '/tools/link816', '-o', d + '/p.raw', '--text-base', '0x1000', ROOT + '/runtime/crt0.o', *objs, *[f'{ROOT}/runtime/{x}.o' for x in ('libgcc', 'libc')]], 60), d)
        entry, emu = 0x1000, 0
    else:
        open(d + '/p.scm', 'w').write(SCM)
        # main is __task in the small programs; here it is plain, which is what the library's startup calls.
        must(iigs.sh([CAL + 'ln65816', 'p.scm', *objs, '-o', 'p.bin', '--output-format', 'raw', '--raw-multiple-memories', '--rtattr', 'exit=simplified',
                      '--list-file', 'p.lst', {'near': 'clib-lc-sd-double64.a', 'far': 'clib-lc-ld-double64.a'}[mode]], 60, cwd=d), d)
        entry, emu = int(re.search(r'__program_start = ([0-9a-f]+)', open(d + '/p.lst').read())[1], 16), 1
    rc, out = run(d + '/p.raw', 'apple2gs', 60, [(0x025010, 10)], entry=entry, emulation=emu, done=0x025004)
    us, mem = re.search(r'us=([\d.]+)', out), re.search(r'MEM 025010 (\w+)', out)
    return (float(us[1]) * HZ, mem[1]) if us and mem else (None, out[-300:])

def doCoremark(workers):
    jobs = [(w, m) for m in ('near', 'far') for w in ('ours', 'calypsi')]
    with ThreadPoolExecutor(workers) as ex: res = dict(zip(jobs, ex.map(coremark, jobs)))
    for m in ('near', 'far'):
        a, b = res['ours', m], res['calypsi', m]
        print(m, f'ours {a[0]:,.0f} calypsi {b[0]:,.0f} ratio {a[0] / b[0]:.2f}×' if a[0] and b[0] else (a, b), 'CRCs', a[1], b[1])

def geomean(x): return math.exp(sum(map(math.log, x)) / len(x))

def doSpeed(workers):
    jobs = [(n, w, m) for n in B for m in ('near', 'far') for w in ('ours', 'calypsi')]
    with ThreadPoolExecutor(workers) as ex: res = dict(zip(jobs, ex.map(speed, jobs)))
    print('| Benchmark | Ours, near | Calypsi, near | Ratio | Ours, far | Calypsi, far | Ratio |\n|---|---:|---:|---:|---:|---:|---:|')
    ratio, bad = {}, []
    for n in B:
        row = []
        for m in ('near', 'far'):
            a, b = res[n, 'ours', m], res[n, 'calypsi', m]
            if not a[0] or not b[0]: bad.append((n, m, a, b)); row.append('– | – | –'); continue
            ratio[n, m] = a[0] / b[0]; row.append(f'{a[0]:,.0f} | {b[0]:,.0f} | {a[0] / b[0]:.2f}×')
        if len({r[1] for k, r in res.items() if k[0] == n}) > 1:
            ratio.pop((n, 'near'), 0); ratio.pop((n, 'far'), 0)      # not the same work
            bad.append((n, 'different answers', {k[1:]: r[1] for k, r in res.items() if k[0] == n}))
        print(f'| {n} | ' + ' | '.join(row) + ' |')
    for what, names in (('the ten published', PUBLISHED), ('all', B)):
        print(f'Geometric mean, {what}: ' + ', '.join(f'{m} {geomean([ratio[n, m] for n in names if (n, m) in ratio]):.2f}×' for m in ('near', 'far')))
    for b in bad: print('PROBLEM', *b)

def elfSize(path):
    """Bytes of code and of constants in one of our objects."""
    d = open(path, 'rb').read(); shoff, = struct.unpack_from('<I', d, 32); n, = struct.unpack_from('<H', d, 48)
    code = data = 0
    for i in range(n):
        _, kind, flags, _, _, size = struct.unpack_from('<6I', d, shoff + 40 * i)
        if kind != 1 or not flags & 2: continue           # what is loaded, without zeroed data
        if flags & 4: code += size
        else: data += size
    return code, data

def lstSize(path):
    """The same from the summary that ends a Calypsi listing."""
    rows = re.findall(r'^(\w[\w ()]*?)(?: +__\w+)? *: +(\d+) bytes', open(path).read().split('Memory sizes')[-1], re.M)
    return sum(int(n) for k, n in rows if k.startswith('Exec')), sum(int(n) for k, n in rows if k[:4] in ('Data', 'Cons'))

LUA = 'lapi lcode ldebug ldo ldump lfunc lgc llex lmem lobject lopcodes lparser lstate lstring ltable ltm lundump lvm lzio lauxlib lbaselib lstrlib ltablib lmathlib'.split()
CORE = 'core_list_join core_main core_matrix core_state core_util'.split()
CM, LS = ROOT + '/tests/coremark', ROOT + '/tests/lua/lua-5.1.5/src'
GROUPS = {
 'benchmarks/': ([], sorted(glob.glob(ROOT + '/benchmarks/*.c'))),
 'compare/': ([], sorted(glob.glob(ROOT + '/compare/*.c'))),
 'CoreMark': (['-I' + CM + '/coremark-src', '-I' + CM, '-DITERATIONS=1', '-DPERFORMANCE_RUN=1'], [f'{CM}/coremark-src/{x}.c' for x in CORE]),
 'Lua 5.1.5': (['-I' + LS, '-DLUA_USE_C89'], [f'{LS}/{x}.c' for x in LUA]),
}

def size(job):
    group, src, mode, small = job; flags = GROUPS[group][0]; o = f'{W}{os.path.basename(src)[:-2]}_{mode}{small}'
    # -Os against Calypsi's --space, which is its default
    must(iigs.compile(src, o + '_o.o', ['-Os' if small else '-O2'] + OURS[mode][1:] + flags), src)
    # Lua is larger than a bank, so Calypsi's code model is the large one here: its calls are 3-byte ones like ours.
    rc, text = cal(src, o + '_c.o', mode, ['--code-model=large'] + flags, small)
    if rc: return re.sub(r'\s+', ' ', text)[-120:]
    return *elfSize(o + '_o.o'), *lstSize(o + '_c.lst'), os.path.getsize(o + '_o.o'), os.path.getsize(o + '_c.o')

def doSize(workers):
    jobs = [(g, s, m, k) for g, (_, ss) in GROUPS.items() for s in ss for m in ('near', 'far') for k in (False, True)]
    with ThreadPoolExecutor(workers) as ex: res = dict(zip(jobs, ex.map(size, jobs)))
    for k, title in ((False, '-O2 against --speed'), (True, '-Os against --space')):
        print(f'\n{title}\n\n| Code + constants, bytes | Ours, near | Calypsi, near | Ratio | Ours, far | Calypsi, far | Ratio | Code only, near / far | Object files, near |\n|---|---:|---:|---:|---:|---:|---:|---:|---:|')
        for g, (_, ss) in GROUPS.items():
            ss = [s for s in ss if not any(isinstance(res[g, s, m, k], str) for m in ('near', 'far'))]     # from both
            rows = [(g, ss)] + ([(os.path.basename(s), [s]) for s in ss] if '-v' in sys.argv or g == 'compare/' else [])
            for label, some in rows:
                t = {m: [sum(res[g, s, m, k][i] for s in some) for i in range(6)] for m in ('near', 'far')}
                cells = [f'{t[m][0] + t[m][1]:,} | {t[m][2] + t[m][3]:,} | {(t[m][0] + t[m][1]) / max(t[m][2] + t[m][3], 1):.2f}×' for m in t]
                print(f'| {label} | ' + ' | '.join(cells) + f' | {t["near"][0] / max(t["near"][2], 1):.2f}× / {t["far"][0] / max(t["far"][2], 1):.2f}× | {t["near"][4] / t["near"][5]:.2f}× |')

    for j, x in res.items():
        if isinstance(x, str): print('LEFT OUT', os.path.basename(j[1]), j[2], '--space' if j[3] else '--speed', x)

if __name__ == '__main__':
    what = sys.argv[1] if len(sys.argv) > 1 else 'speed'
    workers = int(sys.argv[2]) if len(sys.argv) > 2 else 4
    {'speed': doSpeed, 'coremark': doCoremark, 'size': doSize}[what](workers)
