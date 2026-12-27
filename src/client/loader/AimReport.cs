namespace Promod.Client
{
    // The aim report in every helm message (the battle server's
    // decode_aim_report): the side being turned, where its guns have got to,
    // and where the captain looks. The stock game sends the mortars' angle and
    // nothing of the rest.
    internal struct AimReport
    {
        // After the stock InputContent's 25 bytes.
        internal const int Stock = 25, More = 12;
        internal const byte Turning = 0x10, Shot = 0x20, Keys = 0x40, Unseen = 0x80;

        internal byte Camera;       // DemoLook.Camera and the bits above
        internal short Up, Wanted;  // the guns' height, and the one aimed for
        internal short Look, LookUp;
        internal ushort Height;     // the camera's, centimetres above the sea
        internal byte Fov;

        // InputContent.aiming: bit 0 the stock flag, bits 4 to 6 the side
        // (Naval's SIDE), bit 7 "there is a report".
        internal static byte Flags(bool aiming, int side)
        {
            if (side < 0 || side > 4) return (byte)(aiming ? 1 : 0);
            return (byte)(0x80 | (side << 4) | (aiming ? 1 : 0));
        }

        // How far the guns are turned, as the game scales it (1 is 90 degrees), 16000 to one.
        internal static short Angle(float scaled) { return Round(scaled * 16000f); }
        // A height, 360 to the degree, and a direction off the bow, 180 to it.
        internal static short Degrees(float up) { return Round(up * 360f); }
        internal static short Direction(float degrees)
        {
            if (float.IsNaN(degrees) || float.IsInfinity(degrees)) return 0;
            return Round((float)System.Math.IEEERemainder(degrees, 360.0) * 180f);
        }
        internal static ushort Centimetres(float metres) { return metres > 0f ? (ushort)System.Math.Min(65535f, metres * 100f + 0.5f) : (ushort)0; }

        private static short Round(float value)
        {
            if (float.IsNaN(value)) return 0;
            return value >= short.MaxValue ? short.MaxValue : value <= -short.MaxValue ? (short)-short.MaxValue : (short)System.Math.Round(value);
        }

        internal bool Same(AimReport other)
        {
            return Camera == other.Camera && Up == other.Up && Wanted == other.Wanted && Look == other.Look && LookUp == other.LookUp && Height == other.Height && Fov == other.Fov;
        }
    }
}
