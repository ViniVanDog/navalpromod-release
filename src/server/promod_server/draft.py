"""Pure, offline 2/2/1 draft feasibility; not connected to the live service."""
from __future__ import annotations

from collections import Counter
from copy import deepcopy
from dataclasses import dataclass
from decimal import Decimal, InvalidOperation
from itertools import combinations, product

from .model import PromodError


def br_value(value):
    """Use catalogue decimals exactly, without binary float tolerances."""
    try:
        result = Decimal(str(value))
    except (InvalidOperation, ValueError):
        raise PromodError('invalid BR') from None
    if not result.is_finite() or result <= 0:
        raise PromodError('BR must be finite and positive')
    return result


@dataclass(frozen=True)
class DraftResult:
    feasible: bool
    reason: str
    witnesses: tuple[tuple[str, ...], ...] = ()


class DraftValidator:
    """Index legal final teams, then intersect them for bans and partial picks.

    Hulls are exclusive within each team, not across teams. Consequently each
    team's remaining completion can be checked independently after shared bans.
    Input is preset IDs only: clients cannot override BR, rates or eligibility.
    """

    def __init__(self, profile, mode='at-or-below'):
        if mode not in ('at-or-below', 'exact'):
            raise PromodError('unknown BR mode')
        self.profile = deepcopy(profile)
        self.mode = mode
        self.cap = br_value(profile['teamCap'])
        # The least a team may total: brSpread under the cap; the cap itself when exact.
        self.floor = (self.cap if mode == 'exact' else Decimal(0) if 'brSpread' not in profile
                      else max(Decimal(0), self.cap - br_value(profile['brSpread'])))
        self.quotas = {str(r): n for r, n in sorted(profile['slotsByRate'].items(), key=lambda item: int(item[0]))}
        if (list(self.quotas.values()) != [2, 2, 1]
                or any(type(n) is not int for n in self.quotas.values())):
            raise PromodError('draft requires ordered 2/2/1 quotas')
        self.ships = {}
        groups = []
        for rate, count in self.quotas.items():
            pool = sorted(self.profile['pools'][rate], key=lambda s: s['preset'])
            for ship in pool:
                if ship['preset'] in self.ships or str(ship['rate']) != rate:
                    raise PromodError('duplicate preset or inconsistent rate in pool')
                br_value(ship['br'])
                self.ships[ship['preset']] = ship
            groups.append(list(combinations([s['preset'] for s in pool], count)))
        self.lineups = []
        self.totals = []
        # Each bit identifies one final team; per-hull bitsets make queries cheap.
        self.containing = dict.fromkeys(self.ships, 0)
        for selection in product(*groups):
            team = tuple(p for group in selection for p in group)
            total = sum((br_value(self.ships[p]['br']) for p in team), Decimal(0))
            if not self.floor <= total <= self.cap:
                continue
            bit = 1 << len(self.lineups)
            self.lineups.append(team)
            self.totals.append(total)
            for preset in team:
                self.containing[preset] |= bit
        self.all_teams = (1 << len(self.lineups)) - 1

    def _ids(self, values):
        result = tuple(values)
        if any(not isinstance(p, str) or p not in self.ships for p in result):
            raise PromodError('unknown or ineligible hull ID')
        return result

    def _remaining(self, picks, bans):
        if len(picks) != len(set(picks)):
            raise PromodError('duplicate hull within team')
        if set(picks) & set(bans):
            raise PromodError('picked hull is banned')
        counts = Counter(str(self.ships[p]['rate']) for p in picks)
        if any(counts[r] > n for r, n in self.quotas.items()):
            raise PromodError('rate quota already filled')
        remaining = self.all_teams
        for preset in bans:
            remaining &= ~self.containing[preset]
        for preset in picks:
            remaining &= self.containing[preset]
        return remaining

    def _state(self, picks, bans):
        if len(picks) != 2:
            raise PromodError('two teams required')
        bans = self._ids(bans)
        if len(set(bans)) > 12:  # up to six blind rounds per team (draft_rules sets.<mode>.bans)
            raise PromodError('at most twelve shared hull bans')
        return tuple(self._remaining(self._ids(team), bans) for team in picks)

    def completion(self, picks=((), ()), bans=()):
        remaining = self._state(picks, bans)
        for team, bits in enumerate(remaining):
            if not bits:
                return DraftResult(False, f'team {team}: no 2/2/1 completion {self.mode} BR cap {self.cap}')
        return DraftResult(True, '', tuple(self.lineups[(bits & -bits).bit_length() - 1]
                                           for bits in remaining))

    def legal_picks(self, team, picks=((), ()), bans=()):
        if type(team) is not int or team not in (0, 1):
            raise PromodError('invalid team')
        remaining = self._state(picks, bans)
        if not all(remaining):
            return ()
        used = set(picks[team])
        return tuple(p for p in sorted(self.ships)
                     if p not in used and remaining[team] & self.containing[p])

    def validate_bans(self, nominations, picks=((), ())):
        if len(nominations) != 2:
            raise PromodError('one ban nomination per team required')
        return self.completion(picks, nominations)

    def validate_team(self, picks, bans=(), *, lineup=None, guns=None):
        """Validate a complete team, optionally checking actual native fittings.

        Supplied lineup BR is ignored; only canonical pool BR is authoritative.
        Native fittings require both lineup and guns, keeping synthetic tests pure.
        """
        picks = self._ids(picks)
        bans = self._ids(bans)
        if len(picks) != 5:
            raise PromodError('team needs five ships')
        if not self._state((picks, ()), bans)[0]:
            raise PromodError(f'no completed team {self.mode} BR cap {self.cap}')
        if (lineup is None) != (guns is None):
            raise PromodError('supply both lineup and native gun validator')
        if lineup is not None:
            if len(lineup) != 5 or Counter(s['preset'] for s in lineup) != Counter(picks):
                raise PromodError('fittings do not match picked hulls')
            for slot in lineup:
                ship = self.ships[slot['preset']]
                if slot['rate'] != ship['rate']:
                    raise PromodError('ship rate does not match native catalogue')
                guns.validate(guns.fittings.economy.templates[ship['templateId']],
                              slot['fittings'], self.profile['gunFamilyByRate'][str(ship['rate'])],
                              alternatives=self.profile['optionalDeckFamilies'])
        return sum((br_value(self.ships[p]['br']) for p in picks), Decimal(0))
