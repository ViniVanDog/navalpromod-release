"""Named rulesets: ``rulesets/<id>/ruleset.json``.

A ruleset is everything that decides how Promod plays: the format (team
size, ready-up, clock), the sailing and the battle values, and the rule
files (draft, class rules, gun families, the NOSTALGIA sailing table). The
host picks one with ``[server] ruleset``; the folder's name is its id.

A rule file in the ruleset's folder replaces the one in ``data/``, so a custom
ruleset copies only what it changes. A host keeps custom rulesets in
``[paths] rulesets`` (outside the release, so an upgrade keeps them); that
folder is searched before the shipped one. ``rulesets/official.json`` (made by
``tools/ruleset.py --write``) records each shipped ruleset's hash and values:
a server reports how it differs, and the master decides what is official.

The hash covers ``ruleset.json`` and every rule file, as raw bytes with CRLF
folded to LF, so the C++ lobby (``lobby/ruleset.cpp``) computes the same one.
"""
from __future__ import annotations

from dataclasses import dataclass, field
import hashlib
import json
from pathlib import Path
import re

from . import paths
from .model import PromodError

ROOT = paths.SERVER / 'rulesets'
OFFICIAL = 'official.json'
RULE_FILES = ('class_rules.json', 'draft_rules.json', 'gun_families.json', 'nostalgia_sailing.tsv')
MAX_CHANGED = 16
ID = re.compile(r'[a-z0-9_-]{1,32}')

# section -> key -> (kind, low, high, low exclusive); the battle listener's
# own limits, so a ruleset it would refuse never gets this far.
SCHEMA = {
    'format': {'minPerTeam': ('int', 1, 25, False), 'readyUp': ('bool',),
               'roundMinutes': ('float', 1, 60, False), 'intermission': ('float', 3, 300, False)},
    'sailing': {'model': ('model',), 'heelScale': ('float', 0, 10, True),
                'sailRateScale': ('float', 0, 10, True)},
    'battle': {'floodingScale': ('float', 0, 10, True), 'cannonFlightScale': ('float', 0, 5, True),
               'cannonDispersionScale': ('float', 0, 2, True), 'fireChanceScale': ('float', 0, 10, False),
               'repairUses': ('int', 0, 100, False)},
}

# Optional draft values (the C++ lobby's kSchema); left out, the draft
# rules' own behaviour applies. Listed here so official.json records them.
OPTIONAL = {
    'format': {'hiddenBans': ('bool',), 'banner': ('choice', 'captain', 'rotating'),
               'banOrder': ('choice', 'first', 'interleaved')},
    # How a round stays in daylight and where its ships start (the C++
    # lobby's kSchema; left out: sweep and random spawns at its defaults).
    'battle': {'daylight': ('choice', 'sweep', 'hold'), 'spawnRandom': ('bool',),
               'spawnDistanceMin': ('float', 100, 5000, False), 'spawnDistanceMax': ('float', 100, 5000, False),
               'spawnGapMin': ('float', 1.5, 10, False), 'spawnGapMax': ('float', 1.5, 10, False),
               'spawnAngle': ('float', 0, 90, False),
               # How bots play when [server] bots = fill.
               'leakRepairScale': ('float', 0, 100, True), 'leakRepairStopped': ('float', 1, 20, False),
               'botSkill': ('float', 0, 1, False), 'botSkillSpread': ('float', 0, 0.5, False),
               'botMaxOnPlayer': ('int', 0, 25, False), 'botRepairs': ('bool',),
               'botMatchAim': ('bool',), 'botMaxMiss': ('float', 0, 0.2, False)},
}


@dataclass
class Ruleset:
    id: str
    label: str
    folder: Path
    values: dict                      # 'section.key' -> value
    files: dict                       # rule file name -> the path used
    digests: dict                     # 'ruleset.json' and each rule file -> sha256
    hash: str
    modified: bool = True             # not a shipped ruleset, or differs from it
    changed: list = field(default_factory=list)

    def value(self, key: str):
        return self.values[key]

    def info(self) -> dict:
        return dict(id=self.id, label=self.label, hash=self.hash, modified=self.modified,
                    changed=list(self.changed))


def available(root: Path = ROOT, extra: Path | None = None) -> list[str]:
    found = set()
    for folder in (extra, root):
        if folder is not None and folder.is_dir():
            found.update(p.name for p in folder.iterdir() if (p / 'ruleset.json').is_file())
    return sorted(found)


def file_digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes().replace(b'\r\n', b'\n')).hexdigest()


def combined(digests: dict) -> str:
    text = ''.join(f'{name}\0{digests[name]}\n' for name in sorted(digests))
    return hashlib.sha256(text.encode('utf-8')).hexdigest()


def _check(section: str, key: str, value, spec):
    where = f'{section}.{key}'
    kind = spec[0]
    if kind == 'bool':
        if type(value) is not bool:
            raise PromodError(f'{where} must be true or false')
        return value
    if kind == 'choice':
        if value not in spec[1:]:
            raise PromodError(f"{where} must be " + ' or '.join(f"'{v}'" for v in spec[1:]))
        return value
    if kind == 'model':
        if value not in ('nostalgia', 'legacy'):
            raise PromodError(f"{where} must be 'nostalgia' or 'legacy'")
        return value
    if kind == 'int' and type(value) is not int:
        raise PromodError(f'{where} must be a whole number')
    if kind == 'float' and (type(value) not in (int, float)):
        raise PromodError(f'{where} must be a number')
    low, high, exclusive = spec[1], spec[2], spec[3]
    if not (value > low if exclusive else value >= low) or not value <= high:
        raise PromodError(f'{where} must be above {low} and at most {high}' if exclusive
                          else f'{where} must be {low}-{high}')
    return value


