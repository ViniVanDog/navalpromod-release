import copy
from pathlib import Path
import tempfile
import unittest

from promod_server.game.hulls import load_hulls
from promod_server import paths
from promod_server.fittings import Fittings
from promod_server.model import Ledger, PromodError


@unittest.skipUnless(paths.game('extracted/economy/item_templates.json').exists(), 'requires game data (PROMOD_GAMEDATA)')
class FittingTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.fittings = Fittings()
        cls.ship = next(t for t in cls.fittings.economy.templates.values()
                        if t.is_ship and t.name == 'Surprise')

    def test_default_cannons_fit_every_present_deck(self):
        value = self.fittings.default(self.ship)
        self.fittings.validate(self.ship, value)
        self.assertEqual(len(value['cannons']), len(self.fittings.decks(self.ship)))
        self.assertTrue(all(value['cannons']))
        self.assertEqual((len(value['modules']), len(value['books'])), (3, 5))

    def ship_named(self, name):
        return next(t for t in self.fittings.economy.templates.values() if t.is_ship and t.name == name)

    def test_cannon_switch_modes(self):
        templates = self.fittings.economy.templates
        for name in ('Diana', 'Surprise', 'Bellona', 'Brig', 'Cutter'):
            ship = self.ship_named(name)
            decks = [deck[1] for deck in self.fittings.decks(ship)]
            modes = self.fittings.cannon_modes(ship)
            default, upper, full = (modes[m] for m in self.fittings.CANNON_MODES)
            for mode, value in modes.items():
                self.fittings.validate(ship, dict(self.fittings.default(ship), cannons=value))
                # Identical batteries (a lone deck with no chasers) share a mode.
                self.assertEqual(modes[self.fittings.cannon_mode(ship, value)], value)
            self.assertTrue(all(templates[i].raw.get('Type') == 0 for i in default), name)
            for deck, gun, carronade, everywhere in zip(decks, default, upper, full):
                # Only the upper deck changes in the middle mode.
                self.assertEqual(carronade != gun, deck == 'DECK_1', (name, deck))
                if everywhere != gun:
                    self.assertIn(everywhere, self.fittings.carronades)
            self.assertIn(upper[decks.index('DECK_1')], self.fittings.carronades)
        diana = self.fittings.cannon_modes(self.ship_named('Diana'))
        self.assertEqual([templates[i].name for i in diana['upper-carronades'][:2]],
                         ['32pd Carronade', '24pd Long Gun'])
        self.assertIsNone(self.fittings.cannon_mode(self.ship, [0] * len(self.fittings.decks(self.ship))))

    def test_sized_upgrades_collapse_like_the_client(self):
        economy = self.fittings.economy
        hidden = {i for i in economy.sized_upgrade_aliases if i not in economy.restored_ids}
        kept = set(economy.sized_upgrade_aliases.values())
        offered = []
        for name in ('Cutter', 'Surprise', 'Bellona'):
            choices = {item.id for item in self.fittings.modules(self.ship_named(name), 1, 0)}
            self.assertFalse(choices & hidden, name)
            offered.append(choices & kept)
        # One universal upgrade per family fits a 7th, 5th and 3rd rate alike.
        self.assertTrue(offered[0])
        self.assertEqual(offered[0], offered[1])
        self.assertEqual(offered[0], offered[2])

    def test_cannon_from_an_incompatible_deck_is_refused(self):
        value = self.fittings.default(self.ship)
        allowed = {item.id for item in self.fittings.cannons(self.fittings.decks(self.ship)[0][3], False)}
        cannon = next(t for t in self.fittings.economy.templates.values()
                      if t.template_class == 'CannonTemplate' and t.id not in allowed)
        value['cannons'][0] = cannon.id
        with self.assertRaises(PromodError):
            self.fittings.validate(self.ship, value)

    def test_empty_deck_is_explicit_in_native_roster(self):
        value = self.fittings.default(self.ship)
        value['cannons'][0] = 0
        modules, cannons = self.fittings.battle(self.ship, value)
        self.assertEqual(cannons[0], ('DECK_1', ''))
        self.assertEqual(modules, ())

    def test_books_store_module_template_ids_and_cross_native_boundary(self):
        value = self.fittings.default(self.ship)
        book = next(self.fittings.modules(self.ship, 0, 0))
        value['books'][0] = book.id
        modules, cannons = self.fittings.battle(self.ship, value)
        self.assertEqual(modules, (book.id,))
        self.assertTrue(all(name for group, name in cannons))

    def test_duplicates_and_wrong_equipment_kinds_are_refused(self):
        value = self.fittings.default(self.ship)
        module = next(self.fittings.modules(self.ship, 1, 0))
        for bad in (dict(value, books=[module.id, 0, 0, 0, 0]),
                    dict(value, modules=[module.id, module.id, 0]),
                    dict(value, modules=[0, 0, 0, 0]),
                    dict(value, books=[True, 0, 0, 0, 0])):
            with self.assertRaises(PromodError):
                self.fittings.validate(self.ship, bad)

    def test_slots_and_selections_survive_description(self):
        value = self.fittings.default(self.ship)
        described = self.fittings.describe(self.ship, value)
        self.assertEqual(described['templateId'], self.ship.id)
        self.assertEqual(described['values'], value)
        for slot in described['slots']:
            chosen = value[slot['kind']][slot['index']]
            self.assertTrue(chosen == 0 or chosen in {c['id'] for c in slot['choices']})
        deck_rows = [slot for slot in described['slots'] if slot['kind'] == 'cannons']
        for slot, deck in zip(deck_rows, self.fittings.decks(self.ship)):
            if deck[1] == 'DECK_FRONT': self.assertEqual(slot['nativeSlot'], 4)
            elif deck[1] == 'DECK_BACK': self.assertEqual(slot['nativeSlot'], 5)
            elif deck[1] == 'DECK_CENTRAL': self.assertEqual(slot['nativeSlot'], 7)
            else: self.assertEqual(slot['nativeSlot'], int(self.ship.raw['Decks']) - int(deck[1][5:]))

    def test_default_battery_by_rate_follows_the_sets_gun_family(self):
        """2-2-1: the two larger classes Medium, the smallest Long; Medium
        where the family cannot fit; a mortar stays a mortar."""
        from promod_server.drafting import complete_preset, load_rules
        from promod_server.game.hulls import load_hulls
        rules = load_rules()
        guns = rules['gunFamilies']
        self.assertEqual((guns['byRate'], guns['fallback']), (['medium', 'medium', 'long'], 'medium'))
        hulls = [h for h in load_hulls().values() if h.battle_spawnable and not h.trader
                 and h.policy in ('candidate', 'dlc', 'custom') and complete_preset(h.preset)
                 and h.preset not in rules['excludedPresets']]
        fallbacks = set()
        for spec in rules['sets'].values():
            for hull in hulls:
                if hull.rate not in spec['rates']:
                    continue
                family = guns['byRate'][spec['rates'].index(hull.rate)]
                ship = self.fittings.economy.templates[hull.template_id]
                modes = self.fittings.cannon_modes(ship, (family, 'medium'))
                for deck, gun in zip(self.fittings.decks(ship), modes['default']):
                    choices = {item.id: self.fittings.family_of.get(item.id)
                               for item in self.fittings.cannons(deck[3], deck[4])}
                    if deck[4]:
                        self.assertNotIn(gun, self.fittings.family_of)
                    elif family in choices.values():
                        self.assertEqual(self.fittings.family_of.get(gun), family, (hull.preset, deck[1]))
                    elif set(choices.values()) == {None}:
                        # The Pandora's top deck takes the 2-pounder alone.
                        self.assertEqual((hull.preset, deck[1], list(choices)), ('Pandora', 'DECK_1', [gun]))
                    else:
                        self.assertEqual(self.fittings.family_of.get(gun), 'medium', (hull.preset, deck[1]))
                        fallbacks.add(hull.preset)
                for value in modes.values():
                    self.fittings.validate(ship, dict(self.fittings.default(ship, (family, 'medium')), cannons=value))
        # Medium fits every broadside; only a smallest-class Long may fall back.
        self.assertLessEqual(fallbacks, {h.preset for h in hulls if any(
            h.rate == spec['rates'][-1] for spec in rules['sets'].values())})

