using System;
using System.Collections.Generic;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using Newtonsoft.Json;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // The server's word on a demo. Its answer to a seal is {"text", "signature",
    // "key"}: text is JSON with every seal of the battle so far and when each was
    // told, signed with the server's own key (server/lobby/demos.h). The one for
    // the last seal goes at the end of the file, past the blocks:
    //
    //   "NAPSEAL1", u32 length, u32 crc, the answer as JSON
    //
    // so that no byte of a demo can be changed after the battle without it
    // showing. Whose key it is has to be compared with the server's.
    // tools/demo_check.py looks closer. No Unity.
    internal sealed class DemoProof
    {
        // Unsealed: nothing signed for the end of the file (the game closed in the
        // battle, an older server, or the end was taken off).
        internal enum Verdict { Unknown, Unsealed, Sealed, Changed }

        public static readonly byte[] Magic = Encoding.ASCII.GetBytes("NAPSEAL1");
        public const string Signed = "NAPromod demo seals 1\n";
        public const int MaxText = 60000, MaxKey = 1400, MaxSize = 256 * 1024;

        public Verdict Is { get; private set; }
        public string Server { get; private set; }   // as the signed text names it
        public string Key { get; private set; }      // the key's fingerprint, as the server's host sees it

        // An answer as the lobby may give one, of the right kinds and sizes; else null.
        internal static JObject Fit(JToken given)
        {
            JObject answer = given as JObject;
            if (answer == null || !IsText(answer["text"], MaxText) || !IsText(answer["signature"], MaxKey) || !IsText(answer["key"], MaxKey)) return null;
            return new JObject { { "text", (string)answer["text"] }, { "signature", (string)answer["signature"] }, { "key", (string)answer["key"] } };
        }

        private static bool IsText(JToken token, int most) { return token != null && token.Type == JTokenType.String && ((string)token).Length <= most; }

        // Whether the signature is that key's, for that text.
        internal static bool Right(JObject answer)
        {
            try
            {
                if (Convert.FromBase64String((string)answer["key"]).Length < 256) return false;
                return UpdateChecks.VerifyPkcs1Sha256(Encoding.UTF8.GetBytes(Signed + (string)answer["text"]),
                    Convert.FromBase64String((string)answer["signature"]), Convert.FromBase64String((string)answer["key"]), 65537);
            }
            catch (FormatException) { return false; }
        }

        // Told as the whole file, not up to somewhere in it.
        internal static bool IsLast(JObject entry) { return entry["last"] != null && entry["last"].Type == JTokenType.Boolean && (bool)entry["last"]; }

        internal static bool IsSigned(JObject answer) { return ((string)answer["signature"]).Length > 0; }

        // The seal it holds for this file: {"name", "id", "n", "seal", ...}; null: none.
        internal static JObject Entry(JObject answer, string id)
        {
            JArray seals = Parsed((string)answer["text"])["seals"] as JArray;
            if (seals != null)
                foreach (JToken each in seals)
                {
                    JObject entry = each as JObject;
                    if (entry != null && Same(entry["id"], id) && Limits.IsWhole(entry["n"]) && entry["seal"] != null) return entry;
                }
            return null;
        }

        internal static string ServerIn(JObject answer) { return DemoEntry.Text(Parsed((string)answer["text"]), "server"); }

        private static bool Same(JToken token, string text) { return token != null && token.Type == JTokenType.String && (string)token == text; }

        private static JObject Parsed(string text)
        {
            try { return Limits.ParseObject(text) ?? new JObject(); }
            catch (JsonException) { return new JObject(); }
        }

        // The server's word for the whole file, put at its end. Only into the
        // file it is for: false when that is gone, or another by now.
        internal static bool Append(string path, JObject answer, long length)
        {
            if (!File.Exists(path)) return false;
            byte[] text = Encoding.UTF8.GetBytes(answer.ToString(Formatting.None)), all = new byte[16 + text.Length];
            Buffer.BlockCopy(Magic, 0, all, 0, 8);
            DemoFile.Put(all, 8, (uint)text.Length);
            DemoFile.Put(all, 12, DemoFile.Crc(text, text.Length));
            Buffer.BlockCopy(text, 0, all, 16, text.Length);
            using (FileStream file = new FileStream(path, FileMode.Open, FileAccess.Write, FileShare.Read))
            {
                if (file.Length != length) return false;
                file.Seek(0, SeekOrigin.End);
                file.Write(all, 0, all.Length);
            }
            return true;
        }

        // Reads the whole file: a few hundredths of a second for a battle's.
        // player: who the demo's header says recorded it.
        internal static DemoProof Read(Stream stream, string player)
        {
            DemoProof proof = new DemoProof { Is = Verdict.Unsealed };
            stream.Position = 0;
            string seal, id = null;
            long blocks = 0;
            using (Sha sha = new Sha())
            {
                byte[] head = new byte[DemoFile.BlockHead];
                if (!sha.Take(stream, head, 8)) return proof;
                foreach (long most in new long[] { DemoFile.MaxHeader, Limits.MaxArenaPack })
                    if (!sha.Take(stream, head, 8) || DemoFile.Take(head, 0) > most || !sha.Take(stream, null, DemoFile.Take(head, 0))) return proof;
                seal = sha.Close();
                id = seal.Substring(0, 16);
                List<uint> ends = new List<uint>();   // each block's last moment, by the file's clock
                while (true)
                {
                    if (stream.Position == stream.Length) return proof;   // the end, and nothing after the blocks
                    if (!sha.Take(stream, head, head.Length)) return proof;
                    if (IsEnd(head)) break;
                    uint packed = DemoFile.Take(head, 0);
                    if (packed == 0 || packed > DemoFile.MaxBlock * 2 || !sha.Take(stream, null, packed)) return proof;
                    string hash = sha.Close();
                    sha.Add(Encoding.ASCII.GetBytes(seal + hash));
                    seal = sha.Close();
                    blocks++;
                    ends.Add(DemoFile.Take(head, 12));
                }
                proof.Is = Verdict.Changed;
                uint length = DemoFile.Take(head, 8);
                if (length > MaxSize || length != stream.Length - stream.Position) return proof;
                byte[] text = new byte[length];
                for (int got = 0, more; got < text.Length; got += more) if ((more = stream.Read(text, got, text.Length - got)) <= 0) return proof;
                if (DemoFile.Crc(text, text.Length) != DemoFile.Take(head, 12)) return proof;
                JObject answer = Fit(Parsed(Encoding.UTF8.GetString(text)));
                if (answer == null) return proof;
                if (!IsSigned(answer)) { proof.Is = Verdict.Unsealed; return proof; }
                JObject entry = Entry(answer, id);
                if (!Right(answer) || entry == null || (long)entry["n"] != blocks || !Same(entry["seal"], seal) || !Same(entry["name"], player)) return proof;
                proof.Is = IsLast(entry) && InTime(entry["marks"] as JArray, ends, entry["since"]) ? Verdict.Sealed : Verdict.Unsealed;
                proof.Server = ServerIn(answer);
                proof.Key = Fingerprint((string)answer["key"]);
                return proof;
            }
        }

        // Whether each block was told of soon after it was written. marks: [how
        // many blocks, when, in ms of the battle], as the server signed them; it
        // saw to it that each seal continues the one before. demo_check.py
        // compares with the battle's own clock.
        internal const long LateMs = 45000, EdgeMs = 5000;

        // since: until when another file of the same player's was told of; this one can't have begun before.
        private static bool InTime(JArray marks, List<uint> ends, JToken since)
        {
            if (marks == null) return false;
            long soonest = long.MaxValue, latest = long.MinValue;
            int next = 0;
            foreach (JToken each in marks)
            {
                JArray mark = each as JArray;
                if (mark == null || mark.Count != 2 || !Limits.IsWhole(mark[0]) || !Limits.IsWhole(mark[1])) return false;
                long n = (long)mark[0], at = (long)mark[1];
                if (n <= next || n > ends.Count || at < 0 || at > uint.MaxValue) return false;
                for (; next < n; next++) { soonest = Math.Min(soonest, at - ends[next]); latest = Math.Max(latest, at - ends[next]); }
            }
            if (since != null && (!Limits.IsWhole(since) || soonest < (long)since - EdgeMs)) return false;
            return next == ends.Count && next > 0 && latest - soonest <= LateMs;
        }

        internal static bool IsEnd(byte[] head)
        {
            for (int i = 0; i < Magic.Length; i++) if (head[i] != Magic[i]) return false;
            return true;
        }

        // As the server's log and /promod/info write it: 1a2b-3c4d-5e6f-7a8b.
        internal static string Fingerprint(string key)
        {
            string hex = UpdateChecks.Sha256Hex(Convert.FromBase64String(key));
            return hex.Substring(0, 4) + "-" + hex.Substring(4, 4) + "-" + hex.Substring(8, 4) + "-" + hex.Substring(12, 4);
        }

        // A SHA-256 taken bit by bit, of what is read from the file.
        private sealed class Sha : IDisposable
        {
            private readonly SHA256 sha = new SHA256Managed();
            private readonly byte[] room = new byte[64 * 1024];

            internal void Add(byte[] data) { sha.TransformBlock(data, 0, data.Length, data, 0); }

            // The next count bytes, into "into" as well when given; false: the file ends before.
            internal bool Take(Stream from, byte[] into, long count)
            {
                if (count > from.Length - from.Position) return false;
                for (long done = 0; done < count; )
                {
                    int got = from.Read(room, 0, (int)Math.Min(room.Length, count - done));
                    if (got <= 0) return false;
                    if (into != null) Buffer.BlockCopy(room, 0, into, (int)done, got);
                    sha.TransformBlock(room, 0, got, room, 0);
                    done += got;
                }
                return true;
            }

            internal string Close()
            {
                sha.TransformFinalBlock(room, 0, 0);
                StringBuilder hex = new StringBuilder(64);
                foreach (byte b in sha.Hash) hex.Append(b.ToString("x2"));
                sha.Initialize();
                return hex.ToString();
            }

            public void Dispose() { ((IDisposable)sha).Dispose(); }
        }
    }

    // Tells the lobby the seals of the demos being made and takes its word on
    // them back: every 15 s while a battle is recorded, and once more for the
    // whole file when it is over, which then gets the server's word at its end.
    // A battle entered again is a new file; the old one's last seal goes first,
    // because the lobby closes a file once it hears of the next. No Unity.
    internal sealed class DemoNotary
    {
        internal const double Every = 15, Again = 3;
        internal const int Tries = 20;   // of a last seal, 3 s apart: then the server won't take it
        internal const int Lost = 3;     // calls with no answer: the server may have started anew and know nothing

        private sealed class Held
        {
            internal string Battle, Path;
            internal DemoTape Tape;
            internal bool Over;
            internal int Answered, Told, Tried, Unanswered;
            internal double Said = double.NegativeInfinity;
        }

        private readonly List<Held> files = new List<Held>();

        internal int Waiting { get { return files.Count; } }
        internal Action<string, string> Signed;   // a server signed one of ours: its key's fingerprint, its name

        internal void Begin(string battle, DemoTape tape, string path)
        {
            files.RemoveAll(each => each.Battle != battle);   // the server has forgotten the last round
            if (battle != null) files.Add(new Held { Battle = battle, Tape = tape, Path = path });
        }

        internal void Over()
        {
            foreach (Held each in files) if (!each.Over) { each.Over = true; each.Said = double.NegativeInfinity; }
        }

        // The seal for the next call, or null; now: seconds.
        internal JObject Next(double now)
        {
            while (files.Count > 0)
            {
                Held first = files[0];
                bool ended = first.Over && first.Tape.Ended;
                JObject seal = first.Tape.Seal;
                if (ended && (seal == null || first.Tape.Failed || first.Tried >= Tries || seal.Value<int>("n") <= first.Answered)) { files.RemoveAt(0); continue; }
                if (seal == null || first.Over && !ended) return null;   // still writing
                if (now - first.Said < (first.Over ? Again : Every) || seal.Value<int>("n") <= first.Answered) return null;
                first.Said = now;
                if (first.Unanswered++ >= Lost) first.Answered = 0;
                seal = first.Tape.Told(first.Answered);
                first.Told = seal.Value<int>("n");
                if (first.Over) first.Tried++;
                if (first.Over && first.Told == first.Tape.Seal.Value<int>("n")) seal["last"] = true;   // the whole file: nothing more comes
                seal["generation"] = first.Battle;
                return seal;
            }
            return null;
        }

        // The lobby's answer to the last one told.
        internal void Answer(JObject answer)
        {
            if (files.Count == 0 || files[0].Told == 0) return;
            Held first = files[0];
            JObject seal = first.Tape.Seal;
            JObject entry = seal == null ? null : DemoProof.Entry(answer, seal.Value<string>("id"));
            // What the server has of it, which is more than was told now when an answer was lost.
            first.Answered = entry == null ? first.Told : (int)Math.Max(0, Math.Min((long)entry["n"], seal.Value<int>("n")));
            first.Unanswered = 0;
            if (first.Told < seal.Value<int>("n") && first.Answered < seal.Value<int>("n")) first.Said = double.NegativeInfinity;   // a long list goes in parts
            if (!first.Over || !first.Tape.Ended || first.Tape.Failed || seal.Value<int>("n") != first.Answered) return;
            files.RemoveAt(0);
            try
            {
                if (!DemoProof.IsSigned(answer)) Log.Info("demo: this server signs no demos");
                else if (entry == null || (long)entry["n"] != seal.Value<int>("n") || (string)entry["seal"] != seal.Value<string>("seal") || !DemoProof.IsLast(entry) || !DemoProof.Right(answer))
                    Log.Info("demo: the server's word is not for this demo; left out");
                else if (DemoProof.Append(first.Path, answer, first.Tape.Length))
                {
                    Log.Info("demo: sealed by the server, " + System.IO.Path.GetFileName(first.Path));
                    if (Signed != null) Signed(DemoProof.Fingerprint((string)answer["key"]), DemoProof.ServerIn(answer));
                }
            }
            catch (Exception exception) { Log.Error("demo: the server's word", exception); }
        }
    }
}
