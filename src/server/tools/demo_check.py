#!/usr/bin/env python3
"""Do demos of the same battle tell the same story?

    python3 tools/demo_check.py [--key 1a2b-3c4d-5e6f-7a8b] ANA.napdemo [BEA.napdemo SERVER.napdemo ...]
    python3 tools/demo_check.py --take ANA SERVER.napdemo ANA.napdemo

The first form checks one demo, or compares several of one battle: players'
own, the server's ([demos] record), or both. It looks at

- seals: during the battle every demo's running fingerprint goes to the server,
  which signs it with the time and passes it to all the players, whose own demos
  keep it. A demo that no longer fits the seals in it, or in the others, was
  changed or cut after the battle. Anybody can sign with a key of their own, so
  the key matters: --key names the server's (its log, /promod/info "demoKey");
- the server against a player: every message the player's demo says it got must
  be one the server's says it sent there, and the other way round for what must
  arrive; the same for the orders the player sent;
- two players: the ships' places and headings at one moment are the same
  message for everyone, so both demos must hold the same bytes;
- every player's guns: the game says with each order where the guns are and
  where the player looks, and an unchanged one turns them only to where the
  screen aims. Guns that turned elsewhere were turned by something else. The
  server does not fire such shots where they were meant to go, but the orders
  are in the demo.

It answers 0 when nothing contradicts, 1 when something does, 2 when a file
cannot be used. With 0 the last line still names every demo that nothing vouches
for. What that does and doesn't prove: docs/hosts/Demos as evidence.md.

The second form takes one player's side out of a server's demo, as a demo the
game can play (without that player's camera, which the server never sees).

Python's standard library only. Files may come from anyone: every length is
checked and nothing in them is run.
"""
import argparse
import bisect
import collections
import math
from pathlib import Path
import re
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))

from demo_file import (END, READY, RECEIVED, SENT, SHIP_INPUT, SHIP_OWN_UPDATE, SHIP_UPDATE, SHIPS_MANAGER, VIEW,  # noqa: E402
                       Damaged, Demo, Writer, clock, plain)

REQUEST_MANAGER = 2
LEAVING_MS = 1000
EDGE_MS = 5000  # near its end a demo may lack what was still on its way
LATE_MS = 45_000  # a game tells of each part well within this


class Signature:
    """Who holds a signed seal, whatever file it lies in: the server's key."""

    def __init__(self, key):
        self.fingerprint, self.name = key, f"the server's signature ({key})"

    def key(self):
        return 'signature', self.fingerprint


class Report:
    def __init__(self):
        self.wrong = 0
        self.alone = []  # demos nothing vouches for
        self.keys = []  # what the seals are signed with
        self.since = {}  # a later file's id -> until when the one before it was told of, ms of the battle
        self.once = {}  # what the server can have signed only one of: a captain's first file, the time a part of it was told
        self.whole = set()  # (id, n, seal) of each file that was signed as whole
        self.files = {}  # a file's id -> (the how manieth of its player's this battle, which player), as signed

    def good(self, text):
        print('  ok     ' + text)

    def note(self, text):
        print('  note   ' + text)

    def unproven(self, demo, text):
        self.alone += [demo] if demo not in self.alone else []
        self.note(text)

    def bad(self, text):
        self.wrong += 1
        print('  WRONG  ' + text)


def owners(demos):
    return ' and '.join(sorted({demo.name for demo in demos}))


