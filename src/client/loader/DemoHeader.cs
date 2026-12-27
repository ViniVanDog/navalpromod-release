using System;
using System.Globalization;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // What a demo says about its battle. Only what is named here goes in:
    // demos are shared, so never the server's address, the session, the
    // seat's join token, a password, a Steam ID or any key. No Unity.
    internal static class DemoHeader
    {
        private static readonly string[] FromLobby = { "map", "mapId", "mode", "modeLabel", "teamSize", "itemScales" };

        private static readonly string[] FromResult = { "outcome", "winner", "seconds" };

        internal static JObject Make(string promod, int protocol, string build, DateTime utc, string server, BattleTicket ticket, string arenaSha, JObject lobby)
        {
            JObject header = new JObject
            {
                { "promod", promod }, { "protocol", protocol }, { "gameBuild", build },
                { "date", utc.ToString("yyyy-MM-ddTHH:mm:ssZ", CultureInfo.InvariantCulture) }, { "server", server },
                { "player", ticket.Name }, { "scene", ticket.Scene }, { "campaignId", ticket.CampaignId },
                { "centreX", ticket.CentreX }, { "centreZ", ticket.CentreZ }, { "arenaPack", arenaSha },
                { "battle", ticket.Generation },   // which round, for holding demos of it together
            };
            foreach (string name in FromLobby)
                if (lobby != null && lobby[name] != null) header[name] = lobby[name].DeepClone();
            return header;
        }

        // Why the battle a demo's header names can't be entered (null: it can). A demo is
        // somebody else's file: it is held to what a server's hand-off is.
        internal static string Refused(JObject header)
        {
            JObject battle = new JObject { { "host", "127.0.0.1" }, { "port", 1 } };   // never opened
            foreach (string[] each in new[] { new[] { "scene", "scene" }, new[] { "campaignId", "campaignId" }, new[] { "player", "name" }, new[] { "battle", "generation" } })
                if (header[each[0]] != null) battle[each[1]] = header[each[0]].DeepClone();
            if (battle["scene"] == null || battle["scene"].Type != JTokenType.String || (string)battle["scene"] == "") return "bad scene";
            JArray centre = new JArray();
            foreach (string axis in new[] { "centreX", "centreZ" })
            {
                JToken value = header[axis] ?? new JValue(0L);
                if (value.Type != JTokenType.Integer && value.Type != JTokenType.Float) return "bad terrain centre";
                centre.Add(value.DeepClone());
            }
            battle["terrainCentre"] = centre;
            return LobbySession.BadTicket(battle);
        }

        // How the round ended, as the server's result says; null: not this round's.
        internal static JObject Result(JObject lobby, string generation)
        {
            JObject result = lobby == null ? null : lobby["roundResult"] as JObject;
            if (result == null || generation == null || result.Value<string>("generation") != generation) return null;
            JObject summary = new JObject();
            foreach (string name in FromResult) if (result[name] != null) summary[name] = result[name].DeepClone();
            return summary;
        }
    }
}
