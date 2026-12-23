"""Battle rosters: who fights in the round.

The Promod service decides who fights and in which ships; the battle listener
(``native/local_battle.cpp``) never picks a ship itself. Each line is tab
separated::

    player <TAB> team <TAB> nation <TAB> preset <TAB> name [<TAB> hull,sail,crew [<TAB> sailors [<TAB> modules
        [<TAB> skin,flag [<TAB> ball,chain,grape,gunpowder [<TAB> fleet-owner
        [<TAB> ship-item-id [<TAB> captain:wreck-item-id,... [<TAB> deck=gun-module,...]]]]]]]]

``team`` is Naval.Protocol TeamType (0 Left, 1 Right), ``nation`` a client
nation index and ``preset`` a ``Database/DesignModel/Presets`` name. A player
line's name is the captain's name as the client sends it when joining. The
eighth field lists item template ids mounted as modules (upgrades, books,
officer perks; ``extracted/items/modules.txt``). The ninth is the ship skin
and the captain's flag (``nation*1000+id``, PlayerInfo.flagId). The last field
is the fitted batteries: a physical deck group and a ModuleTemplate name;
``-`` is an intentionally empty battery. Fields 6, 7, 10-13 belong to the
listener's open-world use and stay ``-`` in Promod.
"""

from __future__ import annotations

import os
import re
import secrets
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable

TEAM_LEFT = 0
TEAM_RIGHT = 1
MAX_SHIPS_PER_TEAM = 25
ANY_CAPTAIN = "*"

_PRESET = re.compile(r"[A-Za-z0-9_]+")
_CANNON_GROUP = re.compile(r"DECK_(?:[1-4]|(?:[2-4]_)?(?:FRONT|BACK)|CENTRAL)")


class RosterError(ValueError):
    """A roster entry the battle listener would refuse."""


