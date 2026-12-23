"""Permanent modules, knowledge books and officer perks a hull can mount:
the slot choices, conflict rules and perk points of the game's own
``DesignDB``, read from the item templates and the modifier rows the battle
listener applies. Promod's fittings and class rules (``fittings.py``,
``class_rules.py``) are built on these.
"""
from __future__ import annotations

from pathlib import Path

from .economy import Economy, Template
from .. import paths


def read_modifiers(path: Path | None = None) -> dict[int, list[tuple[str, str, float, float]]]:
    """Item template id -> (slot, attribute, absolute, percentage) rows."""
    modifiers: dict[int, list[tuple[str, str, float, float]]] = {}
    for line in (path or paths.modules_catalogue()).read_text().splitlines():
        fields = line.split()
        if fields and fields[0] == "module":
            modifiers.setdefault(int(fields[1]), [])
        elif fields and fields[0] == "modifier":
            _, item, slot, attribute, absolute, percentage = fields
            modifiers.setdefault(int(item), []).append((slot, attribute, float(absolute), float(percentage)))
    return modifiers


# Module kinds: ModuleType 1 permanent modules, 0 knowledge books.
UPGRADE_KINDS = (("modules", 1), ("books", 0))


def upgrade_counts(ship: Template, caps: tuple[int, int] | None = None) -> tuple[tuple[str, int], ...]:
    """Permanent-module and book slots of a hull, optionally capped."""
    counts = (int(ship.raw.get("PersistentModulesCount", 0)), int(ship.raw.get("UpgradeModulesCount", 0)))
    if caps is not None:
        counts = tuple(min(count, cap) for count, cap in zip(counts, caps))
    return tuple(zip(("modules", "books"), counts))



def _can_mount(ship: Template, module: Template) -> bool:
    """``DesignDB.CanMountUpgrade`` and ``CanMountPermanent``."""
    ship_class = int(ship.raw.get("Class", 0))
    level = {0: (None, None), 1: (6, 7), 2: (4, 5), 3: (1, 3)}.get(int(module.raw.get("ModuleLevel", 0)), (0, -1))
    limitation = {0: (None, None), 3: (6, 7), 2: (4, 5), 1: (1, 3)}.get(int(module.raw.get("Limitation1_Value", 0)), (0, -1))
    return all(low is None or low <= ship_class <= high for low, high in (level, limitation))


def upgrade_choices(economy: Economy, battle_ids: set[int] | dict, ship: Template, kind: int, index: int,
                    any_size: bool = False):
    """Templates of ModuleType ``kind`` that fit slot ``index`` of ``ship``;
    ``any_size`` skips the hull's rate limits (Promod: every size variant)."""
    for item in economy.templates.values():
        if (item.template_class != "ModuleTemplate" or item.id not in battle_ids or
                not item.raw.get("ApiExport", 1) or int(item.raw.get("ModuleType", -1)) != kind):
            continue
        # S/L copies collapsed into one universal upgrade, as in the open
        # world; restored NOSTALGIA items reuse some of those ids.
        if item.id in economy.sized_upgrade_aliases and item.id not in economy.restored_ids:
            continue
        if any_size:
            yield item
        elif kind == 0:
            if _can_mount(ship, item):
                yield item
        else:
            limits = ship.raw.get("PermanentModulesLimit") or []
            bounds = limits[index].get("Limitation1", {}) if index < len(limits) else {}
            if int(item.raw.get("Limitation1_Value", 0)) in (int(bounds.get("Min", -1)), int(bounds.get("Max", -1))):
                yield item


def upgrade_conflict(economy: Economy, kind: str, ids) -> str | None:
    """Why these mounted modules or books cannot sit together, or None."""
    mounted = [economy.templates[item] for item in ids if item]
    if len({item.name for item in mounted}) != len(mounted):
        return "an upgrade is already installed"
    if kind == "modules" and not economy.value("GlobalIgnoreUpgradesGroup", False):
        for index, item in enumerate(mounted):
            family = int(item.raw.get("PermanentType", 0))
            if family and not item.raw.get("IgnoreUpgradesGroup", False) and any(
                    int(other.raw.get("PermanentType", 0)) == family for other in mounted[:index]):
                return "conflicting permanent upgrades"
    return None


def full_perk_budget(economy: Economy) -> int:
    """A top-rank captain's officer points: the rank index plus the point for
    a ship with five knowledge books (``PortServices.perk_points``)."""
    return len(economy.ranks) - 1 + 1


def perk_conflict(economy: Economy, perks, budget: int) -> str | None:
    """Why an officer perk selection is not one a full captain could hold."""
    groups = economy.officer_perk_groups()
    if len(perks) != len(set(perks)):
        return "a perk is chosen twice"
    for perk in perks:
        if not any(perk in templates for _level, templates in groups):
            return "not an officer perk"
    for level_based, templates in groups:
        if level_based and sum(perk in templates for perk in perks) > 1:
            return "one level per perk"
    if len(perks) > economy.officer_max_slots:
        return "too many perks"
    if economy.officer_perk_points_spent(list(perks)) > budget:
        return "not enough perk points"
    return None
