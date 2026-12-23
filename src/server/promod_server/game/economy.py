"""The client's own economy design, as exported by extract_economy.py.

``extracted/economy/`` is game-derived (untracked). It is generated from the
local client with ``tools/prefab_extract/extract_economy.py`` and read here
with the standard library only. It holds the item templates, DesignDB values,
the rank table and the port shop design.
"""

from __future__ import annotations

from dataclasses import dataclass
import json
from pathlib import Path
from typing import Any




@dataclass(frozen=True)
class Template:
    id: int
    template_class: str      # e.g. ResourceTemplate
    item_type: str           # the client item class, e.g. Resource, Ship, Container
    name: str
    max_stack: int
    base_price: int
    weight: float
    raw: dict

    @property
    def is_ship(self) -> bool:
        return self.template_class == "ShipTemplate"

    def ship_slots(self) -> int:
        """``ShipTemplate.TotalItemSlots()``: modules, officers, decks and hold."""
        r = self.raw
        return sum(int(r.get(key, 0)) for key in (
            "HiddenModulesCount", "PortBonusModulesCount", "PersistentModulesCount",
            "UpgradeModulesCount", "OfficerSlots", "Decks", "FrontDecks", "BackDecks",
            "MortarDecks", "HoldSize"))

    def first_hold_slot(self) -> int:
        return self.ship_slots() - int(self.raw.get("HoldSize", 0))

    def first_persistent_module_slot(self) -> int:
        """``ShipTemplate.getFirstPersistentModuleSlot()``."""
        return int(self.raw.get("HiddenModulesCount", 0)) + int(self.raw.get("PortBonusModulesCount", 0))

    def first_upgrade_module_slot(self) -> int:
        """``ShipTemplate.getFirstUpgradeModuleSlot()``: the knowledge (book) slots.
        The client reads them as module *template* ids
        (``InventoryCurrentShip.CreateShipInstanceFromShip``, ``itemIsTemplate``)."""
        return self.first_persistent_module_slot() + int(self.raw.get("PersistentModulesCount", 0))

    def first_officer_slot(self) -> int:
        """``ShipTemplate.getFirstOfficerSlot()``; its first slot is the paint handoff."""
        return (self.first_persistent_module_slot() + int(self.raw.get("PersistentModulesCount", 0))
                + int(self.raw.get("UpgradeModulesCount", 0)))

    def first_deck_slot(self) -> int:
        """``ShipTemplate.getFirstDeckSlot()``."""
        return self.first_officer_slot() + int(self.raw.get("OfficerSlots", 0))

    def cannon_slot(self, slot: int) -> tuple[int, dict, bool] | None:
        """Return ``(guns, limits, is_mortar)`` for a physical cannon slot.

        This is the same deck order used by ``ShipHelpers.GetDeckItems``:
        regular decks, front, back, then mortar.  ``None`` means that ``slot``
        is not a cannon mount on this hull.
        """
        groups = (
            (int(self.raw.get("Decks", 0)), "DeckClassLimit", 0, False),
            (int(self.raw.get("FrontDecks", 0)), "FrontDeckClassLimit", 4, False),
            (int(self.raw.get("BackDecks", 0)), "BackDeckClassLimit", 5, False),
            (int(self.raw.get("MortarDecks", 0)), "MortarDeckClassLimit", 6, True),
        )
        start = self.first_deck_slot()
        guns_per_deck = self.raw.get("GunsPerDeck") or []
        for count, limits_key, gun_index, is_mortar in groups:
            if start <= slot < start + count:
                index = slot - start
                limits = self.raw.get(limits_key) or []
                limit = limits[index] if index < len(limits) else {}
                guns = int(guns_per_deck[gun_index + index]) if gun_index + index < len(guns_per_deck) else 0
                return guns, limit, is_mortar
            start += count
        return None


class EconomyMissing(RuntimeError):
    pass


