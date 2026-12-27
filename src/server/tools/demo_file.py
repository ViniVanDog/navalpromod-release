"""A demo's file, read and written: its records, the running seal over its blocks, and the server's signed answers
in it. Written by the game (client/loader/DemoFile.cs) and by the battle server (native/battle_demo.h); read here
for demo_check.py and fair_play.py. Files may come from anyone: every length is checked and nothing in them is run.
Python's standard library only.
"""
import base64
import hashlib
import json
import struct
import zlib

MAGIC = b'NAPDEMO1'
RECEIVED, SENT, READY, VIEW, END, SEALS = 1, 2, 3, 4, 5, 6
S_SENT, S_RECEIVED, S_JOINED, S_LEFT = 16, 17, 18, 19
MOST_HEADER, MOST_ARENA, MOST_BLOCK = 1 << 20, 64 << 20, 1 << 20  # as the game's own reader
MOST_UNPACKED, RECORD_COSTS = 1 << 30, 100  # a small file can hold a thousand times its size
END_MAGIC, MOST_END = b'NAPSEAL1', 256 * 1024  # as the game's own (DemoProof.cs)
SIGNED = 'NAPromod demo seals 1\n'  # as the lobby's (lobby/demos.h)
SHIPS_MANAGER, SHIP_UPDATE, SHIP_OWN_UPDATE, SHIP_INPUT = 1, 6, 7, 10


class Damaged(Exception):
    pass


def plain(value, most=60):
    """A name out of a file, fit for a terminal."""
    text = value if isinstance(value, str) else ''
    return ''.join(c if c.isprintable() else '?' for c in text)[:most]


def clock(ms):
    return f'{ms // 60000}:{ms // 1000 % 60:02d}'


def signed_by(modulus, signature, text):
    """RSA, PKCS#1 v1.5, SHA-256, the exponent 65537: is this that key's signature of that text?"""
    size, n, s = len(modulus), int.from_bytes(modulus, 'big'), int.from_bytes(signature, 'big')
    if size < 256 or size > 1024 or not modulus[0] or n % 2 == 0 or len(signature) != size or s >= n:
        return False
    info = bytes.fromhex('3031300d060960864801650304020105000420') + hashlib.sha256(text).digest()
    return pow(s, 65537, n).to_bytes(size, 'big') == b'\0\1' + b'\xff' * (size - len(info) - 3) + b'\0' + info


def fingerprint(modulus):
    text = hashlib.sha256(modulus).hexdigest()[:16]
    return '-'.join(text[i:i + 4] for i in range(0, 16, 4))


def listed(value):
    return value if isinstance(value, list) else []


def whole(value):
    return isinstance(value, int) and not isinstance(value, bool)


class Answer:
    """The server's answer to a seal, as a demo keeps it: a list of seals, signed ("text", "signature",
    "key") or not (servers that can't sign, and the versions before)."""

    def __init__(self, data, block):
        self.block, self.key, self.false, self.battle, self.about = block, None, False, None, {}
        said = json.loads(data.decode('utf-8'))
        if isinstance(said, dict):
            text, signature, key = (said.get(name) if isinstance(said.get(name), str) else '' for name in ('text', 'signature', 'key'))
            if signature:
                try:
                    modulus = base64.b64decode(key, validate=True)
                    right = signed_by(modulus, base64.b64decode(signature, validate=True), (SIGNED + text).encode('utf-8'))
                except ValueError:
                    right = False
                self.false = not right
                self.key = fingerprint(modulus) if right else None
            self.about = json.loads(text)
            if not isinstance(self.about, dict):
                raise ValueError
            self.battle = self.about.get('battle')
            said = self.about.get('seals')
        self.seals = []
        for entry in said if isinstance(said, list) else []:
            if isinstance(entry, dict) and whole(entry.get('n')) and isinstance(entry.get('id'), str) \
                    and isinstance(entry.get('seal'), str) and (entry.get('server') is True or isinstance(entry.get('name'), str)):
                self.seals.append((entry.get('server') is True, entry.get('name'), entry['id'], entry['n'], entry['seal'],
                                   entry.get('at') if whole(entry.get('at')) else None, entry.get('file') if whole(entry.get('file')) else 1,
                                   entry.get('who') if whole(entry.get('who')) else None,
                                   [(mark[0], mark[1]) for mark in listed(entry.get('marks')) if len(listed(mark)) == 2 and whole(mark[0]) and whole(mark[1])],
                                   entry.get('last') is True, entry.get('since') if whole(entry.get('since')) else None))


