using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // Arena packs whose land is cut from the player's own game (NAPROMOD2):
    // the cut, a coast that differs, and sending a server what it asked for.
    internal static partial class Program
    {
        private static byte[] MadeUpMap(int x, int y, int w, int h)
        {
            byte[] crop = new byte[w * h];
            for (int row = 0; row < h; row++)
                for (int column = 0; column < w; column++) crop[row * w + column] = (byte)((x + column) * 7 + (y + row) * 13);
            return crop;
        }

        private static JObject GamePiece(int id, int x, int fromX, string sha = null)
        {
            byte[] heights = ArenaPack.Fade(MadeUpMap(fromX, 5, 20, 15), 20, 15);
            return new JObject { ["id"] = id, ["x"] = x, ["y"] = 0, ["w"] = 20, ["h"] = 15, ["fromX"] = fromX, ["fromY"] = 5,
                                 ["arena"] = "arena-" + id, ["sha256"] = sha ?? ArenaPack.Sha256(heights), ["alpha"] = "" };
        }

        private static void LandFromGame()
        {
            byte[] flat = Fill(20 * 15, 60), faded = ArenaPack.Fade(flat, 20, 15);
            Check("fade: open sea at the edge", (byte)0, faded[0]);
            Check("fade: a sixth one pixel in", (byte)10, faded[1 * 20 + 9]);
            Check("fade: the nearer edge counts", (byte)20, faded[7 * 20 + 2]);
            Check("fade: whole from six pixels in", (byte)60, faded[7 * 20 + 10]);

            var pack = Pack(256, new[] { GamePiece(1, 0, 100), GamePiece(2, 50, 300, new string('a', 64)), Piece(3, 100, 0, 2, 2, Fill(4, 9)) },
                            format: ArenaPack.FormatFromGame);
            ArenaCanvas canvas = ArenaPack.Decode(Reader(pack), MadeUpMap);
            Check("from the game: every piece counted", 3, canvas.Pieces);
            Check("from the game: heights land on the canvas", ArenaPack.Fade(MadeUpMap(100, 5, 20, 15), 20, 15)[7 * 20 + 10], canvas.Alpha[(255 - 7) * 256 + 10]);
            Check("from the game: kept to send", true, canvas.GameLand.ContainsKey(1));
            Check("a coast with another hash is not sent", false, canvas.GameLand.ContainsKey(2));
            Check("a coast with another hash closes its arena only", "arena-2", string.Join(",", canvas.Wrong));
            Check("a coast with another hash is left as sea", (byte)0, canvas.Alpha[(255 - 7) * 256 + 60]);
            Check("a picture is found by the land's hash", ((string)GamePiece(1, 0, 100)["sha256"]).Substring(0, 16), canvas.PictureName("arena-1"));
            Check("a pack's own arena has its id's picture", "santos@line", canvas.PictureName("santos@line"));
            Check("a piece the pack holds is read from it", (byte)9, canvas.Alpha[255 * 256 + 100]);
            Check("a piece the pack holds is not sent", false, canvas.GameLand.ContainsKey(3));
            canvas = ArenaPack.Decode(Reader(pack), delegate { throw new IOException("no game file"); });
            Check("an unreadable game map: only its arenas are closed", 2, canvas.Wrong.Count);
            Check("an unreadable game map: the pack's own land is there", (byte)9, canvas.Alpha[255 * 256 + 100]);
            pack = Pack(256, new[] { GamePiece(1, 0, 100) });
            Refused("game pieces in the older format", pack);
        }

        private static void LandSending()
        {
            double clock = 0;
            var bodies = new List<JObject>();
            var urls = new List<string>();
            LobbySession.Answer answer = null;
            var sender = new LandSender(delegate(string url, JObject body, string session, LobbySession.Answer done)
                { urls.Add(url + " " + session); bodies.Add(body); answer = done; }, () => clock);
            var land = new Dictionary<int, byte[]> { [1] = Fill(30000, 1), [2] = Fill(30000, 2), [4] = Fill(10, 4) };

            sender.Begin("t1", null);
            sender.Tick("http://s", "t1", land);
            Check("nothing asked for: nothing sent", 0, bodies.Count);
            sender.Begin("t1", new JArray(1, 2, 3, 4));
            sender.Tick("http://s", "t1", null);
            Check("the pack not loaded yet: nothing sent", 0, bodies.Count);
            sender.Tick("http://s", "t1", land);
            Check("sent to the server, with the session", "http://s/promod/land t1", urls[0]);
            Check("no more than a request holds", 1, ((JArray)bodies[0]["pieces"]).Count);
            Check("the request is under the server's 64 KB", true, bodies[0].ToString(Newtonsoft.Json.Formatting.None).Length < 64 * 1024);
            sender.Tick("http://s", "t1", land);
            Check("one request at a time", 1, bodies.Count);
            answer(new JObject { ["ok"] = true, ["landWanted"] = new JArray(1, 2, 3, 4) }, null, 200);   // piece 1 refused
            sender.Tick("http://s", "t1", land);
            Check("the next pieces; a refused one is not sent again", "2,4", Numbers(bodies[1]));
            Check("the heights as base64", Convert.ToBase64String(land[4]), (string)bodies[1]["pieces"][1]["heights"]);
            answer(null, "HTTP 429", 429);
            sender.Tick("http://s", "t1", land);
            Check("a failed request waits", 2, bodies.Count);
            clock += LandSender.RetrySeconds + 0.1;
            sender.Tick("http://s", "t1", land);
            Check("and is sent again", "2,4", Numbers(bodies[2]));
            LobbySession.Answer late = answer;
            sender.Begin("t2", new JArray(4));
            sender.Tick("http://s", "t1", land);
            Check("the old session sends no more", 3, bodies.Count);
            sender.Tick("http://s", "t2", land);
            late(new JObject { ["ok"] = true, ["landWanted"] = new JArray(1, 2) }, null, 200);
            answer(new JObject { ["ok"] = true, ["landWanted"] = new JArray() }, null, 200);
            sender.Tick("http://s", "t2", land);
            Check("nothing left to send", 4, bodies.Count);
        }

        private static string Numbers(JObject body)
        {
            var ids = new List<string>();
            foreach (JToken piece in (JArray)body["pieces"]) ids.Add((string)piece["id"]);
            return string.Join(",", ids);
        }

        // The real game's map gives the hashes the arena maker wrote (tests/caribbean-pieces.json).
        private static void LandOfTheRealGame()
        {
            string game = Environment.GetEnvironmentVariable("NA_GAME_DIR");
            if (string.IsNullOrEmpty(game)) { Console.WriteLine("skip: the game's own map (NA_GAME_DIR not set)"); return; }
            JObject known = JObject.Parse(File.ReadAllText(Environment.GetEnvironmentVariable("PROMOD_CARIBBEAN_PIECES")));
            var files = new Dictionary<string, byte[]> { ["manifest.json"] = System.Text.Encoding.UTF8.GetBytes(known.ToString()) };
            var watch = System.Diagnostics.Stopwatch.StartNew();
            using (GameLand map = new GameLand(Path.Combine(game, "Client_Data")))
            {
                ArenaCanvas canvas = ArenaPack.Decode(Reader(files), map.Crop);
                Check("the game's map: arenas that differ", "", string.Join(",", canvas.Wrong));
                Check("the game's map: arenas cut", ((JArray)known["pieces"]).Count, canvas.GameLand.Count);
                int pictures = 0;
                string art = Path.Combine(Environment.GetEnvironmentVariable("PROMOD_LOADER_SOURCES"), "art", "arenas");
                foreach (string arena in canvas.LandOf.Keys) if (File.Exists(Path.Combine(art, canvas.PictureName(arena) + ".jpg"))) pictures++;
                Check("the lobby has a picture of each", canvas.LandOf.Count, pictures);
                Console.WriteLine("the game's own map: " + canvas.GameLand.Count + " arenas in " + watch.ElapsedMilliseconds + " ms");
            }
        }
    }
}
