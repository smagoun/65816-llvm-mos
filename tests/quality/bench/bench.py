import sys,os; HERE=os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0,HERE+'/..')
import iigs,re,json,subprocess
from concurrent.futures import ThreadPoolExecutor as TP
D=iigs.S+'/bench'
CF={'nolsr':['-O2','-mllvm','-disable-lsr'],'O2':['-O2'],'Os':['-Os'],'O1':['-O1'],'O2basic':['-O2','-mllvm','-regalloc=basic'],'O2dbr':['-O2','-mllvm','-w65816-dbr-safe-ptrs'],'O3':['-O3']}
SRC=os.environ.get('W65_BENCH','bench.c')  # or loops.c: array loops of many shapes
src=open(f'{HERE}/{SRC}').read(); KS=[int(k) for k in re.findall(r'^#(?:el)?if K==(\d+)',src,re.M)]
RES=D+('/res.json' if SRC=='bench.c' else f'/res_{SRC}.json')
def one(a):
    k,c=a; r=[]; size=0
    for it,ck in((0,0),(2,0),(2,1)):  # time without printing; the third build prints the answer
        n=f'{D}/w/{c}_{k}_{it}{ck}'; os.makedirs(D+'/w',exist_ok=True)
        if c=='orca':
            d=n+'.d'; os.makedirs(d,exist_ok=True); open(d+'/t.c','w').write(f'#define K {k}\n#define ITER {it}\n'+('#define CHECK\n' if ck else '')+src)
            rc,o=iigs.sh(['iix','compile','t.c','keep=t'],40,cwd=d)
            if 'error' in o and not re.search(r'\b0 errors',o): return a,None,'cc '+o[-300:]
            rc,o2=iigs.sh(['iix','link','t','keep=t'],40,cwd=d); m=re.search(r'length of \$(\w+)',o2); size=int(m.group(1),16) if m else 0
            rc,o,cy=iigs.run(d+'/t',60)
        else:
            rc,o=iigs.compile(f'{HERE}/{SRC}',n+'.o',CF[c]+[f'-DK={k}',f'-DITER={it}',*(['-DCHECK'] if ck else [])])
            if rc: return a,None,'cc '+(re.search('ran out of reg.*|error.*',o) or [o])[0][:150]
            rc,o=iigs.link([n+'.o'],n)
            if rc: return a,None,'ln '+o[-150:]
            size=int(re.search(r'text=\[0x\w+\+(\d+)',o).group(1)); rc,o,cy=iigs.run(n,60)
        if cy is None: return a,None,f'run {rc} {o[-200:]}'
        r.append((cy,o.strip()))
    return a,(r[1][0]-r[0][0])/2,r[2][1]
if __name__=='__main__':
    cs=sys.argv[1].split(','); ks=KS; R={}
    with TP(int(sys.argv[2])) as e:
        for a,cy,o in e.map(one,[(k,c) for k in ks for c in cs]): R[a]=(cy,o)
    old=json.load(open(RES)) if os.path.exists(RES) else {}
    old.update({f'{k}|{c}':v for (k,c),v in R.items()}); json.dump(old,open(RES,'w'))
    for k in ks:
        print(k,' '.join(f'{c}={R[(k,c)][0]:.0f}' if R[(k,c)][0] else f'{c}:{R[(k,c)][1][:140]!r}' for c in cs),'|',{R[(k,c)][1] for c in cs if R[(k,c)][0]})
