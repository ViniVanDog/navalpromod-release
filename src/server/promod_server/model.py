"""Promod catalogue, identity ledger and team eligibility (no world economy)."""
from __future__ import annotations

import json
import math
from pathlib import Path
import sqlite3
import threading
from .progression import COUNTERS, rank_profile


class PromodError(ValueError):
    pass


def map_modes(arena: dict, sets: dict) -> list[str]:
    """The battle sets a map runs: explicit `modes`, else every set whose
    three rates its tier allows."""
    rates = set(arena['tier']['allowedRates'] or ())
    if 'modes' not in arena:
        return [name for name, spec in sets.items() if set(spec['rates']) <= rates]
    modes = arena['modes']
    if not isinstance(modes, list) or len(modes) != len(set(modes)) or set(modes) - set(sets):
        raise PromodError(f"{arena['id']}: unknown or repeated battle mode")
    for mode in modes:
        if not set(sets[mode]['rates']) <= rates:
            raise PromodError(f"{arena['id']}: {mode} needs rates its tier does not allow")
    return list(modes)


def load_maps(path: Path, *, allow_preview: bool = False, sets: dict | None = None) -> list[dict]:
    document = json.loads(path.read_text())
    if document.get('schemaVersion') != 1 or document.get('teamSize') != 5:
        raise PromodError('expected Promod schema 1, five ships per team')
    maps = document.get('maps', [])
    ids = [m['id'] for m in maps]
    if len(ids) != len(set(ids)):
        raise PromodError('duplicate map identity')
    for m in maps:
        if not m.get('enabled', False):
            continue
        rates = m['tier']['allowedRates']
        profile = m.get('battleProfile')
        preview = (allow_preview and document.get('status') == 'local-map-preview'
                   and m['tier']['status'] == 'preview')
        if (not (m['tier']['status'] == 'confirmed' or preview) or not rates or
                any(type(r) is not int or not 1 <= r <= 7 for r in rates)):
            raise PromodError(f"{m['id']}: confirmed rates required")
        if not profile or not profile.get('scene') or not profile.get('terrainCentre'):
            raise PromodError(f"{m['id']}: authored terrain profile required")
        nations = m.get('teamNations')
        if (not isinstance(nations, list) or len(nations) != 2
                or any(type(n) is not int or not 0 <= n <= 255 for n in nations)):
            raise PromodError(f"{m['id']}: teamNations [left, right] required")
        if sets is not None:
            m['modes'] = map_modes(m, sets)
    return maps


def team_allowed(counts: list[int], team: int) -> bool:
    if type(team) is not int or team not in (0, 1) or counts[team] >= 5:
        return False
    after = counts.copy()
    after[team] += 1
    return after[team] <= after[1 - team] + 1  # the side behind may always be joined


def validate_terrain(maps: list[dict], manifest: dict, scale: float, scene: str) -> None:
    for arena in maps:
        if not arena.get('enabled'):
            continue
        profile = arena['battleProfile']
        if (profile.get('terrainPackage') != manifest.get('profile') or
                not isinstance(profile.get('worldScale'), (int, float)) or
                not math.isclose(profile['worldScale'], scale, rel_tol=1e-9) or
                profile['scene'] != scene):
            raise PromodError(f"{arena['id']}: terrain package, world scale or scene does not match the arena")


