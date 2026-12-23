"""printf, strto* and the long long <-> float conversions on the target vs the
host's C library and Python's exact arithmetic.  usage: lib.py [SEED] [WORKERS]"""
import iigs,os,random,struct,subprocess,sys,ctypes
from concurrent.futures import ThreadPoolExecutor as TP
SEED=int(sys.argv[1]) if len(sys.argv)>1 else 1; W=int(sys.argv[2]) if len(sys.argv)>2 else 4
D=iigs.S+'/w/lib'; os.makedirs(D,exist_ok=True)
C=ctypes.CDLL(None,use_errno=True)
def d2b(x): return struct.unpack('<Q',struct.pack('<d',x))[0]
def b2d(b): return struct.unpack('<d',struct.pack('<Q',b))[0]
def f2b(x): return struct.unpack('<I',struct.pack('<f',x))[0]
def b2f(b): return struct.unpack('<f',struct.pack('<I',b))[0]
def hostfmt(fmt,arg):
    b=ctypes.create_string_buffer(3000); C.snprintf.argtypes=None
    if isinstance(arg,float): a=ctypes.c_double(arg)
    else: a=ctypes.c_longlong(arg)
    # snprintf is variadic: the fixed arguments must be declared for arm64
    C.snprintf.argtypes=[ctypes.c_char_p,ctypes.c_size_t,ctypes.c_char_p]
    n=C.snprintf(b,3000,fmt.encode(),a); return n,b.value.decode()
def esc(s): return '"'+s.replace('\\','\\\\').replace('"','\\"').replace('\t','\\t').replace('\n','\\n')+'"'
def rdouble(r,wide):
    k=r.random()
    if k<.12: return r.choice([0.0,-0.0,1.0,0.5,1.5,2.5,0.125,9.5,99.5,9.995,0.05,1e10,1e15,123456.0,999999.5,9999995.0,0.0001,0.00001,1e22,1e23,5e9,4294967296.0,2147483648.0,65536.0,1/3,2/3,3.14159265358979])
    if k<.3: return r.choice([-1,1])*round(r.uniform(0,1000),r.randrange(6))
    if k<.4: return r.randrange(1<<20)/(1<<r.randrange(12))      # many exact ties
    e=r.randint(-1074,1023) if wide and k<.55 else r.randint(-40,70)
    try: return b2d(r.getrandbits(1)<<63|max(0,e+1023)<<52|r.getrandbits(52))
    except struct.error: return 1.0
def t_float(r,wide):
    L=[]; H='#include <stdio.h>\n#include <string.h>\nstatic char b[1500];\nstatic void t(int i,const char*f,unsigned long h,unsigned long l,const char*e,int n){unsigned long w[2];double d;w[0]=l;w[1]=h;memcpy(&d,w,8);memset(b,7,40);int k=sprintf(b,f,d);if(k!=n||strcmp(b,e))printf("BAD %d %s got %s want %s\\n",i,f,b,e);}\n'
    for i in range(40 if wide else 120):
        x=rdouble(r,wide); fl=''.join(c for c in '-+ #0' if r.random()<.15); w=str(r.randrange(1,30)) if r.random()<.3 else ''
        p='.'+str(r.choice([0,1,2,3,6,9,10,15,17,20,40]+([60,330] if wide else []))) if r.random()<.75 else ''
        f='%'+fl+w+p+r.choice('fFeEgG'); n,e=hostfmt(f,x)
        if n>1400: continue
        b=d2b(x); L.append(f'<{esc(f)},{b>>32}UL,{b&0xffffffff}UL,{esc(e)},{n}>')
    return H,L
def t_int(r):
    L=[]; H='#include <stdio.h>\n#include <string.h>\n#include <stddef.h>\n#include <inttypes.h>\nstatic char b[200];\nstatic void c(int i,const char*f,int k,const char*e){if(k!=(int)strlen(e)||strcmp(b,e))printf("BAD %d %s got %s want %s\\n",i,f,b,e);}\n#define t(i,f,a,e) c(i,f,sprintf(b,f,a),e)\n'
    for i in range(150):
        ln,bits,cast,hl=r.choice([('',16,'(int)','h'),('h',16,'(int)','h'),('hh',8,'(int)','hh'),('l',32,'(long)',''),('t',32,'(ptrdiff_t)',''),('z',32,'(size_t)',''),('ll',64,'','ll'),('j',64,'','ll')])
        v=r.getrandbits(r.randrange(1,bits+1)); s=v-(1<<bits) if v>>(bits-1) else v
        if r.random()<.2: s=r.choice([0,1,-1,9999,10000,-(1<<(bits-1)),(1<<(bits-1))-1]); s=(s+(1<<(bits-1)))%(1<<bits)-(1<<(bits-1))
        co=r.choice('dduuxXoi'); fl=''.join(c for c in ('-+ 0' if co in 'di' else '-#0') if r.random()<.15)
        w=str(r.randrange(1,26)) if r.random()<.3 else ''; p='.'+str(r.randrange(0,12)) if r.random()<.2 and s else ''
        n,e=hostfmt('%'+fl+w+p+hl+co,s if co in 'di' else s%(1<<bits))
        lit=f'(long long)0x{s%(1<<64):x}ULL'; L.append(f'<{esc("%"+fl+w+p+ln+co)},{cast}{lit},{esc(e)}>')
    return H,L
