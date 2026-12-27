using System;
using System.Reflection;
using NavalAction.Client.Battle;
using NavalAction.Client.Battle.CameraShipSystem;
using NavalAction.Client.Battle.Manager;
using NavalAction.Client.Battle.Ship;
using NavalAction.Common.Battle.Ship;
using NavalAction.Common.Data.Ship;
using UnityEngine;

namespace Promod.Client
{
    // The recorder's own view (DemoLook), read from the game at the end of its
    // input step each frame and, in playback, put back in that step's place:
    // the game then draws the same crosshair, arc of fire, gun panel and
    // spyglass over the same picture.
    internal static class DemoView
    {
        private const BindingFlags Hidden = BindingFlags.Instance | BindingFlags.NonPublic;
        private static FieldInfo Of(Type type, string member) { return type.GetField(HiddenMembers.Name(member), Hidden); }
        private static readonly FieldInfo Side = Of(typeof(ClientShipInput), HiddenMembers.InputSide), Decks = Of(typeof(ClientShipInput), HiddenMembers.InputDecks),
            Sail = Of(typeof(ClientShipInput), HiddenMembers.InputSail), Crosshair = Of(typeof(ClientShipInput), HiddenMembers.InputCrosshair),
            Up = Of(typeof(ClientShipInput), HiddenMembers.InputUp), UpScaled = Of(typeof(ClientShipInput), HiddenMembers.InputUpScaled),
            Across = Of(typeof(ClientShipInput), HiddenMembers.InputAcross), Shown = Of(typeof(ClientFireZone), HiddenMembers.ArcShown),
            Spread = Of(typeof(FireZone), HiddenMembers.ArcSpread), Frustum = Of(typeof(CameraManager), HiddenMembers.CameraFrustum);
        private static readonly Action<ClientShipInput> Angles = (Action<ClientShipInput>)Delegate.CreateDelegate(typeof(Action<ClientShipInput>),
            typeof(ClientShipInput).GetMethod(HiddenMembers.Name(HiddenMembers.InputAngles), Hidden));

        private static DemoLook.Camera Mode(CameraManager cameras)
        {
            if (cameras.IsDebugControllerActive()) return DemoLook.Camera.Flying;
            CameraState state = cameras.ActiveCameraState;
            if (state is CameraMortarAimingState) return DemoLook.Camera.Mortar;
            if (state is CameraAimingState) return DemoLook.Camera.Aiming;
            if (state is CameraFiringState) return DemoLook.Camera.Firing;
            if (state is CameraSpyGlassState) return DemoLook.Camera.Spyglass;
            if (state is CameraInAimingFreeState) return DemoLook.Camera.AimingFree;
            if (state is CameraDeathState) return DemoLook.Camera.Death;
            return state is CameraFreeState ? DemoLook.Camera.Free : DemoLook.Camera.None;
        }

        // Where the captain looks: off his bow to starboard and above the horizon,
        // degrees; how high his eyes are above the sea; the view's angle. In the
        // aiming views it is the camera's own aim, which the guns follow in this
        // very frame; the picture is only turned to it at the frame's end.
        internal static DemoLook.Camera Eyes(ClientShipController ship, out float direction, out float up, out float height, out float fov)
        {
            direction = up = height = fov = 0f;
            CameraManager cameras = CameraManager.Instance; Camera camera = CameraMainCache.Camera;
            if (cameras == null || camera == null) return DemoLook.Camera.None;
            DemoLook.Camera mode = Mode(cameras);
            Vector3 at = camera.transform.position; Quaternion facing = camera.transform.rotation;
            CameraAimingState aiming = mode == DemoLook.Camera.Flying ? null : cameras.ActiveCameraState as CameraAimingState;
            if (aiming != null)
            {
                aiming.GetPositionOwnRootSpace(out at, out facing);
                at = CameraState.CalculatePositionInNewSpace(at, aiming.RootTransform, null);
                facing = CameraState.CalculateRotationInNewSpace(facing, aiming.RootTransform, null);
            }
            Vector3 to = facing * Vector3.forward, bow = ship.transform.forward;
            direction = (Mathf.Atan2(to.x, to.z) - Mathf.Atan2(bow.x, bow.z)) * Mathf.Rad2Deg;
            up = Mathf.Asin(Mathf.Clamp(to.y, -1f, 1f)) * Mathf.Rad2Deg;
            height = at.y; fov = camera.fieldOfView;
            return mode;
        }

