"""fuzz.py SEED0 COUNT CONFIGS WORKERS [size]: random UB-free C. Each op is printed twice: natural C for the target, and for the
host a checked helper that models 16-bit int. The host run names ops that overflow; those are re-emitted as unsigned/guarded and retried."""
import random,sys,os,subprocess,json
import iigs
from concurrent.futures import ThreadPoolExecutor as TP
CFG={'O0':['-O0'],'O1':['-O1'],'O2':['-O2'],'Os':['-Os'],'Oz':['-Oz'],'O3':['-O3'],'O2basic':['-O2','-mllvm','-regalloc=basic'],'O2dbr':['-O2','-mllvm','-w65816-dbr-safe-ptrs']}
TY={'i8':('signed char',8,1),'u8':('unsigned char',8,0),'i16':('int',16,1),'u16':('unsigned int',16,0),'i32':('long',32,1),'u32':('unsigned long',32,0),'i64':('long long',64,1),'u64':('unsigned long long',64,0)}
HT={'i8':'int8_t','u8':'uint8_t','i16':'int16_t','u16':'uint16_t','i32':'int32_t','u32':'uint32_t','i64':'int64_t','u64':'uint64_t'}
SUF={'i16':'','u16':'U','i32':'L','u32':'UL','i64':'LL','u64':'ULL'}
def prom(t): return 'i16' if TY[t][1]<16 else t
def common(a,b):
    a,b=prom(a),prom(b); w=max(TY[a][1],TY[b][1])
    return ('i' if not((a[0]=='u' and TY[a][1]==w) or (b[0]=='u' and TY[b][1]==w)) else 'u')+str(w)