@dataclass(frozen=True)
class RosterEntry:
    kind: str  # always "player" in Promod
    team: int
    nation: int
    preset: str
    name: str
    repairs: tuple[int, int, int] | None = None  # hull, sail, crew repair items
    crew: int | None = None  # sailors aboard
    modules: tuple[int, ...] = ()  # frame/planking/refits, upgrades, books and officer perks
    skin: int = 0  # the ship's SkinId
    flag: int = 0  # the captain's flag id
    ammo: tuple[int, int, int, int] | None = None  # ball, chain, grape, gunpowder items
    fleet_owner: str = ""  # only personal-fleet rows; captain login
    ship_id: int = 0  # persistent current/held ship item; 0 for legacy rosters
    wreck_holds: tuple[tuple[str, int], ...] = ()  # only NPC bot rows: (captain, private wreck ship item)
    # Physical batteries saved on an owned ship.  ModuleTemplate names rather
    # than item ids let the isolated listener load the same module XML that
    # the client mounts.  A blank name is an intentionally empty battery.
    cannons: tuple[tuple[str, str], ...] = ()

    def validate(self) -> None:
        if self.kind != "player":
            raise RosterError(f"a Promod roster holds players only, not {self.kind!r}")
        if self.team not in (TEAM_LEFT, TEAM_RIGHT):
            raise RosterError(f"roster team must be 0 or 1, not {self.team!r}")
        if not 0 <= self.nation <= 255:
            raise RosterError(f"roster nation must be 0..255, not {self.nation!r}")
        if _PRESET.fullmatch(self.preset) is None:
            raise RosterError(f"roster preset must be a Presets file name, not {self.preset!r}")
        if not 1 <= len(self.name.encode("utf-8")) <= 64 or any(ord(char) < 0x20 for char in self.name):
            raise RosterError(f"roster name must be 1..64 printable characters, not {self.name!r}")
        if "*" in self.name or "?" in self.name:
            # The battle server reads "*" as any captain.
            raise RosterError(f"roster name must not hold a wildcard, not {self.name!r}")
        if self.kind in ("bot", "fleet") and self.name == ANY_CAPTAIN:
            raise RosterError("a bot needs a name")
        if self.kind == "fleet" and (not self.fleet_owner or len(self.fleet_owner.encode("utf-8")) > 64
                                     or any(ord(char) < 0x20 for char in self.fleet_owner)):
            raise RosterError("a fleet row needs a printable captain owner")
        if self.kind != "fleet" and self.fleet_owner:
            raise RosterError("only a fleet row may name a fleet owner")
        if not isinstance(self.ship_id, int) or not 0 <= self.ship_id <= 9_223_372_036_854_775_807:
            raise RosterError(f"roster ship id must be a non-negative integer, not {self.ship_id!r}")
        seen_wreck_owners: set[str] = set()
        for owner, item_id in self.wreck_holds:
            folded = owner.casefold()
            if (self.kind != "bot" or self.fleet_owner or not owner or folded in seen_wreck_owners
                    or len(owner.encode("utf-8")) > 64 or any(ord(char) < 0x20 or char in ",:" for char in owner)
                    or not isinstance(item_id, int) or not 0 < item_id <= 9_223_372_036_854_775_807):
                raise RosterError(f"invalid wreck hold {owner!r}:{item_id!r}")
            seen_wreck_owners.add(folded)
        if self.repairs is not None and (len(self.repairs) != 3 or any(
                not isinstance(count, int) or count < 0 for count in self.repairs)):
            raise RosterError(f"roster repairs must be three item counts, not {self.repairs!r}")
        if self.crew is not None and (not isinstance(self.crew, int) or not 0 <= self.crew <= 999_999):
            raise RosterError(f"roster crew must be a sailor count, not {self.crew!r}")
        if any(not isinstance(module, int) or not 0 < module < 1_000_000_000 for module in self.modules):
            raise RosterError(f"roster modules must be item template ids, not {self.modules!r}")
        if not isinstance(self.skin, int) or not 0 <= self.skin <= 255:
            raise RosterError(f"roster skin must be 0..255, not {self.skin!r}")
        if not isinstance(self.flag, int) or not 0 <= self.flag <= 100_000:
            raise RosterError(f"roster flag must be 0..100000, not {self.flag!r}")
        if self.ammo is not None and (len(self.ammo) != 4 or any(
                not isinstance(count, int) or not 0 <= count <= 2_000_000_000 for count in self.ammo)):
            raise RosterError(f"roster ammunition must be four item counts, not {self.ammo!r}")
        seen_groups: set[str] = set()
        for group, template in self.cannons:
            if (not isinstance(group, str) or _CANNON_GROUP.fullmatch(group) is None or group in seen_groups
                    or not isinstance(template, str) or len(template.encode("utf-8")) > 128
                    or any(ord(char) < 0x20 or char in ",=\t" for char in template)):
                raise RosterError(f"invalid fitted cannon {group!r}={template!r}")
            seen_groups.add(group)

    def line(self) -> str:
        self.validate()
        line = f"{self.kind}\t{self.team}\t{self.nation}\t{self.preset}\t{self.name}"
        armed = self.ammo is not None
        inspectable = bool(self.ship_id or self.wreck_holds)
        fitted = bool(self.cannons)
        dressed = bool(self.skin or self.flag) or armed or bool(self.fleet_owner) or inspectable or fitted
        if self.repairs is not None or self.crew is not None or self.modules or dressed:
            line += "\t" + (",".join(str(count) for count in self.repairs) if self.repairs is not None else "-")
        if self.crew is not None or self.modules or dressed:
            line += "\t" + (str(self.crew) if self.crew is not None else "-")
        if self.modules or dressed:
            line += "\t" + (",".join(str(module) for module in self.modules) if self.modules else "-")
        if dressed:
            line += f"\t{self.skin},{self.flag}"
        if armed:
            line += "\t" + ",".join(str(count) for count in self.ammo)
        if self.fleet_owner:
            # A fleet owner always needs the tenth (ammunition) position too.
            if not armed:
                line += "\t-"
            line += "\t" + self.fleet_owner
        elif inspectable:
            # The item-id fields sit after fleet owner.  Keep its place in a
            # player/bot row unambiguous without changing legacy rosters.
            if not armed:
                line += "\t-"
            line += "\t-"
        if inspectable:
            line += "\t" + (str(self.ship_id) if self.ship_id else "-")
            line += "\t" + (",".join(f"{owner}:{item_id}" for owner, item_id in self.wreck_holds)
                              if self.wreck_holds else "-")
        if fitted:
            # Cannon data sits last so every older roster stays valid.  Keep
            # the intermediate legacy fields present when this is the only
            # optional data on a row.
            if not inspectable:
                line += "\t-\t-\t-\t-"
            line += "\t" + ",".join(f"{group}={template or '-'}" for group, template in self.cannons)
        return line


