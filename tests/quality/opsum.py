import json,glob,sys,re,iigs
from collections import Counter,defaultdict
for f in sorted(glob.glob(iigs.S+'/results/ops.*.json')):
    d=json.load(open(f)); C=defaultdict(Counter)
    for j,rc,o in d:
        if isinstance(o,list):
            for x in o: C[j[0]+' '+x.split()[1]+' '+j[1]][x.split()[3]+('/br' if 'br=1' in x else '')]+=1
        else: C[f'{rc}: '+(re.search(r"(ran out of registers|exceeds|crosses|error in backend.*|unhandled.*)",o) or [o[-80:]])[0]][' '.join(j[:3:1]) if 0 else j[0]+'x'+j[1]]+=1
    print(f,len(d)); [print('   ',k,dict(v)) for k,v in list(C.items())[:40]]
