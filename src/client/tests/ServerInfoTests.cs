using System.Linq;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    internal static partial class Program
    {
        private static void ServerInfoAndRules()
        {
            string build = new string('a', 64);
            JObject official = JObject.Parse(@"{""protocol"": 3, ""name"": ""Pub"", ""players"": 3, ""maxPlayers"": 16,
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
