"""float/double arithmetic, compares and conversions on the target vs exact IEEE results computed by the host's Python"""
import iigs,struct,random,math
from collections import Counter
rng=random.Random(5)
def f2b(x): return struct.unpack('<I',struct.pack('<f',x))[0]
def b2f(b): return struct.unpack('<f',struct.pack('<I',b))[0]
def d2b(x): return struct.unpack('<Q',struct.pack('<d',x))[0]
def b2d(b): return struct.unpack('<d',struct.pack('<Q',b))[0]
def rf(x):
    if x!=x: return 0x7fc00000
    try: return f2b(x)
    except OverflowError: return 0x7f800000 if x>0 else 0xff800000
SPF=[0,0x80000000,0x3f800000,0xbf800000,0x7f800000,0xff800000,0x7fc00000,1,0x7fffff,0x800000,0x7f7fffff,0x40490fdb,0x4b000000,0x4b800000]
SPD=[0,1<<63,d2b(1.0),d2b(-1.0),d2b(math.inf),d2b(-math.inf),0x7ff8<<48,1,0x000fffffffffffff,0x0010000000000000,0x7fefffffffffffff,d2b(math.pi),d2b(2.0**52),d2b(2.0**53)]
def rv(d):
    k=rng.random()
    if k<.2: return rng.choice(SPD if d else SPF)
    if d: return (rng.getrandbits(1)<<63)|((1023+rng.randint(-30,30))<<52)|(rng.getrandbits(52) if k<.8 else rng.getrandbits(12)<<40)
    return (rng.getrandbits(1)<<31)|((127+rng.randint(-20,20))<<23)|(rng.getrandbits(23) if k<.8 else rng.getrandbits(6)<<17)
def div(a,b):
    if b==0: return math.nan if a==0 or a!=a else math.copysign(math.inf,a)*math.copysign(1,b)
    return a/b
def mul(a,b):
    return a*b
HEAD='''#include <stdio.h>
#include <string.h>
static void pr(unsigned long long u){printf("%lx %lx\\n",(unsigned long)(u>>32),(unsigned long)u);}
static void pd(double d){unsigned long long u;memcpy(&u,&d,8);pr(u);}
static void pf(float d){unsigned long u;memcpy(&u,&d,4);pr(u);}
static void pi(long long d){pr(d);}
#define N __attribute__((noinline))
'''
def runit(c,n):
    p=f'{iigs.S}/w/fp{n}'; open(p+'.c','w').write(c); rc,o=iigs.compile(p+'.c',p+'.o',['-O2'])
    if rc: print('compile',o[:300]); return []
    rc,o=iigs.link([p+'.o'],p)
    if rc: print('link',o[-200:]); return []
    rc,o,cy=iigs.run(p,20); import shutil; rc and (print('run rc',rc,o[-80:],p), shutil.copy(p+'.c',iigs.S+'/fpfail.c')); iigs.clean(p); return [l for l in o.split('\n') if l]
def arith(d,n=300):
    T,U,B=('double','unsigned long long',b2d) if d else ('float','unsigned long',b2f); P=[(rv(d),rv(d)) for _ in range(n)]
    s='ULL' if d else 'UL'
    c=HEAD+f'''static const {U} A[]={{{','.join(f'0x{a:x}{s}' for a,_ in P)}}},B[]={{{','.join(f'0x{b:x}{s}' for _,b in P)}}};
static {T} g({U} u){{{T} f;memcpy(&f,&u,sizeof f);return f;}}
static {U} h({T} f){{{U} u;memcpy(&u,&f,sizeof f);return u;}}
N {T} ad({T} a,{T} b){{return a+b;}} N {T} su({T} a,{T} b){{return a-b;}} N {T} mu({T} a,{T} b){{return a*b;}} N {T} di({T} a,{T} b){{return a/b;}}
N int cm({T} a,{T} b){{return (a<b)|(a<=b)<<1|(a>b)<<2|(a>=b)<<3|(a==b)<<4|(a!=b)<<5;}}
int main(void){{for(int i=0;i<{n};i++){{{T} a=g(A[i]),b=g(B[i]);pr(h(ad(a,b)));pr(h(su(a,b)));pr(h(mu(a,b)));pr(h(di(a,b)));pr(cm(a,b));}}return 0;}}'''
    E=[]
    for a,b in P:
        x,y=B(a),B(b); E+=[('+',a,b,x+y),('-',a,b,x-y),('*',a,b,x*y),('/',a,b,div(x,y)),('cmp',a,b,(x<y)|(x<=y)<<1|(x>y)<<2|(x>=y)<<3|(x==y)<<4|(x!=y)<<5)]
    o=runit(c,d); C=Counter(); ex={}; mn=1<<52 if d else 1<<23; mask=(1<<(63 if d else 31))-1; top=0x7ff<<52 if d else 0xff<<23; enc=d2b if d else rf
    sub=lambda b:0<(b&mask)<mn
    nan=lambda b:(b&mask)>top
    for l,(op,a,b,r) in zip(o,E):
        hi,lo=(int(x,16) for x in l.split()); got=hi<<32|lo
        if op=='cmp': want=r; k='ok' if got==r else 'WRONG'
        else:
            want=enc(r)
            if got==want or (nan(got) and nan(want)): k='ok'
            elif sub(a) or sub(b) or sub(want): k='subnormal'
            elif abs(got-want)<9: k=f'off by {abs(got-want)} ulp'
            else: k='WRONG'
        if k=='WRONG' and (sub(a) or sub(b)): k='subnormal'
        C[(op,k)]+=1
        if k!='ok': ex.setdefault((op,k),f'{a:x} {op} {b:x} got {got:x} want {want:x}')
    print('double' if d else 'float',len(o),'results')
    for k,v in sorted(C.items()): print('  ',k,v,ex.get(k,''))
