# walkfuzz.py SEED COUNT CFGS WORKERS: random loops that walk pointers to an end
# mark, as strlen and strcpy do, on both sides of a 64 KB bank boundary and
# across it. Every config must print what -O0 prints. W65_NEAR=1 walks global
# arrays instead: the config O2dbr, 16-bit pointers, can only be used then.
import sys,os,random; sys.path.insert(0,os.path.dirname(os.path.abspath(__file__)))
import iigs, loopfuzz
from concurrent.futures import ThreadPoolExecutor as TP
D=iigs.S+'/walkfuzz'; os.makedirs(D,exist_ok=True); loopfuzz.D=D; NEAR=os.environ.get('W65_NEAR')
loopfuzz.CF['O2dbr']=['-O2','-mllvm','-w65816-dbr-safe-ptrs']
def gen(seed):
    R=random.Random(seed); fns=[]; calls=[]
    for f in range(8):
        t=R.choice(['char','char','unsigned char','unsigned char','int','unsigned']); two=R.random()<.45
        def inc(x): return R.choice([f'{x}++']*5+[f'{x}+=2'])
        si,di=inc('s'),inc('d'); lim=R.choice(['','','',f'&&n<{R.randint(1,40)}'])
        use=lambda:R.choice(['','r+=*s;','r=r*3+*s;','r^=*s;','n++;','n+=3;','m=s;','if(*s==5)m=s;','g=*s;','*s^=64;','*s=*s+1;','l+=2;','if(*s&1)r++;','r+=h(*s);'])
        k=R.random()
        if two:
            body=R.choice([f'while((*d=*s){lim}){{{use()}{si};{di};}}',f'while((*d++=*s++)){{n++;}}',f'do{{{use()}*d=*s+1;{di};}}while(*s++);',
              f'while(*s&&*s==*d){{{use()}{si};{di};}}r+=*s-*d;',f'for(;*s;{si}){{r+=*d;*d=*s;{di};}}'])
        else:
            body=R.choice([f'while(*s{lim}){{{use()}{si};}}',f'while(*s{lim}){{{si};}}',f'for(;*s;{si}){{{use()}{use()}}}',f'do{{{use()}}}while(*s++);',
              f'while(*s&&*s!=c){{{si};{use()}}}',f'while(*s==c||*s>9){{{si};}}'])
        if R.random()<.6:  # one-block loops, which step Y instead (W65816FarPtrStageReuse)
            rd=lambda:R.choice(['','','r+=x;','r=r*3+x;','n++;','n+=3;','l+=2;','r^=x;'])
            body=R.choice([f'{t} x;do{{x=*s;{rd()}{rd()}{si};}}while({R.choice(["x","x","x&&x!=c","x<11&&x"])});',f'while(*s)s++;',f's--;while(*++s);',f'while((*d++=*s++));',
              f'{t} x;do{{x=*s;*d={R.choice(["x","x+1","x^c"])};{rd()}s++;d++;}}while(x);',f'{t} x;do{{x=*s;*s={R.choice(["x+(x>0)","x&7","x"])};{rd()}s++;}}while(x);',
              f'{t} x;do{{x=*s;r+=*d;s++;d++;{rd()}}}while(x);',f'{t} x,y;do{{x=*s++;y=*d++;}}while(x&&x==y);r+=x-y;',f'while(*d)d++;while((*d++=*s++));'])
        if R.random()<.3: body+=R.choice([f'r+=*s;while(*s0){{r+=*s0;s0++;}}',f's=s0;while(*s)s++;',f'n+=*s;'])
        if R.random()<.25: body=f'for(m0=0;m0<3;m0++){{{body}{R.choice(["s=s0;d=d0;","s=s0+m0;d=d0;","if(*s)s++;"])}}}'
        ret=R.choice(['s-s0','(int)(s-s0)','(unsigned)(s-s0)+r','m-s0','r','n+(s-s0)*7','(d-d0)*100+(s-s0)','(d-d0)','l+(s-s0)','r+n'])
        fns.append(f'N long f{f}({t}*s,{t}*d,{t} c){{{t}*s0=s,*d0=d,*m=s;int n=0,m0;unsigned r=0;long l=1;{body}G=m-s0;return {ret};}}')
        z=2 if 'int' in t or t=='unsigned' else 1
        for _ in range(5):
            a=R.choice([-1,0,1,2,-20,-21,-39,-64,-90,20,40,R.randint(-90,60)]); b=R.choice([-1,0,1,2,-7,-64,-90,30,R.randint(-90,60)])
            if z==2: a&=~1; b&=~1
            calls.append(f't{f}({R.randint(1,9999)}u,{R.randint(0,45)},{a},{b},{R.randint(1,9)});')
        fns.append(f'N void t{f}(unsigned e,int n,int a,int b,int c){{fill(e,n,{z},p+a,q+b);printf("{f} %ld ",(long)f{f}(({t}*)(p+a),({t}*)(q+b),c));sum();}}')
    return ('#include <stdio.h>\n#include <stdlib.h>\n#define N __attribute__((noinline))\nchar*p,*q,ga[620],gb[620];volatile int g;long G;\nN int h(int x){return x^3;}\nvoid fill(unsigned,int,int,char*,char*);void sum(void);\n'+'\n'.join(fns)+r'''
N char *edge(void){unsigned long a=(unsigned long)malloc(66200L);if(!a){printf("no memory\n");exit(1);}return (char*)((a+300+65535L)&0xffff0000L);}
N void fill(unsigned a,int n,int z,char*s,char*d){int i;for(i=-300;i<300;i++){a=a*25173u+13849u;p[i]=(a>>7)%12+1;a=a*25173u+13849u;q[i]=(a>>8)%3?p[i]:(a>>9)%12+1;}
 for(i=0;i<8;i++)p[290+i]=q[290+i]=0;for(i=0;i<z;i++)s[n*z+i]=0,d[(n+4)*z+i]=0;}
N void sum(void){int i;unsigned long c=7;for(i=-300;i<300;i++)c=c*33+p[i],c=c*33+q[i];printf("%lx %ld %d\n",c,G,g);}
int main(void){p=edge();q=edge();
'''.replace('p=edge();q=edge();','p=ga+300;q=gb+300;' if NEAR else 'p=edge();q=edge();')+'\n'.join(calls)+'\nreturn 0;}\n')
def one(a):
    seed,cfgs=a; p=f'{D}/{seed}'; open(p+'.c','w').write(gen(seed)); ref=None; bad={}
    for c in ['O0']+cfgs:
        rc,o=iigs.compile(p+'.c',f'{p}_{c}.o',loopfuzz.CF[c]+['-fno-strict-aliasing'])
        if rc: o='cc '+o[-200:]
        else:
            rc,o=iigs.link([f'{p}_{c}.o'],f'{p}_{c}')
            if rc: o='ln '+o[-200:]
            else:
                rc,o,cy=iigs.run(f'{p}_{c}',8); o=o.strip() if cy is not None else f'run {rc}'+o[-100:]
        iigs.clean(f'{p}_{c}')
        if c=='O0':
            ref=o
            if o[:3] in('cc ','ln ') or 'no memory' in o: return seed,o,{c:o}
            # It walked past every end mark: not a program to compare.
            if o[:3]=='run' or 'BRK' in o or 'COP' in o: return seed,None,{}
        elif o!=ref: bad[c]=o
    if not bad: os.remove(p+'.c')
    return seed,ref,bad
if __name__=='__main__':
    s,n=int(sys.argv[1]),int(sys.argv[2]); cfgs=sys.argv[3].split(','); nb=lost=0
    with TP(int(sys.argv[4])) as e:
        for seed,ref,bad in e.map(one,[(i,cfgs) for i in range(s,s+n)]):
            lost+=ref is None
            for c,v in bad.items():
                nb+=1; d=next((f'{x!r} for {y!r}' for x,y in zip(v.split('\n'),ref.split('\n')) if x!=y),v[:200]); print(seed,c,d,flush=True)
    print(f'{n} programs, 8 functions each: {nb} differences, {lost} programs left out')
