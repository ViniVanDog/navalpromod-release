#!/usr/bin/env python3
"""Extract every ship's battle model data from the client's resources.assets.

The battle server needs per-hull data that the game ships only inside Unity
prefabs: the `Client<visual>` DeckStructure (deck order, sides, slots, aim
origins and cannon locators, which FIRE / FIRE_BULLET address by index) and
the `OpenWorld<visual>` SimpleWavePitching (hull size, waterline and wave
response). This dev-only tool reads those prefabs with UnityPy and writes one
plain-text `<visual>.ship` per hull; the server reads them like it reads
Database/ XML and never loads game DLLs. The output is game-derived, so it
stays untracked.

    python -m venv .venv-extract
    .venv-extract/bin/pip install UnityPy TypeTreeGeneratorAPI
    .venv-extract/bin/python tools/extract/extract_ships.py           # every hull
    .venv-extract/bin/python tools/extract/extract_ships.py De_Ruyter # just one

Ship file format (one record per line, ship-space metres, Unity axes):

    visual <name>
    size <x> <y> <z> <waterline offset>
    wave <roll> <pitch> <height> <ascending> <descending>
    hull <length> <width> <height> <surface height> <shipSize x> <shipSize y>
    mast <index> <type> <control> <max angle> <weight> <torque weight> <curve type> <dir curve> <spanker torque>
    curve <mast index> <name> <key count> (<time> <value> <in slope> <out slope>)*
    deck <index> <side> <slot name> <cannon count>
    aim <deck index> <x> <y> <z>
    cannon <deck index> <cannon index> <x> <y> <z> <qx> <qy> <qz> <qw>
    sail <mast index> <sail index> <collider name> <centre xyz>
    section <mast index> <section index> <hp attribute> <collider name> <centre xyz>
    box <name> <layer> <parent> <centre xyz> <half axis 1 xyz> <half axis 2 xyz> <half axis 3 xyz>
    mesh <name> <layer> <parent> <triangle count>, followed by that many
    tri <a xyz> <b xyz> <c xyz>

`size`/`wave` are the open-world SimpleWavePitching ShipSize (beam, height,
length; about 2-2.7x the battle hull), WaterLineOffset and its interpolation
speeds; hulls without an OpenWorld prefab have none. `hull` is the battle
prefab's BaseShipController HullLength/HullWidth/HullHeight/SurfaceHullHeight
and shipSize (beam, length). `mast`/`curve` are the ClientShip Masts list
(BaseMast: MAST_TYPE, MAST_CONTROLL_TYPE, yard limit, sail and torque
weights, EWindToSailCurveType and its AnimationCurves with Hermite slopes).
`sail` ties ClientShip Masts[mast].Sails[sail] (the indices SYNC_SAIL_HP
addresses) to its SailCollider, and `section` ties BaseShip
RealMasts[mast].Sections[section] (SYNC_MAST_HP) to its MastCollider and its
MastType, the MAST module attribute holding its hit points; both carry the
collider's ship-space centre because collider names repeat.
`box`/`mesh` are the BoxColliders and convex MeshColliders in ship space:
layer 16 hull/armour (HULL_COLLISION, ARMOR_*), 9 crew, 28 sails (on yards,
rest pose), 29 mast sections. Deck index is the DeckStructure array order
(WeaponManager.InitWeaponManager assigns StructureDeckIndex from it); side is
SIDE (0 front, 1 right, 2 left, 3 back, 4 central). `aim` is the deck's
FireZoneCameraAimingStatePositionShipSpace. Cannon positions are the prefab
`Locator` transforms brought into prefab-root space; the gun model's "shot" child offset is not applied.
`index.txt` lists every written visual with its deck and cannon counts.
"""

import argparse
import os
import sys
import tempfile

import UnityPy
from UnityPy.helpers.TypeTreeGenerator import TypeTreeGenerator


def managed_dll_folder(game_root: str) -> str:
    """Return a folder holding one copy of each client assembly.

    The local install keeps patcher backups (*.bak.dll, *.pristine.dll) next to
    Assembly-CSharp.dll, and the type-tree generator rejects duplicate assembly
    names. Prefab data must be read with the shipped (pristine) types.
    """
    managed = os.path.join(game_root, "Client_Data", "Managed")
    folder = tempfile.mkdtemp(prefix="na-managed-")
    pristine = os.path.join(managed, "Assembly-CSharp.pristine.dll")
    for name in os.listdir(managed):
        if not name.endswith(".dll") or name.endswith(".bak.dll") or name.endswith(".pristine.dll"):
            continue
        # Other patcher leftovers (NavalAction.X.failed-<change>.dll) repeat
        # an assembly name too.
        if any(segment.startswith(("failed-", "pre-", "before-")) for segment in name.split(".")):
            continue
        source = os.path.join(managed, name)
        if name == "Assembly-CSharp.dll" and os.path.exists(pristine):
            source = pristine
        os.symlink(os.path.abspath(source), os.path.join(folder, name))
    return folder


