"""tools/fair_play.py on battles of an honest server, made up without the game's data, and on nonsense."""
import contextlib
import io
import random
import unittest

from tests.demos import KEY
from tests.fights import FairPlay, Fight, demo_battle, demo_file, event, fair_play, hull, ship


class Judged(FairPlay):
    def test_an_honest_battle(self):
        self.check(0, ['all 60 balls of this player left within the spread', 'all 60 balls of this player fell where the server had settled it',
                       "is the server's, and name it"], Fight().fight().demo(self.folder))
        self.check(0, [], Fight().fight().demo(self.folder), key=KEY.name, never=['name it with --key'])

    def test_nonsense(self):
        """Whatever a stranger's file holds, it is no server that cheats, and nothing breaks."""
        dice = random.Random(5)
        good = Fight().fight(2).records
        for _ in range(60):
            fight = Fight()
            fight.records, fight.ms = [], 60_000
            for kind, ms, data in good:
                if dice.random() < 0.05:
                    data = bytearray(data[:dice.randrange(1, len(data) + 1)])
                    for _ in range(dice.randrange(3)):
                        data[dice.randrange(len(data))] = dice.randrange(256)
                fight.records.append((kind, ms, bytes(data)))
            about = dice.choice([{}, dict(luck=5), dict(luck=dict(commit=7)), dict(luck=dict(commit='x', secret=[1])), dict(luckBefore=[]), dict(rules=[]),
                                 dict(ship=dict(slot=-1, line='')), dict(luckBefore=dict(battle={}, secret='x'))])
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertIn(fair_play.main([str(fight.demo(self.folder, more=about))]), (0, 1, 2))


class Taken(FairPlay):
    """The damage a player took, and what an honest server may do to a ship no gun is to blame for."""

    def test_a_ship_its_captain_came_back_to(self):
        fight = Fight()
        fight.records[0] = (demo_file.RECEIVED, 0, ship(100, True, left=1000.0))  # hurt before this demo begins
        fight.sail(60).fire(scene=101).sail(2).get(event(demo_battle.SHIP_SYNC, 100, hull(990)))
        self.check(0, ['the 10 damage'], fight.sail(20).demo(self.folder))

    def test_a_ship_that_blows_up_near_them(self):
        fight = Fight().sail(60).get(event(demo_battle.EXPLOSION, 101, bytes(13))).get(event(demo_battle.SHIP_SYNC, 100, hull(1500))).sail(20)
        self.check(0, [], fight.demo(self.folder))


class ShotLuck(FairPlay):
    """The luck a server settles before the battle (native/common/shot_luck.h)."""

    def test_the_numbers_are_the_servers(self):
        # The same as in native/tests/battle_tests.cpp.
        self.assertEqual(demo_battle.commitment('round1', 'a' * 64), 'b8d0b9085651140bd372a15544019e30ce9b3b9a3cc724a7722d14f22d8f785e')
        luck = demo_battle.Luck('round1', 'a' * 64)
        self.assertEqual(luck.key, b'd5c56d14811035de553f7daf13f723a0d26b3e7d6992e6d6656fc1986d173454')
        self.assertEqual(luck.ball(0, 1, 0, 0, 0), (0.3285791873931885, 0.06423211097717285))
        self.assertEqual(luck.ball(49, 312, 7, 31, 5), (-0.4554387927055359, -0.008148431777954102))

    def test_a_captain_who_came_late(self):
        self.check(0, ['all 60 balls', '(their ship had fired 37 shots before)'], Fight(before=37).fight().demo(self.folder))

    def test_an_older_server_is_no_cheat(self):
        self.check(0, ['did not settle the luck of the shots beforehand'], Fight(secret=None).fight().demo(self.folder, luck='none'))

    def test_shots_before_it_was_settled_are_counted(self):
        self.check(0, ['but for 3 shots fired before it said so'], Fight().fight().demo(self.folder, late=90_000))


if __name__ == '__main__':
    unittest.main()
