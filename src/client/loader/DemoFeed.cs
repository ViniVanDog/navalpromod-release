using System;
using System.Collections.Generic;

namespace Promod.Client
{
    // The records of a demo being watched, read a little ahead of its clock.
    // A demo is somebody else's file, and a small one can unpack to gigabytes
    // that are all due at once: what waits is held to MostWaiting (a real battle
    // has less than a megabyte), past which the demo is over, and a frame takes
    // at most FrameMs of it, so that the game always answers. No Unity.
    internal sealed class DemoFeed
    {
        internal const long MostWaiting = 64L * 1024 * 1024;
        internal const int EachCosts = 100;      // what a record takes besides its bytes
        internal const double FrameMs = 100;

        private readonly DemoReader reader;
        private readonly Func<double> clock;     // ms, of the computer
        private readonly Queue<DemoRecord> waiting = new Queue<DemoRecord>();
        private DemoRecord next;
        private bool more;
        private long bytes;
        private double until;

        internal bool TooMuch { get; private set; }    // ended because more waited than a battle has
        internal bool Ended { get { return !more && waiting.Count == 0; } }
        internal bool More { get { return more; } }    // there is one after those waiting
        internal DemoRecord Next { get { return next; } }

        internal DemoFeed(DemoReader reader, Func<double> clock)
        {
            this.reader = reader;
            this.clock = clock;
            Advance();
        }

        private void Advance() { more = !TooMuch && reader.Next(out next); }

        // A frame begins: how long it may take is counted from here.
        internal void Frame() { until = clock() + FrameMs; }
        internal bool Late { get { return clock() >= until; } }

        // The next record itself, past the waiting ones (before the battle runs).
        internal DemoRecord Take()
        {
            DemoRecord now = next;
            Advance();
            return now;
        }

        // Has every record up to that time wait, as far as this frame's time
        // goes; wanted says which are worth keeping. False: there are more.
        internal bool Read(double ms, Predicate<DemoRecord> wanted)
        {
            while (more && next.Ms <= ms)
            {
                if (Late) return false;
                if (wanted(next))
                {
                    waiting.Enqueue(next);
                    bytes += next.Data.Length + EachCosts;
                    if (bytes > MostWaiting) { TooMuch = true; more = false; return true; }
                }
                Advance();
            }
            return true;
        }

        // The first waiting record that is due.
        internal bool Due(double ms, out DemoRecord record)
        {
            record = new DemoRecord();
            if (waiting.Count == 0 || waiting.Peek().Ms > ms) return false;
            record = waiting.Dequeue();
            bytes -= record.Data.Length + EachCosts;
            return true;
        }

    }
}
