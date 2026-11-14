# SPDX-License-Identifier: GPL-3.0-or-later
"""PS4 NIDs: the 11-character identifiers that stand in for symbol names.

A PS4 executable does not store the names of the functions it imports or exports.
Each name is replaced by a NID, derived from the name with a one-way function:

    digest = SHA-1(name bytes + 16 fixed suffix bytes)
    value  = first 8 digest bytes read as a little-endian 64-bit integer
    NID    = that integer written big-endian (8 bytes), base64-encoded with
             '+' and '-' as the last two alphabet characters, '=' padding removed

Because the function is one-way, names can only be recovered by hashing candidate
names and comparing. This module computes NIDs and checks lists of known names.

Command line:
    ps4nid.py NAME...                    print "NID<TAB>NAME" for each name
    ps4nid.py --selftest FILE            check every STUB("NID", name) pair of a
                                         reference list and print the match rate
    ps4nid.py --selftest FILE --tsv OUT  also write the verified pairs to OUT as
                                         "NID<TAB>name", sorted by name

Used as a module: nid(name), iter_stub_pairs(text), check_reference(text),
load_names_tsv(path).
"""

import argparse
import base64
import hashlib
import re
import sys

# The 16 bytes appended to every name before hashing.
NID_SUFFIX = bytes.fromhex("518D64A635DED8C1E6B039B1C3E55230")

# Alphabet of a NID and of the library/module ids that follow it in a symbol
# name ("NID#L#M"). Position in this string = value of the character (A = 0).
NID_ALPHABET = ("ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                "abcdefghijklmnopqrstuvwxyz"
                "0123456789+-")

# Name -> NID pairs known to be right; the self-test checks them before anything else.
KNOWN_PAIRS = (
    ("module_start", "BaOKcng8g88"),
    ("module_stop", "KpDMrPHvt3Q"),
    ("sceKernelUsleep", "1jfXLRVzisc"),
)

_NID_RE = re.compile(r"[A-Za-z0-9+\-]{11}")


def nid(name):
    """Return the NID (11 characters) of a symbol name given as str or bytes."""
    if isinstance(name, str):
        name = name.encode("utf-8")
    digest = hashlib.sha1(name + NID_SUFFIX).digest()
    value = int.from_bytes(digest[:8], "little")
    encoded = base64.b64encode(value.to_bytes(8, "big"), altchars=b"+-")
    return encoded.decode("ascii").rstrip("=")


def is_nid(text):
    """True if the text has the shape of a NID (11 characters of the NID alphabet)."""
    return _NID_RE.fullmatch(text) is not None


# One entry of a reference list: STUB("NID", name). The entries are C macro calls
# and a code formatter may have split one over two or three lines, so the pattern
# runs over the whole text instead of line by line. A name ends at the ')' that
# closes the call, which is always the last character of its line.
_STUB_RE = re.compile(r'STUB\(\s*"([^"]*)"\s*,\s*(.*?)\)[ \t]*\r?(?:\n|\Z)', re.S)


def iter_stub_pairs(text):
    """Yield (nid, name) for every STUB("NID", name) entry of a reference list."""
    for match in _STUB_RE.finditer(text):
        yield match.group(1), match.group(2).strip()


def check_reference(text):
    """Check every pair of a reference list against nid().

    Returns a dict with:
      total      number of STUB entries found
      verified   list of (nid, name) whose NID nid() reproduces; the name is the
                 one that hashes to the NID (see 'repaired')
      repaired   list of (nid, name as written, name that matches): entries that
                 only match after removing the white space inside the name. A code
                 formatter inserts a space in names such as "mparams.0", which it
                 takes for a number glued to an identifier.
      mismatched list of (nid as written, name, nid computed) that do not match
    """
    verified = []
    repaired = []
    mismatched = []
    total = 0
    for listed, name in iter_stub_pairs(text):
        total += 1
        if nid(name) == listed:
            verified.append((listed, name))
            continue
        compact = "".join(name.split())
        if compact != name and nid(compact) == listed:
            verified.append((listed, compact))
            repaired.append((listed, name, compact))
            continue
        mismatched.append((listed, name, nid(name)))
    return {"total": total, "verified": verified, "repaired": repaired,
            "mismatched": mismatched}


def write_names_tsv(path, pairs):
    """Write (nid, name) pairs as "NID<TAB>name" lines sorted by name."""
    with open(path, "w", encoding="utf-8", newline="\n") as out:
        for listed, name in sorted(pairs, key=lambda pair: (pair[1], pair[0])):
            out.write("%s\t%s\n" % (listed, name))


def load_names_tsv(path):
    """Read a "NID<TAB>name" file into a dict NID -> name.

    Lines that are empty or start with '#' are skipped. If a NID appears twice
    the first name wins.
    """
    names = {}
    with open(path, "r", encoding="utf-8") as handle:
        for line in handle:
            line = line.rstrip("\r\n")
            if not line or line.startswith("#"):
                continue
            listed, _, name = line.partition("\t")
            if name and listed not in names:
                names[listed] = name
    return names


def selftest(path, tsv_path=None, out=sys.stdout):
    """Run the known-pair checks and the reference-list check. Returns True if all is well."""
    ok = True
    for name, expected in KNOWN_PAIRS:
        got = nid(name)
        good = got == expected
        ok = ok and good
        out.write("known pair  %-16s -> %s  %s\n"
                  % (name, got, "ok" if good else "WRONG, expected " + expected))

    with open(path, "r", encoding="utf-8", errors="replace") as handle:
        text = handle.read()
    result = check_reference(text)
    total = result["total"]
    matched = len(result["verified"])
    rate = 100.0 * matched / total if total else 0.0
    out.write("reference list: %s\n" % path)
    out.write("pairs found: %d\n" % total)
    out.write("NID reproduced: %d of %d (%.3f%%)\n" % (matched, total, rate))
    out.write("  of which after removing white space inside the name: %d\n"
              % len(result["repaired"]))
    out.write("not reproduced: %d\n" % len(result["mismatched"]))
    for listed, name, computed in result["mismatched"][:20]:
        out.write("  %s  %s  (computed %s)\n" % (listed, name, computed))
    if len(result["mismatched"]) > 20:
        out.write("  ... and %d more\n" % (len(result["mismatched"]) - 20))
    if total == 0:
        out.write("no STUB(\"NID\", name) entry found: wrong file?\n")
        ok = False

    if tsv_path:
        write_names_tsv(tsv_path, result["verified"])
        out.write("wrote %d pairs to %s\n" % (matched, tsv_path))
    return ok


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Compute PS4 NIDs from symbol names, or check a reference list.")
    parser.add_argument("names", nargs="*", metavar="NAME",
                        help="symbol name to hash; prints NID<TAB>NAME")
    parser.add_argument("--selftest", metavar="FILE",
                        help='check every STUB("NID", name) pair of FILE')
    parser.add_argument("--tsv", metavar="OUT",
                        help="with --selftest: write the verified pairs to OUT")
    args = parser.parse_args(argv)

    if args.tsv and not args.selftest:
        parser.error("--tsv needs --selftest FILE")
    if not args.names and not args.selftest:
        parser.error("give at least one NAME, or --selftest FILE")

    for name in args.names:
        sys.stdout.write("%s\t%s\n" % (nid(name), name))
    if args.selftest:
        return 0 if selftest(args.selftest, args.tsv) else 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
