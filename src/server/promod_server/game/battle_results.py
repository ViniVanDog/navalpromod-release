"""Battle results as the native listener writes them.

The listener keeps a result snapshot beside the roster (``x.roster`` ->
``x.result``, ``battle_result_text`` in ``native/local_battle.cpp``). This
module parses it and scores each ship with the client's own
``BattleStatisticsExpAndGoldFormulas``: XP is 2% of the hull damage a captain
dealt to each enemy that sank or struck, when they scored the kill or the
damage is an assist (at least 1% of that ship's hull HP). Promod uses the XP
for cosmetic careers only.
"""

from __future__ import annotations

import logging
from dataclasses import dataclass, field, replace
from pathlib import Path

log = logging.getLogger(__name__)

XP_PER_KILL_DAMAGE = 0.02
ASSIST_HP_SHARE = 0.01
GOLD_PER_DAMAGE = 3.0
GOLD_PER_CREW_KILLED = 17.55
# The frozen-client formula makes a sunk Santisima/Victory worth only about
# 80–94k Reals.  The server economy targets 300–400k for that fight.
GOLD_REWARD_SCALE = 4.0

# Result columns after the five identity fields: the open world's Status keys.
STATUS_KEYS = ("LeftArmor", "RightArmor", "FrontArmor", "BackArmor", "Sails", "InternalStructure",
               "Rudder", "Pump")


@dataclass(frozen=True)
class ResultShip:
    name: str
    bot: bool
    team: int
    preset: str
    status: str  # alive, sunk or struck
    damage_dealt: float
    damage_taken: float
    kills: int
    crew: float
    crew_start: float
    health: dict[str, float]
    repairs_left: tuple[int, int, int]  # hull, sail, crew items
    hull_hp: float = 0.0     # hull hit points at full health (armour and structure)
    killed_by: int = -1      # index of the ship credited with sinking or striking it
    # Per attacker index: hull damage dealt to this ship and its sailors killed.
    damage_from: dict[int, float] = field(default_factory=dict, hash=False, compare=False)
    crew_from: dict[int, float] = field(default_factory=dict, hash=False, compare=False)
    ammo_left: tuple[int, int, int, int] | None = None  # ball, chain, grape, gunpowder
    fleet_owner: str = ""  # empty for NPC bots; captain name for personal fleet ships

    @property
    def lost(self) -> bool:
        return self.status in ("sunk", "struck")


@dataclass(frozen=True)
class BattleResult:
    over: bool
    win_team: int
    seconds: float
    ships: tuple[ResultShip, ...]
    # The listener keeps a disconnected captain's battle slot alive for its
    # reconnect grace period.  Once that expires it writes one ``timeout``
    # line per captain, so the open world can settle that captain without
    # ending an otherwise live group battle. A finished instance also emits
    # these exits for everyone when its five-minute cleanup window expires.
    timed_out: tuple[str, ...] = ()
    # A port assault: seconds the flag carrier has held the capture zone,
    # by lower-cased captain name (the listener's ``zone`` line).
    zone_held: dict[str, float] = field(default_factory=dict, hash=False, compare=False)

    def ship(self, name: str) -> ResultShip | None:
        wanted = name.casefold()
        return next((ship for ship in self.ships if not ship.bot and ship.name.casefold() == wanted), None)

    def index(self, row: ResultShip) -> int:
        return next(index for index, ship in enumerate(self.ships) if ship is row)

    def bots_lost(self) -> bool:
        """Every bot in the battle sank or struck (the NPC fleet is beaten)."""
        bots = [ship for ship in self.ships if ship.bot and not ship.fleet_owner]
        return bool(bots) and all(ship.lost for ship in bots)


def result_path(roster: Path) -> Path:
    return roster.with_suffix(".result")


