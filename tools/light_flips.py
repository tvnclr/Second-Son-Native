# SPDX-License-Identifier: GPL-3.0-or-later
# How often a watched part of the picture (the 'watch frame' lines of a port log, --gpu_watch_x/y/w/h)
# jumps away and comes back, from a given second on (tools\lights_test.ps1).
#   python tools\light_flips.py <log> <from second> <most allowed> [<least mean brightness>]
# Prints one line and exits 0 when the frames that jump by more than one level and come back are at
# most <most allowed>, 1 when there are more, 2 when the log has too few frames. With a least mean
# brightness, also 1 when the part's mean is below it: a light that vanished does not jump, and the
# jumps alone passed it (the judge, 11/12/2026).
import re
import sys

LINE = re.compile(rb"\[\s*([0-9.]+)\].*watch frame (\d+): mean colour ([0-9.]+) ([0-9.]+) ([0-9.]+)")
path, start, allowed = sys.argv[1], float(sys.argv[2]), int(sys.argv[3])
least = float(sys.argv[4]) if len(sys.argv) > 4 else None
frames = []
with open(path, "rb") as log:
    for line in log:
        m = LINE.search(line)
        if m and float(m.group(1)) >= start:
            r, g, b = float(m.group(3)), float(m.group(4)), float(m.group(5))
            frames.append(0.299 * r + 0.587 * g + 0.114 * b)
if len(frames) < 100:
    print(f"too few frames ({len(frames)})")
    sys.exit(2)
flips = sum(1 for i in range(1, len(frames) - 1)
            if (frames[i] - frames[i - 1]) * (frames[i] - frames[i + 1]) > 0
            and min(abs(frames[i] - frames[i - 1]), abs(frames[i] - frames[i + 1])) > 1.0)
largest = max(abs(frames[i] - frames[i - 1]) for i in range(1, len(frames)))
print(f"{len(frames)} frames, {flips} jump by more than a level and come back (at most {allowed}), "
      f"largest step {largest:.2f}, mean {sum(frames) / len(frames):.1f}" +
      (f" (at least {least:.1f})" if least is not None else ""))
dim = least is not None and sum(frames) / len(frames) < least
if dim:
    print("the part is darker than it should be: the light may be gone")
sys.exit(0 if flips <= allowed and not dim else 1)
