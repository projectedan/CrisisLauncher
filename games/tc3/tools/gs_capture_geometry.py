import importlib.util
import statistics
import struct
import sys
from pathlib import Path
spec = importlib.util.spec_from_file_location('wire', Path(__file__).with_name('gs_capture_wire.py'))
wire = importlib.util.module_from_spec(spec)
spec.loader.exec_module(wire)
for path in sys.argv[1:]:
    print(path)
    for i, batches in enumerate(wire.read_batches(path)):
        xs, spans = [], []
        for b in batches:
            if b[240] not in (3, 4, 5) or b[120] != 3:
                continue
            ofx, = struct.unpack_from('<H', b, 172)
            x = [v[0] - ofx / 16 for v in wire.vertices(b)]
            xs.extend(x)
            spans.append(max(x) - min(x))
        if xs:
            sx = sorted(xs)
            print('frame %d: triangles=%d, x 5-95%%=%.3f..%.3f, median triangle width=%.3f, max width=%.3f' %
                  (i, len(spans), sx[len(sx)//20], sx[len(sx)*19//20], statistics.median(spans), max(spans)))
