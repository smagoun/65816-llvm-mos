"""compare.py rep|bench: run the repros, or time the benchmarks against iix, as bare-metal programs in MAME."""
import sys,re,os,glob,subprocess,time; from concurrent.futures import ThreadPoolExecutor as TP
HERE=os.path.dirname(os.path.abspath(__file__)); sys.path[:0]=[HERE,HERE+'/..']; sys.dont_write_bytecode=True
os.environ['W65_BSS']=''; import iigs; from mrun import run
P=iigs.T; W='/private/tmp/w65quality/mame/w'
L=[f'{P}/runtime/{x}.o' for x in 'libc snprintf extras sscanf strtol strtok qsort softFloat softDouble math timeExt libgcc'.split()]
def build(n,srcs):
    os_=[]
    for i,(s,f) in enumerate(srcs):
        rc,o=iigs.compile(s,f'{W}/{n}_{i}.o',f)
        if rc: return 'COMPILE '+re.sub(r'\s+',' ',(re.search('ran out of reg|copyPhysReg unh',o) or [o[:100]])[0])
        os_.append(f'{W}/{n}_{i}.o')
    rc,o=iigs.sh([P+'/tools/link816','-o',f'{W}/{n}.bin','--text-base','0x1000','--map',f'{W}/{n}.map',P+'/runtime/crt0.o',*os_,*L],60)
    return 'LINK '+o[-120:].strip() if rc else None
def rep(a):
    s,o=a; n='r'+os.path.basename(s)[:2]+o; e=build(n,[(s,[o,'-Dmain=prog_main','-Dexit=prog_exit']),(HERE+'/wrap.c',['-O2'])])
    if e: return e
    rc,t=run(f'{W}/{n}.bin','apple2gs',12,[(0x026000,100)]); m=re.search('MEM 026000 (\w+)',t)
    if not m: return 'no finish in 12 s'
    return bytes.fromhex(m.group(1)).split(b'\0')[0].decode('latin1').strip()[:95]
def ben(a):
    k,f=a; n=f'b{k}{f}'; e=build(n,[(HERE+'/benchMain.c',['-O2',f'-DK={k}',*(['-DFAST'] if f else [])])])
    if e: return e
    rc,t=run(f'{W}/{n}.bin','apple2gs',25,[(0x025010,4)]); u=re.search(r'us=([\d.]+)',t); m=re.search('MEM 025010 (\w+)',t)
    return (float(u.group(1)),int.from_bytes(bytes.fromhex(m.group(1)),'little',signed=True)) if u and m else t[-200:]
def iix(k):
    c=[]
    for it in(0,1):
        o=f'{W}/i{k}_{it}'; iigs.compile(HERE+'/../bench/bench.c',o+'.o',['-O2',f'-DK={k}',f'-DITER={it}']); iigs.link([o+'.o'],o); r=iigs.run(o,40); c.append(r)
    return c[1][2]-c[0][2],0
with TP(3) as ex:
    if sys.argv[1]=='rep':
        J=[(s,o) for s in sorted(glob.glob(P+'/tests/quality/repro/*.c')) for o in('-O0','-O2')]
        for j,r in zip(J,ex.map(rep,J)): print(os.path.basename(j[0])[:22],j[1],r)
    else:
        K=range(1,21); A=list(ex.map(iix,K)); B=list(ex.map(ben,[(k,0) for k in K])); F=list(ex.map(ben,[(k,1) for k in K]))
        for k,a,b,f in zip(K,A,B,F):
            if isinstance(b,str) or isinstance(f,str): print(k,a,b,f); continue
            print(k,'iix',a[0],'mame slow us %.0f -> cyc/us %.4f | fast us %.0f -> %.4f'%(b[0],a[0]/b[0],f[0],a[0]/f[0]),'same answer' if b[1]==f[1] else ('DIFF',a[1],b[1],f[1]))
