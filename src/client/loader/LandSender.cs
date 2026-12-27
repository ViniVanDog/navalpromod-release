using System;
using System.Collections.Generic;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // Sends a server the arena land it asked for in the join's "landWanted":
    // pieces this client cut from its own game and checked against the pack's
    // hashes (ArenaPack.cs). One request at a time, each piece at most once.
    internal sealed class LandSender
    {
        public const int BatchBytes = 40000;    // before base64: a request holds 64 KB
        public const double RetrySeconds = 5;
        public const int MostFailures = 5;

        private readonly LobbySession.Post post;
        private readonly Func<double> now;
        private string token;
        private List<int> wanted = new List<int>();
        private readonly HashSet<int> sent = new HashSet<int>();
        private bool busy;
        private double next;
        private int failures;

        public LandSender(LobbySession.Post post, Func<double> now) { this.post = post; this.now = now; }

        // A new session: what its server asked for (nothing, usually).
        public void Begin(string session, JToken asked)
        {
            token = session;
            sent.Clear();
            busy = false;
            failures = 0;
            next = 0;
            wanted = Ids(asked);
        }

        // Every frame. land: the loaded pack's own pieces by number; null until it is loaded.
        public void Tick(string url, string session, Dictionary<int, byte[]> land)
        {
            if (session == null || session != token || land == null || busy || wanted.Count == 0 || now() < next) return;
            JArray pieces = new JArray();
            List<int> batch = new List<int>();
            int bytes = 0;
            foreach (int id in wanted)
            {
                byte[] heights;
                if (sent.Contains(id) || !land.TryGetValue(id, out heights) || heights.Length > BatchBytes) continue;
                if (bytes + heights.Length > BatchBytes) break;
                bytes += heights.Length;
                batch.Add(id);
                pieces.Add(new JObject(new JProperty("id", id), new JProperty("heights", Convert.ToBase64String(heights))));
            }
            if (batch.Count == 0) { wanted.Clear(); return; }
            busy = true;
            post(url + "/promod/land", new JObject(new JProperty("pieces", pieces)), session, delegate(JObject reply, string error, int status)
            {
                if (session != token) return;   // that server was left
                busy = false;
                if (error != null)
                {
                    next = now() + RetrySeconds;
                    if (++failures >= MostFailures) wanted.Clear();
                    Log.Info("arena land not sent: " + error);
                    return;
                }
                foreach (int id in batch) sent.Add(id);
                wanted = Ids(reply["landWanted"]);
                Log.Info("arena land: sent " + batch.Count + " pieces, the server still needs " + wanted.Count);
            });
        }

        private static List<int> Ids(JToken given)
        {
            List<int> ids = new List<int>();
            JArray list = given as JArray;
            if (list == null) return ids;
            foreach (JToken item in list)
                if (Limits.IsWhole(item) && ids.Count < ArenaPack.MaxGamePieces) ids.Add((int)Math.Max(-1, Math.Min(int.MaxValue, (long)item)));
            return ids;
        }
    }
}