def t_strto(r):
    L=[]; H='''#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
static void t(int i,const char*s,int b,long l,unsigned long ul,long long ll,unsigned long long ull,int o,int er){char*e[4];int q[4];
errno=0;long a=strtol(s,e,b);q[0]=errno;errno=0;unsigned long c=strtoul(s,e+1,b);q[1]=errno;errno=0;long long d=strtoll(s,e+2,b);q[2]=errno;errno=0;unsigned long long f=strtoull(s,e+3,b);q[3]=errno;
if(a!=l||c!=ul||d!=ll||f!=ull)printf("BAD %d '%s' %d value %ld %lu %lld %llu\\n",i,s,b,a,c,d,f);
for(int k=0;k<4;k++)if(e[k]-s!=o||(q[k]==ERANGE)!=((er>>k)&1))printf("BAD %d '%s' %d end/errno %d: %ld %d\\n",i,s,b,k,(long)(e[k]-s),q[k]);}
'''
    dg='0123456789abcdefghijklmnopqrstuvwxyz'
    for i in range(110):
        b=r.choice([0,0,10,10,16,8,2,36,r.randrange(2,37)]); rb=b or 10
        lim=r.choice([1<<31,1<<32,1<<63,1<<64]); v=r.choice([lim+r.randint(-2,2),r.getrandbits(r.randrange(1,72)),0])
        t='' if v else '0'
        while v: t=dg[v%rb]+t; v//=rb
        if r.random()<.3: t=t.upper()
        s=r.choice(['','','  ','\t'])+r.choice(['','','-','+','+-','- '])+r.choice(['','','','0x','0X','0','00'])+t+r.choice(['','','z','9',' 1','.5','x'])
        if r.random()<.06: s=r.choice(['','-','0x','0','0x0','08','0xg','xyz','  +','00'])
        # our own reading of the standard
        j=0
        while j<len(s) and s[j] in ' \t': j+=1
        neg=s[j:j+1]=='-'; j+=s[j:j+1] in('-','+') and s[j:j+1]!=''
        B=b
        if b in(0,16) and s[j:j+2].lower()=='0x' and s[j+2:j+3].lower() in list('0123456789abcdef'): B=16; j+=2
        elif b==0: B=8 if s[j:j+1]=='0' else 10
        k=j; v=0
        while k<len(s) and s[k].lower() in dg[:B]: v=v*B+dg.index(s[k].lower()); k+=1
        end=k if k>j else 0; er=0
        def sg(bits,bit):
            nonlocal er
            m=-v if neg else v; lo,hi=-(1<<bits-1),(1<<bits-1)-1
            if m<lo: er|=bit; return lo
            if m>hi: er|=bit; return hi
            return m
        def us(bits,bit):
            nonlocal er
            if v>>bits: er|=bit; return (1<<bits)-1
            return (-v if neg else v)%(1<<bits)
        a,c,d,f=sg(32,1),us(32,2),sg(64,4),us(64,8)
        L.append(f'<{esc(s)},{b},(long)0x{a%(1<<32):x}UL,0x{c:x}UL,(long long)0x{d%(1<<64):x}ULL,0x{f:x}ULL,{end},{er}>')
    return H,L
def tofloat(v):            # nearest float, ties to even, without going through double
    if v==0: return 0
    s=v<0; v=abs(v); e=v.bit_length()-24
    if e>0:
        m=v>>e; rest=v&((1<<e)-1); h=1<<(e-1); m+=rest>h or(rest==h and m&1)
        v=m<<e
    return f2b(-float(v) if s else float(v))