def check_answers(demos, report, trusted):
    """The seals the demos hold: (server?, name) -> id -> n -> seal -> holder -> the first block of
    the holder's it stands in; and when the signed ones were told: id -> (n, seal) -> {(up to which block, ms of the battle)}."""
    said, told, keys, stories = {}, {}, {}, set()
    for demo in demos:
        wrong = collections.Counter()
        for answer in demo.kept:
            if answer.false:
                wrong["with a signature that doesn't fit: changed after the battle, or the server sent them so"] += 1
            elif answer.battle is not None and answer.battle != demo.header.get('battle'):
                wrong['of another battle'] += 1
            elif answer.key and trusted and answer.key not in trusted:
                wrong[f"signed with another key than the server's ({answer.key})"] += 1
            else:
                holder = keys.setdefault(answer.key, Signature(answer.key)) if answer.key else demo
                for server, name, id_, n, seal, at, file, who, marks, last, since in answer.seals:
                    held = said.setdefault((server, None if server else name), {}).setdefault(id_, {}).setdefault(n, {}).setdefault(seal, {})
                    held.setdefault(holder, answer.block)
                    if answer.key and at is not None:
                        # Its owner's answers have the times of all that was told of it before, each a part of this one.
                        told.setdefault(id_, {}).setdefault((n, seal), set()).update([(n, at)] + [mark for mark in marks if 0 < mark[0] < n])
                    if answer.key and not server:
                        report.files[id_] = file, who
                        for what, value in [((name, who, file), id_)] + [((id_, mark[0]), mark[1]) for mark in [(n, at)] + marks if mark[1] is not None]:
                            if report.once.setdefault(what, value) != value and (len(what) == 2 or who is not None):
                                stories.add(plain(name))
                        if since is not None:
                            report.since[id_] = since
                        if last:
                            report.whole.add((id_, n, seal))
        for what, count in wrong.items():
            report.bad(f'{demo.name} holds {count} list{"s" if count != 1 else ""} of seals {what}')
    if len(keys) > 1:
        report.bad(f'the seals are signed with {len(keys)} different keys ({", ".join(sorted(keys))}): only one can be the server\'s;'
                   ' name it with --key')
    for name in sorted(stories):
        report.bad(f"the server signed two stories of {name}'s demo (which file it was, or when it was told of it): its host, or whoever has its key,"
                   ' is not to be trusted')
    report.keys = sorted(keys)
    return said, told


def check_times(demo, told, sure, report):
    """Was each part of a demo told of while the battle went on? What was told of late vouches for less."""
    marks = sorted(mark for (n, seal), marks in told.get(demo.id, {}).items() if n <= sure and demo.marks.get(n, ('',))[0] == seal for mark in marks)
    if not marks or not demo.times:
        return
    sure = min(sure, marks[-1][0])
    # A block without the ships' places in it (loading, the end): by the file's own clock, from the nearest that has them.
    known = sorted(demo.times)
    late, i = [], 0
    for n in range(1, sure + 1):
        while marks[i][0] < n:
            i += 1
        near = min(known, key=lambda k: abs(k - n))
        time = demo.times[near] + demo.marks[n][1] - demo.marks[near][1]
        if marks[i][1] - time > LATE_MS:
            late.append((n, marks[i][1] - time))
    if late:
        since = demo.marks[late[0][0] - 1][1] if late[0][0] > 1 else 0
        report.unproven(demo, f'{demo.name}: parts of it between {clock(since)} and {clock(demo.marks[late[-1][0]][1])} were told of up to'
                              f' {clock(max(lag for _, lag in late))} after they happened: a changed game had that long to change them')


