from __future__ import annotations

from dataclasses import replace
import json
from pathlib import Path
import tempfile
import unittest

from promod_server import paths
from promod_server.game.hulls import load_hulls
from promod_server.game.battle_results import BattleResult, ResultShip, rewards, promoted_rank
from promod_server.game.battle_roster import RosterEntry, RosterError, write_roster
from promod_server.game.economy import Economy
from promod_server.model import Ledger, PromodError, load_maps
from promod_server.progression import COUNTERS, career_awards, rank_profile
from tests import requires_gamedata


@requires_gamedata
class ProgressionTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.economy = Economy.load()
        cls.ranks = cls.economy.ranks

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.path = Path(self.temp.name) / 'promod.sqlite3'
        self.ledger = Ledger(self.path)
        self.addCleanup(self.ledger.close)

    def test_every_rank_boundary_matches_the_game(self):
        for index, rank in enumerate(self.ranks):
            xp = int(rank['XP'])
            profile = rank_profile(self.ranks, xp)
            self.assertEqual(profile['rank'], promoted_rank(self.economy, 0, xp))
            self.assertEqual(profile['rank'], index)
            self.assertEqual(profile['title'], rank['Name'])
            self.assertEqual(profile['progress'], 0 if index < 11 else 1)
            if index:
                self.assertEqual(rank_profile(self.ranks, xp - 1)['rank'], index - 1)
        top = rank_profile(self.ranks, 1_000_000)
        self.assertTrue(top['maxRank'])
        self.assertIsNone(top['nextRankXP'])
        self.assertEqual(top['xpToNext'], 0)

    def result(self, *, sunk=True, winner=-1):
        def ship(name, team, **kwargs):
            return ResultShip(name, name.startswith('Bot'), team, 'Cutter', 'alive', 0, 0, 0,
                              40, 40, {}, (0, 0, 0), **kwargs)
        human = ship('Human', 0)
        bot = ship('Bot', 0)
        enemy = ship('Enemy', 1, hull_hp=10000, killed_by=0,
                     damage_from={0: 5000, 1: 2000})
        enemy = replace(enemy, status='sunk' if sunk else 'alive')
        # Allied hull damage must not earn XP or count in enemy-damage totals.
        ally = ship('Bot archive', 0, damage_from={0: 1000})
        return BattleResult(True, winner, 900, (human, bot, enemy, ally))

    def test_rewards_are_exactly_the_games_including_zero_xp_draw(self):
        for sunk in (False, True):
            result = self.result(sunk=sunk)
            awards, stats = career_awards(result, {'Human': 'human', 'Bot': 'bot'})
            self.assertEqual(awards['human'], rewards(result, result.ships[0])[1])
            self.assertEqual(awards['bot'], rewards(result, result.ships[1])[1])
            self.assertEqual(awards, {'human': 100 if sunk else 0, 'bot': 40 if sunk else 0})
            self.assertEqual(stats['human']['hullDamage'], 5000)
            self.assertEqual(stats['human']['draws'], 1)

    def test_settlement_is_atomic_idempotent_and_survives_reconnect(self):
        self.ledger.identity('human', 'Captain')
        stats = dict.fromkeys(COUNTERS, 0)
        stats.update(rounds=1, wins=1, kills=2, shipsLost=1, hullDamage=4500.5)
        self.assertTrue(self.ledger.settle('round1', {'human': 100}, {'human': stats}))
        self.assertFalse(self.ledger.settle('round1', {'human': 100}, {'human': stats}))
        profile = self.ledger.profile('human', self.ranks)
        self.assertEqual(profile['rank'], 1)
        self.assertEqual(profile['lastReward'], dict(generation='round1', xp=100, rankBefore=0, rankAfter=1))
        self.assertEqual(profile['stats'], stats)
        with self.assertRaises(PromodError):
            self.ledger.settle('bad', {'human': 900, 'missing': 10}, {'human': stats})
        self.assertEqual(self.ledger.profile('human', self.ranks), profile)
        reopened = Ledger(self.path)
        try:
            self.assertEqual(reopened.profile('human', self.ranks), profile)
        finally:
            reopened.close()

    def test_takeover_and_archived_rows_keep_bot_credit_and_count_one_round(self):
        result = self.result(winner=0)
        rows = list(result.ships)
        rows[3] = replace(rows[3], kills=1)
        result = replace(result, ships=tuple(rows))
        awards, stats = career_awards(result, {'Human': 'human', 'Bot': 'bot', 'Bot archive': 'bot'})
        self.assertEqual(awards, {'human': 100, 'bot': 40})
        self.assertEqual(stats['bot']['rounds'], 1)
        self.assertEqual(stats['bot']['wins'], 1)
        self.assertEqual(stats['bot']['kills'], 1)
        self.assertEqual(stats['human']['kills'], 0)
        self.assertEqual(stats['bot']['hullDamage'], 2000)

    def test_one_person_cannot_fight_for_opposing_teams(self):
        with self.assertRaisesRegex(ValueError, 'both teams'):
            career_awards(self.result(), {'Human': 'same-person', 'Enemy': 'same-person'})

    def test_cosmetic_rank_metadata_does_not_change_equipment_or_crew(self):
        path = Path(self.temp.name) / 'rank.roster'
        entry = RosterEntry('player', 0, 4, 'Cutter', 'Captain')
        write_roster(path, [entry], cosmetic_ranks={0: 11})
        text = path.read_text()
        self.assertIn('#promod-rank 0 11\n', text)
        self.assertEqual([line for line in text.splitlines() if not line.startswith('#')], [entry.line()])
        for bad in ({0: 12}, {1: 1}, {0: True}):
            with self.assertRaises(RosterError):
                write_roster(path, [entry], cosmetic_ranks=bad)

    def test_bad_statistics_roll_back(self):
        self.ledger.identity('person', 'Person')
        stats = dict.fromkeys(COUNTERS, 0)
        stats.update(rounds=1, draws=1, hullDamage=100)
        self.ledger.settle('first', {'person': 3}, {'person': stats})
        profile = self.ledger.profile('person', self.ranks)
        self.assertEqual(profile['xp'], 3)
        self.assertEqual(profile['stats']['draws'], 1)
        self.assertEqual(profile['stats']['hullDamage'], 100)
        for bad in (dict(stats, hullDamage=float('nan')), dict(stats, wins=1), dict(stats, kills=.5)):
            with self.assertRaises(PromodError):
                self.ledger.settle('invalid', {'person': 100}, {'person': bad})
            self.assertEqual(self.ledger.profile('person', self.ranks), profile)


if __name__ == '__main__':
    unittest.main()
