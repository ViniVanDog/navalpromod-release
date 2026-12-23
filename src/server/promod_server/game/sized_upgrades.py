"""One permanent upgrade instead of three S/M/L copies.

Vanilla ships 185 permanent upgrades three times each: ``- S`` for 6th--7th
rates, ``- M`` for 4th--5th and ``- L`` for 1st--3rd (``ModuleLevel`` 1--3,
``DesignDB.CanMountUpgrade``). Promod treats the sizes as visual noise, so each
family becomes a single upgrade.

* The ``M`` copy is kept: its id, stats and price.  For 143 families the
  three copies have identical modifiers; for the other ~40 the small-ship copy
  was stronger (Bow figure - Gazelle: 2 / 1 / 0.5 % speed) and ``M`` is the
  middle value.
* The kept copy becomes ``Universal`` (fits every hull) and loses the size
  suffix from its name.
* ``S`` and ``L`` become unused and hidden, and every template reference to
  them (loot tables, chest tables, recipes) points at the kept copy.

The client loader does the same to its own ItemTemplateDB
(``client/loader/ItemRules.cs`` and ``ItemFixes.cs``), with the same
rule, so both sides agree on ids, names and fit (``tools/item_audit.py``).  Books never had sizes and are not
touched.
"""

from __future__ import annotations

from dataclasses import dataclass, replace
import re
from typing import TYPE_CHECKING, Iterable

if TYPE_CHECKING:
    from .economy import Economy, Template


SIZE_SUFFIX = re.compile(r"^(?P<base>.*?)\s*-\s*(?P<size>[SML])\s*$")
KEPT_SIZE = "M"
UNIVERSAL = 0  # ModuleTemplate.EModuleLevel.Universal


@dataclass(frozen=True)
class SizedFamily:
    name: str           # the name without the size suffix
    kept: int           # the M template id
    removed: tuple[int, int]  # the S and L template ids


def base_name(name: str) -> str | None:
    match = SIZE_SUFFIX.match(name)
    return " ".join(match.group("base").split()) if match else None


def families(templates: Iterable["Template"]) -> list[SizedFamily]:
    """Active module families with exactly one S, one M and one L copy.

    Anything else (a missing size, a duplicate) is left as the data has it.
    """
    grouped: dict[str, dict[str, list[int]]] = {}
    for template in templates:
        raw = template.raw
        if template.template_class != "ModuleTemplate" or raw.get("NotUsed"):
            continue
        match = SIZE_SUFFIX.match(template.name)
        if match is None:
            continue
        name = " ".join(match.group("base").split())
        grouped.setdefault(name, {}).setdefault(match.group("size"), []).append(template.id)
    result = []
    for name, sizes in sorted(grouped.items()):
        if sorted(sizes) != ["L", "M", "S"] or any(len(ids) != 1 for ids in sizes.values()):
            continue
        result.append(SizedFamily(name, sizes[KEPT_SIZE][0], (sizes["S"][0], sizes["L"][0])))
    return result


def _redirect(value, aliases: dict[int, int]) -> int:
    changed = 0
    if isinstance(value, dict):
        template_id = value.get("TemplateId")
        if isinstance(template_id, int) and template_id in aliases:
            value["TemplateId"] = aliases[template_id]
            changed += 1
        for child in value.values():
            changed += _redirect(child, aliases)
    elif isinstance(value, list):
        for child in value:
            changed += _redirect(child, aliases)
    return changed


def install(economy: "Economy") -> None:
    aliases: dict[int, int] = {}
    for family in families(economy.templates.values()):
        kept = economy.templates[family.kept]
        kept.raw["ModuleLevel"] = UNIVERSAL
        kept.raw["Name"] = family.name
        economy.templates[family.kept] = replace(kept, name=family.name)
        for removed in family.removed:
            economy.templates[removed].raw["NotUsed"] = 1
            economy.templates[removed].raw["Hided"] = 1
            aliases[removed] = family.kept
    for template in economy.templates.values():
        _redirect(template.raw, aliases)
    economy.sized_upgrade_aliases = aliases


# Saved worlds.
