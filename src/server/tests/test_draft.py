"""Independent exhaustive oracles and real-catalogue regression for draft BR."""
import copy
from collections import Counter
from fractions import Fraction
from itertools import combinations, combinations_with_replacement, product
import json
import random
import unittest

from promod_server.draft import DraftValidator
from promod_server.gun_families import GunFamilies
from promod_server.model import PromodError


def oracle(profile, mode):
    """Deliberately use any-five enumeration and rational, not indexed, arithmetic."""
    ships = [s for pool in profile['pools'].values() for s in pool]
    found = []
    for team in combinations(ships, 5):
        if Counter(str(s['rate']) for s in team) != profile['slotsByRate']:
            continue
        total = sum(Fraction(str(s['br'])) for s in team)
        cap = Fraction(str(profile['teamCap']))
        if total <= cap and (mode != 'exact' or total == cap):
            found.append(frozenset(s['preset'] for s in team))
    return found


def synthetic(weights=((2, 4, 7), (1, 3, 6), (2, 5)), cap=17):
    return dict(teamCap=cap, slotsByRate={'1': 2, '2': 2, '3': 1},
                pools={str(r): [dict(preset=f'{r}-{i}', rate=r, br=w)
                               for i, w in enumerate(row)]
                       for r, row in enumerate(weights, 1)})


