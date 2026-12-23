"""Round pick/ban for the live Promod service, on top of the offline validator.

Each round drafts one battle set (line, frigates or coastal) from
``content/promod/draft_rules.json``: one shared ban per team, then ten picks in
five picks per team. A banner is drawn by lot among each team's seated humans.
The two teams then pick at the same time, each on its own (cross-team mirrors
make them independent; only the bans are shared): each human picks the ship
he will sail, in an order drawn by lot per team, within the BR his team has
left; the team's remaining picks, a human who left and a
turn that times out are played by the AI (a timed-out human sails the AI's
pick). A captain seated after the picks claims a free drafted hull in the
loadout, one at a time in drawn order; unclaimed hulls go to captains
who claimed nothing, or stay out of the battle.

The AI policy (random feasible ban, highest-BR legal pick) is a placeholder.
"""
from __future__ import annotations

from decimal import Decimal
import json
import math
from pathlib import Path
import xml.etree.ElementTree as ET

from .rng import Rng
from .draft import DraftValidator, br_value
from . import paths
from .model import PromodError

PHASES = ('bans', 'picks', 'loadout', 'done')


def excluded_presets(rules, name):
    """The presets this set's draft leaves out: every set's and its own."""
    return {*rules['excludedPresets'], *rules['sets'][name].get('excludedPresets', ())}


def load_rules(path=None):
    rules = json.loads((path or paths.rule('draft_rules.json')).read_text())
    if rules.get('schemaVersion') != 1 or rules.get('sharedBansPerTeam') != 1 or not rules.get('distinctBans'):
        raise PromodError('unsupported Promod draft rules')
    order = rules['pickOrder']
    if sorted(order) != [0] * 5 + [1] * 5:
        raise PromodError('pick order needs five picks per team')
    if not rules['modeCycle'] or set(rules['modeCycle']) - set(rules['sets']):
        raise PromodError('mode cycle names an unknown battle set')
    for name, spec in rules['sets'].items():
        rates = spec['rates']
        if (len(rates) != 3 or rates != sorted(set(rates))
                or any(type(r) is not int or not 1 <= r <= 7 for r in rates)
                or spec['mode'] not in ('at-or-below', 'exact')):
            raise PromodError(f'{name}: three ascending rates and a BR mode required')
        br_value(spec['teamCap'])
        if 'brSpread' in spec:
            br_value(spec['brSpread'])
        excluded = spec.get('excludedPresets', [])
        if not isinstance(excluded, list) or not all(isinstance(p, str) for p in excluded):
            raise PromodError(f'{name}: excludedPresets must list presets')
        bans = spec.get('bans')
        if bans is not None and (type(bans.get('perTeam')) is not int or not 0 <= bans['perTeam'] <= 6
                                 or set(bans.get('classes', ())) - {'largest', 'middle', 'smallest'}):
            raise PromodError(f'{name}: bans need 0-6 per team and known classes')
    guns = rules.get('gunFamilies')
    if guns is not None and (len(guns.get('byRate', ())) != 3
                             or not all(isinstance(f, str) for f in (*guns['byRate'], guns.get('fallback', '')))):
        raise PromodError('gunFamilies needs one family per rate position and a fallback')
    if (set(rules['phaseSeconds']) != {'bans', 'pick', 'claim', 'loadout'}
            or any(type(v) not in (int, float) or v <= 0 for v in rules['phaseSeconds'].values())):
        raise PromodError('phase timers must be positive')
    return rules


def complete_preset(preset, database=None):
    """The native preset and every ship/module design it names exist, in
    whatever letter case (the Pandora's names her rudder and sails in another)."""
    database = database or paths.game('Database')
    path = database / 'DesignModel' / 'Presets' / f'{preset}.xml'
    if not path.is_file():
        return False
    root = ET.parse(path).getroot()
    designs = [database / 'DesignModel' / 'Ships' / f"{root.attrib['Template']}.xml"]
    designs.extend(database / 'DesignModel' / 'Modules' / f"{v.attrib['Template']}.xml"
                   for v in root.findall('Modules/Pair/Value') if v.get('Template'))
    missing = [p for p in designs if not p.is_file()]
    return all(any(f.name.lower() == p.name.lower() and f.is_file() for f in p.parent.iterdir()) for p in missing)