def itof(v):
    s=v<0; v=abs(v)
    if v==0: return 0
    e=v.bit_length()-24
    if e>0:
        q,r=v>>e,v&((1<<e)-1); h=1<<(e-1); q+=int(r>h or (r==h and q&1)); v=q<<e
    return f2b(-float(v) if s else float(v))
IT=(('int','i16',-2**15,2**15-1),('unsigned','u16',0,2**16-1),('long','i32',-2**31,2**31-1),('unsigned long','u32',0,2**32-1),*((('long long','i64',-2**63,2**63-1),('unsigned long long','u64',0,2**64-1)) if 0 else ()))
def conv():
    vals=[0,1,-1,127,-128,255,32767,-32768,65535,16777217,16777219,-16777217,33554435,2147483647,-2147483648,4294967295,0x80000081,123456789,2**53+1,2**53+3,2**63-1,-2**63,2**64-1,2**63+1025,0x123456789abcdef1]
    L=[];E=[]
    for v in vals:
        for t,n,lo,hi in IT:
            if lo<=v<=hi and v!=-2**31:
                L.append(f'{{volatile {t} v=({t})0x{v&(2**64-1):x}ULL;pd((double)v);pf((float)v);}}'); E+=[(n+'->double',v,d2b(float(v))),(n+'->float',v,itof(v))]
    for x in(0.0,0.5,-0.5,1.5,-1.99,100.75,32767.9,-32768.0,40000.5,65535.0,1e5,2147483520.0,-2147483648.0,4e9,1e15,-1e15,9.2e18,1.8e19):
        for t,n,lo,hi in IT:
            for ft in('double','float'):
                y=x if ft=='double' else b2f(f2b(x))
                if not lo<=int(y)<=hi: continue
                L.append(f'{{volatile {ft} v={x!r}{"f" if ft=="float" else ""};pi((long long)({t})v);}}'); E.append((f'{ft}->{n}',x,int(y)&(2**64-1)))
    for i in range(60):
        x=rng.uniform(-2,2)*2.0**rng.randint(-30,30); L.append(f'{{volatile double v={x!r};pf((float)v);}}'); E.append(('double->float',x,f2b(x)))
    o=[]
    for part in range(0,len(L),70):
        M=L[part:part+70]; fn=[f'N void z{i}(void){{'+'\n'.join(M[i:i+10])+'}' for i in range(0,len(M),10)]
        o+=runit(HEAD+'\n'.join(fn)+'\nint main(void){'+''.join(f'z{i}();' for i in range(0,len(M),10))+'return 0;}',2)
    tot=Counter(); bad=Counter(); ex={}
    for l,(k,v,w) in zip(o,E):
        hi,lo=(int(x,16) for x in l.split()); g=hi<<32|lo; tot[k]+=1
        if g!=w: bad[k]+=1; ex.setdefault(k,f'{v!r} got {g:x} want {w:x}')
    print('conversions',sum(tot.values()),'of',len(E))
    for k in tot: print('  ',k,f'{bad[k]}/{tot[k]} wrong',ex.get(k,''))
import sys
if 'a' in sys.argv[1]: arith(0); arith(1)
if 'c' in sys.argv[1]: conv()
