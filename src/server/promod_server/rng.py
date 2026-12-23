"""The draft's random numbers, defined exactly so the C++ lobby draws the same.

Python's ``random.Random`` (Mersenne Twister plus CPython's own ways of
seeding from a string, of drawing below n and of shuffling) cannot be
reproduced elsewhere without copying all of it. This generator is small and
fully specified:

- seed: FNV-1a 64 of the seed string's UTF-8 bytes;
- next: SplitMix64 (state += 0x9E3779B97F4A7C15, then the usual mix);
- below(n), 0 <= x < n: draws r until r < limit, limit = 2**64 - (2**64 % n),
  returns r % n (no bias);
- shuffle: Fisher-Yates from the end, i = n-1 .. 1, j = below(i + 1), swap;
- choice: items[below(len(items))].

tests/test_rng.py pins outputs; the C++ port checks the same vectors.
"""
from __future__ import annotations

MASK = (1 << 64) - 1
GOLDEN = 0x9E3779B97F4A7C15
FNV_OFFSET = 0xCBF29CE484222325
FNV_PRIME = 0x100000001B3


def fnv1a64(data: bytes) -> int:
    value = FNV_OFFSET
    for byte in data:
        value = ((value ^ byte) * FNV_PRIME) & MASK
    return value


class Rng:
    def __init__(self, seed: str | int):
        self.state = fnv1a64(seed.encode('utf-8')) if isinstance(seed, str) else seed & MASK

    def next(self) -> int:
        self.state = (self.state + GOLDEN) & MASK
        z = self.state
        z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & MASK
        z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & MASK
        return z ^ (z >> 31)

    def below(self, n: int) -> int:
        if n <= 0:
            raise ValueError('below needs n > 0')
        limit = (1 << 64) - ((1 << 64) % n)
        while True:
            r = self.next()
            if r < limit:
                return r % n

    def shuffle(self, items: list) -> None:
        for i in range(len(items) - 1, 0, -1):
            j = self.below(i + 1)
            items[i], items[j] = items[j], items[i]

    def shuffled(self, items) -> list:
        copy = list(items)
        self.shuffle(copy)
        return copy

    def choice(self, items):
        if not items:
            raise IndexError('choice from an empty sequence')
        return items[self.below(len(items))]