class Economy:
    def __init__(self, templates: dict[int, Template], design: dict, ranks: dict, port_shop: dict,
                 specialty: dict) -> None:
        self.templates = templates
        self.design = design
        self.ranks = ranks["Ranks"]
        self.port_shop = port_shop
        self.specialty = specialty
        # Removed S/L upgrade template id -> the kept upgrade (sized_upgrades.py).
        self.sized_upgrade_aliases: dict[int, int] = {}
        # Removed Elite cannon template id -> the kept regular gun (elite_cannons.py).
        self.elite_cannon_aliases: dict[int, int] = {}
        # Restored NOSTALGIA book or upgrade template id -> its name (nostalgia_items.py).
        self.restored_ids: dict[int, str] = {}
        # Admiralty recipe id -> the restored item it sells (nostalgia_items.py).
        self.admiralty_recipes: dict[int, int] = {}

    @classmethod
    def load(cls, root: Path | None = None) -> "Economy":
        from .. import paths
        root = root or paths.game("extracted/economy")
        try:
            items = json.loads((root / "item_templates.json").read_text(encoding="utf-8"))
            design = json.loads((root / "design.json").read_text(encoding="utf-8"))
            ranks = json.loads((root / "ranks.json").read_text(encoding="utf-8"))
            port_shop = json.loads((root / "port_shop.json").read_text(encoding="utf-8"))
            specialty = json.loads((root / "specialty.json").read_text(encoding="utf-8"))
        except FileNotFoundError as error:
            raise EconomyMissing(
                f"{error.filename} is missing; run "
                ".venv-extract/bin/python tools/prefab_extract/extract_economy.py") from error
        templates = {}
        for raw in items:
            template = Template(
                id=int(raw["Id"]), template_class=raw["__class"], item_type=raw.get("ItemType") or "Item",
                name=raw.get("Name", ""), max_stack=max(1, int(raw.get("MaxStack", 1))),
                base_price=int(raw.get("BasePrice", -1)), weight=float(raw.get("ItemWeight", 0.0)), raw=raw)
            templates[template.id] = template
        economy = cls(templates, design, ranks, port_shop, specialty)
        # One permanent upgrade per family instead of S/M/L copies; the client
        # loader applies the same rule.
        from .sized_upgrades import install as install_sized_upgrades
        install_sized_upgrades(economy)
        # One gun per type and calibre, with the Elite copy's stats; the
        # client loader applies the same rule.
        from .elite_cannons import install as install_elite_cannons
        install_elite_cannons(economy)
        # NOSTALGIA books and upgrades on unused Vanilla ids (some on the S/L
        # copies hidden above); the client loader applies the same file.
        from .nostalgia_items import install as install_nostalgia_items
        install_nostalgia_items(economy, root)
        return economy

    def template(self, template_id: int) -> Template:
        return self.templates[template_id]

    def reference(self, key: str) -> int:
        """A DesignDB ``ItemTemplateReferenceBase`` field as a template id."""
        return int(self.design[key]["TemplateReference"]["TemplateId"])

    def value(self, key: str, default: Any = None) -> Any:
        return self.design.get(key, default)

    def first_of_class(self, template_class: str) -> Template:
        for template in self.templates.values():
            if template.template_class == template_class:
                return template
        raise KeyError(template_class)

    # Named design values.

    @property
    def warehouse_size(self) -> int:
        return int(self.design["DefaultWarehouseSize"])

    def outpost_price(self, permit_index: int) -> int | None:
        prices = self.design["OutpostPrice"]
        return int(prices[permit_index]) if permit_index < len(prices) else None

    def rank(self, rank: int) -> dict:
        return self.ranks[min(max(rank, 0), len(self.ranks) - 1)]

    # Officer perks. The picker groups and reset values live in DesignDB, while
    # each perk's point cost is the ModuleTemplate BasePrice.

    @property
    def officer_max_slots(self) -> int:
        return int(self.design["OfficersDescription"]["OfficerMaxSlots"])

    @property
    def officer_rank_xp(self) -> list[int]:
        return [int(value) for value in self.design["OfficersDescription"]["OfficerRanksXPRequirements"]]

    def officer_perk_groups(self) -> list[tuple[bool, list[int]]]:
        groups: list[tuple[bool, list[int]]] = []
        for group in self.design["OfficerPerksGroups"]:
            templates = [int(reference["TemplateReference"]["TemplateId"])
                         for reference in group["PerkItemTemplates"]]
            groups.append((bool(group["IsLevelBased"]), templates))
        return groups

    def officer_perk_points_spent(self, perks: list[int]) -> int:
        """The cumulative cost of the officer perk selection."""
        spent = 0
        for level_based, templates in self.officer_perk_groups():
            installed = [template for template in perks if template in templates]
            if level_based:
                if installed:
                    highest = max(templates.index(template) for template in installed)
                    spent += sum(max(0, self.template(template).base_price)
                                 for template in templates[:highest + 1])
            else:
                spent += sum(max(0, self.template(template).base_price) for template in installed)
        return spent

    @property
    def reset_officer_perks(self) -> tuple[int, int]:
        description = self.design["OfficersDescription"]
        template_id = int(description["ResetOfficerPerksItem"]["TemplateReference"]["TemplateId"])
        return template_id, int(description["ResetOfficerPerksCost"])

    # GunCraftData is a separate ScriptableObject, not a DesignDB field. Its
    # typed accessors are deliberately limited to values inspected in the
    # frozen client. WoodPlantData is inert in this client revision (E-104),
    # so there is no equivalent forestry-economy accessor.

    def gun_craft_building(self, kind: int) -> dict:
        names = ("SmeltingData", "FoundryData", "LaboratoryData")
        if not 0 <= kind < len(names):
            raise ValueError(f"unknown GunCraft building kind {kind}")
        return self.specialty["GunCraftData"][names[kind]]

    def gun_craft_upgrade_price(self, kind: int, level: int) -> int | None:
        prices = self.gun_craft_building(kind)["UpdateMoneyCoasts"]
        return int(prices[level]) if 0 <= level < len(prices) else None

    def gun_craft_deletion_cost(self) -> tuple[int, int]:
        data = self.specialty["GunCraftData"]
        reference = data["BuildingDeleteTemplate"]["TemplateReference"]
        return int(reference["TemplateId"]), int(data["BuildingDeletePrice"])
