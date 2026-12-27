using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text;
using Newtonsoft.Json;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // Size limits on what the client keeps or draws from servers and
    // masters, with no Unity: answer sizes, the lobby state's lists, server text in
    // rich-text labels, the log's size. Checked by client/tests.
    internal static class Limits
    {
        public const long MaxJson = 1024 * 1024;                 // a JSON answer
        public const long MaxArenaPack = 64L * 1024 * 1024;      // an arena pack download, whatever the server says
        public const int MaxMessage = 300;                       // an error or a kick message
        public const int MaxText = 200;                          // a lobby state's text

        // text cut to at most max characters (null stays null).
        public static string Cut(string text, int max)
        {
            if (text == null || text.Length <= max) return text;
            int end = max;
            if (end > 0 && char.IsHighSurrogate(text[end - 1])) end--;
            return text.Substring(0, end) + "…";
        }

        // Deepest nesting read from a server's JSON. Newtonsoft.Json before
        // 13.0.1 (the game ships 7.0.1) has no limit by default, and turning a
        // very deep token back into text (ToString, DeepClone) can overflow
        // the stack. Real answers nest < 15.
        public const int MaxJsonDepth = 64;

        // A whole number (long) takes: JSON may hold one longer than that,
        // which the cast would throw on.
        public static bool IsWhole(JToken given)
        {
            JValue value = given as JValue;
            return value != null && (value.Value is long || value.Value is int);
        }

        // A JSON object from a server or a file it sent: at most MaxJsonDepth
        // deep, nothing but whitespace or comments after it. Throws like
        // JObject.Parse when it is not one.
        public static JObject ParseObject(string text)
        {
            using (JsonTextReader reader = new JsonTextReader(new StringReader(text ?? string.Empty)))
            {
                reader.MaxDepth = MaxJsonDepth;
                reader.DateParseHandling = DateParseHandling.None;   // a name that looks like a date is a name
                JObject value = JObject.Load(reader);
                while (reader.Read())
                    if (reader.TokenType != JsonToken.Comment)
                        throw new JsonReaderException("more after the JSON object");
                return value;
            }
        }

        // The game's own JsonConvert.DeserializeObject call (the player
        // information from its backend) and any other code that passes no
        // settings read with JsonConvert.DefaultSettings. Give them the same
        // depth limit as ParseObject, keeping whatever defaults were already
        // set. Code that builds its own settings or reader is not covered.
        public static void CapJsonDefaults()
        {
            Func<JsonSerializerSettings> before = JsonConvert.DefaultSettings;
            if (before != null && before.Target is DepthCap) return;
            JsonConvert.DefaultSettings = new DepthCap(before).Settings;
        }

        private sealed class DepthCap
        {
            private readonly Func<JsonSerializerSettings> before;
            public DepthCap(Func<JsonSerializerSettings> before) { this.before = before; }

            public JsonSerializerSettings Settings()
            {
                JsonSerializerSettings settings = (before != null ? before() : null) ?? new JsonSerializerSettings();
                // Set even when it already reads 64: newer versions only pass on a depth that was set.
                settings.MaxDepth = settings.MaxDepth == null || settings.MaxDepth > MaxJsonDepth ? MaxJsonDepth : settings.MaxDepth;
                return settings;
            }
        }

        // The most an arena pack download may be: what the server's
        // /promod/info says (arenaPackBytes), never more than MaxArenaPack.
        public static long ArenaDownload(long advertised)
        {
            return advertised > 0 && advertised < MaxArenaPack ? advertised : MaxArenaPack;
        }
    }

    // When to stop waiting for an HTTP answer: the game's web library has no
    // limit of its own on one read as it streams in, so a server that sends a
    // byte now and then would hold the join, or the lobby's every call, for
    // good. Counts the time the game runs, a frame a moment at most: while a
    // scene loads nothing is delivered, and the server is not to blame.
    internal sealed class AnswerClock
    {
        public const double LongestFrame = .5;
        private readonly double whole, idle;
        private double waited, quiet;

        // Seconds for the whole answer, and between two parts of it.
        public AnswerClock(double whole, double idle) { this.whole = whole; this.idle = idle; }

        public void Heard() { quiet = 0; }

        // A frame later: whether the wait is over.
        public bool Over(double frame)
        {
            double passed = Math.Max(0, Math.Min(LongestFrame, frame));
            waited += passed;
            quiet += passed;
            return waited >= whole || quiet >= idle;
        }
    }

    // Server text in a label that reads Unity rich text: < and > become
    // look-alikes, so no tag opens (no colour, size or link from a server
    // name); controls but a newline become spaces; at most max characters.
    internal static class RichText
    {
        public static string Plain(string text, int max = Limits.MaxMessage)
        {
            if (text == null) return null;
            string cut = Limits.Cut(text, max);
            StringBuilder plain = new StringBuilder(cut.Length);
            foreach (char c in cut)
            {
                if (c == '<') plain.Append('‹');
                else if (c == '>') plain.Append('›');
                else if (c != '\n' && char.IsControl(c)) plain.Append(' ');
                else plain.Append(c);
            }
            return plain.ToString();
        }
    }

    // An HTTP body as it arrives, refused past max bytes (nothing more is
    // kept once it is over).
    internal sealed class BodyBuffer
    {
        private readonly long max;
        private MemoryStream data = new MemoryStream();

        public BodyBuffer(long max) { this.max = max; }

        public bool Over { get; private set; }
        public long Length { get { return data == null ? 0 : data.Length; } }

        public bool Add(byte[] chunk)
        {
            if (Over) return false;
            if (chunk == null) return true;
            if (data.Length + chunk.LongLength > max)
            {
                Over = true;
                data = null;
                return false;
            }
            data.Write(chunk, 0, chunk.Length);
            return true;
        }

        public byte[] ToArray() { return Over ? null : data.ToArray(); }

        // A Content-Length already past max: refused before any of the body.
        public static bool DeclaredTooLong(string contentLength, long max)
        {
            long declared;
            return contentLength != null
                && long.TryParse(contentLength.Trim(), NumberStyles.None, CultureInfo.InvariantCulture, out declared)
                && declared > max;
        }
    }

    // A lobby state (or equipment answer) as it arrives: the panel and the
    // IMGUI lobby walk it every frame, so its lists are cut to what a 25 v 25
    // lobby can have, and nothing nests deeper than a real state does.
    internal static class LobbyState
    {
        public const int MaxSlots = 64, MaxTeams = 2, MaxList = 256, MaxProperties = 512, MaxDepth = 12, MaxString = 300;

        public static JObject Clean(JObject state)
        {
            if (state == null) return null;
            JToken seals = DemoProof.Fit(state["demoSeals"]);
            JObject clean = (JObject)Bound(state, 0);
            if (seals != null) clean["demoSeals"] = seals; else clean.Remove("demoSeals");
            Cap(clean["slots"] as JArray, MaxSlots);
            Cap(clean["teams"] as JArray, MaxTeams);
            JObject draft = clean["draft"] as JObject;
            if (draft != null) Cap(draft["teams"] as JArray, MaxTeams);
            return clean;
        }

        // The same cuts made on the state itself, for a reply just parsed and owned by the caller
        // (LobbySession): no second copy of the whole tree on every poll.
        public static JObject CleanInPlace(JObject state)
        {
            if (state == null) return null;
            // A long text on purpose, signed as it stands: it has limits of its own.
            JToken seals = DemoProof.Fit(state["demoSeals"]);
            JObject clean = (JObject)Trim(state, 0);
            if (seals != null) clean["demoSeals"] = seals; else clean.Remove("demoSeals");
            Cap(clean["slots"] as JArray, MaxSlots);
            Cap(clean["teams"] as JArray, MaxTeams);
            JObject draft = clean["draft"] as JObject;
            if (draft != null) Cap(draft["teams"] as JArray, MaxTeams);
            return clean;
        }

        // Bound's cuts, in place: returns the token itself, or what takes its place.
        private static JToken Trim(JToken token, int depth)
        {
            if (depth >= MaxDepth) return new JValue((object)null);
            JObject obj = token as JObject;
            if (obj != null)
            {
                List<JProperty> properties = new List<JProperty>(obj.Properties());
                for (int i = MaxProperties; i < properties.Count; i++) properties[i].Remove();
                for (int i = 0; i < properties.Count && i < MaxProperties; i++)
                {
                    JToken now = properties[i].Value, kept = Trim(now, depth + 1);
                    if (!ReferenceEquals(kept, now)) properties[i].Value = kept;
                }
                return obj;
            }
            JArray array = token as JArray;
            if (array != null)
            {
                while (array.Count > MaxList) array.RemoveAt(array.Count - 1);
                for (int i = 0; i < array.Count; i++)
                {
                    JToken now = array[i], kept = Trim(now, depth + 1);
                    if (!ReferenceEquals(kept, now)) array[i] = kept;
                }
                return array;
            }
            JValue value = token as JValue;
            if (value != null && value.Type == JTokenType.String && ((string)value).Length > MaxString)
                return new JValue(((string)value).Substring(0, MaxString));
            return token;
        }

        private static JToken Bound(JToken token, int depth)
        {
            if (depth >= MaxDepth) return new JValue((object)null);
            JObject obj = token as JObject;
            if (obj != null)
            {
                JObject copy = new JObject();
                int count = 0;
                foreach (JProperty property in obj.Properties())
                {
                    if (++count > MaxProperties) break;
                    copy[property.Name] = Bound(property.Value, depth + 1);
                }
                return copy;
            }
            JArray array = token as JArray;
            if (array != null)
            {
                JArray copy = new JArray();
                foreach (JToken item in array)
                {
                    if (copy.Count >= MaxList) break;
                    copy.Add(Bound(item, depth + 1));
                }
                return copy;
            }
            JValue value = token as JValue;
            if (value != null && value.Type == JTokenType.String && ((string)value).Length > MaxString)
                return new JValue(((string)value).Substring(0, MaxString));
            return token.DeepClone();
        }

        private static void Cap(JArray array, int max)
        {
            while (array != null && array.Count > max) array.RemoveAt(array.Count - 1);
        }
    }

    // NAPromod/promod.log: lines appended, each at most MaxLine characters;
    // past MaxBytes the file becomes promod.old.log and a new one starts, at
    // any time in a session.
    internal sealed class LogFile
    {
        public const long MaxBytes = 2 * 1024 * 1024;
        public const int MaxLine = 4000;

        private readonly string path;
        private readonly long maxBytes;
        private long size = -1;

        public LogFile(string path, long maxBytes = MaxBytes)
        {
            this.path = path;
            this.maxBytes = maxBytes;
        }

        public string OldPath { get { return Path.Combine(Path.GetDirectoryName(path), Path.GetFileNameWithoutExtension(path) + ".old" + Path.GetExtension(path)); } }

        // One line of the log whatever the text holds: a line break becomes
        // a visible \n and other controls a space.
        public static string OneLine(string text)
        {
            if (text == null) return string.Empty;
            StringBuilder line = new StringBuilder(text.Length);
            for (int i = 0; i < text.Length; i++)
            {
                char c = text[i];
                if (c == '\r' && i + 1 < text.Length && text[i + 1] == '\n') continue;
                if (c == '\n' || c == '\r' || c == '\u2028' || c == '\u2029' || c == '\u0085') line.Append("\\n");
                else if (char.IsControl(c)) line.Append(' ');
                else line.Append(c);
            }
            return line.ToString();
        }

        public void Write(string line)
        {
            byte[] bytes = new UTF8Encoding(false).GetBytes(Limits.Cut(OneLine(line), MaxLine) + Environment.NewLine);
            if (size < 0) size = File.Exists(path) ? new FileInfo(path).Length : 0;
            if (size + bytes.Length > maxBytes && size > 0)
            {
                if (File.Exists(OldPath)) File.Delete(OldPath);
                File.Move(path, OldPath);
                size = 0;
            }
            using (FileStream file = new FileStream(path, FileMode.Append, FileAccess.Write, FileShare.Read))
                file.Write(bytes, 0, bytes.Length);
            size += bytes.Length;
        }
    }
}
