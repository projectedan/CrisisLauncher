"""Read exception, module and candidate stack addresses from a Windows x64 minidump.
Stack words are candidates, not an unwound call stack. No game/disc data required.
"""
import mmap,struct,sys,bisect
from pathlib import Path
for filename in sys.argv[1:]:
 with open(filename,'rb') as f,mmap.mmap(f.fileno(),0,access=mmap.ACCESS_READ) as b:
  def u(fmt,at):return struct.unpack_from('<'+fmt,b,at)
  def string(at):
   n=u('I',at)[0];return b[at+4:at+4+n].decode('utf-16-le',errors='replace')
  if b[:4]!=b'MDMP':raise ValueError('not a minidump')
  count,directory=u('II',8);streams={}
  for i in range(count):
   kind,size,offset=u('III',directory+12*i);streams[kind]=(size,offset)
  modules=[];unloaded=[]
  if 4 in streams:
   p=streams[4][1]
   for i in range(u('I',p)[0]):
    at=p+4+108*i;base,size,_,_,name=u('QIIII',at);modules.append((base,base+size,string(name)))
  if 14 in streams:
   p=streams[14][1];header,entry,count=u('III',p)
   for i in range(count):
    base,size,_,_,name=u('QIIII',p+header+entry*i);unloaded.append((base,base+size,string(name)))
  def module(addr):
   for lo,hi,name in modules:
    if lo<=addr<hi:return f'{Path(name).name}+0x{addr-lo:x}'
   for lo,hi,name in unloaded:
    if lo<=addr<hi:return f'UNLOADED {Path(name).name}+0x{addr-lo:x}'
   return '?'
  print('\n'+filename)
  if 6 not in streams:print('No exception stream');continue
  p=streams[6][1];tid=u('I',p)[0];code,flags,record,address,params,_=u('IIQQII',p+8)
  print(f'thread={tid} exception={code:08x} address={address:x} {module(address)}')
  print('exception parameters:',*[hex(x) for x in u('Q'*min(params,15),p+40)])
  _,context=u('II',p+160);rsp=u('Q',context+152)[0];rip=u('Q',context+248)[0]
  print(f'RIP={rip:x} {module(rip)} RSP={rsp:x}')
  if 3 in streams:
   p=streams[3][1]
   for i in range(u('I',p)[0]):
    at=p+4+48*i
    if u('I',at)[0]!=tid:continue
    start,size,rva=u('QII',at+24);offset=rsp-start
    if 0<=offset<size:
     shown=0
     for k in range(offset,min(size,offset+2048)-7,8):
      word=u('Q',rva+k)[0];label=module(word)
      if label!='?':print(f' stack+{k-offset:03x} {word:x} {label}');shown+=1
      if shown>=30:break
  print('Unloaded modules:',*[f'{lo:x}-{hi:x} {Path(name).name}' for lo,hi,name in unloaded],sep='\n ')
