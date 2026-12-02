from pathlib import Path
import struct,os,subprocess,sys
root=Path(__file__).resolve().parents[1];elf=root/'build/elf/SLUS_206.45';data=elf.read_bytes();ph=struct.unpack_from('<I',data,28)[0];n=struct.unpack_from('<H',data,44)[0];segments=[struct.unpack_from('<8I',data,ph+32*i) for i in range(n)];ranges=[];extra=[];seen=set();last_end=-100
# MPG commands in inline DMA packets. Only exact runtime byte/shape matches can execute.
for pos in range(12,len(data)-8,4):
 word=struct.unpack_from('<I',data,pos)[0]
 if (word>>24)&127!=0x4a:continue
 count=(word>>16)&255;count=count or 256;destination=(word&65535)*8;size=count*8;tag=struct.unpack_from('<I',data,pos-12)[0]
 if destination+size>16384 or pos+4+size>len(data):continue
 inline=(tag>>28)&7 in (1,2,5,6,7) and tag&65535==(count+1)//2
 # TC3 also stores standalone MPG headers after two NOP words, without an inline DMA tag.
 # Confirmed against actual uploaded images. Runtime still requires exact bytes AND decoded shapes.
 # A program loaded in two parts: the second MPG header follows the first one's code after up to three NOP words
 # (the 380-pair program: 256 pairs at 0, then 124 at 0x800; missed until 2026-11-14, so that part was interpreted).
 continued=0<=pos-last_end<=12 and data[last_end:pos]==bytes(pos-last_end)
 if not inline and not continued and not (pos%16==12 and data[pos-8:pos]==bytes(8)):continue
 last_end=pos+4+size
 key=(destination,data[pos+4:pos+4+size])
 if key in seen:continue
 seen.add(key);address=next((s[2]+pos-s[1] for s in segments if s[0]==1 and s[1]<=pos<pos+4+size<=s[1]+s[4]),None)
 if address is not None:(ranges if inline else extra).append(f'{address:#x}:{address+4+size:#x}')
if not ranges:raise SystemExit('No inline MPG packets found')
env=dict(os.environ,HCTP_VU1_RANGES=','.join(ranges+extra),TC3_VU1_BASE_PIECES=str(len(ranges)));output=root/'generated/vu1/tc3_vu1_compiled.cpp'
# [tc2] Time Crisis II's generator, brought over 2026-11-18 (HANDOVER, "port-over"): its new ways of writing the lean
# code start OFF here and are switched on one at a time, each checked on the bench first. Drop a name from this list
# when its way has been checked in this game (an environment variable set by hand still wins).
for name in ():env.setdefault(name,'0')
subprocess.run([sys.executable,'-I',str(root/'third_party/vu1_codegen/vu1_recomp.py'),str(elf),str(output)],env=env,check=True)
# [tc2] (from Time Crisis II, 2026-11-18) the lean variant with its memory notes, for drawing on several threads
# (helper threads only; src/game/tc2_vu1_tracked.cpp includes it, and falls back to one thread without it)
env['TC2_VU1_TRACKED_FILE']='1'
subprocess.run([sys.executable,'-I',str(root/'third_party/vu1_codegen/vu1_recomp.py'),str(elf),str(output.with_name('tc3_vu1_compiled_tracked.cpp'))],env=env,check=True)
