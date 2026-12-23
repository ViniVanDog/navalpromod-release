#!/usr/bin/env python3
"""Extract the client's combat tables for the battle server.

Writes plain-text files under extracted/combat/ (game-derived, untracked):

  damage_settings.txt  DamageSystemSettings: every float, array, vector and
                       AnimationCurve (curve arrays as name[index]).
  projectiles.txt      the client Database MonoBehaviour: AvailableProjectiles
                       (multipliers, curves, per-cannon-type trajectory data),
                       bullet-switch reload multipliers, cannon types.
  internal/<Template>.txt
                       ShipComplexColliders: each ship template's internal
                       colliders (children named after their SlotId) in ship
                       space, as box/mesh/tri records like extract_ships.py.

    .venv-extract/bin/python tools/extract/extract_combat_data.py

Record formats:

    value <name> <number>
    vector <name> <x> <y>
    array <name> <count> <values...>
    curve <name> <key count> (<time> <value> <in slope> <out slope>)*
    projectile <index> <name> <damageType> <holdType> <reload> <dispersion>
               <damage> <speed> <penetration> <density> <crew min> <crew max>
               <sail visual size>
    pcurve <index> <curve name> <key count> (<time> <value> <in> <out>)*
    trajectory <index> <type count> <cannon types...> <fire power> <fly time>
               <fire power loss> <gravity>
    switch <source bullet> <destination bullet> <reload multiplier>
    cannontype <index> <name>
"""

import argparse
import os
import sys

import UnityPy
from UnityPy.helpers.TypeTreeGenerator import TypeTreeGenerator

from extract_ships import collider_records, managed_dll_folder


def curve_line(prefix, name, curve):
    keys = curve["m_Curve"]
    values = " ".join(f"{k['time']:.6f} {k['value']:.6f} {k['inSlope']:.6f} {k['outSlope']:.6f}"
                      for k in keys)
    return f"{prefix} {name} {len(keys)} {values}".rstrip()


def is_curve(value):
    return isinstance(value, dict) and "m_Curve" in value


def settings_lines(tree):
    lines = []
    for name, value in tree.items():
        if name.startswith("m_"):
            continue
        if is_curve(value):
            lines.append(curve_line("curve", name, value))
        elif isinstance(value, list) and value and is_curve(value[0]):
            for index, curve in enumerate(value):
                lines.append(curve_line("curve", f"{name}[{index}]", curve))
        elif isinstance(value, list):
            lines.append(f"array {name} {len(value)} " + " ".join(f"{v:.6f}" for v in value))
        elif isinstance(value, dict) and set(value) == {"x", "y"}:
            lines.append(f"vector {name} {value['x']:.6f} {value['y']:.6f}")
        elif isinstance(value, (int, float)):
            lines.append(f"value {name} {float(value):.6f}")
    return lines


def projectile_lines(tree):
    lines = []
    for index, p in enumerate(tree["AvailableProjectiles"]):
        crew = p["crewDamageRange"]
        lines.append(
            f"projectile {index} {p['name'].replace(' ', '_')} {p['damageType']} {p['holdType']} "
            f"{p['reloadMultiplier']:.6f} {p['dispersionMultiplier']:.6f} "
            f"{p['damageMultiplier']:.6f} {p['speedMultiplaier']:.6f} "
            f"{p['penetrationAmmoTypeDegradation']:.6f} {p['density']:.6f} "
            f"{crew['x']:.6f} {crew['y']:.6f} {p['sailsVisualDamageSizeMulitiplier']:.6f}")
        for name in ("degradationCurve", "ClientRicochetCurve",
                     "ServerNotPenetratedDamageByAngleCurve"):
            lines.append(curve_line("pcurve", f"{index} {name}", p[name]))
        for trajectory in p["trajectoryData"]:
            types = trajectory["forCannonTypes"]
            lines.append(
                f"trajectory {index} {len(types)} " + " ".join(str(t) for t in types) +
                f" {trajectory['firePowerMultiplier']:.6f} "
                f"{trajectory['forwardFlyTimeMultiplier']:.6f} "
                f"{trajectory['firePowerLossMultiplier']:.6f} "
                f"{trajectory['gravityMulMultiplier']:.6f}")
    for switch in tree["SwitchMultipliers"]:
        lines.append(f"switch {switch['sourceBulletType']} {switch['destBulletType']} "
                     f"{switch['reloadMultiplier']:.6f}")
    for index, cannon_type in enumerate(tree.get("CannonTypes", [])):
        lines.append(f"cannontype {index} {cannon_type['name'].replace(' ', '_')}")
    return lines


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--game-root", default=".")
    parser.add_argument("--out", default="extracted/combat")
    args = parser.parse_args()

    env = UnityPy.load(os.path.join(args.game_root, "Client_Data", "resources.assets"))
    generator = TypeTreeGenerator(env.assets[0].unity_version)
    generator.load_local_dll_folder(managed_dll_folder(args.game_root))
    env.typetree_generator = generator
    objects = {obj.path_id: obj for obj in env.objects}

    settings = database = complex_colliders = None
    for obj in env.objects:
        if obj.type.name != "MonoBehaviour":
            continue
        try:
            tree = obj.read_typetree()
        except Exception:
            continue
        if "ArmorThicknessDegradatation" in tree:
            settings = tree
        elif "AvailableProjectiles" in tree:
            database = tree
        elif "ShipsColliders" in tree:
            complex_colliders = tree
    if settings is None or database is None or complex_colliders is None:
        print("DamageSystemSettings, Database or ShipComplexColliders not found", file=sys.stderr)
        return 1

    os.makedirs(os.path.join(args.out, "internal"), exist_ok=True)
    with open(os.path.join(args.out, "damage_settings.txt"), "w", encoding="ascii") as out:
        out.write("\n".join(settings_lines(settings)) + "\n")
    with open(os.path.join(args.out, "projectiles.txt"), "w", encoding="ascii") as out:
        out.write("\n".join(projectile_lines(database)) + "\n")

    written = 0
    for element in complex_colliders["ShipsColliders"]:
        template = element["ShipTemplateName"]["Template"]
        prefab = objects.get(element["ColliderPrefab"]["m_PathID"])
        if not template or prefab is None:
            continue
        lines = [f"template {template}"]
        lines.extend(collider_records(objects, prefab.read(), keep_triggers=True))
        with open(os.path.join(args.out, "internal", f"{template}.txt"), "w",
                  encoding="ascii") as out:
            out.write("\n".join(lines) + "\n")
        written += 1
    print(f"damage settings, {len(database['AvailableProjectiles'])} projectiles, "
          f"{written} internal collider sets -> {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
