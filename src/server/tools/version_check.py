#!/usr/bin/env python3
"""The release version and the protocol, wherever they are written, agree;
and a build that no longer plays with a released version is not called it.

    python3 tools/version_check.py

Players and hosts are offered an update only when its version is newer than
theirs. A build with a new protocol and an old version refuses its own
release's players and offers them nothing, so tests/state/<version>/ (frozen
at every release, tools/e2e_state.py) records the protocol each one spoke.
"""
import json
import re
import sys
from pathlib import Path

SRC = Path(__file__).resolve().parents[2]
# Frozen before expect.json had a "protocol".
OLDER = {'0.1.0': 3, '0.1.1': 3, '0.1.2': 4}
PLACES = {  # file -> (what it says, how it says it); docs may be left out of a copy
    'server/lobby/web.h': (('version', r'kVersion = "([^"]+)"'),),
    'server/lobby/auth.h': (('protocol', r'kProtocol = (\d+);'),),
    'client/loader/LobbySession.cs': (('version', r'const string Text = "([^"]+)"'), ('protocol', r'const int Protocol = (\d+);')),
    '../docs/devs/HTTP protocol.md': (('version', r'\{"protocol": \d+, "version": "([^"]+)"'), ('protocol', r'\{"protocol": (\d+), "version"'),
                                      ('protocol', r'`kProtocol = (\d+)`')),
    '../docs/devs/Architecture.md': (('version', r'\*\*Release version\*\* \(`([^`]+)`'),),
}


def number(version: str) -> tuple:
    return tuple(int(part) for part in version.split('.'))


def released(src: Path) -> dict:
    """Every frozen version and the protocol it spoke."""
    out = {}
    for path in (src / 'server/tests/state').glob('*/expect.json'):
        version = path.parent.name
        out[version] = json.loads(path.read_text(encoding='utf-8')).get('protocol', OLDER.get(version))
    return out


def problems(src: Path = SRC) -> list[str]:
    found, said = [], {'version': {}, 'protocol': {}}
    for name, facts in PLACES.items():
        path = src / name
        if not path.is_file():
            if not name.startswith('../'):
                found.append(f'{name} is missing')
            continue
        text = path.read_text(encoding='utf-8-sig')
        for what, pattern in facts:
            match = re.search(pattern, text)
            if match:
                said[what].setdefault(match.group(1), []).append(Path(name).name)
            else:
                found.append(f'{name} does not say the {what}')
    for what, values in said.items():
        if len(values) > 1:
            found.append(f'the {what} differs: ' + '; '.join(f'{value} in {", ".join(names)}' for value, names in values.items()))
    if found:
        return found
    (version,), (protocol,) = said['version'], said['protocol']
    known = released(src)
    if known:
        newest = max(known, key=number)
        if number(version) < number(newest):
            found.append(f'version {version} is older than {newest}, which is released')
    if known.get(version) not in (None, int(protocol)):
        found.append(f'version {version} is released and speaks protocol {known[version]}; this build speaks {protocol}, so it needs a newer version')
    return found


def main() -> int:
    found = problems()
    for line in found:
        print(line, file=sys.stderr)
    return 1 if found else 0


if __name__ == '__main__':
    sys.exit(main())
