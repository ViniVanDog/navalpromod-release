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
        // The browser's update windows, the servers it shows, Install now's
        // installer arguments, a server's item values, and that the loader
        // closes the game only through the game's own exit.
        private static void BrowserDecisions()
        {
            Check("a chat line is sent as one line, without the ends' spaces", "a b", BrowserRules.ChatText("  a\nb\t "));
            Check("an empty chat line is not sent", "0 0", BrowserRules.ChatText(null).Length + " " + BrowserRules.ChatText(" \n").Length);
            Check("a chat line is cut at the server's 256 bytes, between letters", "128 256", BrowserRules.ChatText(new string('\u00e3', 200)).Length + " "
                  + System.Text.Encoding.UTF8.GetByteCount(BrowserRules.ChatText(new string('\u00e3', 200))));
            string pair = BrowserRules.ChatText("a" + string.Concat(System.Linq.Enumerable.Repeat("\U0001F6A2", 80)));
            Check("nor is a letter of two halves cut in two", "127 False", pair.Length + " " + char.IsHighSurrogate(pair[pair.Length - 1]));
            Check("a received line has its tags disarmed", "(b)Ada hi (size=90)", BrowserRules.ChatShown("<b>Ada hi <size=90>"));
            Check("an empty received line shows nothing", "", BrowserRules.ChatShown("\n"));
            // Update windows: turning automatic updates on is asked first.
            Check("dialog: confirm auto wins", BrowserDialog.ConfirmAuto, BrowserRules.Due(true, "0.2.0", Offer.Notice, null, false));
            Check("dialog: nothing newer", BrowserDialog.None, BrowserRules.Due(false, "0.2.0", Offer.None, null, false));
            Check("dialog: no release read", BrowserDialog.None, BrowserRules.Due(false, null, Offer.Notice, null, false));
            Check("dialog: a notice must be answered", BrowserDialog.Release, BrowserRules.Due(false, "0.2.0", Offer.Notice, null, false));
            Check("dialog: an install must be answered", BrowserDialog.Release, BrowserRules.Due(false, "0.2.0", Offer.Install, null, false));
            Check("dialog: Not now for this version", BrowserDialog.None, BrowserRules.Due(false, "0.2.0", Offer.Notice, "0.2.0", false));
            Check("dialog: Not now for an older one asks again", BrowserDialog.Release, BrowserRules.Due(false, "0.3.0", Offer.Notice, "0.2.0", false));
            Check("dialog: Later on an install", BrowserDialog.None, BrowserRules.Due(false, "0.2.0", Offer.Install, null, true));
            Check("dialog: Later doesn't hide a notice", BrowserDialog.Release, BrowserRules.Due(false, "0.2.0", Offer.Notice, null, true));

            // Servers: masters' list, favourites and recent (while they answer); Favourites only.
            List<string> favourites = new List<string> { "fav:27015" }, history = new List<string> { "old:27015" };
            Check("servers: listed", true, BrowserRules.Shows("listed:27015", true, false, favourites, history, false));
            Check("servers: favourite not listed, even offline", true, BrowserRules.Shows("fav:27015", false, false, favourites, history, false));
            Check("servers: recent and answering", true, BrowserRules.Shows("old:27015", false, true, favourites, history, false));
            Check("servers: recent but gone (a test server on this PC)", false, BrowserRules.Shows("old:27015", false, false, favourites, history, false));
            Check("servers: unknown", false, BrowserRules.Shows("other:27015", false, true, favourites, history, false));
            Check("favourites only: favourite", true, BrowserRules.Shows("fav:27015", false, false, favourites, history, true));
            Check("favourites only: listed hidden", false, BrowserRules.Shows("listed:27015", true, true, favourites, history, true));
            Check("favourites only: recent hidden", false, BrowserRules.Shows("old:27015", false, true, favourites, history, true));

            // Double click: twice on the same server, quickly.
            Check("double click: same server", true, BrowserRules.DoubleClick("a:1", 10f, "a:1", 10.3f));
            Check("double click: two servers", false, BrowserRules.DoubleClick("a:1", 10f, "b:1", 10.1f));
            Check("double click: too slow", false, BrowserRules.DoubleClick("a:1", 10f, "a:1", 11f));
            Check("double click: the first click", false, BrowserRules.DoubleClick(null, 0f, "a:1", .1f));
            Check("double click: a third click starts over", false, BrowserRules.DoubleClick("a:1", float.NegativeInfinity, "a:1", 10f));

            Check("ping: bands", "-1 0 1 2", string.Join(" ", new[] { -1f, 40f, 120f, 300f }.Select(BrowserRules.PingBand)));

            // Locations: the game's flag for the country, or its letters.
            Check("country: Germany is Prussia's slot", 11, BrowserRules.ServerCountry("DE"));
            Check("country: United States", 8, BrowserRules.ServerCountry("US"));
            Check("country: Portugal's flag is Promod's own", BrowserRules.Portugal, BrowserRules.ServerCountry("PT"));
            // Every one of them has its design, and none is left over.
            Check("flags: Portugal's designs", string.Join(" ", Enumerable.Range(0, BrowserRules.PortugalFlags.Length).Select(i => (BrowserRules.Portugal * 1000 + i).ToString()).ToArray()),
                string.Join(" ", typeof(Program).Assembly.GetManifestResourceNames().Where(n => n.StartsWith("flags/", StringComparison.Ordinal))
                    .Select(n => n.Substring(6).Replace("-woven", "").Replace(".png", "")).OrderBy(n => n, StringComparer.Ordinal).ToArray()));
            Check("flags: the servers take Portugal's codes", true, BrowserRules.Portugal * 1000 + BrowserRules.PortugalFlags.Length <= 99999);
            Check("country: no flag for Brazil", -1, BrowserRules.ServerCountry("BR"));
            Check("country: none given", -1, BrowserRules.ServerCountry(null));
            Check("country: every flag group the picker knows has its country", "CN DE DK ES FR PL RU SE US", string.Join(" ",
                new[] { "CN", "DE", "DK", "ES", "FR", "PL", "RU", "SE", "US" }.Where(c => BrowserRules.ServerCountry(c) == BrowserRules.FlagCountry(c + " - National", 0))));
            Check("flag: the national one", true, BrowserRules.NationalFlag("US - National"));
            Check("flag: Britain's national one", true, BrowserRules.NationalFlag("National"));
            Check("flag: a Cyrillic C sorts as a C", "Chris Condent", BrowserRules.FlagTitle("\u0421hris Condent "));
            Check("flag: another", false, BrowserRules.NationalFlag("US - Gadsden"));
            Check("flag: no description", false, BrowserRules.NationalFlag(null));

            // The star: one point up, notched between the points, same on both sides.
            Check("star: middle", true, BrowserRules.InStar(0, 0, 1));
            Check("star: top point", true, BrowserRules.InStar(0, .97f, 1));
            Check("star: straight down is a notch", false, BrowserRules.InStar(0, -.6f, 1));
            Check("star: outside", false, BrowserRules.InStar(.8f, .8f, 1));
            int lit = 0, lopsided = 0;
            for (int y = -50; y <= 50; y++)
                for (int x = -50; x <= 50; x++)
                {
                    bool inside = BrowserRules.InStar(x / 50f, y / 50f, .95f);
                    if (inside) lit++;
                    if (inside != BrowserRules.InStar(-x / 50f, y / 50f, .95f)) lopsided++;
                }
            Check("star: covers what a regular star does (1.12 r²)", true, Math.Abs(lit / 2500.0 - 1.1226 * .95 * .95) < .03);
            Check("star: same on both sides", 0, lopsided);

            // Install now: the installer waits for this game, then restarts it.
            Check("install arguments", "--update --target \"Z:/games/NAPromod\" --restart --wait-pid 316",
                  BrowserRules.InstallArguments("Z:/games/NAPromod\\", 316));

            // Item values: only numbers 0..3; a named effect over "*".
            Dictionary<string, float> factors = BrowserRules.Factors(JObject.Parse(
                "{\"*\": 0.5, \"ARMOR_THICKNESS\": 2, \"BAD\": 4, \"TEXT\": \"1\", \"NEG\": -1, \"ZERO\": 0}"));
            Check("factors kept", 3, factors.Count);
            Check("factors: zero kept", 0f, factors["ZERO"]);
            Check("factors: null", 0, BrowserRules.Factors(null).Count);
            List<KeyValuePair<float, List<int>>> groups = BrowserRules.Groups(
                new[] { "ARMOR_THICKNESS", "SPEED", "ZERO", "MASTS" }, factors);
            Check("groups", 3, groups.Count);
            Check("group 1 factor", 2f, groups[0].Key);
            Check("group 1", "0", string.Join(",", groups[0].Value));
            Check("group * factor", 0.5f, groups[1].Key);
            Check("group *", "1,3", string.Join(",", groups[1].Value));
            Check("group 0", "2", string.Join(",", groups[2].Value));
            List<KeyValuePair<float, List<int>>> plain = BrowserRules.Groups(new[] { "A", "B" }, new Dictionary<string, float> { { "B", 1.5f } });
            Check("no * leaves others at 1", "1:0|1.5:1", string.Join("|", plain.ConvertAll(g => g.Key + ":" + string.Join(",", g.Value))));

            // Flags under their real country, the code kept by the folder.
            Check("flag: Sweden filed under France", 7, BrowserRules.FlagCountry("SE - National", 3));
            Check("flag: HRE", 11, BrowserRules.FlagCountry("DE - HRE", 2));
            Check("flag: Courland is Poland's", 12, BrowserRules.FlagCountry("PL - Courland", 2));
            Check("flag: Dutch under Spain", 5, BrowserRules.FlagCountry("VP - Batavian", 2));
            Check("flag: China", 13, BrowserRules.FlagCountry("CN - Qing Blue Banner", 1));
            Check("flag: no code stays (Pirates)", 1, BrowserRules.FlagCountry("Blackbeard", 1));
            Check("flag: unknown code stays", 4, BrowserRules.FlagCountry("XX - Whatever", 4));
            Check("flag: a title with a dash stays", 4, BrowserRules.FlagCountry("Royal Naval Ensign - Siege of La Rochelle", 4));
            Check("flag: no description", 3, BrowserRules.FlagCountry(null, 3));

            // Loadouts: modules and books keep slot positions, perks are a list, clashing items replace each other.
            Func<int, int, bool> clash = (a, b) => a != b && a >= 100 && a < 110 && b >= 100 && b < 110;
            Func<IList<int>, string> list = each => string.Join(",", each);
            Check("item into an empty slot", "5,9,7", list(BrowserRules.Put(new[] { 5, 0, 7 }, 1, 9, 5, false, clash)));
            Check("item replaced", "5,0,9", list(BrowserRules.Put(new[] { 5, 0, 7 }, 2, 9, 5, false, clash)));
            Check("item past the last one keeps its slot", "5,0,0,9", list(BrowserRules.Put(new[] { 5 }, 3, 9, 5, false, clash)));
            Check("item removed: the others keep their slots", "0,0,7", list(BrowserRules.Put(new[] { 5, 0, 7 }, 0, 0, 5, false, clash)));
            Check("last item removed: no trailing empties", "5", list(BrowserRules.Put(new[] { 5, 0, 7 }, 2, 0, 5, false, clash)));
            Check("an item held in another slot changes places", "7,0,5", list(BrowserRules.Put(new[] { 5, 0, 7 }, 0, 7, 5, false, clash)));
            Check("an item chosen again in its slot stays", "5,0,7", list(BrowserRules.Put(new[] { 5, 0, 7 }, 2, 7, 5, false, clash)));
            Check("no such slot: nothing changes", "1,2", list(BrowserRules.Put(new[] { 1, 2 }, 2, 3, 2, false, clash)));
            Check("items beyond the slots go", "1,9", list(BrowserRules.Put(new[] { 1, 2, 3 }, 1, 9, 2, false, clash)));
            Check("a clashing item in another slot goes", "0,103,7", list(BrowserRules.Put(new[] { 101, 0, 7 }, 1, 103, 3, false, clash)));
            Check("a clashing item in the same slot is just replaced", "103,0,7", list(BrowserRules.Put(new[] { 101, 0, 7 }, 0, 103, 3, false, clash)));
            Check("perk into a free slot", "50,60", list(BrowserRules.Put(new[] { 50 }, 4, 60, 5, true, clash)));
            Check("perk replaced in its place", "60,70", list(BrowserRules.Put(new[] { 50, 70 }, 0, 60, 5, true, clash)));
            Check("perk removed: the rest close up", "70", list(BrowserRules.Put(new[] { 50, 70 }, 0, 0, 5, true, clash)));
            Check("another level of a held perk replaces it", "50,103", list(BrowserRules.Put(new[] { 101, 50 }, 2, 103, 5, true, clash)));
            int[] untouched = { 5, 0, 7 };
            BrowserRules.Put(untouched, 0, 9, 5, false, clash);
            Check("a preview changes nothing", "5,0,7", list(untouched));
            Check("what a choice takes off is told", "101|", list(BrowserRules.Replaced(new[] { 101, 0, 7 }, 1, 103, clash)) + "|" + list(BrowserRules.Replaced(new[] { 101, 0, 7 }, 0, 103, clash)));

            // A change in a server's lobby: only the slots the player touched.
            Check("learn: the changed slot", "1,9,3", list(BrowserRules.Learn(new[] { 1, 2, 3 }, new[] { 1, 2, 3 }, new[] { 1, 9, 3 })));
            Check("learn: what the server hid stays", "1,2,9", list(BrowserRules.Learn(new[] { 1, 2, 3 }, new[] { 1, 0, 3 }, new[] { 1, 0, 9 })));
            Check("learn: a server with fewer slots", "9,2,3", list(BrowserRules.Learn(new[] { 1, 2, 3 }, new[] { 1 }, new[] { 9 })));
            Check("learn: emptied", "0,2", list(BrowserRules.Learn(new[] { 1, 2 }, new[] { 1, 2, 0 }, new[] { 0, 2, 0 })));
            Check("learn: the first pick", "0,4", list(BrowserRules.Learn(new int[0], new[] { 0, 0 }, new[] { 0, 4 })));
            Check("learn perks: added, removed, hidden kept, an unknown level dropped", "8,6,5",
                  list(BrowserRules.LearnPerks(new[] { 7, 8, 5, 2 }, new[] { 7, 8 }, new[] { 8, 6 }, perk => perk != 2)));

            // The ship card.
            Check("numbers: two decimals or whole", "11.60 920", BrowserRules.NumberText(11.6f, true) + " " + BrowserRules.NumberText(920, false));
            Check("bonuses: signed, none when tiny", "+0.37|-120|", BrowserRules.BonusText(.37f, true) + "|" + BrowserRules.BonusText(-120, false) + "|" + BrowserRules.BonusText(.004f, true));
            Check("effects: a share, a small absolute change as one, a whole one, none", "-5%|+10%|+3|",
                  BrowserRules.EffectText(0, -.05f) + "|" + BrowserRules.EffectText(.1f, 0) + "|" + BrowserRules.EffectText(3, .2f) + "|" + BrowserRules.EffectText(0, 0));
            var before = new List<KeyValuePair<string, float>> { new KeyValuePair<string, float>("a", 1), new KeyValuePair<string, float>("b", 2) };
            var after = new List<KeyValuePair<string, float>> { new KeyValuePair<string, float>("c", 3), new KeyValuePair<string, float>("b", 1) };
            Func<List<BrowserRules.EffectChange>, string> changes = all => string.Join(" ", all.ConvertAll(e => e.Key + e.Difference + (e.Changed ? "!" : "")));
            Check("effects now, no preview", "a0 b0", changes(BrowserRules.Compare(before, null)));
            Check("a preview: one goes, one changes, one comes", "a-1! b-1! c3!", changes(BrowserRules.Compare(before, after)));
            Check("a preview of the same fitting changes nothing", "a0 b0", changes(BrowserRules.Compare(before, before)));
            Check("an item's effects on one line", "Cannons Reload: -5%" + BrowserRules.EffectSeparator + "Speed: +2%", BrowserRules.OneLineEffects("Cannons\nReload: -5%\n\nSpeed: +2%\nCannons\nReload: -5%\n"));
            Check("no effects text", "", BrowserRules.OneLineEffects(null));
            Check("better: more speed, less inertia, an unknown effect neither way", "1 -1 0",
                  BrowserRules.Better("Speed") + " " + BrowserRules.Better("TurnInertia") + " " + BrowserRules.Better("NO_SUCH"));

            // The game closes through its own exit (WM_CLOSE): under Proton
            // Application.Quit hangs once shutdown starts.
            string loader = Path.Combine(AppContext.BaseDirectory, "..", "..", "loader");
            string sources = Environment.GetEnvironmentVariable("PROMOD_LOADER_SOURCES") ?? loader;
            if (!Directory.Exists(sources)) { Console.WriteLine("skip: loader sources not found"); return; }
            // Which way each effect is better: as the lobby's rules have it.
            string rules = Path.Combine(sources, "..", "..", "server", "lobby", "rules.cpp");
            string table = File.ReadAllText(rules);
            table = table.Substring(table.IndexOf("directions() {", StringComparison.Ordinal));
            table = table.Substring(0, table.IndexOf("return table;", StringComparison.Ordinal));
            string[] halves = table.Split(new[] { "out[name] = 1;" }, StringSplitOptions.None);
            for (int way = 0; way < 2; way++)
            {
                MatchCollection names = Regex.Matches(halves[way], @"\b[A-Z][A-Z0-9]*(_[A-Z0-9]+)+\b");
                Check("the lobby's effects read, " + (way == 0 ? "more" : "less") + " is better", true, names.Count >= 20);
                foreach (Match name in names)
                    if (BrowserRules.Better(name.Value) != (way == 0 ? 1 : -1)) Check("better as in the lobby's rules: " + name.Value, way == 0 ? 1 : -1, BrowserRules.Better(name.Value));
            }
            int quits = 0;
            foreach (string file in Directory.GetFiles(sources, "*.cs"))
                foreach (string line in File.ReadAllLines(file))
                    if (Regex.IsMatch(line, @"Application\.Quit\s*\(") && !line.TrimStart().StartsWith("//")) quits++;
            Check("loader never calls Application.Quit", 0, quits);
        }
    }
}
