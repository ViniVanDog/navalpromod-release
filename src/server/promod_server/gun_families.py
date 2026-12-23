"""Exact gun-family rules, reusable by the planner and future Promod admission.

The default service does not opt into these draft rules. Existing native mount
limits always apply; no item stats or ship compatibility are changed here.
"""
from __future__ import annotations

import json
from pathlib import Path

from .fittings import Fittings
from .model import PromodError
from . import paths



class GunFamilies:
    def __init__(self, fittings=None, source=None):
        self.fittings = fittings or Fittings()
        document = json.loads((source or paths.rule('gun_families.json')).read_text())
        if document.get('schemaVersion') != 1:
            raise PromodError('unsupported gun-family catalogue')
        self.families = document['families']
        self.by_id = {}
        for family, spec in self.families.items():
            for template_id in spec['templateIds']:
                item = self.fittings.economy.templates.get(template_id)
                if (template_id in self.by_id or item is None or item.template_class != 'CannonTemplate'
                        or template_id in self.fittings.economy.elite_cannon_aliases
                        or item.raw.get('NotUsed') or item.raw.get('Hided')):
                    raise PromodError('invalid, unavailable or duplicate gun-family item')
                self.by_id[template_id] = family

    @staticmethod
    def broadside(deck):
        return deck[1].startswith('DECK_') and deck[1][5:].isdigit()

    def allowed_families(self, family, alternatives):
        allowed = {family, *alternatives}
        if not allowed <= self.families.keys():
            raise PromodError('unknown gun family')
        if set(alternatives) - {'carronade', 'obusier'}:
            raise PromodError('only carronades and obusiers can be optional deck families')
        return allowed

    def choices(self, ship, family, *, alternatives=()):
        allowed = self.allowed_families(family, alternatives)
        return [(deck, [item for item in self.fittings.cannons(deck[3], deck[4])
                        if self.by_id.get(item.id) in allowed])
                for deck in self.fittings.decks(ship)]

    def default(self, ship, family, *, alternatives=()):
        """Prefer the rate's gun; alternatives fill otherwise incompatible decks.

        Short guns are never chosen ahead of a compatible primary family.
        The captain can replace any compatible deck, including all broadsides.
        Unsupported chasers and mortar slots remain empty.
        """
        choices = self.choices(ship, family, alternatives=alternatives)
        if not any(self.broadside(deck) for deck, items in choices):
            raise PromodError('ship has no broadside batteries')
        if any(self.broadside(deck) and not items for deck, items in choices):
            raise PromodError(f'{ship.name} cannot fit the allowed families on every broadside deck')
        value = {'cannons': [], 'modules': [], 'books': []}
        for deck, items in choices:
            primary = [item for item in items if self.by_id.get(item.id) == family]
            pick = primary or items
            item = max(pick, key=lambda item: (item.raw.get('Caliber', 0), -item.id)) if pick else None
            value['cannons'].append(item.id if item else 0)
        value['modules'] = [0] * min(self.fittings.MODULE_SLOTS, int(ship.raw.get('PersistentModulesCount', 0)))
        value['books'] = [0] * min(self.fittings.BOOK_SLOTS, int(ship.raw.get('UpgradeModulesCount', 0)))
        self.validate(ship, value, family, alternatives=alternatives)
        return value

    def validate(self, ship, value, family, *, alternatives=()):
        allowed = self.allowed_families(family, alternatives)
        # Also rejects aliases, wrong slots/calibres and incompatible modules.
        self.fittings.validate(ship, value)
        decks = self.fittings.decks(ship)
        if not any(self.broadside(deck) for deck in decks):
            raise PromodError('ship has no broadside batteries')
        for deck, template_id in zip(decks, value['cannons']):
            if template_id and self.by_id.get(template_id) not in allowed:
                raise PromodError(f'every fitted gun must be {family} or an optional short-gun family')
            if self.broadside(deck) and not template_id:
                raise PromodError('every broadside deck must be armed with an allowed gun family')
        return value