def t_conv(r):
    L=[]; H='''#include <stdio.h>
#include <string.h>
typedef unsigned long long U; typedef unsigned long u;
static void bad(int i,const char*w,U g,U e){printf("BAD %d %s got %08lx%08lx want %08lx%08lx\\n",i,w,(u)(g>>32),(u)g,(u)(e>>32),(u)e);}
static void i2f(int i,volatile U v,U sd,U ud,u sf,u uf){U g;u h;double d;float f;
d=(double)(long long)v;memcpy(&g,&d,8);if(g!=sd)bad(i,"s64->d",g,sd);d=(double)v;memcpy(&g,&d,8);if(g!=ud)bad(i,"u64->d",g,ud);
f=(float)(long long)v;memcpy(&h,&f,4);if(h!=sf)bad(i,"s64->f",h,sf);f=(float)v;memcpy(&h,&f,4);if(h!=uf)bad(i,"u64->f",h,uf);
volatile u w=(u)v;d=(double)(long)w;if(d!=(double)(long long)(long)w)bad(i,"s32->d",0,w);d=(double)w;if(d!=(double)(U)w)bad(i,"u32->d",0,w);}
static void d2i(int i,U b,U s,U un){volatile double d;memcpy((void*)&d,&b,8);U g=(U)(long long)d;if(g!=s)bad(i,"d->s64",g,s);g=(U)d;if(g!=un)bad(i,"d->u64",g,un);}
static void f2i(int i,u b,U s,U un){volatile float d;memcpy((void*)&d,&b,4);U g=(U)(long long)d;if(g!=s)bad(i,"f->s64",g,s);g=(U)d;if(g!=un)bad(i,"f->u64",g,un);}
#define t(i,k,...) k(i,__VA_ARGS__)
'''
    def sat(x):
        if x!=x: return 0,0
        inf=abs(x)==float('inf'); v=(1<<70)*(1 if x>0 else -1) if inf else int(x)
        return max(-(1<<63),min((1<<63)-1,v))%(1<<64),max(0,min((1<<64)-1,v))
    for i in range(60):
        k=r.randrange(3)
        if k==0:
            n=r.randrange(1,65); v=r.getrandbits(n)
            if r.random()<.5: g=r.choice([24,53]); a=max(0,n-g-1); v=(v>>a<<a)+r.choice([0,0,1,-1]); v%=1<<64      # near a tie
            if r.random()<.15: v=r.choice([0,1,(1<<64)-1,1<<63,(1<<63)-1,1<<31,1<<32,(1<<32)-1])
            s=v-(1<<64) if v>>63 else v
            L.append(f'<i2f,0x{v:x}ULL,0x{d2b(float(s)):x}ULL,0x{d2b(float(v)):x}ULL,0x{tofloat(s):x}UL,0x{tofloat(v):x}UL>')
        elif k==1:
            b=r.getrandbits(1)<<63|(1023+r.randint(-3,66))<<52|r.getrandbits(52)
            if r.random()<.1: b=r.choice([0,1<<63,0x7ff<<52,0xfff<<52,0x7ff8<<48,d2b(2.0**63),d2b(-2.0**63),d2b(2.0**64)])
            s,u=sat(b2d(b)); L.append(f'<d2i,0x{b:x}ULL,0x{s:x}ULL,0x{u:x}ULL>')
        else:
            b=r.getrandbits(1)<<31|(127+r.randint(-3,66))<<23|r.getrandbits(23)
            if r.random()<.1: b=r.choice([0,1<<31,0xff<<23,0x1ff<<23,0x7fc00000])
            s,u=sat(b2f(b)); L.append(f'<f2i,0x{b:x}UL,0x{s:x}ULL,0x{u:x}ULL>')
    return H,L
def one(a):
    kind,i,opt=a; r=random.Random(f'{SEED}{kind}{i}')
    H,L={'float':lambda r:t_float(r,0),'wide':lambda r:t_float(r,1),'int':t_int,'strto':t_strto,'conv':t_conv}[kind](r)
    p=f'{D}/{kind}{i}{opt}'; src=H; fn=0
    for q in range(0,len(L),20):
        src+=f'__attribute__((noinline)) static void f{fn}(void){{\n'+''.join(f' t({q+j},{l[1:-1]});\n' for j,l in enumerate(L[q:q+20]))+'}\n'; fn+=1
    src+='int main(void){'+''.join(f'f{k}();' for k in range(fn))+'printf("done\\n");return 0;}\n'
    open(p+'.c','w').write(src); rc,o=iigs.compile(p+'.c',p+'.o',[opt])
    if rc: return a,len(L),'compile '+o[-300:]
    rc,o=iigs.link([p+'.o'],p)
    if rc: return a,len(L),'link '+o[-300:]
    rc,o,cy=iigs.run(p,60); iigs.clean(p)
    return a,len(L),'' if o.strip()=='done' else f'rc={rc} '+o[:1200]
if __name__=='__main__':
    N={'float':12,'wide':4,'int':8,'strto':8,'conv':16}; tot={}; bad=0
    with TP(W) as e:
        for a,n,m in e.map(one,[(k,i,o) for k in N for i in range(N[k]) for o in(('-O2',) if k in('float','wide','int') else ('-O0','-O2'))]):
            tot[a[0]]=tot.get(a[0],0)+n
            if m: bad+=1; print(a,m)
    print('checks',tot,'failing programs',bad)
