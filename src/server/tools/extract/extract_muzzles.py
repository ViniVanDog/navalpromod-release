#!/usr/bin/env python3
"""Extract how high each deck's muzzles stand, as the client works it out.

A captain's range is measured from ShipDeck.altitude: the prefab's own value,
raised when the ship is built (WeaponManager.CalculateVirtualCannon) to the
"fire" locator of the cannon model fitted there. Writes muzzles.txt:

    deck <visual> <deck> <altitude in the prefab> <gun models: f, s, d or -, one a gun>
    gun <f, s or d> <x> <y> <z> <cannon module template>

where x, y, z is that model's muzzle from the gun's locator. A deck of
combined cannons has "-" for each gun: its altitude is already the muzzles'.

    .venv-extract/bin/python tools/extract/extract_muzzles.py --game-root <game>
"""

import argparse
import os
import sys
import xml.etree.ElementTree as ET

import UnityPy
from UnityPy.helpers.TypeTreeGenerator import TypeTreeGenerator

from extract_ships import component_trees, managed_dll_folder, root_prefabs, to_root_space, transform_of

MODELS = {"CANNON_FULL_PREFAB_PATH": "f", "CANNON_SHORT_PREFAB_PATH": "s", "CANNON_DETACHED_PREFAB_PATH": "d"}


def gun_paths(database):
    """(template name, model letter, resource path) of every cannon module."""
    folder = os.path.join(database, "DesignModel", "Modules")
    for name in sorted(os.listdir(folder)):
        if not name.endswith(".xml"):
            continue
        root = ET.parse(os.path.join(folder, name)).getroot()
        for pair in root.iter("Pair"):
            letter = MODELS.get(pair.findtext("Key"))
            path = pair.findtext("Value/Value") or ""
            if letter and "Resources/" in path:
                yield root.get("Name"), letter, path.split("Resources/")[1].split(".")[0].lower()


def child(transform, part):
    """Transform.GetChildContainsName: the first child whose name has it."""
    for pointer in transform.m_Children:
        if part in pointer.read().m_GameObject.read().m_Name.lower():
            return pointer
    return None


def muzzle(objects, prefab):
    """The model's "fire" locator from its own root, the root's scale included."""
    root = transform_of(prefab).read()
    locators = child(root, "locators")
    fire = child(locators.read(), "fire") if locators is not None else None
    if fire is None:
        return None
    position, _ = to_root_space(objects, fire.path_id, (0.0, 0.0, 0.0), (0.0, 0.0, 0.0, 1.0))
    scale = root.m_LocalScale
    return position[0] * scale.x, position[1] * scale.y, position[2] * scale.z


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--game-root", default=".", help="folder holding Client_Data/ and Database/")
    parser.add_argument("--out", default="extracted/combat")
    args = parser.parse_args()

    data = os.path.join(args.game_root, "Client_Data")
    env = UnityPy.load(os.path.join(data, "resources.assets"))
    generator = TypeTreeGenerator(env.assets[0].unity_version)
    generator.load_local_dll_folder(managed_dll_folder(args.game_root))
    env.typetree_generator = generator
    objects = {obj.path_id: obj for obj in env.objects}
    names = {}
    for obj in UnityPy.load(os.path.join(data, "globalgamemanagers")).objects:
        if obj.type.name == "ResourceManager":
            for path, pointer in obj.read_typetree()["m_Container"]:
                target = objects.get(pointer["m_PathID"])
                if target is not None and target.type.name == "GameObject":
                    names.setdefault(path.lower(), target)

    lines, measured, missing = [], {}, 0
    for visual, client in sorted(root_prefabs(env, "Client").items()):
        decks = next(component_trees(client, ("decks", "mainDeckIndices")), None)
        for index, deck in enumerate(decks["decks"] if decks else []):
            letters = "".join("-" if deck["IsCombinedCannons"] else (cannon["Locator"]["Name"] or "-")[0].lower()
                              for cannon in deck["cannons"])
            lines.append(f"deck {visual} {index} {deck['altitude']:.6f} {letters or '-'}")
    for template, letter, path in gun_paths(os.path.join(args.game_root, "Database")):
        if path not in measured:
            measured[path] = muzzle(objects, names[path].read()) if path in names else None
            missing += measured[path] is None
        if measured[path] is not None:
            lines.append("gun %s %.6f %.6f %.6f %s" % (letter, *measured[path], template))
    os.makedirs(args.out, exist_ok=True)
    with open(os.path.join(args.out, "muzzles.txt"), "w", encoding="utf-8") as out:
        out.write("\n".join(lines) + "\n")
    print(f"{sum(line.startswith('deck') for line in lines)} decks, {len(measured) - missing} cannon models"
          f" ({missing} not in the game) -> {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