class SyntheticDraftTests(unittest.TestCase):
    def test_exhaustive_partial_states_bans_and_all_candidate_picks(self):
        profile = synthetic()
        ids = [s['preset'] for pool in profile['pools'].values() for s in pool]
        partials = [tuple(p for group in groups for p in group)
                    for groups in product(*[
                        [c for n in range(quota + 1) for c in combinations(
                            [s['preset'] for s in profile['pools'][r]], n)]
                        for r, quota in profile['slotsByRate'].items()])]
        for mode in ('at-or-below', 'exact'):
            validator = DraftValidator(profile, mode)
            complete = oracle(profile, mode)
            self.assertEqual({frozenset(t) for t in validator.lineups}, set(complete))
            for bans in [()] + list(combinations_with_replacement(ids, 2)):
                surviving = [t for t in complete if not t.intersection(bans)]
                for picks in partials:
                    if set(picks).intersection(bans):
                        continue
                    matches = [t for t in surviving if set(picks) <= t]
                    result = validator.completion((picks, ()), bans)
                    self.assertEqual(result.feasible, bool(matches), (mode, bans, picks))
                    expected = set().union(*matches) - set(picks) if matches else set()
                    self.assertEqual(set(validator.legal_picks(0, (picks, ()), bans)), expected,
                                     (mode, bans, picks))
                    if result.feasible:
                        self.assertIn(frozenset(result.witnesses[0]), matches)
                        self.assertIn(frozenset(result.witnesses[1]), surviving)
                        self.assertTrue(validator.completion(((), picks), bans).feasible)
                    else:
                        self.assertTrue(result.reason)

    def test_budget_modes_boundary_and_decimal_exactness(self):
        profile = synthetic(((0.1, 0.2), (0.1, 0.2), (0.1,)), cap=0.7)
        team = tuple(s['preset'] for pool in profile['pools'].values() for s in pool)
        self.assertEqual(str(DraftValidator(profile, 'exact').validate_team(team)), '0.7')
        profile['teamCap'] = 0.8
        self.assertTrue(DraftValidator(profile).completion().feasible)
        self.assertFalse(DraftValidator(profile, 'exact').completion().feasible)
        profile['teamCap'] = 0.6
        self.assertFalse(DraftValidator(profile).completion().feasible)

    def test_a_minimum_locks_the_picks_that_leave_a_team_under_it(self):
        profile = dict(synthetic(), brSpread=2)
        validator, free = DraftValidator(profile), DraftValidator(synthetic())
        self.assertEqual((validator.floor, validator.cap), (15, 17))
        self.assertEqual({frozenset(t) for t in validator.lineups},
                         {frozenset(t) for t, total in zip(free.lineups, free.totals) if total >= 15})
        self.assertLess(len(validator.lineups), len(free.lineups))
        for lineup in free.lineups:
            for size in range(5):
                legal = validator.legal_picks(0, (lineup[:size], ()))
                self.assertEqual(set(legal), {p for t in validator.lineups if set(lineup[:size]) <= set(t)
                                              for p in t if p not in lineup[:size]})

    def test_affordable_pick_can_destroy_completion_in_both_modes(self):
        profile = synthetic(((1, 2, 6), (1, 2, 6), (1, 6)), cap=7)
        for mode in ('at-or-below', 'exact'):
            validator = DraftValidator(profile, mode)
            self.assertTrue(validator.completion().feasible)
            # This costs 6 <= 7 but only the two cheapest rate-1 hulls fit.
            self.assertNotIn('1-2', validator.legal_picks(0))
            self.assertFalse(validator.completion((('1-2',), ())).feasible)
            # A broken opponent state blocks otherwise valid next picks too.
            self.assertEqual(validator.legal_picks(0, ((), ('1-2',))), ())
            self.assertFalse(validator.completion(((), ('1-2',))).feasible)

    def test_exact_hole_between_minimum_and_maximum_attainable_totals(self):
        profile = synthetic(((1, 1), (1, 1), (1, 3)), cap=6)
        self.assertTrue(DraftValidator(profile).completion().feasible)
        self.assertFalse(DraftValidator(profile, 'exact').completion().feasible)

    def test_two_individually_valid_bans_can_be_invalid_together(self):
        profile = synthetic(((1, 1, 1), (1, 1, 1), (1, 1)), cap=5)
        for mode in ('at-or-below', 'exact'):
            validator = DraftValidator(profile, mode)
            for hull in ('1-0', '1-1'):
                self.assertTrue(validator.completion(bans=(hull,)).feasible)
            self.assertFalse(validator.validate_bans(('1-0', '1-1')).feasible)
            self.assertTrue(validator.validate_bans(('1-0', '1-0')).feasible)
            self.assertEqual(validator.cap, 5)

    def test_banning_cheap_hulls_can_break_budget_without_breaking_pool_sizes(self):
        profile = synthetic(((1, 2, 6, 7), (1, 2, 6), (1, 6)), cap=7)
        for mode in ('at-or-below', 'exact'):
            validator = DraftValidator(profile, mode)
            self.assertTrue(validator.completion().feasible)
            self.assertFalse(validator.completion(bans=('1-0',)).feasible)
            self.assertEqual(validator.legal_picks(0, bans=('1-0',)), ())

    def test_under_cap_pick_can_be_valid_only_in_at_or_below_mode(self):
        profile = synthetic(((1, 1), (1, 1), (1, 3)), cap=7)
        under = DraftValidator(profile)
        exact = DraftValidator(profile, 'exact')
        self.assertIn('3-0', under.legal_picks(0))
        self.assertNotIn('3-0', exact.legal_picks(0))
        self.assertEqual(exact.legal_picks(0, (('3-1',), ())), ('1-0', '1-1', '2-0', '2-1'))

    def test_reject_invalid_ids_states_and_completed_teams(self):
        validator = DraftValidator(synthetic())
        for picks, bans in [((('unknown',), ()), ()),
                            ((('1-0', '1-0'), ()), ()),
                            ((('1-0', '1-1', '1-2'), ()), ()),
                            ((('1-0',), ()), ('1-0',)),
                            (((), ()), ('unknown',)),
                            (((),), ())]:
            with self.assertRaises(PromodError):
                validator.completion(picks, bans)
        for team in (True, -1, 2):
            with self.assertRaises(PromodError):
                validator.legal_picks(team)
        with self.assertRaises(PromodError):
            validator.validate_bans(('1-0',))
        with self.assertRaises(PromodError):
            validator.validate_team(('1-0',))
        with self.assertRaises(PromodError):
            validator.validate_team(('1-0', '1-2', '2-0', '2-1', '3-1'))
        with self.assertRaises(PromodError):
            DraftValidator(synthetic(), 'approximately')
        for value in (float('nan'), float('inf'), 0, -1):
            profile = synthetic()
            profile['pools']['1'][0]['br'] = value
            with self.assertRaises(PromodError):
                DraftValidator(profile)

    def test_mirrors_allowed_and_profile_snapshot_is_immutable_to_caller_changes(self):
        profile = synthetic()
        validator = DraftValidator(profile)
        team = validator.completion().witnesses[0]
        self.assertTrue(validator.completion((team, team)).feasible)
        self.assertEqual(validator.legal_picks(0, (team, team)), ())
        before = validator.validate_team(team)
        profile['teamCap'] = 100000
        profile['pools']['1'][0]['br'] = 0
        self.assertEqual(validator.validate_team(team), before)
        self.assertEqual(validator.cap, 17)
