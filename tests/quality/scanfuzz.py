# scanfuzz.py SEED COUNT CFGS WORKERS: random quicksort-like nests: indexes that
# walk through inner scan loops and carry on from there in the loop outside.
# Every index stays in range by construction; each config must print what -O0
# prints.
import sys,os,random; sys.path.insert(0,os.path.dirname(os.path.abspath(__file__)))
import iigs, loopfuzz
from concurrent.futures import ThreadPoolExecutor as TP
D=iigs.S+'/scanfuzz'; os.makedirs(D,exist_ok=True); loopfuzz.D=D
ET=['int','int','int','unsigned','signed char','unsigned char','long','struct s']
LEN=64; PAD=12  # elements 0..LEN-1 are walked, PAD more on each side may be touched
def gen(seed):
    R=random.Random(seed); fns=[]; calls=[]; arrs=[]
    for f in range(4):
        et=[R.choice(ET) for _ in range(R.choice([1,1,2]))]; it=R.choice(['int','int','unsigned'])
        fld=['.k' if t=='struct s' else '' for t in et]
        names=[f'g{len(arrs)+k}' for k in range(len(et))]; arrs+=zip(names,et)
        def el(x,k=None):  # an element near index x, itself in PAD/2 of the range
            k=R.randrange(len(et)) if k is None else k; b=R.choice([0,0,0,1,-1,2,-3])
            return f'v{k}[{x}{f"{b:+d}" if b else ""}]{fld[k]}'
        def rel(): return R.choice(['<','>','<=','>=','!='])
        def up(x): return f'{x}{R.choice(["++","++","+=2","+=3"])};'
        def dn(x): return f'{x}{R.choice(["--","--","-=2","-=3"])};'
        def use(x): return R.choice([f's+={el(x)};',f's^={el(x)};',f'{el(x)}={el(x)};',f'{el(x)}+={R.randint(1,9)};',''])
        def scan(x,d):
            lim=f'{x}<hi' if d else f'{x}>lo'; st=up(x) if d else dn(x); t=f'{el(x)}{rel()}p'
            b=use(x) if R.random()<.4 else ''
            k=R.random()
            if k<.6: return f'while({lim}&&{t}){{{b}{st}}}'
            if k<.8: return f'while({lim}){{{b}if({t})break;{st}}}'
            return f'if({lim})do{{{b}{st}}}while({lim}&&{t});'
        def outer():
            k=R.random()
            if k<.35: return f'if(i<=j){{t={el("i",0)};{el("i",0)}={el("j",0)};{el("j",0)}=t;if(i<hi){up("i")}if(j>lo){dn("j")}}}'
            if k<.5: return f'if(i<hi){up("i")}'
            if k<.65: return f'if(j>lo){dn("j")}'
            if k<.75: return R.choice(['i=lo;','j=hi;','if(i>j)i=j;','j=i;','{I x=i;i=j;j=x;}','i=(i+j)/2;','if(s&1)i=hi;'])
            if k<.85: return f's+=h({el(R.choice("ij"))});'
            return use(R.choice('ij'))
        body=[]
        for _ in range(R.choice([1,2,2,3])): body.append(scan(*R.choice([('i',1),('i',1),('j',0),('j',0),('i',0),('j',1)])))
        for _ in range(R.randint(1,3)): body.insert(R.choice([len(body),len(body),R.randint(0,len(body))]),outer())
        loop=f'do{{{"".join(body)}}}while({R.choice(["i<=j","i<j","i<hi","j>lo","s!=1"])}&&++n<{R.randint(2,30)});'
        # a third loop outside, or a call to itself, as a quicksort has
        if R.random()<.5: loop=f'for(m=0;m<{R.randint(1,4)};m++){{{R.choice(["p="+el("(lo+hi)/2",0)+";","p+=m;","i=lo+m;","n=0;j=hi;",""])}{loop}{R.choice(["","s+=i;","s+=h(j);"])}}}'
        rec=''
        a=''.join(f',v{k}' for k in range(len(et)))
        if R.random()<.5: rec=f'if(d<2&&{R.choice(["lo<j","i<hi","s&1"])})s+=f{f}(d+1,{R.choice(["lo,j","i,hi","lo,hi"])},p{a});'
        ps=''.join(f',{t}*v{k}' for k,t in enumerate(et))
        fns.append(f'N unsigned long f{f}(int d,I{f} lo,I{f} hi,int p{ps}){{\n#define I I{f}\nI i=lo,j=hi;int n=0,m;long t;unsigned long s=0;{loop}{rec}return s*31+i*7+j;\n#undef I\n}}')
        fns[-1]=f'typedef {it} I{f};\n'+fns[-1]
        for _ in range(3):
            lo=R.randint(4,LEN-1); hi=R.randint(4,LEN-1)
            if R.random()<.85: lo,hi=min(lo,hi),max(lo,hi)
            calls.append(f'fill({R.randint(1,9999)}u,{R.choice([3,7,63,255,65535])}u);printf("{f} %lx ",f{f}(0,{lo},{hi},{R.randint(-5,99)}{"".join(f",{x}+{PAD}" for x in names)}));sum();')
    n=LEN+2*PAD; F=lambda t:'.k' if t=='struct s' else ''
    g=''.join(f'{t} {x}[{n}];\n' for x,t in arrs)
    init=''.join(f'for(i=0;i<{n};i++){{a=a*25173u+13849u;{x}[i]{F(t)}=(a>>3)&m;}}' for x,t in arrs)
    chk=''.join(f'for(i=0;i<{n};i++)c=c*33+(unsigned long){x}[i]{F(t)};' for x,t in arrs)
    return (f'#include <stdio.h>\n#define N __attribute__((noinline))\nstruct s{{char c[3];int k;char d;}};\n{g}N int h(int x){{return x^3;}}\n'+'\n'.join(fns)+
      f'\nN void fill(unsigned a,unsigned m){{unsigned i;{init}}}\nN void sum(void){{unsigned i;unsigned long c=7;{chk}printf("%lx\\n",c);}}\nint main(void){{\n'+'\n'.join(calls)+'\nreturn 0;}\n')
loopfuzz.gen=gen
if __name__=='__main__':
    s,n=int(sys.argv[1]),int(sys.argv[2]); cfgs=sys.argv[3].split(','); nb=to=0
    with TP(int(sys.argv[4])) as e:
        for seed,ref,bad in e.map(loopfuzz.one,[(i,cfgs) for i in range(s,s+n)]):
            if ref[:3] in('cc ','ln ','run'): print(seed,'O0',ref[-200:],flush=True)
            for c,v in bad.items():
                nb+=1; d=next((f'{x!r} for {y!r}' for x,y in zip(v.split('\n'),ref.split('\n')) if x!=y),v[:200]); print(seed,c,d,flush=True)
    print(f'{n} programs, 4 functions each: {nb} differences')
