"""An unchanged battle server of this version, asked what a battle's rules allow (native/ship_judge.h), and the
roster lines it is asked with. Python's standard library only.
"""
import json
import os
from pathlib import Path
import subprocess
import tempfile

from demo_file import Damaged, plain

SERVER = Path(__file__).resolve().parents[1]


class Judge:
    """An unchanged battle server of this version, under the rules named."""

    def __init__(self, rules, battle=None, gamedata=None):
        self.binary = Path(battle or os.environ.get('PROMOD_BATTLE') or SERVER / 'native' / 'bin' / ('promod-battle' + '.exe' * (os.name == 'nt')))
        data = Path(gamedata or os.environ.get('PROMOD_GAMEDATA') or SERVER / 'gamedata')
        values = rules.get('values') if isinstance(rules.get('values'), dict) else {}

        def value(key, usual):
            got = values.get(key, usual)
            return got if isinstance(got, (int, float)) and not isinstance(got, bool) else usual

        self.command = [str(self.binary), '--promod', '--database', str(data / 'Database'), '--ship-data', str(data / 'extracted/ships'),
                        '--combat-data', str(data / 'extracted/combat'), '--item-catalog', str(data / 'extracted/items/modules.txt'),
                        '--cannon-flight-scale', repr(float(value('battle.cannonFlightScale', 1.5))),
                        '--cannon-dispersion-scale', repr(float(value('battle.cannonDispersionScale', 0.8)))]
        if values.get('sailing.model') == 'legacy':
            self.command += ['--sailing-model', 'legacy']
        else:
            self.command += ['--sailing-model', 'nostalgia', '--nostalgia-table', str(SERVER / 'data/nostalgia_sailing.tsv'),
                             '--nostalgia-heel-scale', repr(float(value('sailing.heelScale', 0.5))),
                             '--nostalgia-sail-rate-scale', repr(float(value('sailing.sailRateScale', 1.25)))]
        self.items = ''
        scales = rules.get('items') if isinstance(rules.get('items'), dict) else {}
        for item, effects in scales.items():
            for effect, factor in effects.items() if isinstance(effects, dict) else ():
                if str(item).isdigit() and isinstance(factor, (int, float)) and all(c.isupper() or c.isdigit() or c in '_*' for c in effect):
                    self.items += f'#item {item} {effect} {factor}\n'

    def run(self, lines, *arguments):
        with tempfile.TemporaryDirectory() as folder:  # closed before it is read: Windows shares no open file
            roster = Path(folder, 'roster')
            roster.write_text(self.items + '\n'.join(lines) + '\n', encoding='utf-8', newline='\n')
            done = subprocess.run(self.command + ['--roster', str(roster), *arguments], capture_output=True, text=True, encoding='utf-8',
                                  errors='replace', timeout=300)
        if done.returncode:
            raise Damaged('the battle server can\'t judge it: ' + plain(done.stderr.strip().splitlines()[-1] if done.stderr.strip() else 'no reason given', 200))
        return [json.loads(line) for line in done.stdout.splitlines() if line.startswith('{')]

    def describe(self, lines):
        """Each roster line's ship; at most 25 fit a side."""
        out = []
        for at in range(0, len(lines), 50):
            part = [line.split('\t') for line in lines[at:at + 50]]
            rows = ['\t'.join([f[0], str(i % 2), *f[2:]]) for i, f in enumerate(part)]
            out += self.run(rows, '--describe-ships')
        return out


def bot(preset, name, modules=(), cannons=''):
    line = f"bot\t0\t0\t{preset}\t{name}\t-\t-\t{','.join(map(str, modules)) or '-'}\t0,0"
    return line + ('\t-\t-\t-\t-\t' + cannons if cannons else '')


def cannons_of(ship, slots):
    """The guns a ship was seen with, as a roster names them."""
    fitted = {}
    for slot, name, base in ship.modules:
        deck = slots.get(str(slot), ('',))[0]
        if deck.startswith('DECK_') and name and base > 0:
            fitted[deck.replace('_LEFT', '').replace('_RIGHT', '')] = name
    return ','.join(f'{deck}={name}' for deck, name in sorted(fitted.items()))
