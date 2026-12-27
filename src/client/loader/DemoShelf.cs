using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Threading;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // One demo as the Demos page lists it.
    internal sealed class DemoEntry
    {
        public string Path;
        public bool Kept;
        public long Bytes;
        public uint LengthMs;
        public bool Damaged, Cut;
        public DateTime? Date;
        public string Server, Map, Mode, ModeLabel, Player, Build, Promod, Outcome;
        public int TeamSize;
        public string Met;        // the server whose key signed it, as this game knows it; null: a key it never met
        public DemoProof Proof;   // of a kept one, a moment after the list; null: not looked at

        // Whether the file is as the server signed it, which takes reading all of it.
        internal static DemoProof Checked(string path, DemoFile.Unpacker unpack)
        {
            try
            {
                using (FileStream stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
                {
                    JToken player = new DemoReader(stream, unpack).Header["player"];
                    return DemoProof.Read(stream, player != null && player.Type == JTokenType.String ? (string)player : null);
                }
            }
            catch (Exception) { return null; }   // gone meanwhile, or no demo at all: listed as damaged
        }

        // What a file says about itself, cut to what a row can show. No Unity.
        internal static DemoEntry Read(string path, bool kept, DemoFile.Unpacker unpack)
        {
            DemoEntry entry = new DemoEntry { Path = path, Kept = kept };
            try
            {
                using (FileStream stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
                {
                    entry.Bytes = stream.Length;
                    DemoReader reader = new DemoReader(stream, unpack);
                    reader.ReadSummary();
                    entry.LengthMs = reader.LengthMs; entry.Cut = reader.Cut;
                    JObject header = reader.Header;
                    entry.Server = Text(header, "server"); entry.Map = Text(header, "map"); entry.Mode = Text(header, "mode"); entry.ModeLabel = Text(header, "modeLabel");
                    entry.Player = Text(header, "player"); entry.Build = Text(header, "gameBuild"); entry.Promod = Text(header, "promod");
                    JToken size = header["teamSize"];
                    if (size != null && size.Type == JTokenType.Integer && (long)size > 0 && (long)size <= 32) entry.TeamSize = (int)size;
                    DateTime date;
                    string said = Text(header, "date");
                    if (said != null && DateTime.TryParse(said, CultureInfo.InvariantCulture, DateTimeStyles.AdjustToUniversal | DateTimeStyles.AssumeUniversal, out date)) entry.Date = date;
                    entry.Outcome = reader.Summary == null ? null : Text(reader.Summary, "outcome");
                }
            }
            catch (Exception exception) { entry.Damaged = true; if (!(exception is InvalidDataException)) Log.Info("demo: " + System.IO.Path.GetFileName(path) + ": " + exception.Message); }
            return entry;
        }

        // A short plain text of the header, or null: files come from strangers.
        internal static string Text(JObject from, string name)
        {
            JToken value = from[name];
            if (value == null) return null;
            if (value.Type == JTokenType.Date) return ((DateTime)value).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ", CultureInfo.InvariantCulture);
            return value.Type == JTokenType.String || value.Type == JTokenType.Integer ? RichText.Plain((string)value, 80).Replace('\n', ' ') : null;
        }
    }

    // The list of demos, read on a thread of its own: fifty files on a slow
    // disk take seconds. A file already read is not read again. The kept ones,
    // where friends' demos go, are then checked against the server's signature.
    internal sealed class DemoShelf
    {
        private readonly DemoStore store;
        private readonly DemoFile.Unpacker unpack;
        private readonly Dictionary<string, KeyValuePair<string, DemoEntry>> known = new Dictionary<string, KeyValuePair<string, DemoEntry>>();
        private List<DemoEntry> entries = new List<DemoEntry>();
        private bool reading, again;

        internal DemoShelf(DemoStore store, DemoFile.Unpacker unpack) { this.store = store; this.unpack = unpack; }

        internal List<DemoEntry> Entries { get { lock (known) return entries; } }
        internal bool Reading { get { lock (known) return reading; } }

        internal void Look()
        {
            lock (known) { if (reading) { again = true; return; } reading = true; }
            ThreadPool.QueueUserWorkItem(delegate { while (Read()) { } });
        }

        private bool Read()
        {
            List<DemoEntry> found = new List<DemoEntry>();
            try
            {
                foreach (string path in store.All())
                {
                    FileInfo file = new FileInfo(path);
                    string mark = file.Exists ? file.Length + "|" + file.LastWriteTimeUtc.Ticks : null;
                    if (mark == null) continue;
                    KeyValuePair<string, DemoEntry> before;
                    if (!known.TryGetValue(path, out before) || before.Key != mark)
                        known[path] = before = new KeyValuePair<string, DemoEntry>(mark, DemoEntry.Read(path, store.Kept(path), unpack));
                    found.Add(before.Value);
                }
            }
            catch (Exception exception) { Log.Error("demo: the folder", exception); }
            lock (known) entries = found;
            foreach (DemoEntry each in found.ToArray())
            {
                if (!each.Kept || each.Damaged) continue;
                DemoProof proof = each.Proof ?? DemoEntry.Checked(each.Path, unpack);
                string met = proof == null ? null : store.ServerOf(proof.Key);   // may have been met since
                if (each.Proof != null && each.Met == met) continue;
                lock (known) { each.Proof = proof; each.Met = met; entries = new List<DemoEntry>(found); }   // a new list: the page looks again
            }
            lock (known)
            {
                if (again) { again = false; return true; }
                reading = false;
                return false;
            }
        }
    }
}
