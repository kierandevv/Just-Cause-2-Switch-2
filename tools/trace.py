# The last blocks of the recorder's file. usage: python tools/trace.py trace.log [blocks]
import re, sys
b = open(sys.argv[1], 'rb').read(); n = int(sys.argv[2]) if len(sys.argv) > 2 else 3
v = [b[k:k + 8192].decode('latin1').rstrip() for k in range(0, len(b), 8192)]
v = sorted((int(m[1]), t) for t in v if (m := re.match(r'#(\d+) ', t)))
for _, t in v[-n:]: print(t + '\n')