def parse_result(text: str) -> BattleResult | None:
    over, win_team, seconds = False, -1, 0.0
    ships: list[ResultShip] = []
    timed_out: list[str] = []
    zone_held: dict[str, float] = {}
    hull_hp: dict[int, tuple[float, int]] = {}
    hits: list[tuple[int, int, float, float]] = []
    ammo: dict[int, tuple[int, int, int, int]] = {}
    battle_lines = 0
    for line in text.splitlines():
        fields = line.split("\t")
        try:
            if fields[0] == "hp" and len(fields) == 4:
                hull_hp[int(fields[1])] = (float(fields[2]), int(fields[3]))
                continue
            if fields[0] == "timeout" and len(fields) == 2 and fields[1]:
                timed_out.append(fields[1])
                continue
            if fields[0] == "zone" and len(fields) == 3 and fields[1]:
                zone_held[fields[1].casefold()] = float(fields[2])
                continue
            if fields[0] == "ammo" and len(fields) == 3:
                ball, chain, grape, powder = (max(0, int(value)) for value in fields[2].split(","))
                ammo[int(fields[1])] = (ball, chain, grape, powder)
                continue
            if fields[0] == "hit" and len(fields) == 5:
                hits.append((int(fields[1]), int(fields[2]), float(fields[3]), float(fields[4])))
                continue
            if fields[0] == "battle" and len(fields) == 4:
                # The listener writes exactly one: a second means a broken
                # file, never "the last one wins".
                battle_lines += 1
                if battle_lines > 1:
                    log.warning("refusing a battle result with more than one battle line")
                    return None
                over, win_team, seconds = fields[1] == "1", int(fields[2]), float(fields[3])
            elif fields[0] == "ship" and len(fields) in (20, 21):
                health = {key: min(max(float(value), 0.0), 1.0) for key, value in zip(STATUS_KEYS, fields[11:19])}
                hull, sail, crew = (int(value) for value in fields[19].split(","))
                ships.append(ResultShip(fields[1], fields[2] == "1", int(fields[3]), fields[4], fields[5],
                                        float(fields[6]), float(fields[7]), int(fields[8]), float(fields[9]),
                                        float(fields[10]), health, (hull, sail, crew),
                                        fleet_owner=fields[20] if len(fields) == 21 else ""))
        except (ValueError, IndexError):
            log.warning("ignoring malformed battle result line %r", line)
    for index, ship in enumerate(ships):
        hp, killer = hull_hp.get(index, (0.0, -1))
        damage = {attacker: value for target, attacker, value, _crew in hits if target == index}
        crew = {attacker: value for target, attacker, _value, value in hits if target == index}
        ships[index] = replace(ship, hull_hp=hp, killed_by=killer, damage_from=damage, crew_from=crew,
                               ammo_left=ammo.get(index))
    return BattleResult(over, win_team, seconds, tuple(ships), tuple(timed_out), zone_held) if ships else None


def read_result(roster: Path) -> BattleResult | None:
    try:
        return parse_result(result_path(roster).read_text(encoding="utf-8"))
    except OSError:
        return None


def promoted_rank(economy, rank: int, xp: int) -> int:
    """The highest rank whose XP the career has reached; ranks never drop."""
    reached = [index for index, entry in enumerate(economy.ranks) if xp >= int(entry["XP"])]
    return max([rank, *reached])


def rewards(result: BattleResult, row: ResultShip) -> tuple[int, int]:
    """Reals and XP for one captain (scaled Reals, vanilla XP)."""
    me = result.index(row)
    damage = crew = xp = 0.0
    for index, ship in enumerate(result.ships):
        if ship.team == row.team:
            continue  # friendly fire earns nothing (its vanilla factors are 0)
        dealt = ship.damage_from.get(me, 0.0)
        damage += dealt
        crew += ship.crew_from.get(me, 0.0)
        if ship.lost and (ship.killed_by == me or dealt >= ship.hull_hp * ASSIST_HP_SHARE):
            xp += max(0.0, dealt * XP_PER_KILL_DAMAGE)
    gold = int((damage * GOLD_PER_DAMAGE + crew * GOLD_PER_CREW_KILLED) * GOLD_REWARD_SCALE)
    return gold, int(xp)