def set_validator(rules, name, hulls):
    """A validator over `hulls` (dicts with preset/name/rate/br/templateId)."""
    spec = rules['sets'][name]
    pools = {str(rate): [] for rate in spec['rates']}
    excluded = excluded_presets(rules, name)
    for hull in hulls:
        if str(hull['rate']) in pools and hull['preset'] not in excluded:
            pools[str(hull['rate'])].append(dict(hull))
    profile = dict(teamCap=spec['teamCap'], pools=pools,
                   slotsByRate={str(r): n for r, n in zip(spec['rates'], (2, 2, 1))})
    if 'brSpread' in spec:
        profile['brSpread'] = spec['brSpread']
    if any(len(pools[r]) < n for r, n in profile['slotsByRate'].items()):
        raise PromodError(f'{name}: not enough hulls for 2/2/1')
    validator = DraftValidator(profile, spec['mode'])
    if not validator.lineups:
        raise PromodError(f'{name}: no legal team {spec["mode"]} {spec["teamCap"]} BR')
    return validator


def ban_preview(validator, nominations, prior=()):
    """Collateral exclusions of two nominations against the pool left by
    ``prior`` (earlier ban rounds)."""
    prior = tuple(prior)
    baseline = set(validator.legal_picks(0, bans=prior))
    individual = []
    for hull in nominations:
        result = validator.completion(bans=prior + ((hull,) if hull else ()))
        allowed = set(validator.legal_picks(0, bans=prior + ((hull,) if hull else ())))
        individual.append(dict(hull=hull, feasible=result.feasible,
            indirectlyUnavailable=sorted(baseline - allowed - {hull}) if result.feasible else []))
    bans = prior + tuple(h for h in nominations if h)
    result = validator.completion(bans=bans)
    distinct = not (all(nominations) and nominations[0] == nominations[1])
    allowed = set(validator.legal_picks(0, bans=bans))
    rule = 'exactly' if validator.mode == 'exact' else 'at or below'
    return dict(ready=all(nominations), feasible=result.feasible and distinct,
        reason='Choose two different hulls: each team must use a distinct shared ban.' if not distinct else
               '' if result.feasible else f'Both teams need five ships in 2/2/1 {rule} {validator.cap} BR; these bans leave no legal completion.',
        startingCompletions=sum(not set(prior).intersection(team) for team in validator.lineups),
        remainingCompletions=sum(not set(bans).intersection(team) for team in validator.lineups),
        individual=individual,
        baselineUnavailable=sorted(set(validator.ships) - baseline),
        combinedUnavailable=sorted(baseline - allowed - set(bans)) if result.feasible else [])