        // The aiming camera's own look in the world, and whether the picture is
        // still on its way to it; false in other views.
        internal static bool Aim(out Vector3 look, out bool changing)
        {
            look = Vector3.zero; changing = false;
            CameraManager cameras = CameraManager.Instance;
            if (cameras == null || cameras.IsDebugControllerActive()) return false;
            CameraAimingState aiming = cameras.ActiveCameraState as CameraAimingState;
            if (aiming == null) return false;
            Vector3 at; Quaternion facing;
            aiming.GetPositionOwnRootSpace(out at, out facing);
            look = CameraState.CalculateRotationInNewSpace(facing, aiming.RootTransform, null) * Vector3.forward;
            changing = cameras.GetTransitionState() < 1f;
            return true;
        }

        internal static ClientShipController Ship(int id)
        {
            return id == 0 || BattleClient.Instance == null ? null : BattleClient.Instance.GetClientShipsManager().GetEntity(id) as ClientShipController;
        }

        internal static bool Now(ClientShipInput input, out DemoLook look)
        {
            look = new DemoLook();
            CameraManager cameras = CameraManager.Instance;
            Camera camera = CameraMainCache.Camera;
            IngameHUDProvider hud = IngameHUDProvider.Instance;
            ClientEnvironmentManager sea = BattleClient.Instance == null ? null : BattleClient.Instance.GetClientEnvironmentManager();
            if (cameras == null || camera == null || hud == null || sea == null) return false;
            ClientShipController ship = hud.ClientShip, watched = hud.SpectatedShip;
            look.Mode = Mode(cameras);
            look.Water = sea.GetWaterTime();
            look.Target = hud.TargetShip == null ? 0 : hud.TargetShip.SceneId;
            look.Watched = watched == null ? 0 : watched.SceneId;
            ClientShipController from = look.Mode == DemoLook.Camera.Flying ? null : look.Mode == DemoLook.Camera.Death && watched != null ? watched : ship;
            look.From = from == null ? 0 : from.SceneId;
            Vector3 at = camera.transform.position - (from == null ? Vector3.zero : from.transform.position);
            Quaternion facing = camera.transform.rotation;
            look.X = at.x; look.Y = at.y; look.Z = at.z;
            look.Qx = facing.x; look.Qy = facing.y; look.Qz = facing.z; look.Qw = facing.w;
            look.Fov = camera.fieldOfView;
            if (cameras.ActiveCameraState != null) look.Zoom = cameras.ActiveCameraState.SpyglassZoom;
            look.Side = (byte)input.GetCurrentSide();
            look.Decks = (ushort)Decks.GetValue(input);
            CameraAimingState aiming = cameras.ActiveCameraState as CameraAimingState;
            CameraFiringState firing = cameras.ActiveCameraState as CameraFiringState;
            look.CameraSide = (byte)(aiming != null ? aiming.MySide : firing != null ? firing.MySide : SIDE.FrontSide);
            look.Sail = (byte)input.SailState;
            if (input.CanDrawCrosshair) look.Flags |= DemoLook.Crosshair;
            look.AimUp = input.FireZoneTargetVerticalAngle; look.AimUpScaled = (float)UpScaled.GetValue(input); look.AimAcross = input.FireZoneTargetScaledHorizontalAngle;
            if (ship == null) return true;
            look.Helm = ship.TurnSideInput;
            look.FiringMode = (byte)ship.CurrentFiringMode; look.SectorMode = (byte)ship.SectorLockedMode;
            FireZone arc = ship.FireZone == null ? null : ship.FireZone.ActiveFireZone;
            if (arc == null) return true;
            if ((bool)Shown.GetValue(ship.FireZone)) look.Flags |= DemoLook.Arc;
            look.Zone = (byte)arc.ZoneSide;
            look.GunsUp = arc.smoothedZoneVerticalAngle; look.GunsAcross = arc.smoothedZoneScaledHorizontalAngle;
            look.GunsWidth = arc.smoothedZoneHorizontalSectorWidthAlpha; look.Spread = (float)Spread.GetValue(arc);
            return true;
        }

