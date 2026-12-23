"""reduce.py in.c out.c MODE cfg : line/brace ddmin. MODE=wrong: O0 run rc==0 (or same output as host) but cfg differs; MODE=crash:<text>"""
import iigs,sys,re,os,itertools,time
from concurrent.futures import ThreadPoolExecutor as TP
CFG={'O0':['-O0'],'O1':['-O1'],'O2':['-O2'],'Os':['-Os'],'O3':['-O3'],'O2basic':['-O2','-mllvm','-regalloc=basic'],'O2dbr':['-O2','-mllvm','-w65816-dbr-safe-ptrs']}
inp,outp,mode,cfg=sys.argv[1:5]; REF=sys.argv[5] if len(sys.argv)>5 else 'O0'; cnt=itertools.count(); D=iigs.S+'/w/red'; os.makedirs(D,exist_ok=True)
STRICT=['-std=gnu17','-Werror=uninitialized','-Werror=return-type','-Werror=implicit-function-declaration','-Werror=sometimes-uninitialized','-Werror=conditional-uninitialized','-Werror=array-bounds','-Werror=int-conversion']
def go(p,f):
    rc,o=iigs.sh([iigs.CC,'--target=w65816','-I'+iigs.R+'/include','-ffunction-sections',*f,'-c',p+'.c','-o',p+'.o'],30)
    if rc: return ('cc',o)
    rc,o=iigs.link([p+'.o'],p)
    if rc: return('ln',o)
    rc,o,c=iigs.run(p,1.5); return ('run',rc,o)
def bad(lines):
    p=f'{D}/{os.getpid()}_{next(cnt)}'; open(p+'.c','w').write('\n'.join(lines)+'\n')
    try:
        if mode.startswith('crash:'):
            r=iigs.sh([iigs.CC,'--target=w65816','-I'+iigs.R+'/include','-w','-ffunction-sections',*CFG[cfg],'-c',p+'.c','-o',p+'.o'],30)
            return r[0]!=0 and mode[6:] in r[1]
        a=go(p,CFG[REF]+STRICT)
        if a[0]!='run' or a[1]!=0 or 'Kern' in a[2]: return False
        b=go(p,CFG[cfg]+['-w'])
        if not(b[0]=='run' and b!=a): return False
        t=go(p,CFG[REF]+['-w','-fsanitize=signed-integer-overflow,shift,integer-divide-by-zero,unreachable,return','-fsanitize-trap=all'])
        return t[0]!='run' or t==a
    finally:
        iigs.clean(p)
        try: os.unlink(p+'.c')
        except OSError: pass
L=[l for l in open(inp,encoding='latin1').read().split('\n') if l.strip()]
assert bad(L),'not reproducible'
t0=time.time()
with TP(3) as ex:
    ch=True
    while ch and time.time()-t0<float(os.environ.get('RT','55')):
        ch=False; n=max(1,len(L)//2)
        while n>=1 and time.time()-t0<float(os.environ.get('RT','55')):
            i=0
            while i<len(L) and time.time()-t0<float(os.environ.get('RT','55')):
                cs=[L[:j]+L[j+n:] for j in range(i,min(len(L),i+3*n),n)]
                rs=list(ex.map(bad,cs)); 
                if any(rs): k=rs.index(True); L=cs[k]; i+=k*n; ch=True
                else: i+=3*n
            n//=2
open(outp,'w').write('\n'.join(L)+'\n'); print(f'{outp}: {len(L)} lines {time.time()-t0:.0f}s')
