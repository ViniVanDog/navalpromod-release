using NavalAction.Client.Battle;
using NavalAction.Client.Battle.CameraShipSystem;
using NavalAction.Client.Battle.Ship;
using NavalAction.Common.Battle.Event;
using NavalAction.Common.Battle.Message;
using NavalAction.Common.Battle.Message.Content;
using NavalAction.Common.Battle.Message.Interface;
using NavalAction.Common.Battle.Ship;
using UnityEngine;

namespace Promod.Client
{
    // Tells the battle server where the guns point and where the captain looks
    // (AimReport), for its limits on both. Its hooks: patcher/PromodPatches.cs.
    public static class GunAim
    {
        // The stock helm message with the report behind it.
        private sealed class Content : IBattleMessageContent
        {
            internal InputContent Stock;
            internal AimReport Aim;
            public void Serialize(IArchive archive)
            {
                Stock.Serialize(archive);
                archive.Serialize(ref Aim.Camera);
                archive.Serialize(ref Aim.Up); archive.Serialize(ref Aim.Wanted);
                archive.Serialize(ref Aim.Look); archive.Serialize(ref Aim.LookUp);
                archive.Serialize(ref Aim.Height); archive.Serialize(ref Aim.Fov);
            }
        }

        private static readonly Content packet = new Content();
        private static ClientShipController _ship;
        private static int _frame = -1;
        private static bool filled;

        private static readonly Eyesight eyes = new Eyesight();
        internal static float WorstOff { get { return eyes.Worst; } }
        private static bool watching;

        private static void See()
        {
            if (!watching) { watching = true; Camera.onPostRender += Drawn; }
            Vector3 look; bool changing;
            if (DemoView.Aim(out look, out changing)) eyes.Looked(Time.frameCount, Time.realtimeSinceStartup, look.x, look.y, look.z, changing);
            else eyes.Elsewhere();
        }

        // The picture's direction from the matrix it was drawn with.
        private static void Drawn(Camera camera)
        {
            if (camera != CameraMainCache.Camera) return;
            Vector3 look; bool changing;
            if (!DemoView.Aim(out look, out changing)) return;
            Vector4 back = camera.worldToCameraMatrix.GetRow(2);
            eyes.Drawn(Time.frameCount, Time.realtimeSinceStartup, -back.x, -back.y, -back.z, look.x, look.y, look.z);
        }

        // ClientShipController.SendInputContent, before the message is packed.
        public static void Report(ClientShipController ship, InputContent content)
        {
            filled = false;
            if (!ship.isSelfControlledShip) return;
            _ship = ship;
            packet.Stock = content;
            FireZone zone = Zone(ship);
            if (zone == null) return;
            _frame = Time.frameCount;
            Fill(ship, zone, 0);
            filled = true;
        }

        // In the place of PackContent there.
        public static void Pack(UniversalMessage message, InputContent content)
        {
            if (filled && content == packet.Stock) message.PackContent(packet);
            else message.PackContent(content);
        }

        // The end of ClientShipInput.UpdateInput. With the chat or a window
        // open the game sends no helm message, but the guns go on turning to
        // where the captain looks: the last message goes out again with
        // the new aim (its helm and sails are what the server has anyway).
        public static void AfterInput(ClientShipController ship)
        {
            DemoHooks.Looked(BattleClient.Instance.GetClientShipInput());
            See();
            if (ship == null || ship != _ship || _frame == Time.frameCount || packet.Stock == null) return;
            FireZone zone = Zone(ship);
            if (zone == null) return;
            AimReport last = packet.Aim;
            byte flags = packet.Stock.aiming;
            short angle = packet.Stock.smoothedFireZoneScaledHorizontalAngle;
            Fill(ship, zone, 0);
            packet.Stock.fire1 = 0;
            if (packet.Stock.aiming == flags && packet.Stock.smoothedFireZoneScaledHorizontalAngle == angle && packet.Aim.Same(last)) return;
            Send(ship, RakNet.PacketReliability.UNRELIABLE);
        }

