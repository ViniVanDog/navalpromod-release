import unittest

from promod_server.rng import Rng, fnv1a64


class RngTests(unittest.TestCase):
    """Vectors the C++ lobby must reproduce (server/lobby tests use the same)."""

    def test_splitmix64_reference_outputs(self):
        # Vigna's splitmix64.c from state 0.
        r = Rng(0)
        self.assertEqual([r.next() for _ in range(3)],
                         [0xE220A8397B1DCDAF, 0x6E789E6AA1B965F4, 0x06C45D188009454F])

    def test_fnv1a64_reference_values(self):
        self.assertEqual(fnv1a64(b''), 0xCBF29CE484222325)
        self.assertEqual(fnv1a64(b'a'), 0xAF63DC4C8601EC8C)

    def test_string_seed_and_draws(self):
        r = Rng('seed')
        self.assertEqual([r.next(), r.next()], [359285151353829869, 2762501745979095204])
        r = Rng('3f9a1c')
        self.assertEqual(r.shuffled(range(10)), [9, 4, 5, 6, 1, 7, 2, 3, 8, 0])
        self.assertEqual(r.choice('abcdef'), 'a')
        self.assertEqual([r.below(7) for _ in range(8)], [4, 0, 0, 6, 6, 3, 1, 6])
        r = Rng('x')
        self.assertEqual(r.below(3), 2)
        self.assertEqual(r.below((1 << 63) + 1), 7727960952571422728)

    def test_below_is_in_range_and_rejects_bad_n(self):
        r = Rng('range')
        for n in (1, 2, 3, 10, 1000, (1 << 64) - 1):
            for _ in range(50):
                self.assertTrue(0 <= r.below(n) < n)
        with self.assertRaises(ValueError):
            r.below(0)

    def test_shuffle_keeps_items(self):
        r = Rng('keep')
        items = list(range(25))
        r.shuffle(items)
        self.assertEqual(sorted(items), list(range(25)))
        self.assertNotEqual(items, list(range(25)))


if __name__ == '__main__':
    unittest.main()
