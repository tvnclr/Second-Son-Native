#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Sums up the hitches (frames of more than 50 ms) of a port log.

The port logs every such frame with what took the time: translating new programs, making compute
pipelines on the game's thread (the wait for a new effect's programs), sending textures, waiting
for the card. This prints the totals, the worst frames and the totals per 10 seconds, counting
from --from_second (the scene's load is left out when it is given).

Usage: python tools/hitches.py LOG [--from_second 40] [--pipeline_ms 30]
Exit code 0: no frame after --from_second waited more than --pipeline_ms for compute pipelines.
1: some did. 2: no frames found.
"""
import argparse
import re
import sys

LINE = re.compile(rb"\[\s*([0-9.]+)\].*frame (\d+) took (\d+) ms: (\d+) ms translating (\d+) new program\(s\), "
                  rb"(\d+) ms making compute pipelines on the game's thread, (\d+) ms sending textures, "
                  rb"(\d+) ms waiting for the card")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("log")
    parser.add_argument("--from_second", type=float, default=0.0)
    parser.add_argument("--pipeline_ms", type=float, default=30.0)
    args = parser.parse_args()
    frames = []
    last = 0.0
    with open(args.log, "rb") as log:
        for line in log:
            stamp = re.match(rb"\[\s*([0-9.]+)\]", line)
            if stamp:
                last = float(stamp.group(1))
            found = LINE.search(line)
            if found and float(found.group(1)) >= args.from_second:
                frames.append((float(found.group(1)), int(found.group(2)), int(found.group(3)), int(found.group(4)),
                               int(found.group(5)), int(found.group(6)), int(found.group(7)), int(found.group(8))))
    if last == 0.0:
        print("no log lines")
        return 2
    total = sum(f[2] for f in frames)
    pipelines = sum(f[5] for f in frames)
    waiting = [f for f in frames if f[5] > args.pipeline_ms]
    print(f"from second {args.from_second:g} to {last:.0f}: {len(frames)} frames over 50 ms, {total} ms in them; "
          f"{pipelines} ms making compute pipelines on the game's thread, in {len(waiting)} frames of more than "
          f"{args.pipeline_ms:g} ms of it; {sum(f[3] for f in frames)} ms translating, {sum(f[6] for f in frames)} ms "
          f"sending textures, {sum(f[7] for f in frames)} ms waiting for the card")
    for second, frame, ms, translate, programs, pipeline, textures, card in sorted(frames, key=lambda f: -f[2])[:8]:
        print(f"  {second:7.1f} s frame {frame}: {ms} ms ({pipeline} pipelines, {translate} translating {programs}, "
              f"{textures} textures, {card} card)")
    buckets = {}
    for f in frames:
        key = int(f[0] // 10) * 10
        b = buckets.setdefault(key, [0, 0, 0])
        b[0] += 1
        b[1] += f[2]
        b[2] += f[5]
    print("  per 10 s (frames, ms, ms of pipelines): " +
          "  ".join(f"{k}s: {v[0]}/{v[1]}/{v[2]}" for k, v in sorted(buckets.items())))
    return 1 if waiting else 0


if __name__ == "__main__":
    sys.exit(main())