def quat_mul(a, b):
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return (aw * bx + ax * bw + ay * bz - az * by,
            aw * by - ax * bz + ay * bw + az * bx,
            aw * bz + ax * by - ay * bx + az * bw,
            aw * bw - ax * bx - ay * by - az * bz)


def quat_rotate(q, v):
    x, y, z, _ = quat_mul(quat_mul(q, (v[0], v[1], v[2], 0.0)), (-q[0], -q[1], -q[2], q[3]))
    return (x, y, z)


def to_root_space(objects, parent_id, position, rotation):
    """Apply the parent chain of a VirtualTransform to reach prefab-root space.

    The root's own transform is excluded: the server places the ship root.
    """
    transform = objects[parent_id].read()
    while transform.m_Father.path_id != 0:
        s, r, t = transform.m_LocalScale, transform.m_LocalRotation, transform.m_LocalPosition
        q = (r.x, r.y, r.z, r.w)
        scaled = (position[0] * s.x, position[1] * s.y, position[2] * s.z)
        rotated = quat_rotate(q, scaled)
        position = (rotated[0] + t.x, rotated[1] + t.y, rotated[2] + t.z)
        rotation = quat_mul(q, rotation)
        transform = transform.m_Father.read()
    return position, rotation


def transform_of(game_object):
    for component in game_object.m_Component:
        pointer = component.component if hasattr(component, "component") else component[1]
        if pointer.deref().type.name == "Transform":
            return pointer
    return None


def walk(game_object):
    """Yield every GameObject under (and including) a prefab root."""
    yield game_object
    transform = transform_of(game_object).read()
    for child in transform.m_Children:
        yield from walk(child.read().m_GameObject.read())


def curve_record(owner, name, curve):
    keys = curve["m_Curve"]
    values = " ".join(f"{k['time']:.6f} {k['value']:.6f} {k['inSlope']:.6f} {k['outSlope']:.6f}"
                      for k in keys)
    return f"curve {owner} {name} {len(keys)} {values}".rstrip()


def collider_records(objects, root, keep_triggers=False):
    """Hit and collision volumes in ship space.

    Convex MeshColliders (hull, armour sides, crew) become triangle lists;
    BoxColliders (sails, mast sections, spyglass) become oriented boxes as a
    centre plus three half-extent axes. Each record names the collider's
    GameObject, its layer and its parent GameObject.
    """
    lines = []
    for game_object in walk(root):
        pointer = transform_of(game_object)
        transform = pointer.read()
        parent = (transform.m_Father.read().m_GameObject.read().m_Name
                  if transform.m_Father.path_id else "-")
        for component in game_object.m_Component:
            ref = component.component if hasattr(component, "component") else component[1]
            kind = ref.deref().type.name
            if kind not in ("BoxCollider", "MeshCollider"):
                continue
            collider = ref.deref().read_typetree()
            if (collider.get("m_IsTrigger") and not keep_triggers
                    and game_object.m_Layer not in (28, 29)):
                continue  # spyglass and other non-hit triggers
            def ship(point):
                return to_root_space(objects, pointer.path_id, point, (0.0, 0.0, 0.0, 1.0))[0]
            label = f"{game_object.m_Name} {game_object.m_Layer} {parent}"
            if kind == "BoxCollider":
                c, z = collider["m_Center"], collider["m_Size"]
                centre = (c["x"], c["y"], c["z"])
                world = ship(centre)
                axes = []
                for axis in range(3):
                    tip = list(centre)
                    tip[axis] += (z["x"], z["y"], z["z"])[axis] * 0.5
                    end = ship(tuple(tip))
                    axes.append(tuple(end[i] - world[i] for i in range(3)))
                values = " ".join(f"{v:.5f}" for v in (*world, *axes[0], *axes[1], *axes[2]))
                lines.append(f"box {label} {values}")
            else:
                from UnityPy.helpers.MeshHelper import MeshHandler
                mesh = ref.read().m_Mesh.read()
                handler = MeshHandler(mesh)
                handler.process()
                vertices = [ship(tuple(v)) for v in handler.m_Vertices]
                triangles = [t for submesh in handler.get_triangles() for t in submesh]
                lines.append(f"mesh {label} {len(triangles)}")
                for a, b, c in triangles:
                    values = " ".join(f"{v:.5f}" for v in (*vertices[a], *vertices[b], *vertices[c]))
                    lines.append(f"tri {values}")
    return lines


