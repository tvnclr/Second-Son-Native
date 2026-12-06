# SPDX-License-Identifier: GPL-3.0-or-later
# Is a picture of the game a real picture? Not all black, not all white, not one flat colour
# (05/12/2026: a broken copy of the game's memory gave a black picture while every log number
# looked fine). Used by tools\guard.ps1.
#   python tools\picture_alive.py <picture.png>   -> "mean M, spread S: alive" (exit 0) or "... dead" (exit 1)
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from picture_compare import read_png  # noqa: E402


def main():
    width, height, rows = read_png(sys.argv[1])
    values = []
    for y in range(0, height, 8):
        row = rows[y]
        for x in range(0, width, 8):
            r, g, b = row[3 * x], row[3 * x + 1], row[3 * x + 2]
            values.append((299 * r + 587 * g + 114 * b) // 1000)
    mean = sum(values) / len(values)
    spread = (sum((v - mean) ** 2 for v in values) / len(values)) ** 0.5
    alive = 12 <= mean <= 243 and spread >= 8
    print("mean %.1f, spread %.1f: %s" % (mean, spread, "alive" if alive else "dead"))
    sys.exit(0 if alive else 1)


if __name__ == "__main__":
    main()