        // The recorder's orders and aim; eyes: his camera too. Without them the
        // watcher has a camera of his own (DemoCamera) and no arc is drawn.
        internal static void Show(ClientShipInput input, DemoLook look, bool eyes)
        {
            CameraManager cameras = CameraManager.Instance;
            IngameHUDProvider hud = IngameHUDProvider.Instance;
            if (cameras == null || hud == null) return;
            ClientShipController ship = hud.ClientShip;
            Side.SetValue(input, (SIDE)look.Side);
            Decks.SetValue(input, look.Decks);
            Sail.SetValue(input, (eSAIL_STATE)look.Sail);
            Up.SetValue(input, look.AimUp); UpScaled.SetValue(input, look.AimUpScaled); Across.SetValue(input, look.AimAcross);
            Crosshair.SetValue(input, eyes && (look.Flags & DemoLook.Crosshair) != 0);
            Switch(cameras, eyes ? look.Mode : ship == null ? DemoLook.Camera.Death : DemoLook.Camera.Free, (SIDE)look.CameraSide);
            if (eyes)
            {
                Camera camera = CameraMainCache.Camera;
                ClientShipController from = Ship(look.From);
                camera.transform.position = new Vector3(look.X, look.Y, look.Z) + (from == null ? Vector3.zero : from.transform.position);
                camera.transform.rotation = new Quaternion(look.Qx, look.Qy, look.Qz, look.Qw);
                // SpyglassMode zooms from this right after, and takes the wheel off it.
                if (look.Mode == DemoLook.Camera.Spyglass && cameras.ActiveCameraState != null)
                    cameras.ActiveCameraState.SpyglassZoom = look.Zoom + Input.GetAxis("Mouse ScrollWheel") * 4f;
                hud.SpectatedShip = Ship(look.Watched);
                hud.TargetShip = Ship(look.Target);
            }
            Seen(cameras);
            if (ship == null) return;
            ship.VerticalAxis = look.Sail;
            ship.TurnSideInput = look.Helm;
            ship.SetHelm(look.Helm);
            ship.CurrentFiringMode = (FireLaunchTimeDistributionMode)look.FiringMode;
            ship.SectorLockedMode = (ClientShipController.ESectorLockedMode)look.SectorMode;
            ship.SetFireZoneTargetScaledVerticalAngle(look.AimUpScaled);
            if (ship.FireZone == null || ship.weaponManager == null || ship.GetShipInfo().decks == null) return;
            Angles(input);
            Arc(ship, look, eyes && (look.Flags & DemoLook.Arc) != 0
                && (look.Mode == DemoLook.Camera.Aiming || look.Mode == DemoLook.Camera.Mortar || look.Mode == DemoLook.Camera.Firing));
        }

