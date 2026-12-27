using System;

namespace Promod.Client
{
    // What a captain's own helm messages say (AimReport): the side being aimed,
    // where its guns are, the helm and the sails, and where they looked. It is
    // all a server's demo knows of a captain's aim. No Unity.
    internal struct DemoAim
    {
        // ShipsManager, SHIP_INPUT and InputContent's fields as the game packs them.
        internal const int Size = 2 + AimReport.Stock + AimReport.More;

        internal byte Side, Sail;
        internal float Helm, UpScaled, Across, Up;   // Up: degrees

        internal static bool Take(byte[] data, out DemoAim aim)
        {
            aim = new DemoAim();
            if (data == null || data.Length != Size || data[0] != 1 || data[1] != 10 || (data[16] & 0x80) == 0) return false;
            aim.Side = (byte)(data[16] >> 4 & 7); aim.Sail = data[6];
            aim.Helm = BitConverter.ToSingle(data, 2); aim.UpScaled = BitConverter.ToSingle(data, 11); aim.Across = BitConverter.ToInt16(data, 25) / 16000f;
            aim.Up = BitConverter.ToInt16(data, 28) / 360f;
            // A file may say anything. The height is a share of what the guns can do.
            return aim.Side <= 4 && aim.Sail <= 4 && aim.Helm >= -1.01f && aim.Helm <= 1.01f && aim.UpScaled >= -0.01f && aim.UpScaled <= 1.01f;
        }
    }
}
