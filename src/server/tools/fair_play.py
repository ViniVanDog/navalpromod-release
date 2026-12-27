#!/usr/bin/env python3
"""Did the server play by the rules it named? Reads players' demos.

A server signs, in every demo, which rules it plays by and which ship it gave
that player (server/lobby/demos.h). Here the battle in the demo is held against
an unchanged battle server of this version, which says what those ships may do
(promod-battle --describe-ships, --check-shots):

    python3 server/tools/fair_play.py [--key 1a2b-3c4d-5e6f-7a8b] DEMO [DEMO ...]

A demo that was changed after the battle says nothing of the server and is not
judged (tools/demo_check.py says what was changed). --key: the server's key, as
its log and /promod/info give it; without it, whoever changed a demo could have
signed it again with a key of their own.

Exit code: 0 nothing wrong, 1 something the rules don't allow, 2 can't be read.
What it can and can't show: docs/hosts/Demos as evidence.md. Standard library only.
"""

import argparse
import bisect
import collections
import contextlib
import io
import json
import math
import os
from pathlib import Path
import statistics
import struct
import subprocess
import sys
import tempfile

from battle_judge import SERVER, Judge, bot, cannons_of
from demo_battle import FIRST_SCENE, MAST, SAIL, STRUCTURE, Battle, Luck, commitment
import demo_check
from demo_check import Report, wrapped
from demo_file import Damaged, Demo, clock, plain

ITEMS = SERVER.parent / 'client' / 'loader' / 'official_loadouts.json'
SIDES = {5, 6, 7, 8}
PLACES = {SAIL: 'a sail', MAST: 'a mast', STRUCTURE: 'the hull'}
GRAPE = 3
SINGLE = 28  # where a FIRE says that it is one gun's (kShipFireModeOffset)
LATE = 1.5  # s: how much closer together two broadsides may arrive than they were fired
SPEED_OVER, SPEED_WINDOW, SPEED_TIMES, COASTING = 1.05, 5.0, 3, 40_000
LAUNCHED = 3000  # ms: by then a broadside has rolled
LONGEST_FLIGHT = 30_000  # ms: a ball's, with room
OFF_LUCK = 1.0  # m, and 1 in 500 of the range: how far from its drawn spot a ball may seem to fall
PUSHED = 0.3  # of that
OFF_GUN = 2.0  # m: how far from its gun a ball may seem to leave
MOST_BEFORE = 1000  # shots a ship may have fired before the demo begins
ODDS = 4.5  # standard deviations


class Limits:
    """The most any ship the rules offer may do: nobody is told another captain's items."""

    def __init__(self, judge, ships, rules):
        offer = json.loads(ITEMS.read_text(encoding='utf-8'))
        pools = offer['pools']
        presets = {}
        values = rules.get('values') if isinstance(rules.get('values'), dict) else {}
        for group in offer['sets'].values():
            for ship in group['ships']:
                pool = presets.setdefault(ship['preset'], [[set(), 0], [set(), 0], [set(), 0]])
                for kind, (lists, slots, key) in enumerate(((ship['modules'], len(ship['modules']), 'upgradeSlots'), (ship['books'], len(ship['books']), 'bookSlots'),
                                                            ([ship['perks']], ship['perkSlots'], 'perkSlots'))):
                    for each in lists:
                        pool[kind][0].update(pools[each])
                    own = [v for k, v in values.items() if k.endswith('.' + key) and demo_check.whole(v)]
                    pool[kind][1] = max([pool[kind][1], slots, *own])
        self.offered, self.woods = presets, {item for pair in offer['woods'].values() for item in pair}
        self.known = {}
        woods = sorted(tuple(pair) for pair in offer['woods'].values())
        plain_ones = judge.describe([bot(preset, f's{i}') for i, preset in enumerate(presets)])
        by_template = collections.defaultdict(list)
        for each in plain_ones:
            by_template[each['template']].append(each)
        jobs, lines = [], []
        for template, guns in {(s.template, cannons_of(s, by_template[s.template][0]['slots'])) for s in ships if s.template in by_template}:
            for each in by_template[template]:
                pool = presets[each['preset']]
                kinds = [([(item,) for item in sorted(items)], most) for items, most in pool] + [(woods, 1)]
                rows = [()] + [row for items, _ in kinds for row in items]
                jobs.append((template, guns, kinds, len(lines), len(rows)))
                lines += [bot(each['preset'], f's{len(lines) + i}', row, guns) for i, row in enumerate(rows)]
        told = judge.describe(lines)
        for template, guns, kinds, first, count in jobs:
            rows = told[first:first + count]
            limit = self.known.setdefault((template, guns), dict(speeds=[0.0] * 144, reload={}, damage=0.0))
            limit['slots'], limit['takes'] = rows[0]['slots'], rows[0]['takes']

            def best(value, sign):
                """The plain ship's, with the best a captain can fit of each kind."""
                start, at, gain = value(rows[0]), 1, 0.0
                for items, most in kinds:
                    gains = sorted((sign * (value(row) - start) for row in rows[at:at + len(items)]), reverse=True)
                    gain += sum(g for g in gains[:most] if g > 0)
                    at += len(items)
                return start + sign * gain
            limit['speeds'] = [max(held, best(lambda row: row['speeds'][i], 1)) for i, held in enumerate(limit['speeds'])]
            for at, deck in enumerate(rows[0]['decks']):
                quickest = best(lambda row: min(s['reload'] for s in row['decks'][at]['shots'].values()), -1)
                hardest = best(lambda row: max(s['damage'] for s in row['decks'][at]['shots'].values()) * row['decks'][at]['armor'], 1)
                limit['damage'] = max(limit['damage'], hardest)
                for gun in deck['guns']:
                    key = deck['side'], gun
                    limit['reload'][key] = min(limit['reload'].get(key, math.inf), quickest)

    def of(self, ship):
        for (template, guns), limit in self.known.items():
            if template == ship.template and guns == cannons_of(ship, limit['slots']):
                return limit
        return None


