"""Match work relative to stable demo scene entry; reject menu/movie paths."""
import re,sys
from pathlib import Path
for name in sys.argv[1:]:
 rows=[]
 for line in Path(name).read_text(errors='replace').splitlines():
  if '[run:tc3]' not in line:continue
  m=re.search(r'hostSeconds=([\d.]+).*pictures=(\d+) state=(0x\w+) gifStarts=(\d+) vif1Starts=(\d+)',line)
  if m:rows.append((float(m[1]),int(m[2]),int(m[3],16),int(m[4]),int(m[5])))
 if not rows or rows[-1][2]!=4:print(name,'REJECT: not demo state4');continue
 key=rows[-1][1:4];scene=[r for r in rows if r[1:4]==key];origin=scene[0][4];lo,hi=origin+100,origin+400
 def at(target):
  for a,b in zip(scene,scene[1:]):
   if a[4]<=target<=b[4] and a[4]!=b[4]:return a[0]+(b[0]-a[0])*(target-a[4])/(b[4]-a[4])
 a,b=at(lo),at(hi)
 print(name,'scene',key,'origin',origin,('not enough data' if a is None or b is None else f'{lo}..{hi}: {b-a:.3f}s, {300/(b-a):.3f} submissions/s'))
