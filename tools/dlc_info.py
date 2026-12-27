"""What the game's DLC archives hold: names, the shop's entries and the weapons' data, read from the user's own copy.

    python tools/dlc_info.py "<game>" [number]      with a number (0..19): everything about that one
"""
import struct, sys


def lookup3(s, seed=0):
    """Bob Jenkins' hash, with which the game names files and settings."""
    k, m = s.encode() if isinstance(s, str) else s, 0xffffffff
    n = len(k)
    a = b = c = (0xdeadbeef + n + seed) & m
    rot = lambda x, r: ((x << r) | (x >> (32 - r))) & m
    while len(k) > 12:
        x, y, z = struct.unpack("<III", k[:12])
        a, b, c = (a + x) & m, (b + y) & m, (c + z) & m
        a = ((a - c) & m) ^ rot(c, 4); c = (c + b) & m
        b = ((b - a) & m) ^ rot(a, 6); a = (a + c) & m
        c = ((c - b) & m) ^ rot(b, 8); b = (b + a) & m
        a = ((a - c) & m) ^ rot(c, 16); c = (c + b) & m
        b = ((b - a) & m) ^ rot(a, 19); a = (a + c) & m
        c = ((c - b) & m) ^ rot(b, 4); b = (b + a) & m
        k = k[12:]
    if not k:
        return c
    x, y, z = struct.unpack("<III", k + bytes(12 - len(k)))
    a, b, c = (a + x) & m, (b + y) & m, (c + z) & m
    c = ((c ^ b) - rot(b, 14)) & m
    a = ((a ^ c) - rot(c, 11)) & m
    b = ((b ^ a) - rot(a, 25)) & m
    c = ((c ^ b) - rot(b, 16)) & m
    a = ((a ^ c) - rot(c, 4)) & m
    b = ((b ^ a) - rot(a, 14)) & m
    return ((c ^ b) - rot(b, 24)) & m


def files(game, n):
    base = f"{game}/DLC/pc_{n * 10:02d}"
    tab, arc = open(base + ".tab", "rb").read(), open(base + ".arc", "rb").read()
    out = {}
    for i in range(4, len(tab), 12):
        h, o, s = struct.unpack("<III", tab[i:i + 12])
        out[h] = arc[o:o + s]
    return out


def props(d):
    """The game's binary settings: sections of values and of further settings, all named by hash."""
    p = 0

    def take(f):
        nonlocal p
        r = struct.unpack_from("<" + f, d, p)
        p += struct.calcsize("<" + f)
        return r if len(r) > 1 else r[0]

    def node():
        nonlocal p
        r = {}
        for _ in range(take("B")):
            kind, n = take("H"), take("H")
            for _ in range(n):
                if kind == 4:
                    k = take("I") ; r[k] = node()
                elif kind == 5:
                    k = take("I"); t = take("B")
                    if t == 1: v = take("i")
                    elif t == 2: v = round(take("f"), 5)
                    elif t == 3:
                        s = take("H"); v = d[p:p + s].decode("latin1"); p += s
                    elif t in (4, 5, 6): v = [round(x, 5) for x in take({4: "2f", 5: "3f", 6: "4f"}[t])]
                    elif t == 7: v = list(take("9f"))
                    elif t == 8: v = list(take("16f"))
                    elif t == 9: c = take("I"); v = [take("i") for _ in range(c)]
                    elif t == 10: c = take("I"); v = [take("f") for _ in range(c)]
                    else: raise ValueError(f"value type {t} at {p:#x}")
                    r[k] = v
                else:
                    raise ValueError(f"section {kind} at {p:#x}")
        return r
    return node()


def names(exe):
    """The hashes of all words in the program: that gives back most names of settings."""
    import re
    return {lookup3(w): w.decode() for w in re.findall(rb"[ -~]{2,}", open(exe, "rb").read())}


def show(r, known, indent=8):
    for k, v in r.items():
        k = known.get(k, f"{k:08x}")
        if isinstance(v, dict):
            print(" " * indent + k + ":"); show(v, known, indent + 4)
        else:
            if isinstance(v, int) and v & 0xffffffff in known and abs(v) > 0xffff: v = f"{v & 0xffffffff:08x} ({known[v & 0xffffffff]})"
            print(" " * indent + f"{k} = {v}")


if __name__ == "__main__":
    game = sys.argv[1]
    one = int(sys.argv[2]) if len(sys.argv) > 2 else None
    known = names(game + "/JustCause2.exe")
    for n in range(20) if one is None else [one]:
        print(f"== pc_{n * 10:02d}")
        for h, d in files(game, n).items():
            print(f"  {h:08x} {known.get(h, '')} {len(d)} {d[:4]}")
            if d[:3] == b"#D#": print("     ", d.decode("utf8", "replace").split("#D#")[1:20:2])
            elif d[:4] in (b"DDS ", b"\4\0\0\0"): pass
            elif d[0] != 0x78 and len(d) > 1: show(props(d), known)
