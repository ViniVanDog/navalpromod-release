using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Text;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // The arena pack: decoding (ArenaPack.Decode) and the per-hash cache
    // (ArenaCache), with no game.
    internal static partial class Program
    {
        private static void ArenaDecoding()
        {
            // Two pieces on a 256 canvas: piece rows run top-down, Unity's rows bottom-up.
            byte[] a = Fill(4 * 3, 1), b = Fill(2 * 2, 2);
            a[0] = 9;  // top-left of piece 1
            var files = Pack(256, new[] { Piece(1, 10, 20, 4, 3, a), Piece(2, 100, 0, 2, 2, b) });
            ArenaCanvas canvas = ArenaPack.Decode(Reader(files));
            Check("decoded pieces", 2, canvas.Pieces);
            Check("canvas size", 256, canvas.Size);
            Check("units per pixel", 2f, canvas.UnitsPerPixel);
            Check("profile", "test-profile", canvas.Profile);
            Check("piece top-left lands on the top row of the piece (bottom-up)", (byte)9, canvas.Alpha[(255 - 20) * 256 + 10]);
            Check("piece bottom row", (byte)1, canvas.Alpha[(255 - 22) * 256 + 13]);
            Check("second piece at the canvas top", (byte)2, canvas.Alpha[255 * 256 + 101]);
            Check("sea elsewhere", (byte)0, canvas.Alpha[(255 - 23) * 256 + 10]);
            int land = 0;
            foreach (byte value in canvas.Alpha) if (value != 0) land++;
            Check("only the pieces are land", 4 * 3 + 2 * 2, land);

            Refused("not an ocean pack", Pack(256, new JObject[0], baseName: "coast"));
            Refused("wrong format", Pack(256, new JObject[0], format: "NAPROMOD0"));
            Refused("canvas too small", Pack(128, new JObject[0]));
            Refused("piece leaves the canvas", Pack(256, new[] { Piece(1, 254, 0, 4, 1, Fill(4, 1)) }));
            Refused("piece with a negative corner", Pack(256, new[] { Piece(1, -1, 0, 1, 1, Fill(1, 1)) }));
            Refused("piece of the wrong size", Pack(256, new[] { Piece(1, 0, 0, 4, 4, Fill(15, 1)) }));
            Refused("pieces that overlap", Pack(256, new[] { Piece(1, 0, 0, 4, 4, Fill(16, 1)), Piece(2, 3, 3, 2, 2, Fill(4, 1)) }));
            var missing = Pack(256, new[] { Piece(1, 0, 0, 1, 1, Fill(1, 1)) });
            missing.Remove("pieces/1.alpha");
            Refused("a piece missing from the zip", missing);
            var noManifest = new Dictionary<string, byte[]>();
            Refused("no manifest", noManifest);
        }

        // The packs this repository serves: the client's paste must be the
        // server's height map (what the battle server grounds ships on), pixel
        // for pixel. Skipped where the git-ignored arena packs are not present.
        private static void ShippedArenas()
        {
            string arenas = Environment.GetEnvironmentVariable("PROMOD_ARENAS");
            if (string.IsNullOrEmpty(arenas) || !Directory.Exists(arenas))
            {
                Console.WriteLine("skip: shipped arena pack (no PROMOD_ARENAS folder)");
                return;
            }
            CheckPack("shipped pack", arenas);
        }

        // A pack's folder as a server has it: what the client draws is what the server grounds ships on.
        private static void CheckPack(string what, string arenas)
        {
            byte[] zip = File.ReadAllBytes(Path.Combine(arenas, "client", "promod-arenas.zip"));
            ArenaCanvas canvas;
            JObject client;
            using (ZipArchive archive = new ZipArchive(new MemoryStream(zip)))
            {
                Func<string, byte[]> read = delegate(string name)
                {
                    ZipArchiveEntry entry = archive.GetEntry(name);
                    if (entry == null) throw new InvalidDataException(name + " missing");
                    using (Stream stream = entry.Open()) using (MemoryStream copy = new MemoryStream()) { stream.CopyTo(copy); return copy.ToArray(); }
                };
                client = JObject.Parse(Encoding.UTF8.GetString(read("manifest.json")));
                canvas = ArenaPack.Decode(read);
            }
            JObject server = JObject.Parse(File.ReadAllText(Path.Combine(arenas, "server", "manifest.json")));
            Check(what + ": profile matches the server's", server.Value<string>("profile"), canvas.Profile);
            if (server["land"] != null) CheckLand(what, arenas, server["land"], client, canvas);
            else CheckHeightMap(what, arenas, canvas);
            Console.WriteLine(what + " " + canvas.Profile + ": " + canvas.Pieces + " pieces, " + zip.Length + " bytes");
        }

        // One height map with all of the pack's land: pixel for pixel.
        private static void CheckHeightMap(string what, string arenas, ArenaCanvas canvas)
        {
            int width, height;
            byte[] alpha = PngAlpha(Path.Combine(arenas, "server", "height_terrain_navigation.png"), out width, out height);
            Check(what + ": canvas is the server map's size", width + "x" + height, canvas.Size + "x" + canvas.Size);
            int wrong = 0, first = -1;
            for (int row = 0; row < height && width == canvas.Size; row++)
                for (int column = 0; column < width; column++)
                    if (alpha[row * width + column] != canvas.Alpha[(height - 1 - row) * width + column])
                    {
                        if (first < 0) first = row * width + column;
                        wrong++;
                    }
            Check(what + ": pixels differing from the server's height map"
                  + (first >= 0 ? " (first at row " + first / width + ", column " + first % width + ")" : ""), 0, wrong);
        }

        // Land by its pieces (NAPROMOD2): the same places and hashes on both
        // sides, and the pack's own pieces there for the server too, as no
        // player's game can send those.
        private static void CheckLand(string what, string arenas, JToken land, JObject client, ArenaCanvas canvas)
        {
            Check(what + ": canvas is the server's size", (int)land["canvas"], canvas.Size);
            Check(what + ": as many pieces as the server", ((JArray)land["pieces"]).Count, canvas.Pieces);
            Check(what + ": arenas whose land differs from the server's", "", string.Join(", ", LandThatDiffers(arenas, land, client, canvas)));
        }

        private static List<string> LandThatDiffers(string arenas, JToken land, JObject client, ArenaCanvas canvas)
        {
            var drawn = new Dictionary<int, JToken>();
            foreach (JToken piece in client["pieces"]) drawn[(int)piece["id"]] = piece;
            var wrong = new List<string>();
            foreach (JToken piece in land["pieces"])
            {
                int id = (int)piece["id"], x = (int)piece["x"], y = (int)piece["y"], w = (int)piece["w"], h = (int)piece["h"];
                string sha = (string)piece["sha256"];
                JToken same;
                bool good = drawn.TryGetValue(id, out same) && (int)same["x"] == x && (int)same["y"] == y && (int)same["w"] == w && (int)same["h"] == h;
                if (good && same["fromX"] != null) good = (string)same["sha256"] == sha;
                else if (good)
                {
                    string own = Path.Combine(arenas, "server", "land", sha + ".alpha");
                    byte[] heights = File.Exists(own) ? File.ReadAllBytes(own) : new byte[0];
                    good = heights.Length == w * h && ArenaPack.Sha256(heights) == sha;
                    for (int row = 0; good && row < h; row++)
                        for (int column = 0; good && column < w; column++)
                            good = canvas.Alpha[(canvas.Size - 1 - (y + row)) * canvas.Size + x + column] == heights[row * w + column];
                }
                if (!good) wrong.Add((string)piece["arena"]);
            }
            return wrong;
        }

        // CheckPack on a made-up pack of the newer kind: an arena cut from the
        // game, and one of the pack's own.
        private static void PackWithoutHeightMap()
        {
            string folder = Path.Combine(Path.GetTempPath(), "promod-pack-" + Guid.NewGuid().ToString("N"));
            try
            {
                byte[] own = Fill(4 * 3, 7);
                own[0] = 40;
                string sha = ArenaPack.Sha256(own);
                JObject game = GamePiece(1, 0, 100), mine = Piece(2, 100, 50, 4, 3, own);
                var files = Pack(256, new[] { game, mine }, format: ArenaPack.FormatFromGame);
                files.Remove("pieces/1.alpha");   // the pack never holds the game's land
                Directory.CreateDirectory(Path.Combine(folder, "client"));
                Directory.CreateDirectory(Path.Combine(folder, "server", "land"));
                using (ZipArchive zip = ZipFile.Open(Path.Combine(folder, "client", "promod-arenas.zip"), ZipArchiveMode.Create))
                    foreach (KeyValuePair<string, byte[]> file in files)
                        using (Stream stream = zip.CreateEntry(file.Key).Open()) stream.Write(file.Value, 0, file.Value.Length);
                Func<JObject, string, string, JObject> known = (piece, arena, hash) => new JObject { ["id"] = piece["id"], ["x"] = piece["x"], ["y"] = piece["y"],
                    ["w"] = piece["w"], ["h"] = piece["h"], ["arena"] = arena, ["sha256"] = hash };
                JObject server = new JObject { ["profile"] = "test-profile", ["land"] = new JObject { ["canvas"] = 256,
                    ["pieces"] = new JArray(known(game, "arena-1", (string)game["sha256"]), known(mine, "own", sha)) } };
                File.WriteAllText(Path.Combine(folder, "server", "manifest.json"), server.ToString());
                string kept = Path.Combine(folder, "server", "land", sha + ".alpha");
                File.WriteAllBytes(kept, own);
                CheckPack("made-up pack", folder);
                JObject client = JObject.Parse(Encoding.UTF8.GetString(files["manifest.json"]));
                ArenaCanvas canvas = ArenaPack.Decode(Reader(files));
                File.Delete(kept);
                Check("a pack's own land missing for the server is noticed", "own", string.Join(",", LandThatDiffers(folder, server["land"], client, canvas)));
                File.WriteAllBytes(kept, own);
                server["land"]["pieces"][0]["x"] = 1;
                Check("an arena in another place for the server is noticed", "arena-1", string.Join(",", LandThatDiffers(folder, server["land"], client, canvas)));
            }
            finally { if (Directory.Exists(folder)) Directory.Delete(folder, true); }
        }

        // The vote's pictures go with its panel. The panel needs the game to run, so this reads its source.
        private static void VotePictures()
        {
            string sources = Environment.GetEnvironmentVariable("PROMOD_LOADER_SOURCES");
            if (string.IsNullOrEmpty(sources)) { Console.WriteLine("skip: the vote's pictures (PROMOD_LOADER_SOURCES not set)"); return; }
            string vote = File.ReadAllText(Path.Combine(sources, "VotePanel.cs")), view = File.ReadAllText(Path.Combine(sources, "PromodPanelView.cs"));
            Check("vote pictures: every one loaded is kept to be dropped", true, vote.Contains("if (sprite != null) pictures.Add(sprite);"));
            Check("vote pictures: loaded in one place", 2, vote.Split(new[] { "ArenaPictures.Load(" }, StringSplitOptions.None).Length);
            Check("vote pictures: dropped with the panel", true,
                System.Text.RegularExpressions.Regex.IsMatch(view, @"void OnDestroy\(\)\s*\{[^}]*votePanel\.DropPictures\(\)"));
        }

        private static void ArenaCaching()
        {
            string folder = Path.Combine(Path.GetTempPath(), "promod-arena-cache-" + Guid.NewGuid().ToString("N"));
            try
            {
                byte[] pack = Encoding.UTF8.GetBytes("pack one"), other = Encoding.UTF8.GetBytes("pack two");
                string sha = ArenaPack.Sha256(pack), otherSha = ArenaPack.Sha256(other);
                var server = new FakeServer { [sha] = pack, [otherSha] = other };
                double clock = 0;
                var loaded = new List<string>();
                Func<byte[], string> load = delegate(byte[] data)
                {
                    string text = Encoding.UTF8.GetString(data);
                    if (text.StartsWith("bad")) return "not a zip";
                    loaded.Add(text);
                    return null;
                };
                Func<ArenaCache> start = () => new ArenaCache(folder, server.Fetch, load, () => clock);

                ArenaCache cache = start();
                Check("no pack named: nothing to fetch", true, cache.Ready("http://a:1", ""));
                Check("first sight: fetched", true, cache.Ready("http://a:1/", sha));
                Check("one download", 1, server.Requests.Count);
                Check("downloaded by hash", "http://a:1/promod/content/" + sha, server.Requests[0]);
                Check("kept in the cache by hash", true, File.Exists(Path.Combine(folder, sha + ".zip")));
                Check("the cached bytes are the pack", sha, ArenaPack.Sha256(File.ReadAllBytes(Path.Combine(folder, sha + ".zip"))));
                Check("loaded once", 1, loaded.Count);
                Check("asked again: no download", true, cache.Ready("http://a:1", sha));
                Check("asked again: not loaded again", 1, loaded.Count);

                cache = start();  // the game restarted
                Check("after a restart: ready from the cache", true, cache.Ready("http://a:1", sha));
                Check("another server with the same pack", true, start().Ready("http://b:2", sha));
                Check("still one download", 1, server.Requests.Count);
                Check("another pack: downloaded", true, cache.Ready("http://b:2", otherSha));
                Check("two downloads", 2, server.Requests.Count);
                Check("back to the first pack: from the cache", true, cache.Ready("http://a:1", sha));
                Check("still two downloads", 2, server.Requests.Count);

                File.WriteAllBytes(Path.Combine(folder, sha + ".zip"), Encoding.UTF8.GetBytes("damaged"));
                Check("damaged cache file: fetched again", true, start().Ready("http://a:1", sha));
                Check("three downloads", 3, server.Requests.Count);
                Check("damaged cache file replaced", sha, ArenaPack.Sha256(File.ReadAllBytes(Path.Combine(folder, sha + ".zip"))));

                // A cache entry that can't be read (here a folder where the file goes, as a locked
                // file would be): fetched and loaded all the same, nothing thrown.
                byte[] blocked = Encoding.UTF8.GetBytes("pack blocked");
                string blockedSha = ArenaPack.Sha256(blocked);
                server[blockedSha] = blocked;
                Directory.CreateDirectory(Path.Combine(folder, blockedSha + ".zip"));
                Check("an unreadable cache entry: fetched and loaded", true, start().Ready("http://a:1", blockedSha));
                Check("an unreadable cache entry: loaded", "pack blocked", loaded[loaded.Count - 1]);
                // A cache folder that can't be made (a file in its place): fetched, not kept.
                string fileInTheWay = Path.Combine(Path.GetTempPath(), "promod-arena-file-" + Guid.NewGuid().ToString("N"));
                File.WriteAllText(fileInTheWay, "x");
                try
                {
                    Check("no cache folder: fetched and loaded", true,
                          new ArenaCache(Path.Combine(fileInTheWay, "cache"), server.Fetch, load, () => clock).Ready("http://a:1", sha));
                }
                finally { File.Delete(fileInTheWay); }

                // A download that answers later (the game delivers replies on a later frame).
                byte[] slow = Encoding.UTF8.GetBytes("pack slow");
                string slowSha = ArenaPack.Sha256(slow);
                server[slowSha] = slow;
                server.Hold = true;
                cache = start();
                Check("slow download: not ready yet", false, cache.Ready("http://a:1", slowSha));
                Check("slow download: asked again, not ready", false, cache.Ready("http://a:1", slowSha));
                Check("slow download: one request", 1, server.Held.Count);
                server.Release();
                Check("slow download: ready once it answers", true, cache.Ready("http://a:1", slowSha));

                // Failures are shown, and retried at most every few seconds.
                byte[] gone = Encoding.UTF8.GetBytes("pack gone");
                string goneSha = ArenaPack.Sha256(gone);
                int before = server.Requests.Count;
                cache = start();
                Check("server without the pack: not ready", false, cache.Ready("http://a:1", goneSha));
                Check("the failure is shown", "Arena pack download failed: HTTP 404", cache.Failure);
                Check("asked again at once: still not ready", false, cache.Ready("http://a:1", goneSha));
                Check("the failure stays shown while waiting to retry", "Arena pack download failed: HTTP 404", cache.Failure);
                Check("no new request before the retry time", before + 1, server.Requests.Count);
                clock += ArenaCache.RetrySeconds + 0.1;
                server[goneSha] = gone;
                Check("retried later and found", true, cache.Ready("http://a:1", goneSha));
                Check("the failure cleared", null, cache.Failure);

                // The same with answers on a later frame, as in the game: the
                // player keeps seeing why while the retry is on its way.
                byte[] late = Encoding.UTF8.GetBytes("pack late");
                string lateSha = ArenaPack.Sha256(late);
                server.Hold = true;
                cache = start();
                cache.Ready("http://a:1", lateSha);
                server.Release();
                Check("late failure shown", "Arena pack download failed: HTTP 404", cache.Failure);
                clock += ArenaCache.RetrySeconds + 0.1;
                server.Hold = true;
                Check("retry on its way: not ready", false, cache.Ready("http://a:1", lateSha));
                Check("retry on its way: the failure still shown", "Arena pack download failed: HTTP 404", cache.Failure);
                server[lateSha] = late;
                server.Release();
                Check("retry answered: ready", true, cache.Ready("http://a:1", lateSha));
                Check("retry answered: failure cleared", null, cache.Failure);

                byte[] liar = Encoding.UTF8.GetBytes("pack liar");
                string liarSha = ArenaPack.Sha256(liar);
                server[liarSha] = Encoding.UTF8.GetBytes("something else");
                cache = start();
                Check("a download not matching its hash: refused", false, cache.Ready("http://a:1", liarSha));
                Check("hash mismatch shown", "Arena pack download did not match its hash.", cache.Failure);
                Check("hash mismatch not cached", false, File.Exists(Path.Combine(folder, liarSha + ".zip")));

                byte[] bad = Encoding.UTF8.GetBytes("bad pack");
                string badSha = ArenaPack.Sha256(bad);
                server[badSha] = bad;
                cache = start();
                Check("an unreadable pack: not ready", false, cache.Ready("http://a:1", badSha));
                Check("unreadable shown", "Arena pack unreadable: not a zip", cache.Failure);
            }
            finally
            {
                if (Directory.Exists(folder)) Directory.Delete(folder, true);
            }
        }

        private sealed class FakeServer : Dictionary<string, byte[]>
        {
            public readonly List<string> Requests = new List<string>();
            public readonly List<long> Limits = new List<long>();
            public readonly List<Action> Held = new List<Action>();
            public bool Hold;

            // As Http.GetBytes: a body past maxBytes is refused.
            public void Fetch(string url, long maxBytes, ArenaCache.Fetched done)
            {
                Requests.Add(url);
                Limits.Add(maxBytes);
                string sha = url.Substring(url.LastIndexOf('/') + 1);
                Action answer = delegate  // what the server has when it answers
                {
                    byte[] body;
                    if (!TryGetValue(sha, out body)) done(null, "HTTP 404");
                    else if (body.Length > maxBytes) done(null, "the answer is larger than " + maxBytes + " bytes");
                    else done(body, null);
                };
                if (Hold) Held.Add(answer);
                else answer();
            }

            public void Release()
            {
                Hold = false;
                Action[] answers = Held.ToArray();
                Held.Clear();
                foreach (Action answer in answers) answer();
            }
        }

        private static byte[] Fill(int length, byte value)
        {
            byte[] data = new byte[length];
            for (int i = 0; i < length; i++) data[i] = value;
            return data;
        }

        private static JObject Piece(int id, int x, int y, int w, int h, byte[] alpha)
        {
            return new JObject { ["id"] = id, ["x"] = x, ["y"] = y, ["w"] = w, ["h"] = h, ["alpha"] = Convert.ToBase64String(alpha) };
        }

        private static Dictionary<string, byte[]> Pack(int canvas, JObject[] pieces, string format = ArenaPack.Format,
                                                       string baseName = ArenaPack.Base)
        {
            var files = new Dictionary<string, byte[]>();
            var list = new JArray();
            foreach (JObject piece in pieces)
            {
                files["pieces/" + piece.Value<int>("id") + ".alpha"] = Convert.FromBase64String(piece.Value<string>("alpha"));
                JObject entry = (JObject)piece.DeepClone();
                entry.Remove("alpha");
                list.Add(entry);
            }
            var manifest = new JObject
            {
                ["format"] = format, ["base"] = baseName, ["profile"] = "test-profile",
                ["canvas"] = canvas, ["unitsPerPixel"] = 2.0, ["pieces"] = list,
            };
            files["manifest.json"] = Encoding.UTF8.GetBytes(manifest.ToString());
            return files;
        }

        private static Func<string, byte[]> Reader(Dictionary<string, byte[]> files)
        {
            return delegate(string name)
            {
                byte[] data;
                if (!files.TryGetValue(name, out data)) throw new InvalidDataException(name + " missing");
                return data;
            };
        }

        private static void Refused(string what, Dictionary<string, byte[]> files)
        {
            checks++;
            try
            {
                ArenaPack.Decode(Reader(files));
            }
            catch (Exception)
            {
                return;
            }
            failures++;
            Console.WriteLine("FAIL " + what + ": the pack was accepted");
        }

        // The alpha channel of an 8-bit RGBA PNG (what the server's height map
        // is), rows top-down; enough of PNG for that and no more.
        private static byte[] PngAlpha(string path, out int width, out int height)
        {
            using (FileStream file = File.OpenRead(path))
            using (BinaryReader reader = new BinaryReader(file))
            {
                reader.ReadBytes(8);
                MemoryStream compressed = new MemoryStream();
                width = height = 0;
                while (true)
                {
                    int length = BigEndian(reader.ReadBytes(4));
                    string type = Encoding.ASCII.GetString(reader.ReadBytes(4));
                    byte[] data = reader.ReadBytes(length);
                    reader.ReadBytes(4);  // CRC
                    if (type == "IHDR")
                    {
                        width = BigEndian(data);
                        height = BigEndian(new[] { data[4], data[5], data[6], data[7] });
                        if (data[8] != 8 || data[9] != 6 || data[12] != 0)
                            throw new InvalidDataException("not an 8-bit RGBA, non-interlaced PNG");
                    }
                    else if (type == "IDAT") compressed.Write(data, 0, data.Length);
                    else if (type == "IEND") break;
                }
                compressed.Position = 0;
                const int bpp = 4;
                int stride = width * bpp;
                byte[] alpha = new byte[width * height];
                byte[] previous = new byte[stride], current = new byte[stride];
                using (ZLibStream inflate = new ZLibStream(compressed, CompressionMode.Decompress))
                {
                    for (int row = 0; row < height; row++)
                    {
                        int filter = inflate.ReadByte();
                        inflate.ReadExactly(current, 0, stride);
                        for (int i = 0; i < stride; i++)
                        {
                            int left = i >= bpp ? current[i - bpp] : 0, up = previous[i], corner = i >= bpp ? previous[i - bpp] : 0;
                            int value = current[i];
                            switch (filter)
                            {
                                case 0: break;
                                case 1: value += left; break;
                                case 2: value += up; break;
                                case 3: value += (left + up) / 2; break;
                                case 4:
                                    int p = left + up - corner, pa = Math.Abs(p - left), pb = Math.Abs(p - up), pc = Math.Abs(p - corner);
                                    value += pa <= pb && pa <= pc ? left : pb <= pc ? up : corner;
                                    break;
                                default: throw new InvalidDataException("PNG filter " + filter);
                            }
                            current[i] = (byte)value;
                        }
                        for (int column = 0; column < width; column++) alpha[row * width + column] = current[column * bpp + 3];
                        byte[] swap = previous; previous = current; current = swap;
                    }
                }
                return alpha;
            }
        }

        private static int BigEndian(byte[] b) { return (b[0] << 24) | (b[1] << 16) | (b[2] << 8) | b[3]; }
    }
}
