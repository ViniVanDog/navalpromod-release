"""Isolated Promod fittings, validated against the client's own item design."""
from __future__ import annotations

from functools import cached_property
import json
from pathlib import Path

from .game.upgrades import upgrade_choices, upgrade_conflict, upgrade_counts
from . import paths
from .game.economy import Economy
from .model import PromodError


class Fittings:
    MODULE_SLOTS = 3
    BOOK_SLOTS = 5
    # The panel's cannon switch replaces per-slot cannon picking.
    CANNON_MODES = ('default', 'upper-carronades', 'carronades')

    @cached_property
    def economy(self):
        return Economy.load()

    @cached_property
    def families(self):
        return json.loads(paths.rule('gun_families.json').read_text())['families']

    @cached_property
    def family_of(self):
        return {item: family for family, spec in self.families.items() for item in spec['templateIds']}

    @cached_property
    def carronades(self):
        return set(self.families['carronade']['templateIds'])

    @cached_property
    def battle_modules(self):
        return {int(line.split()[1]) for line in paths.modules_catalogue().read_text().splitlines()
                if line.startswith('module ')}

    def decks(self, ship):
        result = []
        slot = ship.first_deck_slot()
        for count, group, label in (
                (ship.raw.get('Decks', 0), 'DECK_{}', 'Convés {}'),
                (ship.raw.get('FrontDecks', 0), 'DECK_FRONT', 'Caça de proa'),
                (ship.raw.get('BackDecks', 0), 'DECK_BACK', 'Caça de popa'),
                (ship.raw.get('MortarDecks', 0), 'DECK_CENTRAL', 'Morteiro')):
            for index in range(int(count)):
                guns, limits, mortar = ship.cannon_slot(slot)
                if guns:
                    name = group.format(index + 1) if '{}' in group else group
                    if index and group in ('DECK_FRONT', 'DECK_BACK'):
                        name = f'DECK_{index + 1}_{group[5:]}'
                    result.append((slot, name, label.format(index + 1), limits, mortar))
                slot += 1
        return result

    def cannons(self, limits, mortar):
        for item in self.economy.templates.values():
            if item.template_class != 'CannonTemplate' or item.id in self.economy.elite_cannon_aliases:
                continue
            raw = item.raw
            if int(raw.get('Type', -1)) not in ((2,) if mortar else (0, 1)):
                continue
            if not raw.get('Template', {}).get('Template'):
                continue
            if all(not int(raw.get(f'Limitation{i}_Value', 0)) or
                   int((limits.get(f'Limitation{i}') or {}).get('Min', 0)) <= int(raw[f'Limitation{i}_Value']) <=
                   int((limits.get(f'Limitation{i}') or {}).get('Max', 0)) for i in (1, 2, 3)):
                yield item

    def modules(self, ship, kind, index, policy=None, cut=True):
        """Native choices for the slot; a class ``policy`` (class_rules.py)
        narrows them, then applies its cut unless ``cut`` is False."""
        name = 'modules' if kind == 1 else 'books'
        any_size = policy is not None and policy.rule[name].get('anySize', False)
        items = list(upgrade_choices(self.economy, self.battle_modules, ship, kind, index, any_size))
        if policy is not None:
            items = policy.narrow(name, items) if cut else [item for item in items if policy.allows(name, item.id)]
        return iter(items)

    def slots(self, ship, policy=None, cut=True):
        for index, (_slot, group, label, limits, mortar) in enumerate(self.decks(ship)):
            yield 'cannons', index, label, list(self.cannons(limits, mortar))
        for (kind, count), label, module_type in zip(self.upgrade_counts(ship, policy), ('Módulo', 'Livro'), (1, 0)):
            for index in range(count):
                yield kind, index, f'{label} {index + 1}', list(self.modules(ship, module_type, index, policy, cut))

    def default(self, ship, families=(), policy=None):
        value = {'cannons': self.cannon_modes(ship, families)['default'], 'modules': [], 'books': []}
        for kind, count in self.upgrade_counts(ship, policy):
            value[kind] = [0] * count
        return value

    def upgrade_counts(self, ship, policy=None):
        caps = (self.MODULE_SLOTS, self.BOOK_SLOTS)
        if policy is not None:
            caps = tuple(min(cap, limit) for cap, limit in zip(caps, policy.caps))
        return upgrade_counts(ship, caps)

    def conform(self, ship, value, policy=None):
        """A saved fitting cut to this class: slots past its caps and items it
        refuses or cuts are emptied, so a hull keeps what is still legal."""
        # Only the three keys a fitting has: anything else a client saved would
        # make validate() refuse the fitting when the round is written.
        saved_value, value = value, ({'cannons': value['cannons']} if 'cannons' in value else {})
        for (kind, count), module_type in zip(self.upgrade_counts(ship, policy), (1, 0)):
            saved = list(saved_value.get(kind) or [])[:count]
            saved += [0] * (count - len(saved))
            if policy is not None:
                pools = [{item.id for item in self.modules(ship, module_type, index, policy)} for index in range(count)]
                saved = [item if type(item) is int and (not item or item in pool) else 0
                         for item, pool in zip(saved, pools)]
            value[kind] = [item if type(item) is int else 0 for item in saved]
        return value

    def cannon_modes(self, ship, families=()):
        """Three complete batteries: the default gun on every deck; the largest
        carronade on the upper deck (DECK_1, the quarterdeck/forecastle on
        multi-deck hulls and the only broadside on single-deck ones); or the
        largest carronade wherever one fits, chasers included. A slot with
        no carronade keeps its default gun.

        ``families`` picks the default gun: the largest of the first family
        that fits each deck (the rate's family, then its fallback). A deck no
        family fits, mortars included, keeps the hull's own default gun."""
        key = (ship.id, tuple(families))
        cache = self.__dict__.setdefault('_cannon_modes', {})
        if key not in cache:
            default, upper, full = [], [], []
            for _slot, group, _label, limits, mortar in self.decks(ship):
                choices = list(self.cannons(limits, mortar))
                fitting = next(([item for item in choices if self.family_of.get(item.id) == family]
                                for family in families
                                if any(self.family_of.get(item.id) == family for item in choices)), None)
                if fitting:
                    gun = max(fitting, key=lambda item: (item.raw.get('Caliber', 0), -item.id)).id
                else:
                    gun = max(choices, key=lambda item: (item.raw.get('Type') == 0, item.raw.get('Caliber', 0),
                                                         -item.id)).id if choices else 0
                carronades = [item for item in choices if item.id in self.carronades]
                carronade = max(carronades, key=lambda item: (item.raw.get('Caliber', 0), -item.id)).id if carronades else gun
                default.append(gun)
                upper.append(carronade if group == 'DECK_1' else gun)
                full.append(carronade)
            cache[key] = dict(zip(self.CANNON_MODES, (default, upper, full)))
        return {mode: list(value) for mode, value in cache[key].items()}

    def cannon_mode(self, ship, cannons, families=()):
        return next((mode for mode, value in self.cannon_modes(ship, families).items() if value == list(cannons)), None)

    def validate(self, ship, value, policy=None):
        if not isinstance(value, dict) or set(value) != {'cannons', 'modules', 'books'}:
            raise PromodError('invalid ship fittings')
        expected = {'cannons': 0, 'modules': 0, 'books': 0}
        for kind, index, _label, choices in self.slots(ship, policy):
            expected[kind] += 1
            entries = value[kind]
            if not isinstance(entries, list) or index >= len(entries):
                raise PromodError('wrong number of fitting slots')
            template = entries[index]
            reason = policy.rejection(kind, template) if policy and kind != 'cannons' and type(template) is int and template else ''
            if reason:
                item = self.economy.templates.get(template)
                raise PromodError(f'{item.name if item else template}: {reason}')
            if type(template) is not int or template not in {0, *(item.id for item in choices)}:
                raise PromodError('equipment is incompatible with this slot')
        if any(not isinstance(value[kind], list) or len(value[kind]) != count for kind, count in expected.items()):
            raise PromodError('wrong number of fitting slots')
        for kind in ('modules', 'books'):
            conflict = upgrade_conflict(self.economy, kind, value[kind])
            if conflict:
                raise PromodError(conflict)
        return value

    def describe(self, ship, value, families=(), policy=None):
        self.validate(ship, value, policy)
        decks = self.decks(ship)
        def native_slot(kind, index):
            if kind != 'cannons':
                return index
            group = decks[index][1]
            if group == 'DECK_FRONT': return 4
            if group == 'DECK_BACK': return 5
            if group == 'DECK_CENTRAL': return 7
            # ShipHelpers.GetDeckItems reverses the regular batteries and
            # keeps the four broadside positions, bow/stern and mortar fixed.
            return int(ship.raw['Decks']) - int(group[5:])
        family = families[0] if families else None
        return dict(templateId=ship.id, values=value, cannonModes=self.cannon_modes(ship, families),
                    cannonMode=self.cannon_mode(ship, value['cannons'], families),
                    gunFamily=family, gunFamilyLabel=self.families[family]['label'] if family else None,
                    shipClass=policy.name if policy else None,
                    slots=[dict(kind=kind, index=index, label=label,
                    nativeSlot=native_slot(kind, index),
                    choices=[dict(id=item.id, name=item.name) for item in sorted(choices, key=lambda item: item.name)])
                    for kind, index, label, choices in self.slots(ship, policy)])

    def battle(self, ship, value, policy=None):
        self.validate(ship, value, policy)
        cannons = tuple((deck[1], self.economy.templates[item].raw['Template']['Template'] if item else '')
                        for deck, item in zip(self.decks(ship), value['cannons']))
        modules = tuple(item for kind in ('modules', 'books') for item in value[kind] if item)
        return modules, cannons