class Ledger:
    def __init__(self, path: Path):
        path.parent.mkdir(parents=True, exist_ok=True)
        self.lock = threading.RLock()
        self.db = sqlite3.connect(path, check_same_thread=False)
        self.db.executescript('''
          PRAGMA journal_mode=WAL;
          CREATE TABLE IF NOT EXISTS identities (
            id TEXT PRIMARY KEY, name TEXT NOT NULL, xp INTEGER NOT NULL DEFAULT 0);
          CREATE TABLE IF NOT EXISTS settlements (battle TEXT PRIMARY KEY);
          CREATE TABLE IF NOT EXISTS rotation (id INTEGER PRIMARY KEY CHECK(id=1), map_id TEXT);
          CREATE TABLE IF NOT EXISTS rotation_state (id INTEGER PRIMARY KEY CHECK(id=1), value TEXT NOT NULL);
          CREATE TABLE IF NOT EXISTS career_stats (id TEXT PRIMARY KEY, value TEXT NOT NULL);
          CREATE TABLE IF NOT EXISTS career_awards (
            battle TEXT NOT NULL, id TEXT NOT NULL, xp INTEGER NOT NULL,
            before_xp INTEGER NOT NULL, after_xp INTEGER NOT NULL,
            PRIMARY KEY(battle,id));
        ''')

    def stats(self, key):
        with self.lock:
            row = self.db.execute('SELECT value FROM career_stats WHERE id=?', (key,)).fetchone()
            return dict(dict.fromkeys(COUNTERS, 0), **(json.loads(row[0]) if row else {}))

    def profile(self, key, ranks):
        with self.lock:
            row = self.db.execute('SELECT name,xp FROM identities WHERE id=?', (key,)).fetchone()
            if row is None:
                raise PromodError('unknown career')
            latest = self.db.execute('SELECT battle,xp,before_xp,after_xp FROM career_awards WHERE id=? ORDER BY rowid DESC LIMIT 1', (key,)).fetchone()
            reward = None if latest is None else dict(generation=latest[0], xp=latest[1],
                rankBefore=rank_profile(ranks, latest[2])['rank'], rankAfter=rank_profile(ranks, latest[3])['rank'])
            return dict(rank_profile(ranks, row[1]), id=key, name=row[0], stats=self.stats(key), lastReward=reward)

    def identity(self, key: str, name: str) -> int:
        with self.lock, self.db:
            self.db.execute('INSERT INTO identities(id,name) VALUES (?,?) ON CONFLICT(id) DO UPDATE SET name=excluded.name', (key, name))
            return self.db.execute('SELECT xp FROM identities WHERE id=?', (key,)).fetchone()[0]

    def settle(self, battle: str, awards: dict[str, int], stats=None) -> bool:
        if any(type(xp) is not int or xp < 0 for xp in awards.values()):
            raise PromodError('invalid XP award')
        with self.lock, self.db:
            if self.db.execute('SELECT 1 FROM settlements WHERE battle=?', (battle,)).fetchone():
                return False
            combined, totals = {}, {}
            for key, xp in awards.items():
                combined[key] = combined.get(key, 0) + xp
            for key, values in (stats or {}).items():
                if (set(values) != set(COUNTERS)
                        or any(type(v) not in (int, float) or not math.isfinite(v) or v < 0 for v in values.values())
                        or any(type(values[k]) is not int for k in COUNTERS if k != 'hullDamage')
                        or values['rounds'] != 1 or values['wins'] + values['losses'] + values['draws'] != 1):
                    raise PromodError('invalid career statistics')
                target = totals.setdefault(key, dict.fromkeys(COUNTERS, 0))
                for field, value in values.items():
                    if field in ('rounds', 'wins', 'losses', 'draws'):
                        target[field] = max(target[field], value)
                    else:
                        target[field] += value
            if set(totals) - set(combined):
                raise PromodError('career statistics need an XP recipient')
            if any(v['wins'] + v['losses'] + v['draws'] != 1 for v in totals.values()):
                raise PromodError('conflicting career outcomes')
            for key, xp in combined.items():
                previous = self.db.execute('SELECT xp FROM identities WHERE id=?', (key,)).fetchone()
                if self.db.execute('UPDATE identities SET xp=xp+? WHERE id=?', (xp, key)).rowcount != 1:
                    raise PromodError('unknown XP recipient')
                self.db.execute('INSERT INTO career_awards VALUES (?,?,?,?,?)', (battle, key, xp, previous[0], previous[0] + xp))
                if key in totals:
                    before = self.stats(key)
                    self.db.execute('INSERT OR REPLACE INTO career_stats VALUES (?,?)',
                                    (key, json.dumps({k: before[k] + totals[key][k] for k in COUNTERS})))
            self.db.execute('INSERT INTO settlements VALUES (?)', (battle,))
            return True

    def rotation(self):
        """Last mode and, per mode, the last map played: {mode, maps}."""
        with self.lock:
            row = self.db.execute('SELECT value FROM rotation_state WHERE id=1').fetchone()
            return json.loads(row[0]) if row else dict(mode=None, maps={})

    def save_rotation(self, state):
        with self.lock, self.db:
            self.db.execute('INSERT OR REPLACE INTO rotation_state VALUES (1,?)', (json.dumps(state),))

    def close(self):
        self.db.close()