def check_seals(demos, report, trusted=()):
    """Holds every demo against the seals of it the server signed, and against those in the others.
    An unsigned one is only the word of the player whose demo holds it, unless a third demo vouches
    for the part it stands in."""
    print('Seals (was a demo changed after the battle?)')
    said, times = check_answers(demos, report, trusted)
    for (server, name), files in said.items():
        for marks in files.values():
            for n, seals in marks.items():
                if len(seals) > 1:
                    who = 'the server itself' if server else plain(name)
                    signed = [holder for held in seals.values() for holder in held if isinstance(holder, Signature)]
                    if len(signed) > len(set(signed)):
                        report.bad(f'the server signed different seals for {who} (block {n}): its host, or whoever has its key, is not to be trusted')
                        continue
                    holders = {holder for held in seals.values() for holder in held}
                    report.bad(f'{owners(holders)} hold{"s" if len(holders) == 1 else ""} different seals for {who} (block {n}):'
                               ' one was changed, or the server told the players different ones')

    def told(demo):
        """(n, seal, holder, block) of this file, by the server's signature and by demos that are not its owner's."""
        return [(n, seal, holder, block) for n, seals in said.get(demo.key(), {}).get(demo.id, {}).items()
                for seal, held in seals.items() for holder, block in held.items() if holder.key() != demo.key()]

    # How many blocks of each demo somebody else's vouches for.
    vouched = {demo: max((n for n, seal, _, _ in told(demo) if n in demo.marks and demo.marks[n][0] == seal), default=0) for demo in demos}
    signed = {demo: max((n for n, seal, holder, _ in told(demo) if isinstance(holder, Signature) and n in demo.marks and demo.marks[n][0] == seal), default=0)
              for demo in demos}
    vouched.update((holder, 1 << 60) for files in said.values() for marks in files.values() for seals in marks.values()
                   for held in seals.values() for holder in held if isinstance(holder, Signature))
    for demo in demos:
        if demo.taken:
            report.unproven(demo, f"{demo.name} says it was taken out of a server's demo: it has no seals of its own")
            continue
        here = told(demo)
        files = said.get(demo.key(), {})
        elsewhere = [holder for id_, marks in files.items() if id_ != demo.id
                     for seals in marks.values() for held in seals.values() for holder in held if holder is not demo]
        # A seal covers all before it, so one signature that fits shows an earlier one that doesn't to be a lie.
        # So does one that was signed as whole, and then as longer.
        ended = bool(signed[demo]) and (demo.id, signed[demo], demo.marks[signed[demo]][0]) in report.whole
        lies = sorted({n for n, seal, holder, _ in here if isinstance(holder, Signature)
                       and (n <= signed[demo] and demo.marks[n][0] != seal or ended and n > signed[demo])})
        if lies:
            report.bad(f'the server signed a false seal of {demo.name} (block {lies[0]}), and a true one of all of it up to'
                       f' {clock(demo.marks[signed[demo]][1])}: its host, or whoever has its key, is not to be trusted')
            here = [each for each in here if not (isinstance(each[2], Signature) and each[0] in lies)]
        # The lobby's answer has a player's own seal in it too: a demo that does not fit those needs no witness.
        own = sorted(n for n, seals in files.get(demo.id, {}).items() if n in demo.marks
                     and any(seal != demo.marks[n][0] and demo in held for seal, held in seals.items()))
        if own and own[0] <= vouched[demo]:
            report.bad(f'the server told {plain(demo.player) or "itself"} a false seal of their own demo: others vouch for it up to {clock(demo.marks[vouched[demo]][1])}')
            own = []
        elif own:
            report.bad(f'{demo.name} was changed after the battle, before {clock(demo.marks[own[0]][1])}: it does not fit the seals of itself it holds')
        if not here:
            known = sorted({'the server' if server else plain(name) for (server, name), others in said.items() for seals in others.get(demo.id, {}).values()
                            for held in seals.values() for holder in held if isinstance(holder, Signature)})
            if own:
                pass
            elif known:
                report.bad(f"{demo.name} was recorded by {' or '.join(known)}, by the server's signature")
            elif elsewhere:
                report.bad(f'{demo.name} is not the one it had during the battle: the other demos hold seals of another file')
            elif demo.server and sum(len(other.kept) for other in demos if not other.server) > 1:
                report.bad(f"{demo.name} was not made during the battle: the players' demos hold the battle's seals and none of a server's")
            else:
                report.unproven(demo, f'{demo.name}: no other demo here holds a seal of it, so nothing vouches for it')
            continue
        file, who = report.files.get(demo.id, (1, None))
        if elsewhere and who is not None and all(report.files.get(id_, (1, who))[1] != who for id_ in files if id_ != demo.id):
            report.note(f'somebody else in this battle was called {plain(demo.player)} too: this is player {who} of those who told of a demo')
        elif demo.times and min(demo.times.values()) < report.since.get(demo.id, 0) - EDGE_MS:
            report.bad(f"{demo.name} begins at {clock(min(demo.times.values()))} of the battle, and until {clock(report.since[demo.id])} another file was"
                       f" told of as {demo.player}'s: their game recorded the same minutes twice, and one of the two is made up")
        elif file > 1 and not demo.server:
            report.note(f"{demo.name} is the {file}. file {demo.player} recorded in this battle; ask for the {'one' if file == 2 else 'others'} before it")
        elif elsewhere:
            report.note(f'{demo.name} is one of two or more files recorded as {demo.player or "the server"} in this battle; ask for the others too')
        wrong = sorted({n for n, seal, _, _ in here if n in demo.marks and demo.marks[n][0] != seal})
        gone = sorted({n for n, _, _, _ in here if n not in demo.marks})
        against = [(holder, block, n) for n, seal, holder, block in here if n not in demo.marks or demo.marks[n][0] != seal]
        doubted = {holder for holder, _, _ in against}
        # A seal covers all before it: one that fits, from somebody else, shows an earlier one that doesn't to be false.
        sure = max((n for n, seal, holder, _ in here if holder not in doubted and n in demo.marks and demo.marks[n][0] == seal), default=0)
        weak = not any(block <= vouched[holder] for holder, block, _ in against)
        if own:
            pass
        elif against and weak and all(n <= sure for _, _, n in against):
            report.bad(f'{owners(doubted)} was changed: it holds a false seal of {demo.name}, which others vouch for up to {clock(demo.marks[sure][1])}')
        elif against and weak:
            # Only in parts of the others' demos that nothing vouches for: it may be those that were changed.
            report.bad(f"{demo.name} does not fit a seal in {owners(doubted)}, in a part nothing vouches for: one of them was changed."
                       ' A demo of another player, or the server\'s, can tell which')
        elif wrong:
            first = wrong[0]
            before = max((n for n, seal, _, _ in here if n < first and n in demo.marks), default=None)
            since = clock(demo.marks[before][1]) if before else '0:00'
            report.bad(f'{demo.name} was changed after the battle, somewhere between {since} and {clock(demo.marks[first][1])}')
        elif gone:
            report.bad(f'{demo.name} was cut short after the battle: it ends at {clock(demo.length)} but had {gone[-1]} blocks, not {len(demo.marks)}')
        if not against and not own:
            others = {holder for _, _, holder, _ in here if not isinstance(holder, Signature)}
            by = ['signed by the server'] if signed[demo] else []
            by += [f'seals kept in {len(others)} other demo{"s" if len(others) != 1 else ""}'] if others else []
            report.good(f'{demo.name} is as it was recorded, up to {clock(demo.marks[vouched[demo]][1])} of {clock(demo.length)} ({", ".join(by)})')
            if signed[demo] and signed[demo] < len(demo.marks):
                report.note(f'{demo.name}: its last {max(1, round((demo.length - demo.marks[signed[demo]][1]) / 1000))} s are not signed: they may have been changed')
            elif signed[demo] and not demo.server and not ended:
                report.unproven(demo, f'{demo.name}: the server signed it up to its end, but not as its end: it was cut short, or the game closed there')
            check_times(demo, times, signed[demo], report)
        about = next((answer.about for answer in reversed(demo.kept) if answer.key and answer.battle == demo.header.get('battle')
                      and (not trusted or answer.key in trusted)), None) if signed[demo] else None
        if about:
            for field, what in (('mapId', 'map'), ('server', 'server')):
                mine, theirs = demo.header.get(field), about.get(what)
                if isinstance(mine, str) and mine and isinstance(theirs, str) and theirs and mine != theirs:
                    report.note(f'{demo.name} names the {what} "{plain(mine)}"; what the server signed says "{plain(theirs)}"')


