using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Net;
using System.Text.RegularExpressions;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // The Offline / LAN page: the server.cfg it writes and what it picks.
    // server/tools/e2e_local.py starts the real server with these files.
    internal static partial class Program
    {
        private const string LocalMaps = @"{""maps"":[{""id"":""santos@line"",""name"":""Santos"",""enabled"":true,""modes"":[""line""]},{""id"":""santos@coastal"",""name"":""Santos"",""enabled"":true,""modes"":[""coastal""]},
            {""id"":""recife@line"",""name"":""Recife"",""modes"":[""line""]},{""id"":""off@line"",""name"":""Off"",""enabled"":false,""modes"":[""line""]},{""name"":""no id"",""modes"":[""line""]},
            {""id"":""port-79"",""name"":""Kingston"",""modes"":[""line"",""frigates""]},{""id"":""no-sets"",""name"":""None""},{""id"":""new"",""name"":""New"",""modes"":[""galleys""]}]}";

        // Arenas named as the server's own are: <map>@<set>.
        private static List<LocalGame.Arena> Named(params string[] ids)
        {
            return ids.Select(id => new LocalGame.Arena { Id = id, Name = id, Sets = new List<string> { id.Substring(id.IndexOf('@') + 1) } }).ToList();
        }

        private static void Local()
        {
            List<LocalGame.Arena> arenas = LocalGame.Arenas(LocalMaps);
            Check("local: enabled maps only", "santos@line,santos@coastal,recife@line,port-79", string.Join(",", arenas.Select(arena => arena.Id)));
            Check("local: each map named once", "Santos,Recife,Kingston", string.Join(",", LocalGame.MapNames(arenas)));
            Check("local: any map, any ships", 4, LocalGame.Chosen(arenas, LocalGame.AnyMap, "").Count);
            Check("local: one map and set", "santos@coastal", string.Join(",", LocalGame.Chosen(arenas, "Santos", "coastal").Select(arena => arena.Id)));
            Check("local: an arena of two sets, whatever its id", "port-79", string.Join(",", LocalGame.Chosen(arenas, LocalGame.AnyMap, "frigates").Select(arena => arena.Id)));
            Check("local: a map without that set", 0, LocalGame.Chosen(arenas, "Recife", "coastal").Count);

            // The very file the installer puts beside the game.
            string shipped = Path.Combine(Environment.GetEnvironmentVariable("PROMOD_ARENAS") ?? "", "maps.json");
            if (!File.Exists(shipped)) Console.WriteLine("skip: shipped maps.json (no PROMOD_ARENAS folder)");
            else
            {
                List<LocalGame.Arena> real = LocalGame.Arenas(File.ReadAllText(shipped));
                Check("local: every shipped map is offered", JObject.Parse(File.ReadAllText(shipped))["maps"].Count(map => map.Value<bool?>("enabled") != false), real.Count);
                foreach (string set in LocalGame.Sets) Check("local: shipped maps for \"" + set + "\"", true, LocalGame.Chosen(real, LocalGame.AnyMap, set).Count > 0);
            }

            List<LocalGame.Arena> all = Named("santos@line", "recife@line");
            var mine = new LocalGame.Choices { Bots = false, Password = "secret" };
            string game = LocalGame.Config(mine, "Ana", 27980, all);
            Check("local: listens on this computer and its network, with or without one", "0.0.0.0", Setting(game, "bind"));
            Check("local: joins from this computer and private networks only, never the internet", "on", Setting(game, "network_only"));
            Check("local: no public address: each player gets the battle at the address they joined", "", Setting(game, "public_ip"));
            Check("local: the password, optional", "secret", Setting(game, "password"));
            Check("local: bots off when chosen", "off", Setting(game, "bots"));
            Check("local: the maps", "santos@line, recife@line", Setting(game, "maps"));
            string against = LocalGame.Config(new LocalGame.Choices(), "Ana", 27960, all);
            Check("local: bots by default", "fill", Setting(against, "bots"));
            Check("local: no password by default", "", Setting(against, "password"));
            Check("local: open to the network against bots too", "on", Setting(against, "network_only"));
            string offline = against, lan = game;

            // Never on a master, whatever is typed.
            string typed = "x\n[master]\nurls = http://master.navalpromod.org\r\n; #";
            string attacked = LocalGame.Config(new LocalGame.Choices { Password = typed }, typed, 27960, all);
            foreach (string file in new[] { offline, lan, attacked })
            {
                Check("local: one master section", 1, Regex.Matches(file, @"^\[master\]", RegexOptions.Multiline).Count);
                Check("local: no master, ever", "", string.Join("|", Regex.Matches(file, @"^urls *=(.*)$", RegexOptions.Multiline).Cast<Match>().Select(match => match.Groups[1].Value.Trim())));
                Check("local: does not update itself", "off", Setting(file, "auto"));
            }
            Check("local: a comment sign cannot cut a password", "a _b;c", LocalGame.Value(" a ;b;c ", 64));
            Check("local: nor start one", "_ab", LocalGame.Value("#ab", 64));

            Check("local: first port", 27960, LocalGame.FreePort(port => true));
            Check("local: next port when one is taken", 27980, LocalGame.FreePort(port => port != 27960));
            Check("local: the commands' port counts too", 27980, LocalGame.FreePort(port => port != 27969));
            Check("local: none free", 0, LocalGame.FreePort(port => false));
            Check("local: a typed port", "29000 0 0", LocalGame.TypedPort(29000, port => true) + " " + LocalGame.TypedPort(29000, port => port != 29000) + " " + LocalGame.TypedPort(29000, port => port != 29009));
            using (var taken = new System.Net.Sockets.UdpClient(new IPEndPoint(IPAddress.Any, 0)))
                Check("local: a port in use is not free", false, LocalGame.PortFree(((IPEndPoint)taken.Client.LocalEndPoint).Port));
            Check("local: home network", "192.168.0.10", LocalGame.Usable(IPAddress.Parse("192.168.0.10")));
            foreach (string useless in new[] { "127.0.0.1", "169.254.3.4", "0.0.0.0", "fe80::1" })
                Check("local: not a network address: " + useless, null, LocalGame.Usable(IPAddress.Parse(useless)));
            Check("local: the server's reason", "santos@x is not an arena", LocalGame.Reason("2026-12-22 04:28:33,439 ERROR promod_server: santos@x is not an arena"));
            Check("local: other lines give none", null, LocalGame.Reason("2026-12-22 04:28:33,439 INFO promod_server: up"));
        }

        private static string Setting(string file, string key)
        {
            Match match = Regex.Match(file, "^" + key + @" *= *(.*)$", RegexOptions.Multiline);
            return match.Success ? match.Groups[1].Value.Trim() : null;
        }

        private static readonly string ServerFolder = Environment.GetEnvironmentVariable("PROMOD_SERVER") ?? Path.Combine(AppContext.BaseDirectory, "..", "..", "..", "server");
        private static JObject Shipped(params string[] path) { return JObject.Parse(File.ReadAllText(Path.Combine(ServerFolder, Path.Combine(path)))); }

        // Every setting of the page (LocalRules): what is typed, what is kept, what the server is given.
        private static void LocalSettings()
        {
            JObject basis = Shipped("rulesets", "public", "ruleset.json"), match = Shipped("rulesets", "match", "ruleset.json"), draft = Shipped("data", "draft_rules.json");
            var option = LocalRules.Options.Concat(LocalRules.SetOptions).ToDictionary(each => each.Id);
            Check("rules: each option once", LocalRules.Options.Length + LocalRules.SetOptions.Length, option.Count);
            JToken read;
            Func<string, string, string> typed = (id, text) => LocalRules.Read(option[id], text, out read) ? LocalRules.Show(read) : "refused";
            Check("rules: a number", "0.35", typed("battle.floodingScale", " 0.35 "));
            Check("rules: a decimal comma", "0.35", typed("battle.floodingScale", "0,35"));
            Check("rules: above 0, not 0", "refused", typed("battle.floodingScale", "0"));
            Check("rules: 0 where it is allowed", "0", typed("battle.fireChanceScale", "0"));
            Check("rules: the highest", "10", typed("battle.floodingScale", "10"));
            foreach (string wrong in new[] { "10.1", "-1", "abc", "", "1e1", "NaN", "Infinity", "1 2", "0x5" }) Check("rules: refused " + wrong, "refused", typed("battle.floodingScale", wrong));
            Check("rules: a whole number", "refused", typed("battle.repairUses", "2.5"));
            Check("rules: an unknown choice", "refused", typed("sailing.model", "arcade"));
            Check("rules: one line of text", "a b", typed("server.motd", "a\n b"));

            // What stands in an empty box: the ruleset's value, the draft rules', the server's.
            Func<string, string, string> own = (id, set) => LocalRules.Own(option[id], set, basis, draft);
            Check("rules: own value of the ruleset", "0.2", own("battle.floodingScale", null));
            Check("rules: of the draft rules", "30", own("format.banSeconds", null));
            Check("rules: a set's bans", "2", own("sets.bansPerTeam", "frigates"));
            Check("rules: of the server", "60", own("format.freePickSeconds", null));
            foreach (LocalRules.Option each in LocalRules.Options)
                if (each.Section != LocalRules.Server) Check("rules: an empty box shows a value: " + each.Id, true, LocalRules.Own(each, null, basis, draft).Length > 0);
            foreach (string kind in new[] { "modules", "books", "perks" })
                foreach (JProperty place in ((JObject)Shipped("data", "class_rules.json")["classes"]).Properties())
                    Check("rules: slots shown for " + kind, LocalRules.SetOptions.First(each => each.Key == (kind == "modules" ? "upgradeSlots" : kind == "books" ? "bookSlots" : "perkSlots")).Default,
                          LocalRules.Show(place.Value[kind][kind == "perks" ? "maxPerks" : "maxSlots"]));
            Check("rules: every gun family", string.Join(",", ((JObject)Shipped("data", "gun_families.json")["families"]).Properties().Select(each => each.Name).OrderBy(name => name)),
                  string.Join(",", LocalRules.Guns.OrderBy(name => name)));
            foreach (string family in LocalRules.Guns) Check("rules: a name for " + family, false, Lang.Guns(family) == family);

            // Nothing changed is the shipped ruleset, value for value.
            var changes = new JObject();
            Check("rules: nothing changed", true, JToken.DeepEquals(basis, LocalRules.Document(basis, changes, draft)));
            Check("rules: and none counted", 0, LocalRules.Count(changes));
            LocalRules.Put(changes, 1.5, "battle", "floodingScale");
            JObject made = LocalRules.Document(basis, changes, draft);
            Check("rules: a changed value", 1.5, (double)made["battle"]["floodingScale"]);
            Check("rules: the shipped one is left alone", 0.2, (double)basis["battle"]["floodingScale"]);
            Check("rules: the others stay", 3, (int)made["battle"]["repairUses"]);
            LocalRules.Put(changes, null, "battle", "floodingScale");
            Check("rules: taken back, nothing is left", false, changes.HasValues);

            // Ships of each rate decide the size.
            Check("rules: a line team", "2,2,1,0,0,0,0", string.Join(",", LocalRules.Ships(changes, draft, "line")));
            Check("rules: a third 3rd rate", true, LocalRules.SetShips(changes, draft, "line", 3, 3));
            Check("rules: seven ships", 7, LocalRules.TeamSize(changes, draft, "line"));
            Check("rules: the other sets stay", 5, LocalRules.TeamSize(changes, draft, "coastal"));
            Check("rules: the size follows", 7, (int)LocalRules.Document(basis, changes, draft)["sets"]["line"]["teamSize"]);
            Check("rules: too many ships", false, LocalRules.SetShips(changes, draft, "line", 1, 24));
            Check("rules: fewer than none", false, LocalRules.SetShips(changes, draft, "line", 1, -1));
            Check("rules: still seven", 7, LocalRules.TeamSize(changes, draft, "line"));
            LocalRules.SetShips(changes, draft, "line", 3, 1);
            Check("rules: back to its own: no change", false, changes.HasValues);
            foreach (int each in new[] { 1, 2, 3 }) if (each > 1) LocalRules.SetShips(changes, draft, "line", each, 0);
            Check("rules: a team needs a ship", false, LocalRules.SetShips(changes, draft, "line", 1, 0));
            Check("rules: match asks for no more captains than seats", 5, (int)LocalRules.Document(match, changes, draft)["format"]["minPerTeam"]);
            foreach (string set in LocalRules.SetIds) LocalRules.Resize(changes, draft, set, 1);
            Check("rules: nor in a duel", 1, (int)LocalRules.Document(match, changes, draft)["format"]["minPerTeam"]);

            // The ready sizes; the hosting guide shows the same.
            string guide = Path.Combine(ServerFolder, "..", "..", "docs", "hosts", "Hosting a server.md");
            foreach (string set in LocalRules.SetIds)
                foreach (int size in LocalRules.Sizes)
                {
                    LocalRules.Resize(changes, draft, set, size);
                    Check("rules: " + set + " " + size + "v" + size, size, LocalRules.TeamSize(changes, draft, set));
                    if (size == 5) Check("rules: 5v5 is the set's own", null, LocalRules.At(changes, "sets", set));
                }
            changes = new JObject();
            foreach (Match example in Regex.Matches(File.ReadAllText(guide), "```json\n(\"sets\": \\{\n  \"line\": \\{\"teamSize\".*?)```", RegexOptions.Singleline))
            {
                JToken line = JObject.Parse("{" + example.Groups[1].Value + "}")["sets"]["line"];
                LocalRules.Resize(changes, draft, "line", (int)line["teamSize"]);
                Check("rules: the guide's " + line["teamSize"], true, JToken.DeepEquals(line, LocalRules.Document(basis, changes, draft)["sets"]["line"]));
            }
            Check("rules: the biggest is the guide's", 25, LocalRules.TeamSize(changes, draft, "line"));
            Check("rules: room for both teams", 50, LocalRules.Players(changes, draft, new List<string>(), "public"));
            Check("rules: of the sets played", 16, LocalRules.Players(changes, draft, new List<string> { "coastal" }, "public"));
            Check("rules: teams that grow get slots to grow into", 50, LocalRules.Players(JObject.Parse(@"{""format"":{""autoGrow"":true}}"), draft, new List<string>(), "public"));
            LocalRules.Put(changes, 20, "server", "max_players");
            Check("rules: unless the host says", 20, LocalRules.Players(changes, draft, new List<string>(), "public"));

            Check("rules: but room for those a round waits for", 40, LocalRules.Players(JObject.Parse(@"{""server"":{""max_players"":2},""format"":{""minPerTeam"":25},""sets"":{""line"":{""pickMode"":""free"",""teamSize"":20}}}"), draft, new List<string>(), "public"));
            Check("rules: five a side in match", (int)Shipped("rulesets", "match", "ruleset.json")["format"]["minPerTeam"] * 2, LocalRules.Players(JObject.Parse(@"{""server"":{""max_players"":2}}"), draft, new List<string>(), "match"));

            // Any size, a step at a time, and back; how ships are chosen keeps the size.
            foreach (string set in LocalRules.SetIds)
            {
                changes = new JObject();
                string shape = "";
                for (int size = 6; size <= 25; size++)
                {
                    int[] before = LocalRules.Ships(changes, draft, set);
                    LocalRules.SetSize(changes, draft, set, size);
                    int[] after = LocalRules.Ships(changes, draft, set);
                    if (LocalRules.TeamSize(changes, draft, set) != size || after.Sum() != size || after.Zip(before, (now, old) => now - old).Any(more => more < 0)) shape += " " + size;
                }
                Check("rules: one ship more each step, " + set, "", shape);
                Check("rules: not 26", false, LocalRules.SetSize(changes, draft, set, 26));
                Check("rules: nor none", false, LocalRules.SetSize(changes, draft, set, 0));
                LocalRules.SetSize(changes, draft, set, 5);
                Check("rules: five again is no change, " + set, false, changes.HasValues);
                LocalRules.SetSize(changes, draft, set, 9);
                int[] nine = LocalRules.Ships(changes, draft, set);
                LocalRules.SetFree(changes, draft, set, true);
                Check("rules: a free pick keeps the rates", string.Join(",", nine), string.Join(",", LocalRules.Ships(changes, draft, set)));
                LocalRules.SetAnyRate(changes, draft, set, true);
                Check("rules: any rate keeps the size", "True 9", LocalRules.AnyRate(changes, set) + " " + LocalRules.TeamSize(changes, draft, set));
                LocalRules.SetSize(changes, draft, set, 10); LocalRules.SetFree(changes, draft, set, false);
                Check("rules: so does a draft again", "False 10 10", LocalRules.AnyRate(changes, set) + " " + LocalRules.TeamSize(changes, draft, set) + " " + LocalRules.Ships(changes, draft, set).Sum());
                Check("rules: and leaves nothing empty behind", true, JToken.DeepEquals(changes, LocalRules.Clean(changes)));
                LocalRules.SetSize(changes, draft, set, 5); LocalRules.SetFree(changes, draft, set, true); LocalRules.SetAnyRate(changes, draft, set, false);
                Check("rules: a free pick of the set's own rates is not any rate", false, LocalRules.AnyRate(changes, set));
                Check("rules: the size and the rates agree", true, (int)LocalRules.Document(basis, changes, draft)["sets"][set]["teamSize"] == 5);
            }

            // Two ends of a range never cross.
            made = LocalRules.Document(basis, JObject.Parse(@"{""battle"":{""spawnDistanceMin"":900,""spawnGapMax"":1.5}}"), draft);
            Check("rules: the longest distance follows the shortest", "900 1.5", LocalRules.Show(made["battle"]["spawnDistanceMax"]) + " " + LocalRules.Show(made["battle"]["spawnGapMin"]));

            foreach (string right in new[] { "", "30.0.0.0/8", "203.0.113.7", "30.0.0.0/8, 10.1.2.3/32,1.2.3.4" }) Check("rules: networks " + right, right, typed("server.networks", right));
            foreach (string wrong in new[] { "hamachi", "30.0.0.0/7", "30.0.0.0/33", "30.0.0", "300.0.0.1", "1.2.3.4,", "1.2.3.4 5.6.7.8", "fe80::1" }) Check("rules: refused networks " + wrong, "refused", typed("server.networks", wrong));

            // What the server says the settings come to.
            LocalGame.Outcome outcome = LocalGame.Outcome.Read(new List<string> { "2026-12-24 01:00:00,000 WARNING promod: x", @"CHECK {""line"":{""teamSize"":18,""copies"":2,""cap"":3108.0,""floor"":2900.5,""bans"":6}}" });
            Check("check: read", "18 2 3108 2900.5 6", string.Join(" ", new[] { outcome.Sets["line"].TeamSize, outcome.Sets["line"].Copies, outcome.Sets["line"].Cap, outcome.Sets["line"].Floor, outcome.Sets["line"].Bans }.Select(each => ((double)each).ToString(System.Globalization.CultureInfo.InvariantCulture))));
            Check("check: nothing wrong", null, outcome.Wrong);
            Check("check: refused, in the server's words", "line: no legal team", LocalGame.Outcome.Read(new List<string> { "2026-12-24 01:00:00,000 ERROR promod_server: line: no legal team" }).Wrong);
            LocalGame.Outcome.Set grown = LocalGame.Outcome.Read(new List<string> { @"CHECK {""line"":{""teamSize"":5,""copies"":1,""cap"":1075.0,""floor"":0,""bans"":2,""grown"":{""teamSize"":25,""copies"":3,""cap"":4000.5,""bans"":2,""ships"":null}}}" }).Sets["line"].Grown;
            Check("check: how far it grows", "25 3 4000.5", grown.TeamSize + " " + grown.Copies + " " + grown.Cap.ToString(System.Globalization.CultureInfo.InvariantCulture));
            Check("check: does not grow", true, outcome.Sets["line"].Grown == null);
            Check("check: nothing said", 0, LocalGame.Outcome.Read(new List<string>()).Sets.Count);
            Check("bans: the set's own", "2 2 0", string.Join(" ", LocalRules.SetIds.Select(set => LocalRules.Bans(new JObject(), basis, draft, set).ToString())));
            Check("bans: a host's", 6, LocalRules.Bans(JObject.Parse(@"{""sets"":{""line"":{""bansPerTeam"":6}}}"), basis, draft, "line"));

            // Settings handed to a friend, as a chat would show them.
            var mine = new LocalGame.Choices { Base = "match", Set = "line", Map = "santos", Bots = false, Password = "secret", Rules = JObject.Parse(@"{""server"":{""port"":29000,""networks"":""30.0.0.0/8"",""max_players"":20},""sets"":{""line"":{""pickMode"":""free""}},""items"":{""1601"":{""offered"":false}}}") };
            string shared = mine.Share();
            Check("share: one line, nothing of the host's own", "False False False False", shared.Contains("\n") + " " + shared.Contains("secret") + " " + shared.Contains("29000") + " " + shared.Contains("30.0.0.0"));
            Check("share: the host keeps theirs", "29000", LocalRules.Show(LocalRules.At(mine.Rules, "server", "port")));
            var theirs = new LocalGame.Choices { Password = "own", Rules = JObject.Parse(@"{""server"":{""networks"":""10.0.0.0/8""},""battle"":{""mercy"":0}}") };
            Check("share: taken", true, theirs.Take("try this:\n```json\n" + shared + "\n```"));
            Check("share: all of it, and their own network and password", @"match line santos False own {""server"":{""max_players"":20,""networks"":""10.0.0.0/8""},""sets"":{""line"":{""pickMode"":""free""}},""items"":{""1601"":{""offered"":false}}}",
                theirs.Base + " " + theirs.Set + " " + theirs.Map + " " + theirs.Bots + " " + theirs.Password + " " + theirs.Rules.ToString(Newtonsoft.Json.Formatting.None));
            string held = theirs.Save();
            foreach (string wrong in new[] { null, "", "hello", "}{", "{", "{}", "{\"rules\":1}", "{" + new string(' ', 200000) + "}",
                "{\"rules\":{},\"map\":" + new string('[', 20000) + new string(']', 20000) + "}" })   // the game's own reader has no limit on depth
                Check("share: refused", "False same", theirs.Take(wrong) + (theirs.Save() == held ? " same" : " changed"));
            Check("share: a number past any whole one is left out", "True {}", new LocalGame.Choices().Take("{\"rules\":{\"sets\":{\"line\":{\"shipsPerRate\":{\"1\":99999999999999999999999}}}}}") + " "
                + LocalRules.Clean(JObject.Parse("{\"sets\":{\"line\":{\"shipsPerRate\":{\"1\":99999999999999999999999}}}}")).ToString(Newtonsoft.Json.Formatting.None));

            // Items this game doesn't have: the server would refuse to start.
            JObject strange = JObject.Parse(@"{""items"":{""1601"":{""*"":1.5,""SPEED"":2,""GONE"":2,""offered"":false},""5"":{""*"":2,""offered"":false}},""sets"":{""line"":{""pickMode"":""free"",""items"":{""5"":{""SPEED"":2}}}}}");
            Func<long, ICollection<string>> effects = id => id == 1601 ? new[] { "SPEED" } : null;
            Check("rules: unknown items left out", 4, LocalRules.DropUnknown(strange, effects, id => id == 1601));
            Check("rules: the others kept", @"{""items"":{""1601"":{""*"":1.5,""SPEED"":2,""offered"":false}},""sets"":{""line"":{""pickMode"":""free""}}}", strange.ToString(Newtonsoft.Json.Formatting.None));
            Check("rules: nothing more to leave out", 0, LocalRules.DropUnknown(strange, effects, id => id == 1601));
            Check("rules: nothing to leave out", 0, LocalRules.DropUnknown(new JObject(), effects, id => true));

            // Items on and off: for all ships, or otherwise for one set.
            changes = new JObject();
            Func<string> offered = () => string.Join(" ", new[] { "", "line", "coastal" }.Select(set => LocalRules.IsOffered(changes, set, 1601).ToString()));
            Check("rules: offered", "True True True", offered());
            LocalRules.Offer(changes, "", 1601, false);
            Check("rules: off everywhere", "False False False", offered());
            LocalRules.Offer(changes, "line", 1601, true);
            Check("rules: but for one set", "False True False", offered());
            Check("rules: written", @"{""items"":{""1601"":{""offered"":false}},""sets"":{""line"":{""items"":{""1601"":{""offered"":true}}}}}", changes.ToString(Newtonsoft.Json.Formatting.None));
            Check("rules: kept", true, JToken.DeepEquals(changes, LocalRules.Clean(changes)));
            Check("rules: it is no strength", 0, LocalRules.Factors(changes));
            LocalRules.Offer(changes, "line", 1601, false); LocalRules.Offer(changes, "", 1601, true);
            Check("rules: on again leaves nothing", false, changes.HasValues);
            for (int id = 1; id <= 300; id++) LocalRules.Put(changes, 2, "items", id.ToString(), "*");
            Check("rules: no more strengths than a server takes", LocalRules.MostFactors, LocalRules.Factors(LocalRules.Clean(changes)));

            // Parts that do not fit together are made to.
            changes = JObject.Parse(@"{""sets"":{""line"":{""teamSize"":9,""guns"":{""2"":""navy"",""4"":""long""}},""coastal"":{""pickMode"":""free"",""bansPerTeam"":2}}}");
            made = LocalRules.Document(basis, changes, draft);
            Check("rules: a draft without rates keeps its own size", null, LocalRules.At(made, "sets", "line", "teamSize"));
            Check("rules: guns of a rate the set has", "navy", LocalRules.Show(LocalRules.At(made, "sets", "line", "guns", "2")));
            Check("rules: not of one it lacks", null, LocalRules.At(made, "sets", "line", "guns", "4"));
            Check("rules: no bans in a free pick", null, LocalRules.At(made, "sets", "coastal", "bansPerTeam"));
            Check("rules: own guns, largest", "medium", LocalRules.OwnGuns(draft, "line", "1"));
            Check("rules: own guns, smallest", "long", LocalRules.OwnGuns(draft, "line", "3"));
            Check("rules: own guns of an added rate", "long", LocalRules.OwnGuns(draft, "line", "4"));
            Check("rules: guns are changes too", 2, LocalRules.Count(JObject.Parse(@"{""sets"":{""line"":{""guns"":{""2"":""navy"",""fallback"":""long""}}}}")));

            // Kept for the next start, without the password; junk in the file is dropped.
            var choices = new LocalGame.Choices { Bots = false, Map = "Santos", Set = "line", Password = "secret", Base = "match", Rules = JObject.Parse(@"{""battle"":{""botSkill"":0.4},""server"":{""motd"":""oi""}}") };
            var again = new LocalGame.Choices(); again.Load(choices.Save());
            Check("rules: settings come back", "False Santos line match 0.4 oi", again.Bots + " " + again.Map + " " + again.Set + " " + again.Base + " " + LocalRules.Show(again.Rules["battle"]["botSkill"]) + " " + again.Rules["server"]["motd"]);
            Check("rules: the password is not written down", false, choices.Save().Contains("secret"));
            again.Load(@"{""base"":""../x"",""set"":""space"",""map"":5,""rules"":{""battle"":{""botSkill"":7,""mercy"":""a"",""new"":1,""repairUses"":4},""master"":{""urls"":""http://x""},
                ""server"":{""port"":1,""urls"":""x""},""sets"":{""line"":{""shipsPerRate"":{""1"":99},""guns"":{""9"":""navy"",""1"":""lasers"",""2"":""navy""}},""moon"":{""teamSize"":3}},""items"":{""x"":{""*"":1},""1100"":{""*"":9,""SHIP_MAX_SPEED"":2}}}}");
            Check("rules: only what can be used", @"{""battle"":{""repairUses"":4},""sets"":{""line"":{""guns"":{""2"":""navy""}}},""items"":{""1100"":{""SHIP_MAX_SPEED"":2}}}", again.Rules.ToString(Newtonsoft.Json.Formatting.None));
            Check("rules: the base stays a known one", "match", again.Base);

            // The server.cfg: still never on a master, whatever a box or the file says.
            string text = "x\nurls = http://master.navalpromod.org\n[master] ; #";
            var evil = new LocalGame.Choices { Rules = new JObject(new JProperty("server", new JObject(new JProperty("name", text), new JProperty("motd", text), new JProperty("networks", text)))) };
            string file = LocalGame.Config(evil, "Ana", 27960, Named("santos@line"), draft);
            Check("rules: one master section", 1, Regex.Matches(file, @"^\[master\]", RegexOptions.Multiline).Count);
            Check("rules: no master, ever", "", string.Join("|", Regex.Matches(file, @"^urls *=(.*)$", RegexOptions.Multiline).Cast<Match>().Select(match_ => match_.Groups[1].Value.Trim())));
            Check("rules: joins still from networks only", "on", Setting(file, "network_only"));
            Check("rules: server options alone need no ruleset", null, Setting(file, "rulesets"));
            Check("rules: changed rules are read from beside it", "rulesets", Setting(LocalGame.Config(choices, "Ana", 27960, Named("santos@line"), draft), "rulesets"));
            Check("rules: from the chosen base", "match", Setting(LocalGame.Config(choices, "Ana", 27960, Named("santos@line"), draft), "ruleset"));

            // Hamachi, Radmin and the like.
            Check("vpn: Hamachi", true, LocalGame.IsVpn("Ethernet 3", IPAddress.Parse("25.1.2.3")));
            Check("vpn: Radmin", true, LocalGame.IsVpn("Ethernet 3", IPAddress.Parse("26.1.2.3")));
            Check("vpn: ZeroTier, by its card", true, LocalGame.IsVpn("ZeroTier One [abc]", IPAddress.Parse("10.147.17.5")));
            Check("vpn: a home network is none", false, LocalGame.IsVpn("Intel(R) Ethernet", IPAddress.Parse("192.168.0.10")));
        }

        // For e2e_local.py: every option and ready size as JSON, and the files the page would write from a settings.json.
        private static void PrintLocalOptions()
        {
            Func<LocalRules.Option, JObject> one = each => new JObject(new JProperty("section", each.Section), new JProperty("key", each.Key), new JProperty("kind", each.Kind.ToString()),
                new JProperty("low", each.Low), new JProperty("high", each.High), new JProperty("above", each.Above), new JProperty("values", each.Values == null ? null : new JArray(each.Values)));
            var sizes = new JObject();
            foreach (int size in LocalRules.Sizes)
            {
                var changes = new JObject();
                foreach (string set in LocalRules.SetIds) LocalRules.Resize(changes, Shipped("data", "draft_rules.json"), set, size);
                sizes[size.ToString()] = changes;
            }
            Console.Write(new JObject(new JProperty("options", new JArray(LocalRules.Options.Concat(LocalRules.SetOptions).Select(one))), new JProperty("sizes", sizes)));
        }

        // --local-random SEED COUNT: settings.json files as a host pressing and typing anything on the page would leave them.
        private static void PrintLocalRandom(string[] args)
        {
            JObject draft = Shipped("data", "draft_rules.json");
            var random = new Random(int.Parse(args[1]));
            var loadouts = (JArray)JObject.Parse(File.ReadAllText(Path.Combine(ServerFolder, "..", "client", "loader", "official_loadouts.json")))["pools"];
            int[] items = loadouts.SelectMany(pool => pool).Select(id => (int)id).Where(id => id != 0).Distinct().ToArray();
            Func<LocalRules.Option, string> any = option =>
            {
                if (option.Kind == LocalRules.Kind.Switch) return random.Next(2) == 0 ? "true" : "false";
                if (option.Kind == LocalRules.Kind.Pick) return option.Values[random.Next(option.Values.Length)];
                if (option.Kind == LocalRules.Kind.Text) return option.Key == "networks" ? "30.0.0.0/8, 203.0.113.7" : new[] { "a;b # [x] = %s", "é ç Ж \"'", "= ;", "\\\\" }[random.Next(4)];
                double at = random.Next(4) == 0 ? 0 : random.Next(3) == 0 ? 1 : random.NextDouble(), number = option.Low + (option.High - option.Low) * at;
                if (option.Above && at == 0) number = .01;
                return (option.Kind == LocalRules.Kind.Whole ? Math.Round(number) : Math.Round(number, 2)).ToString(System.Globalization.CultureInfo.InvariantCulture);
            };
            var made = new JArray();
            for (int n = 0; n < int.Parse(args[2]); n++)
            {
                var changes = new JObject();
                double often = random.NextDouble();
                Action<LocalRules.Option, string> set = (option, of) =>
                {
                    JToken value;
                    if (option.Key == "port" || option.Key == "pickMode" || random.NextDouble() > often) return;
                    if (!LocalRules.Read(option, any(option), out value)) throw new Exception("not a value of " + option.Id);
                    if (LocalRules.Show(value).Length > 0) LocalRules.Put(changes, value, LocalRules.Path(option, of));
                };
                foreach (LocalRules.Option option in LocalRules.Options) set(option, null);
                foreach (string of in LocalRules.SetIds)
                {
                    for (int presses = random.Next(30); presses > 0; presses--)
                        switch (random.Next(6))
                        {
                            case 0: LocalRules.Resize(changes, draft, of, LocalRules.Sizes[random.Next(LocalRules.Sizes.Length)]); break;
                            case 1: LocalRules.SetSize(changes, draft, of, random.Next(-1, 28)); break;
                            case 2: LocalRules.SetFree(changes, draft, of, random.Next(2) == 0); break;
                            case 3: LocalRules.SetAnyRate(changes, draft, of, random.Next(2) == 0); break;
                            default: int rate = random.Next(1, 8); if (!LocalRules.AnyRate(changes, of)) LocalRules.SetShips(changes, draft, of, rate, random.Next(3) == 0 ? 0 : random.Next(0, 26)); break;
                        }
                    foreach (LocalRules.Option option in LocalRules.SetOptions) set(option, of);
                    for (int guns = random.Next(4); guns > 0; guns--)
                    {
                        List<int> rates = LocalRules.RatesOf(changes, draft, of);
                        LocalRules.Put(changes, LocalRules.Guns[random.Next(LocalRules.Guns.Length)], "sets", of, "guns", random.Next(3) == 0 ? LocalRules.Fallback : rates[random.Next(rates.Count)].ToString());
                    }
                }
                double off = random.Next(3) == 0 ? 1 : random.NextDouble();   // some hosts turn everything off
                foreach (int item in items)
                {
                    if (random.NextDouble() < off) LocalRules.Offer(changes, random.Next(2) == 0 ? "" : LocalRules.SetIds[random.Next(3)], item, random.Next(4) == 0);
                    if (random.Next(20) == 0) LocalRules.Put(changes, Math.Round(random.NextDouble() * 3, 2), "items", item.ToString(), "*");
                }
                made.Add(new JObject(new JProperty("base", LocalRules.Bases[random.Next(2)]), new JProperty("bots", random.Next(2) == 0), new JProperty("rules", changes)));
            }
            Console.Write(made);
        }

        // --local-rules SETTINGS PORT MAPS
        private static void PrintLocalRules(string[] args)
        {
            var choices = new LocalGame.Choices();
            choices.Load(File.ReadAllText(args[1]));
            JObject draft = Shipped("data", "draft_rules.json");
            Console.Write(new JObject(new JProperty("config", LocalGame.Config(choices, "Ana", int.Parse(args[2]), Named(args[3].Split(',')), draft)),
                new JProperty("checkFolder", LocalGame.CheckFolder), new JProperty("checkConfig", LocalGame.Config(choices, "check", LocalGame.FirstPort, Named(args[3].Split(',')), draft, true)), new JProperty("kept", choices.Rules),
                new JProperty("ruleset", LocalGame.OwnRules(choices) ? LocalRules.Document(Shipped("rulesets", choices.Base, "ruleset.json"), choices.Rules, draft) : null)));
        }

        // promod-client-tests --local-config bots|nobots PORT PASSWORD MAP: for e2e_local.py.
        private static void PrintLocalConfig(string[] args)
        {
            Console.Write(LocalGame.Config(new LocalGame.Choices { Bots = args[1] == "bots", Password = args[3] }, "Ana", int.Parse(args[2]), Named(args[4])));
        }
    }
}
