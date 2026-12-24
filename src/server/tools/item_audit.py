"""The client's modules, books, cannons and perks against the lobby's and the
battle server's:

- the built loader's item changes (client/loader/ItemFixes.cs), run on the
  game's own classes by client/tests/items, against the lobby's catalogue
  (names, kinds, categories, hull limits, prices, every effect, gun stats);
- the same items against the battle server's modules.txt (kind and effects);
- a live C++ lobby for each set: every choice it offers on every hull, by the
  name the client would show;
- the modules and books offered, against tests/offered_items.json, so the
  offer cannot change unnoticed (--update writes it again).

    NA_GAME_DIR=/path/to/Naval\\ Action python3 tools/item_audit.py
        [--update] [--shipped] [--report FILE]        (from server/)

--shipped audits the game's own item list, without the loader's changes: it
must fail, which shows that the audit sees what it is for.
Needs gamedata/, arenas/, lobby/bin/promod-server and the loader built
(client/build.sh).
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

SERVER = Path(__file__).resolve().parents[1]
CLIENT = SERVER.parent / 'client'
sys.path.insert(0, str(SERVER))
sys.path.insert(0, str(SERVER / 'tools'))

from e2e_round import config  # noqa: E402
from lobby_process import Lobby  # noqa: E402
from promod_server import paths  # noqa: E402
from promod_server.drafting import complete_preset, excluded_presets, load_rules  # noqa: E402
from promod_server.game.economy import Economy  # noqa: E402
from promod_server.game.hulls import load_hulls  # noqa: E402
from promod_server.game.upgrades import read_modifiers  # noqa: E402

OFFERED = SERVER / 'tests' / 'offered_items.json'
CLASSES = ('ModuleTemplate', 'ShipUpgradeBookItemTemplate', 'CannonTemplate')
MODULE_TYPES = ('Regular', 'Permanent', 'Hidden')
SETS = {'line': 'santos@line', 'frigates': 'santos@frigates', 'coastal': 'santos@coastal'}
PORTS = {'line': 29720, 'frigates': 29740, 'coastal': 29760}

# Differences that are meant, as (item id, field). None today; say why beside each.
KNOWN = {}


def client_items(folder):
    """What the client holds: {'shipped': ..., 'fixed': ..., 'icons': n}."""
    game = os.environ.get('NA_GAME_DIR')
    if not game:
        sys.exit('set NA_GAME_DIR to a Naval Action folder')
    loader = CLIENT / 'loader' / 'bin' / 'Promod.Client.dll'
    for project, out in ((CLIENT / 'loader' / 'Promod.Client.csproj', loader.parent),
                         (CLIENT / 'tests' / 'items' / 'Promod.Client.Items.csproj', CLIENT / 'tests' / 'items' / 'bin')):
        built = subprocess.run(['dotnet', 'build', str(project), '-c', 'Release', '-o', str(out), '-v', 'quiet', '-nologo'],
                               capture_output=True, text=True)
        if built.returncode:
            sys.exit(built.stdout + built.stderr)
    output = Path(folder) / 'client.json'
    run = subprocess.run(['dotnet', str(CLIENT / 'tests/items/bin/promod-client-items.dll'), str(Path(game) / 'Client_Data/Managed'),
                          str(loader), str(paths.game('extracted/economy/item_templates.json')), str(output)],
                         capture_output=True, text=True)
    print(run.stdout.strip())
    if run.returncode:
        sys.exit(run.stderr)
    return json.loads(output.read_text(encoding='utf-8'))


def rows(modifiers):
    """Modifiers as the harness writes them."""
    return [dict(slot=m['Slot']['Value'], slotHidden=int(m['Slot']['DoNotDraw']), multiplication=int(m['Multiplication']),
                 absolute=m['Absolute'], percentage=m['Percentage'],
                 effects=[f"{i['Value']}:{int(i['DoNotDraw'])}" for i in m['MappingIds']]) for m in modifiers or []]


def same(a, b):
    if isinstance(a, bool) or isinstance(b, bool):
        return int(a or 0) == int(b or 0)
    if isinstance(a, (int, float)) and isinstance(b, (int, float)):
        return abs(a - b) <= 1e-6 * max(1.0, abs(a), abs(b))   # the client's numbers are floats
    if isinstance(a, list) and isinstance(b, list):
        return len(a) == len(b) and all(same(x, y) for x, y in zip(a, b))
    if isinstance(a, dict) and isinstance(b, dict):
        return a.keys() == b.keys() and all(same(a[k], b[k]) for k in a)
    return (a or '') == (b or '')


def against_lobby(client, economy):
    wrong = []
    templates = {str(t.id): t for t in economy.templates.values() if t.template_class in CLASSES}
    for missing in sorted(templates.keys() ^ client.keys(), key=int):
        wrong.append((int(missing), 'class', 'in one list only', ''))
    for item_id in sorted(templates.keys() & client.keys(), key=int):
        raw, ours = templates[item_id].raw, client[item_id]
        for field, value in ours.items():
            if field == 'icon':
                continue
            if field == 'class':
                theirs = templates[item_id].template_class
            elif field in ('Modifiers', 'ShipModifiers'):
                theirs = rows(raw.get(field))
            elif field == 'Upgrade':
                theirs = int(raw['Upgrade']['TemplateReference']['TemplateId'])
                # Books for a hidden S or L copy: the lobby points them at the
                # merged upgrade; the client keeps the game's own (Promod has
                # no book items, only what they teach).
                value = economy.sized_upgrade_aliases.get(value, value) if value not in economy.restored_ids else value
            elif field in raw:
                theirs = raw[field]
            else:
                continue
            if field == 'Name':
                theirs = templates[item_id].name
            if not same(value, theirs):
                wrong.append((int(item_id), field, value, theirs))
    return wrong


def against_battle(client):
    """The battle server's rows: effects to six decimals, hidden flags not kept."""
    wrong = []
    battle = read_modifiers()
    kinds = {}
    for line in paths.modules_catalogue().read_text().splitlines():
        fields = line.split()
        if fields and fields[0] == 'module':
            kinds[int(fields[1])] = fields[2]
    for item_id, effects in battle.items():
        ours = client.get(str(item_id))
        if ours is None or ours['class'] != 'ModuleTemplate':
            wrong.append((item_id, 'class', ours and ours['class'], 'a battle module'))
            continue
        mine = [(m['slot'], e.rsplit(':', 1)[0], m['absolute'], m['percentage']) for m in ours['Modifiers'] for e in m['effects']]
        if sorted((s, a) for s, a, _, _ in mine) != sorted((s, a) for s, a, _, _ in effects) or any(
                abs(x[2] - y[2]) > 1e-6 or abs(x[3] - y[3]) > 1e-6 for x, y in zip(sorted(mine), sorted(effects))):
            wrong.append((item_id, 'battle effects', mine, effects))
        if item_id in kinds and MODULE_TYPES[ours['ModuleType']] != kinds[item_id]:
            wrong.append((item_id, 'battle kind', MODULE_TYPES[ours['ModuleType']], kinds[item_id]))
    return wrong