def check_fitting(own, line, limits, report):
    """Could any captain have fitted that ship so? The server names what is in it, and what the rules offer is known."""
    fields = line.split('\t')
    fitted = [int(item) for item in fields[7].split(',') if item.isdigit()] if len(fields) > 7 else []
    pools = limits.offered.get(own['preset'])
    if not pools:
        return
    items = [item for item in fitted if item not in limits.woods]
    strange = [item for item in items if not any(item in offered for offered, _ in pools)]
    # More than it has places for: of one kind alone, or of them all.
    kinds = [([item for item in items if [item in each for each, _ in pools] == [each is offered for each, _ in pools]], slots) for offered, slots in pools]
    kinds += [(items, sum(slots for _, slots in pools)), ([item for item in fitted if item in limits.woods], 2)]
    if strange:
        report.bad(f"the ship this player was given has {len(strange)} items the rules don't offer it (number {strange[0]})")
    elif any(len(each) > room for each, room in kinds) or len(set(fitted)) < len(fitted):
        report.bad(f"the ship this player was given has more in it than fits: {len(items)} upgrades, books and perks")


def named(battle, scene):
    return 'your ship' if scene == battle.own else f'ship {scene - FIRST_SCENE + 1} ({plain(battle.ships[scene].template)})'


def reload_of(ship):
    return {(deck['side'], gun): min(s['reload'] for s in deck['shots'].values()) for deck in ship['decks'] for gun in deck['guns']}


