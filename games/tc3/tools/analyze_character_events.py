from pathlib import Path
import struct,collections,math
files=list(Path('logs').glob('character_events_*.bin'))
print('captures',len(files))
for path in files:
 d=path.read_bytes();pos=0;groups=collections.defaultdict(lambda:[0,0,0,1e9,-1e9,1e9,-1e9]);counts=collections.Counter()
 while pos+5<=len(d):
  ty=d[pos];n=struct.unpack_from('<I',d,pos+1)[0];b=d[pos+5:pos+5+n];pos+=5+n
  if ty!=1:continue
  pt=b[240];counts[pt]+=1
  if pt not in (3,4,5) or b[120]!=3:continue
  fbp=struct.unpack_from('<I',b,128)[0];tex=struct.unpack_from('<I',b,152)[0];ofx,ofy=struct.unpack_from('<HH',b,172)
  v=[struct.unpack_from('<ff',b,i*40) for i in range(3)];xs=[p[0]-ofx/16 for p in v];ys=[p[1]-ofy/16 for p in v];a=(xs[1]-xs[0])*(ys[2]-ys[0])-(xs[2]-xs[0])*(ys[1]-ys[0]);g=groups[(fbp,tex)];g[0]+=1;g[1]+=abs(a)<.001;g[2]+=min(xs)<640 and max(xs)>=0 and min(ys)<224 and max(ys)>=0;g[3]=min(g[3],min(xs));g[4]=max(g[4],max(xs));g[5]=min(g[5],min(ys));g[6]=max(g[6],max(ys))
 print(path.name,'types',dict(counts),'groups',len(groups),'triangles',sum(x[0] for x in groups.values()),'degenerate',sum(x[1] for x in groups.values()))
 for k,g in groups.items():
  if g[0]>10 and (g[1]>g[0]*.5 or g[2]==0):print(' anomalous',k,g)