X=int(os.environ.get('X','0')); SW=int(os.environ.get('SW','0'))
class G:
    def __init__(s,seed,safe,size):
        s.r=random.Random(seed); s.safe=safe; s.id=0; s.size=size; s.T=[]; s.H=[]; s.nv=0; s.funcs=[]; s.loop=0; s.ind=0; s.depthcalls=0
    def nid(s): s.id+=1; return s.id
    def ty(s): return s.r.choice(['i8','u8','i16','i16','i16','u16','u16','u16','i32','u32','i32','u32','i64','u64'][:14 if s.r.random()<.35 else 12])
    def const(s,t=None):
        t=t or s.ty(); t=prom(t); n,b,sg=TY[t]
        c=s.r.choice([0,1,2,3,4,5,7,8,10,15,16,24,31,32,40,63,64,100,127,128,200,255,256,257,320,512,1000,1024,4095,0x7fff,0x8000,0xff00,0xffff,0x10000,0x12345,0x7fffffff,0x80000000,0xffffffff,s.r.getrandbits(b)])
        c&=(1<<(b-sg))-1
        if sg and s.r.random()<.3: return (f'(-{c}{SUF[t]})',f'(({HT[t]})-{c}LL)',t)
        return (f'{c}{SUF[t]}',f'(({HT[t]}){c}ULL)',t)
    # expr -> (target text, host text, type)
    def var(s,sc):
        v=s.r.choice(sc); return (v[0],v[1],v[2])
    def lval(s,sc,d=0):
        k=s.r.random()
        if k<.6 or not s.arrs: return s.var([v for v in sc if v[3]])
        return s.arr(sc,d)
    def arr(s,sc,d):
        a=s.r.choice(s.arrs); i=s.expr(sc,max(0,d-1)) if s.r.random()<.5 else s.var(sc)
        n=a[3]; # power of two length
        it=f'({i[0]})&{n-1}'; ih=f'(unsigned)({i[1]})&{n-1}'
        return (f'{a[0]}[{it}]'+a[4],f'{a[1]}[{ih}]'+a[4],a[2])
    def expr(s,sc,d):
        r=s.r; k=r.random()
        if d<=0 or k<.12:
            q=r.random()
            if q<.62: return s.var(sc)
            if q<.8 and s.arrs: return s.arr(sc,0)
            return s.const()
        if k<.20:
            a=s.expr(sc,d-1); t=s.ty(); return (f'({TY[t][0]})({a[0]})',f'({HT[t]})({a[1]})',t)
        if k<.27:
            a=s.expr(sc,d-1); t=prom(a[2]); i=s.nid(); o=r.choice('-~!')
            if o=='!': return (f'(!{a[0]})',f'((int16_t)!{a[1]})','i16')
            if o=='~': return (f'(~{a[0]})',f'(({HT[t]})~{a[1]})',t)
            if t[0]=='i':
                if i in s.safe: u='u'+t[1:]; return (f'(-({TY[u][0]})({a[0]}))',f'(({HT[u]})(0-(uint64_t)({a[1]})))',u)
                return (f'(-({a[0]}))',f'NEG_{t}({i},{a[1]})',t)
            return (f'(-({a[0]}))',f'(({HT[t]})(0-(uint64_t)({a[1]})))',t)
        if k<.34:
            c=s.cond(sc,d-1); a=s.expr(sc,d-1); b=s.expr(sc,d-1); t=common(a[2],b[2]); return (f'({c[0]}?{a[0]}:{b[0]})',f'(({HT[t]})({c[1]}?({HT[t]})({a[1]}):({HT[t]})({b[1]})))',t)
        if k<.42: return s.cond(sc,d)
        if k<.47 and s.funcs and s.depthcalls<2:
            f=r.choice(s.funcs); s.depthcalls+=1; A=[s.expr(sc,d-2) for _ in f[2]]; s.depthcalls-=1
            return (f[0]+'('+','.join(a[0] for a in A)+')',f[0]+'('+','.join(f'({HT[t]})({a[1]})' for a,t in zip(A,f[2]))+')',f[1])
        a=s.expr(sc,d-1)
        if r.random()<.42: b=s.const(a[2] if r.random()<.7 else None)
        else: b=s.expr(sc,d-1)
        o=r.choice('+-+-*&|^&|^/%<><>'); i=s.nid(); t=common(a[2],b[2])
        if o in '<>':
            t=prom(a[2]); w=TY[t][1]; op=o*2
            if r.random()<.6: c=r.randrange(w); b=(str(c),str(c),'i16')
            else: b=(f'(({b[0]})&{w-1})',f'((int)(({b[1]})&{w-1}))','i16')
            if o=='>': return (f'({a[0]}>>{b[0]})',f'(({HT[t]})(({HT[t]})({a[1]})>>{b[1]}))',t)
            if t[0]=='i':
                if i in s.safe: u='u'+t[1:]; return (f'(({TY[u][0]})({a[0]})<<{b[0]})',f'(({HT[u]})(({HT[u]})({a[1]})<<{b[1]}))',u)
                return (f'({a[0]}<<{b[0]})',f'SHL_{t}({i},{a[1]},{b[1]})',t)
            return (f'({a[0]}<<{b[0]})',f'(({HT[t]})((uint64_t)({HT[t]})({a[1]})<<{b[1]}))',t)
        if o in '/%':
            if i in s.safe:
                u='u'+t[1:]; return (f'(({TY[u][0]})({a[0]}){o}(({TY[u][0]})({b[0]})|1))',f'(({HT[u]})(({HT[u]})({a[1]}){o}({HT[u]})(({HT[u]})({b[1]})|1)))',u)
            return (f'({a[0]}{o}{b[0]})',f'{"DIV" if o=="/" else "MOD"}_{t}({i},{a[1]},{b[1]})',t)
        if o in '&|^': return (f'({a[0]}{o}{b[0]})',f'(({HT[t]})(({HT[t]})({a[1]}){o}({HT[t]})({b[1]})))',t)
        nm={'+':'ADD','-':'SUB','*':'MUL'}[o]
        if t[0]=='i':
            if i in s.safe:
                u='u'+t[1:]; return (f'(({TY[u][0]})({a[0]}){o}({TY[u][0]})({b[0]}))',f'(({HT[u]})((uint64_t)({HT[u]})({a[1]}){o}(uint64_t)({HT[u]})({b[1]})))',u)
            return (f'({a[0]}{o}{b[0]})',f'{nm}_{t}({i},{a[1]},{b[1]})',t)
        return (f'({a[0]}{o}{b[0]})',f'(({HT[t]})((uint64_t)({HT[t]})({a[1]}){o}(uint64_t)({HT[t]})({b[1]})))',t)
    def cond(s,sc,d):
        r=s.r; a=s.expr(sc,d-1)
        if r.random()<.2 and d>1:
            b=s.cond(sc,d-1); a=s.cond(sc,d-1); o=r.choice(['&&','||']); return (f'({a[0]}{o}{b[0]})',f'((int16_t)({a[1]}{o}{b[1]}))','i16')
        b=s.const(a[2]) if r.random()<.5 else s.expr(sc,d-1); t=common(a[2],b[2]); o=r.choice(['<','<=','>','>=','==','!='])
        return (f'({a[0]}{o}{b[0]})',f'((int16_t)(({HT[t]})({a[1]}){o}({HT[t]})({b[1]})))','i16')
    def out(s,t,h=None): s.T.append(' '*s.ind+t); s.H.append(' '*s.ind+(t if h is None else h))
    def assign(s,sc,d):
        l=s.lval(sc,1); r=s.r
        if r.random()<.35:
            o=r.choice('+-^&|'); e=s.expr(sc,d); u='u'+str(max(16,TY[l[2]][1])); i=s.nid(); t=common(l[2],e[2])
            if o in '+-' and t[0]=='i': e=(f'({TY["u"+t[1:]][0]})({e[0]})',f'({HT["u"+t[1:]]})({e[1]})','u'+t[1:]); t=common(l[2],e[2])
            # the right side first, as clang does: a call in it can change the index on the left
            s.out(f'{l[0]}{o}={e[0]};',f'{{{HT[t]} v_=({HT[t]})({e[1]});{HT[l[2]]}*p_=&{l[1]};*p_=({HT[l[2]]})((uint64_t)({HT[t]})*p_{o}(uint64_t)v_);}}' if '.' not in l[1].split(']')[-1] or 1 else '')
            return
        e=s.expr(sc,d); s.out(f'{l[0]}={e[0]};',f'{l[1]}=({HT[l[2]]})({e[1]});')
    def block(s,sc,d,n):
        sc=list(sc)
        for _ in range(n): s.stmt(sc,d)
    def stmt(s,sc,d):
        r=s.r; k=r.random()
        if SW and r.random()<.35: k=.9 if s.loop else .8
        if k<.16:
            t=s.ty(); e=s.expr(sc,2); s.nv+=1; v=f'v{s.nv}'; s.out(f'{TY[t][0]} {v}={e[0]};',f'{HT[t]} {v}=({HT[t]})({e[1]});'); sc.append((v,v,t,1)); return
        if k<.55 or d<=0: return s.assign(sc,r.choice([1,2,2,3]))
        if k<.72:
            c=s.cond(sc,2); s.out(f'if({c[0]}){{',f'if({c[1]}){{'); s.ind+=1; s.block(sc,d-1,r.randint(1,3)); s.ind-=1
            if r.random()<.5: s.out('}else{'); s.ind+=1; s.block(sc,d-1,r.randint(1,2)); s.ind-=1
            s.out('}'); return
        if k<.88 and s.loop<2:
            s.nv+=1; v=f'i{s.nv}'; t=r.choice(['i16','u16','u8','i32','i16','u32']); n=r.choice([2,3,5,8,9,13]); f=r.random()
            if f<.6: st=r.choice([1,1,1,2,3]); s.out(f'for({TY[t][0]} {v}=0;{v}<{n};{v}+={st}){{',f'for({HT[t]} {v}=0;{v}<{n};{v}+={st}){{')
            elif f<.8: s.out(f'for({TY[t][0]} {v}={n};{v}!=0;{v}--){{',f'for({HT[t]} {v}={n};{v}!=0;{v}--){{')
            else: s.out(f'for({TY[t][0]} {v}={n};{v}>0;--{v}){{',f'for({HT[t]} {v}={n};{v}>0;--{v}){{')
            s.loop+=1; s.ind+=1; s2=sc+[(v,v,t,0)]*2; s.block(s2,d-1,r.randint(1,4))
            if r.random()<.2: c=s.cond(s2,1); w=r.choice(['break','continue']); s.out(f'if({c[0]}){w};',f'if({c[1]}){w};'); s.block(s2,0,1)
            s.ind-=1; s.loop-=1; s.out('}'); return
        if k<.95:
            e=s.expr(sc,1); m=r.choice([3,7,15]); s.out(f'switch(({e[0]})&{m}){{',f'switch(({e[1]})&{m}){{'); s.ind+=1
            for c in r.sample(range(m+1),r.randint(2,min(8,m+1))): s.out(f'case {c}:'); s.assign(sc,1); (r.random()<.75) and s.out('break;')
            if r.random()<.7: s.out('default:'); s.assign(sc,1)
            s.ind-=1; s.out('}'); return
        s.assign(sc,2)
    def prog(s):
        r=s.r; gl=[]; s.arrs=[]; chk=[]
        for i in range(r.randint(4,8)):
            t=s.ty(); c=s.const(t); q=r.choice(['','static ','volatile ','static '])
            s.out(f'{q}{TY[t][0]} g{i}={c[0]};',f'static {q.replace("static ","")}{HT[t]} g{i}={c[1]};'); v=q.startswith('vol'); gl.append((f'g{i}',f'g{i}',t,0 if v else 1)); chk.append((f'g{i}',t))
        fl=[(f'm{i}',s.ty()) for i in range(r.randint(2,6))]
        s.out('struct S{'+''.join(f'{TY[t][0]} {n};' for n,t in fl)+'};','struct S{'+''.join(f'{HT[t]} {n};' for n,t in fl)+'};')
        n=r.choice([4,8]); s.out(f'struct S sa[{n}];',f'static struct S sa[{n}];')
        for m,t in fl: s.arrs.append(('sa','sa',t,n,'.'+m)); chk+= [(f'sa[{j}].{m}',t) for j in range(n)]
        s.sn=n; s.fl=fl
        if X:
            B=''.join(f'c.{m}{o}=b.{m2};' for m,_ in fl for m2,_ in [r.choice(fl)] for o in [r.choice('^|&')]); m0=fl[0][0]
            s.out(f'__attribute__((noinline)) static struct S mix(struct S a,int k,struct S b){{struct S c=a;{B}c.{m0}^=k;return c;}}',f'__attribute__((noinline)) static struct S mix(struct S a,int16_t k,struct S b){{struct S c=a;{B}c.{m0}^=k;return c;}}')
        for i in range(r.randint(1,3)):
            t=s.ty(); n=r.choice([4,8,16,32]); s.out(f'{TY[t][0]} a{i}[{n}]={{1,2,3}};',f'static {HT[t]} a{i}[{n}]={{1,2,3}};'); s.arrs+=[(f'a{i}',f'a{i}',t,n,'')]*3; chk+=[(f'a{i}[{j}]',t) for j in range(n)]
        for f in range(s.size):
            rt=s.ty(); ps=[s.ty() for _ in range(r.randint(0,5))]; inl=r.choice(['__attribute__((noinline)) ','static ','__attribute__((noinline)) static '])
            s.out(f'{inl}{TY[rt][0]} f{f}('+(','.join(f'{TY[t][0]} p{i}' for i,t in enumerate(ps)) or 'void')+'){',f'{inl if "static" in inl else "static "+inl}{HT[rt]} f{f}('+(','.join(f'{HT[t]} p{i}' for i,t in enumerate(ps)) or 'void')+'){')
            s.ind=1; sc=gl+[(f'p{i}',f'p{i}',t,1) for i,t in enumerate(ps)]*2
            for _ in range(r.randint(1,3)):
                t=s.ty(); c=s.const(t); s.nv+=1; v=f'v{s.nv}'; s.out(f'{TY[t][0]} {v}={c[0]};',f'{HT[t]} {v}=({HT[t]}){c[1]};'); sc+=[(v,v,t,1)]*2
            save=list(s.arrs)
            if X:
                for q_ in range(r.randint(0,2)):
                    t=s.ty(); n=r.choice([4,16,32,64]); s.nv+=1; v=f'l{s.nv}'; s.out(f'{TY[t][0]} {v}[{n}]={{3,2,1}};',f'{HT[t]} {v}[{n}]={{3,2,1}};'); s.arrs+=[(v,v,t,n,'')]*3
                if r.random()<.5:
                    g=r.choice([a for a in save if not a[4]]); s.nv+=1; v=f'q{s.nv}'; h=g[3]//2; s.out(f'{TY[g[2]][0]}*{v}={g[0]}+{h};',f'{HT[g[2]]}*{v}={g[1]}+{h};'); s.arrs+=[(v,v,g[2],h,'')]*3
                    if r.random()<.5: s.nv+=1; w=f'q{s.nv}'; s.out(f'{TY[g[2]][0]}*{w}={g[0]}+{g[3]-1};',f'{HT[g[2]]}*{w}={g[1]}+{g[3]-1};'); s.arrs+=[(w+'[0-1]+0*0'if 0 else v,v,g[2],h,'')]
                if r.random()<.6:
                    n=s.sn; s.nv+=1; v=f't{s.nv}'; i,j=r.randrange(n),r.randrange(n); m,t=r.choice(s.fl); s.out(f'struct S {v}=sa[{i}];'); s.arrs+=[('(&'+v+')','(&'+v+')',t,1,'.'+m)]*2
                    s.out(f'{v}=mix({v},{r.randrange(-9,99)},sa[{j}]);'); 
                    if r.random()<.6: s.out(f'sa[{j}]={v};')
            for _ in range(r.randint(3,8)): s.stmt(sc,2)
            s.arrs=save
            e=s.expr(sc,2); s.out(f'return {e[0]};',f'return ({HT[rt]})({e[1]});'); s.ind=0; s.out('}'); s.funcs.append((f'f{f}',rt,ps))
        s.out('int main(void){','int main_SEED(void){'); s.ind=1
        for rep in range(3):
            for f in s.funcs:
                A=[s.const(t) for t in f[2]]; s.out(f'out({f[0]}('+','.join(a[0] for a in A)+'));',f'out({f[0]}('+','.join(f'({HT[t]}){a[1]}' for a,t in zip(A,f[2]))+'));')
        for c,t in chk: s.out(f'out({c});')
        s.out('return 0;'); s.ind=0; s.out('}')
        return '\n'.join(s.T)+'\n','\n'.join(s.H)+'\n'
