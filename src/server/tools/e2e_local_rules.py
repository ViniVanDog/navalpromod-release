"""Every setting of the Offline / LAN page, on real servers.

- the page's table of options (LocalRules.cs) and the server's own
  (ruleset.cpp, kSchema and kSetSchema) name the same values and limits;
- a server starts with every option changed at once, and says it is changed;
- one starts for each ready battle size (1v1 to 25v25), all three sets, and
  offers teams of that size;
- one starts whatever a host presses and types on the page, and --check says
  what it comes to: 60 random pages;
- 18v18 with six bans a team bans twelve ships and fills both teams;
- the hosting guide's examples of guns and item values start a server;
- a book, an upgrade and a perk turned off are offered to nobody, and a
  player who has them sails without them;
- other guns: each ship is offered them, a deck that can't take them gets
  the fallback, and every bot sails with them in the real battle.

    python3 tools/e2e_local_rules.py [--port 29200]

Run from server/, with the client tests built (client/tests/run.sh).
"""
import argparse
import json
import re
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

SERVER = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SERVER / 'tools'))

import e2e_round as e2e  # noqa: E402
from lobby_process import Lobby  # noqa: E402

CLIENT = SERVER.parent / 'client/tests/bin/promod-client-tests.dll'
MAPS = ['santos@line', 'santos@frigates', 'santos@coastal']
KINDS = {'int': 'Whole', 'float': 'Number', 'bool': 'Switch'}
BY_HAND = {'sets.shipsPerRate', 'sets.guns', 'sets.teamSize'}   # buttons of their own on the page, not in its table
LEFT_OUT = {'sets.teamCap', 'sets.brSpread', 'sets.copiesPerShip'}   # the server fits them to the size


def client(*args):
    return json.loads(subprocess.run(['dotnet', str(CLIENT), *map(str, args)], capture_output=True, text=True, check=True).stdout)


def check_table(options):
    """The same options, kinds and limits as the server's."""
    source = (SERVER / 'lobby/ruleset.cpp').read_text(encoding='utf-8')
    rows = re.findall(r'^    \{"(\w+)", "(\w+)", "(\w+)"(?:, ([\d.]+), ([\d.]+), (true|false))?', source, re.M)
    server = {f'{section}.{key}': (kind, float(low or 0), float(high or 0), above == 'true') for section, key, kind, low, high, above in rows}
    if len(server) < 45:
        raise e2e.Failure(f'only {len(server)} options read from ruleset.cpp')
    page = {f"{o['section']}.{o['key']}": o for o in options if o['section'] != 'server'}
    mine = set(server) - BY_HAND - LEFT_OUT
    if mine != set(page):
        raise e2e.Failure(f'options on one side only: {sorted(mine ^ set(page))}')
    for name, option in page.items():
        kind, low, high, above = server[name]
        if option['kind'] != KINDS.get(kind, 'Pick'):
            raise e2e.Failure(f"{name} is {kind} on the server, {option['kind']} on the page")
        if kind in ('int', 'float') and (option['low'], option['high'], option['above']) != (low, high, above):
            raise e2e.Failure(f"{name}: the server takes {low} to {high}, the page {option['low']} to {option['high']}")
    print(f'  {len(page)} options, as the server has them: OK')


def start(folder, name, port, rules, base='public', maps=MAPS, bots=True, check_first=False):
    """A server with the files the page writes for these changes."""
    folder = folder / name
    (folder / 'local').mkdir(parents=True)
    (folder / 'server').symlink_to(SERVER)
    settings = folder / 'settings.json'
    settings.write_text(json.dumps(dict(base=base, bots=bots, rules=rules)), encoding='utf-8')
    made = client('--local-rules', settings, port, ','.join(maps))
    if made['kept'] != rules:
        raise e2e.Failure(f"{name}: the page dropped something: {str(rules)[:1500]} became {str(made['kept'])[:1500]}")
    local = folder / 'local'
    for at, config in ((local, made['config']), (folder / made['checkFolder'], made['checkConfig'])):
        at.mkdir(exist_ok=True)
        (at / 'server.cfg').write_text(config, encoding='utf-8')
        if made['ruleset']:
            (at / 'rulesets' / base).mkdir(parents=True)
            (at / 'rulesets' / base / 'ruleset.json').write_text(json.dumps(made['ruleset']), encoding='utf-8')
    if check_first:   # as on the page, before anything ever ran here
        check(folder)
    try:
        lobby = Lobby(name, [str(SERVER / 'lobby/bin/promod-server'), '-c', 'server.cfg'], port, folder, cwd=local)
    except SystemExit:
        raise e2e.Failure(f"{name}: the server refused it: {(folder / 'log.txt').read_text(errors='replace')[-600:]}") from None
    lobby.folder = folder
    return lobby


