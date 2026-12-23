#!/usr/bin/env python3
"""Turn the client's ItemTemplates into the server's modifier catalog.

Upgrades, books, woods, refits and officer perks are ModuleTemplates. The
frozen client carries all of them, modifiers included, in the ItemTemplatesDB
that extract_economy.py writes to extracted/economy/item_templates.json.

The restored NOSTALGIA books and upgrades (data/nostalgia_items.tsv) replace
the records of the Vanilla ids they reuse, as they do on the server and in the
client loader.

This writes extracted/items/modules.txt (untracked):

    module <id> <ModuleType> <PermanentType> <name with underscores>
    modifier <module id> <SlotId> <AttributeId> <absolute> <percentage>

ModuleType: Permanent (upgrades), Regular (books), Hidden (woods, refits,
perks). Percentage is in percent, as in the templates; the server divides by
100 for ShipAttributeModifier.RelativeModifier.

    python3 tools/extract/extract_item_catalog.py --client … --nostalgia … --out …
"""

import argparse
import json
import os
import sys

DEFAULT_CLIENT = "extracted/economy/item_templates.json"
DEFAULT_NOSTALGIA = "extracted/economy/nostalgia_items.tsv"


# ModuleTemplate.EModuleType and EPermanentType: the client stores indices.
MODULE_TYPES = ("Regular", "Permanent", "Hidden")
PERMANENT_TYPES = (
    "Default Mast_refits Mast_upgrades Sail_upgrades Rig_upgrades Rig_refits Crew_boarding "
    "Crew_repairs Crew_gunnery Bow_Figure Planking Frame Hull_speed_refit Rudder Fire_fitting "
    "Plating Ammunition Sights Carriages Tools Pumps Ballast Hammocks Alcohol_rations "
    "Melee_weapons Firearms Ladders Swivels Grenades Surgery Navigation Universal").split()


def _enum(field, names):
    field = _value(field, "-")
    return names[field] if isinstance(field, int) and 0 <= field < len(names) else field


def _value(field, default="NONE"):
    """Client templates wrap enums as {"Value": ...}; the API gives them bare."""
    if isinstance(field, dict):
        return field.get("Value", default)
    return default if field is None else field


def _records(item: dict) -> list[str]:
    name = "_".join(item["Name"].split())
    lines = [f"module {item['Id']} {_enum(item.get('ModuleType'), MODULE_TYPES)} "
             f"{_enum(item.get('PermanentType'), PERMANENT_TYPES)} {name}"]
    for modifier in item.get("Modifiers") or []:
        for attribute in modifier.get("MappingIds", []):
            lines.append(f"modifier {item['Id']} {_value(modifier.get('Slot'))} {_value(attribute)} "
                         f"{float(modifier.get('Absolute', 0)):.6f} "
                         f"{float(modifier.get('Percentage', 0)):.6f}")
    return lines


def _restored(path):
    """Module records from nostalgia_items.tsv, by id, in the client's shape."""
    if not os.path.exists(path):
        return {}
    sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
    from pathlib import Path
    from promod_server.game.nostalgia_items import _modifier, read
    rows = read(Path(path))
    modules = {}
    for fields in rows:
        if fields[0] == "module":
            modules[int(fields[1])] = {"Id": int(fields[1]), "ModuleType": int(fields[3]),
                                       "PermanentType": int(fields[4]), "Name": fields[13], "Modifiers": []}
    for fields in rows:
        if fields[0] == "modifier":
            modules[int(fields[1])]["Modifiers"].append(_modifier(fields))
    return modules


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--client", default=DEFAULT_CLIENT)
    parser.add_argument("--out", default="extracted/items/modules.txt")
    parser.add_argument("--nostalgia", default=DEFAULT_NOSTALGIA)
    args = parser.parse_args()

    client = [item for item in json.load(open(args.client, encoding="utf-8"))
              if item.get("__class") == "ModuleTemplate"]
    restored = _restored(args.nostalgia)
    client = [restored.get(item["Id"], item) for item in client]
    # Every client module, with or without modifiers, so a perk such as the
    # Sextant (no combat effect) is known rather than reported missing.
    lines = ["# Source: the client's ItemTemplatesDB"]
    for item in client:
        lines += _records(item)
    os.makedirs(os.path.dirname(args.out), exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as out:
        out.write("\n".join(lines) + "\n")
    print(f"{len(client)} modules ({len(restored)} restored from NOSTALGIA) -> {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
