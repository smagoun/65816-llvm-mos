import sys,os; HERE=os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0,HERE+'/..')
import iigs
from concurrent.futures import ThreadPoolExecutor as TP
D=iigs.S+'/bench'; os.makedirs(D+'/w',exist_ok=True)
N='base sprintf_%d sprintf_%ld sprintf_literal sprintf_%s sprintf_%.3f f+ f* f/ d+ d* d/ u16/ u16* i32/ i32* sqrt sin sprintf_%x malloc+free i16/10'.split()
def one(a):
    k,c=a; r=[]
    for it in(0,8):
        n=f'{D}/w/op{c}_{k}_{it}'
        if c=='orca':
            d=n+'.d'; os.makedirs(d,exist_ok=True); open(d+'/t.c','w').write(f'#define OP {k}\n#define ITER {it}\n'+open(HERE+'/ops.c').read())
            iigs.sh(['iix','compile','t.c','keep=t'],40,cwd=d); iigs.sh(['iix','link','t','keep=t'],40,cwd=d); x=iigs.run(d+'/t',30)
        else:
            rc,o=iigs.compile(HERE+'/ops.c',n+'.o',['-O2',f'-DOP={k}',f'-DITER={it}'])
            if rc: return a,None
            iigs.link([n+'.o'],n); x=iigs.run(n,30)
        if x[2] is None: return a,None
        r.append(x[2])
    return a,(r[1]-r[0])/8
with TP(3) as ex: R=dict(ex.map(one,[(k,c) for k in range(21) for c in('O2','orca')]))
for k in range(21): print(f'{N[k]:16}',R[k,'O2'],R[k,'orca'])
