using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Text;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // Demo files (DemoFile): written and read back, cut short, damaged, and made to hurt.
    internal static partial class Program
    {
        private static byte[] Deflated(byte[] data, int count)
        {
            var packed = new MemoryStream();
            using (var deflate = new DeflateStream(packed, CompressionMode.Compress, true)) deflate.Write(data, 0, count);
            return packed.ToArray();
        }
        private static Stream Inflated(Stream packed) { return new DeflateStream(packed, CompressionMode.Decompress); }
        private static DemoReader Opened(byte[] file) { return new DemoReader(new MemoryStream(file), Inflated); }

        // blocks of 100 records, one record each 10 ms.
        private static byte[] Demo(int blocks, bool summary, List<DemoRecord> written, JObject header = null, byte[] arena = null)
        {
            var random = new Random(5);
            var file = new MemoryStream();
            using (var writer = new DemoWriter(file, header ?? new JObject { { "player", "Ana" } }, arena, Deflated))
                for (int b = 0; b < blocks; b++)
                {
                    var block = new DemoBlock();
                    for (int i = 0; i < 100; i++)
                    {
                        var data = new byte[random.Next(0, 900)]; random.NextBytes(data);
                        var record = new DemoRecord { Kind = i == 7 ? DemoKind.Ready : DemoKind.Received, Ms = (uint)((b * 100 + i) * 10), Data = data };
                        block.Add(record.Kind, record.Ms, data, data.Length); written.Add(record);
                    }
                    if (summary && b == blocks - 1) { byte[] end = Encoding.UTF8.GetBytes("{\"winner\":1}"); block.Add(DemoKind.End, (uint)(blocks * 1000), end, end.Length); }
                    writer.Write(block);
                }
            return file.ToArray();
        }

        private static List<DemoRecord> Everything(DemoReader reader)
        {
            var all = new List<DemoRecord>(); DemoRecord record;
            while (reader.Next(out record)) all.Add(record);
            return all;
        }

        private static bool Alike(List<DemoRecord> a, List<DemoRecord> b, int count)
        {
            if (b.Count != count || a.Count < count) return false;
            for (int i = 0; i < count; i++)
                if (a[i].Kind != b[i].Kind || a[i].Ms != b[i].Ms || Convert.ToBase64String(a[i].Data) != Convert.ToBase64String(b[i].Data)) return false;
            return true;
        }

        private static string Why(byte[] file)
        {
            try { Opened(file).Dispose(); return "opened"; }
            catch (InvalidDataException) { return "refused"; }
        }

        private static void DemoFiles()
        {
            var written = new List<DemoRecord>(); byte[] arena = Encoding.ASCII.GetBytes("the arena");
            byte[] file = Demo(4, true, written, new JObject { { "player", "Ana" }, { "map", "Recife" } }, arena);
            DemoReader reader = Opened(file);
            Check("a demo's header", "Recife", reader.Header.Value<string>("map"));
            Check("a demo's arena", "the arena", Encoding.ASCII.GetString(reader.Arena()));
            Check("a demo reads back as it was written", true, Alike(written, Everything(reader), 400));
            Check("its summary", 1, reader.Summary.Value<int>("winner")); Check("whole", false, reader.Cut);
            reader = Opened(file); reader.ReadSummary();
            Check("the summary without playing it", 1, reader.Summary.Value<int>("winner")); Check("its length", 4000u, reader.LengthMs);
            reader.Rewind(); Check("and then played from the start", true, Alike(written, Everything(reader), 400));

            // The game died: the file stops anywhere.
            foreach (int less in new[] { 1, 10, 3000 })
            {
                byte[] cut = new byte[file.Length - less]; Array.Copy(file, cut, cut.Length);
                reader = Opened(cut); reader.ReadSummary(); Check("cut by " + less + ": known as cut", true, reader.Cut); reader.Rewind();
                Check("cut by " + less + ": plays up to its last whole block", true, Alike(written, Everything(reader), 300) && reader.Cut);
            }
            written.Clear(); reader = Opened(Demo(2, false, written));
            Check("no summary: all of it plays", true, Alike(written, Everything(reader), 200)); Check("and is known as cut", true, reader.Cut);

            // Damaged in the middle: up to there.
            written.Clear(); file = Demo(4, true, written); byte[] bad = (byte[])file.Clone(); bad[file.Length * 5 / 8] ^= 0x40;
            reader = Opened(bad); Check("damaged: plays up to the damage", true, Alike(written, Everything(reader), 200) && reader.Cut);

            // Any single byte wrong, and any length: never an exception but "not a demo".
            var random = new Random(9); int broke = 0;
            byte[] little = Demo(1, true, new List<DemoRecord>());
            for (int i = 0; i < 3000; i++)
            {
                byte[] hurt = new byte[i % 3 == 0 ? random.Next(little.Length) : little.Length]; Array.Copy(little, hurt, hurt.Length);
                if (hurt.Length > 0) hurt[random.Next(i % 2 == 0 ? Math.Min(120, hurt.Length) : hurt.Length)] = (byte)random.Next(256);
                try { using (DemoReader each = Opened(hurt)) { each.Arena(); each.ReadSummary(); each.Rewind(); Everything(each); } }
                catch (InvalidDataException) { }
                catch (Exception error) { if (broke++ == 0) Console.WriteLine("log: " + error); }
            }
            Check("3000 damaged demos: none breaks the reader", 0, broke);
            Check("an empty file", "refused", Why(new byte[0])); Check("another file", "refused", Why(Encoding.ASCII.GetBytes("PK\u0003\u0004 a zip, say, of some length")));

            // Made to hurt: lengths far past the file, a block that inflates past what it says.
            byte[] large = (byte[])little.Clone(); DemoFile.Put(large, 8, 0x7fffffff); Check("a header of 2 GB", "refused", Why(large));
            var bomb = new MemoryStream();
            using (var writer = new DemoWriter(bomb, new JObject(), null, delegate(byte[] data, int count) { return Deflated(new byte[50 * 1024 * 1024], 50 * 1024 * 1024); }))
            { var block = new DemoBlock(); block.Add(DemoKind.Received, 1, new byte[10], 10); writer.Write(block); }
            reader = Opened(bomb.ToArray()); Check("a block that inflates past its length", 0, Everything(reader).Count); Check("ends the demo", true, reader.Cut);
            // Times that go back would play later ones at once.
            var back = new DemoBlock(); back.Add(DemoKind.Received, 500, null, 0); back.Add(DemoKind.Received, 100, null, 0);
            var turned = new MemoryStream(); using (var writer = new DemoWriter(turned, new JObject(), null, Deflated)) writer.Write(back);
            Check("time never goes back", 500u, Everything(Opened(turned.ToArray()))[1].Ms);
            // A record longer than its block, and a block that ends inside a record's head.
            foreach (int count in new[] { 17, 20 })
            {
                var lying = new DemoBlock(); lying.Add(DemoKind.Received, 1, new byte[10], 10); lying.Add(DemoKind.Received, 2, new byte[10], 10);
                if (count == 17) lying.Data[17 + 6] = 0xff; else lying.Count = count;
                var file2 = new MemoryStream(); using (var writer = new DemoWriter(file2, new JObject(), null, Deflated)) writer.Write(lying);
                reader = Opened(file2.ToArray()); Check("a record past its block ends the demo", "1 True", Everything(reader).Count + " " + reader.Cut);
            }
            Check("a message too long is refused", false, new DemoBlock().Add(DemoKind.Received, 1, new byte[70000], 70000));
        }

        // The folder: what is cleaned, and what never is.
        private static void DemoFolder()
        {
            string root = Path.Combine(Path.GetTempPath(), "promod-demos-" + Guid.NewGuid().ToString("N")), folder = Path.Combine(root, "demos");
            try
            {
                var store = new DemoStore(folder);
                Check("no folder yet: nothing to clean", 0, store.Clean(1, 1).Count); Check("nor to list", 0, store.All().Count);
                var day = new DateTime(2026, 12, 26, 5, 30, 0);
                Action<string, int> put = delegate(string path, int bytes) { File.WriteAllBytes(path, new byte[bytes]); };
                for (int i = 0; i < 6; i++) put(store.NewPath(day.AddMinutes(i)), 400 * 1024);
                put(store.NewPath(day), 400 * 1024);
                Check("two in one second", true, File.Exists(Path.Combine(folder, "2026-12-26_053000-2.napdemo")));
                string kept = store.Keep(Path.Combine(folder, "2026-12-26_053000.napdemo"), true);
                Check("kept", true, store.Kept(kept) && File.Exists(kept));
                put(Path.Combine(folder, "from a friend.napdemo"), 5000 * 1024); put(Path.Combine(folder, "notes.txt"), 10); put(Path.Combine(root, "2020-01-01_000000.napdemo"), 10);
                Check("no limits: all stay", 0, store.Clean(0, 0).Count); Check("within the limits: all stay", 0, store.Clean(6, 100).Count);
                Check("past the number: the oldest go", "2026-12-26_053000-2.napdemo 2026-12-26_053100.napdemo", string.Join(" ", store.Clean(4, 0).ToArray()));
                // Four of 400 KB are 1.56 MB; the friend's 5 MB is not counted.
                Check("past the size: the oldest go", "2026-12-26_053200.napdemo 2026-12-26_053300.napdemo", string.Join(" ", store.Clean(0, 1).ToArray()));
                Check("the one in use stays", "2026-12-26_053500.napdemo", string.Join(" ", store.Clean(1, 0, Path.Combine(folder, "2026-12-26_053400.napdemo")).ToArray()));
                store.Clean(1, 1);
                Check("never a kept one, a friend's, or another file", "True True True True", File.Exists(kept) + " " + File.Exists(Path.Combine(folder, "from a friend.napdemo")) + " "
                    + File.Exists(Path.Combine(folder, "notes.txt")) + " " + File.Exists(Path.Combine(root, "2020-01-01_000000.napdemo")));
                Check("listed, the newest first", "from a friend.napdemo 2026-12-26_053400.napdemo 2026-12-26_053000.napdemo", string.Join(" ", store.All().ConvertAll(p => Path.GetFileName(p)).ToArray()));
                Check("let go again", false, store.Kept(store.Keep(kept, false)));
                foreach (string other in new[] { Path.Combine(folder, "notes.txt"), Path.Combine(root, "2020-01-01_000000.napdemo"), Path.Combine(folder, "..", "2020-01-01_000000.napdemo") })
                { string said = "deleted"; try { store.Delete(other); } catch (InvalidOperationException) { said = "refused"; } Check("Delete takes only demos of the folder", "refused True", said + " " + File.Exists(other)); }
                store.Delete(Path.Combine(folder, "from a friend.napdemo")); Check("Delete", false, File.Exists(Path.Combine(folder, "from a friend.napdemo")));
            }
            finally { if (Directory.Exists(root)) Directory.Delete(root, true); }
        }

        // The recorder's view: every value back as it was, nothing a file makes up, and halfway between two frames.
        private static void DemoLooks()
        {
            var a = new DemoLook { Mode = DemoLook.Camera.Aiming, Side = 2, Zone = 3, Flags = 3, Sail = 4, FiringMode = 1, SectorMode = 3, Decks = 0xfdfe, From = 7, Target = -9, Watched = 12,
                X = 1.5f, Y = 20.25f, Z = -3f, Qw = 1f, Fov = 60f, Zoom = -4f, Helm = -1f, AimUp = 2f, AimUpScaled = 0.5f, AimAcross = 0.1f, GunsUp = 1.75f, GunsAcross = 0.05f, GunsWidth = 1f, Spread = 1.25f, Water = 100 };
            DemoLook back; Check("a view comes back", true, DemoLook.Take(a.Pack(), out back)); Check("every value of it", a, back);
            DemoLook b = a; b.X = 2.5f; b.Fov = 50f; b.GunsAcross = 0.15f; b.Water = 200;
            b.Qw = -(float)Math.Cos(0.1); b.Qy = -(float)Math.Sin(0.1);          // 0.2 rad round, written the other way
            DemoLook mid = DemoLook.Between(a, b, 0.5f);
            Check("halfway", "2 55 0.1 150", mid.X + " " + mid.Fov + " " + Math.Round(mid.GunsAcross, 4).ToString(System.Globalization.CultureInfo.InvariantCulture) + " " + mid.Water);
            Check("turning the short way", true, Math.Abs(mid.Qy - Math.Sin(0.05)) < 1e-4 && Math.Abs(mid.Qw - Math.Cos(0.05)) < 1e-4);
            Check("on a frame: that frame", a, DemoLook.Between(a, b, 0f));
            b.Mode = DemoLook.Camera.Spyglass; Check("a cut stays a cut", a, DemoLook.Between(a, b, 0.5f));
            b = a; b.X = 2.5f; b.Zone = 1; Check("the guns of another side: a cut too", a, DemoLook.Between(a, b, 0.5f));
            b = a; b.X = 2.5f; b.CameraSide = 1; Check("a camera for another side: a cut", a, DemoLook.Between(a, b, 0.5f)); Check("beside the other flags", "3 1", (b.Flags & 3) + " " + b.CameraSide);
            Action<string, Action<byte[]>> refused = delegate(string what, Action<byte[]> change) { byte[] data = a.Pack(); change(data); DemoLook made; Check(what, false, DemoLook.Take(data, out made)); };
            refused("no such camera", d => d[0] = 9); refused("no such side", d => d[1] = 5); refused("no such side of the camera", d => d[2] = 5 << 2); refused("no such guns", d => d[8] = 5); refused("no such sails", d => d[3] = 5);
            refused("no such way to fire", d => d[4] = 3); refused("no such focus", d => d[5] = 4);
            refused("a place that is no number", d => Buffer.BlockCopy(new[] { float.NaN }, 0, d, 25, 4)); refused("a place past the world", d => Buffer.BlockCopy(new[] { 1e9f }, 0, d, 25, 4));
            refused("a turn that is none", d => Buffer.BlockCopy(new float[4], 0, d, 37, 16)); refused("no field of view", d => Buffer.BlockCopy(new float[1], 0, d, 53, 4));
            DemoLook none; Check("a short view", false, DemoLook.Take(new byte[DemoLook.Size - 1], out none));
        }

        // What a shared file gives away: nothing that opens a door.
        private static void DemoSecrets()
        {
            var ticket = new BattleTicket { Host = "203.0.113.77", Port = 28411, InstanceId = "inst-secret", CampaignId = "campaign", Generation = "round-7",
                JoinToken = "join-secret", Scene = "scene", Name = "Ana", CentreX = 10, CentreZ = -20, Seq = 3 };
            var lobby = JObject.Parse("{'map':'Recife','mapId':'recife','mode':'line','teamSize':5,'itemScales':{'7':1.5},'token':'session-secret','password':'word-secret','steamId':'76561198000000000','ownSlot':3,'chat':['chat-secret']}");
            JObject header = DemoHeader.Make("0.1.3", 5, "build 1", new DateTime(2026, 12, 26, 8, 0, 0, DateTimeKind.Utc), "EU 1", ticket, "abc", lobby);
            string text = header.ToString();
            foreach (string secret in new[] { "secret", "203.0.113.77", "28411", "76561198" }) Check("not in a demo: " + secret, false, text.Contains(secret));
            Check("only what is meant to be", "arenaPack battle campaignId centreX centreZ date gameBuild itemScales map mapId mode player promod protocol scene server teamSize",
                string.Join(" ", header.Properties().Select(p => p.Name).OrderBy(n => n, StringComparer.Ordinal).ToArray()));

            var ended = JObject.Parse("{'roundResult':{'generation':'g1','outcome':'victory','winner':1,'seconds':300,'rows':[{'name':'secret'}]}}");
            Check("the round's result", "{\"outcome\":\"victory\",\"winner\":1,\"seconds\":300}", DemoHeader.Result(ended, "g1").ToString(Newtonsoft.Json.Formatting.None));
            Check("another round's result", null, DemoHeader.Result(ended, "g2")); Check("none yet", null, DemoHeader.Result(JObject.Parse("{'roundResult':null}"), "g1")); Check("no lobby", null, DemoHeader.Result(null, "g1"));

            // A demo's battle is held to what a server's hand-off is.
            Check("a recorded battle can be entered", null, DemoHeader.Refused(header));
            Check("and one taken out of a server's demo, with no word of the captain's file", null, DemoHeader.Refused(JObject.Parse("{'kind':'part','scene':'scene','player':'Ana','battle':'b1','centreX':1.5}")));
            Action<string, string, JToken> refused = delegate(string what, string name, JToken value)
            {
                var other = (JObject)header.DeepClone(); if (value == null) other.Remove(name); else other[name] = value;
                Check("a stranger's demo: " + what, true, DemoHeader.Refused(other) != null);
            };
            refused("no scene", "scene", null); refused("a path for a scene", "scene", "../../scene"); refused("a scene that is no text", "scene", new JObject());
            refused("a join token in the name", "player", "Ana\u001fsecret"); refused("a name without end", "player", new string('a', 5000));
            refused("a place past the world", "centreX", 1e300); refused("a place that is none", "centreZ", double.NaN); refused("a place in words", "centreX", "10"); refused("a number too long", "centreX", JToken.Parse("123456789012345678901234567890"));

            string folder = Path.Combine(Path.GetTempPath(), "promod-demo-" + Guid.NewGuid().ToString("N"));
            try
            {
                // While it is recorded no second copy of the game can watch the battle in it.
                string live = Path.Combine(folder, "2026-12-26_053000.napdemo"); Directory.CreateDirectory(folder);
                var tape = new DemoTape(() => DemoStore.Create(live), () => long.MaxValue, header, null, Deflated);
                for (uint i = 0; i < 5; i++) tape.Put(OneBlock(i * 1000));
                for (int i = 0; i < 500 && (tape.Seal == null || tape.Seal.Value<int>("n") < 5); i++) System.Threading.Thread.Sleep(10);
                DemoEntry other = DemoEntry.Read(live, false, Inflated);
                Check("a demo being recorded can't be opened", "True 0", other.Damaged + " " + other.LengthMs);
                tape.Finish(5000); other = DemoEntry.Read(live, false, Inflated);
                Check("once it is over it can", "False 4000", other.Damaged + " " + other.LengthMs); File.Delete(live);

                var store = new DemoStore(folder); string path = store.NewPath(DateTime.Now);
                File.WriteAllBytes(path, Demo(2, true, new List<DemoRecord>(), header));
                DemoEntry entry = DemoEntry.Read(path, false, Inflated);
                Check("listed", "EU 1|Recife|line|5|Ana|build 1|2000|False|False", entry.Server + "|" + entry.Map + "|" + entry.Mode + "|" + entry.TeamSize + "|" + entry.Player + "|" + entry.Build + "|" + entry.LengthMs + "|" + entry.Cut + "|" + entry.Damaged);
                Check("its date", new DateTime(2026, 12, 26, 8, 0, 0), entry.Date.Value);
                // A file from a stranger: tags, wrong kinds, no demo at all.
                header["server"] = "<size=400>big</size>\nline"; header["teamSize"] = "many"; header["map"] = new JObject(); header["date"] = "yesterday";
                File.WriteAllBytes(path, Demo(1, false, new List<DemoRecord>(), header)); entry = DemoEntry.Read(path, false, Inflated);
                Check("a stranger's texts", true, entry.Server.IndexOf('<') < 0 && entry.Server.IndexOf('\n') < 0 && entry.Map == null && entry.TeamSize == 0 && entry.Date == null && entry.Cut);
                File.WriteAllText(Path.Combine(folder, "zip.napdemo"), "PK"); Check("no demo: said so", true, DemoEntry.Read(Path.Combine(folder, "zip.napdemo"), false, Inflated).Damaged);
                Check("gone meanwhile: said so", true, DemoEntry.Read(Path.Combine(folder, "none.napdemo"), false, Inflated).Damaged);
                var shelf = new DemoShelf(store, Inflated); shelf.Look(); shelf.Look();
                for (int i = 0; i < 500 && shelf.Reading; i++) System.Threading.Thread.Sleep(10);
                Check("the shelf", 2, shelf.Entries.Count); DemoEntry first = shelf.Entries.Find(e => e.Path == path);
                shelf.Look(); for (int i = 0; i < 500 && shelf.Reading; i++) System.Threading.Thread.Sleep(10);
                Check("not read twice", true, ReferenceEquals(first, shelf.Entries.Find(e => e.Path == path)));
            }
            finally { Directory.Delete(folder, true); }
        }

        // A disk that fills up, or stops writing.
        private sealed class Failing : MemoryStream
        {
            internal int Writes;
            public override void Write(byte[] buffer, int offset, int count) { if (--Writes < 0) throw new IOException("the disk is gone"); base.Write(buffer, offset, count); }
        }

        private static DemoBlock OneBlock(uint at) { var block = new DemoBlock(); block.Add(DemoKind.Received, at, new byte[] { 1, 1, 6 }, 3); return block; }

        private static byte[] Hex(string text) { return Enumerable.Range(0, text.Length / 2).Select(i => Convert.ToByte(text.Substring(i * 2, 2), 16)).ToArray(); }

        // A helm message as the game packed it (from a real battle), and nonsense.
        private static void DemoAims()
        {
            byte[] real = Hex("010a0000000003000000000fb7283f00a000000000590ce542feff" + "14" + "6801" + "6801" + "4cc6" + "6801" + "9001" + "2d");
            DemoAim aim; Check("a captain's own aim", true, DemoAim.Take(real, out aim));
            Check("its side, sails, height and turn", "2 3 0.659 -0.000125", aim.Side + " " + aim.Sail + " " + aim.UpScaled.ToString("0.000", CultureInfo.InvariantCulture) + " " + aim.Across.ToString("0.000000", CultureInfo.InvariantCulture));
            Action<string, int, byte[]> no = delegate(string what, int at, byte[] bytes) { byte[] bad = (byte[])real.Clone(); bytes.CopyTo(bad, at); DemoAim none; Check("no aim: " + what, false, DemoAim.Take(bad, out none)); };
            no("no report", 16, new byte[] { 0x20 }); no("no such side", 16, new byte[] { 0xd0 }); no("no such sail", 6, new byte[] { 5 }); no("another message", 1, new byte[] { 5 });
            foreach (float odd in new[] { float.NaN, float.PositiveInfinity, -2f, 2f }) { no("helm " + odd, 2, BitConverter.GetBytes(odd)); no("height " + odd, 11, BitConverter.GetBytes(odd)); }
            Check("its height in degrees", 1f, DemoAim.Take(real, out aim) ? aim.Up : 0f);
            Check("too short", false, DemoAim.Take(real.Take(27).ToArray(), out aim)); Check("nothing", false, DemoAim.Take(null, out aim));
        }

        // The seals, worked out here from the file's bytes as DemoFile says, not with its code.
        private static void DemoSeals()
        {
            byte[] file = Demo(3, true, new List<DemoRecord>(), new JObject { { "player", "Ana" } }, new byte[] { 1, 2, 3 });
            var good = new MemoryStream(); var tape = new DemoTape(() => good, () => long.MaxValue, new JObject { { "player", "Ana" } }, new byte[] { 1, 2, 3 }, Deflated);
            Check("no block, no seal", true, tape.Seal == null);
            for (uint i = 0; i < 3; i++) tape.Put(OneBlock(i));
            tape.Finish(5000); file = good.ToArray();
            Func<byte[], string> hash = data => BitConverter.ToString(System.Security.Cryptography.SHA256.Create().ComputeHash(data)).Replace("-", "").ToLowerInvariant();
            int at = 8; for (int part = 0; part < 2; part++) at += 8 + BitConverter.ToInt32(file, at);
            string seal = hash(file.Take(at).ToArray()), id = seal.Substring(0, 16); int blocks = 0;
            string start = seal; var hashes = new List<string>();
            while (at < file.Length) { int size = 16 + BitConverter.ToInt32(file, at); hashes.Add(hash(file.Skip(at).Take(size).ToArray())); seal = hash(Encoding.ASCII.GetBytes(seal + hashes[blocks])); at += size; blocks++; }
            JObject told = tape.Told(0), rest = tape.Told(2);
            Check("each block's own hash, and the start", string.Join(" ", hashes) + " " + start, string.Join(" ", told["blocks"].Select(each => (string)each)) + " " + (string)told["start"]);
            Check("from what was told before: the rest", "2 3 " + hashes[2] + " " + seal + " True", rest["from"] + " " + rest["n"] + " " + string.Join(" ", rest["blocks"].Select(each => (string)each)) + " " + rest["seal"] + " " + (rest["start"] == null));
            Check("the seal of the whole file", id + " 3 " + seal, told.Value<string>("id") + " " + told.Value<int>("n") + " " + told.Value<string>("seal")); Check("three blocks", 3, blocks);

            // With a call to the lobby when there is one to say, and never left over from the call before.
            var server = new Scripted(); JObject next = null; double clock = 0;
            var session = new LobbySession(server.Post, () => clock) { DemoSeal = () => { JObject now = next; next = null; return now; } };
            JObject answer = null; session.StateReplied = reply => { answer = reply["demoSeals"] as JObject ?? answer; };
            string text = "{\"battle\":\"b1\",\"seals\":[" + string.Join(",", Enumerable.Range(0, 200).Select(i => "{\"name\":\"" + i + "\",\"id\":\"0123456789abcdef\",\"n\":2,\"seal\":\"" + seal + "\"}")) + "]}";
            session.Join("http://lobby:1", "lobby:1", new JObject(), e => { });
            server.Answer(0, 200, "{\"ok\":true,\"token\":\"t\",\"name\":\"A\"}");
            next = told; session.Tick();
            Check("the lobby is told the seal", seal, (string)server.Calls[1].Body["demo"]["seal"]);
            server.Answer(1, 200, "{\"ok\":true,\"phase\":\"active\",\"demoSeals\":" + new JObject { { "text", text }, { "signature", new string('s', 512) }, { "key", new string('k', 512) }, { "more", 1 } } + "}");
            Check("everyone's come back whole", text + " 512 512 3", answer == null ? null : (string)answer["text"] + " " + ((string)answer["signature"]).Length + " " + ((string)answer["key"]).Length + " " + answer.Count);
            foreach (string odd in new[] { "[]", "7", "{}", "{\"text\":1,\"signature\":\"\",\"key\":\"\"}", "{\"text\":\"" + new string('x', 70000) + "\",\"signature\":\"\",\"key\":\"\"}", "{\"text\":\"\",\"signature\":\"" + new string('x', 2000) + "\",\"key\":\"\"}" })
                Check("seals of the wrong shape are dropped", true, LobbyShape.Fit(LobbyState.CleanInPlace(JObject.Parse("{\"phase\":\"active\",\"demoSeals\":" + odd + "}")))["demoSeals"] == null
                    && LobbyState.Clean(JObject.Parse("{\"demoSeals\":" + odd + "}"))["demoSeals"] == null);
            clock = 10; session.Tick(); Check("nothing to say: nothing said", true, server.Calls[2].Body["demo"] == null);
            server.Answer(2, 200, "{\"ok\":true,\"phase\":\"active\"}"); next = told; session.Act("ready");
            Check("an action carries it too", seal, (string)server.Calls[3].Body["demo"]["seal"]);
            server.Answer(3, 0, null); clock = 20; session.Tick();
            Check("sent again after no answer: without the old one", "ready True", (string)server.Calls[4].Body["action"] + " " + (server.Calls[4].Body["demo"] == null));
        }

        // A server that signs, with a throwaway key: the lobby's own way (server/lobby/demos.cpp).
        private sealed class Signer
        {
            private readonly System.Security.Cryptography.RSA rsa = System.Security.Cryptography.RSA.Create(2048);
            internal string Battle = "b1";
            internal long At = 1;
            internal bool Whole = true;   // told as the whole file, unless the seal itself says
            internal string Key { get { return Convert.ToBase64String(rsa.ExportParameters(false).Modulus); } }
            internal readonly Dictionary<string, JObject> Told = new Dictionary<string, JObject>();
            internal JObject Answer(JObject seal, string name)
            {
                JObject before; JArray marks = Told.TryGetValue(name, out before) && (string)before["id"] == (string)seal["id"] ? (JArray)before["marks"] : new JArray();
                if (marks.Count == 0 || (long)marks.Last[0] < (long)seal["n"]) marks.Add(new JArray(seal["n"], At));
                Told[name] = new JObject { { "name", name }, { "who", 1 }, { "id", seal["id"] }, { "n", seal["n"] }, { "seal", seal["seal"] }, { "at", At }, { "file", 1 }, { "marks", marks } };
                if (Whole || seal["last"] != null) Told[name]["last"] = true;
                return Sign(new JObject { { "battle", Battle }, { "server", "Mine <b>" }, { "map", "santos" }, { "at", 1 }, { "seals", new JArray(Told.Values) } }.ToString(Newtonsoft.Json.Formatting.None));
            }
            internal JObject Sign(string text)
            {
                byte[] signature = rsa.SignData(Encoding.UTF8.GetBytes("NAPromod demo seals 1\n" + text), System.Security.Cryptography.HashAlgorithmName.SHA256, System.Security.Cryptography.RSASignaturePadding.Pkcs1);
                return new JObject { { "text", text }, { "signature", Convert.ToBase64String(signature) }, { "key", Key } };
            }
        }

        private static DemoTape Recording(string path, string player, int blocks)
        {
            var tape = new DemoTape(() => DemoStore.Create(path), () => long.MaxValue, new JObject { { "player", player } }, new byte[] { 1, 2, 3 }, Deflated);
            for (uint i = 0; i < blocks; i++) tape.Put(OneBlock(i * 1000));
            for (int i = 0; i < 500 && (tape.Seal == null || tape.Seal.Value<int>("n") < blocks); i++) System.Threading.Thread.Sleep(5);
            return tape;
        }

        private static DemoProof.Verdict Word(byte[] file, string player = "Ana") { return DemoProof.Read(new MemoryStream(file), player).Is; }

        // The server's signed word on a whole demo, and every way to change the file after it.
        private static void DemoSigned()
        {
            string folder = Path.Combine(Path.GetTempPath(), "promod-signed-" + Guid.NewGuid().ToString("N")), path = Path.Combine(folder, "a.napdemo");
            Directory.CreateDirectory(folder);
            try
            {
                var server = new Signer(); var notary = new DemoNotary(); DemoTape tape = Recording(path, "Ana", 3);
                notary.Begin("b1", tape, path);
                JObject told = notary.Next(0); Check("the first seal at once", "3 b1 True", told.Value<int>("n") + " " + told.Value<string>("generation") + " " + (told["last"] == null));
                Check("not again before its time", true, notary.Next(14) == null); Check("again when nobody answered", 3, notary.Next(15).Value<int>("n"));
                notary.Answer(server.Answer(told, "Ana")); Check("answered: nothing new to say", true, notary.Next(60) == null);
                byte[] end = Encoding.UTF8.GetBytes("{\"outcome\":\"victory\"}"); var last = new DemoBlock(); last.Add(DemoKind.End, 9000, end, end.Length);
                tape.Put(last); notary.Over(); tape.Finish(5000);
                byte[] bare = File.ReadAllBytes(path);
                told = notary.Next(60.1); Check("the battle is left: the last seal at once, with what is new", "3 4 1 True", told["from"] + " " + told["n"] + " " + ((JArray)told["blocks"]).Count + " " + told["last"]); Check("it waits for its answer", 1, notary.Waiting);
                string met = null; notary.Signed = (key, name) => met = key + " " + name;
                notary.Answer(server.Answer(told, "Ana")); Check("the server's key is remembered", DemoProof.Fingerprint(server.Key) + " Mine ‹b›", met); Check("the file is settled", "0 True", notary.Waiting + " " + (notary.Next(100) == null));
                byte[] whole = File.ReadAllBytes(path);
                Check("nothing in it changed but the end", true, whole.Length > bare.Length && whole.Take(bare.Length).SequenceEqual(bare));

                DemoProof proof = DemoProof.Read(new MemoryStream(whole), "Ana");
                Check("a demo signed to its end", DemoProof.Verdict.Sealed, proof.Is); Check("by whom, fit for a label", "Mine ‹b›", proof.Server);
                Check("its key as the server's host sees it", DemoProof.Fingerprint(server.Key), proof.Key); Check("the key's short form", 19, proof.Key.Length);
                DemoReader reader = Opened(whole); reader.ReadSummary();
                Check("its summary is still found", "victory 9000 False", reader.Summary.Value<string>("outcome") + " " + reader.LengthMs + " " + reader.Cut);
                reader.Rewind(); Check("and it plays as before", "3 False", Everything(reader).Count + " " + reader.Cut);

                // One bit anywhere: never "sealed". In the last word's own checksum or length too.
                int passed = 0; for (int i = 0; i < whole.Length; i++) { byte[] bad = (byte[])whole.Clone(); bad[i] ^= (byte)(1 << i % 8); if (Word(bad) == DemoProof.Verdict.Sealed) passed++; }
                Check("one bit changed, at every byte: never passes", 0, passed);
                passed = 0; for (int i = 0; i < whole.Length; i++) if (Word(whole.Take(i).ToArray()) == DemoProof.Verdict.Sealed) passed++;
                Check("cut anywhere: never passes", 0, passed);
                Check("something added at the end", DemoProof.Verdict.Changed, Word(whole.Concat(new byte[] { 0 }).ToArray())); Check("its signed end twice", DemoProof.Verdict.Changed, Word(whole.Concat(whole.Skip(bare.Length)).ToArray()));
                Check("the signed end taken off: not sealed", DemoProof.Verdict.Unsealed, Word(bare)); Check("another player's name asked for", DemoProof.Verdict.Changed, Word(whole, "Bea"));

                // Another demo with this one's signed end; the same battle written anew with it; a seal of the middle at the end.
                Func<byte[], JObject, byte[]> with = delegate(byte[] file, JObject answer)
                {
                    string at = Path.Combine(folder, "with.napdemo"); File.WriteAllBytes(at, file); DemoProof.Append(at, answer, file.Length); return File.ReadAllBytes(at);
                };
                string other = Path.Combine(folder, "b.napdemo"); DemoTape second = Recording(other, "Ana", 5); second.Finish(5000); byte[] forged = File.ReadAllBytes(other);
                Check("another file with this one's signature", DemoProof.Verdict.Changed, Word(forged.Concat(whole.Skip(bare.Length)).ToArray()));
                JObject early = new JObject { { "id", told["id"] }, { "n", 3 }, { "seal", told["seal"] } };
                Check("signed for fewer blocks", DemoProof.Verdict.Changed, Word(with(bare, server.Answer(early, "Ana"))));
                JObject text = server.Answer(second.Seal, "Ana"); text["text"] = ((string)text["text"]).Replace("santos", "recife");
                Check("a signed text changed", DemoProof.Verdict.Changed, Word(with(forged, text)));
                JObject own = new Signer().Answer(second.Seal, "Ana"); JObject mixed = (JObject)own.DeepClone(); mixed["key"] = server.Key;
                Check("a forger's signature under the server's key", DemoProof.Verdict.Changed, Word(with(forged, mixed)));
                Check("a forger's own key signs, and shows as another key", "Sealed True", DemoProof.Read(new MemoryStream(with(forged, own)), "Ana").Is + " " + (DemoProof.Read(new MemoryStream(with(forged, own)), "Ana").Key != proof.Key));
                mixed["key"] = "AAAA"; Check("a key that is none", DemoProof.Verdict.Changed, Word(with(forged, mixed))); mixed["key"] = "no base64!"; Check("nor base64", DemoProof.Verdict.Changed, Word(with(forged, mixed)));

                server.Whole = false; Check("signed up to its end, but not as its end: a demo cut there", DemoProof.Verdict.Unsealed, Word(with(forged, server.Answer(second.Seal, "Ana")))); server.Whole = true;
                // Told of long after it happened, by the file's own clock: the game had the time to change it.
                Func<string, DemoProof.Verdict> timed = delegate(string marks) { JObject body = JObject.Parse((string)server.Answer(second.Seal, "Ana")["text"]); body["seals"].First(each => (string)each["name"] == "Ana")["marks"] = JToken.Parse(marks); return Word(with(forged, server.Sign(body.ToString()))); };
                Check("told as it went on", DemoProof.Verdict.Sealed, timed("[[1,3000],[4,9000],[5,49000]]")); Check("the last part much later", DemoProof.Verdict.Unsealed, timed("[[4,3000],[5,60000]]"));
                Func<string, DemoProof.Verdict> second_ = delegate(string since) { JObject body = JObject.Parse((string)server.Answer(second.Seal, "Ana")["text"]); JToken entry = body["seals"].First(each => (string)each["name"] == "Ana"); entry["since"] = JToken.Parse(since); entry["marks"] = JToken.Parse("[[5,70000]]"); return Word(with(forged, server.Sign(body.ToString()))); };
                Check("a second file, begun after the first", DemoProof.Verdict.Sealed, second_("65000")); Check("one of the same minutes as the first", DemoProof.Verdict.Unsealed, second_("90000")); Check("since nonsense", DemoProof.Verdict.Unsealed, second_("\"x\""));
                foreach (string odd in new[] { "[]", "{}", "null", "[[5]]", "[[4,1]]", "[[6,1]]", "[[5,1],[5,1]]", "[[3,1],[2,1],[5,1]]", "[[5,-1]]", "[[5,9e30]]", "[[5,\"1\"]]", "[5,1]", "[[0,1],[5,1]]", "[[5,1],[-4,1]]" })
                    Check("times that make no sense: " + odd, DemoProof.Verdict.Unsealed, timed(odd));

                // What a broken or hostile server may answer: the demo stays as it was recorded.
                foreach (string what in new[] { "unsigned", "signed wrong", "another file's", "no JSON" })
                {
                    string at = Path.Combine(folder, what + ".napdemo"); DemoTape each = Recording(at, "Ana", 2); var alone = new DemoNotary(); alone.Begin("b1", each, at); each.Finish(5000); alone.Over();
                    byte[] before = File.ReadAllBytes(at); JObject seal = alone.Next(0), answer = server.Answer(what == "another file's" ? told : seal, "Ana");
                    if (what == "unsigned") answer["signature"] = ""; if (what == "signed wrong") answer["text"] += " "; if (what == "no JSON") answer = server.Sign("]");
                    alone.Answer(answer); Check("an answer " + what + ": the file is left alone", "0 True", alone.Waiting + " " + File.ReadAllBytes(at).SequenceEqual(before));
                }
                // The file moved to "kept", deleted or replaced before the answer came.
                Check("a file that is gone", false, DemoProof.Append(Path.Combine(folder, "none.napdemo"), text, 5)); Check("is not made", false, File.Exists(Path.Combine(folder, "none.napdemo")));
                Check("another file in its place", false, DemoProof.Append(other, text, 5));

                // The list says so, for the kept ones, and whose key it knows.
                var store = new DemoStore(Path.Combine(folder, "demos")); Check("a key never met", null, store.ServerOf(proof.Key)); store.Met(proof.Key, "Old name"); store.Met(proof.Key, "EU 1\n<b>"); store.Met("0000-0000-0000-0000", null);
                Check("a server's newest name", "EU 1 ‹b›", store.ServerOf(proof.Key)); Check("one with no name", "", store.ServerOf("0000-0000-0000-0000")); Check("no key", null, store.ServerOf(null));
                File.WriteAllBytes(Path.Combine(folder, "own key"), with(forged, own)); Directory.CreateDirectory(store.KeptFolder);
                File.WriteAllBytes(Path.Combine(store.KeptFolder, "good.napdemo"), whole); byte[] hurt = (byte[])whole.Clone(); hurt[bare.Length / 2] ^= 1; File.WriteAllBytes(Path.Combine(store.KeptFolder, "bad.napdemo"), hurt);
                File.WriteAllBytes(Path.Combine(store.KeptFolder, "none.napdemo"), bare); File.WriteAllBytes(Path.Combine(store.Folder, "own.napdemo"), whole); File.Copy(Path.Combine(folder, "own key"), Path.Combine(store.KeptFolder, "forger.napdemo"));
                var shelf = new DemoShelf(store, Inflated); shelf.Look(); for (int i = 0; i < 500 && shelf.Reading; i++) System.Threading.Thread.Sleep(10);
                Check("the list tells them apart", "bad Changed , forger Sealed , good Sealed EU 1 ‹b›, none Unsealed , own ", string.Join(", ", shelf.Entries.OrderBy(e => e.Path.EndsWith("own.napdemo") ? 1 : 0).ThenBy(e => e.Path).Select(e => Path.GetFileNameWithoutExtension(e.Path) + " " + (e.Proof == null ? "" : e.Proof.Is + " " + e.Met))));
            }
            finally { Directory.Delete(folder, true); }

            // The lobby's own answer (server/lobby, a throwaway key): what the game and demo_check.py must both accept.
            JObject real = JObject.Parse(File.ReadAllText(Path.Combine(Environment.GetEnvironmentVariable("PROMOD_LOADER_SOURCES"), "../../server/tests/demo_signed_answer.json")));
            Check("a real lobby's signature", true, DemoProof.Right(real)); Check("its key's short form", (string)real["fingerprint"], DemoProof.Fingerprint((string)real["key"]));
            Check("its seal for a file", 3L, (long)DemoProof.Entry(real, "aaaaaaaaaaaaaaaa")["n"]);
            real["text"] = ((string)real["text"]).Replace("\"n\":3", "\"n\":4"); Check("changed: refused", false, DemoProof.Right(real));
        }

        // Who is told what, when battles follow each other.
        private static void DemoNotaries()
        {
            string folder = Path.Combine(Path.GetTempPath(), "promod-notary-" + Guid.NewGuid().ToString("N")); Directory.CreateDirectory(folder);
            try
            {
                Func<string, int, DemoTape> tape = (name, blocks) => Recording(Path.Combine(folder, name), "Ana", blocks); Func<string, string> at = name => Path.Combine(folder, name);
                var server = new Signer(); var notary = new DemoNotary(); DemoTape one = tape("1", 2), two = tape("2", 1);
                notary.Begin("b1", one, at("1")); notary.Answer(server.Answer(notary.Next(0), "Ana"));
                // Left and entered again: the old file's last seal goes before the new file's first.
                one.Put(OneBlock(5000)); one.Finish(5000); notary.Over(); notary.Begin("b1", two, at("2"));
                JObject said = notary.Next(1); Check("the old file first", one.Seal.Value<string>("id"), said.Value<string>("id")); Check("the new one waits", true, notary.Next(2) == null);
                notary.Answer(server.Answer(said, "Ana")); Check("then the new one", two.Seal.Value<string>("id"), notary.Next(2).Value<string>("id")); Check("the old one has its word", DemoProof.Verdict.Sealed, Word(File.ReadAllBytes(at("1"))));
                // A server that never answers, or takes no more of it: given up, a minute later at most.
                two.Finish(5000); notary.Over(); int asked = 0; double now = 10; for (; notary.Waiting > 0 && asked < 100; now += .5) if (notary.Next(now) != null) asked++;
                Check("given up after a minute", "20 True", asked + " " + (now < 80)); Check("nothing left to say", true, notary.Next(200) == null);
                // The server started anew in the battle and knows nothing: told all over again. An answer that was lost: from where the server is.
                DemoTape lost = tape("lost", 4); var again = new DemoNotary(); again.Begin("b1", lost, at("lost")); var fresh = new Signer(); JObject first = again.Next(0); again.Answer(fresh.Answer(first, "Ana")); lost.Put(OneBlock(7000)); for (int i = 0; i < 500 && lost.Seal.Value<int>("n") < 5; i++) System.Threading.Thread.Sleep(5);
                string froms = ""; for (double t = 20; t < 100; t += 15) froms += again.Next(t)["from"]; Check("from the start again after three calls", "444000", froms);
                again.Answer(fresh.Answer(lost.Seal, "Ana")); lost.Put(OneBlock(8000)); for (int i = 0; i < 500 && lost.Seal.Value<int>("n") < 6; i++) System.Threading.Thread.Sleep(5); Check("then from where it is", "5 6", again.Next(200)["from"] + " " + lost.Seal["n"]); lost.Finish(5000);
                // More blocks than one call takes, as after a long time without the server: in parts, one after the other.
                DemoTape many = tape("many", 700); var parts = new DemoNotary(); parts.Begin("b1", many, at("many")); many.Finish(5000); parts.Over(); string all = ""; JObject part;
                while (all.Length < 100 && (part = parts.Next(0)) != null) { all += part["from"] + "-" + part["n"] + part["last"] + " "; parts.Answer(fresh.Answer(part, "Ana")); }
                Check("a long list goes in parts", "0-256 256-512 512-700True ", all); Check("and the file has its word", true, File.ReadAllBytes(at("many")).Length > many.Length);
                // Another round: the server has forgotten the last one's.
                DemoTape three = tape("3", 1), four = tape("4", 1); notary.Begin("b2", three, at("3")); three.Finish(5000); notary.Over(); notary.Begin("b3", four, at("4"));
                Check("only this round's", "b3 1", notary.Next(300).Value<string>("generation") + " " + notary.Waiting); four.Finish(5000);
                // A recording that broke, or a battle with no name: never said.
                var broken = new DemoTape(delegate { throw new IOException(); }, () => long.MaxValue, new JObject(), null, Deflated); broken.Finish(5000); notary.Begin("b4", broken, at("5")); notary.Over();
                Check("a broken one is dropped", "True 0", (notary.Next(400) == null) + " " + notary.Waiting); notary.Begin(null, four, at("4")); Check("no battle, no seal", 0, notary.Waiting); notary.Answer(new JObject());
            }
            finally { Directory.Delete(folder, true); }
        }

        // Small on the disk and gigabytes in the memory, all due at once.
        private static void DemoHeavy()
        {
            var one = new DemoBlock(); for (int i = 0; i < 16; i++) one.Add(DemoKind.Received, 0, new byte[65000], 65000); byte[] packed = Deflated(one.Data, one.Count);
            var little = new DemoBlock(); for (int i = 0; i < 140000; i++) little.Add(DemoKind.Received, 0, null, 0); byte[] tiny = Deflated(little.Data, little.Count);
            foreach (bool large in new[] { true, false })
            {
                var file = new MemoryStream(); DemoBlock block = large ? one : little;
                using (var writer = new DemoWriter(file, new JObject(), null, (data, count) => large ? packed : tiny)) for (int i = 0; i < 600; i++) writer.Write(block);
                double now = 0; var feed = new DemoFeed(Opened(file.ToArray()), () => now); long before = GC.GetTotalMemory(true);
                feed.Frame(); Check("read to its limit", true, feed.Read(250, record => true)); Check("too much for a battle", "True False", feed.TooMuch + " " + feed.More);
                Check("and not much more than that in memory", true, GC.GetTotalMemory(true) - before < 200L * 1024 * 1024);
                DemoRecord due; int got = 0; while (feed.Due(0, out due)) got++; Check("what was read still plays, then it is over", "True True", (got > 0) + " " + feed.Ended);
            }
            // A frame takes its time and no more; the rest comes in the next ones, in order and whole.
            var written = new List<DemoRecord>(); double clock = 0; var slow = new DemoFeed(Opened(Demo(6, true, written)), () => clock += 5); var read = new List<DemoRecord>(); int frames = 0;
            while (!slow.Ended && frames++ < 1000) { slow.Frame(); slow.Read(1e9, record => true); DemoRecord due; while (!slow.Late && slow.Due(1e9, out due)) read.Add(due); }
            Check("every record once, in order", true, Alike(written, read, 600)); Check("over many frames", true, frames > 20 && !slow.TooMuch);
            // A real battle's pace never comes near the limit: 600 KB a second, a quarter second ahead.
            var real = new MemoryStream(); using (var writer = new DemoWriter(real, new JObject(), null, Deflated)) for (uint s = 0; s < 120; s++) { var block = new DemoBlock(); for (uint i = 0; i < 20; i++) block.Add(DemoKind.Received, s * 1000 + i * 50, new byte[30000], 30000); writer.Write(block); }
            var paced = new DemoFeed(Opened(real.ToArray()), () => 0); int played = 0; for (double ms = 0; ms < 121000; ms += 16) { DemoRecord due; paced.Frame(); paced.Read(ms + 250, record => true); while (paced.Due(ms, out due)) played++; }
            Check("a heavy but real battle plays whole", "2400 False True", played + " " + paced.TooMuch + " " + paced.Ended);
        }

        private static void DemoDisk()
        {
            var good = new MemoryStream();
            var tape = new DemoTape(() => good, () => long.MaxValue, new JObject(), null, Deflated);
            for (uint i = 0; i < 40; i++) tape.Put(OneBlock(i));
            Check("a tape ends when told", true, tape.Finish(5000)); Check("without a fault", false, tape.Failed);
            using (DemoReader reader = Opened(good.ToArray()))
            {
                DemoRecord record; uint count = 0; bool order = true;
                while (reader.Next(out record)) order &= record.Ms == count++;
                Check("every block, in order", "40 True", count + " " + order);
            }
            var turned = new MemoryStream(); var pair = new DemoTape(() => turned, () => long.MaxValue, new JObject(), null, Deflated);
            var used = new HashSet<DemoBlock>();
            for (uint i = 0; i < 30; i++)
            {
                DemoBlock block = pair.Fresh(); used.Add(block); block.Add(DemoKind.Received, i, new byte[] { 1, 1, (byte)i }, 3); pair.Put(block); System.Threading.Thread.Sleep(5);
            }
            pair.Finish(5000); Check("blocks are used again", true, used.Count < 15);
            using (DemoReader reader = Opened(turned.ToArray()))
            {
                DemoRecord record; uint count = 0; bool right = true;
                while (reader.Next(out record)) { right &= record.Ms == count && record.Data.Length == 3 && record.Data[2] == count; count++; }
                Check("each with its own records only", "30 True", count + " " + right);
            }
            var failures = new Dictionary<string, Func<DemoTape>>
            {
                { "the folder can't be written", () => new DemoTape(delegate { throw new UnauthorizedAccessException(); }, () => long.MaxValue, new JObject(), null, Deflated) },
                { "the disk stops in the middle", () => new DemoTape(() => new Failing { Writes = 9 }, () => long.MaxValue, new JObject(), null, Deflated) },
                { "no way to know the space", () => new DemoTape(() => new MemoryStream(), delegate { throw new IOException(); }, new JObject(), null, Deflated) },
            };
            foreach (var failure in failures)
            {
                DemoTape broken = failure.Value();
                for (uint i = 0; i < 40; i++) broken.Put(OneBlock(i));   // the battle goes on
                Check(failure.Key + ": over", true, broken.Finish(5000)); Check(failure.Key + ": said so", true, broken.Failed);
            }
            int asked = 0; var filling = new MemoryStream();
            var full = new DemoTape(() => filling, () => ++asked > 5 ? DemoStore.SpareBytes - 1 : DemoStore.SpareBytes, new JObject(), null, Deflated);
            for (uint i = 0; i < 40; i++) full.Put(OneBlock(i));
            Check("a disk nearly full: stops", "True True", full.Finish(5000) + " " + full.Failed);
            using (DemoReader reader = Opened(filling.ToArray())) { DemoRecord record; int count = 0; while (reader.Next(out record)) count++; Check("what was written still plays", 4, count); }
            Check("the space of a disk is known", true, DemoTape.Free(Path.GetTempPath()) > 0 && DemoTape.Free(Path.GetTempPath()) < long.MaxValue);
        }
    }
}