def changed(option):
    """A value the option takes that is not its lowest, highest or usual one."""
    if option['kind'] == 'Switch':
        return True
    if option['kind'] == 'Pick':
        return option['values'][-1]
    if option['kind'] == 'Text':
        return '30.0.0.0/8' if option['key'] == 'networks' else 'Aço e pólvora'
    low, high = option['low'], option['high']
    return {'server.port': None, 'server.max_players': 40, 'format.minPerTeam': 2, 
            'sets.bansPerTeam': 1, 'battle.spawnDistanceMax': 3000, 'battle.spawnGapMax': 8}.get(
        f"{option['section']}.{option['key']}", int(low + (high - low) * .4) + (option['above'] and high < 3) if option['kind'] == 'Whole' or high > 2 else round(low + (high - low) * .4, 2))


def every_option(folder, port, options):
    rules = {}
    for option in options:
        value = changed(option)
        if value is None:
            continue
        for path in ([option['section']],) if option['section'] != 'sets' else [['sets', s] for s in ('line', 'frigates', 'coastal')]:
            at = rules
            for step in path:
                at = at.setdefault(step, {})
            at[option['key']] = value
    for spec in rules['sets'].values():
        spec.update(pickMode='draft', guns={'fallback': 'navy'}, items={'1601': {'*': 1.5}})
    # Every book, upgrade and perk the page lists.
    pools = json.loads((CLIENT.parents[2] / 'loader/official_loadouts.json').read_text(encoding='utf-8'))['pools']
    rules['items'] = {str(i): {'*': 1.2} for i in sorted({i for pool in pools for i in pool if i})}
    rules['items']['1601'] = {'SHIP_MAX_SPEED': 0.5}
    lobby = start(folder, 'every-option', port, rules, base='match')
    try:
        info = lobby.request('GET', '/promod/info', ip='127.0.0.1')[1]
        if not info['ruleset']['modified'] or not info['ruleset']['changed'] or info['ruleset']['id'] != 'match':
            raise e2e.Failure(f"the list should say what was changed: {info['ruleset']}")
        if info.get('maxPlayers') != 40 or info.get('name') != 'Aço e pólvora':
            raise e2e.Failure(f"server options did not arrive: {info.get('maxPlayers')} {info.get('name')}")
        ana = e2e.Captain(lobby, 'Ana', '127.0.0.2', 0, acts=False)
        scales = ana.state().get('itemScales')
        if len(scales) != len(rules['items']) or scales['1601'] != {'*': 1.5, 'SHIP_MAX_SPEED': 0.5}:
            raise e2e.Failure(f'item values did not arrive: {scales}')
    finally:
        lobby.stop()
    print('  a server with every option changed: OK')


def ready_size(folder, port, size, rules):
    lobby = start(folder, f'size-{size}', port, rules, base='match' if size == '1' else 'public')
    try:
        info = lobby.request('GET', '/promod/info', ip='127.0.0.1')[1]
        if info.get('teamSize') != int(size):
            raise e2e.Failure(f"{size}v{size}: the server offers {info.get('teamSize')}")
    finally:
        lobby.stop()
    weak = [line for line in (lobby.folder / 'log.txt').read_text(encoding='utf-8').splitlines() if ' WARNING ' in line and 'draft' in line]
    if weak:
        raise e2e.Failure(f'{size}v{size} is a weak draft: {weak}')
    return size


def guide_examples(folder, port):
    guide = (SERVER.parents[1] / 'docs/hosts/Hosting a server.md').read_text(encoding='utf-8')
    found = [json.loads('{' + block + '}') for block in re.findall(r'```json\n("(?:sets|items)".*?)```', guide, re.S)]
    found = [rules for rules in found if 'items' in rules or any('guns' in spec for spec in rules['sets'].values())]
    if len(found) != 3:
        raise e2e.Failure(f'the guide should show guns, item values and items turned off once each, it has {len(found)}')
    for i, rules in enumerate(found):
        start(folder, f'guide-{i}', port + i, rules).stop()
    print("  the guide's examples of guns and items: OK")


def check(folder):
    """What the server says the page's files come to, as the page asks it."""
    made = subprocess.run([str(SERVER / 'lobby/bin/promod-server'), '-c', 'server.cfg', '--check'], cwd=folder / 'check',
                          capture_output=True, text=True, timeout=60)
    found = [line[6:] for line in made.stdout.splitlines() if line.startswith('CHECK ')]
    if not found:
        raise e2e.Failure(f'the check says nothing of use: {(made.stdout + made.stderr)[-600:]}')
    return made.returncode, json.loads(found[0]) if found else None, made.stdout + made.stderr