class RoundDraft:
    """One round's bans, picks and hull claims. Time is supplied by the caller."""

    def __init__(self, validator, rules, seats, *, seed, now, mode=None):
        self.validator = validator
        self.team_size = sum(validator.quotas.values())
        self.pick_deadline = [0.0, 0.0]
        # Bans: the set's own rule (sets.<mode>.bans) or banPool. Each team
        # bans `perTeam` hulls, one per round, both teams blind and at once,
        # so neither gets more or the last word. Only the
        # given classes (largest/middle/smallest of the 2-2-1) and, of those,
        # the top `upperShare` by BR, or the top `topCount` hulls (the draft
        # grid's first rows), can be banned (ties at the cut included): a ban
        # on a cheap hull changes nothing.
        rule = rules['sets'][mode].get('bans') if mode else None
        if rule is None:
            rule = dict(rules.get('banPool', {}), perTeam=rules['sharedBansPerTeam'])
        self.ban_rounds = rule['perTeam']
        self.ban_round = 0
        rates = sorted({ship['rate'] for ship in validator.ships.values()})  # largest class first
        classes = set(rule.get('classes', ('largest', 'middle', 'smallest')))
        pool = {p: ship for p, ship in validator.ships.items()
                if ('largest', 'middle', 'smallest')[min(rates.index(ship['rate']), 2)] in classes}
        values = sorted((br_value(ship['br']) for ship in pool.values()), reverse=True)
        count = rule['topCount'] if 'topCount' in rule else math.ceil(len(values) * rule.get('upperShare', 1))
        cut = values[min(len(values), max(1, count)) - 1]
        self.bannable = {p for p, ship in pool.items() if br_value(ship['br']) >= cut}
        self.seconds = rules['phaseSeconds']
        self.rng = Rng(str(seed))  # rng.py: the C++ lobby draws the same
        members = [sorted(a for a, t in seats.items() if t == team) for team in (0, 1)]
        # A team's ban rounds go round its captains in a drawn order.
        self.ban_order = [self.rng.shuffled(m) for m in members]
        self.banner = [order[0] if order else None for order in self.ban_order]
        # Each human picks his own ship: the team's first turns, in drawn order.
        self.pick_order = [self.rng.shuffled(m) for m in members]
        self.nominations = [None, None]  # None pending, '' no ban possible
        self.bans = ()
        self.picks = ([], [])
        self.by_ai = dict(bans=[False, False], picks=([], []))
        self.claims = {}  # account -> (team, preset)
        # Loadout: each team's captains claim in an order drawn by lot, so the
        # biggest hull does not go to whoever clicks first.
        self.claim_order = None  # [[account, ...], [account, ...]]
        self.claimant = [None, None]
        self.claim_deadline = [0.0, 0.0]
        self.fitting = False  # every claim made; captains fit and get ready
        self.ready = set()
        self.phase = 'bans'
        self.deadline = now + self.seconds['bans']
        if not self.ban_rounds:  # a set without bans starts with the picks
            self.phase = 'picks'
            self.pick_deadline = [now + self.seconds['pick']] * 2

    # -- turn order ---------------------------------------------------
    def picking(self, team):
        return self.phase == 'picks' and team is not None and len(self.picks[team]) < self.team_size

    def seconds_left(self, now, team=None):
        if self.phase == 'picks':
            teams = [t for t in (0, 1) if self.picking(t) and (team is None or t == team)]
            return max([0] + [self.pick_deadline[t] - now for t in teams])
        if self.phase == 'loadout' and not self.fitting:
            waiting = [self.claim_deadline[t] for t in (0, 1) if self.claimant[t] is not None]
            return max(0, min(waiting) - now) if waiting else 0
        return 0 if self.phase == 'done' else max(0, self.deadline - now)

    # -- bans ---------------------------------------------------------
    def _ban_feasible(self, team, hull, blind=True):
        # Bans are blind: a captain's options never depend on the other team's
        # pending nomination (only the AI, on the server, sees it).
        other = None if blind else self.nominations[1 - team]
        if hull in self.bans or (other and hull == other):
            return False
        return self.validator.completion(bans=self.bans + tuple(h for h in (other, hull) if h)).feasible

    def ban_options(self, team, blind=True):
        return [h for h in sorted(self.bannable) if self._ban_feasible(team, h, blind)]

    def ai_ban(self, team):
        """A random hull it may ban (the pool already leaves the weak out)."""
        options = self.ban_options(team, blind=False)
        return self.rng.choice(options) if options else ''

    def _settle_bans(self):
        """Both nominations were blind: the same hull is banned once, and two
        that each leave a legal draft but not together keep one, drawn."""
        first, second = self.nominations
        if first and second and first != second and \
                not self.validator.completion(bans=self.bans + (first, second)).feasible:
            self.nominations[self.rng.below(2)] = ''
        for hull in self.nominations:
            if hull and hull not in self.bans:
                self.bans += (hull,)

    def nominate(self, team, account, hull, now):
        if self.phase != 'bans':
            raise PromodError('the ban phase is over')
        if self.banner[team] != account:
            raise PromodError('only the drawn captain bans for this team')
        if self.nominations[team] is not None:
            raise PromodError('this team already chose its ban')
        if hull not in self.validator.ships:
            raise PromodError('that ship is outside this battle set')
        if hull not in self.bannable:
            raise PromodError('that ship cannot be banned in this set')
        if not self._ban_feasible(team, hull):
            raise PromodError('that ban leaves no legal team, or repeats a ban')
        self.nominations[team] = hull
        self.tick(now)

    # -- picks --------------------------------------------------------
    def legal(self, team):
        return self.validator.legal_picks(team, tuple(map(tuple, self.picks)), self.bans)

    def picker(self, team):
        """The human whose ship the team's next pick is, or None for the AI."""
        order, done = self.pick_order[team], len(self.picks[team])
        return order[done] if done < len(order) else None

    def ai_pick(self, team):
        legal = list(self.legal(team))
        if not legal:
            raise PromodError(f'team {team} has no legal pick left')
        self.rng.shuffle(legal)
        return max(legal, key=lambda p: br_value(self.validator.ships[p]['br']))

    def pick(self, team, account, hull, now):
        if not self.picking(team):
            raise PromodError('your team is not picking now')
        if self.picker(team) != account:
            raise PromodError('wait for your turn: each captain picks his own ship in the drawn order')
        if hull not in self.legal(team):
            raise PromodError('that ship cannot be picked now')
        self._pick(team, hull, now, ai=False, captain=account)
        self.tick(now)

    def _pick(self, team, hull, now, *, ai, captain=None):
        if captain is not None:
            self.claims[captain] = (team, hull)  # the picker sails what he picked
        self.picks[team].append(hull)
        self.by_ai['picks'][team].append(ai)
        self.pick_deadline[team] = now + self.seconds['pick']

    # -- loadout ------------------------------------------------------
    def claim(self, team, account, hull, now):
        if self.phase != 'loadout':
            raise PromodError('hulls are claimed after the picks')
        if self.claimant[team] != account:
            raise PromodError('wait for your turn in the drawn order' if account not in self.claims
                              else 'you already chose your ship')
        if hull not in self.picks[team]:
            raise PromodError('claim a ship your team drafted')
        if any(claim == (team, hull) for claim in self.claims.values()):
            raise PromodError('a teammate already claimed that ship')
        self._claim(team, account, hull, now)

    def _claim(self, team, account, hull, now):
        self.claims[account] = (team, hull)
        self.claimant[team] = None
        self.claim_deadline[team] = now + self.seconds['claim']

    def free_hulls(self, team):
        taken = {p for t, p in self.claims.values() if t == team}
        return [p for p in self.picks[team] if p not in taken]

    def _claims(self, now, present):
        """Draw the order once, add late arrivals at the end, give each team's
        next captain his turn and hand a timed-out one the first free hull."""
        if self.claim_order is None:
            self.claim_order = []
            for team in (0, 1):
                captains = sorted(a for a, t in present.items() if t == team)
                self.rng.shuffle(captains)
                self.claim_order.append(captains)
                self.claim_deadline[team] = now + self.seconds['claim']
        for team in (0, 1):
            order = self.claim_order[team]
            order.extend(sorted(a for a, t in present.items() if t == team and a not in order))
            while True:
                pending = [a for a in order if present.get(a) == team and a not in self.claims]
                free = self.free_hulls(team)
                if not pending or not free:
                    self.claimant[team] = None
                    break
                if self.claimant[team] != pending[0]:
                    if self.claimant[team] is not None:  # he left: the next one starts afresh
                        self.claim_deadline[team] = now + self.seconds['claim']
                    self.claimant[team] = pending[0]
                if now < self.claim_deadline[team]:
                    break
                self._claim(team, pending[0], free[0], now)
        if self.claimant == [None, None] and not self.fitting:
            self.fitting = True
            self.deadline = now + self.seconds['loadout']

    def release(self, account):
        """A captain who changes team or leaves gives his hull back."""
        self.claims.pop(account, None)
        self.ready.discard(account)
        if self.claim_order is not None:
            for order in self.claim_order:
                if account in order:
                    order.remove(account)

    def mark_ready(self, account):
        if self.phase != 'loadout':
            raise PromodError('ready is for the loadout phase')
        self.ready.add(account)

    # -- clock --------------------------------------------------------
    def tick(self, now, present=None):
        """Take every action the AI owns, then stop at the next human one.

        `present` maps connected, seated accounts to their team. With it, a
        drawn captain who left or changed team is replaced by the AI and the
        loadout ends once every present captain is ready (at once with none).
        Without it, only timeouts and AI-owned actions advance.
        """
        def absent(account, team):
            return present is not None and present.get(account) != team
        while True:
            if self.phase == 'bans':
                for team in (0, 1):
                    banner = self.banner[team]
                    if self.nominations[team] is None and (
                            banner is None or now >= self.deadline or absent(banner, team)):
                        self.nominations[team] = self.ai_ban(team)
                        self.by_ai['bans'][team] = True
                if None in self.nominations:
                    return
                self._settle_bans()
                self.ban_round += 1
                if self.ban_round < self.ban_rounds:
                    self.nominations = [None, None]
                    self.banner = [order[self.ban_round % len(order)] if order else None
                                   for order in self.ban_order]
                    self.deadline = now + self.seconds['bans']
                    continue
                self.phase = 'picks'
                self.pick_deadline = [now + self.seconds['pick']] * 2
            elif self.phase == 'picks':
                waiting = False
                for team in (0, 1):  # each team on its own clock
                    while self.picking(team):
                        picker = self.picker(team)
                        if picker is not None and absent(picker, team):
                            self.pick_order[team].remove(picker)  # he left: his turn goes on
                            continue
                        if picker is None or now >= self.pick_deadline[team]:
                            self._pick(team, self.ai_pick(team), now, ai=True, captain=picker)
                            continue
                        waiting = True
                        break
                if waiting:
                    return
                self.phase = 'loadout'
                self.deadline = now + self.seconds['loadout']
            else:
                if self.phase == 'loadout' and present is not None:
                    self._claims(now, present)
                    if self.fitting and (now >= self.deadline or all(a in self.ready for a in present)):
                        self.phase = 'done'
                return

    # -- view ---------------------------------------------------------
    def public(self, account, team, names, now):
        """What one captain sees. `names` maps accounts to display names."""
        validator = self.validator
        turn = team if self.picking(team) else None  # the viewer's team, while it picks
        teams = []
        for t in (0, 1):
            total = sum((br_value(validator.ships[p]['br']) for p in self.picks[t]), Decimal(0))
            claims = {p: names.get(a, '?') for a, (ct, p) in self.claims.items() if ct == t}
            teams.append(dict(
                banner=names.get(self.banner[t]) if self.banner[t] else None,
                picker=names.get(self.picker(t)) if self.picker(t) else None,
                pickOrder=[names.get(a, '?') for a in self.pick_order[t]],
                # Blind bans: while they run, a captain sees their own team's
                # nomination only; spectators see none.
                nomination=self.nominations[t] if self.phase != 'bans' or team == t else None,
                banByAi=self.by_ai['bans'][t],
                picks=list(self.picks[t]), pickByAi=list(self.by_ai['picks'][t]), picking=self.picking(t),
                br=float(total), remaining=float(validator.cap - total),
                counts={r: sum(str(validator.ships[p]['rate']) == r for p in self.picks[t])
                        for r in validator.quotas},
                claims=claims))
        own = self.claims.get(account)
        loadout = self.phase == 'loadout' and self.claim_order is not None
        for t in (0, 1):
            teams[t]['claimOrder'] = [names.get(a, '?') for a in self.claim_order[t]] if loadout else []
            teams[t]['claimant'] = names.get(self.claimant[t]) if loadout and self.claimant[t] else None
        state = dict(phase=self.phase, secondsLeft=round(self.seconds_left(now, team), 1),
                     choosing=loadout and not self.fitting,
                     youClaim=loadout and team is not None and self.claimant[team] == account,
                     teams=teams, bans=list(self.bans), turn=turn,
                     quotas=validator.quotas, cap=float(validator.cap), brMode=validator.mode,
                     ownClaim=own[1] if own else None, ready=account in self.ready,
                     banRound=min(self.ban_round + 1, self.ban_rounds), banRounds=self.ban_rounds,
                     youBan=team is not None and self.phase == 'bans' and self.banner[team] == account
                            and self.nominations[team] is None,
                     youPick=team is not None and turn == team and self.picker(team) == account)
        if state['youBan']:
            state['banOptions'] = self.ban_options(team)
        if turn is not None:
            state['legalPicks'] = list(self.legal(turn))
        if self.phase != 'bans':
            state['banImpact'] = ban_preview(validator, tuple(h or '' for h in self.nominations), self.bans)
        return state
