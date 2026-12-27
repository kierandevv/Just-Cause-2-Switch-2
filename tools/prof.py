"""Summarises a profile taken with JC2_PROF=<file>. Usage: prof.py <file> [first second] [last second] (seconds from the start)"""
import bisect, collections, ctypes, os, struct, subprocess, sys
d = open(sys.argv[1], 'rb').read(); base, = struct.unpack_from('<Q', d); r = [struct.unpack_from('<QQQ', d, o) for o in range(8, len(d) - 23, 24)]
a, b = float(sys.argv[2]) if len(sys.argv) > 2 else 0, float(sys.argv[3]) if len(sys.argv) > 3 else 1e9
t0 = r[0][0] >> 32; r = [x for x in r if a <= ((x[0] >> 32) - t0) / 1000 <= b]
nm = subprocess.run(['C:/msys64/ucrt64/bin/nm.exe', '-nC', 'build/win/jc2.exe'], capture_output=True, text=True).stdout.splitlines()
S = [(int(l[:16], 16), l[19:]) for l in nm if l[17:18] in 'tT' and l[:1] != ' ']; A = [s[0] for s in S]; img = 0x7ff600000000; top = A[-1] + 0x10000
M = sorted((int(l.split()[0], 16), int(l.split()[1], 16), l.split()[2]) for l in open(sys.argv[1] + '.txt')); B = [m[0] for m in M]
def name(p):
    v = p - base + img
    return S[bisect.bisect_right(A, v) - 1][1].split('(')[0] if A[0] <= v < top else 'system ' + next((m[2] for m in M[max(bisect.bisect_right(B, p) - 1, 0):][:1] if p < m[0] + m[1]), 'other')
th = collections.Counter(x[0] & 0xffffffff for x in r); secs = ((r[-1][0] >> 32) - (r[0][0] >> 32)) / 1000
ticks = len({x[0] >> 32 for x in r}) or 1
print('%.0f s, %d samples' % (secs, len(r)))
for t, n in th.most_common(6):
    c = collections.Counter(name(x[1]) for x in r if x[0] & 0xffffffff == t); g = sum(v for k, v in c.items() if k.startswith('f_')); w = sum(v for k, v in c.items() if k.startswith('system'))
    print('\nthread %d: %d samples (%.0f%% of the time); recompiled code %.0f%%, system and driver %.0f%%, runtime %.0f%%' % (t, n, 100 * n / ticks, 100 * g / n, 100 * w / n, 100 * (n - g - w) / n))
    print('  ' + '\n  '.join('%5.1f%% %s' % (100 * v / n, k[:90]) for k, v in c.most_common(int(os.environ.get('N', 25)))))