def check_reload(battle, limits, own, report):
    last, wrong, seen = {}, {}, 0
    for ms, scene, context, _ in battle.fires:
        if scene not in battle.ships:
            continue
        if scene == battle.own and own:
            allowed = own['reloads']
        else:
            limit = limits.of(battle.ships[scene])
            allowed = limit['reload'] if limit else {}
        side = context[0]
        for gun in range(128):
            if not context[33 + gun // 8] >> gun % 8 & 1:
                continue
            key = side, gun
            before = last.get((scene, key))
            last[scene, key] = ms
            if before is None or key not in allowed:
                continue
            seen += 1
            took = (ms - before) / 1000
            if took < allowed[key] - LATE:
                wrong.setdefault(scene, []).append((ms, took, allowed[key]))
    for scene, found in wrong.items():
        ms, took, need = found[0]
        report.bad(f'{named(battle, scene)} fired the same gun again after {took:.0f} s, the first time at {clock(ms)}:'
                   f' the rules allow {need:.0f} s at the quickest ({len(found)} guns)')
    if seen and not wrong:
        report.good(f'no gun of any ship reloaded faster than the rules allow ({seen} reloads seen)')


def fastest(speeds, sails, heading, wind):
    """The most a ship makes with this much sail, this wind and its yards set best, m/s."""
    if sails <= 0:
        return 0.0
    level = min((sails + 24) // 25, 4) - 1
    point = (heading - wind) % 360 / 10
    return max(speeds[36 * level + int(point) % 36], speeds[36 * level + (int(point) + 1) % 36])


def check_speed(battle, limits, own, report):
    checked, wrong = 0, 0
    for scene, places in battle.places.items():
        sails = battle.sails.get(scene)
        limit = own if scene == battle.own and own else scene in battle.ships and limits.of(battle.ships[scene])
        if not limit or not sails or not battle.winds:
            continue
        checked += 1
        over, first, start, could = [], 0, None, collections.deque()
        for place in places:
            ms, x, z, heading = place
            if start and ms - start[0] < 1000 * SPEED_WINDOW:
                continue
            sail = sails[max(0, bisect.bisect(sails, (ms, 999)) - 1)][1]
            wind = battle.winds[max(0, bisect.bisect(battle.winds, (ms, 999)) - 1)][1]
            could.append((ms, fastest(limit['speeds'], sail, heading, wind)))
            while could[0][0] < ms - COASTING:  # it keeps its way for a while when the sails give less
                could.popleft()
            before, start = start, place
            if before is None:
                continue
            seconds = (ms - before[0]) / 1000
            way = math.radians(before[3] + wrapped(heading - before[3]) / 2)  # the wind also pushes it sideways
            speed = abs((x - before[1]) * math.sin(way) + (z - before[2]) * math.cos(way)) / seconds
            most = max(each for _, each in could)
            if speed > most * SPEED_OVER + 0.3:
                over.append((speed / max(most, 0.1), speed, most))
                first = first or ms
        if len(over) >= SPEED_TIMES:
            wrong += 1
            _, speed, most = max(over)
            report.bad(f"{named(battle, scene)} sailed {speed / 0.514444:.1f} knots where, with the best of everything, that wind and those sails"
                       f" give {most / 0.514444:.1f}: for {len(over) * SPEED_WINDOW:.0f} s, from {clock(first)}")
    if checked and not wrong:
        report.good(f'none of the {checked} ships sailed faster than the rules, the wind and its sails allow')


def check_orders(battle, report):
    """What the player ordered against what the server fired."""
    fired = collections.defaultdict(list)
    for ms, scene, context, _ in battle.fires:
        if scene == battle.own:
            fired[context[3:7], context[0]].append((ms, context))
    moved, answered, first = [], 0, None  # (degrees, share of the range, times the spread)
    for ms, _, order in battle.orders:
        found = fired.get((order[3:7], order[0]))
        if not found:
            continue
        _, context = found.pop(0)
        answered += 1
        asked, got = struct.unpack_from('<5f', order, 7), struct.unpack_from('<5f', context, 7)
        turned, further = abs(got[3] - asked[3]) * 90, abs(got[0] - asked[0]) / max(asked[0], 1)
        if turned > 1 or further > 0.05 or got[4] > asked[4] * 1.1:
            moved.append((turned, further, got[4] / max(asked[4], 1)))
            first = first or ms
    if moved:
        say = report.bad if len(moved) >= 3 else report.note
        say(f'the server changed {len(moved)} of {answered} shots from how they were ordered, the first at {clock(first)}: by up to {max(m[0] for m in moved):.1f} degrees,'
            f' {max(m[1] for m in moved):.0%} of the range and {max(m[2] for m in moved):.1f} times the spread. It does so when a game lies about its aim: demo_check.py tells which of the two lied')
    elif answered:
        report.good(f'all {answered} shots were fired as they were ordered')


def between(values, metres):
    at = min(max(metres / 50, 0), len(values) - 1)
    low = min(int(at), len(values) - 2)
    return values[low] + (values[low + 1] - values[low]) * (at - low)


def off_line(point, start, end):
    """How far a point is from the line between two others."""
    way = [b - a for a, b in zip(start, end)]
    length = sum(v * v for v in way)
    share = sum((p - a) * v for p, a, v in zip(point, start, way)) / length if length else 0
    return math.dist(point, [a + v * min(max(share, 0), 1) for a, v in zip(start, way)])


def odd_luck(places):
    """How balls fell that chance doesn't let fall so, or None. Places: -0.5 to 0.5 of the spread, each as likely."""
    n = len(places)
    if n < 20:
        return None
    mean = sum(places) / n
    if abs(mean) * math.sqrt(12 * n) > ODDS:
        return f'fell {abs(mean):.0%} of the spread off the aim on average, all to one side'
    wide = (sum(v * v for v in places) / n - 1 / 12) * math.sqrt(180 * n)
    return None if abs(wide) <= ODDS else 'fell too far from the aim' if wide > 0 else 'fell too close to the aim'


def check_balls(battle, judge, limits, line, own, report, luck=None):
    """Every ball of the player's own: did it leave as the rules draw it, fly as it must and do what it had to?"""
    hits = {hit.ball: hit for _, hit in battle.hits}
    fired = {struct.unpack_from('<i', context, 47)[0] for _, _, context in battle.balls}
    if len(hits) < len(battle.hits):
        report.bad(f'{len(battle.hits) - len(hits)} balls of this player struck or fell more than once')
    # Balls already on their way when the ship became theirs (they came back to it) were told to nobody.
    unfired = {hit.ball for ms, hit in battle.hits if ms > (battle.since or 0) + LONGEST_FLIGHT} - fired
    if unfired:
        report.bad(f'{len(unfired)} balls struck or fell for this player that nobody fired')
    lines, balls, aimed, last, stray = [], [], [], None, 0

    def speed_at(at):
        early = max(0, at - 10)
        (t0, a), (t1, b) = battle.poses[early], battle.poses[at]
        way = math.radians(b[4])
        return ((b[0] - a[0]) * math.sin(way) + (b[2] - a[2]) * math.cos(way)) / (t1 - t0) if t1 > t0 else 0.0

    sides = {deck['deck']: deck['side'] for deck in own['decks']}
    volleys, of_shot = collections.defaultdict(list), {}  # the server's own time of each broadside, by side
    for i, (_, scene, context, at) in enumerate(battle.fires):
        if scene == battle.own and at >= 0:
            volleys[context[0]].append((battle.poses[at][0], i))
    for at, scene, context in battle.balls:
        if scene != battle.own or at < 0:
            continue
        time, shot = struct.unpack_from('<f', context)[0], context[43:47]
        if shot not in of_shot:
            near = min(volleys.get(sides.get(context[4]), ()), key=lambda v: abs(v[0] - time), default=None)
            of_shot[shot] = near[1] if near and abs(near[0] - time) < 1 else None
        fire = of_shot[shot]
        if fire is None:
            stray += 1
            continue
        if last != (fire, context[42]):
            last = fire, context[42]
            when = max(0, bisect.bisect(battle.poses, (struct.unpack_from('<f', context)[0],)) - 1)
            lines.append(f"fire {scene} {speed_at(when)} {context[42]} {battle.fires[fire][2].hex()}")
        ball = struct.unpack_from('<i', context, 47)[0]
        hit = hits.get(ball)
        # The ship's place may have come before the ball that left there, or after it.
        about = range(max(0, at - 20), min(len(battle.poses), at + 6))
        lines.append(f'ball {context.hex()} {hit.age if hit and hit.age > 0 else 0} '
                     + ' '.join(' '.join(map(str, (*battle.poses[i][1], speed_at(i)))) for i in about))
        balls.append((context, hit))
        aimed.append((fire, context[4], context[5]))
    # Every gun the server says went off sends a ball, but for a ship lost, or a player gone, in between.
    end = min(battle.until, battle.down, battle.length) - LAUNCHED
    left = collections.Counter(of_shot.get(shot) for shot, _, _ in {(context[43:47], context[4], context[5]) for _, _, context in battle.balls})
    guns = {i: sum(bin(byte).count('1') for byte in context[33:49]) for i, (ms, scene, context, at) in enumerate(battle.fires)
            if scene == battle.own and at >= 0 and ms <= end}
    held_back = sum(max(0, n - left[i]) for i, n in guns.items())
    if held_back > max(2, sum(guns.values()) // 50):
        report.bad(f'{held_back} of the {sum(guns.values())} guns the server said this player fired sent no ball')
    if stray:
        report.bad(f'{stray} balls of this player belong to no shot the server said was fired')
    if not balls:
        report.note('this player fired no ball that can be checked')
        return
    slot = battle.own - FIRST_SCENE
    rows = [bot(own['preset'], f'other{i}') for i in range(slot)]
    rows = ['\t'.join([*row.split('\t')[:1], str(i % 2), *row.split('\t')[2:]]) for i, row in enumerate(rows)]
    fields = line.split('\t')
    fields[1] = '0'
    with tempfile.TemporaryDirectory() as folder:
        file = Path(folder, 'shots')
        file.write_text('\n'.join(lines) + '\n', encoding='utf-8', newline='\n')
        told = judge.run([*rows, '\t'.join(fields)], '--check-shots', str(file))
    if len(told) != len(balls):
        raise Damaged("the battle server didn't answer for every ball")

    outside, places, bent, slow, elsewhere = 0, {'across': [], 'along': []}, 0, 0, 0
    for (context, hit), said in zip(balls, told):
        out = False
        for i, way in enumerate(('across', 'along')):
            if said[way] is None:
                continue
            places[way].append(said[way])
            out |= abs(said[way]) > 0.5 + 3 / max(said['spread'][i], 1)
        outside += out
        elsewhere += said['apart'] > OFF_GUN
        slow += 'speed' in said and abs(said['speed'][0] / said['speed'][1] - 1) > 0.01
        if hit and 'last' in said and hit.slot != SAIL:  # a ball flies on through sails
            bent += off_line(hit.at, *said['last']) > 1
    # A ball or two may leave as the ship is struck and turned; a rule broken shows in more.
    few = max(2, len(balls) // 50)
    if outside > few:
        report.bad(f'{outside} of {len(balls)} balls of this player left outside the spread the rules give them')
    if elsewhere > few:
        report.bad(f'{elsewhere} of {len(balls)} balls of this player did not leave where their guns were')
    if slow > few:
        report.bad(f'{slow} of {len(balls)} balls of this player left faster or slower than the rules say')
    if bent:  # nothing disturbs a ball's flight
        report.bad(f'{bent} of {len(balls)} balls of this player ended where they could not have flown')
    odd = {way: odd_luck(found) for way, found in places.items() if outside <= few}
    for way, how in odd.items():
        if how:
            report.bad(f"the luck of this player's {len(places[way])} balls is no luck: {'along the range' if way == 'along' else 'to the sides'} they {how}")
    if outside <= few and slow <= few and elsewhere <= few and not bent and not any(odd.values()):
        report.good(f"all {len(balls)} balls of this player left within the spread the rules give, and fell in it as chance does" if len(places['across']) >= 20
                    else f'all {len(balls)} balls of this player left within the spread the rules give (too few to judge their luck)')

    if luck:
        check_luck(battle, luck, own, [(*each, said) for each, said in zip(aimed, told)], report)

    check_hits(battle, limits, own, balls, report)


def check_hits(battle, limits, own, balls, report):
    """What the player's balls did to ships."""
    decks = {deck['deck']: deck for deck in own['decks']}
    checked, wrong = 0, []
    for context, hit in balls:
        deck = decks.get(context[4])
        shot = deck and deck['shots'].get(str(context[42]))
        if not shot or not hit or hit.water or not hit.damage:
            continue
        metres = math.dist(hit.at, struct.unpack_from('<3f', context, 6))
        checked += 1
        through = between(shot['penetration'], metres)
        if abs(hit.penetration - through) > 0.02 * through + 0.5:
            wrong.append(f'a ball went through {hit.penetration:.0f} cm of wood, not the {through:.0f} the rules give it at {metres:.0f} m')
            continue
        if hit.slot in SIDES and (hit.penetration >= hit.final) != hit.through and context[42] != GRAPE:
            wrong.append(f'a ball of {hit.penetration:.0f} cm {"went through" if hit.through else "bounced off"} {hit.final:.0f} cm')
            continue
        base = shot['damage'] * between(shot['fade'], metres)
        target = limits.of(battle.ships[hit.scene]) if hit.scene in battle.ships else None
        for did, slot in hit.damage:
            exact = None
            if slot in SIDES and target:
                most = base * deck['armor'] * target['takes'].get(str(slot), 1)
                exact = [share * most for share in deck['colors'] or [1]] if hit.through and slot == hit.slot else None
            elif slot == STRUCTURE:
                most = base * deck['structure']
                exact = [most] if hit.slot == STRUCTURE else None  # behind a side only a share of it gets there
            elif slot == MAST:
                most = base * deck['mast']
            elif slot == SAIL:
                most = base * deck['sail'] * shot['hole']
            else:
                continue
            if did > 1.01 * most or exact and not any(abs(did - each) <= 0.01 * each for each in exact):
                wrong.append(f'a ball did {did:.1f} damage to {PLACES.get(slot, "a side")}, not {"the" if exact else "at most the"} {max(exact) if exact else most:.1f} the rules give it')
                break
    if wrong:
        report.bad(f'{len(wrong)} of the {checked} hits of this player were not what the rules say: {wrong[0]}')
    elif checked:
        report.good(f'the {checked} hits of this player did what the rules say')


def check_taken(battle, limits, report):
    """The damage the player took: never more than every gun fired at anyone could do."""
    if not battle.synced:
        return
    ship = battle.ships[battle.own]
    sides = [i for i, (slot, _, _) in enumerate(ship.modules) if slot in SIDES]
    held, lost = {i: ship.modules[i][2] for i in sides}, []
    for ms, values, as_it_is in battle.synced:
        if ms >= battle.alight:  # a fire eats at the sides too
            break
        for i in sides:
            if i in values:
                if values[i] < held[i] and not as_it_is:
                    lost.append((ms, held[i] - values[i]))
                held[i] = values[i]
    could = []
    for ms, scene, context, _ in battle.fires:
        if scene != battle.own and scene in battle.ships:
            limit = limits.of(battle.ships[scene])
            if not limit:
                return  # a ship these rules don't know: no telling what it does
            could.append((ms, limit['damage'] * sum(bin(byte).count('1') for byte in context[33:49])))
    for ms, _ in lost:
        if any(ms - 6000 <= at <= ms + 1000 for at in battle.blasts):
            continue  # a ship that blows up tears at those around it
        took = sum(damage for at, damage in lost if ms - 5000 <= at <= ms)
        most = sum(damage for at, damage in could if ms - 35_000 <= at <= ms)
        if took > most * 1.01 + 1:
            report.bad(f'this player lost {took:.0f} of their sides in 5 s at {clock(ms)}: all guns fired by then could do {most:.0f}')
            return
    if lost:
        report.good(f'the {sum(d for _, d in lost):.0f} damage to this player\'s sides is no more than the guns fired could do')


def item_values(values, chosen):
    """What a ruleset's values make of the items in one of its sets (lobby/ruleset.cpp item_scales): the set's own last."""
    out = {}
    for start in ('items.', f'sets.{chosen}.items.'):
        for key, value in values.items():
            item, _, effect = key[len(start):].partition('.')
            if key.startswith(start) and effect and effect != 'offered':
                out.setdefault(item, {})[effect] = value
    return out


def secrets_in(demos):
    """Every round's secret these demos hold: battle -> secrets. Whoever says it, only the right one fits the commitment."""
    out = collections.defaultdict(set)
    for demo in demos:
        for answer in demo.kept:
            for battle, luck in ((answer.battle, answer.about.get('luck')), ((answer.about.get('luckBefore') or {}), answer.about.get('luckBefore'))):
                battle = battle.get('battle') if isinstance(battle, dict) else battle
                if isinstance(luck, dict) and isinstance(luck.get('secret'), str) and isinstance(battle, str):
                    out[battle].add(luck['secret'])
    return out


def round_luck(battle, demo, secrets, report):
    """The round's luck, when the server settled it before the shots and showed it after them; else None, and why."""
    if not battle.commits:
        report.note('the server did not settle the luck of the shots beforehand (an older one): it is judged by averages only')
        return None
    if len(battle.commits) > 1 or battle.unnamed:
        report.bad("the server changed what it had settled of the shots' luck during the battle")
        return None
    name = demo.header.get('battle')
    right = [secret for secret in secrets if commitment(name, secret) == battle.commits[0]]
    if right:
        return Luck(name, right[0])
    said = {answer.about['luck']['secret'] for answer in demo.kept if not answer.false and answer.battle == name
            and isinstance(answer.about.get('luck'), dict) and isinstance(answer.about['luck'].get('secret'), str)}
    # The client writes how the round ended before it closes the demo, and asks for the last signature after that.
    ended = next((data for kind, _, data in reversed(demo.records) if kind == demo_check.END), b'')
    with contextlib.suppress(ValueError):
        ended = json.loads(ended)
    if said:
        report.bad("the secret the server showed after the round is not the one it had settled the shots' luck with")
    elif isinstance(ended, dict) and 'outcome' in ended and demo.end is not None and not demo.end.false:
        report.bad("the round was over when the server signed the end of this demo, and it kept back the secret that shows the shots' luck")
    else:
        report.note("the luck of the shots can't be checked yet: the round's secret is shown when it is over, and this player had left. It is in the"
                    ' demo of anyone who stayed, or in one of the round after it (give both), and in the server\'s log (--secret)')
    return None


def check_luck(battle, luck, own, judged, report):
    """Did each ball fall where the secret says? judged: (volley, deck, gun, what the judge says of the ball), a volley being
    a place in battle.fires."""
    ship = battle.own - FIRST_SCENE
    pellets = {deck['deck']: deck.get('balls', 1) for deck in own['decks']}
    count = {i: n for n, i in enumerate((i for i, (_, scene, _, _) in enumerate(battle.fires) if scene == battle.own), 1)}
    guns = collections.defaultdict(list)
    for volley, deck, gun, said in judged:
        if said['across'] is not None:
            guns[volley, deck, gun].append(said)

    def off(which, before):
        """How far each ball of these guns fell from its spot, in the most it may, had the ship fired `before` shots before this demo."""
        out = []
        for volley, deck, gun in which:
            fire = battle.fires[volley][2]
            most = OFF_LUCK + struct.unpack_from('<f', fire, 7)[0] / 500
            drawn = [luck.ball(ship, count[volley] + before, deck, gun, pellet)
                     for pellet in range(1 if fire[SINGLE] == 1 else max(pellets.get(deck, 1), 1))]
            for said in guns[volley, deck, gun]:  # which pellet it is nobody says: the nearest of those left
                far = [max(abs(said[way] - spot[i]) * said['spread'][i] / most for i, way in enumerate(('across', 'along')) if said[way] is not None)
                       for spot in drawn]
                out.append(min(far, default=math.inf))
                if far:
                    del drawn[far.index(min(far))]
        return out
    # A captain who came back, or took the place of a bot, did not see all its shots: the number of the first is looked for.
    first = sorted(guns)[:24]
    before = next((n for n in range(MOST_BEFORE) if statistics.median(off(first, n)) <= 1), 0) if first else 0
    all_off = off(guns, before)
    wrong = sum(each > 1 for each in all_off)
    early = sum(ms < battle.named for ms, scene, _, _ in battle.fires if scene == battle.own)
    if wrong > max(2, len(all_off) // 50):
        report.bad(f'{wrong} of {len(all_off)} balls of this player fell elsewhere than the luck the server had settled before the battle')
    elif len(all_off) > 20 and statistics.median(all_off) > PUSHED:
        report.bad(f'the {len(all_off)} balls of this player were pushed a little from where the server had settled they fall')
    elif all_off:
        report.good(f'{"all " if not wrong else f"{len(all_off) - wrong} of "}{len(all_off)} balls of this player fell where the server had settled it before they were fired'
                    + (f', but for {early} shots fired before it said so' if early else '') + (f' (their ship had fired {before} shots before)' if before else ''))


def check_rules(battle, report):
    rules = battle.rules
    values = rules.get('values') if isinstance(rules.get('values'), dict) else {}
    if (rules.get('items') or {}) != item_values(values, rules.get('set')):
        report.bad('the server gave items other strengths than the rules it names')
    name = plain(rules.get('label') or rules.get('id'))
    if battle.other_rules:
        report.bad('the server signed two different sets of rules for this battle')
    try:
        official = json.loads((SERVER / 'rulesets/official.json').read_text(encoding='utf-8'))
    except (OSError, ValueError):
        official = {}
    known = [each for each in official.values() if each.get('hash') == rules.get('hash')]
    if not known:
        report.note(f'the server says it plays by rules of its own, "{name}": the battle is held against what it says of them')
        return
    changed = [key for key, value in known[0]['values'].items() if values.get(key) != value] + [key for key in values if key not in known[0]['values']]
    if changed:
        report.bad(f'the server names the official rules "{name}", but not their values: {", ".join(plain(key) for key in changed[:5])}')
    else:
        report.good(f'the server says it plays by the official rules "{name}"')


def check_whole(demo, report, trusted):
    """What a player changed in their demo after the battle must not be held against the server."""
    if demo.taken:  # one side of the server's own
        return
    seals = Report()
    with contextlib.redirect_stdout(io.StringIO()) as said:
        demo_check.check_seals([demo], seals, trusted)
    if seals.wrong:
        why = next(line for line in said.getvalue().splitlines() if 'WRONG' in line).split('WRONG')[1].strip()
        raise Damaged(f'not judged, for it is not what the server sent: {why}')
    for line in said.getvalue().splitlines():
        if line.startswith('  note   '):  # what of it nothing vouches for
            report.note(line[9:])
    if seals.keys and not trusted:
        report.note(f'signed with the key {" and ".join(seals.keys)}: ask the host whether it is the server\'s, and name it with --key')


def check_demo(demo, report, battle_server=None, gamedata=None, trusted=(), secrets=()):
    check_whole(demo, report, trusted)
    battle = Battle(demo)
    if battle.own is None or battle.own not in battle.ships:
        raise Damaged('no ship of its player\'s own is in it')
    if battle.rules is None:
        report.unproven(demo, f'the server did not say by which rules it plays in {demo.name} (an older one, or a demo of no whole minute):'
                              ' held against the official ones')
        battle.rules = {}
    else:
        check_rules(battle, report)
    if not any(answer.key for answer in demo.kept):
        report.unproven(demo, f'nothing in {demo.name} is signed: the server can deny what it said')
    judge = Judge(battle.rules, battle_server, gamedata)
    limits = Limits(judge, battle.ships.values(), battle.rules)
    own, line = None, battle.lines.get(battle.own)
    if line and len(line.split('\t')) >= 5 and '\n' not in line and not line.startswith('#'):
        fields = line.split('\t')
        fields[0] = 'bot'
        line = '\t'.join(fields)
        own = judge.describe([line])[0]
        own['reloads'] = reload_of(own)
        held = {slot: base for slot, _, base in battle.ships[battle.own].modules}
        other = [name for slot, (name, most, _) in own['slots'].items()
                 if int(slot) in SIDES | {3} and int(slot) in held and abs(held[int(slot)] - most) > 0.01 * most]
        guns = cannons_of(battle.ships[battle.own], own['slots']), cannons_of(Fitted(own), own['slots'])
        if own['template'] != battle.ships[battle.own].template or guns[0] != guns[1]:
            report.bad('the ship this player sailed is not the one the server says it gave them')
            own = None
        elif other:
            report.bad(f"this player's ship had other hit points than the rules give it ({', '.join(sorted(other))})")
        else:
            report.good(f"this player's ship was the one the server says it gave them: {plain(own['preset'])}")
    else:
        report.note('the server did not say which ship it gave this player: only the limits every ship has are checked')
    if battle.others and own:
        report.note('later the player watched or took over another ship: only the one the server gave them is looked at closely')
    if own:
        check_fitting(own, line, limits, report)
    check_orders(battle, report)
    luck = round_luck(battle, demo, secrets, report)
    if own:
        check_balls(battle, judge, limits, line, own, report, luck)
    check_reload(battle, limits, own, report)
    check_speed(battle, limits, own, report)
    check_taken(battle, limits, report)


class Fitted:
    """A described ship, as cannons_of reads one."""

    def __init__(self, described):
        guns = {deck['slot']: deck['gun'] for deck in described['decks']}
        self.modules = [(slot, gun, 1.0) for slot, gun in guns.items()]


def views(path, folder):
    """The demos in a file: a player's own, or from the server's each captain's side."""
    demo = Demo(path)
    if not demo.server:
        return [demo]
    out = []
    for name in sorted({part['name'] for part in demo.connections().values() if not part['watcher']}):
        target = os.path.join(folder, f'{len(out)}.napdemo')
        with contextlib.redirect_stdout(io.StringIO()):
            demo_check.take(name, path, target)
        out.append(Demo(target))
    return out


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('demos', nargs='+', metavar='DEMO')
    parser.add_argument('--battle-server', help='an unchanged promod-battle of the version the demo was recorded with')
    parser.add_argument('--gamedata', help="the server's gamedata folder")
    parser.add_argument('--key', action='append', default=[], metavar='KEY', help="the server's key, as its log and /promod/info give it (again for another)")
    parser.add_argument('--secret', action='append', default=[], metavar='SECRET', help="a round's secret, as the server's log gives it once the round is over")
    options = parser.parse_args(arguments)
    report, claims, commits, unread = Report(), {}, {}, False
    with tempfile.TemporaryDirectory() as folder:
        held = []
        for path in options.demos:
            with contextlib.suppress(OSError, Damaged):  # said below
                held.append(Demo(path))
        secrets = secrets_in(held)
        for path in options.demos:
            try:
                for demo in views(path, folder):
                    print(f'{plain(os.path.basename(path), 100)}: {demo.name}')
                    check_demo(demo, report, options.battle_server, options.gamedata, options.key, [*secrets[demo.header.get('battle')], *options.secret])
                    said = Battle(demo)
                    if said.rules is not None and claims.setdefault(demo.battle, said.rules) != said.rules:
                        report.bad('the server told two players different rules for the same battle')
                    if said.commits and commits.setdefault(demo.battle, said.commits) != said.commits:
                        report.bad("the server settled the shots' luck in two ways for the same battle")
            except (OSError, Damaged) as error:
                print(f'{plain(os.path.basename(path), 100)}: {error}')
                unread = True
            except (ArithmeticError, LookupError, TypeError, ValueError, struct.error, subprocess.SubprocessError) as error:
                # Nonsense in the file must not pass for a server that cheats (exit code 1).
                print(f'{plain(os.path.basename(path), 100)}: this demo makes no sense ({type(error).__name__})')
                unread = True
    print('Something here breaks the rules the server named.' if report.wrong else
          'Not everything could be read.' if unread else 'Nothing here breaks the rules the server named.')
    return 1 if report.wrong else 2 if unread else 0


if __name__ == '__main__':
    sys.exit(main())
