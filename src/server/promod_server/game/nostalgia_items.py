"""NOSTALGIA books and permanent upgrades restored on Vanilla ids.

``tools/prepare.py`` writes ``extracted/economy/nostalgia_items.tsv`` from
the host's game data; this module, the battle's item catalogue and the client
loader (``client/loader/ItemRules.cs``, with the committed copy in
``server/data/`` built in) all apply the same rows, so ids, names and stats
agree (``tools/item_audit.py`` checks it).
"""

from __future__ import annotations

from collections import Counter
from dataclasses import replace
import logging
from pathlib import Path
import re
from typing import TYPE_CHECKING

if TYPE_CHECKING:
    from .economy import Economy

log = logging.getLogger(__name__)

FILE_NAME = "nostalgia_items.tsv"
WAR_TABLE = re.compile(r"SLT_OWWar-(\d)_\d+")
UPGRADE_CLASSES = ("ModuleTemplate", "ShipUpgradeBookItemTemplate")


def _modifier(fields: list[str]) -> dict:
    _, _, slot, slot_hidden, multiplication, absolute, percentage, mappings = fields
    return {
        "Slot": {"Value": slot, "DoNotDraw": int(slot_hidden)},
        "MappingIds": [{"Value": name, "DoNotDraw": int(hidden)}
                       for name, hidden in (mapping.rsplit(":", 1) for mapping in mappings.split(",") if mapping)],
        "Absolute": float(absolute),
        "Percentage": float(percentage),
        "Multiplication": int(multiplication),
    }


def _text(value: str) -> str:
    return "" if value == "-" else value


def read(path: Path) -> list[list[str]]:
    return [line.rstrip("\n").split("\t") for line in path.read_text(encoding="utf-8").splitlines()
            if line and not line.startswith("#")]


def install(economy: "Economy", root: Path) -> None:
    economy.restored_ids = {}
    economy.admiralty_recipes = {}
    path = root / FILE_NAME
    if not path.is_file():
        log.warning("%s is missing: NOSTALGIA books and upgrades are not restored "
                    "(run tools/prepare.py)", path)
        return
    rows = read(path)
    modifiers: dict[int, list[dict]] = {}
    for fields in rows:
        if fields[0] == "modifier":
            modifiers.setdefault(int(fields[1]), []).append(_modifier(fields))

    for fields in rows:
        if fields[0] == "module":
            (_, module_id, _source, module_type, permanent_type, level, limitation, group, price, stack,
             not_tradeable, hidden, sorting, name, description) = fields
            template = economy.templates[int(module_id)]
            if template.template_class != "ModuleTemplate" or not template.raw.get("NotUsed"):
                raise ValueError(f"restored module {module_id} is not an unused Vanilla module")
            raw = template.raw
            raw.update({"Name": name, "Description": _text(description), "ModuleType": int(module_type),
                        "PermanentType": int(permanent_type), "ModuleLevel": int(level),
                        "Limitation1_Value": int(limitation), "UpgradeGroup": int(group), "BasePrice": int(price),
                        "MaxStack": int(stack), "NotTradeable": int(not_tradeable), "NotUsed": 0,
                        "Hided": int(hidden), "SortingGroup": _text(sorting),
                        "Modifiers": modifiers.get(int(module_id), [])})
            economy.templates[template.id] = replace(template, name=name, base_price=int(price),
                                                     max_stack=max(1, int(stack)))
            if not int(hidden):
                economy.restored_ids[template.id] = name
        elif fields[0] == "book":
            _, book_id, module_id, price, not_tradeable, sorting, name = fields
            template = economy.templates[int(book_id)]
            if template.template_class != "ShipUpgradeBookItemTemplate" or not template.raw.get("NotUsed"):
                raise ValueError(f"restored book {book_id} is not an unused Vanilla book")
            template.raw.update({"Name": name, "BasePrice": int(price), "NotTradeable": int(not_tradeable),
                                 "SortingGroup": _text(sorting), "NotUsed": 0, "Hided": 0,
                                 "Upgrade": {"TemplateReference": {"TemplateId": int(module_id)}}})
            economy.templates[template.id] = replace(template, name=name, base_price=int(price))
            economy.restored_ids[template.id] = name

        elif fields[0] == "admiralty":
            _, recipe_id, item_id, group, currency, amount, name = fields
            _install_admiralty(economy, int(recipe_id), int(item_id), int(group), int(currency), int(amount), name)

    averages = {int(fields[1]): float(fields[2]) for fields in rows if fields[0] == "lootclass"}
    loot: dict[int, list[tuple[int, float]]] = {}
    for fields in rows:
        if fields[0] == "loot":
            loot.setdefault(int(fields[2]), []).append((int(fields[1]), float(fields[3])))
    added = 0
    for table in economy.templates.values():
        match = WAR_TABLE.fullmatch(table.name)
        if (table.template_class != "ShipLootTableItemTemplate" or match is None
                or table.raw.get("NotUsed") or not table.raw.get("isDefault")):
            continue
        ship_class = int(match.group(1))
        added += _add_loot(economy, table.raw, loot.get(ship_class, []), averages.get(ship_class, 0.0))
    log.info("restored %d NOSTALGIA books and upgrades; %d sold in the Admiralty; %d NPC loot rows",
             len(economy.restored_ids), len(economy.admiralty_recipes), added)


