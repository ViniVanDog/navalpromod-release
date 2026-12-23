"""The Promod cut: fewer, stronger choices for modules, books and perks.

Modules and books (``leaders``): in each legal pool an item stays only if it
has the best value of at least one battle modifier. A modifier is one
(slot, attribute, absolute|percent) dimension; group slots are split the way
the client's ``SlotIdSplitter`` and the battle listener split them, so
MODULE_BASE_HP on ARMOR_ALL_SIDES counts on the bow, both sides and the
stern and competes with an item that reinforces only one of them. When
items tie for the best, the one with worse penalties goes (no worse anywhere,
better somewhere), as does one the other beats or equals everywhere.

Officer perks (``undominated``): perks cost points, so a lower level is not
outclassed by a higher one. A perk goes when nothing it does acts in our
battles, when it costs more than the class's points, or when another perk
costs no more and is at least as good everywhere.

Effects with no battle meaning here (boarding, which our battles do not
have; open-world and economy perks) count for nothing. An effect whose
direction depends on use (fire, braking) has two extremes: the most and the
least both stay, and neither counts as a penalty. Unknown effects keep their
item for review.
"""
from __future__ import annotations

from collections import defaultdict
from decimal import Decimal

# Naval.Model.Design.SlotIdSplitter (server/battle/ship_attributes.cpp split_slot).
_DECKS = [f'DECK_{n}_{side}' for side in ('LEFT', 'RIGHT') for n in range(1, 5)]
SPLIT = {
    'ARMOR_ALL_SIDES': ('ARMOR_FRONT', 'ARMOR_LEFT', 'ARMOR_RIGHT', 'ARMOR_BACK'),
    **{f'DECK_{n}': (f'DECK_{n}_LEFT', f'DECK_{n}_RIGHT') for n in range(1, 5)},
    'DECK_ALL': (*_DECKS, 'DECK_FRONT', 'DECK_2_FRONT', 'DECK_3_FRONT', 'DECK_4_FRONT',
                 'DECK_BACK', 'DECK_2_BACK', 'DECK_3_BACK', 'DECK_4_BACK', 'DECK_CENTRAL'),
}

# Direction of the exported bonus, not of a weighted aggregate score.
INCREASE = '''ARMOR_THICKNESS CANNON_BASIC_DAMAGE CANNON_BASIC_PENETRATION
CANNON_DISPERSION_REDUCTION_SPEED CANNON_MAX_ANGLE CANNON_MIN_ANGLE
CREW_DAMAGE_RECEIVED_DECREASE_PERCENT CREW_TRANSFER_SPEED
FIREZONE_HORIZONTAL_ROTATION_SPEED FIREZONE_MAX_HORIZONTAL_ANGLE FIRE_DECREASE_RATE
HOLE_DECREASE_RATE MAST_BOTTOM_SECTION_HP MAST_MIDDLE_SECTION_HP MAST_TOP_SECTION_HP
MAST_PHYSICS_JIB_SAIL_FORCE_BONUS MAST_PHYSICS_MAIN_SAIL_FORCE_BONUS
MAST_PHYSICS_SPANKER_SAIL_FORCE_BONUS MAST_THICKNESS MODULE_BASE_HP RAM_DECREASE_RATE
REPAIR_PERCENT RHEA_TURN_SPEED SAIL_DECREASING_SPEED SHIP_ACCELERATION_MODIFIER
SHIP_MAX_SPEED SHIP_PHYSICS_ACC_COEF SHIP_TURNING_SPEED SHIP_TURNING_SPEED_RHEAS
WATER_PUMP_BAILING PERK_PUMP_WATER_BAILING_MODIFIER PERK_START_ALL_GUNS_LOADED'''.split()
DECREASE = '''CANNON_CREW_REQUIRED CANNON_DISPERSION_PER100M CANNON_DISPERSION_VERTICAL_PER100M
CANNON_RELOAD_TIME REPAIR_MODULE_TIME RUDDER_HALFTURN_TIME SAILING_CREW_REQUIRED
SHIP_MAX_ROLL_ANGLE SHIP_REPAIR_ARMOR_CREW_REQUIREMENT SHIP_REPAIR_SAIL_CREW_REQUIREMENT
SHIP_STRUCTURE_LEAKS_PER_SECOND MAST_DAMAGE_MODIFIER PERK_SAIL_DAMAGE_MODIFIER
PERK_HEEL_DEGREES_MODIFIER PERK_EMERGENCY_REPAIR_COOLDOWN_MODIFIER
PERK_MORTAR_RELOAD_TIME_MODIFIER PERK_MORTAR_DISPERSION_MODIFIER
PERK_CARRONADE_DISPERSION_MODIFIER PERK_REPAIR_REDUCE_TIMER_ARMOR
PERK_REPAIR_REDUCE_TIMER_SAILS PERK_REPAIR_REDUCE_TIMER_CREW'''.split()
DIRECTIONS = {**dict.fromkeys(INCREASE, 1), **dict.fromkeys(DECREASE, -1)}
CONTEXTUAL = {
    'FIRE_PROBABILITY': 'own fire risk versus deliberate fireship use',
    'FIRE_INCREASE_RATE': 'fire survival versus deliberate fireship use',
    'POWDER_RADIUS': 'blast radius helps a fireship and threatens nearby allies',
    'SHIP_DECELERATION_MODIFIER': 'braking versus retaining speed',
    'SHIP_PHYSICS_DEC_COEF': 'braking versus retaining speed',
}
# No boarding in our battles; open-world effects; and every PERK_ attribute
# not listed above (the battle listener reads only those).
INERT_PREFIXES = ('AXES_', 'BARRICADES_', 'BOARDING_', 'DECK_GUNS_', 'GRENADES_', 'GROG_', 'HANDBOOK_', 'LADDERS_',
                  'MARINES_', 'MUSKETS_', 'PREPARATION_BONUS', 'SHIP_BOARDING_', 'PERK_')