TERRAIN_DIRECTIVE = "#terrain"
CAMPAIGN_DIRECTIVE = "#campaign"
ADDRESS_DIRECTIVE = "#addr"
_SECRET = re.compile(r"[A-Za-z0-9_-]{1,64}")


def write_roster(path: Path, entries: Iterable[RosterEntry],
                 terrain_centre: tuple[float, float] | None = None,
                 generation: str | None = None,
                 cosmetic_ranks: dict[int, int] | None = None,
                 campaign: str | None = None,
                 addresses: dict[int, str] | None = None,
                 allow: Iterable[str] | None = None) -> None:
    """Replace the roster atomically, so the listener never reads half a file.

    * ``terrain_centre`` (world x, z): ``#terrain x z``, the battle is drawn
      over the arena height map around that point.
    * ``generation``: ``#battle <id>``, one round on the reusable listener; a
      new id makes the listener start the next round.
    * ``cosmetic_ranks`` (slot -> rank 0..11): ``#promod-rank`` lines shown as
      each ship's battle rank.
    * ``campaign``: ``#campaign <secret>``, this round's half of the battle
      password (``instance|campaign``); only its players receive it.
    * ``addresses`` (slot -> IP): ``#addr <slot> <ip>``, a player slot accepts
      its captain's name only from the IP that joined the server.
    * ``allow`` (IPs): ``#allow <ip>``, every address the lobby has admitted
      (players and spectators); the battle server accepts connections only
      from these addresses.
    """
    entries = list(entries)
    if not entries:
        raise RosterError("a roster needs at least one player")
    counts = {TEAM_LEFT: 0, TEAM_RIGHT: 0}
    for entry in entries:
        entry.validate()
        counts[entry.team] += 1
        if counts[entry.team] > MAX_SHIPS_PER_TEAM:
            raise RosterError(f"a battle side has more than {MAX_SHIPS_PER_TEAM} ships")
    head = []
    if generation is not None:
        if _SECRET.fullmatch(generation) is None:
            raise RosterError("invalid battle generation")
        head.append(f"#battle {generation}")
    if terrain_centre is not None:
        head.append(f"{TERRAIN_DIRECTIVE} {terrain_centre[0]!r} {terrain_centre[1]!r}")
    if campaign is not None:
        if _SECRET.fullmatch(campaign) is None:
            raise RosterError("invalid campaign secret")
        head.append(f"{CAMPAIGN_DIRECTIVE} {campaign}")
    for slot, address in sorted((addresses or {}).items()):
        if (type(slot) is not int or not 0 <= slot < len(entries) or entries[slot].kind != "player"
                or re.fullmatch(r"[0-9a-fA-F.:]{2,45}", address) is None):
            raise RosterError(f"invalid player address {slot!r} {address!r}")
        head.append(f"{ADDRESS_DIRECTIVE} {slot} {address}")
    for address in sorted(set(allow or ())):
        if re.fullmatch(r"[0-9a-fA-F.:]{2,45}", address) is None:
            raise RosterError(f"invalid allow address {address!r}")
        head.append(f"#allow {address}")
    for slot, rank in sorted((cosmetic_ranks or {}).items()):
        if type(slot) is not int or not 0 <= slot < len(entries) or type(rank) is not int or not 0 <= rank < 12:
            raise RosterError('cosmetic rank needs an existing slot and rank 0..11')
        head.append(f"#promod-rank {slot} {rank}")
    text = "".join(line + "\n" for line in head) + "".join(entry.line() + "\n" for entry in entries)
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_name(f".{path.name}.{secrets.token_hex(4)}.tmp")
    temporary.write_text(text, encoding="utf-8")
    os.replace(temporary, path)