def random_page(folder, port, n, page):
    lobby = start(folder, f'random-{n}', port, page['rules'], base=page['base'], bots=page['bots'])
    try:   # beside the running server: the check opens no port and touches no career
        code, sets, said = check(lobby.folder)
    finally:
        lobby.stop()
    if code or not sets:
        raise e2e.Failure(f'random-{n}: the check failed: {said[-600:]}')
    for name, spec in page['rules'].get('sets', {}).items():
        made, wanted = sets[name], spec.get('teamSize') or sum(spec.get('shipsPerRate', {}).values()) or 5
        if made['teamSize'] != wanted or not 1 <= made['copies'] <= wanted or made['floor'] > made['cap']:
            raise e2e.Failure(f'random-{n}: {name}: {made}, the page asked for {wanted} ships')
        free, asked = spec.get('pickMode') == 'free', spec.get('bansPerTeam')
        if (free and made['bans']) or (asked is not None and not free and made['bans'] > asked):
            raise e2e.Failure(f'random-{n}: {name}: {made["bans"]} bans a team of {asked}')


def grown(folder, port, size, rules):
    """A 5v5 that grows to a size is the page's own team of it, and says so."""
    lobby = start(folder, f'grown-{size}', port, {'format': {'autoGrow': True}, 'server': {'max_players': 2 * size}})
    try:
        sets = check(lobby.folder)[1]
    finally:
        lobby.stop()
    for name, spec in rules['sets'].items():
        if 'shipsPerRate' not in spec:   # a free pick of any rate
            continue
        most = sets[name].get('grown') or {}
        if sets[name]['teamSize'] != 5 or most.get('teamSize') != size or most['ships'] != spec['shipsPerRate']:
            raise e2e.Failure(f"{name} grows to {most}, the page's {size}v{size} is {spec}")


def many_bans(folder, port):
    """18v18 Line with six bans a team, which once left captains nothing to ban."""
    rules = {'sets': {'line': {'bansPerTeam': 6, 'shipsPerRate': {'1': 4, '2': 4, '3': 6, '4': 4}}},
             'format': {'banSeconds': 20, 'pickSeconds': 5, 'claimSeconds': 5, 'loadoutSeconds': 30}}
    lobby = start(folder, 'many-bans', port, rules, maps=['santos@line'], check_first=True)
    try:
        sets = check(lobby.folder)[1]
        if sets['line']['bans'] != 6 or sets['line']['copies'] < 2:
            raise e2e.Failure(f'18v18 with six bans: {sets["line"]}')
        ana, began = e2e.Captain(lobby, 'Ana', '127.0.0.2', 0, acts=True), time.monotonic()
        while time.monotonic() - began < 60:
            state = ana.state()
            if e2e.phase_of(state) == 'fitting':
                break
            ana.play(state, time.monotonic())
            time.sleep(.1)
        else:
            raise e2e.Failure('18v18 with six bans: the draft took over a minute')
        draft = state['draft']
        if len(draft['bans']) != 12 or any(len(team['picks']) != 18 for team in draft['teams']):
            raise e2e.Failure(f"18v18 with six bans: {len(draft['bans'])} bans, {[len(t['picks']) for t in draft['teams']]} ships")
    finally:
        lobby.stop()
    print('  18v18 with six bans a team: OK')


def turned_off(folder, port):
    """The same loadout with everything offered, and with one item of each kind off in Line."""
    timers = {'banSeconds': 5, 'pickSeconds': 5, 'claimSeconds': 5, 'loadoutSeconds': 60}
    official = json.loads((CLIENT.parents[2] / 'loader/official_loadouts.json').read_text(encoding='utf-8'))
    ship = official['sets']['line']['ships'][0]
    kinds = {'modules': ship['modules'][0], 'books': ship['books'][0], 'perks': ship['perks']}
    items = {kind: next(i for i in official['pools'][pool] if i) for kind, pool in kinds.items()}

    def offers(name, port, rules):
        lobby = start(folder, name, port, {'server': {'max_players': 4}, 'format': timers, **rules}, maps=['santos@line'])
        try:
            ana = e2e.Captain(lobby, 'Ana', '127.0.0.2', 0, acts=True)
            status, reply = ana.call('equipment', preset=ship['preset'])
            if status != 200:
                raise e2e.Failure(f'no equipment: {status} {reply}')
            got = {'modules': set(), 'books': set(), 'perks': set()}
            for slot in reply['equipment']['slots']:
                if slot['kind'] in got:
                    got[slot['kind']] |= {choice['id'] for choice in slot['choices']} - {0}
            for group in reply['perks']['groups']:
                got['perks'] |= {choice['id'] for choice in group['choices']}
            values = reply['equipment']['values']
            taken, answer = ana.call('fit', preset=ship['preset'], values=dict(values, books=[items['books']] + values['books'][1:]))
            return got, taken, answer
        finally:
            lobby.stop()
    whole, taken, answer = offers('items-on', port, {})
    if taken != 200:
        raise e2e.Failure(f'the book should fit while it is offered: {taken} {answer}')
    off = {'sets': {'line': {'items': {str(i): {'offered': False} for i in items.values()}}}}
    fewer, refused, answer = offers('items-off', port + 5, off)
    for kind, item in items.items():
        if whole[kind] - fewer[kind] != {item} or fewer[kind] - whole[kind]:
            raise e2e.Failure(f"{kind}: {item} alone should be gone: {sorted(whole[kind] ^ fewer[kind])}")
    if refused == 200:
        raise e2e.Failure('a book that is turned off was fitted')
    print('  items turned off: OK')