def next_seal(seal, block):
    """A block's seal, from the last one and the block as written (client/loader/DemoFile.cs)."""
    return hashlib.sha256((seal + hashlib.sha256(block).hexdigest()).encode()).hexdigest()


class Demo:
    def __init__(self, path):
        self.path = path
        with open(path, 'rb') as file:
            raw = file.read()
        if raw[:8] != MAGIC:
            raise Damaged('not a demo')
        at = 8
        parts = []
        for name, most in (('header', MOST_HEADER), ('arena', MOST_ARENA)):
            if at + 8 > len(raw):
                raise Damaged(f'its {name} is damaged')
            size, crc = struct.unpack_from('<II', raw, at)
            data = raw[at + 8:at + 8 + size]
            if size > most or len(data) != size or zlib.crc32(data) != crc:
                raise Damaged(f'its {name} is damaged')
            parts.append(data)
            at += 8 + size
        try:
            self.header = json.loads(parts[0].decode('utf-8'))
        except ValueError:
            self.header = None
        if not isinstance(self.header, dict):
            raise Damaged('its header is damaged')
        self.arena = parts[1]
        seal = hashlib.sha256(raw[:at]).hexdigest()
        self.id = seal[:16]
        self.marks = {}  # block number -> (seal, the block's last ms)
        self.records = []
        self.kept = []  # the server's answers in it, each with the block it stands in
        self.end = None  # its answer to the last seal, at the end of the file
        self.times = {}  # block number -> the battle's own time of its last message of the ships' places, ms
        self.cut = True
        self.after = False  # something stands after the demo's own end
        cost = 0
        while at + 16 <= len(raw):
            if raw[at:at + 8] == END_MAGIC:
                size, crc = struct.unpack_from('<II', raw, at + 8)
                data = raw[at + 16:at + 16 + size]
                if size <= MOST_END and len(data) == size and zlib.crc32(data) == crc:
                    at += 16 + size
                    self.end = self._answer(data, len(self.marks) + 1)
                    self.after = self.end is None  # no answer of a server's
                break
            packed, size, crc, last = struct.unpack_from('<IIII', raw, at)
            data = raw[at + 16:at + 16 + packed]
            if size > MOST_BLOCK or len(data) != packed or zlib.crc32(data) != crc:
                break
            try:
                unpack = zlib.decompressobj(-15)
                block = unpack.decompress(data, size + 1)
            except zlib.error:
                break
            if len(block) != size:
                break
            seal = next_seal(seal, raw[at:at + 16 + packed])
            at += 16 + packed
            self.marks[len(self.marks) + 1] = (seal, last)
            before = len(self.records)
            self._read(block)
            cost += size + RECORD_COSTS * (len(self.records) - before)
            if cost > MOST_UNPACKED:
                raise Damaged('it unpacks to more than any battle holds')
        self.trailing = len(raw) - at
        self.battle = plain(self.header.get('battle'))
        self.server = self.header.get('kind') == 'server'
        self.taken = self.header.get('kind') == 'part'
        if not isinstance(self.header.get('player'), str):
            self.header['player'] = ''
        self.player = plain(self.header['player'])
        self.name = "the server's demo" if self.server else f"{self.player}'s demo"
        self.length = self.records[-1][1] if self.records else 0

    def _read(self, block):
        at = 0
        while at + 7 <= len(block):
            kind, ms, size = struct.unpack_from('<BIH', block, at)
            data = block[at + 7:at + 7 + size]
            if len(data) != size:
                return
            at += 7 + size
            if kind == END:
                self.cut = False
            elif not self.cut:
                self.after = True
            if kind == SEALS:
                self._answer(data, len(self.marks))
            if kind == RECEIVED and len(data) >= 6 and data[0] == SHIPS_MANAGER and data[1] == SHIP_UPDATE:
                time = struct.unpack_from('<f', data, 2)[0]
                if 0 <= time < 1e6:
                    self.times[len(self.marks)] = int(time * 1000)
            self.records.append((kind, ms, data))

    def _answer(self, data, block):
        try:
            self.kept.append(Answer(data, block))
        except (ValueError, RecursionError):
            return None
        return self.kept[-1]

    def key(self):
        """Whose demo it says it is, as the seals name it: (the server's?, player)."""
        return self.server, None if self.server else self.header['player']

    def connections(self):
        """A server's demo: connection -> {name, sent: [(ms, reliable, bytes)], received: [(ms, bytes)]}."""
        out = {}
        for kind, ms, data in self.records:
            if kind == S_JOINED and len(data) > 2:
                try:
                    who = json.loads(data[2:].decode('utf-8'))
                except ValueError:
                    who = None
                if not isinstance(who, dict) or not isinstance(who.get('name'), str):
                    continue
                out[struct.unpack_from('<H', data)[0]] = dict(name=who.get('name'), watcher=who.get('watcher'), sent=[], received=[], at=ms)
            elif kind == S_SENT and len(data) >= 2 and len(data) >= 2 + 2 * data[1]:
                message = data[2 + 2 * data[1]:]
                for id_ in struct.unpack_from(f'<{data[1]}H', data, 2):
                    if id_ in out:
                        out[id_]['sent'].append((ms, data[0] == 1, message))
            elif kind == S_RECEIVED and len(data) >= 2:
                id_ = struct.unpack_from('<H', data)[0]
                if id_ in out:
                    out[id_]['received'].append((ms, data[2:]))
        return out


