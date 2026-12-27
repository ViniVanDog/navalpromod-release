using System;
using System.Collections.Generic;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // A server's /promod/info as the browser reads it. Any server can answer
    // (Favourites, History, Direct connect skip the master's cleaning), and the
    // browser reads the info in every GUI frame, so it is cleaned once when it
    // arrives: known fields of the right type, text bounded, the rest dropped.
    internal static class ServerInfo
    {
        private static readonly string[] Texts = { "version", "name", "motd", "region", "sailingModel", "phase",
                                                   "map", "mapId", "mode", "modeLabel", "gameBuild", "arenaPack", "updateAvailable" };
        private static readonly string[] Wholes = { "protocol", "port", "players", "maxPlayers", "minPerTeam", "teamSize", "arenaPackBytes" };
        private static readonly string[] Flags = { "password", "verifiedSteam", "readyUp" };
        public const int MaxText = 200, MaxChanged = 16;

        public static JObject Clean(JObject body)
        {
            if (body == null) return null;
            JObject info = new JObject();
            foreach (string key in Texts) { string text = Text(body[key]); if (text != null) info[key] = text; }
            foreach (string key in Wholes) { long? value = Whole(body[key]); if (value != null) info[key] = value.Value; }
            foreach (string key in Flags) { JValue value = body[key] as JValue; if (value != null && value.Type == JTokenType.Boolean) info[key] = (bool)value; }
            JValue minutes = body["roundMinutes"] as JValue;
            if (Limits.IsWhole(minutes) || (minutes != null && minutes.Type == JTokenType.Float)) info["roundMinutes"] = (double)minutes;
            JArray seated = body["seated"] as JArray;
            if (seated != null && seated.Count == 2 && Whole(seated[0]) != null && Whole(seated[1]) != null)
                info["seated"] = new JArray(Whole(seated[0]).Value, Whole(seated[1]).Value);
            JObject rules = body["ruleset"] as JObject;
            if (rules != null && Text(rules["id"]) != null)
            {
                JObject clean = new JObject { ["id"] = Text(rules["id"]) };
                foreach (string key in new[] { "label", "hash" }) { string text = Text(rules[key]); if (text != null) clean[key] = text; }
                JValue modified = rules["modified"] as JValue;
                clean["modified"] = modified == null || modified.Type != JTokenType.Boolean || (bool)modified;
                JArray changed = new JArray();
                JArray given = rules["changed"] as JArray;
                if (given != null)
                    foreach (JToken item in given)
                    {
                        string text = Text(item);
                        if (text != null && changed.Count < MaxChanged) changed.Add(text);
                    }
                clean["changed"] = changed;
                info["ruleset"] = clean;
            }
            return info;
        }

        private static string Text(JToken token)
        {
            JValue value = token as JValue;
            if (value == null || value.Type != JTokenType.String) return null;
            string text = (string)value;
            return text.Length > MaxText ? text.Substring(0, MaxText) : text;
        }

        // A count, a port, a size: what the browser reads as an int. A longer
        // one would throw there, and one listed server would close the whole list.
        private static long? Whole(JToken token)
        {
            return Limits.IsWhole(token) && (long)token >= 0 && (long)token <= int.MaxValue ? (long?)token : null;
        }

        // The rules the loadouts are made for: a shipped ruleset, unmodified.
        public static bool Standard(JObject info)
        {
            JObject rules = info != null ? info["ruleset"] as JObject : null;
            return rules != null && rules.Value<bool?>("modified") == false;
        }

        // The Rules column: "Match 5v5 ✓" (official: listed in the signed release), "Public",
        // "Public (modified)"; "· Steam" when the server verifies Steam.
        public static string RulesLabel(JObject info, bool official)
        {
            if (info == null) return "";
            JObject rules = info["ruleset"] as JObject;
            string label = rules != null ? rules.Value<string>("label") ?? rules.Value<string>("id") : info.Value<string>("sailingModel") ?? "";
            if (rules != null && rules.Value<bool>("modified")) label = Lang.T("browser.modified", label);
            else if (rules != null && official) label += " ✓";
            // The battle size, where it is not the usual one.
            int size = Rules.TeamSize(info);
            if (size != Rules.StandardTeam) label += " · " + size + "v" + size;
            return label + (info.Value<bool?>("verifiedSteam") == true ? " · Steam" : "");
        }

        // The selected server's ruleset in words, with what it changed.
        public static string RulesDetail(JObject info, bool official)
        {
            JObject rules = info != null ? info["ruleset"] as JObject : null;
            if (rules == null) return null;
            string name = rules.Value<string>("label") ?? rules.Value<string>("id"), id = rules.Value<string>("id");
            // Official is what the server reports and the master checked;
            // a host's own changes to the server's code can't show here.
            if (!rules.Value<bool>("modified"))
                return official ? Lang.T("browser.ruleset_official", name, id) : Lang.T("browser.ruleset", name, id);
            List<string> items = new List<string>();
            foreach (JToken item in (JArray)rules["changed"]) items.Add((string)item);
            return items.Count == 0 ? Lang.T("browser.ruleset_custom", name, id)
                : Lang.T("browser.ruleset_modified", name, id, string.Join("; ", items.ToArray()));
        }
    }
}