def same(a, b) -> bool:
    """JSON equality: numbers by value, true is not 1."""
    return (type(a) is bool) == (type(b) is bool) and a == b


def parse(document) -> tuple[str, dict]:
    """The label and the flat values of a ruleset.json; every key is required."""
    if not isinstance(document, dict):
        raise PromodError('a ruleset must be a JSON object')
    version = document.get('schemaVersion')
    if type(version) not in (int, float) or version != 1:
        raise PromodError('schemaVersion must be 1')
    label = document.get('label')
    if not isinstance(label, str) or not 1 <= len(label.strip()) <= 48:
        raise PromodError('label must be text, 1-48 characters')
    unknown = sorted(set(document) - {'schemaVersion', 'label', 'note', *SCHEMA})
    if unknown:
        raise PromodError(f'unknown key {unknown[0]!r}')
    values = {}
    for section, keys in SCHEMA.items():
        given = document.get(section)
        if not isinstance(given, dict):
            raise PromodError(f'{section} must be an object')
        extra = sorted(set(given) - set(keys) - set(OPTIONAL.get(section, {})))
        if extra:
            raise PromodError(f'unknown key {section}.{extra[0]}')
        for key, spec in keys.items():
            if key not in given:
                raise PromodError(f'{section}.{key} is missing')
            values[f'{section}.{key}'] = _check(section, key, given[key], spec)
        for key, spec in OPTIONAL.get(section, {}).items():
            if key in given:
                values[f'{section}.{key}'] = _check(section, key, given[key], spec)
    for low, high in (('battle.spawnDistanceMin', 'battle.spawnDistanceMax'),
                      ('battle.spawnGapMin', 'battle.spawnGapMax')):
        if low in values and high in values and values[low] > values[high]:
            raise PromodError(f'{low} must not be above {high}')
    return label.strip(), values


def load(ruleset_id: str, root: Path = ROOT, data: Path | None = None, extra: Path | None = None) -> Ruleset:
    """The ruleset from extra/<id> (the host's) or root/<id> (shipped);
    compared with root's official.json."""
    if not ID.fullmatch(ruleset_id or ''):
        raise PromodError(f'ruleset {ruleset_id!r}: use lower-case letters, digits, - and _ (at most 32)')
    folder = root / ruleset_id
    if extra is not None and (extra / ruleset_id / 'ruleset.json').is_file():
        folder = extra / ruleset_id
    source = folder / 'ruleset.json'
    if not source.is_file():
        found = ', '.join(available(root, extra)) or 'none'
        where = f'{extra} or {root}' if extra is not None else f'{root}'
        raise PromodError(f'ruleset {ruleset_id!r} not found in {where} (found: {found})')
    try:
        document = json.loads(source.read_text(encoding='utf-8'))
    except (OSError, ValueError) as error:
        raise PromodError(f'{source}: {error}') from None
    try:
        label, values = parse(document)
    except PromodError as error:
        raise PromodError(f'{source}: {error}') from None
    data = data or paths.DATA
    files = {name: folder / name if (folder / name).is_file() else data / name for name in RULE_FILES}
    for name, path in files.items():
        if not path.is_file():
            raise PromodError(f'ruleset {ruleset_id!r}: {name} missing (looked in {folder} and {data})')
    digests = {'ruleset.json': file_digest(source)}
    digests.update({name: file_digest(path) for name, path in files.items()})
    ruleset = Ruleset(ruleset_id, label, folder, values, files, digests, combined(digests))
    compare(ruleset, root / OFFICIAL)
    return ruleset


def compare(ruleset: Ruleset, official_path: Path) -> None:
    """Fills modified and changed from rulesets/official.json."""
    try:
        official = json.loads(official_path.read_text(encoding='utf-8'))
    except (OSError, ValueError):
        official = {}
    entry = official.get(ruleset.id) if isinstance(official, dict) else None
    if not isinstance(entry, dict):
        ruleset.modified, ruleset.changed = True, []
        return
    ruleset.modified = entry.get('hash') != ruleset.hash
    changed = []
    shipped = entry.get('values') or {}
    for key in sorted(ruleset.values):
        if key not in shipped or not same(shipped[key], ruleset.values[key]):
            before = json.dumps(shipped[key]) if key in shipped else '-'
            changed.append(f'{key} {before}→{json.dumps(ruleset.values[key])}')
    digests = entry.get('files') or {}
    for name in RULE_FILES:
        if digests.get(name) != ruleset.digests[name]:
            changed.append(f'file {name}')
    ruleset.changed = changed[:MAX_CHANGED]


def official_entries(root: Path = ROOT, data: Path | None = None) -> dict:
    """What rulesets/official.json holds for the rulesets in the tree."""
    entries = {}
    for ruleset_id in available(root):
        ruleset = load(ruleset_id, root, data)
        entries[ruleset_id] = dict(label=ruleset.label, hash=ruleset.hash, values=ruleset.values,
                                   files={name: ruleset.digests[name] for name in RULE_FILES})
    return entries


def official_text(root: Path = ROOT, data: Path | None = None) -> str:
    return json.dumps(official_entries(root, data), indent=2, sort_keys=True, ensure_ascii=False) + '\n'
