using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    internal static partial class Program
    {
        // The installer's language: used until the player changes the game's.
        private static void InstallerLanguage()
        {
            string file = Path.Combine(Path.GetTempPath(), "promod-language-" + Guid.NewGuid().ToString("N") + ".txt");
            try
            {
                Check("choice: none follows the game", "de", new LanguageChoice(file).Code("de", true));
                File.WriteAllText(file, "pt\n");
                LanguageChoice first = new LanguageChoice(file);
                Check("choice: used before the game settles", "pt", first.Code("ru", false));
                Check("choice: nothing recorded before it settles", "pt\n", File.ReadAllText(file));
                Check("choice: used over the game's", "pt", first.Code("en", true));
                Check("choice: the game's language is recorded", "pt\nen\n", File.ReadAllText(file));
                LanguageChoice later = new LanguageChoice(file);
                Check("choice: holds at the next start", "pt", later.Code("en", true));
                Check("choice: a language picked in the game wins", "fr", later.Code("fr", true));
                Check("choice: and the file is gone", false, File.Exists(file));
                Check("choice: for good", "en", later.Code("en", true));
                // Picked in the settings window, the game in English.
                LanguageChoice window = new LanguageChoice(file);
                window.Choose("pt", "en");
                Check("settings: Portuguese at once", "pt", window.Code("en", true));
                Check("settings: kept for the next start", "pt", new LanguageChoice(file).Code("en", true));
                window.Choose("de", "en");
                Check("settings: German at once, the game still English", "de", window.Code("en", true));
                Check("settings: the game followed once it is German too", "de", new LanguageChoice(file).Code("de", true));
                Check("settings: and no choice left", false, File.Exists(file));
                window.Choose("pt", "en"); window.Choose("en", "en");
                Check("settings: the game's own language needs no choice", false, File.Exists(file));
                Check("settings: back to the game's", "fr", window.Code("fr", true));
            }
            finally { File.Delete(file); }
        }

        // The settings window's own sums.
        private static void Settings()
        {
            string[] game = { "en", "ru", "de", "fr", "es-ES" };
            Check("settings: the game has Spanish, by a region", 4, SettingsRules.GameLanguage("es", game));
            Check("settings: the game has no Portuguese", -1, SettingsRules.GameLanguage("pt", game));
            Check("settings: a game language without a code", -1, SettingsRules.GameLanguage("pt", new[] { "", null }));
            Check("settings: every language is offered once", string.Join(",", Lang.Languages.OrderBy(code => code)),
                  string.Join(",", SettingsRules.Languages.Select(language => language.Key).OrderBy(code => code)));
            Check("settings: pt-BR shown as Portuguese", "Português (Brasil)", SettingsRules.Languages[SettingsRules.LanguageIndex("pt-BR")].Value);
            Check("settings: saved resolution", 2, SettingsRules.Position(2, 5));
            Check("settings: a resolution of another monitor", 4, SettingsRules.Position(9, 5));
            Check("settings: none saved", 4, SettingsRules.Position(-1, 5));
            Check("settings: no resolutions at all", -1, SettingsRules.Position(0, 0));
            Check("settings: volume", "80%", SettingsRules.Percent(.8f));
            Check("settings: volume out of range", "100%", SettingsRules.Percent(3));
        }

        // Texts: the file for the game's language, English for the rest, the
        // server's ids and slot names; every language has every text with
        // the same {0}, {1}…; every text the loader asks for exists, and every
        // id the lobby sends has its text.
        private static void Languages()
        {
            InstallerLanguage();
            Settings();
            Func<string> saved = Lang.Code;
            Check("lang: pt-BR reads pt", "pt", Lang.Pick("pt-BR"));
            Check("lang: pt_br reads pt", "pt", Lang.Pick("pt_br"));
            Check("lang: pt", "pt", Lang.Pick("pt"));
            Check("lang: en", "en", Lang.Pick("en"));
            foreach (string shipped in new[] { "es", "fr", "de", "ru", "pl" })
            {
                Check("lang: " + shipped, shipped, Lang.Pick(shipped));
                Check("lang: " + shipped + " with a region", shipped, Lang.Pick(shipped + "-" + shipped.ToUpperInvariant()));
            }
            Check("lang: no file reads English", "en", Lang.Pick("zh-CN"));
            Check("lang: none", "en", Lang.Pick(null));

            Lang.Code = () => "pt-BR";
            Check("lang: Portuguese", "Fechar", Lang.T("common.close"));
            Check("lang: filled in", "Rodada de banimento 2 de 3: cada equipe bane um navio.", Lang.T("lobby.ban_round_of_each_team", 2, 3));
            Check("lang: slot label kept", "Convés 2", Lang.Slot("Convés 2"));
            IDictionary<string, string> pt = Lang.Table("pt");
            string kept = pt["common.close"];
            pt.Remove("common.close");
            Check("lang: missing text reads English", "Close", Lang.T("common.close"));
            pt["common.close"] = kept;
            Check("lang: unknown key shows itself", "no.such.key", Lang.T("no.such.key"));
            Check("lang: no values, the text as it is", "Rodada de banimento {0} de {1}: cada equipe bane um navio.", Lang.T("lobby.ban_round_of_each_team"));
            Check("lang: server text", "Escolha uma equipe primeiro.", Lang.Server("choose_team", null, "choose a team first"));
            Check("lang: server text with values", "Um apelido tem de 1 a 24 caracteres.",
                  Lang.Server("name_length", new JArray("24"), "a nickname has 1 to 24 characters"));
            Check("lang: unknown server id shows its English", "a new refusal", Lang.Server("not_yet_known", null, "a new refusal"));
            Check("lang: no server id shows its English", "an old refusal", Lang.Server(null, null, "an old refusal"));

            Lang.Code = () => "en";
            Check("lang: English", "Close", Lang.T("common.close"));
            Check("lang: deck", "Deck 2", Lang.Slot("Convés 2"));
            Check("lang: module", "Module 3", Lang.Slot("Módulo 3"));
            Check("lang: book", "Book 1", Lang.Slot("Livro 1"));
            Check("lang: bow chaser", "Bow chaser", Lang.Slot("Caça de proa"));
            Check("lang: stern chaser", "Stern chaser", Lang.Slot("Caça de popa"));
            Check("lang: mortar", "Mortar", Lang.Slot("Morteiro"));
            Check("lang: slot from its deck", "Deck 3", Lang.SlotLabel(JObject.Parse(@"{""kind"": ""cannons"", ""index"": 4, ""deck"": ""DECK_3"", ""label"": ""Convés 3""}")));
            Check("lang: second bow chaser", "Bow chaser", Lang.SlotLabel(JObject.Parse(@"{""kind"": ""cannons"", ""index"": 1, ""deck"": ""DECK_2_FRONT"", ""label"": ""Caça de proa""}")));
            Check("lang: stern chaser deck", "Stern chaser", Lang.SlotLabel(JObject.Parse(@"{""kind"": ""cannons"", ""index"": 0, ""deck"": ""DECK_BACK""}")));
            Check("lang: mortar deck", "Mortar", Lang.SlotLabel(JObject.Parse(@"{""kind"": ""cannons"", ""index"": 0, ""deck"": ""DECK_CENTRAL""}")));
            Check("lang: an older server's deck", "Deck 1", Lang.SlotLabel(JObject.Parse(@"{""kind"": ""cannons"", ""index"": 0, ""label"": ""Convés 1""}")));
            Check("lang: module from its index", "Module 2", Lang.SlotLabel(JObject.Parse(@"{""kind"": ""modules"", ""index"": 1, ""label"": ""Módulo 2""}")));
            Check("lang: book from its index", "Book 1", Lang.SlotLabel(JObject.Parse(@"{""kind"": ""books"", ""index"": 0}")));
            Check("lang: server English", "Choose a team first.", Lang.Server("choose_team", null, "choose a team first"));

            // A switch in the game's options: Refresh reports it once.
            string game = "en";
            int changes = 0;
            Action counted = delegate { changes++; };
            Lang.Changed += counted;
            Lang.Code = () => game;
            Check("lang: first read is no change", false, Lang.Refresh());
            game = "pt-BR";
            Check("lang: a switch is a change", true, Lang.Refresh());
            Check("lang: switched", "pt", Lang.Current);
            Check("lang: switched text", "Fechar", Lang.T("common.close"));
            Check("lang: no switch, no change", false, Lang.Refresh());
            Check("lang: Changed raised once", 1, changes);
            // Refresh runs every frame: while the game's code stays the same, nothing is looked up again.
            int reads = Lang.Reads;
            for (int frame = 0; frame < 100; frame++) Lang.Refresh();
            Check("lang: an unchanged code is not looked up every frame", reads, Lang.Reads);
            game = "en";
            Check("lang: a switch is still seen at once", true, Lang.Refresh());
            Check("lang: and looked up once", reads + 1, Lang.Reads);
            Check("lang: Changed raised for the second switch", 2, changes);
            Lang.Changed -= counted;
            Lang.Code = () => { throw new InvalidOperationException("no game"); };
            Check("lang: no game reads English", "Close", Lang.T("common.close"));
            Lang.Code = saved;

            // The files: every language has every English text, with the same
            // placeholders, and each one formats.
            IDictionary<string, string> english = Lang.Table("en");
            Check("lang: English is loaded", true, english != null && english.Count > 100);
            Check("lang: Portuguese is shipped", true, Lang.Languages.Contains("pt"));
            foreach (string language in Lang.Languages)
            {
                IDictionary<string, string> table = Lang.Table(language);
                List<string> missing = english.Keys.Where(key => !table.ContainsKey(key)).ToList();
                List<string> extra = table.Keys.Where(key => !english.ContainsKey(key)).ToList();
                Check("lang " + language + ": no missing text", "", string.Join(", ", missing));
                Check("lang " + language + ": no text English lacks", "", string.Join(", ", extra));
                List<string> differing = new List<string>(), broken = new List<string>();
                foreach (KeyValuePair<string, string> entry in table)
                {
                    string source;
                    if (!english.TryGetValue(entry.Key, out source)) continue;
                    if (Placeholders(source) != Placeholders(entry.Value)) differing.Add(entry.Key);
                    try { string.Format(entry.Value, new object[10]); }
                    catch (FormatException) { broken.Add(entry.Key); }
                }
                Check("lang " + language + ": same placeholders as English", "", string.Join(", ", differing));
                Check("lang " + language + ": every text formats", "", string.Join(", ", broken));
            }

            // The loader's sources: each Lang.T key exists and each text is used;
            // the lobby's: each client_text id has its "server." text and back.
            string loader = Environment.GetEnvironmentVariable("PROMOD_LOADER_SOURCES")
                            ?? Path.Combine(AppContext.BaseDirectory, "..", "..", "loader");
            if (!Directory.Exists(loader)) { Console.WriteLine("skip: loader sources not found"); return; }
            HashSet<string> used = new HashSet<string>();
            foreach (string file in Directory.GetFiles(loader, "*.cs"))
                foreach (Match match in Regex.Matches(File.ReadAllText(file), @"(?:\b(?:T\(|Fail\(\w+,\s*)""([a-z]+\.[a-z0-9_]+)""|""((?:settings|local|demos)\.[a-z0-9_]+)"")"))
                    used.Add(match.Groups[1].Success ? match.Groups[1].Value : match.Groups[2].Value);
            Check("lang: every key the loader asks for exists", "", string.Join(", ", used.Where(key => !english.ContainsKey(key))));
            Check("lang: every text is used", "", string.Join(", ", english.Keys.Where(key =>
                !used.Contains(key) && !key.StartsWith("server.", StringComparison.Ordinal) && !key.StartsWith("slot.", StringComparison.Ordinal))));
            string lobby = Environment.GetEnvironmentVariable("PROMOD_LOBBY_SOURCES") ?? Path.Combine(loader, "..", "..", "server", "lobby");
            if (!Directory.Exists(lobby)) { Console.WriteLine("skip: lobby sources not found"); return; }
            HashSet<string> sent = new HashSet<string>();
            foreach (string file in Directory.GetFiles(lobby, "*.cpp").Concat(Directory.GetFiles(lobby, "*.h")))
                foreach (Match match in Regex.Matches(File.ReadAllText(file), @"client_text\(\s*""([a-z0-9_]+)"""))
                    sent.Add(match.Groups[1].Value);
            Check("lang: the lobby sends ids", true, sent.Count > 50);
            Check("lang: every id the lobby sends has its text", "", string.Join(", ", sent.Where(id => !english.ContainsKey("server." + id))));
            Check("lang: every server text has its id in the lobby", "", string.Join(", ", english.Keys.Where(key =>
                key.StartsWith("server.", StringComparison.Ordinal) && !sent.Contains(key.Substring(7)))));
        }

        private static string Placeholders(string text)
        {
            return string.Join(",", Regex.Matches(text, @"\{\d+\}").Cast<Match>().Select(match => match.Value).Distinct().OrderBy(value => value));
        }
    }
}
