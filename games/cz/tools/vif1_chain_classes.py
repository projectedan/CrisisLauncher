#!/usr/bin/env python3
"""Group consecutive VIF1 chain dumps (logs/chain_<n>.bin) by what their EE-built packets draw: for each chain the
sprite count, the textures used and the alpha / colour of each sprite, ignoring the buffer page and the field
offset. Prints one letter per chain in order and what distinguishes the classes.

    python -I tools/vif1_chain_classes.py logs <first> <count>
"""
import collections
import os
import subprocess
import sys

folder, first, count = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
tool = os.path.join(os.path.dirname(os.path.abspath(__file__)), "vif1_chain_direct.py")
classes, order, sample = {}, [], {}
for n in range(first, first + count):
    path = os.path.join(folder, "chain_%d.bin" % n)
    if not os.path.exists(path):
        continue
    text = subprocess.run([sys.executable, "-I", tool, path], capture_output=True, text=True).stdout.splitlines()
    key_lines = [l.strip() for l in text if not any(k in l for k in ("FRAME_", "XYOFFSET", "XYZ", "DIRECT", "image", "ST ", "UV "))]
    key = hash("\n".join(key_lines))
    if key not in classes:
        classes[key] = chr(ord("A") + len(classes)) if len(classes) < 26 else "?"
        sample[classes[key]] = (n, text)
    order.append(classes[key])
s = "".join(order)
for i in range(0, len(s), 120):
    print(s[i:i + 120])
print()
for name, (n, text) in sorted(sample.items()):
    c = collections.Counter(l.split()[0] for l in text if l.startswith("    "))
    print("class %s (first chain %d): %d lines, vertices %d, TEX0 %d, RGBAQ %d, ALPHA %d, TEST %d" % (
        name, n, len(text), c["XYZ2"] + c["XYZF2"], c["TEX0_1"] + c["TEX0_2"], c["RGBAQ"], c["ALPHA_1"] + c["ALPHA_2"], c["TEST_1"] + c["TEST_2"]))