def guns(folder, port):
    families = {i: name for name, family in json.loads((SERVER / 'data/gun_families.json').read_text(encoding='utf-8'))['families'].items() for i in family['templateIds']}
    chosen = {'1': 'navy', '2': 'congreve', '3': 'carronade', 'fallback': 'blomefield'}
    timers = {'banSeconds': 5, 'pickSeconds': 5, 'claimSeconds': 5, 'loadoutSeconds': 30}
    lobby = start(folder, 'guns', port, {'server': {'max_players': 4}, 'format': timers, 'sets': {'line': {'guns': chosen}}}, maps=['santos@line'])
    try:
        ana = e2e.Captain(lobby, 'Ana', '127.0.0.2', 0, acts=True)
        ships = json.loads((CLIENT.parents[2] / 'loader/official_loadouts.json').read_text(encoding='utf-8'))['sets']['line']['ships']
        for ship in ships:
            rate, preset = str(ship['rate']), ship['preset']
            status, reply = ana.call('equipment', preset=preset)
            while status == 429:   # the server's own pace
                time.sleep(.5)
                status, reply = ana.call('equipment', preset=preset)
            if status != 200:
                raise e2e.Failure(f'{preset}: no equipment: {status} {reply}')
            equipment = reply['equipment']
            got = {families.get(i) for i in equipment['values']['cannons'] if i} - {None}
            if not got <= {chosen[rate], chosen['fallback']} or chosen[rate] not in got or equipment['gunFamily'] != chosen[rate]:
                raise e2e.Failure(f'{preset} (rate {rate}) should have {chosen[rate]}, it has {got}')
        if {ship['rate'] for ship in ships} != {1, 2, 3}:
            raise e2e.Failure('the line set should have three rates')
        deadline = time.monotonic() + 240
        while e2e.phase_of(state := ana.state()) != 'active':
            if time.monotonic() > deadline:
                raise e2e.Failure(f'guns: no battle, phase {e2e.phase_of(state)}')
            ana.play(state, time.monotonic())
            time.sleep(.3)
        roster = (lobby.folder / 'local/state/active.roster').read_text(encoding='utf-8')
        names = {'navy': 'NAVY', 'congreve': 'CONGREVE', 'carronade': 'CARRONADE'}
        rows = [line for line in roster.splitlines() if line.startswith('bot\t')]
        for name in names.values():
            if not any(name in row.upper() for row in rows):
                raise e2e.Failure(f'no bot sails with {name}:\n' + '\n'.join(rows[:3]))
    finally:
        lobby.stop()
    print('  other default guns, offered and sailed with: OK')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--port', type=int, default=29200)
    port = parser.parse_args().port
    given = client('--local-options')
    try:
        check_table(given['options'])
        with tempfile.TemporaryDirectory() as temp, ThreadPoolExecutor(6) as pool:
            folder = Path(temp)
            pages = client('--local-random', 7, 60)
            jobs = [pool.submit(random_page, folder, port + 200 + 5 * n, n, page) for n, page in enumerate(pages)]
            jobs += [pool.submit(many_bans, folder, port + 190), pool.submit(turned_off, folder, port + 90), pool.submit(guide_examples, folder, port + 80), pool.submit(every_option, folder, port, given['options']), pool.submit(guns, folder, port + 10)]
            sizes = [pool.submit(ready_size, folder, port + 20 + 10 * i, size, rules) for i, (size, rules) in enumerate(given['sizes'].items())]
            sizes += [pool.submit(grown, folder, port + 100 + 5 * i, int(size), rules) for i, (size, rules) in enumerate(given['sizes'].items()) if int(size) > 5 and any('shipsPerRate' in spec for spec in rules['sets'].values())]
            for job in sizes:
                job.result()
            print(f"  ready sizes {', '.join(given['sizes'])}, chosen and grown to: OK")
            for job in jobs:
                job.result()
            print(f'  {len(pages)} pages pressed and typed at random: OK')
    except e2e.Failure as failure:
        print(f'FAIL: {failure}', file=sys.stderr)
        return 1
    print('e2e local rules: OK')
    return 0


if __name__ == '__main__':
    sys.exit(main())
