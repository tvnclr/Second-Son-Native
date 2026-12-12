# SPDX-License-Identifier: GPL-3.0-or-later
"""Reads the trail meter's lines (--dlss_trail_meter=2) from a port log and tells, for one chain, the base
(the median count over a stretch with nothing passing), and for each stretch asked for its most and how many
frames it took to come back near the base.

Usage: python tools/trail_meter.py <log> [--chain dof|bloom] [--base S1-S2] [--moves S1-S2,S3-S4,...]
Seconds are the log's own (the number in brackets at the start of each line).
"""
import re
import sys


def main():
    args = sys.argv[1:]
    if not args:
        print(__doc__)
        return 1
    path = args[0]
    chain = "depth of field's"
    base_range = None
    moves = []
    i = 1
    while i < len(args):
        if args[i] == "--chain":
            chain = "bloom's" if args[i + 1] == "bloom" else "depth of field's"
            i += 2
        elif args[i] == "--base":
            a, b = args[i + 1].split("-")
            base_range = (float(a), float(b))
            i += 2
        elif args[i] == "--moves":
            for part in args[i + 1].split(","):
                a, b = part.split("-")
                moves.append((float(a), float(b)))
            i += 2
        else:
            print("unknown argument", args[i])
            return 1
    line_re = re.compile(r"^\[\s*([0-9.]+)\].*trail meter: frame (\d+), the (.+?) mean: (\d+) pixels brighter, (\d+) darker"
                         r"(?:.*?the neighbours (\d+), three rounds (\d+), this round and the last (\d+))?")
    rows = []
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = line_re.search(line)
            if m and m.group(3) == chain:
                split = tuple(int(m.group(k)) if m.group(k) else 0 for k in (6, 7, 8))
                rows.append((float(m.group(1)), int(m.group(2)), int(m.group(4)), int(m.group(5))) + split)
    if not rows:
        print("no trail meter lines for the", chain, "mean")
        return 1
    print(f"{path}: {len(rows)} frames of the {chain} mean, seconds {rows[0][0]:.1f} to {rows[-1][0]:.1f}")
    base = None
    if base_range:
        values = sorted(r[2] for r in rows if base_range[0] <= r[0] < base_range[1])
        if values:
            base = values[len(values) // 2]
            print(f"base (median brighter, seconds {base_range[0]:g}-{base_range[1]:g}): {base} ({len(values)} frames)")
    for a, b in moves:
        stretch = [r for r in rows if a <= r[0] < b]
        if not stretch:
            print(f"move {a:g}-{b:g}: no frames")
            continue
        top = max(stretch, key=lambda r: r[2])
        text = f"move {a:g}-{b:g}: most {top[2]} brighter at frame {top[1]} (second {top[0]:.2f}); mean {sum(r[2] for r in stretch) / len(stretch):.0f}"
        if base is not None:
            # Frames from the most until the count is within a quarter (or 300) of the base again.
            near = max(base * 1.25, base + 300)
            after = [r for r in rows if r[1] >= top[1]]
            back = next((r for r in after if r[2] <= near), None)
            text += f"; back near the base after {back[1] - top[1]} frames" if back else "; never back near the base"
            text += f"; frames over the base+300: {sum(1 for r in stretch if r[2] > base + 300)}"
        if any(r[4] or r[5] or r[6] for r in stretch):
            text += (f"; ceiling set by (sum over the stretch) neighbours {sum(r[4] for r in stretch)}, "
                     f"three rounds {sum(r[5] for r in stretch)}, this round and the last {sum(r[6] for r in stretch)}")
        print(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
