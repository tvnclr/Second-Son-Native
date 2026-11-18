#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Counts brightness dips in the 'watch frame' lines of a port log (--gpu_watch_x/y/w/h).

A dip is a frame whose watched mean brightness is more than --levels (of 255) away from the median
of the frames before it and from the median of the frames after it, while those two agree (it went
and came back): the flicker the owner saw on the cardboard box at the dock looked like
that (3 to 6 levels darker for two frames, in bursts). Frames before --from_second are left out
(the camera is still turning).

Usage: python tools/watch_dips.py LOG [--from_second 30] [--levels 2] [--window 6]
Exit code 0: no dips. 1: dips. 2: too few frames to tell.
"""
import argparse
import re
import statistics
import sys

LINE = re.compile(rb"\[\s*([0-9.]+)\].*watch frame (\d+): mean colour ([0-9.]+) ([0-9.]+) ([0-9.]+)")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("log")
    parser.add_argument("--from_second", type=float, default=30.0)
    parser.add_argument("--levels", type=float, default=2.0)
    parser.add_argument("--window", type=int, default=6)
    args = parser.parse_args()
    frames = []
    with open(args.log, "rb") as log:
        for line in log:
            found = LINE.search(line)
            if found and float(found.group(1)) >= args.from_second:
                r, g, b = (float(found.group(i)) for i in (3, 4, 5))
                frames.append((int(found.group(2)), float(found.group(1)), 0.2126 * r + 0.7152 * g + 0.0722 * b))
    if len(frames) < 4 * args.window:
        print(f"too few watched frames after second {args.from_second:g}: {len(frames)}")
        return 2
    light = [f[2] for f in frames]
    dips = []
    for i, (frame, second, value) in enumerate(frames):
        before, after = light[max(0, i - args.window):i], light[i + 1:i + 1 + args.window]
        if len(before) < 3 or len(after) < 3:
            continue
        was, will_be = statistics.median(before), statistics.median(after)
        # Away from both sides, and the two sides agree: it went and came back. A slow change of the
        # scene (a cloud, the exposure settling) has sides that differ and is not counted; the window is short
        # so that a smooth wave of a second or so is not counted either.
        if abs(value - was) > args.levels and abs(value - will_be) > args.levels and                 abs(was - will_be) <= args.levels / 2:
            dips.append((frame, second, value - (was + will_be) / 2))
    print(f"{len(frames)} watched frames from second {frames[0][1]:.1f} to {frames[-1][1]:.1f}: "
          f"{len(dips)} dips of more than {args.levels:g} levels "
          f"({100.0 * len(dips) / len(frames):.2f}% of the frames)")
    for frame, second, away in dips[:40]:
        print(f"  frame {frame} at {second:.2f} s: {away:+.1f}")
    return 1 if dips else 0


if __name__ == "__main__":
    sys.exit(main())