        // ClientShipsManager.SendEventImpl: before a shot goes out, where the
        // guns it is fired from are, on the same ordered channel. The server
        // fires from there.
        public static void Event(EventContent content)
        {
            if (content == null || content.EventType != EventRPCType.FIRE || _ship == null || packet.Stock == null || content.ShipSceneID != _ship.SceneId) return;
            FireZone zone = Zone(_ship);   // the side fired, whichever is being aimed
            if (zone == null) return;
            Told(_ship, zone, keys == (int)zone.ZoneSide ? (byte)(AimReport.Shot | AimReport.Keys) : AimReport.Shot);
            keys = -1;
        }

        private static FireZone Zone(ClientShipController ship) { return ship.FireZone == null ? null : ship.FireZone.ActiveFireZone; }

        // ClientShipInput.MakeForceFire, the full broadside keys: they put a side
        // straight out and to the height it was last aimed at, whatever is being
        // aimed now. With nothing loaded no shot says so: tell the server anyway.
        private static int keys = -1;
        public static void Broadside(SIDE side) { keys = (int)side; }
        public static void BroadsideDone()
        {
            int side = keys; keys = -1;
            if (side < 0 || _ship == null || _ship.FireZone == null || packet.Stock == null) return;
            FireZone zone = _ship.FireZone.GetFireZone((SIDE)side);
            if (zone != null) Told(_ship, zone, AimReport.Keys);
        }

        private static void Told(ClientShipController ship, FireZone zone, byte why)
        {
            InputContent stock = packet.Stock;
            byte flags = stock.aiming; short angle = stock.smoothedFireZoneScaledHorizontalAngle; float at = stock.interpolatorTime; AimReport aim = packet.Aim;
            Fill(ship, zone, why);
            Send(ship, RakNet.PacketReliability.RELIABLE_ORDERED);
            stock.aiming = flags; stock.smoothedFireZoneScaledHorizontalAngle = angle; stock.interpolatorTime = at; packet.Aim = aim;
        }

        private static void Send(ClientShipController ship, RakNet.PacketReliability how)
        {
            UniversalMessage message = UniversalMessagePool.Instance.GetTypedItem();
            message.messageHandler = MessageHandler.ShipsManager;
            message.messageAction = MessageAction.SHIP_INPUT;
            message.PackContent(packet);
            ship.clientBattleInformationManager.GetBattleClient().GetConnectionManager().SendData(message, how);
            UniversalMessagePool.Instance.ReturnItemToPool(message);
        }

        private static void Fill(ClientShipController ship, FireZone zone, byte why)
        {
            InputContent content = packet.Stock;
            int side = (int)zone.ZoneSide;
            content.aiming = AimReport.Flags((content.aiming & 1) != 0, side);
            content.smoothedFireZoneScaledHorizontalAngle = AimReport.Angle(zone.smoothedZoneScaledHorizontalAngle);
            // The report's own clock, to drop one overtaken on the way.
            content.interpolatorTime = Time.realtimeSinceStartup;
            AimReport aim = new AimReport();
            aim.Up = AimReport.Degrees(zone.smoothedZoneVerticalAngle); aim.Wanted = AimReport.Degrees(zone.zoneTargetVerticalAngle);
            float direction, high, height, fov;
            DemoLook.Camera mode = DemoView.Eyes(ship, out direction, out high, out height, out fov);
            aim.Camera = (byte)((byte)mode | why | (zone.zoneMoveToTargetAngle && (why & AimReport.Keys) == 0 ? AimReport.Turning : 0)
                | (eyes.Unseen(Time.realtimeSinceStartup) ? AimReport.Unseen : 0));
            aim.Look = AimReport.Direction(direction); aim.LookUp = AimReport.Degrees(high);
            aim.Height = AimReport.Centimetres(height); aim.Fov = (byte)Mathf.Clamp(fov, 0f, 255f);
            packet.Aim = aim;
        }
    }
}
