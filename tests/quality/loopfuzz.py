# loopfuzz.py SEED COUNT CFGS WORKERS: random loops over arrays, every index in
# range by construction; each config must print what -O0 prints.
import sys,os,random; sys.path.insert(0,os.path.dirname(os.path.abspath(__file__)))
import iigs
from concurrent.futures import ThreadPoolExecutor as TP
CF={'O0':['-O0'],'O1':['-O1'],'O2':['-O2'],'Os':['-Os'],'O3':['-O3'],'O2basic':['-O2','-mllvm','-regalloc=basic']}
D=iigs.S+'/loopfuzz'; os.makedirs(D,exist_ok=True)
ET=['signed char','unsigned char','int','unsigned','long','unsigned long']
def gen(seed):
    R=random.Random(seed); pre=[]; fns=[]; arrs=[]; calls=[]
    def arr(need,et=None):  # a global with at least need elements: name, element type, size
        c=[a for a in arrs if a[2]>=need and (et is None or a[1]==et)]
        if c and R.random()<.75: return R.choice(c)
        a=(f'g{len(arrs)}',et or R.choice(ET),need+R.choice([0,0,1,7])); arrs.append(a); return a
    for f in range(5):
        nest=R.choice([1,1,1,2,2]); vs='ijk'[:nest]; rng={}; params=[]; args=[]; loops=[]; opened=[]
        for v in vs:
            t=R.choice(['int','int','unsigned','long','signed char','unsigned char','int']); up=R.random()<.7
            step=R.choice([1,1,1,2,3,5]); n=R.randint(1,14 if nest==2 else 40); lo=R.choice([0,0,0,1,2,R.randint(0,20)])
            if up is False and t.startswith('unsigned'): lo=max(lo,step)  # keeps v>=lo a test that fails
            if 'char' in t: n=min(n,(118-lo)//step+1)  # the counter's type holds every value it takes
            hi=lo+(n-1)*step; rng[v]=(lo,hi)
            def val(x,vary=0):  # a constant, or an argument
                if R.random()<.5 and vary==0: return str(x)
                p=f'p{len(params)}'; params.append(f'{t} {p}'); args.append(str(x)); return p
            st=str(step) if R.random()<.7 else val(step)
            if up: loops.append(f'for({v}={val(lo)};{v}<{val(hi+R.randint(1,step))};{v}+={st})')
            elif R.random()<.5 and lo>=1: loops.append(f'for({v}={val(hi)};{v}>{val(max(lo-R.randint(1,step),0))};{v}-={st})')
            else: loops.append(f'for({v}={val(hi)};{v}>={val(lo)};{v}-={st})')
            if not up and loops[-1].count('>=')==0: rng[v]=(0,hi)
            opened.append(f'{t} {v};')
        def index():
            c={v:R.choice([1,1,1,2,3,4]) if R.random()<.8 else 0 for v in vs}
            if not any(c.values()): c[R.choice(vs)]=1
            if nest==2 and R.random()<.5: c['i']=R.choice([8,10,1])
            lo=sum(c[v]*rng[v][0] for v in vs); hi=sum(c[v]*rng[v][1] for v in vs)
            b=R.choice([0,0,0,-lo,1,-1,2,R.randint(-lo,9)]); b=max(b,-lo)
            if hi+b+1>220: return index()
            e='+'.join((f'{c[v]}*' if c[v]>1 else '')+v for v in vs if c[v])+(f'{b:+d}' if b else '')
            return e,hi+b+1
        ptrs={}
        def ref():
            e,need=index(); a=arr(need)
            if R.random()<.35:  # through a pointer argument
                if a[0] not in ptrs: ptrs[a[0]]=f'q{len(ptrs)}'
                return f'{ptrs[a[0]]}[{e}]'
            return f'{a[0]}[{e}]'
        def rv(): return R.choice([ref,ref,lambda:R.choice(vs),lambda:f"({R.randint(-99,999)})"])()
        def expr(): return f'((unsigned){rv()}{R.choice(["+","-","^","&","|"])}{rv()})' if R.random()<.7 else rv()
        def stmt():
            k=R.random()
            if k<.45: s=f'{ref()}={expr()};'
            elif k<.6: s=f'{ref()}{R.choice(["+=","^=","|="])}(unsigned){expr()};'
            elif k<.85: s=f's+={expr()};'
            elif k<.93: s=f's+=h({rv()});'
            else: s=f'if((s&{R.choice([63,127])})==5){R.choice(["break","continue"])};'
            return s if R.random()<.75 else f'if({expr()}{R.choice(["<",">","==","!="])}{rv()}){{{s}{stmt() if R.random()<.3 else ""}}}'
        body=''.join(stmt() for _ in range(R.randint(1,4)))
        # break and continue on the innermost loop only: the counters stay in range
        code=loops[-1]+'{'+body+'}'
        for l in reversed(loops[:-1]):
            code=l+'{'+code+'}'
        ps=params+[f'{next(a[1] for a in arrs if a[0]==g)}*{q}' for g,q in ptrs.items()]; al=args+list(ptrs)
        fns.append(f'N unsigned long f{f}({",".join(ps) or "void"}){{{"".join(opened)}unsigned long s=0;{code}return s;}}')
        calls.append(f'printf("{f} %lx ",f{f}({",".join(al)}));sum();')
    g=''.join(f'{t} {n}[{z}];\n' for n,t,z in arrs)
    init=''.join(f'for(i=0;i<{z};i++){n}[i]=(i*{R.randint(3,9999)}u)>>{R.randint(0,5)};' for n,t,z in arrs)
    chk=''.join(f'for(i=0;i<{z};i++)c=c*33+(unsigned long){n}[i];' for n,t,z in arrs)
    return f'#include <stdio.h>\n#define N __attribute__((noinline))\n{g}N int h(int x){{return x^3;}}\n'+'\n'.join(fns)+f'\nN void sum(void){{unsigned i;unsigned long c=7;{chk}printf("%lx\\n",c);}}\nint main(void){{unsigned i;{init}\n'+'\n'.join(calls)+'\nreturn 0;}\n'
def one(a):
    seed,cfgs=a; p=f'{D}/{seed}'; open(p+'.c','w').write(gen(seed)); out={}
    for c in ['O0']+cfgs:
        rc,o=iigs.compile(p+'.c',f'{p}_{c}.o',CF[c]+['-fno-strict-aliasing'])
        if rc: out[c]='cc '+o[-200:]; continue
        rc,o=iigs.link([f'{p}_{c}.o'],f'{p}_{c}')
        if rc: out[c]='ln '+o[-200:]; continue
        rc,o,cy=iigs.run(f'{p}_{c}',60); out[c]=o.strip() if cy is not None else f'run {rc}'+o[-100:]
    bad={c:v for c,v in out.items() if v!=out['O0'] or v[:3] in('cc ','ln ','run')}
    if not bad:
        for x in os.listdir(D):
            if x.startswith(f'{seed}_') or x==f'{seed}.c': os.remove(f'{D}/{x}')
    return seed,out['O0'],bad
if __name__=='__main__':
    s,n=int(sys.argv[1]),int(sys.argv[2]); cfgs=sys.argv[3].split(','); nb=0
    with TP(int(sys.argv[4])) as e:
        for seed,ref,bad in e.map(one,[(i,cfgs) for i in range(s,s+n)]):
            for c,v in bad.items():
                nb+=1; d=next((f'{x!r} for {y!r}' for x,y in zip(v.split('\n'),ref.split('\n')) if x!=y),v[:200]); print(seed,c,d,flush=True)
    print(f'{n} programs, 5 loops each: {nb} differences')