        // No view recorded (a side taken out of a server's demo): the ships as
        // they were, and the captain's arc of fire from what he told the server.
        internal static void Bare(ClientShipInput input, bool aimed, DemoAim aim)
        {
            CameraManager cameras = CameraManager.Instance;
            IngameHUDProvider hud = IngameHUDProvider.Instance;
            if (cameras == null || hud == null) return;
            ClientShipController ship = hud.ClientShip;
            Crosshair.SetValue(input, false);
            Switch(cameras, ship == null ? DemoLook.Camera.Death : DemoLook.Camera.Free, SIDE.FrontSide);
            Seen(cameras);
            if (ship == null || !aimed) return;
            Side.SetValue(input, (SIDE)aim.Side);
            Sail.SetValue(input, (eSAIL_STATE)aim.Sail);
            ship.VerticalAxis = aim.Sail; ship.TurnSideInput = aim.Helm; ship.SetHelm(aim.Helm);
            ship.SetFireZoneTargetScaledVerticalAngle(aim.UpScaled);
            if (ship.FireZone == null || ship.weaponManager == null || ship.DeckStructure == null || ship.GetShipInfo().decks == null) return;
            Angles(input);
            DemoLook look = new DemoLook { Zone = aim.Side, Decks = (ushort)Decks.GetValue(input), GunsAcross = aim.Across,
                GunsUp = aim.Up,
                GunsWidth = ship.SectorLockedMode == ClientShipController.ESectorLockedMode.LockedFocusAuto ? 1f : 0f };
            // The spread is not told: the game works it out from how the guns moved.
            FireZone arc = ship.FireZone.GetFireZone((SIDE)aim.Side);
            if (arc != null) look.Spread = (float)Spread.GetValue(arc);
            Arc(ship, look, ship.GetShipStatus() == ShipStatus.ALIVE);
        }

        // The arc of fire where the guns were, not turned there by the game again.
        private static void Arc(ClientShipController ship, DemoLook look, bool shown)
        {
            int deck, cannon;
            SIDE side = (SIDE)look.Zone;
            ship.weaponManager.DetermineSingleShotDeckAndCannon(side, look.Decks, ship.CurrentFiringMode, out deck, out cannon);
            float focus = ship.SectorLockedMode == ClientShipController.ESectorLockedMode.UnlockedFocus100m ? 100f
                : ship.SectorLockedMode == ClientShipController.ESectorLockedMode.UnlockedFocus250m ? 250f : 0f;
            ship.FireZone.SetInput(side, deck, cannon, look.GunsUp, focus, look.GunsWidth, look.GunsAcross, true, look.Decks);
            FireZone arc = ship.FireZone.ActiveFireZone;
            if (arc == null) return;
            arc.smoothedZoneVerticalAngle = look.GunsUp; arc.smoothedZoneScaledHorizontalAngle = look.GunsAcross; arc.smoothedZoneHorizontalSectorWidthAlpha = look.GunsWidth;
            Spread.SetValue(arc, look.Spread);
            if (shown || (bool)Shown.GetValue(ship.FireZone)) ship.FireZone.ShowFireZone(shown);
        }

        private static void Switch(CameraManager cameras, DemoLook.Camera mode, SIDE side)
        {
            cameras.EnsureNonDebugControllerMode();
            CameraAimingState aiming = cameras.ActiveCameraState as CameraAimingState;
            if (Mode(cameras) == mode && (mode != DemoLook.Camera.Aiming || aiming.MySide == side)) return;
            cameras.ClearTransitionState();
            switch (mode)
            {
                case DemoLook.Camera.Aiming: cameras.ActivateAimingState(side, false); break;
                case DemoLook.Camera.Mortar: cameras.ActivateAimingState(SIDE.CentralSide, false); break;
                case DemoLook.Camera.Firing: cameras.ActivateFiringState(side); break;
                case DemoLook.Camera.Spyglass: cameras.ActivateSpyGlassState(); break;
                case DemoLook.Camera.AimingFree: cameras.ActivateInAimingFreeState(false); break;
                case DemoLook.Camera.Death: cameras.ActivateDeathCamera(); break;
                default: cameras.ActivateFreeState(false); break;
            }
            cameras.ClearTransitionState();
        }

        // The game leaves out what its camera can't see, by the frustum it kept.
        internal static void Seen(CameraManager cameras) { Frustum.SetValue(cameras, GeometryUtility.CalculateFrustumPlanes(CameraMainCache.Camera)); }
    }
}
