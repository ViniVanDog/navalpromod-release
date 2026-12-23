"""Warship hulls the draft can offer, read from the host's game data.

A hull is offered when its preset resolves to a client model that the battle
listener can spawn (``Database/DesignModel`` plus a sized ``.ship`` file), it
is not a trader, and it is not a tutorial, starter or hand-review preset. DLC
hulls are offered like any other: every player needs the same client.
"""
from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
import xml.etree.ElementTree as ET

from .. import paths
from .economy import Economy

TRADER_SHIP_TYPE = 1
TUTORIAL_PRESETS = {"RookieBrig", "RookieSnow", "IndiamanRookie", "TutorialCerberus",
                    "TradersTutorialBrig", "TutorialBrig", "RookieBrig2_Exams"}
STARTER_PRESETS = {"BasicBrig"}
MANUAL_PRESETS = {"GunBoat", "YachtSilver"}
# The game names this one only "3rd Rate" (the client: ItemFixes.cs).
NAMES = {"Bellona74": "Bellona 74"}


@dataclass(frozen=True)
class Hull:
    template_id: int
    name: str
    preset: str
    rate: int
    battle_rating: float
    policy: str
    battle_spawnable: bool
    trader: bool = False


def _reference_id(value) -> int | None:
    if isinstance(value, dict):
        reference = value.get("TemplateReference")
        if isinstance(reference, dict) and reference.get("TemplateId") is not None:
            return int(reference["TemplateId"])
    return None


def _dlc_template_ids(economy: Economy) -> set[int]:
    return {template_id for redeemable in economy.design.get("SteamRedeemableDescs") or []
            for reference in redeemable.get("TemplateIds") or []
            if (template_id := _reference_id(reference)) is not None}


def _model_name(database: Path, preset: str) -> tuple[str, bool]:
    """The client model and whether the preset resolves cleanly."""
    preset_path = database / "DesignModel" / "Presets" / f"{preset}.xml"
    if not preset_path.is_file():
        return "", False
    try:
        template = ET.parse(preset_path).getroot().attrib.get("Template", "")
        ship = ET.parse(database / "DesignModel" / "Ships" / f"{template}.xml").getroot().attrib
    except (ET.ParseError, FileNotFoundError):
        return "", False
    return ship.get("BaseTemplate") or ship.get("Name", ""), bool(template)


def _hull_prefab_model(database: Path, preset: str) -> str:
    """The prefab named by the preset's hull (STRUCTURE) module, if any: some
    variants' template visual has no prefab and the listener sails the hull's
    own (``load_loadout_model`` in native/design_data.cpp)."""
    try:
        preset_root = ET.parse(database / "DesignModel" / "Presets" / f"{preset}.xml").getroot()
        hull = next((pair.find("Value") for pair in preset_root.iter("Pair")
                     if (pair.findtext("Key") or "").strip() == "STRUCTURE"), None)
        name = hull.attrib.get("Template", "") if hull is not None else ""
        if not name:
            return ""
        module = ET.parse(database / "DesignModel" / "Modules" / f"{name}.xml").getroot()
    except (ET.ParseError, FileNotFoundError):
        return ""
    for pair in module.iter("Pair"):
        if (pair.findtext("Key") or "").strip() == "MODULE_PREFAB_PATH":
            model = (pair.findtext("Value/Value") or "").strip().rsplit("/", 1)[-1].removesuffix(".prefab")
            while model.startswith("Universal"):
                model = model[len("Universal"):]
            return model
    return ""


def _model_is_sized(ship_data: Path, model: str) -> bool:
    path = ship_data / f"{model}.ship"
    if not model or not path.is_file():
        return False
    try:
        with path.open(encoding="utf-8", errors="replace") as source:
            source.readline()     # ``visual <name>``
            fields = source.readline().split()
        return len(fields) >= 4 and fields[0] == "size" and any(float(value) > 0 for value in fields[1:])
    except (OSError, ValueError):
        return False


def load_hulls(economy: Economy | None = None, database: Path | None = None,
               ship_data: Path | None = None) -> dict[int, Hull]:
    economy = economy or Economy.load()
    database = database or paths.game("Database")
    ship_data = ship_data or paths.game("extracted/ships")
    dlc = _dlc_template_ids(economy)
    hulls: dict[int, Hull] = {}
    for template in economy.templates.values():
        if not template.is_ship:
            continue
        raw = template.raw
        preset = str((raw.get("ShipTemplateName") or {}).get("Template", ""))
        model, valid = _model_name(database, preset)
        spawnable = valid and _model_is_sized(ship_data, model)
        if valid and not spawnable:
            spawnable = _model_is_sized(ship_data, _hull_prefab_model(database, preset))
        if template.id in dlc:
            policy = "dlc"
        elif preset == "BasicLynx":
            policy = "projection-only"
        elif preset in STARTER_PRESETS:
            policy = "starter-only"
        elif preset in TUTORIAL_PRESETS:
            policy = "tutorial-only"
        elif preset in MANUAL_PRESETS:
            policy = "manual-review"
        else:
            policy = "candidate" if spawnable else "blocked"
        hulls[template.id] = Hull(template.id, NAMES.get(preset, template.name), preset, int(raw.get("Class", 0)),
                                  float(raw.get("BattleRating", 0.0)), policy, spawnable,
                                  int(raw.get("ShipType", 0)) == TRADER_SHIP_TYPE)
    return hulls
