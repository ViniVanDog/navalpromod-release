using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Reflection;
using System.Text;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // Every Promod text, in the language picked in the game's own options.
    // The texts live in lang/<code>.json (embedded in the loader), one file
    // per language: en.json holds every key, and a key a language does not
    // have reads in English. The game's code picks the file: the whole code
    // first (pt-BR), then its language (pt), then English. A new language is
    // one more file; see lang/README.md.
    // No game code here (the tests build it): PromodClient.Attach hands it
    // the game's language code, and the Driver calls Refresh once a frame.
    internal static class Lang
    {
        internal const string English = "en";
        private const string ResourcePrefix = "lang/";
        private static Func<string> code;
        private static Dictionary<string, Dictionary<string, string>> tables;
        private static Dictionary<string, string> english;
        // The language in use and its table, swapped together (a text can be
        // asked for off the main thread).
        private static Chosen current;

        private sealed class Chosen
        {
            internal string Code;
            internal Dictionary<string, string> Table;
        }

        // Raised by Refresh when the game's language changed: built screens rebuild.
        internal static event Action Changed;

        internal static Func<string> Code
        {
            get { return code; }
            set { code = value; current = null; lastRaw = null; }
        }

        // The language in use: the file's code, "en" when nothing else fits.
        internal static string Current
        {
            get { return Resolve().Code; }
        }

        // Reads the game's language again; true (and Changed) when it changed.
        internal static bool Refresh()
        {
            // Called every frame: while the game's code is the one last read, nothing is looked up or made.
            string raw = RawCode();
            if (current != null && raw == lastRaw) return false;
            lastRaw = raw;
            Reads++;
            Chosen before = current, now = Read(raw);
            current = now;
            if (before == null || before.Code == now.Code) return false;
            if (Changed != null)
            {
                try { Changed(); }
                catch (Exception exception) { Log.Error("language change", exception); }
            }
            return true;
        }

        // The file for a game language code: pt-BR, then pt, then English.
        internal static string Pick(string gameCode)
        {
            Load();
            if (string.IsNullOrEmpty(gameCode)) return English;
            string whole = gameCode.Trim().Replace('_', '-').ToLowerInvariant();
            if (tables.ContainsKey(whole)) return whole;
            int dash = whole.IndexOf('-');
            string language = dash > 0 ? whole.Substring(0, dash) : whole;
            return tables.ContainsKey(language) ? language : English;
        }

        // The languages with a file, English included.
        internal static ICollection<string> Languages
        {
            get { Load(); return tables.Keys; }
        }

        internal static IDictionary<string, string> Table(string language)
        {
            Load();
            Dictionary<string, string> table;
            return tables.TryGetValue(language, out table) ? table : null;
        }

        internal static bool Has(string key)
        {
            Load();
            return english.ContainsKey(key);
        }

        internal static string T(string key)
        {
            Dictionary<string, string> table = Resolve().Table;
            string text;
            if (table.TryGetValue(key, out text) || english.TryGetValue(key, out text)) return text;
            return key;
        }

        // A text with {0}, {1}… filled in; numbers in the invariant culture.
        internal static string T(string key, params object[] args)
        {
            return Format(T(key), args);
        }

        // A text in English whatever the game's language: for the log.
        internal static string InEnglish(string key, params object[] args)
        {
            Load();
            string text;
            return Format(english.TryGetValue(key, out text) ? text : key, args);
        }

        private static string Format(string text, object[] args)
        {
            if (args == null || args.Length == 0) return text;
            try { return string.Format(CultureInfo.InvariantCulture, text, args); }
            catch (FormatException) { return text; }
        }

        // A server's words: its id names a "server." text (errorId,
        // reasonId…), with its arguments; an id this client doesn't know, or
        // none (an older server), shows the server's own English.
        internal static string Server(string id, JArray args, string fallback)
        {
            if (string.IsNullOrEmpty(id) || !Has("server." + id)) return fallback;
            List<object> values = new List<object>();
            if (args != null)
                foreach (JToken arg in args) values.Add(arg.Type == JTokenType.String ? (string)arg : arg.ToString(Newtonsoft.Json.Formatting.None));
            return Format(T("server." + id), values.ToArray());
        }

        // A battle set by its id; a set this client doesn't know shows the
        // server's own label.
        internal static string Mode(string mode, string label)
        {
            switch (mode)
            {
                case "line": return T("common.line");
                case "frigates": return T("common.frigates");
                case "coastal": return T("common.coastal");
                default: return label ?? mode;
            }
        }

        // A lobby or draft phase as the server names it; one this client
        // doesn't know shows as it came.
        internal static string Phase(string phase)
        {
            switch (phase)
            {
                case "waiting": return T("phase.waiting");
                case "draft": return T("phase.draft");
                case "bans": case "draft-bans": return T("phase.bans");
                case "picks": case "draft-picks": return T("phase.picks");
                case "loadout": return T("phase.loadout");
                case "done": return T("phase.done");
                case "loading": return T("phase.loading");
                case "active": return T("phase.active");
                case "results": case "intermission": return T("phase.results");
                default: return phase;
            }
        }

        // A gun family as the lobby labels it (gun_families.json, in
        // Portuguese) or by its id; the families with a proper name keep it.
        internal static string Guns(string family)
        {
            switch (family)
            {
                case "Médio": case "medium": return T("guns.medium");
                case "Longo": case "long": return T("guns.long");
                case "Carronada": case "carronade": return T("guns.carronade");
                // The proper names, from an id as a ruleset writes it.
                case "congreve": return "Congreve";
                case "navy": return "Navy";
                case "blomefield": return "Blomefield";
                case "obusier": return "Obusier";
                default: return family;
            }
        }

        // A fitting slot's name. Servers send each slot's kind and index, and
        // a cannon slot's deck (DECK_1, DECK_FRONT, DECK_2_BACK, DECK_CENTRAL);
        // older ones send only a Portuguese label for the cannon decks.
        internal static string SlotLabel(JToken slot)
        {
            if (slot == null) return "";
            string kind = slot.Value<string>("kind"), deck = slot.Value<string>("deck"), label = slot.Value<string>("label");
            int? index = slot.Value<int?>("index");
            if (kind == "modules" && index.HasValue) return T("slot.module", index.Value + 1);
            if (kind == "books" && index.HasValue) return T("slot.book", index.Value + 1);
            if (!string.IsNullOrEmpty(deck))
            {
                if (deck == "DECK_CENTRAL") return T("slot.mortar");
                if (deck.EndsWith("_FRONT", StringComparison.Ordinal)) return T("slot.bow_chaser");
                if (deck.EndsWith("_BACK", StringComparison.Ordinal)) return T("slot.stern_chaser");
                int number;
                if (deck.StartsWith("DECK_", StringComparison.Ordinal)
                    && int.TryParse(deck.Substring(5), NumberStyles.None, CultureInfo.InvariantCulture, out number))
                    return T("slot.deck", number);
            }
            return Slot(label);
        }

        // An older lobby's Portuguese slot label (its golden files pinned
        // them), in the language in use.
        internal static string Slot(string label)
        {
            if (string.IsNullOrEmpty(label)) return label;
            string[,] numbered = { { "Convés ", "slot.deck" }, { "Módulo ", "slot.module" }, { "Livro ", "slot.book" } };
            for (int i = 0; i < numbered.GetLength(0); i++)
                if (label.StartsWith(numbered[i, 0], StringComparison.Ordinal))
                    return T(numbered[i, 1], label.Substring(numbered[i, 0].Length));
            if (label == "Módulo") return T("slot.module", "").Trim();
            if (label == "Livro") return T("slot.book", "").Trim();
            if (label == "Caça de proa") return T("slot.bow_chaser");
            if (label == "Caça de popa") return T("slot.stern_chaser");
            if (label == "Morteiro") return T("slot.mortar");
            return label;
        }

        private static Chosen Resolve()
        {
            Chosen known = current;
            if (known != null) return known;
            known = Read();
            current = known;
            return known;
        }

        // The game's language now (English when the game can't say).
        private static Chosen Read() { return Read(RawCode()); }
        private static Chosen Read(string raw)
        {
            Load();
            string wanted = English;
            try { wanted = Pick(raw); }
            catch (Exception) { }
            return new Chosen { Code = wanted, Table = tables[wanted] };
        }

        // The game's own code for its language; null when it can't say.
        private static string RawCode()
        {
            try { return code != null ? code() : null; }
            catch (Exception) { return null; }
        }

        private static string lastRaw;
        internal static int Reads;   // how many times Refresh looked the language up (tests)

        private static void Load()
        {
            if (tables != null) return;
            var read = new Dictionary<string, Dictionary<string, string>>();
            Assembly assembly = typeof(Lang).Assembly;
            foreach (string name in assembly.GetManifestResourceNames())
            {
                if (!name.StartsWith(ResourcePrefix, StringComparison.Ordinal) || !name.EndsWith(".json", StringComparison.Ordinal)) continue;
                string language = name.Substring(ResourcePrefix.Length, name.Length - ResourcePrefix.Length - 5).ToLowerInvariant();
                try
                {
                    using (Stream stream = assembly.GetManifestResourceStream(name))
                    using (var reader = new StreamReader(stream, Encoding.UTF8))
                    {
                        var table = new Dictionary<string, string>();
                        foreach (KeyValuePair<string, JToken> entry in JObject.Parse(reader.ReadToEnd()))
                            if (entry.Value.Type == JTokenType.String) table[entry.Key] = (string)entry.Value;
                        read[language] = table;
                    }
                }
                catch (Exception exception) { Log.Error("language file " + name, exception); }
            }
            if (!read.ContainsKey(English)) read[English] = new Dictionary<string, string>();
            english = read[English];
            tables = read;
        }
    }
}
