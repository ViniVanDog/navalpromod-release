using System.Linq;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    internal static partial class Program
    {
        // Battles of other sizes than 5v5 (0.1.2), and servers from before them.
        private static void BattleSizes()
        {
            JObject big = ServerInfo.Clean(JObject.Parse(@"{""teamSize"": 8, ""ruleset"": {""id"": ""cup"", ""label"": ""Cup"", ""modified"": true}}"));
            Check("size: the list shows it", "Cup (modified) · 8v8", ServerInfo.RulesLabel(big, false));
            Check("size: an older server is 5v5", 5, Rules.TeamSize(ServerInfo.Clean(JObject.Parse(@"{""players"": 1}"))));
            foreach (string odd in new[] { "0", "26", "-3", "\"8\"", "2.5", "null", "99999999999999999999" })
                Check("size: nonsense reads as 5: " + odd, 5, Rules.TeamSize(JObject.Parse("{\"teamSize\": " + odd + "}")));
            Check("size: no state", 5, Rules.TeamSize(null));

            JObject side = JObject.Parse(@"{""picks"": [""A"", ""B"", ""A""], ""claims"": {""A"": ""Bea""},
                ""captains"": [""Ana"", null, ""Bea""], ""woods"": {""A"": ""fast""}, ""pickWoods"": [""thick"", null, ""fast""]}");
            Check("copies: each has its own captain and wood", "Ana thick/ /Bea fast", string.Join("/", Enumerable.Range(0, 3)
                  .Select(i => Rules.CaptainOf(side, i) + " " + Rules.WoodOf(side, i)).ToArray()));
            Check("copies: taken, both of them", false, Rules.HullFree(side, "A"));
            Check("copies: a free ship", true, Rules.HullFree(side, "B"));
            side["captains"][0] = null;
            Check("copies: one of two free", true, Rules.HullFree(side, "A"));
            Check("copies: past the end", null, Rules.CaptainOf(side, 9));
            JObject old = JObject.Parse(@"{""picks"": [""A"", ""B""], ""claims"": {""B"": ""Bea""}, ""woods"": {""B"": ""fast""}}");
            Check("an older server's claims, by ship", " /Bea fast", string.Join("/", Enumerable.Range(0, 2)
                  .Select(i => Rules.CaptainOf(old, i) + " " + Rules.WoodOf(old, i)).ToArray()));
            Check("an older server: free and taken", "True False", Rules.HullFree(old, "A") + " " + Rules.HullFree(old, "B"));
            JObject kept = null, drafted = JObject.Parse(@"{""phase"":""loadout"",""slots"":[],""draft"":{""id"":1}}"), empty = JObject.Parse(@"{""phase"":""loading"",""slots"":[]}");
            Check("team lists: no draft was seen, the seats", true, Rules.ShownDraft(empty, ref kept) == null);
            Rules.ShownDraft(drafted, ref kept);
            Check("team lists: the chosen ships stay while the battle loads", true, Rules.ShownDraft(empty, ref kept) == drafted["draft"]);
            Check("team lists: until the ships themselves are there", true, Rules.ShownDraft(JObject.Parse(@"{""phase"":""loading"",""slots"":[{}]}"), ref kept) == null);
            Rules.ShownDraft(drafted, ref kept); Rules.ShownDraft(JObject.Parse(@"{""phase"":""waiting"",""slots"":[]}"), ref kept);
            Check("team lists: not another round's", true, Rules.ShownDraft(empty, ref kept) == null);
            JObject drawn = JObject.Parse(@"{""pickMode"":""draft""}"), chosen = JObject.Parse(@"{""pickMode"":""free""}"), nobody = JObject.Parse(@"{""claimant"":null}"), ana = JObject.Parse(@"{""claimant"":""Ana""}");
            Check("whose turn: picks, loadout, a claim, loading, free pick", "True False True False False", Rules.ShowsTurn(drawn, nobody, "draft-picks") + " " + Rules.ShowsTurn(drawn, nobody, "loadout")
                  + " " + Rules.ShowsTurn(drawn, ana, "loadout") + " " + Rules.ShowsTurn(drawn, nobody, "loading") + " " + Rules.ShowsTurn(chosen, nobody, "draft-picks"));
            JObject next = JObject.Parse(@"{""picksBefore"":1,""pickWait"":20}"), later = JObject.Parse(@"{""picksBefore"":3,""pickWait"":75.4}"), banning = JObject.Parse(@"{""picksBefore"":3,""pickWait"":null}");
            Check("turns: next, later, in the bans", Lang.T("lobby.pick_next_in", Rules.Clock(20)) + "|" + Lang.T("lobby.pick_after_in", 3, Rules.Clock(75)) + "|" + Lang.T("lobby.pick_after", 3),
                  Rules.WaitText(next) + "|" + Rules.WaitText(later) + "|" + Rules.WaitText(banning));
            Check("turns: yours, had, an older server", true, Rules.WaitText(JObject.Parse(@"{""picksBefore"":0,""pickWait"":0,""youPick"":true}")) == null && Rules.WaitText(JObject.Parse(@"{""picksBefore"":null}")) == null && Rules.WaitText(new JObject()) == null);
            Check("turns: first, once the bans are over", Lang.T("lobby.pick_first"), Rules.WaitText(JObject.Parse(@"{""picksBefore"":0,""pickWait"":null,""youPick"":false}")));
            Check("turns: who", "Ana,Bea|Cid|Dora||", string.Join("|", new[] { @"{""claimant"":null,""picker"":""Ana"",""pickers"":[""Ana"",""Bea""]}", @"{""claimant"":""Cid"",""pickers"":[]}", @"{""picker"":""Dora""}", @"{""picker"":""Ana"",""pickers"":[]}", "{}" }.Select(side => string.Join(",", Rules.OnTurn(JObject.Parse(side)).ToArray())).ToArray()));
            Check("free pick", "True False False", Rules.FreePick(JObject.Parse(@"{""pickMode"": ""free""}")) + " "
                  + Rules.FreePick(JObject.Parse(@"{""pickMode"": ""draft""}")) + " " + Rules.FreePick(null));
            Check("the join says it shows battle sizes", true,
                  LobbySession.JoinBody("Ana", 0, "k", null, null, null, null).Value<bool>("battleSizes"));
            // 25 a side: every ship of the round is kept.
            JObject full = new JObject { ["slots"] = new JArray(Enumerable.Range(0, 50).Select(i => (object)new JObject { ["slot"] = i }).ToArray()) };
            Check("a 25v25 round keeps its 50 ships", 50, ((JArray)LobbyState.Clean(full)["slots"]).Count);
        }

        private static void ServerInfoAndRules()
        {
            string build = new string('a', 64);
            JObject official = JObject.Parse(@"{""protocol"": 4, ""name"": ""Pub"", ""players"": 3, ""maxPlayers"": 16,
                ""password"": false, ""verifiedSteam"": true, ""readyUp"": true, ""roundMinutes"": 15.0, ""seated"": [2, 1],
                ""gameBuild"": """ + build + @""", ""unknown"": ""dropped"",
                ""ruleset"": {""id"": ""match"", ""label"": ""Match 5v5"", ""hash"": ""h"", ""modified"": false, ""changed"": []}}");
            JObject info = ServerInfo.Clean(official);
            Check("clean keeps known fields", "Pub/3/16/True/15", info.Value<string>("name") + "/" + info.Value<int>("players") + "/"
                  + info.Value<int>("maxPlayers") + "/" + info.Value<bool>("readyUp") + "/" + info.Value<double>("roundMinutes"));
            Check("clean drops unknown fields", false, info.Property("unknown") != null);
            Check("an outdated server says so", "0.2.0",
                  ServerInfo.Clean(JObject.Parse(@"{""updateAvailable"": ""0.2.0""}")).Value<string>("updateAvailable"));
            Check("only as text", false, ServerInfo.Clean(JObject.Parse(@"{""updateAvailable"": 2}")).Property("updateAvailable") != null);
            Check("official ruleset with the master's mark", "Match 5v5 ✓ · Steam", ServerInfo.RulesLabel(info, true));
            Check("unlisted: no mark", "Match 5v5 · Steam", ServerInfo.RulesLabel(info, false));
            Check("detail: official", "Ruleset: Match 5v5 (match), official as the host reports", ServerInfo.RulesDetail(info, true));
            Check("compatible after cleaning", null, Version.Incompatible(info, build));

            official["ruleset"]["modified"] = true;
            official["ruleset"]["changed"] = new JArray("battle.cannonFlightScale 1.5→1.0", 7, new JObject(), "file class_rules.json");
            info = ServerInfo.Clean(official);
            Check("modified beats the master's mark", "Match 5v5 (modified) · Steam", ServerInfo.RulesLabel(info, true));
            Check("detail lists text changes only", "Ruleset: Match 5v5 (match), modified: battle.cannonFlightScale 1.5→1.0; file class_rules.json",
                  ServerInfo.RulesDetail(info, true));
            official["ruleset"]["changed"] = new JArray(Enumerable.Range(0, 40).Select(i => (object)("x" + i)).ToArray());
            Check("at most 16 changes kept", 16, ((JArray)ServerInfo.Clean(official)["ruleset"]["changed"]).Count);
            official["ruleset"]["changed"] = new JArray();
            Check("custom ruleset", "Ruleset: Match 5v5 (match), custom", ServerInfo.RulesDetail(ServerInfo.Clean(official), false));

            // A server may answer anything: nothing in it may throw when read.
            JObject hostile = JObject.Parse(@"{""protocol"": ""two"", ""password"": ""yes"", ""verifiedSteam"": 1,
                ""players"": {""a"": 1}, ""maxPlayers"": 2.5, ""name"": 5, ""roundMinutes"": ""long"",
                ""seated"": [1], ""gameBuild"": [1], ""ruleset"": {""id"": ""x"", ""modified"": ""no"", ""changed"": ""all""}}");
            info = ServerInfo.Clean(hostile);
            Check("hostile: wrong types dropped", "ruleset", string.Join(",", info.Properties().Select(p => p.Name).ToArray()));
            Check("hostile: a modified flag that isn't a boolean counts as modified", "x (modified)", ServerInfo.RulesLabel(info, true));
            Check("hostile: no protocol is an older server", "older Promod server", Version.Incompatible(info, build));
            Check("hostile: no ruleset id, no ruleset", false,
                  ServerInfo.Clean(JObject.Parse(@"{""ruleset"": {""label"": ""L""}, ""sailingModel"": ""legacy""}")).Property("ruleset") != null);
            Check("old server: sailing model as rules", "legacy", ServerInfo.RulesLabel(ServerInfo.Clean(JObject.Parse(@"{""sailingModel"": ""legacy""}")), true));
            Check("long text is cut", ServerInfo.MaxText, ServerInfo.Clean(new JObject { ["motd"] = new string('m', 5000) }).Value<string>("motd").Length);
            Check("no info", "", ServerInfo.RulesLabel(null, true));
            Check("no info, no detail", null, ServerInfo.RulesDetail(null, true));
            Check("clean null", null, ServerInfo.Clean(null));
        }
    }
}
