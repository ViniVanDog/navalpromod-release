"""Promod modules, books and officer perks by class of the 2-2-1
(promod_server/class_rules.py, data/class_rules.json)."""
from __future__ import annotations

import copy
import json
from pathlib import Path
import unittest

from promod_server import paths
from promod_server.class_rules import ClassRules, place
from promod_server.leaders import leaders, undominated
from promod_server.fittings import Fittings
from promod_server.model import PromodError
from tests import HAS_GAMEDATA

if not HAS_GAMEDATA:
    raise unittest.SkipTest('requires game data (PROMOD_GAMEDATA)')

FITTINGS = Fittings()
ECONOMY = FITTINGS.economy
DOCUMENT = json.loads((paths.DATA / 'class_rules.json').read_text())
RULES = ClassRules(ECONOMY)
SURPRISE = next(t for t in ECONOMY.templates.values() if t.is_ship and t.name == 'Surprise')
PERK_GROUPS = ECONOMY.officer_perk_groups()


def rules(**changes):
    """The shipped document with ``classes.<class>.<kind>`` fields replaced."""
    document = copy.deepcopy(DOCUMENT)
    for key, value in changes.items():
        name, kind, field = key.split('__')
        document['classes'][name][kind][field] = value
    return ClassRules(ECONOMY, document=document)


def module_ids(policy, kind=1):
    return {item.id for index in range(3) for item in FITTINGS.modules(SURPRISE, kind, index, policy)}


