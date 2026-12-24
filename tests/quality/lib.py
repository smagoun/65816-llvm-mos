"""printf, strto*, + - * / and the conversions between number types on the target
vs the host's C library and Python's exact arithmetic.  usage: lib.py [SEED] [WORKERS]"""
import iigs,os,random,struct,subprocess,sys,ctypes,re,math
from fractions import Fraction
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
def near(x,single):        # the bits of the Fraction x rounded to nearest, ties to even; and is it out of range?
    mb,mx=(23,127) if single else (52,1023); s=x<0; x=abs(x); top=(2*mx+1)<<mb; sg=s<<(31 if single else 63)
    if x==0: return sg,0
    n,d=x.numerator,x.denominator; e=n.bit_length()-d.bit_length()
    if (n<<max(0,-e))<(d<<max(0,e)): e-=1
    lsb=max(e,1-mx)-mb; n<<=max(0,-lsb); d<<=max(0,lsb); q,m=divmod(n,d); q+=2*m>d or(2*m==d and q&1)
    b=q+((lsb+mb+mx-1)<<mb); return sg|min(b,top),b>=top or(b>>mb==0 and m!=0)
def rbits(r,single):       # any float or double, often a subnormal or next to one
    mb,eb=(23,8) if single else (52,11); mx=(1<<eb)-1; k=r.random()
    e=0 if k<.3 else r.randrange(1,60) if k<.5 else r.randrange(mx//2-30,mx//2+31) if k<.8 else r.randrange(mx)
    m=r.getrandbits(mb) if r.random()<.7 else r.choice([0,1,(1<<mb)-1,1<<(mb-1),r.getrandbits(8),r.getrandbits(8)<<(mb-8)])
    if e==0 and r.random()<.4: m>>=r.randrange(mb)
    if r.random()<.04: e,m=mx,r.choice([0,1<<(mb-1)])
    return r.getrandbits(1)<<(mb+eb)|e<<mb|m
def t_arith(r):
    L=[]; H="""#include <stdio.h>
#include <string.h>
typedef unsigned long long U; typedef unsigned long u;
static void bad(int i,const char*w,U g,U e){printf("BAD %d %s got %08lx%08lx want %08lx%08lx\\n",i,w,(u)(g>>32),(u)g,(u)(e>>32),(u)e);}
static int nan(U x){return (x&0x7fffffffffffffffULL)>0x7ff0000000000000ULL;} static int nanf_(u x){return (x&0x7fffffffUL)>0x7f800000UL;}
static void ck(int i,const char*w,double d,U e){U g;memcpy(&g,&d,8);if(g!=e&&!(nan(g)&&nan(e)))bad(i,w,g,e);}
static void ckf(int i,const char*w,float d,u e){u g;memcpy(&g,&d,4);if(g!=e&&!(nanf_(g)&&nanf_(e)))bad(i,w,g,e);}
static void D(int i,U x,U y,U a,U s,U m,U q,int c){volatile double p,o;memcpy((void*)&p,&x,8);memcpy((void*)&o,&y,8);
ck(i,"+",p+o,a);ck(i,"-",p-o,s);ck(i,"*",p*o,m);ck(i,"/",p/o,q);int g=(p<o)|(p<=o)<<1|(p==o)<<2|(p>o)<<3|(p>=o)<<4|(p!=o)<<5;if(g!=c)bad(i,"cmp",g,c);}
static void F(int i,u x,u y,u a,u s,u m,u q,int c){volatile float p,o;memcpy((void*)&p,&x,4);memcpy((void*)&o,&y,4);
ckf(i,"+f",p+o,a);ckf(i,"-f",p-o,s);ckf(i,"*f",p*o,m);ckf(i,"/f",p/o,q);int g=(p<o)|(p<=o)<<1|(p==o)<<2|(p>o)<<3|(p>=o)<<4|(p!=o)<<5;if(g!=c)bad(i,"cmpf",g,c);}
static void C(int i,U x,u f,u y,U d){volatile double p;volatile float o;memcpy((void*)&p,&x,8);memcpy((void*)&o,&y,4);ckf(i,"d->f",(float)p,f);ck(i,"f->d",(double)o,d);}
#define t(i,k,...) k(i,__VA_ARGS__)
"""
    I=float('inf'); N=float('nan')
    for i in range(50):
        k=r.randrange(5); sg=k in(2,3); w=32 if sg else 64; to=b2f if sg else b2d; bt=f2b if sg else d2b
        def pick(o):
            if o is not None and r.random()<.35: return o^(r.getrandbits(1)<<(w-1))^r.choice([0,1,2,3,r.getrandbits(w-12)])
            return rbits(r,sg)
        xb=pick(None); yb=pick(xb); x,y=to(xb),to(yb)
        if k==4:
            xb=r.getrandbits(1)<<63|(1023+r.randrange(-155,130))<<52|(r.getrandbits(52)>>(z:=r.choice([0,20,29,30,45]))<<z)
            f=near(Fraction(b2d(xb)),1)[0]; yb=rbits(r,1); L.append(f'<C,0x{xb:x}ULL,0x{f:x}UL,0x{yb:x}UL,0x{d2b(b2f(yb)):x}ULL>'); continue
        fin=all(abs(v)<I for v in(x,y))
        def op(c):
            if not fin or(c=='/' and y==0) or(c in '*/' and 0 in(x,y)) or(c in '+-' and x==0 and y==0) or(c in '+-' and (x+y if c=='+' else x-y)==0):
                if c=='/' and y==0: v=N if x==0 or x!=x else math.copysign(I,x)*math.copysign(1,y)
                else: v={'+':lambda:x+y,'-':lambda:x-y,'*':lambda:x*y,'/':lambda:x/y}[c]()
                return bt(v)
            a,b=Fraction(x),Fraction(y); return near({'+':a+b,'-':a-b}[c] if c in '+-' else a*b if c=='*' else a/b,sg)[0]
        c=(x<y)|(x<=y)<<1|(x==y)<<2|(x>y)<<3|(x>=y)<<4|(x!=y)<<5; u='UL' if sg else 'ULL'
        L.append(f'<{"F" if sg else "D"},'+','.join(f'0x{v:x}{u}' for v in(xb,yb,op('+'),op('-'),op('*'),op('/')))+f',{c}>')
    return H,L
STRTOD_H="""#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
typedef unsigned long long U; typedef unsigned long u;
static void t(int i,const char*s,U d,u f,int o,int er){char*e[2];U g;u h;errno=0;double a=strtod(s,e);int q=errno;errno=0;float b=strtof(s,e+1);int p=errno;
memcpy(&g,&a,8);memcpy(&h,&b,4);if(g!=d||h!=f||e[0]-s!=o||e[1]-s!=o||((q==ERANGE)|(p==ERANGE)<<1)!=er)printf("BAD %d %.60s got %08lx%08lx %08lx end %ld %ld errno %d %d\\n",i,s,(u)(g>>32),(u)g,h,(long)(e[0]-s),(long)(e[1]-s),q,p);}
"""
def fptexts(r):            # texts that begin with a floating number, or nearly
    def dec(x,n):          # n significant digits of the Fraction x>0, cut off, as text; and what is left
        e=0
        while x>=10: x/=10; e+=1
        while x<1: x*=10; e-=1
        t=''
        for _ in range(n):
            d=int(x); t+=str(d); x=(x-d)*10
        return t,e,x
    for i in range(24):
        k=r.randrange(8); sfx=r.choice(['','','x','e','e+',' 1','f','.']); sign=r.choice(['','','-','+'])
        if k<3:            # an ordinary number, or with any exponent
            t=''.join(r.choice('0123456789') for _ in range(r.choice([1,2,3,6,9,17,20,30]))); p=r.randrange(len(t)+1); t=t[:p]+r.choice(['.','.','']) +t[p:]
            if k or r.random()<.3: t+=r.choice('eE')+r.choice(['','+','-'])+str(r.randrange(r.choice([5,30,50,345])))
        elif k<5:          # a double or float, or halfway to the next, or a little off that
            sg=r.getrandbits(1); b=rbits(r,sg)&((1<<(31 if sg else 63))-1); x=Fraction(to) if abs(to:=(b2f if sg else b2d)(b))<float('inf') and to else Fraction(1,3)
            if r.random()<.6: x+=(Fraction((b2f if sg else b2d)(b+1))-x)/2 if b+1<((255<<23) if sg else (2047<<52)) and x!=Fraction(1,3) else 0
            t,e,left=dec(x,r.choice([17,25,60,800])); t=t.rstrip('0') or '0'
            if r.random()<.3: t+='0'*r.choice([3,40])+'1'
            t=t[0]+'.'+t[1:]+f'e{e}'
        elif k==5:         # hexadecimal
            t=''.join(r.choice('0123456789abcdefABCDEF') for _ in range(r.choice([1,3,8,14,17,20]))); p=r.randrange(len(t)+1); t='0x'+t[:p]+'.'+t[p:]
            if r.random()<.8: t+=r.choice('pP')+r.choice(['','+','-'])+str(r.randrange(r.choice([5,60,160,1080])))
            sfx=r.choice(['','p',' ','g'])
        elif k==6: t=r.choice(['0','0.0','.5','5.','.','e5','','0e999','1e999','1e-999','1e99999999999','1e-99999999999','0.'+'0'*350+'1e351','1'+'0'*350+'e-350','0x','0x.','0x.p1','0xg','inf','INFINITY','infinit','nan','NaN(12_a)','nan(','nanx','in','1.2.3','--1'])
        else: t=str(r.randrange(100000))+'.'+str(r.randrange(1000))
        yield r.choice(['','',' ','\t'])+sign+t+sfx
FPNUM=r'([+-]?)(0x(?:[0-9a-f]+\.?[0-9a-f]*|\.[0-9a-f]+)(?:p[+-]?\d+)?|(?:\d+\.?\d*|\.\d+)(?:e[+-]?\d+)?|inf(?:inity)?|nan(?:\([0-9a-z_]*\))?)'
def fpbits(m):             # the double, the float and which are out of range, for a match of FPNUM
    neg=m[1]=='-'; v=m[2].lower(); er=0
    if v[:3] in('inf','nan'): d,f=(0x7ff0<<48,0x7f8<<20) if v[0]=='i' else (0x7ff8<<48,0x7fc<<20)
    else:
        h=v[:2]=='0x'; man,_,ex=(v[2:] if h else v).partition('p' if h else 'e'); a,_,b=man.partition('.'); ex=max(-3000,min(3000,int(ex or 0)))
        x=Fraction(int((a+b) or '0',16 if h else 10))*(Fraction(2)**(ex-4*len(b)) if h else Fraction(10)**(ex-len(b)))
        (d,p),(f,q)=near(x,0),near(x,1); er=p|q<<1
    return d|neg<<63,f|neg<<31,er
def t_strtod(r):
    L=[]
    for s in fptexts(r):
        m=re.match(r'[ \t]*'+FPNUM,s,re.I)
        d,f,er=fpbits(m) if m else (0,0,0)
        L.append(f'<{esc(s)},0x{d:x}ULL,0x{f:x}UL,{m.end() if m else 0},{er}>')
    return STRTOD_H,L
def t_scanf(r):            # one character at a time, so "1e+" is all used up and then no number
    L=[]; H="""#include <stdio.h>
#include <string.h>
typedef unsigned long long U; typedef unsigned long u; static char m[1700];
static void hx(u v){int k;for(k=28;k>=0;k-=4)putchar("0123456789abcdef"[v>>k&15]);putchar(' ');} /* no printf: the program is too big with it */
static void t(int i,const char*s,const char*F,const char*G,U d,u f,int k,int o){U g=1;u h=1;int n=-1,p,q;FILE*x;long at;
p=sscanf(s,F,&g,&n);q=sscanf(s,G,&h);strcpy(m,s);mfsRegister("m",m,strlen(s),1700,0);x=fopen("m","r");int y=fscanf(x,G,&h);at=ftell(x);fclose(x);mfsUnregister("m");
if(g!=d||h!=f||p!=k||q!=k||y!=k||at!=o||n!=(k==1?o:-1)){fputs("BAD ",stdout);hx(i);puts(F);puts(s);hx(g>>32);hx(g);hx(h);hx(p);hx(q);hx(y);hx(at);hx(n);puts("");}}
"""
    PRE=re.compile(r'[+-]?(?:in?|inf(?:i(?:n(?:i(?:ty?)?)?)?)?|na?|nan(?:\([0-9a-z_]*\)?)?|0x(?:(?:[0-9a-f]+\.?[0-9a-f]*|\.[0-9a-f]+)(?:p[+-]?\d*)?|\.?)|(?:\d+\.?\d*|\.\d+)(?:e[+-]?\d*)?|\.?)',re.I)
    for s in fptexts(r):
        b=s.lstrip(' \t'); w=r.choice([0,0,0,1,2,3,4,5,8,12,20]); c=b[:w] if w else b
        use=max((x.end() for x in (PRE.fullmatch(c,0,j) for j in range(min(len(c),1500)+1)) if x),default=0)
        m=re.fullmatch(FPNUM,c[:use],re.I); d,f,_=fpbits(m) if m else (1,1,0); w=str(w or ''); o=len(s)-len(b)+use; v=r.choice('fFeEgGa')
        L.append(f'<{esc(s)},"%{w}l{v}%n","%{w}{v}",0x{d:x}ULL,0x{f:x}UL,{1 if m else 0 if b else -1},{o}>')
    return H,L
def t_math(r):             # the functions of math.h whose result is exact, one a program; volatile, or the compiler does them
    n=r.choice(['sqrt']*3+['floor','ceil','trunc','round','rint','fmod','remainder','fmax','fmin','fdim','copysign','ldexp']); L=[]
    two=n in('fmod','remainder','fmax','fmin','fdim','copysign'); lm=ctypes.CDLL(None); D=ctypes.c_double
    f=getattr(lm,n); f.restype=D; f.argtypes=[D,D] if two else [D,ctypes.c_int] if n=='ldexp' else [D]
    call=n+('(p,o)' if two else '(p,k)' if n=='ldexp' else '(p)')
    H='#include <stdio.h>\n#include <math.h>\n#include <string.h>\ntypedef unsigned long long U; typedef unsigned long u;\n'\
      'static void t(int i,U x,U y,int k,U e){U g;volatile double p,o;memcpy((void*)&p,&x,8);memcpy((void*)&o,&y,8);double d='+call+';memcpy(&g,&d,8);\n'\
      'if(g!=e&&!(d!=d&&(e&~0ULL>>1)>0x7ffULL<<52))printf("BAD %d '+n+' got %08lx%08lx want %08lx%08lx\\n",i,(u)(g>>32),(u)g,(u)(e>>32),(u)e);}\n'
    for i in range(50):
        x=rbits(r,0) if r.random()<.4 else d2b(r.choice([-1,1])*r.choice([r.random(),r.uniform(0,1e5),r.randrange(9)/2,r.randrange(2**53)/2,math.exp(r.uniform(-40,40))]))
        y=rbits(r,0) if r.random()<.3 else x^r.choice([0,1,1<<63]) if r.random()<.2 else d2b(r.uniform(-1,1)*(abs(b2d(x)) if abs(b2d(x))<1e300 else 1))
        if n=='sqrt' and r.random()<.9: x&=~(1<<63)
        if b2d(x)==0==b2d(y): y=1       # fmax(-0,+0) may be either
        k=r.choice([0,1,-1,r.randrange(-60,60),r.randrange(-2100,2100)])
        e=f(b2d(x),b2d(y)) if two else f(b2d(x),k) if n=='ldexp' else f(b2d(x)); L.append(f'<0x{x:x}ULL,0x{y:x}ULL,{k},0x{d2b(e):x}ULL>')
    return H,L
def one(a):
    kind,i,opt=a; r=random.Random(f'{SEED}{kind}{i}')
    H,L={'float':lambda r:t_float(r,0),'wide':lambda r:t_float(r,1),'int':t_int,'strto':t_strto,'conv':t_conv,'arith':t_arith,'strtod':t_strtod,'scanf':t_scanf,'math':t_math}[kind](r)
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
    N={'float':12,'wide':4,'int':8,'strto':8,'conv':16,'arith':24,'strtod':24,'scanf':24,'math':30}; tot={}; bad=0
    with TP(W) as e:
        for a,n,m in e.map(one,[(k,i,o) for k in(os.environ.get('ONLY') or ' '.join(N)).split() for i in range(N[k]) for o in(('-O2',) if k in('float','wide','int','arith','strtod','scanf','math') else ('-O0','-O2'))]):
            tot[a[0]]=tot.get(a[0],0)+n
            if m: bad+=1; print(a,m)
    print('checks',tot,'failing programs',bad)
