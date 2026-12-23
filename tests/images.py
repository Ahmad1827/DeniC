"""Looks inside the pictures that save.denic made and compares every pixel with the .txt file next to them."""
import pathlib, struct, sys, zlib

def png(b):
    assert b[:8] == b"\x89PNG\r\n\x1a\n"
    i, data = 8, b""
    while i < len(b):
        n, kind = struct.unpack(">I4s", b[i:i + 8])
        body = b[i + 8:i + 8 + n]
        assert zlib.crc32(kind + body) == struct.unpack(">I", b[i + 8 + n:i + 12 + n])[0], "checksum"
        if kind == b"IHDR": w, h = struct.unpack(">II", body[:8])
        if kind == b"IDAT": data += body
        i += 12 + n
    raw, row = zlib.decompress(data), w * 4 + 1
    assert len(raw) == row * h and not any(raw[::row])
    return [[[tuple(raw[y * row + 1 + x * 4:][:4]) for x in range(w)] for y in range(h)]]

def lzw(data, bits):
    clear, size, out, acc, have, table, last = 1 << bits, bits + 1, [], 0, 0, None, None
    for byte in data:
        acc |= byte << have; have += 8
        while have >= size:
            code = acc & ((1 << size) - 1); acc >>= size; have -= size
            if code == clear: table, size, last = [(i,) for i in range(clear)] + [None, None], bits + 1, None; continue
            if code == clear + 1: return out
            word = table[code] if code < len(table) else last + last[:1]
            if last and len(table) < 4096: table.append(last + word[:1])
            if len(table) == 1 << size and size < 12: size += 1
            out += word; last = word

def gif(b):
    assert b[:6] == b"GIF89a"
    w, h = struct.unpack("<HH", b[6:10])
    i, frames = 13, []
    def blocks(i):
        d = b""
        while b[i]: d += b[i + 1:i + 1 + b[i]]; i += 1 + b[i]
        return d, i + 1
    while b[i] != 0x3B:
        if b[i] == 0x21: _, i = blocks(i + 2); continue
        assert b[i] == 0x2C and struct.unpack("<HHHH", b[i + 1:i + 9]) == (0, 0, w, h)
        n = 2 << (b[i + 9] & 7)
        colors = [(0, 0, 0, 0)] + [tuple(b[i + 10 + k * 3:][:3]) + (255,) for k in range(1, n)]
        bits = b[i + 10 + n * 3]
        d, i = blocks(i + 11 + n * 3)
        p = lzw(d, bits)
        assert len(p) == w * h
        frames.append([[colors[c] for c in p[y * w:(y + 1) * w]] for y in range(h)])
    return frames

def color(s):
    return (0, 0, 0, 0) if s == "none" else tuple(bytes.fromhex(s[1:])) + ((255,) if len(s) == 7 else ())

build = pathlib.Path(__file__).resolve().parent.parent / "build"
for name, scale in [("heart.png", 1), ("heart_big.png", 12), ("noise.png", 2), ("many.gif", 3), ("beat.gif", 5)]:
    path = build / ("test_" + name)
    got = (png if name.endswith("png") else gif)(path.read_bytes())
    want = [[[color(c) for c in row.split()] for row in f.split("\n")] for f in path.with_suffix(".txt").read_text().split("\n\n")]
    want = [[[c for c in row for _ in range(scale)] for row in f for _ in range(scale)] for f in want]
    if got != want: sys.exit(f"FAILED images.py: {name} doesn't show what was drawn")