PT='''#include <stdio.h>
static void out(unsigned long long v){printf("%08lx%08lx\\n",(unsigned long)(v>>32),(unsigned long)v);}
'''
PH='''#include <stdio.h>
#include <stdint.h>
static void out(uint64_t v){printf("%08x%08x\\n",(unsigned)(v>>32),(unsigned)v);}
static void ub(int i){fprintf(stderr,"%d\\n",i);}
'''
for _t in('i16','i32','i64'):
    _h=HT[_t]; _w=_t[1:]
    PH+=f'''static {_h} ADD_{_t}(int i,{_h} a,{_h} b){{{_h} r;if(__builtin_add_overflow(a,b,&r))ub(i);return r;}}
static {_h} SUB_{_t}(int i,{_h} a,{_h} b){{{_h} r;if(__builtin_sub_overflow(a,b,&r))ub(i);return r;}}
static {_h} MUL_{_t}(int i,{_h} a,{_h} b){{{_h} r;if(__builtin_mul_overflow(a,b,&r))ub(i);return r;}}
static {_h} NEG_{_t}(int i,{_h} a){{{_h} r;if(__builtin_sub_overflow(({_h})0,a,&r))ub(i);return r;}}
static {_h} DIV_{_t}(int i,{_h} a,{_h} b){{if(b==0||(b==-1&&a==INT{_w}_MIN)){{ub(i);return 0;}}return a/b;}}
static {_h} MOD_{_t}(int i,{_h} a,{_h} b){{if(b==0||(b==-1&&a==INT{_w}_MIN)){{ub(i);return 0;}}return a%b;}}
static {_h} SHL_{_t}(int i,{_h} a,int b){{if(a<0||a>(INT{_w}_MAX>>b))ub(i);return ({_h})((uint64_t)a<<b);}}
static u{_h} DIV_u{_w}(int i,u{_h} a,u{_h} b){{if(b==0){{ub(i);return 0;}}return a/b;}}
static u{_h} MOD_u{_w}(int i,u{_h} a,u{_h} b){{if(b==0){{ub(i);return 0;}}return a%b;}}
'''
def prepare(seeds,size,d,W):
    """host-run all programs from one executable per round (macOS scans every new binary)"""
    safe={x:set() for x in seeds}; todo=list(seeds); done={}; hdr=f'{d}/ph{os.getpid()}.h'; open(hdr,'w').write(PH)
    for rnd in range(14):
        if not todo: break
        src={}; objs=[]
        def cc(x):
            t,h=G(x,safe[x],size).prog(); p=f'{d}/h{x}'; open(p+'.c','w').write(h.replace('main_SEED',f'main_{x}'))
            rc,o=iigs.sh(['/usr/bin/clang','-O1','-w','-fbracket-depth=2000','-include',hdr,'-c',p+'.c','-o',p+'.o'],60)
            os.unlink(p+'.c'); return x,t,(None if rc==0 else o[:400])
        with TP(W) as ex: R=list(ex.map(cc,todo))
        ok=[]
        for x,t,e in R:
            if e: done[x]=(None,'hostcc '+e)
            else: ok.append(x); src[x]=t
        m=f'{d}/hm{os.getpid()}'; open(m+'.c','w').write('#include <stdlib.h>\n'+''.join(f'int main_{x}(void);\n' for x in ok)+'int main(int c,char**v){switch(atoi(v[1])){'+''.join(f'case {x}:return main_{x}();' for x in ok)+'}return 99;}')
        subprocess.run(['/usr/bin/clang','-w',m+'.c',*[f'{d}/h{x}.o' for x in ok],'-o',m],check=True)
        def rn(x):
            try: return x,subprocess.run([m,str(x)],capture_output=True,text=True,timeout=6 if x!=ok[0] else 60)
            except subprocess.TimeoutExpired: return x,None
        first=[rn(ok[0])]
        with TP(W) as ex: Q=first+list(ex.map(rn,ok[1:]))
        todo=[]
        for x,r in Q:
            if r is None: done[x]=(None,'hosttimeout'); continue
            if r.returncode: done[x]=(None,f'hostrc {r.returncode}'); continue
            bad={int(z) for z in r.stderr.split()}
            if not bad-safe[x]: done[x]=(PT+src[x],r.stdout)
            else: safe[x]|=bad; todo.append(x)
        for x in ok: os.unlink(f'{d}/h{x}.o')
        os.unlink(m); os.unlink(m+'.c')
    os.unlink(hdr)
    for x in todo: done[x]=(None,'unsafe')
    return done