def box_collider_reference(objects, pointer):
    """Name and ship-space centre of the BoxCollider a PPtr points at."""
    if not isinstance(pointer, dict) or not pointer.get("m_PathID"):
        return None
    component = objects.get(pointer["m_PathID"])
    if component is None:
        return None
    collider = component.read_typetree()
    game_object = component.read().m_GameObject.read()
    transform = transform_of(game_object)
    c = collider["m_Center"]
    centre = to_root_space(objects, transform.path_id, (c["x"], c["y"], c["z"]),
                           (0.0, 0.0, 0.0, 1.0))[0]
    return f"{game_object.m_Name} " + " ".join(f"{v:.5f}" for v in centre)


def component_trees(game_object, keys):
    """Yield the type trees of the game object's scripts that hold all `keys`."""
    for component in game_object.m_Component:
        pointer = component.component if hasattr(component, "component") else component[1]
        obj = pointer.deref()
        if obj.type.name != "MonoBehaviour":
            continue
        try:
            tree = obj.read_typetree()
        except Exception:  # unrelated scripts whose types do not resolve
            continue
        if all(key in tree for key in keys):
            yield tree


def root_prefabs(env, prefix):
    """Map visual name -> root GameObject for prefabs named <prefix><visual>."""
    roots = {}
    for obj in env.objects:
        if obj.type.name != "GameObject":
            continue
        game_object = obj.read()
        name = game_object.m_Name
        if not name.startswith(prefix) or len(name) == len(prefix):
            continue
        transform = None
        for component in game_object.m_Component:
            pointer = component.component if hasattr(component, "component") else component[1]
            if pointer.deref().type.name == "Transform":
                transform = pointer.read()
                break
        if transform is not None and transform.m_Father.path_id == 0:
            roots[name[len(prefix):]] = game_object
    return roots


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("visuals", nargs="*", help="prefab visual names (default: every ship)")
    parser.add_argument("--game-root", default=".", help="folder holding Client_Data/")
    parser.add_argument("--out", default="extracted/ships")
    args = parser.parse_args()

    env = UnityPy.load(os.path.join(args.game_root, "Client_Data", "resources.assets"))
    generator = TypeTreeGenerator(env.assets[0].unity_version)
    generator.load_local_dll_folder(managed_dll_folder(args.game_root))
    env.typetree_generator = generator
    objects = {obj.path_id: obj for obj in env.objects}

    clients = root_prefabs(env, "Client")
    open_world = root_prefabs(env, "OpenWorld")
    visuals = args.visuals or sorted(clients)
    os.makedirs(args.out, exist_ok=True)

    written = []
    failures = 0
    for visual in visuals:
        if visual not in clients:
            print(f"{visual}: Client{visual} prefab not found", file=sys.stderr)
            failures += 1
            continue
        decks = next(component_trees(clients[visual], ("decks", "mainDeckIndices")), None)
        if decks is None:
            if args.visuals:  # asked for explicitly
                print(f"{visual}: no DeckStructure on Client{visual}", file=sys.stderr)
                failures += 1
            continue  # not a ship (UI and effect prefabs share the prefix)

        lines = [f"visual {visual}"]
        pitching = None
        if visual in open_world:
            pitching = next(component_trees(open_world[visual], ("ShipSize", "WaterLineOffset")),
                            None)
        if pitching is not None:
            size = pitching["ShipSize"]
            lines.append(f"size {size['x']:.6f} {size['y']:.6f} {size['z']:.6f} "
                         f"{pitching['WaterLineOffset']:.6f}")
            lines.append(f"wave {pitching['RollInterpolationSpeed']:.6f} "
                         f"{pitching['PitchInterpolationSpeed']:.6f} "
                         f"{pitching['HeightInterpolationSpeed']:.6f} "
                         f"{pitching['AscendingAcceleration']:.6f} "
                         f"{pitching['DescendingAcceleration']:.6f}")
        hull = next(component_trees(clients[visual], ("HullLength", "HullWidth", "shipSize")), None)
        if hull is not None:
            lines.append(f"hull {hull['HullLength']:.6f} {hull['HullWidth']:.6f} "
                         f"{hull['HullHeight']:.6f} {hull.get('SurfaceHullHeight', 0.0):.6f} "
                         f"{hull['shipSize']['x']:.6f} {hull['shipSize']['y']:.6f}")
        rig = next((tree["ship"] for tree in component_trees(clients[visual], ("ship",))
                    if isinstance(tree["ship"], dict) and "Masts" in tree["ship"]), None)
        for index, mast in enumerate(rig["Masts"] if rig else []):
            lines.append(f"mast {index} {mast['MastType']} {mast['MastControlType']} "
                         f"{mast['MaxAngle']} {mast['MastSailsWeight']:.6f} "
                         f"{mast['MastSailsTorqueWeight']:.6f} {mast['SailWindCurveType']} "
                         f"{int(mast['bUseSailToShipDirCurve'])} {int(mast['bAllowSpankerTorque'])}")
            for name in ("SailWindCurve", "SailToShipDirCurve", "TorqueWindCurve",
                         "AutoSkipperForwardForceWindCurve",
                         "AutoSkipperOptimalSailAngleWindCurveHalf0",
                         "AutoSkipperOptimalSailAngleWindCurveHalf1"):
                lines.append(curve_record(index, name, mast[name]))
        for index, mast in enumerate(rig["Masts"] if rig else []):
            for sail_index, sail in enumerate(mast.get("Sails") or []):
                # BaseShip.SetSailLevel uses these per-sail values; they are
                # required to reproduce the NOSTALGIA sail-area steps and
                # DEPOWER behaviour rather than scaling the whole mast.
                lines.append(
                    f"sailstate {index} {sail_index} "
                    f"{sail.get('RisingThreshold', 0.0):.6f} "
                    f"{int(sail.get('bIsRotatableSail', False))}")
                reference = box_collider_reference(objects, sail.get("SailCollider"))
                if reference is not None:
                    lines.append(f"sail {index} {sail_index} {reference}")
        for index, real_mast in enumerate((rig or {}).get("RealMasts") or []):
            for section_index, section in enumerate(real_mast.get("Sections") or []):
                reference = box_collider_reference(objects, section.get("MastCollider"))
                if reference is not None:
                    lines.append(f"section {index} {section_index} {section['MastType']} {reference}")
        for index, deck in enumerate(decks["decks"]):
            slot = deck["slotType"]["Value"]
            lines.append(f"deck {index} {deck['side']} {slot} {len(deck['cannons'])}")
        for index, deck in enumerate(decks["decks"]):
            aim = deck["FireZoneCameraAimingStatePositionShipSpace"]
            lines.append(f"aim {index} {aim['x']:.6f} {aim['y']:.6f} {aim['z']:.6f}")
        for index, deck in enumerate(decks["decks"]):
            for cannon_index, cannon in enumerate(deck["cannons"]):
                # Locators are VirtualTransforms relative to `parent`, usually
                # the prefab root but on some hulls (BrigMR) a child of it.
                # Combined-cannon decks (IsCombinedCannons) leave the Locator
                # at the parent's origin and store the gun in ShotLocator, the
                # muzzle that vanilla aims from (FireZone.CalcCannonPosition-
                # WorldSpaceFor) and tests for flooding (CheckDecksFlooding).
                locator = cannon["ShotLocator" if deck["IsCombinedCannons"] else "Locator"]
                p = locator["vPosition"]
                q = locator["vRotation"]
                (px, py, pz), (qx, qy, qz, qw) = to_root_space(
                    objects, locator["parent"]["m_PathID"], (p["x"], p["y"], p["z"]),
                    (q["x"], q["y"], q["z"], q["w"]))
                lines.append(
                    f"cannon {index} {cannon_index} {px:.6f} {py:.6f} {pz:.6f} "
                    f"{qx:.6f} {qy:.6f} {qz:.6f} {qw:.6f}")
        lines.extend(collider_records(objects, clients[visual]))
        path = os.path.join(args.out, f"{visual}.ship")
        with open(path, "w", encoding="ascii") as output:
            output.write("\n".join(lines) + "\n")
        cannons = sum(len(deck["cannons"]) for deck in decks["decks"])
        written.append(f"{visual} {len(decks['decks'])} {cannons} "
                       f"{'sized' if pitching is not None else 'unsized'}")
        print(f"{visual}: {len(decks['decks'])} decks, {cannons} cannons"
              f"{'' if pitching is not None else ', no OpenWorld size'} -> {path}")

    if not args.visuals:
        with open(os.path.join(args.out, "index.txt"), "w", encoding="ascii") as index:
            index.write("\n".join(written) + "\n")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
