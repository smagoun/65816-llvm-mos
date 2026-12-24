"""suite.py torture|ieee|orca CONFIG [workers]  -> results/<suite>.<config>.json"""
import iigs,sys,os,re,json,glob,time
from concurrent.futures import ThreadPoolExecutor as TP
CFG={'O0':['-O0'],'O1':['-O1'],'O2':['-O2'],'O3':['-O3'],'Os':['-Os'],'Oz':['-Oz'],
 'O2basic':['-O2','-mllvm','-regalloc=basic'],'O2dbr':['-O2','-mllvm','-w65816-dbr-safe-ptrs']}
suite,cfg=sys.argv[1:3]; W=int(sys.argv[3]) if len(sys.argv)>3 else 7
G=os.environ.get('GCC_TORTURE') or os.path.expanduser('~/src/Retro68/gcc/gcc/testsuite/gcc.c-torture/execute')
src={'torture':G+'/*.c','ieee':G+'/ieee/*.c','orca':(os.environ.get('ORCA_TESTS') or os.path.expanduser('~/src/ORCA-C/Tests/Conformance'))+'/*.CC'}[suite]
work=f'{iigs.S}/w/{suite}.{cfg}'; os.makedirs(work,exist_ok=True); os.makedirs(iigs.S+'/results',exist_ok=True); SHIM=os.path.dirname(os.path.abspath(__file__))+'/shim.h'
def one(f):
    n=os.path.basename(f); t=open(f,encoding='latin1').read().replace('\r','\n')
    fl=['-std=gnu17','-Wno-everything','-Wno-implicit-function-declaration','-Wno-implicit-int','-Wno-int-conversion','-Wno-incompatible-pointer-types','-Wno-return-mismatch','-I'+os.path.dirname(f)]
    req=re.findall(r'dg-require-effective-target\s+(\w+)',t)+re.findall(r'dg-(?:skip-if|xfail\S*)[^}]*',t)
    if suite!='orca':
        for m in re.findall(r'dg-(?:additional-)?options\s+"([^"]*)"\s*}',t):
            fl+=[x for x in m.split() if x.startswith(('-fwrapv','-std=','-fgnu89','-fno-strict','-ffinite','-ffast','-fsigned','-funsigned','-D','-lm'))and x!='-lm']
        p=f
    else:
        p=f'{work}/{n}.c'; t=re.sub(r'"(3/te?mp2?|14:tmp)"',lambda m:f'"3/T{re.sub(chr(92)+"W","",n+cfg)}{len(m[1])}"',t)  # they run at the same time
        open(p,'w',encoding='latin1').write(t); fl+=['-fpascal-strings','-trigraphs','-D__ORCAC__=1','-include',SHIM]
    o=f'{work}/{n}.x'
    rc,out=iigs.compile(p,o+'.o',CFG[cfg]+fl)
    if rc:
        k='compile-timeout' if rc=='timeout' else 'crash' if re.search(r'PLEASE submit|error in backend|ran out of registers|Stack dump|UNREACHABLE|LLVM ERROR|cannot select',out,re.I) or (isinstance(rc,int) and (rc<0 or rc>128)) else 'cerror'
        r=(k,out[:1500])
    else:
        rc,out=iigs.link([o+'.o'],o)
        if rc: r=('link',out[-600:])
        else:
            rc,out,cyc=iigs.run(o,20)
            r=('timeout','') if rc=='timeout' else ('pass','') if rc==0 and (suite!='orca' or 'ailed' not in out) else ('fail',f'rc={rc} {out[-500:]}')
            if r[0]=='pass': r=('pass',cyc)
    iigs.clean(o); return n,(*r,req)
os.chdir(work)  # the tests' own files
fs=sorted(glob.glob(src)); F=os.environ.get('ONLY'); fs=[f for f in fs if not F or re.search(F,f)]; t0=time.time()
with TP(W) as p: res=dict(p.map(one,fs))
json.dump(res,open(f'{iigs.S}/results/{suite}.{cfg}.json','w'),indent=0)
import collections; print(suite,cfg,dict(collections.Counter(v[0] for v in res.values())),f'{time.time()-t0:.0f}s')
