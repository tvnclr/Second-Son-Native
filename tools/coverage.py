# SPDX-License-Identifier: GPL-3.0-or-later
"""Which PS4 system symbols the game imports are not provided by this program yet.

Compares the SYSTEM IMPORTS section of the census (local/analysis/census.md, written by
tools/selfdump.py) with the HLE_FUNCTION / HLE_DATA registrations found under src/.

    python tools/coverage.py            summary per library and the missing names
    python tools/coverage.py libkernel  only the libraries named
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
REGISTRATION = re.compile(r'HLE_(?:FUNCTION|DATA)\(\s*"([^"]+)"\s*,\s*"([^"]+)"')
SECTION = re.compile(r'^### (\S+): \d+ symbols?')
SYMBOL = re.compile(r'^(\S{11})\s+(\S+)\s+(func|object|tls)\s+(\S+)')


def census():
    wanted = {}
    library = None
    inside = False
    for line in (ROOT / 'local/analysis/census.md').read_text(encoding='utf-8').splitlines():
        if line.startswith('## '):
            inside = line.startswith('## SYSTEM IMPORTS')
            continue
        if not inside:
            continue
        section = SECTION.match(line)
        if section:
            library = section.group(1)
            wanted[library] = []
            continue
        symbol = SYMBOL.match(line)
        if symbol and library:
            wanted[library].append(symbol.groups())
    return wanted


def registrations():
    found = {}
    for path in (ROOT / 'src').rglob('*.cpp'):
        if 'tests' in path.parts:
            continue
        for library, name in REGISTRATION.findall(path.read_text(encoding='utf-8')):
            found.setdefault(library, {})[name[4:] if name.startswith('nid:') else name] = path.name
    return found


def main():
    only = set(sys.argv[1:])
    wanted, found = census(), registrations()
    total = missing_total = 0
    for library in sorted(wanted):
        have = found.get(library, {})
        missing = [(nid, name, kind, users) for nid, name, kind, users in wanted[library]
                   if name not in have and nid not in have]
        total += len(wanted[library])
        missing_total += len(missing)
        if only and library not in only:
            continue
        print(f'{library}: {len(wanted[library]) - len(missing)}/{len(wanted[library])}')
        for nid, name, kind, users in missing:
            print(f'    {nid}  {name:44} {kind:6} {users}')
    census_names = {library: {name for _, name, _, _ in symbols} | {nid for nid, _, _, _ in symbols}
                    for library, symbols in wanted.items()}
    for library in sorted(found):
        extra = [name for name in found[library] if name not in census_names.get(library, set())]
        if extra and (not only or library in only):
            print(f'{library}: registered but not imported by the game: {", ".join(sorted(extra))}')
    print(f'TOTAL: {total - missing_total}/{total} provided, {missing_total} missing')


if __name__ == '__main__':
    main()
