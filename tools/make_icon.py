# Writes src/app.ico: the LyricDesk icon from the Electron version (src/main/icon.js),
# a pink-to-violet disc with three white "lyric line" bars, at the sizes Windows asks for.
# Pure Python: run `python tools/make_icon.py` from the repo root.
import math
import struct
import zlib

SIZES = [16, 20, 24, 32, 40, 48, 64, 128, 256]


def clamp(v, a, b):
    return max(a, min(b, v))


def render(size):
    c = size / 2
    R = size / 2 - 0.5
    bar_r = size * 0.055
    bars = [
        (c - size * 0.2, c - size * 0.24, c + size * 0.2),
        (c, c - size * 0.24, c + size * 0.08),
        (c + size * 0.2, c - size * 0.24, c + size * 0.14),
    ]
    rows = []
    for y in range(size):
        row = bytearray()
        for x in range(size):
            px, py = x + 0.5, y + 0.5
            disc = clamp(R - math.hypot(px - c, py - c) + 0.5, 0, 1)
            if disc <= 0:
                row += b"\0\0\0\0"
                continue
            t = clamp((px + py) / (2 * size), 0, 1)
            r = 255 + (124 - 255) * t
            g = 92.0
            b = 138 + (255 - 138) * t
            bar = 0
            for by, x0, x1 in bars:
                cx = clamp(px, x0, x1)
                bar = max(bar, clamp(0.5 - (math.hypot(px - cx, py - by) - bar_r), 0, 1))
            r += (255 - r) * bar
            g += (255 - g) * bar
            b += (255 - b) * bar
            row += bytes((round(r), round(g), round(b), round(255 * disc)))  # straight RGBA
        rows.append(bytes(row))
    return rows


def png(size, rows):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    raw = b"".join(b"\0" + r for r in rows)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def bmp(size, rows):
    # 32-bit BGRA DIB, bottom-up, plus an all-zero AND mask (alpha does the work).
    header = struct.pack("<IiiHHIIiiII", 40, size, size * 2, 1, 32, 0, 0, 0, 0, 0, 0)
    pixels = b"".join(bytes(v for i in range(0, len(r), 4) for v in (r[i + 2], r[i + 1], r[i], r[i + 3]))
                      for r in reversed(rows))
    mask = b"\0" * (((size + 31) // 32) * 4 * size)
    return header + pixels + mask


images = []
for s in SIZES:
    rows = render(s)
    images.append((s, png(s, rows) if s >= 64 else bmp(s, rows)))

out = struct.pack("<HHH", 0, 1, len(images))
offset = 6 + 16 * len(images)
for s, data in images:
    out += struct.pack("<BBBBHHII", s % 256, s % 256, 0, 0, 1, 32, len(data), offset)
    offset += len(data)
for _, data in images:
    out += data
open("src/app.ico", "wb").write(out)
print("src/app.ico", len(out), "bytes")
