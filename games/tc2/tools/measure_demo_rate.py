"""Compare a matched range of VIF1 submissions in demo logs (workload rate, not window FPS)."""
from pathlib import Path
import re,sys
lo,hi=1400,1700
args=sys.argv[1:]
if args[:1]==["--range"]:
 lo,hi=map(int,args[1:3]);args=args[3:]
for name in args:
 text=Path(name).read_text(errors='replace')
 exact=re.findall(r'\[tc3:bench-work\] first=(\d+) last=(\d+) seconds=([\d.]+) rate=([\d.]+)',text)
 matched=[(float(t),float(rate)) for x,y,t,rate in exact if int(x)==lo and int(y)==hi]
 if matched:
  t,rate=matched[-1];print(f'{name} {lo}..{hi}: {t:.3f}s, {rate:.3f} submissions/s (exact boundaries)');continue
 rows=[(int(n),float(t)) for t,n in re.findall(r'\[run:tc3\].*?hostSeconds=([\d.]+).*?vif1Starts=(\d+)',text)]
 def at(target):
  for (x,a),(y,b) in zip(rows,rows[1:]):
   if x<=target<=y and x!=y:return a+(b-a)*(target-x)/(y-x)
 a,b=at(lo),at(hi)
 print(name,('not enough data' if a is None or b is None else f'{lo}..{hi}: {b-a:.3f}s, {(hi-lo)/(b-a):.3f} submissions/s'))
