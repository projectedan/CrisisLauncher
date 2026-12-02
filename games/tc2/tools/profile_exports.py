"""Attribute external samples to loaded modules and nearest PE exports (approximate names)."""
import struct,bisect,sys,collections
from pathlib import Path
profile=Path(sys.argv[1]);mods=[]
for line in Path(str(profile)+'.modules').read_text().splitlines():
 a,b,path=line.split(' ',2);mods.append((int(a,16),int(b,16),path))
cache={}
def exports(path):
 if path in cache:return cache[path]
 try:
  d=Path(path).read_bytes();pe=struct.unpack_from('<I',d,60)[0];n=struct.unpack_from('<H',d,pe+6)[0];oh=pe+24;sz=struct.unpack_from('<H',d,pe+20)[0];magic=struct.unpack_from('<H',d,oh)[0];rva,size=struct.unpack_from('<II',d,oh+(112 if magic==0x20b else 96));sections=[]
  for i in range(n):
   vs,va,rs,rp=struct.unpack_from('<IIII',d,oh+sz+i*40+8);sections.append((va,max(vs,rs),rp))
  def off(r):return next(rp+r-va for va,sz,rp in sections if va<=r<va+sz)
  if not rva:return [],[]
  e=off(rva);cnt,nn,af,an,ao=struct.unpack_from('<IIIII',d,e+20);items=[]
  for i in range(nn):
   nr=struct.unpack_from('<I',d,off(an)+4*i)[0];o=off(nr);name=d[o:d.index(b'\0',o)].decode(errors='replace');idx=struct.unpack_from('<H',d,off(ao)+2*i)[0];fr=struct.unpack_from('<I',d,off(af)+4*idx)[0]
   if not rva<=fr<rva+size:items.append((fr,name))
  items.sort();cache[path]=([x[0] for x in items],items)
 except Exception:cache[path]=([],[])
 return cache[path]
hits=collections.defaultdict(collections.Counter)
for line in profile.read_text().splitlines():
 f=line.split()
 if not f or f[0] in ('base','thread'):continue
 tid,rip,count=int(f[0]),int(f[1],16),int(f[2]);mod=next((m for m in mods if m[0]<=rip<m[1]),None)
 if not mod or mod==mods[0]:continue
 a,b,path=mod;addrs,names=exports(path);i=bisect.bisect_right(addrs,rip-a)-1
 label=Path(path).name+('!'+names[i][1]+'+0x'+format(rip-a-names[i][0],'x') if i>=0 else '+0x'+format(rip-a,'x'));hits[tid][label]+=count
for tid,c in hits.items():
 print('thread',tid)
 for name,n in c.most_common(8):print(n,name)
