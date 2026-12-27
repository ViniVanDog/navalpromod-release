"""What a player's demo holds of the battle: the ships, the shots, the hits, and what the server signed of the rules
and of the round's shot luck. Read for fair_play.py; nothing is judged here. Python's standard library only.
"""
import collections
import contextlib
import hashlib
import hmac
import math
import struct

from demo_file import RECEIVED, SENT, SHIP_OWN_UPDATE, SHIP_UPDATE, SHIPS_MANAGER, Damaged

SHIP_INIT, SHIP_EVENT, SHIP_SAILS, ENVIRONMENT = 1, 5, 8, 4
FIRE, SHIP_DOWN, FIRE_BULLET, FIRE_STARTED, EXPLOSION, BULLETS_HIT, SHIP_SYNC = 0, 1, 4, 38, 39, 48, 19
FIRST_SCENE = 100
SAIL, MAST, CREW, STRUCTURE = 3, 4, 52, 65


def commitment(battle, secret):
    """What a server signs of a round's secret before anybody fires (native/common/shot_luck.h)."""
    return hashlib.sha256(f'NAPromod luck 1\n{battle}\n{secret}'.encode()).hexdigest()


class Luck:
    """Where each ball of a round falls, drawn from its secret as the battle server does."""

    def __init__(self, battle, secret):
        self.key = hmac.new(secret.encode(), f'NAPromod luck 1\n{battle}\n'.encode(), hashlib.sha256).hexdigest().encode()

    def ball(self, ship, shot, deck, gun, pellet):
        """Its place in the spread, across and along, each -0.5 to 0.5."""
        drawn = hmac.new(self.key, b'ball %d %d %d %d %d' % (ship, shot, deck, gun, pellet), hashlib.sha256).digest()
        return tuple((struct.unpack_from('>I', drawn, at)[0] >> 8) / (1 << 24) - 0.5 for at in (0, 4))


class Reader:
    def __init__(self, data, at=0):
        self.data, self.at = data, at

    def take(self, form):
        value = struct.unpack_from('<' + form, self.data, self.at)
        self.at += struct.calcsize('<' + form)
        return value[0] if len(value) == 1 else value

    def text(self):
        size = shift = 0
        while True:
            byte = self.take('B')
            size |= (byte & 127) << shift
            shift += 7
            if byte < 128:
                break
            if shift > 28:
                raise struct.error('text')
        if size > len(self.data) - self.at:
            raise struct.error('text')
        self.at += size
        return self.data[self.at - size:self.at].decode('utf-8', 'replace')


class Ship:
    """A ship as SHIP_INIT gives it."""

    def __init__(self, message):
        read = Reader(message, 2)
        read.text()
        self.own = read.take('B') == 1
        self.scene = read.take('i')
        read.take('B')
        read.take('7f')
        read.take('i')
        read.take('B')
        self.template = read.text()
        self.modules = []  # (slot, what is in it, its hit points when whole)
        self.left = []  # and those it has now
        for _ in range(min(max(read.take('i'), 0), 400)):
            read.take('q')
            slot = read.take('i')
            read.take('q')
            name = read.text()
            base, left, _, _ = read.take('fffi')
            if any(ord(c) < 32 or c in ',=' for c in name):
                raise Damaged('a ship in it has a part no ship has')  # it goes into the judge's roster
            self.modules.append((slot, name, base))
            self.left.append(left)


class Hit:
    def __init__(self, context):
        read = Reader(context)
        read.take('iBB')
        self.ball = read.take('i')
        self.zone = read.text()
        self.at = read.take('3f')
        self.scene = read.take('i')
        self.through = read.take('B') == 1
        read.take('f')
        read.text()
        read.take('iBfBBB')
        self.age, _, self.penetration, self.thickness, self.final, count = read.take('5fi')
        self.damage = [read.take('fB') for _ in range(min(max(count, 0), 64))]
        self.water = self.scene < 0
        self.slot = next((slot for _, slot in reversed(self.damage) if slot != CREW), None)  # what it struck last


