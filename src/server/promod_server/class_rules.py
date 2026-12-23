"""Modules, books and officer perks by class in the 2-2-1 lineup.

The class is the hull's place in its set's rates (largest, middle, smallest),
the same place that picks its gun family. Rules only narrow the native
choices: hull slots, unique books and conflicting upgrades still apply.
Effects are read from the modifier rows the battle listener applies, so a
forbidden bonus cannot hide behind an item name or another modifier.
A kind with ``cut`` also applies the Promod cut (leaders.py) to what is left;
``anySize`` offers modules or books of every hull size (rate band) first.
"""
from __future__ import annotations

from copy import deepcopy
from dataclasses import dataclass
import json
from pathlib import Path

from .game.upgrades import full_perk_budget, perk_conflict, read_modifiers
from . import paths
from .leaders import leaders, undominated
from .model import PromodError

PLACES = ('largest', 'middle', 'smallest')
KINDS = {'modules': 1, 'books': 0}


def place(rates, rate):
    """'largest', 'middle' or 'smallest' for a rate of a set, else None."""
    return PLACES[rates.index(rate)] if rate in rates else None


@dataclass(frozen=True)
class ClassPolicy:
    """The resolved rules of one class in one set."""
    name: str
    rule: dict
    effects: object  # item id -> set of effect groups
    cut: object = None  # pool of item ids -> ids the Promod cut keeps
    perks_kept: frozenset | None = None

    @property
    def caps(self):
        return self.rule['modules']['maxSlots'], self.rule['books']['maxSlots']

    @property
    def perk_points(self):
        return self.rule['perks']['points']

    @property
    def max_perks(self):
        return self.rule['perks']['maxPerks']

    @property
    def perk_level(self):
        """The one level a level perk takes in this class (None: any); points
        then do not apply, the officer's slots are the limit."""
        return self.rule['perks'].get('level')

    def rejection(self, kind, item_id):
        """Why the class refuses this module, book or perk ('' if allowed)."""
        spec = self.rule[kind]
        if item_id in spec['deny']:
            return 'excluded for this class'
        if spec['allow'] is not None and item_id not in spec['allow']:
            return 'outside this class allowlist'
        blocked = self.effects(item_id) & set(spec['blockedEffects'])
        if blocked:
            return 'forbidden bonus for this class: ' + ', '.join(sorted(blocked))
        if kind == 'perks' and self.perks_kept is not None and item_id not in self.perks_kept:
            return ('not offered to this class: another level, no battle effect, '
                    'beyond its points or outclassed for its cost')
        return ''

    def allows(self, kind, item_id):
        return not self.rejection(kind, item_id)

    def narrow(self, kind, items):
        """The modules or books of one slot this class offers: allowed, then
        cut to the pool's leaders when the kind has ``cut``."""
        items = [item for item in items if self.allows(kind, item.id)]
        if not self.rule[kind].get('cut') or self.cut is None:
            return items
        keep = self.cut(tuple(sorted(item.id for item in items)))
        return [item for item in items if item.id in keep]

    def perk_conflict(self, economy, perks):
        if len(perks) > self.max_perks:
            return f'this class allows {self.max_perks} perks'
        for perk in perks:
            reason = self.rejection('perks', perk) if type(perk) is int else 'invalid officer perks'
            if reason:
                name = economy.templates[perk].name.removeprefix('Default ') if perk in economy.templates else perk
                return f'{name}: {reason}'
        return perk_conflict(economy, perks, 10 ** 6 if self.perk_level else self.perk_points)