def _install_admiralty(economy: "Economy", recipe_id: int, item_id: int, group: int,
                       currency: int, amount: int, name: str) -> None:
    """An Admiralty recipe selling ``item_id`` for ``amount`` of ``currency``,
    the way AdmiraltyTabUUI lists it and buy_admiralty (crafting.py) sells it."""
    template = economy.templates[recipe_id]
    if template.template_class != "RecipeTemplate" or not template.raw.get("NotUsed"):
        raise ValueError(f"Admiralty recipe {recipe_id} is not an unused Vanilla recipe")
    cost = [{"Amount": amount, "BreakUpDropChance": 1.0, "Chance": 1.0,
             "Template": {"TemplateReference": {"TemplateId": currency}}}]
    template.raw.update({
        "Name": name, "CraftGroup": group, "ShowInRecipeList": 1, "AccessibleByLevel": 1, "IsAdmiralty": 1,
        "ServerType": -1, "NationAvailability": [], "RequiresLevel": 0, "GoldRequirements": 0,
        "BuildingRequirements": [], "Requirements": cost, "FullRequirements": [dict(entry) for entry in cost],
        "Results": [{"Amount": 1, "BreakUpDropChance": 1.0, "Chance": 1.0,
                     "Template": {"TemplateReference": {"TemplateId": item_id}}}],
        "NotUsed": 0, "Hided": 0,
    })
    economy.templates[recipe_id] = replace(template, name=name)
    economy.admiralty_recipes[recipe_id] = item_id


def _add_loot(economy: "Economy", raw: dict, items: list[tuple[int, float]], average_share: float) -> int:
    """Append ``items`` to the table's upgrade and book group at Vanilla's scale."""
    def item_class(entry: dict) -> str:
        reference = (entry.get("Template") or {}).get("TemplateReference") or {}
        template = economy.templates.get(int(reference.get("TemplateId", 0) or 0))
        return template.template_class if template is not None else ""

    entries = raw.get("Items") or []
    upgrades = [entry for entry in entries if item_class(entry) in UPGRADE_CLASSES]
    if not items or not upgrades or average_share <= 0:
        return 0
    group = Counter(int(entry.get("Group", 0)) for entry in upgrades).most_common(1)[0][0]
    in_group = [float(entry.get("Chance", 0.0)) for entry in upgrades if int(entry.get("Group", 0)) == group]
    average_chance = sum(in_group) / len(in_group)
    for template_id, share in items:
        entries.append({
            "Chance": min(1.0, share / average_share * average_chance),
            "Group": group,
            "Stack": {"Min": 1, "Max": 1},
            "StackIsPercOfAmount": 0,
            "Template": {"TemplateReference": {"TemplateId": template_id}},
            "Unique": 0,
        })
    raw["Items"] = entries
    return len(items)
