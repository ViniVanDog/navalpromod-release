"""Writes a roster for tests/battle_server_tests.cpp and prints the battle
server's command-line flags for it, one per line, as the lobby builds them
from the public ruleset and the arena pack, without the program name.

    python3 native/tests/battle_server_setup.py FOLDER
"""
import json
import os
import sys
from pathlib import Path

SERVER = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(SERVER))

from promod_server.game.battle_roster import RosterEntry, write_roster


def base_flags(arenas=SERVER / 'arenas'):
    """The flags the lobby gives the battle server, for the public ruleset."""
    rules = json.loads((SERVER / 'rulesets/public/ruleset.json').read_text(encoding='utf-8'))
    sailing, battle = rules.get('sailing', {}), rules.get('battle', {})
    game = Path(os.environ.get('PROMOD_GAMEDATA', SERVER / 'gamedata')).resolve()
    manifest = json.loads((arenas / 'server/manifest.json').read_text(encoding='utf-8'))
    maps = [m for m in json.loads((arenas / 'maps.json').read_text(encoding='utf-8'))['maps'] if m.get('enabled')]
    scales = {m['battleProfile']['worldScale'] for m in maps}
    if len(scales) != 1:
        raise SystemExit('every arena in a pack must share one world scale')
    units = float(manifest['legacyContract']['worldUnitsPerPixel']) * scales.pop()
    flags = ['--bind', '0.0.0.0', '--database', str(game / 'Database'), '--ship-data', str(game / 'extracted/ships'),
             '--combat-data', str(game / 'extracted/combat'), '--item-catalog', str(game / 'extracted/items/modules.txt'),
             '--units-per-pixel', repr(units), '--sailing-model', sailing.get('model', 'nostalgia')]
    # A pack whose land comes from the players' games has no height map. These
    # tests sail open sea (their roster names no place), so they need none.
    if 'land' not in manifest:
        flags += ['--heightmap', str(arenas / 'server/height_terrain_navigation.png')]
    if sailing.get('model', 'nostalgia') == 'nostalgia':
        flags += ['--nostalgia-table', str(SERVER / 'data/nostalgia_sailing.tsv'),
                  '--nostalgia-heel-scale', repr(float(sailing.get('heelScale', 1.0))),
                  '--nostalgia-sail-rate-scale', repr(float(sailing.get('sailRateScale', 1.0)))]
    for flag, key in (('--flooding-scale', 'floodingScale'), ('--leak-repair-scale', 'leakRepairScale'),
                      ('--leak-repair-stopped', 'leakRepairStopped'), ('--cannon-flight-scale', 'cannonFlightScale'),
                      ('--cannon-dispersion-scale', 'cannonDispersionScale'), ('--fire-chance-scale', 'fireChanceScale')):
        value = float(battle.get(key, 1.0))
        if abs(value - 1.0) > 1e-9:
            flags += [flag, repr(value)]
    if battle.get('repairUses'):
        flags += ['--repair-uses', str(battle['repairUses'])]
    return flags


def main():
    folder = Path(sys.argv[1]).resolve()
    folder.mkdir(parents=True, exist_ok=True)
    roster = folder / 'active.roster'
    # Two allies and an enemy, all Surprise with the default repair kits.
    write_roster(roster, [RosterEntry('player', 0, 4, 'Surprise', 'Gunner'),
                          RosterEntry('player', 0, 4, 'Surprise', 'Mate'),
                          RosterEntry('player', 1, 2, 'Surprise', 'Enemy')],
                 generation='unit', campaign='unit')
    flags = base_flags() + ['--roster', str(roster), '--instance-id', 'unit', '--campaign-id', 'unit',
                            '--port', '29891', '--battle-minutes', '5', '--battle-wait-seconds', '0',
                            '--wind', '135']
    print('\n'.join(flags))


if __name__ == '__main__':
    main()