def one(a):
    seed,cfgs,size=a; d=iigs.S+'/w/fz'; src,exp=HOST[seed]
    if src is None: return seed,[('gen',exp)]
    p=f'{d}/s{seed}'; open(p+'.c','w').write(src); R=[]
    for c in cfgs:
        rc,o=iigs.compile(p+'.c',p+'.o',CFG[c],40)
        if rc:
            import re; m=re.search(r"(ran out of registers.*|error in backend.*|.*unhandled.*|Assertion.*)",o); R.append((c,'CC',str(rc)+' '+(m.group(1) if m else o[:200])[:160])); continue
        rc,o=iigs.link([p+'.o'],p)
        if rc: R.append((c,'LINK',o[-150:])); continue
        rc,o,cyc=iigs.run(p,30); R.append((c,'ok' if o==exp and rc==0 else 'WRONG',cyc if o==exp and rc==0 else f'rc={rc} firstdiff={next((i for i,(x,y) in enumerate(zip(o.split(),exp.split())) if x!=y),"len")}'))
    iigs.clean(p)
    if all(r[1]=='ok' for r in R): os.unlink(p+'.c')
    else: open(p+'.exp','w').write(exp)
    return seed,R
if __name__=='__main__':
    s0,n,cf,W=int(sys.argv[1]),int(sys.argv[2]),sys.argv[3].split(','),int(sys.argv[4]); size=int(sys.argv[5]) if len(sys.argv)>5 else 3
    os.makedirs(iigs.S+'/w/fz',exist_ok=True); os.makedirs(iigs.S+'/results',exist_ok=True); from collections import Counter; C=Counter(); res={}
    import time; t0=time.time(); HOST=prepare(list(range(s0,s0+n)),size,iigs.S+'/w/fz',W); print(f'host {time.time()-t0:.0f}s')
    with TP(W) as ex:
        for seed,R in ex.map(one,[(s,cf,size) for s in range(s0,s0+n)]):
            res[seed]=R
            for r in R: C[(r[0],r[1])]+=1
            if any(r[1]!='ok' for r in R) and '-q' not in sys.argv: print(seed,[(r[0],r[1],r[2] if r[1]!='ok' else '') for r in R if r[1]!='ok'] if R[0][0]!='gen' else R)
    json.dump(res,open(f'{iigs.S}/results/fuzz.{s0}.{n}.{size}.json','w')); print(dict(C))
