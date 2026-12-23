"""One cannon per type and calibre instead of a regular and an "Elite" copy.

Vanilla ships 29 guns twice: ``24pd Blomefield`` and ``24pd Blomefield
Elite`` (Blomefield, Congreve, Navy Gun, Obusier, 1 Pood Edinorog).  The Elite
copy points at its own module sheet (``Cannon 24 pd Blomfields - el 1``).
Promod keeps one item per gun, named without "Elite" and firing as the Elite
one.

* The regular copy is kept: its id, name, price, stack and contract fields.
* It takes the Elite copy's stats: the module sheet (``Template``), weight,
  basic damage, reload time and ship modifiers.  In the frozen data 19 sheets
  are identical; the five Obusiers are about 10 % lighter, and the four
  Congreves (12, 24, 36, 42 pd) and the 1 Pood Edinorog load one more
  ``CANNON_GUNPOWDER_AMOUNT``.
* The Elite copy becomes unused and hidden, and every template reference to
  it (the gun blueprints' results) points at the kept copy.

The client loader does the same to its own ItemTemplateDB
(``client/loader/ItemRules.cs`` and ``ItemFixes.cs``), with the same rule
(``tools/item_audit.py`` checks it).
"""

from __future__ import annotations

from dataclasses import dataclass, replace
from typing import TYPE_CHECKING, Iterable

from .sized_upgrades import _redirect

if TYPE_CHECKING:
    from .economy import Economy, Template


ELITE_SUFFIX = " Elite"
# The CannonTemplate fields that are the gun's stats, copied from the Elite copy.
STAT_FIELDS = ("Template", "Weight", "ItemWeight", "BasicDamage", "ReloadTime", "ShipModifiers")


@dataclass(frozen=True)
class ElitePair:
    name: str      # the shared name, without " Elite"
    kept: int      # the regular template id
    removed: int   # the Elite template id


def pairs(templates: Iterable["Template"]) -> list[ElitePair]:
    """Each Elite cannon with exactly one active regular cannon of its name.

    The Elite copies themselves are ``NotUsed`` in the frozen data, so only
    the regular copy has to be active.
    """
    cannons = [template for template in templates if template.template_class == "CannonTemplate"]
    regular: dict[str, list[int]] = {}
    for template in cannons:
        if not template.name.endswith(ELITE_SUFFIX) and not template.raw.get("NotUsed"):
            regular.setdefault(template.name, []).append(template.id)
    result = []
    for template in sorted(cannons, key=lambda t: t.name):
        if not template.name.endswith(ELITE_SUFFIX):
            continue
        name = template.name[:-len(ELITE_SUFFIX)]
        if len(regular.get(name, ())) == 1:
            result.append(ElitePair(name, regular[name][0], template.id))
    return result


def install(economy: "Economy") -> None:
    aliases: dict[int, int] = {}
    for pair in pairs(economy.templates.values()):
        kept, elite = economy.templates[pair.kept], economy.templates[pair.removed]
        for key in STAT_FIELDS:
            if key in elite.raw:
                kept.raw[key] = elite.raw[key]
        economy.templates[pair.kept] = replace(kept, weight=float(kept.raw.get("ItemWeight", kept.weight)))
        elite.raw["NotUsed"] = 1
        elite.raw["Hided"] = 1
        aliases[pair.removed] = pair.kept
    for template in economy.templates.values():
        _redirect(template.raw, aliases)
    economy.elite_cannon_aliases = aliases