def kind_of(message):
    return f'{message[0]}/{message[1]}' if len(message) > 1 else '?'


def check_against_server(server, demo, report):
    mine = [(ms, data) for kind, ms, data in demo.records if kind == RECEIVED]
    orders = [(ms, data) for kind, ms, data in demo.records if kind == SENT]
    got = collections.Counter(data for _, data in mine)
    parts = [part for part in server.connections().values() if part['name'] == demo.header.get('player')]
    if not parts:
        report.bad(f"{server.name} has nobody called {demo.player}")
        return
    # A captain who came back has a connection and a demo for each time.
    part = max(parts, key=lambda p: sum((collections.Counter(data for _, _, data in p['sent']) & got).values()))
    sent = collections.Counter(data for _, _, data in part['sent'])
    first = {}
    for ms, data in mine:
        first.setdefault(data, ms)
    gaps = sorted(ms - first[data] for ms, _, data in part['sent'] if sent[data] == 1 and data in first)
    if not gaps:
        report.bad(f'nothing {demo.name} received is in {server.name}')
        return
    gap = gaps[len(gaps) // 2]
    extra = got - sent
    if extra:
        at = next(ms for ms, data in mine if data in extra)
        kinds = collections.Counter()
        for data, count in extra.items():
            kinds[kind_of(data)] += count
        report.bad(f"{sum(extra.values())} of the {len(mine)} messages in {demo.name} are not what the server's demo says it sent,"
                   f' the first at {clock(at)} (kinds {", ".join(f"{k} x{n}" for k, n in kinds.most_common(5))})')
    else:
        report.good(f"all {len(mine)} messages in {demo.name} are in the server's, byte for byte")
    due = collections.Counter(data for ms, reliable, data in part['sent'] if reliable and ms - gap < demo.length - EDGE_MS)
    lacking = due - got
    if lacking:
        at = next(ms for ms, reliable, data in part['sent'] if reliable and data in lacking)
        report.bad(f"{sum(lacking.values())} of the messages the server says it sent {demo.player}: missing from their demo,"
                   f' the first at {clock(max(0, at - gap))}')
    else:
        report.good(f'{demo.name} lacks none of the {sum(due.values())} messages that had to arrive')
    asked = collections.Counter(data for _, data in orders)
    heard = collections.Counter(data for _, data in part['received'])
    odd = heard - asked
    # The game's goodbye goes out as the recording closes. Only an order of the last second
    # that is nowhere else in the demo: a repeated one could stand in for one taken out earlier.
    before = {data for ms, data in part['received'] if ms - gap < demo.length - LEAVING_MS}
    goodbyes = [data for data in odd if data not in before and data not in asked]
    for data in goodbyes:
        del odd[data]
    if odd:
        at = next(ms for ms, data in part['received'] if data in odd)
        report.bad(f"{sum(odd.values())} of the {len(part['received'])} orders the server says {demo.player} sent are not in their demo,"
                   f' the first at {clock(max(0, at - gap))}')
    else:
        report.good(f"all {len(part['received'])} orders the server got from {demo.player} are in their demo" + (f', but for {len(goodbyes)} sent as they left' if goodbyes else ''))
    lost = sum((asked - heard).values())
    if lost:
        report.note(f'{lost} of {len(orders)} orders in {demo.name} never reached the server (lost on the way, or sent as the battle was left)')


AIMING = {4: None, 5: None, 3: 0.0, 8: 0.0}  # cameras the guns follow; the last two point them straight out
SIDE_YAW = (0.0, 90.0, -90.0, 180.0, 90.0)
OFF_DEGREES = 0.5


def wrapped(degrees):
    return (degrees + 180.0) % 360.0 - 180.0


def aim_report(message):
    """(the player's seconds, side, guns across, where the look puts them or None, keys, shot), or None."""
    if len(message) != 39 or message[:2] != bytes((SHIPS_MANAGER, SHIP_INPUT)) or not message[16] & 0x80:
        return None
    side, camera = message[16] >> 4 & 7, message[27] & 0x0f
    if side >= len(SIDE_YAW):
        return None
    sent, across = struct.unpack_from('<fh', message, 21)
    look = None
    if camera in AIMING and message[27] & 0x10 and not message[27] & 0x80:  # 0x80: the screen showed something else
        look = AIMING[camera]
        if look is None:
            look = -wrapped(struct.unpack_from('<h', message, 32)[0] / 180.0 - SIDE_YAW[side])
    return sent, side, across / 16000.0 * 90.0, look, bool(message[27] & 0x40), bool(message[27] & 0x20)


def check_guns(name, orders, report):
    """Did this player's guns ever turn to something they were not looking at?"""
    reports = []
    for ms, data in orders:
        said = aim_report(data)
        if said and said[0] == said[0] and abs(said[0]) < 1e9:
            reports.append((said, ms))
    if not reports:
        return
    reports.sort(key=lambda r: r[0][0])  # helm messages may overtake each other
    guns, turned, shots, silent = {}, [], 0, []
    for (sent, side, across, look, keys, shot), ms in reports:
        held, before, odd = guns.get(side, (0.0, None, False))
        shots += shot
        if keys:
            held, before, odd = 0.0, None, False
        else:
            def way(to):
                return wrapped(to - held) if side == 4 else to - held
            ways = [0.0] + [way(to) for to in (look, before) if to is not None]
            went = way(across)
            could = min(max(went, min(ways)), max(ways))
            if abs(went - could) > OFF_DEGREES:
                odd or turned.append(ms)
                held, odd = across, True
            else:
                # Small steps to somewhere else add up: from where they could be, not from where they say they are.
                held += could
                odd = odd and abs(could) < 0.01
        guns[side] = (held, look, odd)
        if shot and odd:
            silent.append(ms)
    if turned:
        report.bad(f"{name}'s guns turned {len(turned)} times to where they were not looking, the first at {clock(turned[0])};"
                   f' {len(silent)} of their {shots} shots were aimed like that')
    else:
        report.good(f"{name}'s guns only ever turned to where they looked ({shots} shots)")


VIEW_SIZE = 25 + 17 * 4  # DemoLook.cs
OFF_SCREEN = 0.5         # degrees
CHANGING_MS, NEAR_MS = 4000, 300


def check_screen(name, records, report):
    """Does what this player's game told the server of their look fit the pictures it recorded?"""
    views, bow, told = [], [], []
    last, since = None, 0
    for kind, ms, data in records:
        if kind == VIEW and len(data) == VIEW_SIZE:
            x, y, z, w = struct.unpack_from('<4f', data, 25 + 12)
            up = 2 * (y * z - w * x)
            if not all(map(math.isfinite, (x, y, z, w))) or abs(up) > 1.1:
                continue
            if data[0] != last:
                last, since = data[0], ms  # the picture is on its way from one view to the next for a while
            across = math.degrees(math.atan2(2 * (x * z + w * y), 1 - 2 * (x * x + y * y)))
            views.append((ms, data[0], since, across, math.degrees(math.asin(max(-1.0, min(1.0, up))))))
        elif kind == RECEIVED and len(data) >= 31 and data[:2] == bytes((SHIPS_MANAGER, SHIP_OWN_UPDATE)):
            heading = struct.unpack_from('<f', data, len(data) - 8)[0]
            if math.isfinite(heading):
                bow.append((ms, heading))
        elif kind == SENT and aim_report(data):
            told.append((ms, data))
    if not told:
        return
    if not views or not bow:
        report.note(f"{name}'s demo has no pictures: whether they looked where they said can't be told from it")
        return
    view_times, bow_times = [v[0] for v in views], [b[0] for b in bow]
    odd, checked, silent, shots, unchecked = [], 0, 0, 0, 0
    for ms, data in told:
        camera, shot = data[27] & 0x0f, bool(data[27] & 0x20) and not data[27] & 0x40
        shots += shot
        if camera not in (4, 5) or not data[27] & 0x10 or data[27] & 0x80:  # follows no look, or says itself that it was not shown
            continue
        at = bisect.bisect_right(view_times, ms)
        near = [v for v in views[max(0, at - 2):at + 2] if abs(v[0] - ms) < NEAR_MS]
        if not near or any(ms - v[2] < CHANGING_MS for v in near):
            unchecked += shot
            continue
        across, up = (value / scale for value, scale in zip(struct.unpack_from('<2h', data, 32), (180.0, 360.0)))
        at = bisect.bisect_right(bow_times, ms)
        # The ship is drawn a little behind what was received: anywhere between the last few headings.
        headings = [heading for _, heading in bow[max(0, at - 6):at + 1]]
        def off(view):
            ways = [wrapped(view[3] - across - heading) for heading in headings]
            side = 0.0 if min(ways) <= 0.0 <= max(ways) else min(map(abs, ways))
            return max(side, abs(view[4] - up))
        checked += 1
        if min((off(v) for v in near if v[1] == camera), default=180.0) > OFF_SCREEN:
            odd.append(ms)
            silent += shot
    if len(odd) >= 5 or silent:
        report.bad(f"{name}'s game told the server of another look than the one it recorded, {len(odd)} of {checked} times, the first at"
                   f' {clock(odd[0])}; {silent} of their {shots} shots were aimed like that')
    elif checked:
        report.good(f"what {name}'s game told of their look is what it recorded, all {checked} times")
    if unchecked:
        report.note(f'{unchecked} of their {shots} shots came too soon after a change of view to tell')


def check_players(a, b, report):
    def places(demo):
        return {data[:6]: (ms, data) for kind, ms, data in demo.records
                if kind == RECEIVED and data[:2] == bytes((SHIPS_MANAGER, SHIP_UPDATE))}
    mine, theirs = places(a), places(b)
    both = sorted((key for key in mine if key in theirs), key=lambda key: mine[key][0])
    span = min(max(demo.times.values(), default=0) for demo in (a, b)) - max(min(demo.times.values(), default=0) for demo in (a, b))
    if not both and span > 2 * EDGE_MS:
        report.bad(f'{a.name} and {b.name} both cover {clock(span)} of the battle and share not one moment of it: one was changed')
        return
    if not both:
        report.note(f'{a.name} and {b.name} share no moment to compare')
        return
    differ = [key for key in both if mine[key][1] != theirs[key][1]]
    if differ:
        report.bad(f'{a.name} and {b.name} show ships in different places at {len(differ)} of {len(both)} moments, the first at {clock(mine[differ[0]][0])}')
    else:
        report.good(f"{a.name} and {b.name} show every ship at the same place, at all {len(both)} moments both have")


def check(paths, trusted=()):
    demos = []
    for path in paths:
        try:
            demo = Demo(path)
        except (OSError, Damaged) as error:
            print(f'{path}: {error}', file=sys.stderr)
            return 2
        demos.append(demo)
        print(f'{path}: {demo.name}, {plain(demo.header.get("map"))}, {plain(demo.header.get("date"))}, {clock(demo.length)}'
              + (', cut short' if demo.cut else ''))
    if len({demo.battle for demo in demos}) != 1 or not demos[0].battle:
        print('these are not demos of the same battle', file=sys.stderr)
        return 2
    report = Report()
    for demo in demos:
        if demo.trailing or demo.after:
            report.bad(f'{demo.name} is damaged after {clock(demo.length)}')
    check_seals(demos, report, trusted)
    players = [demo for demo in demos if not demo.server]
    for server in (demo for demo in demos if demo.server):
        for demo in players:
            print(f'The server against {demo.player}')
            check_against_server(server, demo, report)
    print('Guns (were they turned to where the player looked?)')
    seen = set()
    for demo in players:
        seen.add(demo.header.get('player'))
        check_guns(demo.player, [(ms, data) for kind, ms, data in demo.records if kind == SENT], report)
        check_screen(demo.player, demo.records, report)
    for server in (demo for demo in demos if demo.server):
        for part in server.connections().values():
            if part['name'] not in seen:
                check_guns(plain(part['name']), [(ms - part['at'], data) for ms, data in part['received']], report)
    if len(players) > 1:
        print('The players against each other')
        for i, a in enumerate(players):
            for b in players[i + 1:]:
                check_players(a, b, report)
    print(('nothing contradicts' if not report.wrong else f'{report.wrong} contradiction{"s" if report.wrong != 1 else ""}')
          + (f', but nothing vouches for {owners(report.alone)}: it may have been changed' if report.alone else '')
          + (f", if {' and '.join(report.keys)} is the server's key: ask its host, or see demoKey in its /promod/info, and name it with --key"
             if report.keys and not trusted and not report.wrong else ''))
    return 1 if report.wrong else 0


def take(name, source, target):
    try:
        demo = Demo(source)
    except (OSError, Damaged) as error:
        print(f'{source}: {error}', file=sys.stderr)
        return 2
    parts = demo.connections()
    if not demo.server or name not in {part['name'] for part in parts.values()}:
        names = sorted({plain(part['name']) for part in parts.values()})
        print(f'{source} has nobody called {plain(name)}' + (f'; it has {", ".join(names)}' if names else ''), file=sys.stderr)
        return 2
    part = max((part for part in parts.values() if part['name'] == name), key=lambda p: len(p['sent']))
    start = part['at']
    # In the order the file has them: what makes the game ready comes first.
    records = []
    ready = False
    merged = sorted([(ms, 0, i, RECEIVED, data) for i, (ms, _, data) in enumerate(part['sent'])]
                    + [(ms, 1, i, SENT, data) for i, (ms, data) in enumerate(part['received'])], key=lambda r: r[:3])
    # Within one millisecond what the player asked for comes before the answer.
    asked = next((r[0] for r in merged if r[3] == SENT and r[4][:1] == bytes((REQUEST_MANAGER,))), None)
    for ms, _, _, kind, data in merged:
        if not ready and asked is not None and ms >= asked:
            records.append((READY, asked - start, b''))
            ready = True
        records.append((kind, ms - start, data))
    if not ready:
        print(f'{plain(name)} never got as far as the battle', file=sys.stderr)
        return 2
    records.append((END, records[-1][1], b'{}'))
    writer = Writer(target, dict(demo.header, kind='part', player=name), demo.arena)
    for record in records:
        writer.add(*record)
    writer.close()
    print(f'{target}: {plain(name)}, {clock(records[-1][1])}')
    return 0


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--take', metavar='PLAYER', help="take this player's side out of a server's demo")
    parser.add_argument('--key', action='append', default=[], metavar='KEY', help="the server's key, as its log and /promod/info give it (again for another)")
    parser.add_argument('files', nargs='+')
    options = parser.parse_args(arguments)
    if options.take is not None:
        if len(options.files) != 2:
            parser.error("--take wants the server's demo and the file to write")
        return take(options.take, *options.files)
    if any(not re.fullmatch('[0-9a-f]{4}(-[0-9a-f]{4}){3}', key) for key in options.key):
        parser.error('a key looks like 1a2b-3c4d-5e6f-7a8b')
    return check(options.files, options.key)


if __name__ == '__main__':
    sys.exit(main())
