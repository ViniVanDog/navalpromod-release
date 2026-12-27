using System.Collections.Generic;
using NavalAction.Client.Battle;
using NavalAction.Client.Battle.CameraShipSystem;
using NavalAction.Client.Battle.Ship;
using NavalAction.Common.Data.Ship;
using UnityEngine;

namespace Promod.Client
{
    // Whose eyes a demo is watched through: the recorder's (as it opens), a
    // camera round any ship of either side, or one that flies free.
    internal static class DemoCamera
    {
        internal enum View { Eyes, Follow, Free }

        private const float Least = 15f, Most = 1500f, Low = 1.5f;
        private static float across, up, distance;
        private static Vector3 at;
        private static int followed;

        internal static View Now { get; private set; }

        internal static void Reset() { Now = View.Eyes; followed = 0; distance = 120f; up = 15f; }

        // The followed ship, or null while watching through the recorder's eyes or flying.
        internal static ClientShipController Followed { get { return Now == View.Follow ? DemoView.Ship(followed) : null; } }

        internal static void Set(View view)
        {
            if (view == Now || view == View.Eyes && DemoPlayer.Eyeless) return;
            Transform camera = CameraMainCache.Camera.transform;
            Vector3 turned = camera.eulerAngles;
            across = turned.y;
            up = Mathf.DeltaAngle(0, turned.x);
            at = camera.position;
            if (view == View.Follow)
            {
                up = Mathf.Clamp(up, 5f, 60f);
                if (DemoView.Ship(followed) == null) followed = IngameHUDProvider.Instance.ClientShip == null ? 0 : IngameHUDProvider.Instance.ClientShip.SceneId;
                if (DemoView.Ship(followed) == null) Next(1);
            }
            Now = view;
        }

        // The next ship afloat: the recorder's side first, then the other.
        internal static void Next(int step)
        {
            List<ClientShipController> ships = new List<ClientShipController>();
            Dictionary<int, BaseEntity>.Enumerator each = BattleClient.Instance.GetClientShipsManager().EntitiesEnumerator;
            while (each.MoveNext())
            {
                ClientShipController ship = each.Current.Value as ClientShipController;
                if (ship != null && (ship.SceneId == followed || ship.GetShipStatus() != ShipStatus.DEATH)) ships.Add(ship);
            }
            if (ships.Count == 0) return;
            ships.Sort(delegate(ClientShipController a, ClientShipController b)
            {
                int side = Ours(b).CompareTo(Ours(a));
                return side != 0 ? side : a.SceneId.CompareTo(b.SceneId);
            });
            int now = ships.FindIndex(ship => ship.SceneId == followed);
            followed = ships[now < 0 ? 0 : (now + step + ships.Count) % ships.Count].SceneId;
        }

        internal static bool Ours(ClientShipController ship)
        {
            return ship.isSelfControlledShip || BattleClient.Instance.GetClientBattleInformationManager().IsPlayerInMyTeam(ship.SceneId);
        }

        // Every frame while a demo plays, in the game's input step; steer: no
        // menu or window has the mouse.
        internal static void Tick(bool steer)
        {
            if (steer)
            {
                if (Input.GetKeyDown(KeyCode.Alpha1)) Set(View.Eyes);
                if (Input.GetKeyDown(KeyCode.Alpha2)) Set(View.Follow);
                if (Input.GetKeyDown(KeyCode.Alpha3)) Set(View.Free);
                int step = Input.GetMouseButtonDown(0) ? 1 : Input.GetMouseButtonDown(1) ? -1 : 0;
                if (step != 0 && Now != View.Free) { if (Now == View.Eyes) Set(View.Follow); Next(step); }
            }
            if (Now == View.Eyes && DemoPlayer.Eyeless) Set(View.Follow);
            if (Now == View.Eyes) return;
            CameraManager cameras = CameraManager.Instance;
            if (steer && !cameras.FreezeCamera)
            {
                across += Input.GetAxis("Mouse X") * 2f;
                up = Mathf.Clamp(up + Input.GetAxis("Mouse Y") * (GlobalSettings.InvertedCamera ? 2f : -2f), -85f, 85f);
            }
            Quaternion turned = Quaternion.Euler(up, across, 0);
            if (Now == View.Follow)
            {
                ClientShipController ship = Followed;
                // Sunk and gone: from where it was, on to the next.
                if (ship == null) { Next(1); ship = Followed; if (ship == null) return; }
                if (steer) distance = Mathf.Clamp(distance * Mathf.Pow(0.3f, Input.GetAxis("Mouse ScrollWheel")), Least, Most);
                at = ship.transform.position + Vector3.up * 12f - turned * Vector3.forward * distance;
            }
            else if (steer)
            {
                Vector3 move = new Vector3(Axis(KeyCode.D, KeyCode.A), Axis(KeyCode.E, KeyCode.Q), Axis(KeyCode.W, KeyCode.S));
                float speed = Input.GetKey(KeyCode.LeftShift) ? 300f : 60f;
                at += turned * move * speed * Time.unscaledDeltaTime;
            }
            at.y = Mathf.Max(at.y, Low);
            CameraMainCache.Camera.transform.position = at;
            CameraMainCache.Camera.transform.rotation = turned;
            DemoView.Seen(cameras);
        }

        private static float Axis(KeyCode more, KeyCode less) { return (Input.GetKey(more) ? 1f : 0f) - (Input.GetKey(less) ? 1f : 0f); }
    }
}
