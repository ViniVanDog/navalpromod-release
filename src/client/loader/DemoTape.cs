using System;
using System.Collections.Generic;
using System.IO;
using System.Threading;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // The file's side of a recording: a thread that packs and writes the
    // blocks it is given. Whatever goes wrong with the disk ends here, as
    // Failed; the battle never waits for it. No Unity.
    internal sealed class DemoTape
    {
        private readonly Queue<DemoBlock> waiting = new Queue<DemoBlock>();   // a null block is the end
        private readonly Stack<DemoBlock> written = new Stack<DemoBlock>();  // used again: less for the game to clean up
        private readonly Thread writer;
        private volatile bool failed;

        internal bool Failed { get { return failed; } }

        // Nothing more will be written; Length: the file's, once it has.
        internal bool Ended { get { lock (waiting) return ended; } }
        internal long Length { get { lock (waiting) return length; } }
        private bool ended;
        private long length;

        // The file's seal up to its last block: {"id", "n", "seal"}; null: no block yet.
        internal JObject Seal { get { lock (waiting) return seal == null ? null : (JObject)seal.DeepClone(); } }
        private JObject seal;
        private string start;
        private readonly List<string> hashes = new List<string>(), seals = new List<string>();   // each block's own, and the file's up to it
        internal const int MostTold = 256;   // blocks in one call

        // What the lobby is told: {"id", "from", "n", "seal", "blocks"}, the seal of
        // the blocks up to n and each one's own hash after "from", which it was
        // told before; with "start", the seal before any block, from 0.
        internal JObject Told(int from)
        {
            lock (waiting)
            {
                if (seal == null) return null;
                int n = Math.Min(hashes.Count, from + MostTold);
                JArray blocks = new JArray();
                for (int i = from; i < n; i++) blocks.Add(hashes[i]);
                JObject told = new JObject { { "id", seal["id"] }, { "from", from }, { "n", n }, { "seal", seals[n - 1] }, { "blocks", blocks } };
                if (from == 0) told["start"] = start;
                return told;
            }
        }

        // open: the file, opened on the thread; free: bytes left on its disk.
        internal DemoTape(Func<Stream> open, Func<long> free, JObject header, byte[] arena, DemoFile.Packer pack)
        {
            writer = new Thread(delegate() { Work(open, free, header, arena, pack); }) { IsBackground = true, Name = "Promod demo" };
            writer.Start();
        }

        private void Work(Func<Stream> open, Func<long> free, JObject header, byte[] arena, DemoFile.Packer pack)
        {
            try
            {
                Room(free);
                using (DemoWriter file = new DemoWriter(open(), header, arena, pack))
                    while (true)
                    {
                        DemoBlock next;
                        lock (waiting)
                        {
                            while (waiting.Count == 0) Monitor.Wait(waiting);
                            next = waiting.Dequeue();
                        }
                        if (next == null) return;
                        Room(free);
                        file.Write(next);
                        lock (waiting)
                        {
                            length = file.Length; start = file.Start;
                            hashes.Add(file.Hash); seals.Add(file.Seal);
                            seal = new JObject { { "id", file.Id }, { "n", file.Blocks }, { "seal", file.Seal } };
                            if (written.Count < 4) written.Push(next);
                        }
                    }
            }
            catch (Exception exception) { failed = true; Log.Error("demo: writing", exception); }
            finally { lock (waiting) ended = true; }
        }

        private static void Room(Func<long> free)
        {
            if (free() < DemoStore.SpareBytes) throw new IOException("the disk is nearly full");
        }

        // An empty block.
        internal DemoBlock Fresh()
        {
            DemoBlock block = null;
            lock (waiting) if (written.Count > 0) block = written.Pop();
            if (block == null) return new DemoBlock();
            block.Count = 0; block.LastMs = 0;
            return block;
        }

        internal void Put(DemoBlock block)
        {
            lock (waiting) { waiting.Enqueue(block); Monitor.Pulse(waiting); }
        }

        // No more blocks; false: still writing after that long.
        internal bool Finish(int milliseconds)
        {
            Put(null);
            return milliseconds > 0 && writer.Join(milliseconds);
        }

        // Unknown (a network folder, an odd disk) counts as enough.
        internal static long Free(string path)
        {
            try { return new DriveInfo(Path.GetPathRoot(Path.GetFullPath(path))).AvailableFreeSpace; }
            catch (Exception) { return long.MaxValue; }
        }
    }
}