class Writer:
    """A demo written block by block, as the game and the battle server do."""

    def __init__(self, path, header, arena=b''):
        self.file = open(path, 'wb')
        start = MAGIC
        for data in (json.dumps(header, ensure_ascii=False, separators=(',', ':')).encode('utf-8'), arena):
            start += struct.pack('<II', len(data), zlib.crc32(data)) + data
        self.file.write(start)
        self.seal = self.start = hashlib.sha256(start).hexdigest()
        self.hashes = []
        self.id, self.blocks, self.block, self.last = self.seal[:16], 0, b'', 0

    def add(self, kind, ms, data):
        self.block += struct.pack('<BIH', kind, ms, len(data)) + data
        self.last = ms
        if len(self.block) >= 64 * 1024:
            self.flush()

    def flush(self):
        if not self.block:
            return
        pack = zlib.compressobj(6, zlib.DEFLATED, -15)
        packed = pack.compress(self.block) + pack.flush()
        whole = struct.pack('<IIII', len(packed), len(self.block), zlib.crc32(packed), self.last) + packed
        self.file.write(whole)
        self.file.flush()
        self.hashes.append(hashlib.sha256(whole).hexdigest())
        self.seal = next_seal(self.seal, whole)
        self.blocks += 1
        self.block = b''

    def told(self, since=0, last=False):
        """What the game tells the lobby of it: the seal, and each block's hash after those it told before."""
        out = {'id': self.id, 'from': since, 'n': self.blocks, 'seal': self.seal, 'blocks': self.hashes[since:]}
        return dict(out, **({'start': self.start} if not since else {}), **({'last': True} if last else {}))

    def sign(self, answer):
        """The server's answer to the last seal, at the end of the file."""
        self.flush()
        text = json.dumps(answer).encode('utf-8')
        self.file.write(END_MAGIC + struct.pack('<II', len(text), zlib.crc32(text)) + text)

    def close(self):
        self.flush()
        self.file.close()
