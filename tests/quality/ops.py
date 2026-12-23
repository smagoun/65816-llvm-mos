"""ops.py CONFIGS(comma) WORKERS : every int type pair x operator x {vv,vc,cv} x {value,branch}, expected from a Python model of C with 16-bit int"""
import iigs,sys,os,random,itertools
from concurrent.futures import ThreadPoolExecutor as TP
CFG={'O0':['-O0'],'O1':['-O1'],'O2':['-O2'],'Os':['-Os'],'O2basic':['-O2','-mllvm','-regalloc=basic'],'O2dbr':['-O2','-mllvm','-w65816-dbr-safe-ptrs']}
TY={'i8':('signed char',8,1),'u8':('unsigned char',8,0),'i16':('int',16,1),'u16':('unsigned',16,0),'i32':('long',32,1),'u32':('unsigned long',32,0),'i64':('long long',64,1),'u64':('unsigned long long',64,0)}
def wrap(v,b,s):
    v&=(1<<b)-1
    return v-(1<<b) if s and v>>(b-1) else v
def lit(v,t):
    if v is None: return '0'
    n,b,s=TY[t]
    if b==64: return f'(({n})0x{v&(2**64-1):x}ULL)'
    return f'(({n})0x{v&(2**b-1):x}UL)' if v<0 else f'(({n}){v}UL)'
def vals(t):
    n,b,s=TY[t]; lo,hi=(-(1<<(b-1)),(1<<(b-1))-1) if s else (0,(1<<b)-1)
    c=[0,1,2,3,5,7,10,15,16,31,100,127,128,129,255,256,257,1000,0x7fff,0x8000,0x8001,0xffff,0x10000,0x12345,0xfffeff,0x1000000,0x7fffffff,0x80000000,0xffffffff,0x100000000,0x123456789abcdef0,lo,lo+1,hi,hi-1]
    c+=[-x for x in c]; return sorted({x for x in c if lo<=x<=hi})
def prom(t):
    n,b,s=TY[t]; return (16,1) if b<16 else (b,s)
def ev(op,a,ta,b,tb):
    pa,pb=prom(ta),prom(tb)
    if op in('<<','>>'):
        w,s=pa
        if not 0<=b<w: return None
        if op=='>>': return a>>b,(w,s)
        if s and (a<0 or (a<<b)>>w): return None
        return wrap(a<<b,w,s),(w,s)
    w=max(pa[0],pb[0]); s=int(not((pa==(w,0)) or (pb==(w,0))))
    a=wrap(a,w,s); b=wrap(b,w,s)
    if op in('<','<=','>','>=','==','!='): return int({'<':a<b,'<=':a<=b,'>':a>b,'>=':a>=b,'==':a==b,'!=':a!=b}[op]),(16,1)
    if op in '/%':
        if b==0: return None
        q=abs(a)//abs(b); q=-q if (a<0)!=(b<0) else q
        r=q if op=='/' else a-q*b
        if s and wrap(q,w,s)!=q: return None
    else: r={'+':a+b,'-':a-b,'*':a*b,'&':a&b,'|':a|b,'^':a^b}[op]
    x=wrap(r,w,s)
    if s and x!=r: return None
    return x,(w,s)
OPS=['+','-','*','/','%','&','|','^','<<','>>','<','<=','>','>=','==','!=']
RT={(16,1):'i16',(16,0):'u16',(32,1):'i32',(32,0):'u32',(64,1):'i64',(64,0):'u64'}
def gen(ta,tb,part):
    rng=random.Random(ta+tb+str(part)); L=['#include <stdio.h>','int bad;static void F(int id,int k){if(bad++<12)printf("BAD %d %d\\n",id,k);}']; M=[]; N=[]; id=0
    A,B=TY[ta][0],TY[tb][0]; va,vb=vals(ta),vals(tb)
    for op in OPS[part::16]:
        cmp=op in('<','<=','>','>=','==','!=')
        def emit(form,c,cases):
            nonlocal id
            if not cases: return
            rt=RT[cases[0][3]]; R=TY[rt][0]
            for br in ((0,1) if cmp else (0,)):
                id+=1
                ar={'vv':f'{A} a,{B} b','vc':f'{A} a','cv':f'{B} b'}[form]
                e={'vv':f'a {op} b','vc':f'a {op} {lit(c,tb)}','cv':f'{lit(c,ta)} {op} b'}[form]
                L.append(f'__attribute__((noinline)) {R} f{id}({ar}){{'+(f'if({e})return 1;return 0;' if br else f'return {e};')+'}')
                M.append(f'static const struct{{{A} a;{B} b;{R} r;}} t{id}[]={{'+','.join('{%s,%s,%s}'%(lit(a,ta),lit(b,tb),lit(r,rt)) for a,b,r,_ in cases)+'};')
                cl={'vv':f't{id}[k].a,t{id}[k].b','vc':f't{id}[k].a','cv':f't{id}[k].b'}[form]
                M.append(f'static void g{id}(void){{for(int k=0;k<{len(cases)};k++)if(f{id}({cl})!=t{id}[k].r)F({id},k);}}'); N.append((id,f'{ta} {op} {tb} {form} c={c} br={br}'))
        def cs(ps): return [(a,b,*e) for a,b in ps for e in [ev(op,a,ta,b,tb)] if e]
        allp=list(itertools.product(va,vb)); rng.shuffle(allp)
        emit('vv',None,cs(allp)[:60])
        for c in rng.sample(vb,min(9,len(vb))): emit('vc',c,cs([(a,c) for a in rng.sample(va,min(12,len(va)))]))
        for c in rng.sample(va,min(5,len(va))): emit('cv',c,cs([(c,b) for b in rng.sample(vb,min(12,len(vb)))]))
    return '\n'.join(L+M)+'\nint main(void){'+''.join(f'g{i}();' for i,_ in N)+'return bad?1:0;}\n',dict(N)
def one(j):
    ta,tb,part,cfg=j; d=iigs.S+'/w/ops'; os.makedirs(d,exist_ok=True); n=f'{d}/{ta}_{tb}_{part}_{cfg}'
    src,N=gen(ta,tb,part); open(n+'.c','w').write(src)
    rc,o=iigs.compile(n+'.c',n+'.o',CFG[cfg],120)
    if rc: return j,'compile',o[-300:],N
    rc,o=iigs.link([n+'.o'],n)
    if rc: return j,'link',o[-300:],N
    rc,o,c=iigs.run(n,5); iigs.clean(n); return j,rc,o,N
if __name__=='__main__':
    cf=sys.argv[1].split(','); W=int(sys.argv[2]); TA=sys.argv[3].split(','); jobs=[(a,b,p,c) for c in cf for a in TY for b in TY for p in range(16) if a in TA]; nf=0; nt=0; ff=[]
    with TP(W) as p:
        for j,rc,o,N in p.map(one,jobs):
            nt+=len(N)
            if rc!=0:
                nf+=1; ff.append((j,rc,[N.get(int(l.split()[1]),'?')+' k'+l.split()[2] for l in o.split('\n') if l.startswith('BAD')] or o[-200:]))
                if 0: print(*j,rc,'; '.join((N.get(int(l.split()[1]),'?')+' #'+l.split()[2]) if l.startswith('BAD') else l[:200] for l in o.split('\n')[:6] if l))
    print(cf,'files',len(jobs),'functions',nt,'files with failures',nf)
    import json; json.dump(ff,open(iigs.S+'/results/ops.'+sys.argv[1]+'.'+TA[0]+'.json','w'))