INERT_SUFFIXES = ('_OW',)


def inert(attribute, directions=DIRECTIONS):
    return attribute not in directions and (attribute.startswith(INERT_PREFIXES)
                                            or attribute.endswith(INERT_SUFFIXES))


def vectors(ids, modifiers, directions=DIRECTIONS):
    """Signed advantage per dimension of each item (positive = better) and
    the items held for review with their reasons."""
    result, held = {}, {}
    for item in sorted(set(ids)):
        vector = defaultdict(Decimal)
        reasons = set()
        for slot, attribute, absolute, percent in modifiers.get(item, ()):
            if (not absolute and not percent) or inert(attribute, directions):
                continue
            if attribute not in directions and attribute not in CONTEXTUAL:
                reasons.add(attribute + ': unclassified effect')
                continue
            for part in SPLIT.get(slot, (slot,)):
                for unit, value in (('absolute', absolute), ('percent', percent)):
                    if not value:
                        continue
                    if attribute in CONTEXTUAL:
                        vector[(part, attribute, unit, 'most')] += Decimal(str(value))
                        vector[(part, attribute, unit, 'least')] -= Decimal(str(value))
                    else:
                        vector[(part, attribute, unit)] += Decimal(str(value)) * directions[attribute]
        result[item] = {key: value for key, value in vector.items() if value}
        if reasons:
            held[item] = sorted(reasons)
    return result, held


def _penalties(vector):
    return {key: value for key, value in vector.items() if value < 0 and len(key) == 3}


def _compare(a, b, extra=()):
    """(no worse everywhere, better somewhere) for vector ``a`` against ``b``;
    ``extra`` adds (a, b) value pairs such as negated costs."""
    pairs = [(a.get(k, Decimal(0)), b.get(k, Decimal(0))) for k in a.keys() | b.keys()] + list(extra)
    return all(x >= y for x, y in pairs), any(x > y for x, y in pairs)


def _outclassed(item, other, vecs, extra=()):
    """``other`` is at least as good everywhere and better somewhere; with
    identical effects the lower id stays."""
    no_worse, better = _compare(vecs[other], vecs[item], extra)
    return no_worse and (better or other < item)


def leaders(ids, modifiers, directions=DIRECTIONS):
    """Modules/books cut. Returns dict(keep, wins, held, removed, best)."""
    vecs, held = vectors(ids, modifiers, directions)
    best = {}
    for vector in vecs.values():
        for key, value in vector.items():
            if value > best.get(key, Decimal(0)):
                best[key] = value
    groups = {key: [i for i, v in vecs.items() if v.get(key) == value] for key, value in best.items()}
    for key, group in groups.items():
        def out(item):
            for other in group:
                if other == item or other in held or item in held:
                    continue
                # Tied for the best: the worse penalties go, whatever else
                # either item does (it may still lead another modifier).
                no_worse, better = _compare(_penalties(vecs[other]), _penalties(vecs[item]))
                if (no_worse and better) or _outclassed(item, other, vecs):
                    return True
            return False
        groups[key] = [item for item in group if not out(item)]
    keep = sorted(set(held) | {i for group in groups.values() for i in group})
    wins = {i: sorted(k for k, group in groups.items() if i in group) for i in keep}
    removed = {i: {k: dict(value=v, best=best[k], by=groups[k]) for k, v in vec.items() if v > 0}
               for i, vec in vecs.items() if i not in keep}
    return dict(keep=keep, wins=wins, held=held, removed=removed, best=best)


def undominated(ids, modifiers, cost, budget):
    """Officer perks cut: affordable, effective and not outclassed for the price."""
    vecs, held = vectors(ids, modifiers)
    pool = [i for i in vecs if (vecs[i] or i in held) and cost[i] <= budget]
    keep = []
    for item in pool:
        if item in held:
            keep.append(item)
            continue
        if not any(other != item and other not in held and
                   _outclassed(item, other, vecs, [(-Decimal(cost[other]), -Decimal(cost[item]))])
                   for other in pool):
            keep.append(item)
    return sorted(keep)