def ask_lobby(name, hulls, results):
    """Every hull's fitting screen on a live lobby playing this set."""
    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp)
        cfg = config(folder, PORTS[name], SERVER / 'native/bin/promod-battle', maps=SETS[name])
        lobby = Lobby(name, [str(SERVER / 'lobby/bin/promod-server'), '-c', str(cfg)], PORTS[name], folder)
        try:
            token = None
            for hull in hulls:
                # Two requests a second per captain; a new captain, from a new
                # address, every ten (the burst) keeps this short.
                if hulls.index(hull) % 9 == 0:
                    number = hulls.index(hull) // 9
                    ip = f'127.0.{10 + number}.1'
                    if token:
                        lobby.request('POST', '/promod/call', {'action': 'leave'}, ip=ip, token=token)
                    status, joined, _ = lobby.request('POST', '/promod/join', {'name': f'Audit{number}', 'key': f'item-audit-key-{number:04d}', 'protocol': 4}, ip=ip)
                    token = joined.get('token') or joined.get('session')
                    if status != 200 or not token:
                        raise RuntimeError(f'join: {status} {joined}')
                status, reply, _ = lobby.request('POST', '/promod/call', {'action': 'equipment', 'preset': hull}, ip=ip, token=token)
                if status != 200 or 'equipment' not in reply:
                    raise RuntimeError(f'{hull}: {status} {str(reply)[:200]}')
                results[name][hull] = reply['equipment']['slots']
        except Exception as error:  # reported by main, with the set's name
            results[name]['error'] = f'{error!r}; log: {(folder / "log.txt").read_text(errors="replace")[-500:]}'
        finally:
            lobby.stop()


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    parser.add_argument('--update', action='store_true')
    parser.add_argument('--shipped', action='store_true')
    parser.add_argument('--report', type=Path)
    args = parser.parse_args()
    started = time.monotonic()
    economy = Economy.load()
    rules = load_rules()
    # The hulls the lobby drafts from (service.py, Promod.hulls and pool).
    hulls_ = [h for h in load_hulls(economy).values()
              if h.battle_spawnable and not h.trader and h.policy in ('candidate', 'dlc', 'custom') and h.preset not in rules['excludedPresets'] and complete_preset(h.preset)]
    rates = {name: spec['rates'] for name, spec in rules['sets'].items()}
    rate_of = {h.preset: h.rate for h in hulls_}
    pools = {name: sorted(h.preset for h in hulls_ if h.rate in rates[name] and h.preset not in excluded_presets(rules, name)) for name in SETS}
    results = {name: {} for name in SETS}
    asking = [threading.Thread(target=ask_lobby, args=(name, pools[name], results)) for name in SETS]
    for thread in asking:
        thread.start()
    with tempfile.TemporaryDirectory() as temp:
        dumped = client_items(temp)
    for thread in asking:
        thread.join()
    client = dumped['shipped' if args.shipped else 'fixed']
    failures = []

    def report(title, checked, wrong):
        wrong = [w for w in wrong if (w[0], w[1]) not in KNOWN]
        print(f'{"ok  " if not wrong else "FAIL"}  {title}: {checked} checked, {len(wrong)} wrong')
        for item_id, field, ours, theirs in wrong[:12]:
            print(f'        {item_id} {field}: client {str(ours)[:110]!r}, server {str(theirs)[:110]!r}')
        failures.extend((title, *w) for w in wrong)

    report("client and lobby catalogue", len(client), against_lobby(client, economy))
    report("client and battle catalogue", len(read_modifiers()), against_battle(client))

    offered = {}
    for name, hulls in results.items():
        if 'error' in hulls:
            failures.append((name, 0, 'lobby', hulls['error'], ''))
            print(f'FAIL  {name}: {hulls["error"]}')
            continue
        seen, wrong = {}, {}
        for hull, slots in hulls.items():
            place = ('largest', 'middle', 'smallest')[rates[name].index(rate_of[hull])]
            for slot in slots:
                for choice in slot['choices']:
                    if not choice['id']:
                        continue
                    seen[choice['id']] = choice['name']
                    ours = client.get(str(choice['id']))
                    if ours is None or ours['Name'].strip() != choice['name'].strip():
                        wrong[choice['id']] = (choice['id'], 'name', ours and ours['Name'], choice['name'])
                    elif slot['kind'] != 'cannons' and ours['icon'] is None:
                        wrong[choice['id']] = (choice['id'], 'icon', None, choice['name'])
                    if slot['kind'] != 'cannons':
                        offered.setdefault(slot['kind'], {}).setdefault(f'{name}/{place}', {})[str(choice['id'])] = choice['name']
        report(f'offered by a live lobby, {name} ({len(hulls)} hulls)', len(seen), list(wrong.values()))

    offered = {kind: {key: dict(sorted(items.items(), key=lambda i: int(i[0]))) for key, items in sorted(groups.items())}
               for kind, groups in sorted(offered.items())}
    if args.update and not any('error' in hulls for hulls in results.values()):
        OFFERED.write_text(json.dumps(offered, indent=1, ensure_ascii=False) + '\n', encoding='utf-8')
        print(f'written: {OFFERED}')
    elif any('error' in hulls for hulls in results.values()):
        print('FAIL  the offer was not compared: a lobby did not answer')
    else:
        committed = json.loads(OFFERED.read_text(encoding='utf-8')) if OFFERED.exists() else {}
        changed = [(0, f'{kind} {key}', committed.get(kind, {}).get(key), offered.get(kind, {}).get(key))
                   for kind in sorted(offered.keys() | committed.keys())
                   for key in sorted(offered.get(kind, {}).keys() | committed.get(kind, {}).keys())
                   if committed.get(kind, {}).get(key) != offered.get(kind, {}).get(key)]
        print(f'{"ok  " if not changed else "FAIL"}  the offer is the committed one (tests/offered_items.json)')
        for _, key, old, new in changed:
            old, new = old or {}, new or {}
            print(f'        {key}: gone {[old[i] for i in old if i not in new][:8]}, new {[new[i] for i in new if i not in old][:8]}')
        failures.extend(('offer', *c) for c in changed)
    if args.report:
        args.report.write_text(json.dumps([list(f) for f in failures], indent=1, default=str), encoding='utf-8')
    print(f'{len(failures)} differences, {time.monotonic() - started:.0f} s')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
