using System;

namespace Promod.Client
{
    // One frame of what the recorder saw and did, as Quake's demos keep the
    // player's own view: where the camera was and looked, how it aimed, and
    // what the screen drew from it. Taken from the game at the end of its
    // input step (DemoView) and put back there. No Unity.
    internal struct DemoLook
    {
        // The game's camera states.
        internal enum Camera : byte { None, Free, AimingFree, Firing, Aiming, Mortar, Spyglass, Death, Flying }
        internal const byte Crosshair = 1, Arc = 2;
        // The side the aiming or firing camera was opened for, in the flags' next bits: for a
        // frame it can differ from the captain's, and the game's gun panel takes it just then.
        internal byte CameraSide { get { return (byte)(Flags >> 2); } set { Flags = (byte)(Flags & 3 | value << 2); } }
        internal const int Size = 25 + 17 * 4;

        internal Camera Mode;
        // Side: the captain's; Zone: the arc of fire's, which stays where he last aimed.
        internal byte Side, Zone, Flags, Sail, FiringMode, SectorMode;
        internal ushort Decks;
        // The ship the camera's place is measured from, 0 for none: a hull is
        // never drawn at quite the same spot twice, and at full zoom the
        // difference would show.
        internal int From, Target, Watched;
        internal float X, Y, Z, Qx, Qy, Qz, Qw, Fov, Zoom, Helm;
        // Where the captain aims, and where the guns have got to.
        internal float AimUp, AimUpScaled, AimAcross, GunsUp, GunsAcross, GunsWidth, Spread;
        internal uint Water;

        private float[] Values()
        {
            return new[] { X, Y, Z, Qx, Qy, Qz, Qw, Fov, Zoom, Helm, AimUp, AimUpScaled, AimAcross, GunsUp, GunsAcross, GunsWidth, Spread };
        }

        internal byte[] Pack()
        {
            byte[] data = new byte[Size];
            data[0] = (byte)Mode; data[1] = Side; data[2] = Flags; data[3] = Sail; data[4] = FiringMode; data[5] = SectorMode;
            data[6] = (byte)Decks; data[7] = (byte)(Decks >> 8); data[8] = Zone;
            DemoFile.Put(data, 9, unchecked((uint)From)); DemoFile.Put(data, 13, unchecked((uint)Target)); DemoFile.Put(data, 17, unchecked((uint)Watched));
            DemoFile.Put(data, 21, Water);
            Buffer.BlockCopy(Values(), 0, data, 25, 17 * 4);
            return data;
        }

        // A file may say anything: only a view the game could have had.
        internal static bool Take(byte[] data, out DemoLook look)
        {
            look = new DemoLook();
            if (data == null || data.Length != Size || data[0] > (byte)Camera.Flying || data[1] > 4 || data[3] > 4 || data[4] > 2 || data[5] > 3 || data[8] > 4 || data[2] >> 2 > 4) return false;
            float[] v = new float[17];
            Buffer.BlockCopy(data, 25, v, 0, v.Length * 4);
            foreach (float value in v) if (float.IsNaN(value) || Math.Abs(value) > 1e6f) return false;
            float turn = v[3] * v[3] + v[4] * v[4] + v[5] * v[5] + v[6] * v[6];
            if (turn < 0.9f || turn > 1.1f || v[7] < 1f || v[7] > 120f) return false;
            look.Mode = (Camera)data[0]; look.Side = data[1]; look.Flags = data[2]; look.Sail = data[3]; look.FiringMode = data[4]; look.SectorMode = data[5];
            look.Zone = data[8]; look.Decks = (ushort)(data[6] | data[7] << 8);
            look.From = unchecked((int)DemoFile.Take(data, 9)); look.Target = unchecked((int)DemoFile.Take(data, 13)); look.Watched = unchecked((int)DemoFile.Take(data, 17));
            look.Water = DemoFile.Take(data, 21);
            look.X = v[0]; look.Y = v[1]; look.Z = v[2]; look.Qx = v[3]; look.Qy = v[4]; look.Qz = v[5]; look.Qw = v[6]; look.Fov = v[7]; look.Zoom = v[8]; look.Helm = v[9];
            look.AimUp = v[10]; look.AimUpScaled = v[11]; look.AimAcross = v[12]; look.GunsUp = v[13]; look.GunsAcross = v[14]; look.GunsWidth = v[15]; look.Spread = v[16];
            return true;
        }

        // Between two frames of the recording, for a game that draws at
        // another rate. A cut (another camera, side or ship) stays a cut.
        internal static DemoLook Between(DemoLook a, DemoLook b, float part)
        {
            if (part <= 0f || a.Mode != b.Mode || a.Side != b.Side || a.Zone != b.Zone || a.CameraSide != b.CameraSide || a.From != b.From) return a;
            DemoLook now = a;
            now.X = Mix(a.X, b.X, part); now.Y = Mix(a.Y, b.Y, part); now.Z = Mix(a.Z, b.Z, part);
            // The short way round: q and -q are the same turn. Frames are close enough for a straight mix.
            float same = a.Qx * b.Qx + a.Qy * b.Qy + a.Qz * b.Qz + a.Qw * b.Qw < 0f ? -1f : 1f;
            float x = Mix(a.Qx, b.Qx * same, part), y = Mix(a.Qy, b.Qy * same, part), z = Mix(a.Qz, b.Qz * same, part), w = Mix(a.Qw, b.Qw * same, part);
            float length = (float)Math.Sqrt(x * x + y * y + z * z + w * w);
            if (length > 0.01f) { now.Qx = x / length; now.Qy = y / length; now.Qz = z / length; now.Qw = w / length; }
            now.Fov = Mix(a.Fov, b.Fov, part); now.Zoom = Mix(a.Zoom, b.Zoom, part);
            now.AimUp = Mix(a.AimUp, b.AimUp, part); now.AimUpScaled = Mix(a.AimUpScaled, b.AimUpScaled, part); now.AimAcross = Mix(a.AimAcross, b.AimAcross, part);
            now.GunsUp = Mix(a.GunsUp, b.GunsUp, part); now.GunsAcross = Mix(a.GunsAcross, b.GunsAcross, part);
            now.GunsWidth = Mix(a.GunsWidth, b.GunsWidth, part); now.Spread = Mix(a.Spread, b.Spread, part);
            now.Water = a.Water + (uint)Math.Max(0, (b.Water - (double)a.Water) * part);
            return now;
        }

        private static float Mix(float a, float b, float part) { return a + (b - a) * part; }
    }
}
