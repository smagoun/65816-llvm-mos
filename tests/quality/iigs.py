"""Build a C file for the IIgs (GNO flavour) and run it under GoldenGate's iix."""
import os,subprocess,sys,re,signal
S=os.environ.get('W65_WORK') or '/private/tmp/w65quality'
T=os.environ.get('W65_TC') or os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))); R=T+'/runtime'; os.makedirs(S+'/w',exist_ok=True)
BSS=os.environ.get('W65_BSS','0xA000')  # demos/buildGno.sh uses 0xA000; set W65_BSS= to let link816 choose
CC=T+'/tools/llvm-mos-build/bin/clang'
LIBS=[f'{R}/{x}.o' for x in 'libcGno gnoKernel gnoGsos libc snprintf extras sscanf strtol strtok qsort softFloat softDouble math timeExt iigsToolbox iigsToolboxExtra libgcc'.split()]
def sh(cmd,timeout,**k):
    try:
        p=subprocess.Popen(cmd,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,stdin=subprocess.DEVNULL,start_new_session=True,**k)
        o,_=p.communicate(timeout=timeout); return p.returncode,o[:2000000].decode('latin1')
    except subprocess.TimeoutExpired:
        os.killpg(p.pid,signal.SIGKILL); p.communicate(); return 'timeout',''
def compile(src,obj,flags,timeout=40):
    return sh([CC,'--target=w65816','-I'+R+'/include','-ffunction-sections','-w',*flags,'-c',src,'-o',obj],timeout)
def link(objs,out,stack='0x4000'):
    rc,o=sh([T+'/tools/link816','-o',out+'.bin','--text-base','0x1000',*(['--bss-base',BSS] if BSS else []),'--map',out+'.map','--reloc-out',out+'.reloc',R+'/crt0Gno.o',*objs,*LIBS],60)
    if rc: return rc,o
    rc,o2=sh([T+'/tools/omfEmit','--input',out+'.bin','--map',out+'.map','--base','0x1000','--entry','__start','--output',out,'--name','T','--expressload','--relocs',out+'.reloc','--stack-size',stack],60)
    return rc,o+o2
def run(out,timeout=10):
    rc,o=sh(['iix','--cycles',out],timeout)
    m=re.search(r'(\d+) cycles\s*$',o); cyc=int(m.group(1)) if m else None
    return rc,re.sub(r'\d+ cycles\s*$','',o),cyc
def clean(out):
    for e in ('','.bin','.map','.reloc','.o'):
        try: os.unlink(out+e)
        except OSError: pass
