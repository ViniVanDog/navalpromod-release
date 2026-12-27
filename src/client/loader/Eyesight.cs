using System;

namespace Promod.Client
{
    // Did the screen show what the guns were turned to? The look the guns
    // followed in a frame is held against the picture drawn at its end, and a
    // report says when they were not the same (AimReport.Unseen). No Unity.
    internal sealed class Eyesight
    {
        internal const float MostOff = 1.5f;       // degrees
        internal const float Blind = 1f;           // seconds without a picture
        internal const float Doubt = 1f;           // it stands for this long after
        internal const float LongestChange = 4f;   // seconds the camera may be on its way to another view

        private struct Way { public float X, Y, Z; }
        private Way looked;
        private bool looking, changing;
        private int frame = -1;
        private float drawnAt = -1f, doubtUntil = -1f, changingSince = -1f;

        // The guns followed this look, a direction in the world, in this frame.
        internal void Looked(int now, float seconds, float x, float y, float z, bool onItsWay)
        {
            if (drawnAt < 0f || !looking) drawnAt = seconds;
            looked = new Way { X = x, Y = y, Z = z }; frame = now; looking = true;
            if (!onItsWay) changingSince = -1f;
            else if (!changing) changingSince = seconds;
            changing = onItsWay;
        }

        // They followed none: another view.
        internal void Elsewhere() { looking = changing = false; }

        // What was drawn: the picture's own direction, and the camera's look by then.
        internal void Drawn(int now, float seconds, float x, float y, float z, float cameraX, float cameraY, float cameraZ)
        {
            if (!looking || now != frame) return;
            drawnAt = seconds;
            float off = Apart(looked, cameraX, cameraY, cameraZ);
            // On the way to another view the picture is somewhere between the two.
            if (!changing || seconds - changingSince > LongestChange) off = Math.Max(off, Apart(looked, x, y, z));
            if (!(off <= MostOff)) doubtUntil = seconds + Doubt;
            Worst = Math.Max(Worst, off);
        }

        internal float Worst;   // for the tests and the tour

        internal bool Unseen(float seconds) { return looking && (seconds < doubtUntil || seconds - drawnAt > Blind); }

        private static float Apart(Way a, float x, float y, float z)
        {
            double size = Math.Sqrt((double)a.X * a.X + a.Y * a.Y + a.Z * a.Z) * Math.Sqrt((double)x * x + y * y + z * z);
            double cos = size > 0 ? ((double)a.X * x + a.Y * y + a.Z * z) / size : -1;
            return (float)(Math.Acos(Math.Max(-1, Math.Min(1, cos))) * 180 / Math.PI);
        }
    }
}
