import re, os, sys
root=r'E:\Download\TimeCrisis3-Recomp\generated\ee'
targets=[t.upper() for t in sys.argv[1:]]
pat=re.compile(rb'// 0x([0-9a-f]+): 0x[0-9a-f]+\s+jal\s+func_('+'|'.join(targets).encode()+rb')\b')
for n in sorted(os.listdir(root)):
    if not n.endswith('.cpp'): continue
    b=open(os.path.join(root,n),'rb').read()
    for m in pat.finditer(b): print(n, m[1].decode(), '->', m[2].decode())