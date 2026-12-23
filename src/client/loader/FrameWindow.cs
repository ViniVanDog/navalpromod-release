using System;

namespace Promod.Client
{
    // Frame times over a fixed window (FrameStats): a fixed buffer, nothing
    // allocated per frame. Plain C#, no Unity: checked by the client tests.
    internal sealed class FrameWindow
    {
        internal const float Seconds = 10f;
        private readonly float[] frames;
        private int count;
        private float started = -1;
        private string place;

        internal FrameWindow(int capacity) { frames = new float[capacity]; }

        // One frame of "ms" at "now" in "where" (a battle's arena, the Captain tab).
        // True when a window is complete: P50, P95 and Place then describe it, until the next Add.
        internal bool Add(string where, float now, float ms)
        {
            if (started < 0 || where != place) { started = now; count = 0; place = where; return false; }
            if (count < frames.Length) frames[count++] = ms;
            if (now - started < Seconds || count == 0) return false;
            Array.Sort(frames, 0, count);
            P50 = frames[count / 2]; P95 = frames[Math.Min(count - 1, count * 95 / 100)]; Frames = count; Place = place;
            started = now; count = 0;
            return true;
        }

        // Nothing measured now: the next frame starts a fresh window.
        internal void Reset() { started = -1; count = 0; place = null; }

        internal float P50 { get; private set; }
        internal float P95 { get; private set; }
        internal int Frames { get; private set; }
        internal string Place { get; private set; }
    }
}
