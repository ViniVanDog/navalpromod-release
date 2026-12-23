#!/usr/bin/env python3
"""Export the client's economy design data for the open-world server.

Reads from Client_Data/resources.assets:

* ItemTemplateDB and every item template it lists;
* DesignDB (prices, warehouse size, repairs, crew, outposts …);
* PlayerRanksMap (rank XP, crew limits);
* OpenWorldPortShopManager (shop fillers, production and consumption).

Template references (PPtrs to item templates) become ``{"TemplateId": id}``.
Output is game-derived and untracked:

    extracted/economy/item_templates.json   [{__class, Id, Name, ...}, ...]
    extracted/economy/design.json           DesignDB, without the port list
    extracted/economy/ranks.json            PlayerRanksMap
    extracted/economy/port_shop.json        OpenWorldPortShopManager
    extracted/economy/specialty.json        GunCraftData and WoodPlantData

    .venv-extract/bin/python tools/extract/extract_economy.py

DesignDB needs typetree_fix (string lists and empty nested classes) and
UnityPy's pure-Python reader; the C reader still rejects it.
"""

import argparse
import json
import os
import sys

import UnityPy
from UnityPy.helpers.TypeTreeHelper import TypeTreeConfig, read_value

from extract_ships import managed_dll_folder
from typetree_fix import FixedTypeTreeGenerator


def class_names(path):
    names = {}
    for obj in UnityPy.load(path).objects:
        if obj.type.name != "MonoBehaviour":
            continue
        try:
            names[obj.path_id] = obj.read(check_read=False).m_Script.read().m_ClassName
        except Exception:
            continue
    return names


class Reader:
    def __init__(self, path, game_root):
        self.env = UnityPy.load(path)
        self.generator = FixedTypeTreeGenerator(self.env.assets[0].unity_version)
        self.generator.load_local_dll_folder(managed_dll_folder(game_root))
        self.assets = self.env.assets[0]

    def read(self, path_id, class_name):
        obj = self.assets.objects[path_id]
        root = self.generator.get_nodes_up("Assembly-CSharp.dll", class_name)
        reader = obj.reader
        reader.Position = obj.byte_start
        value = read_value(root, reader, TypeTreeConfig(True, obj.assets_file, False))
        read = reader.Position - obj.byte_start
        if read != obj.byte_size:
            raise ValueError(f"{class_name} {path_id}: read {read} of {obj.byte_size} bytes")
        return value


def resolve(value, templates):
    """Replace PPtrs to item templates by their template id; drop Unity object refs."""
    if isinstance(value, dict):
        if set(value) == {"m_FileID", "m_PathID"}:
            if value["m_FileID"] == 0 and value["m_PathID"] in templates:
                return {"TemplateId": templates[value["m_PathID"]]}
            return None if value["m_PathID"] == 0 else {"PathId": value["m_PathID"]}
        return {key: resolve(item, templates) for key, item in value.items()
                if key not in ("m_GameObject", "m_Script", "m_Enabled", "SmallImage", "LargeImage")}
    if isinstance(value, list):
        return [resolve(item, templates) for item in value]
    if isinstance(value, bytes):
        return value.hex()
    return value


def single(names, class_name):
    found = [path_id for path_id, name in names.items() if name == class_name]
    if len(found) != 1:
        raise SystemExit(f"expected one {class_name}, found {len(found)}")
    return found[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--game-root", default=".")
    parser.add_argument("--out", default="extracted/economy")
    args = parser.parse_args()
    resources = os.path.join(args.game_root, "Client_Data", "resources.assets")

    names = class_names(resources)
    reader = Reader(resources, args.game_root)

    database = reader.read(single(names, "ItemTemplateDB"), "ItemTemplateDB")
    template_paths = [reference["m_PathID"] for reference in database["ItemTemplates"]]
    raw_templates = {}
    failures = []
    for path_id in template_paths:
        class_name = names.get(path_id)
        try:
            raw_templates[path_id] = (class_name, reader.read(path_id, class_name))
        except Exception as error:
            failures.append(f"{class_name} {path_id}: {error}")
    templates = {path_id: raw["Id"] for path_id, (_, raw) in raw_templates.items()}

    items = []
    for path_id, (class_name, raw) in raw_templates.items():
        item = {"__class": class_name}
        item.update(resolve(raw, templates))
        item.pop("m_Name", None)
        items.append(item)
    items.sort(key=lambda item: item["Id"])

    design = resolve(reader.read(single(names, "DesignDB"), "DesignDB"), templates)
    design.pop("Ports", None)   # the Caribbean port list; Brazil ports come from content/
    ranks = resolve(reader.read(single(names, "PlayerRanksMap"), "PlayerRanksMap"), templates)
    shop = resolve(reader.read(single(names, "OpenWorldPortShopManager"), "OpenWorldPortShopManager"),
                   templates)
    specialty = {
        "GunCraftData": resolve(reader.read(single(names, "GunCraftData"), "GunCraftData"), templates),
        "WoodPlantData": resolve(reader.read(single(names, "WoodPlantData"), "WoodPlantData"), templates),
    }

    os.makedirs(args.out, exist_ok=True)
    outputs = {"item_templates.json": items, "design.json": design, "ranks.json": ranks,
               "port_shop.json": shop, "specialty.json": specialty}
    for name, value in outputs.items():
        with open(os.path.join(args.out, name), "w", encoding="utf-8") as output:
            json.dump(value, output, ensure_ascii=False, indent=1, sort_keys=True)
    print(f"{len(items)} item templates ({len(failures)} unreadable), DesignDB, ranks and port shop "
          f"-> {args.out}")
    for failure in failures[:20]:
        print("  unreadable:", failure, file=sys.stderr)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
