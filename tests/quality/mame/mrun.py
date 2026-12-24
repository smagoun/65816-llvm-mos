"""mrun.py prog.bin SYSTEM SECS addr:len ... : load at $00:1000 as scripts/runInMame.sh does, stop on the $025002 marker, dump memory."""
import sys,subprocess,os,tempfile,re
MAME=os.path.expanduser(os.environ.get('MAME') or '~/Emulation/MAME/mame0285-x86/mame'); U=os.path.dirname(MAME)
ROMS=os.environ.get('MAME_ROMPATH') or U+'/roms'
H='/private/tmp/w65quality/mame'; os.makedirs(H+'/w',exist_ok=True); os.makedirs(H+'/roms/apple2gs',exist_ok=True)
# MAME will not start without the font ROM. The CPU never executes it, so a blank one is enough for headless runs.
if not os.path.exists(H+'/roms/apple2gs/megaii.chr'): open(H+'/roms/apple2gs/megaii.chr','wb').write(bytes(16384))
def run(bin,system='apple2gs',secs=20,reads=(),wall=60,entry=0x1000,emulation=0,done=0x025002):
    st=tempfile.mkdtemp(dir=H+'/w'); lua=st+'/a.lua'
    rd='\n'.join(f'do local s="" for i=0,{n-1} do s=s..string.format("%02x",mem:read_u8({a}+i)) end print("MAME-MEM {a:06x} "..s) end' for a,n in reads)
    open(lua,'w').write(f'''
local frame,t0,t1,tap=0,nil,nil,nil
emu.register_frame_done(function()
  frame=frame+1
  local cpu=manager.machine.devices[":maincpu"]; local mem=cpu.spaces["program"]
  if frame==30 then
    local f=io.open("{bin}","rb"); local d=f:read("*all"); f:close()
    for i=1,#d do local a=0x1000+i-1; if not(a>=0xC000 and a<0xD000) then mem:write_u8(a,d:byte(i)) end end
    mem:write_u16(0x025000,0); mem:write_u16(0x025002,0); mem:write_u16({done},0)
    tap=mem:install_write_tap(0x025000,0x025003,"mk",function(o,data,mask)
      if o==0x025000 and not t0 then t0=emu.time() elseif o==0x025002 and not t1 then t1=emu.time() end end)
    local s=cpu.state; s["PC"].value={entry} s["PB"].value=0 s["DB"].value=0 s["D"].value=0 s["P"].value=0x34 s["E"].value={emulation} s["S"].value=0x1FF
    print("MAME-LOADED "..#d)
  end
  if frame>31 and mem:read_u16({done})==0xA2A2 then
    print(string.format("MAME-DONE frame=%d us=%s",frame,(t0 and t1) and string.format("%.3f",(t1-t0)*1e6) or "?"))
    {rd}
    manager.machine:exit()
  end
end)
''')
    p=subprocess.run([MAME,system,'-rompath',f'{ROMS};{H}/roms','-cfg_directory',st,'-nvram_directory',st,'-plugins','-autoboot_script',lua,'-video','none','-sound','none','-nothrottle','-skip_gameinfo','-seconds_to_run',str(secs)],cwd=U,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=wall,env={**os.environ,'SDL_VIDEODRIVER':'dummy','SDL_AUDIODRIVER':'dummy'})
    return p.returncode,p.stdout.decode('latin1')
if __name__=='__main__':
    rc,o=run(sys.argv[1],sys.argv[2],int(sys.argv[3]),[(int(a.split(':')[0],16),int(a.split(':')[1])) for a in sys.argv[4:]]); print('rc',rc); print(o[-2500:])