class ClassRules:
    def __init__(self, economy, *, document=None, modules=None):
        self.economy = economy
        self.document = deepcopy(document) if document is not None else json.loads(paths.rule('class_rules.json').read_text())
        if self.document.get('schemaVersion') != 1:
            raise PromodError('unsupported class rules')
        self.modifiers = read_modifiers(modules)
        self._effects = {}
        self._cuts = {}
        self._check()

    def effects(self, item_id):
        if item_id not in self._effects:
            found = set()
            for _slot, attribute, absolute, percentage in self.modifiers.get(item_id, ()):
                for name, attributes in self.document['effectGroups'].items():
                    direction = attributes.get(attribute)
                    if ((direction == 'increase' and (absolute > 0 or percentage > 0))
                            or (direction == 'decrease' and (absolute < 0 or percentage < 0))):
                        found.add(name)
            self._effects[item_id] = found
        return self._effects[item_id]

    def rule(self, mode, name):
        rule = deepcopy(self.document['classes'][name])
        for kind, spec in self.document.get('sets', {}).get(mode, {}).get(name, {}).items():
            rule[kind] = dict(rule[kind], **spec)
        return rule

    def policy(self, mode, name):
        rule = self.rule(mode, name)
        policy = ClassPolicy(name, rule, self.effects, self.cut)
        perks, level = rule['perks'], rule['perks'].get('level')
        if not perks.get('cut') and not level:
            return policy
        key = ('perks', json.dumps(perks, sort_keys=True))
        if key not in self._cuts:
            pool = [perk for level_based, templates in self.economy.officer_perk_groups()
                    for index, perk in enumerate(templates)
                    if (not level or not level_based or index == min(level, len(templates)) - 1)
                    and policy.allows('perks', perk)]
            # A fixed level drops points: every perk costs one officer slot.
            cost = {perk: 0 if level else self.economy.officer_perk_points_spent([perk])  # levels are cumulative
                    for perk in pool}
            self._cuts[key] = frozenset(undominated(pool, self.modifiers, cost, perks['points'])
                                        if perks.get('cut') else pool)
        return ClassPolicy(name, rule, self.effects, self.cut, self._cuts[key])

    def cut(self, ids):
        """Leaders of one module or book pool (cached; pools repeat across hulls)."""
        if ids not in self._cuts:
            self._cuts[ids] = frozenset(leaders(ids, self.modifiers)['keep'])
        return self._cuts[ids]

    def _check(self):
        groups = self.document['effectGroups']
        for group in groups.values():
            if not group or any(direction not in ('increase', 'decrease') for direction in group.values()):
                raise PromodError('invalid class-rule effect direction')
        if set(self.document['classes']) != set(PLACES):
            raise PromodError('class rules need largest, middle and smallest')
        for mode, classes in self.document.get('sets', {}).items():
            if not set(classes) <= set(PLACES) or any(not set(kinds) <= {*KINDS, 'perks'}
                                                      for kinds in classes.values()):
                raise PromodError(f'{mode}: unknown class or kind in class rules')
        perks = {perk for _level, templates in self.economy.officer_perk_groups() for perk in templates}
        for mode in (None, *self.document.get('sets', {})):
            for name in PLACES:
                rule = self.rule(mode, name)
                for kind in (*KINDS, 'perks'):
                    spec = rule[kind]
                    if not set(spec['blockedEffects']) <= groups.keys():
                        raise PromodError('unknown blocked effect in class rules')
                    if type(spec.get('cut', False)) is not bool or type(spec.get('anySize', False)) is not bool:
                        raise PromodError('class rules: cut and anySize are true or false')
                    if kind == 'perks' and spec.get('level') is not None and (
                            type(spec['level']) is not int or not 1 <= spec['level'] <= 5):
                        raise PromodError('class rules: perk level is 1-5')
                    for ids in (spec['allow'], spec['deny']):
                        if ids is None:
                            continue
                        if not isinstance(ids, list) or len(ids) != len(set(ids)):
                            raise PromodError('invalid class-rule item list')
                        for item_id in ids:
                            item = self.economy.templates.get(item_id)
                            ok = (item_id in perks if kind == 'perks' else
                                  item is not None and item.template_class == 'ModuleTemplate'
                                  and int(item.raw.get('ModuleType', -1)) == KINDS[kind])
                            if type(item_id) is not int or not ok:
                                raise PromodError(f'class rules: {item_id} is not a {kind[:-1]}')
                if (type(rule['modules']['maxSlots']) is not int or not 0 <= rule['modules']['maxSlots'] <= 3
                        or type(rule['books']['maxSlots']) is not int or not 0 <= rule['books']['maxSlots'] <= 5):
                    raise PromodError('class rules: slot caps are 0-3 modules and 0-5 books')
                if (type(rule['perks']['points']) is not int
                        or not 0 <= rule['perks']['points'] <= full_perk_budget(self.economy)
                        or type(rule['perks']['maxPerks']) is not int
                        or not 0 <= rule['perks']['maxPerks'] <= self.economy.officer_max_slots):
                    raise PromodError('class rules: perk points or slots beyond a full captain')