class ClassRuleTests(unittest.TestCase):
    def test_class_is_the_place_in_the_sets_rates(self):
        self.assertEqual([place([5, 6, 7], r) for r in (5, 6, 7, 4)], ['largest', 'middle', 'smallest', None])
        self.assertEqual(place([3, 4, 5], 5), 'smallest')

    def test_smallest_class_refuses_physical_range_bonuses(self):
        largest, smallest = RULES.policy('coastal', 'largest'), RULES.policy('coastal', 'smallest')
        removed = module_ids(largest) - module_ids(smallest)
        self.assertTrue(removed)
        self.assertTrue(all('range' in RULES.effects(item) for item in removed))
        self.assertFalse(any('range' in RULES.effects(item) for item in module_ids(smallest)))
        value = FITTINGS.default(SURPRISE, policy=smallest)
        index = next(i for i in range(3) if any(item.id in removed for item in FITTINGS.modules(SURPRISE, 1, i)))
        value['modules'][index] = next(item.id for item in FITTINGS.modules(SURPRISE, 1, index) if item.id in removed)
        FITTINGS.validate(SURPRISE, value, largest)
        with self.assertRaisesRegex(PromodError, 'forbidden bonus for this class: range'):
            FITTINGS.validate(SURPRISE, value, smallest)

    def test_slot_caps_and_saved_fittings_conform(self):
        policy = rules(middle__modules__maxSlots=1, middle__books__maxSlots=2).policy('coastal', 'middle')
        value = FITTINGS.default(SURPRISE, policy=policy)
        self.assertEqual((len(value['modules']), len(value['books'])), (1, 2))
        full = FITTINGS.default(SURPRISE)
        full['modules'] = [next(FITTINGS.modules(SURPRISE, 1, i, policy)).id for i in range(len(full['modules']))]
        conformed = FITTINGS.conform(SURPRISE, full, policy)
        self.assertEqual(conformed['modules'], full['modules'][:1])
        FITTINGS.validate(SURPRISE, conformed, policy)
        with self.assertRaisesRegex(PromodError, 'wrong number'):
            FITTINGS.validate(SURPRISE, full, policy)

    def test_deny_allow_and_set_overrides(self):
        book = next(FITTINGS.modules(SURPRISE, 0, 0, RULES.policy('line', 'largest'))).id
        policy = rules(largest__books__deny=[book]).policy('line', 'largest')
        self.assertNotIn(book, module_ids(policy, kind=0))
        self.assertEqual(policy.rejection('books', book), 'excluded for this class')
        allowed = rules(largest__books__allow=[book]).policy('line', 'largest')
        self.assertEqual(module_ids(allowed, kind=0), {book})
        document = copy.deepcopy(DOCUMENT)
        document['sets']['coastal'] = {'smallest': {'perks': {'points': 6}}}
        override = ClassRules(ECONOMY, document=document)
        self.assertEqual(override.policy('coastal', 'smallest').perk_points, 6)
        self.assertEqual(override.policy('line', 'smallest').perk_points, 12)
        self.assertEqual(override.policy('coastal', 'smallest').rule['perks']['blockedEffects'], ['range'])

    def test_perk_rules(self):
        levels = PERK_GROUPS[1][1]
        single = PERK_GROUPS[0][1][1]
        policy = rules(middle__perks__points=3, middle__perks__maxPerks=1, middle__perks__level=None,
                       middle__perks__deny=[single]).policy('frigates', 'middle')
        self.assertIsNone(policy.perk_conflict(ECONOMY, [levels[1]]))
        self.assertIn('beyond its points', policy.perk_conflict(ECONOMY, [levels[2]]))
        uncut = rules(middle__perks__points=3, middle__perks__cut=False, middle__perks__level=None).policy('frigates', 'middle')
        self.assertEqual(uncut.perk_conflict(ECONOMY, [levels[2]]), 'not enough perk points')
        self.assertIn('excluded for this class', policy.perk_conflict(ECONOMY, [single]))
        self.assertEqual(policy.perk_conflict(ECONOMY, [levels[0], PERK_GROUPS[2][1][0]]), 'this class allows 1 perks')

    def test_all_sides_armour_competes_with_each_side(self):
        # MODULE_BASE_HP on ARMOR_ALL_SIDES reaches bow, sides and stern
        # (SlotIdSplitter), so a bow-only item leads only with a bigger bow.
        rows = {1: [('ARMOR_ALL_SIDES', 'MODULE_BASE_HP', 0, 25)],
                2: [('ARMOR_FRONT', 'MODULE_BASE_HP', 0, 20)],
                3: [('ARMOR_FRONT', 'MODULE_BASE_HP', 0, 30)],
                4: [('ARMOR_ALL_SIDES', 'MODULE_BASE_HP', 0, 4), ('ARMOR_FRONT', 'MODULE_BASE_HP', 0, 22)]}
        result = leaders([1, 2, 3, 4], rows)
        self.assertEqual(result['keep'], [1, 3])
        self.assertIn(('ARMOR_LEFT', 'MODULE_BASE_HP', 'percent'), result['wins'][1])
        self.assertEqual(result['removed'][4][('ARMOR_FRONT', 'MODULE_BASE_HP', 'percent')]['by'], [3])

    def test_a_tie_for_the_best_loses_to_worse_penalties(self):
        rows = {1: [('NONE', 'SHIP_MAX_SPEED', 0, 4), ('NONE', 'SHIP_TURNING_SPEED', 0, -2)],
                2: [('NONE', 'SHIP_MAX_SPEED', 0, 4), ('NONE', 'SHIP_TURNING_SPEED', 0, -1)],
                3: [('NONE', 'SHIP_MAX_SPEED', 0, 4), ('ARMOR_ALL_SIDES', 'ARMOR_THICKNESS', 0, -1)],
                5: [('NONE', 'SHIP_MAX_SPEED', 0, 4), ('ARMOR_ALL_SIDES', 'ARMOR_THICKNESS', 0, -1)],
                6: [('NONE', 'BOARDING_ATTACK_BONUS', 0, 50)]}
        # 1 has the worse turning penalty than 2; 3 and 5 are identical (lower
        # id stays); 3 and 2 trade different penalties, so both stay; boarding
        # does nothing in our battles.
        self.assertEqual(leaders(rows, rows)['keep'], [2, 3])

    def test_braking_keeps_both_extremes(self):
        rows = {1: [('NONE', 'SHIP_DECELERATION_MODIFIER', 0, 10)],
                2: [('NONE', 'SHIP_DECELERATION_MODIFIER', 0, -10)],
                3: [('NONE', 'SHIP_DECELERATION_MODIFIER', 0, 5)]}
        self.assertEqual(leaders(rows, rows)['keep'], [1, 2])

    def test_perks_cut_keeps_what_acts_in_battle_for_its_cost(self):
        rows = {1: [], 2: [('NONE', 'PERK_MAX_FLEET_SIZE_MODIFIER', 1, 0)],
                3: [('NONE', 'SHIP_MAX_SPEED', 0, 1)], 4: [('NONE', 'SHIP_MAX_SPEED', 0, 2)],
                5: [('NONE', 'SHIP_MAX_SPEED', 0, 1)], 6: [('NONE', 'SHIP_MAX_SPEED', 0, 9)]}
        cost = {1: 1, 2: 1, 3: 1, 4: 3, 5: 2, 6: 20}
        self.assertEqual(undominated(rows, rows, cost, 12), [3, 4])
        policy = rules(largest__perks__level=None).policy('line', 'largest')
        names = {ECONOMY.template(perk).name for perk in policy.perks_kept}
        self.assertNotIn('Sextant', names)
        self.assertTrue({'Merchant', 'Fleet Control 1', 'Privateer'}.isdisjoint(names))
        self.assertTrue(all(ECONOMY.officer_perk_points_spent([perk]) <= policy.perk_points
                            for perk in policy.perks_kept))
        self.assertTrue({'Basic Gunnery', 'Competent Gunnery', 'Combat Repairs'} <= names)

    def test_fixed_level_four_without_points(self):
        policy = RULES.policy('line', 'largest')
        self.assertEqual(policy.perk_level, 4)
        levels = [templates for level_based, templates in PERK_GROUPS if level_based]
        kept = policy.perks_kept
        self.assertTrue(all(templates[3] in kept and not set(templates[:3] + templates[4:]) & kept
                            for templates in levels))
        names = {ECONOMY.template(perk).name for perk in kept}
        self.assertTrue({'Sextant', 'Merchant', 'Fleet Control 1'}.isdisjoint(names))
        five = [templates[3] for templates in levels][:5]
        self.assertGreater(ECONOMY.officer_perk_points_spent(five), policy.perk_points)
        self.assertIsNone(policy.perk_conflict(ECONOMY, five))
        self.assertIn('allows 5 perks', policy.perk_conflict(ECONOMY, [templates[3] for templates in levels][:6]))

    def test_cut_narrows_each_slot_and_saved_fittings(self):
        policy = RULES.policy('coastal', 'largest')
        uncut = list(FITTINGS.modules(SURPRISE, 1, 0, policy, cut=False))
        kept = list(FITTINGS.modules(SURPRISE, 1, 0, policy))
        self.assertLess(len(kept), len(uncut) / 3)
        gone = next(item.id for item in uncut if item not in kept)
        value = FITTINGS.default(SURPRISE, policy=policy)
        value['modules'][0] = gone
        with self.assertRaisesRegex(PromodError, 'incompatible'):
            FITTINGS.validate(SURPRISE, value, policy)
        self.assertEqual(FITTINGS.conform(SURPRISE, value, policy)['modules'][0], 0)

    def test_bad_documents_are_refused(self):
        for change in (lambda d: d['classes'].pop('middle'),
                       lambda d: d['classes']['largest']['books']['blockedEffects'].append('unknown'),
                       lambda d: d['classes']['largest']['perks'].update(points=99),
                       lambda d: d['classes']['largest']['perks'].update(deny=[next(FITTINGS.modules(SURPRISE, 0, 0)).id]),
                       lambda d: d['sets'].update(line={'huge': {}}),
                       lambda d: d['classes']['largest']['modules'].update(cut='yes'),
                       lambda d: d['classes']['largest']['perks'].update(level=9)):
            document = copy.deepcopy(DOCUMENT)
            change(document)
            with self.assertRaises(PromodError):
                ClassRules(ECONOMY, document=document)


if __name__ == '__main__':
    unittest.main()
