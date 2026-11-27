# SPDX-License-Identifier: GPL-3.0-or-later
# Compares two pictures of the same scene (tools\pictures.ps1): both cut into tiles, the mean
# absolute difference of each tile (0..255, the three colours together), and a verdict.
#   python tools\picture_compare.py <reference.png> <new.png> <tolerance> [<sheet.png>] [--tiles <tiles.txt>]
#   python tools\picture_compare.py --learn <reference.png> <tiles.txt> <run1.png> <run2.png> ...
# --learn: the largest difference each tile showed between the reference and clean runs of the same
# build (moving people, rain, traffic): that tile's own tolerance is then 1.5 times it plus the
# common one, so only a change beyond what the scene does by itself counts.
# Prints one line: "same", "changed a little: N tiles over the tolerance (worst T at col,row)" or
# "changed a lot: ...", and exits 0, 1 or 2. With a sheet path it also writes the reference, the new
# picture and the difference (white = changed) side by side, each at half size.
import struct
import sys
import zlib

TILES_X, TILES_Y = 16, 9


def read_png(path):
    data = open(path, "rb").read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(path + ": not a PNG")
    at, idat, width, height, depth, colour = 8, b"", 0, 0, 0, 0
    while at < len(data):
        length, kind = struct.unpack(">I4s", data[at:at + 8])
        body = data[at + 8:at + 8 + length]
        if kind == b"IHDR":
            width, height, depth, colour = struct.unpack(">IIBB", body[:10])
        elif kind == b"IDAT":
            idat += body
        at += 12 + length
    if depth != 8 or colour not in (2, 6):
        raise ValueError(path + ": only 8-bit RGB or RGBA")
    n = 3 if colour == 2 else 4
    raw = zlib.decompress(idat)
    stride = width * n
    rows, before, at = [], bytearray(stride), 0
    for _ in range(height):
        kind = raw[at]
        row = bytearray(raw[at + 1:at + 1 + stride])
        at += 1 + stride
        if kind == 1:
            for i in range(n, stride):
                row[i] = (row[i] + row[i - n]) & 255
        elif kind == 2:
            for i in range(stride):
                row[i] = (row[i] + before[i]) & 255
        elif kind == 3:
            for i in range(stride):
                row[i] = (row[i] + (((row[i - n] if i >= n else 0) + before[i]) >> 1)) & 255
        elif kind == 4:
            for i in range(stride):
                a = row[i - n] if i >= n else 0
                b = before[i]
                c = before[i - n] if i >= n else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                row[i] = (row[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(row)
        before = row
    # Three bytes a pixel, whatever came in.
    if n == 4:
        rows = [bytearray(b for i in range(0, len(r), 4) for b in r[i:i + 3]) for r in rows]
    return width, height, rows


def write_png(path, width, height, rows):
    raw = b"".join(b"\x00" + bytes(r) for r in rows)
    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body) & 0xFFFFFFFF)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
                chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


def tile_means(a, b, w, h, diff_rows=None):
    tile = [[0.0] * TILES_X for _ in range(TILES_Y)]
    count = [[0] * TILES_X for _ in range(TILES_Y)]
    for y in range(h):
        ra, rb = a[y], b[y]
        ty = y * TILES_Y // h
        drow = bytearray(w * 3) if diff_rows is not None else None
        for x in range(w):
            i = 3 * x
            d = (abs(ra[i] - rb[i]) + abs(ra[i + 1] - rb[i + 1]) + abs(ra[i + 2] - rb[i + 2])) / 3
            tx = x * TILES_X // w
            tile[ty][tx] += d
            count[ty][tx] += 1
            if drow is not None:
                drow[i] = drow[i + 1] = drow[i + 2] = min(255, int(d * 8))
        if diff_rows is not None:
            diff_rows.append(drow)
    return [[tile[r][c] / max(1, count[r][c]) for c in range(TILES_X)] for r in range(TILES_Y)]


def learn(reference, out, runs):
    w, h, a = read_png(reference)
    seen = [[0.0] * TILES_X for _ in range(TILES_Y)]
    for run in runs:
        w2, h2, b = read_png(run)
        if (w2, h2) != (w, h):
            continue
        m = tile_means(a, b, w, h)
        seen = [[max(seen[r][c], m[r][c]) for c in range(TILES_X)] for r in range(TILES_Y)]
    with open(out, "w") as f:
        for r in range(TILES_Y):
            f.write(" ".join(f"{v:.2f}" for v in seen[r]) + "\n")
    print(f"learned from {len(runs)} runs: largest tile difference {max(max(r) for r in seen):.2f}")
    return 0


def main():
    if sys.argv[1] == "--learn":
        return learn(sys.argv[2], sys.argv[3], sys.argv[4:])
    args = [x for x in sys.argv[1:]]
    tiles_file = None
    if "--tiles" in args:
        k = args.index("--tiles")
        tiles_file = args[k + 1]
        del args[k:k + 2]
    reference, new, tolerance = args[0], args[1], float(args[2])
    sheet = args[3] if len(args) > 3 else None
    seen = [[0.0] * TILES_X for _ in range(TILES_Y)]
    if tiles_file:
        seen = [[float(v) for v in line.split()] for line in open(tiles_file) if line.strip()]
    w, h, a = read_png(reference)
    w2, h2, b = read_png(new)
    if (w, h) != (w2, h2):
        print(f"changed a lot: the size differs ({w}x{h} against {w2}x{h2})")
        return 2
    diff_rows = []
    means = tile_means(a, b, w, h, diff_rows)

    limit = [[tolerance + 1.5 * seen[r][c] for c in range(TILES_X)] for r in range(TILES_Y)]
    over = [(means[r][c], c, r) for r in range(TILES_Y) for c in range(TILES_X) if means[r][c] > limit[r][c]]
    worst = max((means[r][c], c, r) for r in range(TILES_Y) for c in range(TILES_X))
    if sheet:
        half = lambda rows: [bytearray(rows[y][i] for x in range(0, w, 2) for i in range(3 * x, 3 * x + 3))
                             for y in range(0, h, 2)]
        pa, pb, pd = half(a), half(b), half(diff_rows)
        write_png(sheet, len(pa[0]), len(pa), [pa[y] + pb[y] + pd[y] for y in range(len(pa))])  # 3 pictures of len/3 pixels
    if not over:
        print(f"same (worst tile {worst[0]:.2f} at {worst[1]},{worst[2]}; tolerance {tolerance})")
        return 0
    worst_over = max(m - limit[r][c] for m, c, r in over)
    # A few tiles, however strong, are "a little": a person or a car that came or went (they appear
    # at random) changes two or three tiles, a broken picture changes many (27/11/2026: a pedestrian
    # missing in the market gave 2 tiles at 23 levels).
    few = len(over) <= 4
    verdict = ("changed a little" if few or (len(over) <= TILES_X * TILES_Y // 10 and worst_over < 3 * tolerance)
               else "changed a lot")
    print(f"{verdict}: {len(over)} tiles over {tolerance} (worst {worst[0]:.2f} at {worst[1]},{worst[2]})")
    return 1 if verdict == "changed a little" else 2


if __name__ == "__main__":
    sys.exit(main())