class Battle:
    """What a player's demo holds of the battle, and of the ship they were given. Who has lost it watches a mate's or
    takes over a bot's, which the server gives them in the same way: `others`."""

    def __init__(self, demo):
        self.rules, self.lines = None, {}
        self.other_rules = False
        self.commits, self.named, self.unnamed = [], math.inf, False
        for answer in demo.kept:
            if answer.false or answer.battle != demo.header.get('battle'):
                continue
            rules, ship = answer.about.get('rules'), answer.about.get('ship')
            self.read_luck(answer, demo)
            if isinstance(rules, dict):
                self.other_rules |= self.rules is not None and rules != self.rules
                self.rules = rules
            if isinstance(ship, dict) and isinstance(ship.get('line'), str) and isinstance(ship.get('slot'), int):
                self.lines[FIRST_SCENE + ship['slot']] = ship['line']
        given = []
        for kind, _, data in demo.records:
            if kind == RECEIVED and data[:2] == bytes((SHIPS_MANAGER, SHIP_INIT)):
                with contextlib.suppress(struct.error, IndexError):
                    ship = Ship(data)
                    given += [ship.scene] if ship.own else []
        self.own = next((scene for scene in given if scene in self.lines), given[-1] if given else None)
        self.others = {scene for scene in given if scene != self.own}
        self.ships, self.orders, self.fires, self.balls, self.hits = {}, [], [], [], []
        self.poses, self.places, self.synced, self.alight = [], collections.defaultdict(list), [], math.inf
        self.since, self.until = None, math.inf  # ms: from when to when the ship was theirs
        self.length = demo.length
        self.blasts, self.down = [], math.inf  # when ships blew up, and when their own was lost
        self.winds, self.sails = [], collections.defaultdict(list)  # (ms, where it blows to), scene -> (ms, sail level)
        for kind, ms, data in demo.records:
            try:
                self.read(kind, ms, data)
            except (struct.error, IndexError):
                continue

    def read_luck(self, answer, demo):
        """The commitment to the round's shot luck, from when on it was there."""
        luck = answer.about.get('luck')
        if not isinstance(luck, dict) or not isinstance(luck.get('commit'), str):
            self.unnamed |= bool(self.commits)
            return
        if not self.commits:
            self.named = demo.marks[answer.block - 1][1] if answer.block - 1 in demo.marks else 0
        self.commits += [luck['commit']] if luck['commit'] not in self.commits else []

    def read(self, kind, ms, data):
        if kind == RECEIVED and data[:2] == bytes((ENVIRONMENT, 0)) and len(data) == 28:
            self.winds.append((ms, struct.unpack_from('<h', data, 22)[0]))
        if len(data) < 2 or data[0] != SHIPS_MANAGER:
            return
        if data[1] == SHIP_EVENT:
            event, scene = struct.unpack_from('<ii', data, 2)
            context = data[14:]
            if kind == SENT:
                if event == FIRE and len(context) >= 33:
                    self.orders.append((ms, scene, context))
            elif kind == RECEIVED and event == FIRE and len(context) >= 49:
                self.fires.append((ms, scene, context, len(self.poses) - 1))
            elif kind == RECEIVED and event == FIRE_BULLET and len(context) == 53:
                # The ship is where the last message of its place put it.
                self.balls.append((len(self.poses) - 1, scene, context))
            elif kind == RECEIVED and event == BULLETS_HIT:
                if scene == self.own:
                    self.hits.append((ms, Hit(context)))
            elif kind == RECEIVED and event == EXPLOSION:
                self.blasts.append(ms)
            elif kind == RECEIVED and event == SHIP_DOWN:
                self.down = min(self.down, ms) if scene == self.own else self.down
            elif kind == RECEIVED and event == FIRE_STARTED:
                self.alight = min(self.alight, ms) if scene == self.own else self.alight
            elif kind == RECEIVED and event == SHIP_SYNC and scene == self.own and context[:2] == b'\0\0' and ms < self.until:
                read = Reader(context, 2)  # make_ship_hp_delta: the parts that changed, then -1
                values = {}
                while len(context) - read.at >= 16:
                    index, _, current, _ = read.take('iffi')
                    values[index] = current
                self.synced.append((ms, values, False))
        elif kind != RECEIVED:
            return
        elif data[1] == SHIP_INIT:
            ship = Ship(data)
            if ship.scene != self.own or ship.own:  # once they watch another, their old one comes as others see it
                self.ships[ship.scene] = ship
            if ship.scene == self.own and ship.own:
                self.since = ms if self.since is None else self.since
                self.synced.append((ms, dict(enumerate(ship.left)), True))  # as it is: it may have been in the battle for long
            elif ship.own and self.since is not None:
                self.until = min(self.until, ms)
        elif data[1] == SHIP_OWN_UPDATE and len(data) == 31 and data[6] == self.own:
            pose = struct.unpack_from('<6f', data, 7)
            self.poses.append((struct.unpack_from('<f', data, 2)[0], pose))
            self.places[data[6]].append((ms, pose[0], pose[2], pose[4]))
        elif data[1] == SHIP_SAILS and len(data) == 7 + 13 * data[6]:
            for i in range(data[6]):
                self.sails[data[7 + 13 * i]].append((ms, data[7 + 13 * i + 12]))
        elif data[1] == SHIP_UPDATE and len(data) == 7 + 21 * data[6]:
            for i in range(data[6]):
                at = 7 + 21 * i
                x, z = struct.unpack_from('<2f', data, at + 1)
                heading = (data[at + 15] << 16 | data[at + 16] | data[at + 17] << 8) * 2.5e-05
                if data[at] != self.own:
                    self.places[data[at]].append((ms, x, z, heading))
