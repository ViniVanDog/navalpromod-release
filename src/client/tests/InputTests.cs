using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Net;
using System.Net.Sockets;
using System.Text;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // Client input checks: server keys, Steam tickets, arena packs, answer
    // sizes, master listings and URLs, installer checks, server text and logs.
    internal static partial class Program
    {
        // As the battle server reads them (decode_aim_report; its own test
        // packs the same numbers).
        private static void Eyesights()
        {
            // An honest captain at 25 pictures a second: the camera swings, the picture with it.
            Eyesight eyes = new Eyesight();
            int frame = 0; float now = 0f; bool ever = false;
            for (; frame < 500; frame++, now += .04f)
            {
                float x = (float)System.Math.Sin(now * 5), z = (float)System.Math.Cos(now * 5);
                eyes.Looked(frame, now, x, -.1f, z, false);
                ever |= eyes.Unseen(now);
                eyes.Drawn(frame, now + .01f, x, -.1f, z, x, -.1f, z);
            }
            Check("eyesight: a camera swung about is seen", false, ever);
            // On its way to another view the picture lags; but not for ever.
            for (int end = frame + 50; frame < end; frame++, now += .04f) { eyes.Looked(frame, now, 0, 0, 1, true); ever |= eyes.Unseen(now); eyes.Drawn(frame, now, 1, 0, 1, 0, 0, 1); }
            Check("eyesight: changing views is seen", false, ever);
            for (int end = frame + 75; frame < end; frame++, now += .04f) { eyes.Looked(frame, now, 0, 0, 1, true); eyes.Drawn(frame, now, 1, 0, 1, 0, 0, 1); }
            Check("eyesight: a change of views that never ends is not", true, eyes.Unseen(now));
            // The guns turned to one look and the picture drawn of another, one frame in ten.
            eyes = new Eyesight(); int told = 0;
            for (frame = 0, now = 0f; frame < 500; frame++, now += .04f)
            {
                bool swap = frame % 10 == 0; float x = swap ? .3f : 0f;
                eyes.Looked(frame, now, x, 0, 1, false);
                if (eyes.Unseen(now)) told++;
                eyes.Drawn(frame, now, 0, 0, 1, 0, 0, 1);
            }
            Check("eyesight: a camera swapped back before the picture", 499, told);
            // The same with the camera left there and only the picture drawn elsewhere.
            eyes = new Eyesight(); eyes.Looked(1, 0f, .3f, 0, 1, false); eyes.Drawn(1, 0f, 0, 0, 1, .3f, 0, 1);
            Check("eyesight: a picture of something else", true, eyes.Unseen(.02f));
            // No picture at all; in another view nothing is asked.
            eyes = new Eyesight();
            for (frame = 0, now = 0f; frame < 30; frame++, now += .04f) eyes.Looked(frame, now, 0, 0, 1, false);
            Check("eyesight: no picture for a second", true, eyes.Unseen(now));
            eyes.Elsewhere();
            Check("eyesight: another view", false, eyes.Unseen(now));
            eyes.Looked(frame, now, 0, 0, 1, false);
            Check("eyesight: and back", false, eyes.Unseen(now));
            eyes.Drawn(frame, now, float.NaN, 0, 1, 0, 0, 1);
            Check("eyesight: a picture that is no direction", true, eyes.Unseen(now));
        }

        private static void AimReports()
        {
            Check("aim report: right side, not aiming", (byte)0x90, AimReport.Flags(false, 1));
            Check("aim report: mortars, aiming", (byte)0xC1, AimReport.Flags(true, 4));
            Check("aim report: no such side, the stock flag alone", (byte)1, AimReport.Flags(true, 5));
            Check("aim report: 30 degrees", (short)5333, AimReport.Angle(30f / 90f));
            Check("aim report: 180 degrees back", (short)-32000, AimReport.Angle(-2f));
            Check("aim report: past the end", (short)32767, AimReport.Angle(9f));
            Check("aim report: not a number", (short)0, AimReport.Angle(float.NaN));
            Check("aim report: a height", (short)-540, AimReport.Degrees(-1.5f));
            Check("aim report: straight up", (short)32400, AimReport.Degrees(90f));
            Check("aim report: a direction, the short way round", (short)-16200, AimReport.Direction(270f));
            Check("aim report: no direction", (short)0, AimReport.Direction(float.PositiveInfinity));
            Check("aim report: the camera's height", (ushort)912, AimReport.Centimetres(9.12f));
            Check("aim report: under water", (ushort)0, AimReport.Centimetres(-3f));
            Check("aim report: far up", (ushort)65535, AimReport.Centimetres(1e9f));
        }

        private static void InputChecks()
        {
            ServerKeys();
            AimReports();
            Eyesights();
            SteamTickets();
            ArenaPackNames();
            AnswerLimits();
            MasterListings();
            HttpsMasters();
            InstallerRecheck();
            ServerTextEscaped();
            ArenaScaleAndTickets();
            StaleReleases();
            LogLimits();
            JsonDepth();
            ReleaseRedirects();
            OfficialMark();
            ListedNames();
        }

        // A name a master listed is asked for /promod/info only when every
        // address it resolves to is public.
        private static void ListedNames()
        {
            Func<string, IPAddress> ip = IPAddress.Parse;
            Check("listed name: one public address", true, Rules.ListedReachable(new[] { ip("203.0.113.9") }));
            Check("listed name: public IPv4 and IPv6", true, Rules.ListedReachable(new[] { ip("198.51.100.7"), ip("2001:db8::1") }));
            Check("listed name: no address", false, Rules.ListedReachable(new IPAddress[0]));
            Check("listed name: not resolved", false, Rules.ListedReachable(null));
            Check("listed name: a home network address", false, Rules.ListedReachable(new[] { ip("192.168.1.1") }));
            Check("listed name: loopback", false, Rules.ListedReachable(new[] { ip("127.0.0.1") }));
            Check("listed name: a private address among public ones", false,
                  Rules.ListedReachable(new[] { ip("203.0.113.9"), ip("10.0.0.1") }));
            Check("listed name: IPv6 loopback", false, Rules.ListedReachable(new[] { ip("::1") }));
            Check("listed name: IPv6 link-local", false, Rules.ListedReachable(new[] { ip("fe80::1") }));
            Check("listed name: IPv4 mapped private", false, Rules.ListedReachable(new[] { ip("::ffff:192.168.0.10") }));
            Check("a name is a name", true, Rules.IsName("http://lobby.example.net:27960"));
            Check("an https name is a name", true, Rules.IsName("https://lobby.example.net:27961"));
            Check("an IPv4 address is not a name", false, Rules.IsName("http://203.0.113.9:27960"));
            Check("an IPv6 address is not a name", false, Rules.IsName("http://[2001:db8::1]:27960"));
            Check("not a URL is not a name", false, Rules.IsName("lobby.example.net"));
        }

        // Each server gets HMAC-SHA256(profile key, "NAPromod server key 1\n" + host + ":" + port).
        private static void ServerKeys()
        {
            const string raw = "ExistingRandomKey_0123456789abcdef";
            // Expected values computed independently with Python's hmac module:
            // hmac.new(raw, b"NAPromod server key 1\n" + b"example.net:27960", sha256).hexdigest()
            Check("derivation vector (example.net:27960)", "936334ef33f084864ce64262aaa35a40fb1ca9a3cf9055cdf5bd9669262d38b6",
                  Rules.ServerKey(raw, "example.net", 27960));
            Check("derivation vector (another port)", "53cb1a6fbdf55a8b52ad000f9ea59865d0e95ad1b33edb523b45c6a548cb7dbb",
                  Rules.ServerKey(raw, "example.net", 27961));
            Check("derivation vector (IPv4 address)", "9ac09aef8bb60f9125731db946443cc6f48f2706929382820f97a2a7288514c3",
                  Rules.JoinKey(raw, "203.0.113.5", 27960));
            Check("derivation vector (IPv6, bracketed)", "65d50d2492a466a4f1480b1139a72d23162ea9bc1fad525894c81a8663f4bfa6",
                  Rules.JoinKey(raw, "[2001:db8::1]:27960", 27960));
            // The lobby's own vector: both sides agree.
            Check("the lobby's vector (Promod.Example.org:27960)", "85eb1ebb37c748ded3fd5f26ab8e9dbd80cfcdeef2e649c6d6fd462b914bafa4",
                  Rules.ServerKey("abcdefghijklmnop0123", "Promod.Example.org", 27960));
            Check("the host as dialled, case folded, http:// and slash ignored", Rules.ServerKey(raw, "example.net", 27960),
                  Rules.JoinKey(raw, " http://Example.NET:27960/ ", 1));
            Check("the default port when none is typed", Rules.ServerKey(raw, "example.net", 27960), Rules.JoinKey(raw, "example.net", 27960));
            Check("different hosts give different keys", false,
                  Rules.JoinKey(raw, "a.example.net:27960", 27960) == Rules.JoinKey(raw, "b.example.net:27960", 27960));
            Check("different ports give different keys", false,
                  Rules.JoinKey(raw, "example.net:27960", 1) == Rules.JoinKey(raw, "example.net:27961", 1));
            Check("another profile key gives another server key", false,
                  Rules.JoinKey(raw, "example.net", 27960) == Rules.JoinKey(raw + "x", "example.net", 27960));
            Check("not a server address: no key", null, Rules.JoinKey(raw, "example.net/x", 27960));
            string key = Rules.JoinKey(raw, "example.net:27960", 27960);
            JObject body = LobbySession.JoinBody("Ana", 0, key, new JObject(), "pw", null, null);
            string wire = body.ToString(Newtonsoft.Json.Formatting.None);
            Check("the raw key never appears in the join body", false, wire.Contains(raw));
            Check("the join body's key is 64 lower-case hex (the lobby's key_valid)", true,
                  body.Value<string>("key").Length == 64 && ArenaPack.ValidSha(body.Value<string>("key")));
            Check("protocol 5 (the lobby refuses 4: 0.1.2)", 5, body.Value<int>("protocol"));
            Check("a 0.1.2 server is older", "older Promod server", Version.Incompatible(new JObject { ["protocol"] = 4 }, null));
            Check("a protocol 2 server is older", "older Promod server", Version.Incompatible(new JObject { ["protocol"] = 2 }, null));

            string folder = Path.Combine(Path.GetTempPath(), "promod-identity-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(folder);
            string before = Log.Folder;
            Log.Folder = folder;
            try
            {
                Profile profile = Profile.Load();
                string first = profile.Key;
                Check("a new profile's key is random, 32 safe characters", 32, first.Length);
                // A new identity is asked for in the file alone: no "key" line.
                string saved = Path.Combine(folder, "profile.json");
                JObject without = JObject.Parse(File.ReadAllText(saved));
                without.Remove("key");
                File.WriteAllText(saved, without.ToString());
                string second = Profile.Load().Key;
                Check("deleting the key line gives a new key", false, second == first);
                Check("which is saved", second, Profile.Load().Key);
                Profile demos = Profile.Load(); Check("demos: recorded, 50 and 1 GB, unless changed", "True 50 1024", demos.DemoRecord + " " + demos.DemoMost + " " + demos.DemoMegabytes);
                demos.DemoRecord = false; demos.DemoMost = 0; demos.DemoMegabytes = 300; demos.Save(); demos = Profile.Load();
                Check("demos: the player's own", "False 0 300", demos.DemoRecord + " " + demos.DemoMost + " " + demos.DemoMegabytes);
                foreach (string typed in new[] { "-5", "\"many\"", "1.5", "99999999999", "null", "[]" })
                {
                    File.WriteAllText(saved, File.ReadAllText(saved).Replace("\"most\": 0", "\"most\": " + typed));
                    Check("demos: no such limit: " + typed, "50 " + second, Profile.Load().DemoMost + " " + Profile.Load().Key); demos.Save();
                }
            }
            finally
            {
                Log.Folder = before;
                Directory.Delete(folder, true);
            }
        }

        // A Steam ticket only for a server whose /promod/info says verifiedSteam: true; cancelled within 5 s.
        private static void SteamTickets()
        {
            Check("no info (Direct connect not answered): no ticket", false, Rules.WantsSteamTicket(null));
            Check("a server that does not verify Steam: no ticket", false,
                  Rules.WantsSteamTicket(ServerInfo.Clean(JObject.Parse("{\"verifiedSteam\": false}"))));
            Check("a server that says nothing about Steam: no ticket", false,
                  Rules.WantsSteamTicket(ServerInfo.Clean(JObject.Parse("{\"name\": \"x\"}"))));
            Check("verifiedSteam as a number or text is not true", false,
                  Rules.WantsSteamTicket(ServerInfo.Clean(JObject.Parse("{\"verifiedSteam\": 1}")))
                  || Rules.WantsSteamTicket(JObject.Parse("{\"verifiedSteam\": \"true\"}")));
            Check("a server that verifies Steam: a ticket", true,
                  Rules.WantsSteamTicket(ServerInfo.Clean(JObject.Parse("{\"verifiedSteam\": true}"))));
            Check("the ticket lives on just after the join leaves", false, Rules.TicketExpired(10, 14.9));
            Check("cancelled 5 s after the join left", true, Rules.TicketExpired(10, 15));
        }

        // An arena pack name is exactly 64 lower-case hex digits.
        private static void ArenaPackNames()
        {
            string valid = ArenaPack.Sha256(Encoding.UTF8.GetBytes("pack"));
            string[] refused =
            {
                @"..\..\x", "../../x", "../" + valid.Substring(3), @"C:\Windows\x", "/etc/passwd", @"\\host\share\x",
                "//host/share/x", valid.ToUpperInvariant(), valid.Substring(1), valid + "0", "abc", valid.Substring(1) + "g",
                valid.Substring(0, 63) + "\0",
            };
            foreach (string name in refused)
                Check("arena pack name refused: " + name.Replace("\0", "\\0"), null, LobbySession.ArenaPackName(new JValue(name)));
            Check("a valid sha256 is kept", valid, LobbySession.ArenaPackName(new JValue(valid)));
            Check("no pack named: none", null, LobbySession.ArenaPackName(null));
            Check("a pack name that isn't text: none", null, LobbySession.ArenaPackName(new JValue(5)));

            // The join answer as the session reads it.
            var server = new Scripted();
            var session = new LobbySession(server.Post, () => 0);
            session.Join("http://lobby:1", "lobby:1", new JObject(), e => { });
            server.Answer(0, 200, "{\"ok\":true,\"token\":\"t\",\"name\":\"A\",\"arenaPack\":\"..\\\\..\\\\x\"}");
            Check("a join naming ..\\..\\x: played without a pack", null, session.ArenaSha);

            string root = Path.Combine(Path.GetTempPath(), "promod-h7-" + Guid.NewGuid().ToString("N"));
            string folder = Path.Combine(root, "cache");
            Directory.CreateDirectory(folder);
            string outside = Path.Combine(root, "outside.zip");
            File.WriteAllText(outside, "keep me");
            try
            {
                var fetched = new List<string>();
                var cache = new ArenaCache(folder, (url, max, done) => { fetched.Add(url); done(null, "HTTP 404"); }, d => null, () => 0);
                Check("cache path of a traversal name: none", null, cache.PathOf("../outside"));
                Check("cache path of an absolute name: none", null, cache.PathOf(outside.Substring(0, outside.Length - 4)));
                Check("cache path of a UNC name: none", null, cache.PathOf(@"\\host\share\x"));
                Check("cache path of an upper-case sha: none", null, cache.PathOf(valid.ToUpperInvariant()));
                string path = cache.PathOf(valid);
                Check("a valid sha's path is inside the cache folder", Path.Combine(Path.GetFullPath(folder), valid + ".zip"), path);
                foreach (string name in new[] { "../outside", @"..\outside", outside.Substring(0, outside.Length - 4), @"\\host\share\x" })
                    Check("the cache refuses " + name, false, cache.Ready("http://a:1", name));
                Check("a refused name is shown", "Arena pack refused: its name is not a sha256.", cache.Failure);
                Check("a refused name is never fetched", 0, fetched.Count);
                Check("the file outside the cache is untouched", "keep me", File.ReadAllText(outside));
            }
            finally { Directory.Delete(root, true); }
        }

        // Answers, downloads, zip entries, lobby states and kept loadouts are bounded.
        private static void AnswerLimits()
        {
            BodyBuffer body = new BodyBuffer(10);
            Check("a body within the limit is kept", true, body.Add(new byte[6]) && body.Add(new byte[4]) && body.ToArray().Length == 10);
            Check("one byte more is refused", false, body.Add(new byte[1]));
            Check("a refused body is not kept", true, body.Over && body.ToArray() == null);
            Check("a Content-Length over the limit is refused up front", true, BodyBuffer.DeclaredTooLong(" 1048577", Limits.MaxJson));
            Check("a Content-Length at the limit is not", false, BodyBuffer.DeclaredTooLong("1048576", Limits.MaxJson));
            Check("no or odd Content-Length: read and counted", false,
                  BodyBuffer.DeclaredTooLong(null, 10) || BodyBuffer.DeclaredTooLong("-5", 10) || BodyBuffer.DeclaredTooLong("lots", 10));
            Check("JSON answers stop at 1 MB", 1024L * 1024, Limits.MaxJson);
            Check("arena download held to the advertised size", 5000L, Limits.ArenaDownload(5000));
            Check("arena download without an advertised size: 64 MB", 64L * 1024 * 1024, Limits.ArenaDownload(0));
            Check("arena download never past 64 MB", 64L * 1024 * 1024, Limits.ArenaDownload(long.MaxValue));

            // The cache passes the limit to the download (FakeServer refuses past it).
            string folder = Path.Combine(Path.GetTempPath(), "promod-m9-" + Guid.NewGuid().ToString("N"));
            try
            {
                byte[] pack = new byte[2000];
                string sha = ArenaPack.Sha256(pack);
                var server = new FakeServer { [sha] = pack };
                var cache = new ArenaCache(folder, server.Fetch, d => null, () => 0);
                Check("a pack larger than the server advertised is refused", false, cache.Ready("http://a:1", sha, 1000));
                Check("the advertised size is the download's limit", 1000L, server.Limits[0]);
                Check("the refusal is shown", true, cache.Failure != null && cache.Failure.Contains("larger than 1000"));
                cache = new ArenaCache(folder, server.Fetch, d => null, () => 0);
                Check("within the advertised size: fetched", true, cache.Ready("http://a:1", sha, 2000));
            }
            finally { if (Directory.Exists(folder)) Directory.Delete(folder, true); }

            Check("a zip entry of a full canvas is allowed", null, ArenaPack.EntryRefused("pieces/0.alpha", 8192L * 8192, 100000, 0));
            Check("a zip entry larger than any canvas is refused", true,
                  ArenaPack.EntryRefused("pieces/0.alpha", 8192L * 8192 + 1, 100000000, 0) != null);
            Check("entries past the total are refused", true,
                  ArenaPack.EntryRefused("pieces/9.alpha", 8L * 1024 * 1024, 8L * 1024 * 1024, 64L * 1024 * 1024) != null);
            Check("an entry claiming more than deflate can give is refused", true,
                  ArenaPack.EntryRefused("pieces/1.alpha", 60L * 1024 * 1024, 1000, 0) != null);
            Check("negative sizes are refused", true, ArenaPack.EntryRefused("m", -1, 5, 0) != null);
            using (CappedBuffer capped = new CappedBuffer(4))
            {
                capped.Write(new byte[4], 0, 4);
                bool threw = false;
                try { capped.WriteByte(1); } catch (InvalidDataException) { threw = true; }
                Check("an entry inflating past its declared size stops", true, threw);
            }

            // Lobby states: lists cut as they arrive, through the session.
            JObject huge = new JObject
            {
                ["phase"] = "waiting",
                ["slots"] = new JArray(Enumerable.Range(0, 5000).Select(i => (object)new JObject { ["slot"] = i, ["name"] = "n" })),
                ["teams"] = new JArray(Enumerable.Range(0, 50).Select(i => (object)new JObject { ["team"] = i })),
                ["shipChoices"] = new JArray(Enumerable.Range(0, 20000).Select(i => (object)new JObject { ["preset"] = "p" + i })),
                ["draft"] = new JObject { ["teams"] = new JArray(1, 2, 3, 4), ["banOptions"] = new JArray(Enumerable.Range(0, 9000).Select(i => (object)("h" + i))) },
                ["motd"] = new string('x', 100000),
            };
            JToken deep = new JValue(1);
            for (int i = 0; i < 200; i++) deep = new JArray(deep);
            huge["deep"] = deep;
            JObject inPlace = (JObject)huge.DeepClone();
            JObject cut = LobbyState.CleanInPlace(inPlace);
            JObject clean = LobbyState.Clean(huge);
            Check("lobby state cut in place: the same cuts as a copy", true, JToken.DeepEquals(clean, cut));
            Check("lobby state cut in place: no copy made", true, ReferenceEquals(inPlace, cut));
            JObject real = JObject.Parse("{\"slots\":[{\"slot\":0,\"name\":\"Ana\",\"career\":{\"xp\":5}}],\"teams\":[{\"team\":0},{\"team\":1}],\"draft\":{\"teams\":[1,2]}}");
            Check("a real-sized state cut in place is unchanged", true, JToken.DeepEquals(LobbyState.Clean(real), LobbyState.CleanInPlace((JObject)real.DeepClone())));
            Check("cut in place: null stays null", null, LobbyState.CleanInPlace(null));
            Check("lobby slots cut", LobbyState.MaxSlots, ((JArray)clean["slots"]).Count);
            Check("lobby teams cut to 2", 2, ((JArray)clean["teams"]).Count);
            Check("ship choices cut", LobbyState.MaxList, ((JArray)clean["shipChoices"]).Count);
            Check("draft teams cut to 2", 2, ((JArray)clean["draft"]["teams"]).Count);
            Check("draft ban options cut", LobbyState.MaxList, ((JArray)clean["draft"]["banOptions"]).Count);
            Check("long text cut", LobbyState.MaxString, clean.Value<string>("motd").Length);
            int depth = 0;
            for (JToken at = clean["deep"]; at is JArray && ((JArray)at).Count > 0; at = ((JArray)at)[0]) depth++;
            Check("nesting cut", true, depth < LobbyState.MaxDepth);
            Check("a real-sized state is unchanged", true,
                  JToken.DeepEquals(LobbyState.Clean(JObject.Parse("{\"slots\":[{\"slot\":0,\"name\":\"Ana\"}],\"teams\":[{\"team\":0},{\"team\":1}]}")),
                                    JObject.Parse("{\"slots\":[{\"slot\":0,\"name\":\"Ana\"}],\"teams\":[{\"team\":0},{\"team\":1}]}")));
            var scripted = new Scripted();
            var session = new LobbySession(scripted.Post, () => 100);
            session.Join("http://lobby:1", "lobby:1", new JObject(), e => { });
            scripted.Answer(0, 200, "{\"ok\":true,\"token\":\"t\",\"name\":\"A\"}");
            session.Tick();
            huge.Remove("deep");   // Newtonsoft itself refuses JSON nested past 64 when it parses
            scripted.Answer(1, 200, huge.ToString(Newtonsoft.Json.Formatting.None));
            Check("the session keeps the cleaned state", LobbyState.MaxSlots, ((JArray)session.State["slots"]).Count);
            scripted.Answer(1, 200, "{\"ok\":false,\"error\":\"" + new string('e', 5000) + "\"}");
            Check("a server error is cut to 300 characters", Limits.MaxMessage + 1, session.Error.Length);

            // Kept loadouts: bounded, and only well-formed names and ids.
            string profileFolder = Path.Combine(Path.GetTempPath(), "promod-m9-profile-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(profileFolder);
            string before = Log.Folder;
            Log.Folder = profileFolder;
            try
            {
                Profile profile = Profile.Load();
                string[] badPresets = { "<b>x</b>", "a/b", "..\\x", new string('p', 65), " lead", "", "tab\tname" };
                foreach (string name in badPresets)
                {
                    profile.Fit(name, "modules", new List<int> { 1 });
                    Check("preset name refused: " + name.Replace("\t", "\\t"), null, profile.Fittings[name]);
                }
                for (int i = 0; i < Profile.MaxFittings + 50; i++) profile.Fit("Hull" + i, "modules", new List<int> { i });
                Check("at most MaxFittings hulls kept", Profile.MaxFittings, profile.Fittings.Count);
                profile.Fit("Hull0", "modules", new List<int> { 42 });
                Check("an existing hull can still be updated at the limit", 42, profile.Fitted("Hull0", "modules")[0]);
                string[] badFittings =
                {
                    "{\"modules\":[1],\"extra\":[2]}", "{\"modules\":[\"x\"]}", "{\"modules\":[1.5]}", "{\"modules\":[-1]}",
                    "{\"modules\":[[1]]}", "{\"modules\":{\"a\":1}}", "{\"modules\":[" + string.Join(",", Enumerable.Repeat("1", 33)) + "]}",
                    "{\"modules\":[99999999999]}", "{}",
                };
                foreach (string fitting in badFittings)
                {
                    File.WriteAllText(Path.Combine(profileFolder, "profile.json"), "{\"key\":\"" + profile.Key + "\",\"keyScheme\":2,\"perShip\":true,\"fittings\":{\"Other\":" + fitting + "}}");
                    Check("fitting refused: " + fitting.Substring(0, Math.Min(40, fitting.Length)), null, Profile.Load().Fittings["Other"]);
                }

                // What an older client kept from a bad answer is dropped on load.
                File.WriteAllText(Path.Combine(profileFolder, "profile.json"),
                    "{\"key\":\"" + profile.Key + "\",\"perShip\":true,\"fittings\":{\"Good\":{\"books\":[1]},\"<bad>\":{\"books\":[1]},\"Deep\":{\"books\":[[[[1]]]]}},"
                    + "\"sets\":{\"line\":{\"perks\":[5],\"books\":\"x\"},\"../x\":{\"perks\":[1]}}}");
                Profile loaded = Profile.Load();
                Check("on load, only well-formed fittings stay", "Good",
                      string.Join(",", loaded.Fittings.Properties().Select(p => p.Name).ToArray()));
                Check("on load, only well-formed sets stay", "line [5] []",
                      string.Join(",", loaded.Sets.Properties().Select(p => p.Name).ToArray()) + " "
                      + loaded.Sets["line"]["perks"].ToString(Newtonsoft.Json.Formatting.None) + " "
                      + loaded.Sets["line"]["books"].ToString(Newtonsoft.Json.Formatting.None));
            }
            finally
            {
                Log.Folder = before;
                Directory.Delete(profileFolder, true);
            }
        }

        // A master can only list public servers, at most 500 per master.
        private static void MasterListings()
        {
            string[] refused =
            {
                "192.168.1.1", "10.0.0.1", "172.16.0.1", "172.31.255.255", "100.64.0.1", "100.127.255.255", "127.0.0.1",
                "169.254.169.254", "0.0.0.0", "224.0.0.1", "239.255.255.250", "255.255.255.255", "240.0.0.1",
                "2130706433", "127.1", "0x7f000001", "0177.0.0.1", "localhost", "LOCALHOST", "router.localhost",
                "192.168.1.1:80/cgi?x=", "192.168.1.1/cgi", "host/path", "user@host", "http://example.com", "exa mple.com",
                "::1", "::", "fe80::1", "fc00::1", "fd12:3456::1", "ff02::1", "::ffff:192.168.1.1", "::ffff:127.0.0.1", "fe80::1%eth0",
                "-bad.example.com", "a..b",
            };
            foreach (string host in refused)
                Check("master listing refused: " + host, null, Rules.MasterAddress(host, 27960));
            Check("a public IPv4 listing", "203.0.113.5:27960", Rules.MasterAddress("203.0.113.5", 27960));
            Check("172.32/16 is public", "172.32.0.1:27960", Rules.MasterAddress("172.32.0.1", 27960));
            Check("100.128/10 is public", "100.128.0.1:27960", Rules.MasterAddress("100.128.0.1", 27960));
            Check("a host name listing", "eu1.navalpromod.org:28000", Rules.MasterAddress("eu1.navalpromod.org", 28000));
            Check("a public IPv6 listing", "[2001:db8::1]:27960", Rules.MasterAddress("2001:db8::1", 27960));
            Check("port 0 refused", null, Rules.MasterAddress("203.0.113.5", 0));
            Check("port 65536 refused", null, Rules.MasterAddress("203.0.113.5", 65536));

            JArray list = new JArray();
            for (int i = 0; i < 600; i++)
                list.Add(new JObject { ["address"] = "198.51.100." + (i % 250 + 1), ["port"] = 20000 + i, ["official"] = i == 0 });
            list.Insert(0, new JObject { ["address"] = "192.168.1.1", ["port"] = 80 });
            list.Insert(0, new JObject { ["address"] = "203.0.113.9", ["port"] = "80" });
            list.Insert(0, new JObject { ["address"] = "203.0.113.9", ["port"] = 1e30 });
            list.Insert(0, "not an object");
            ((JObject)list[4])["country"] = "DE"; ((JObject)list[5])["country"] = "de"; ((JObject)list[6])["country"] = 49;
            int dropped;
            List<Rules.Listing> taken = Rules.MasterList(list, out dropped);
            Check("at most 500 servers from one master", Rules.MaxMasterServers, taken.Count);
            Check("the rest counted as dropped", 104, dropped);
            Check("the official mark is read", true, taken[0].Official && !taken[1].Official);
            Check("the country, two capital letters or nothing", "DE||", taken[0].Country + "|" + taken[1].Country + "|" + taken[2].Country);
            Check("no list: nothing", 0, Rules.MasterList(null, out dropped).Count);

            // Typed addresses (Direct connect, Favourites) are the player's own: a LAN server is fine.
            Check("a typed LAN server is still joinable", "http://192.168.1.5:27960", Rules.ServerUrl("192.168.1.5", 27960));
            Check("a typed address with a path is not a server", null, Rules.ServerUrl("192.168.1.1:80/cgi?x=", 27960));
            Check("a typed IPv6 server", "http://[2001:db8::1]:28000", Rules.ServerUrl("[2001:db8::1]:28000", 27960));
            Check("IPv6 without brackets is ambiguous", null, Rules.ServerUrl("2001:db8::1", 27960));

            // The browser's ping does not connect to a listed name that resolves privately.
            TcpListener open = new TcpListener(IPAddress.Loopback, 0);
            open.Start();
            int port = ((IPEndPoint)open.LocalEndpoint).Port;
            float listed = float.NaN, typed = float.NaN;
            Promod.Client.Ping.Measure("http://127.0.0.1:" + port, ms => listed = ms, true);
            Promod.Client.Ping.Measure("http://127.0.0.1:" + port, ms => typed = ms, false);
            var clock = System.Diagnostics.Stopwatch.StartNew();
            while ((float.IsNaN(listed) || float.IsNaN(typed)) && clock.ElapsedMilliseconds < 10000)
            {
                Promod.Client.Ping.Deliver();
                System.Threading.Thread.Sleep(10);
            }
            open.Stop();
            Check("no ping connect to a private address a master listed", true, listed < 0);
            Check("a typed private server is still pinged", true, typed >= 0);
        }

        // An https master works end to end; the default is one.
        private static void HttpsMasters()
        {
            Check("an https master is kept as https", "https://master.navalpromod.org:8443",
                  Rules.MasterUrl(" https://master.navalpromod.org:8443/ "));
            Check("an http master", "http://master.navalpromod.org:27950", Rules.MasterUrl(Profile.PlainMaster));
            Check("the default master is https", "https://master.navalpromod.org", Rules.MasterUrl(Profile.DefaultMaster));
            Check("an https master without a port", "https://master.example.org", Rules.MasterUrl("HTTPS://master.example.org"));
            foreach (string bad in new[] { "ftp://x.org", "master.example.org", "https://x.org/path", "https://user@x.org", "https://", "https://x.org?q" })
                Check("not a master URL: " + bad, null, Rules.MasterUrl(bad));
        }

        // The downloaded installer is checked again, and held, right before it starts.
        private static void InstallerRecheck()
        {
            string folder = Path.Combine(Path.GetTempPath(), "promod-m12-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(folder);
            try
            {
                byte[] installer = Encoding.ASCII.GetBytes("MZ the signed installer");
                ReleaseFile signed = new ReleaseFile { Sha256 = UpdateChecks.Sha256Hex(installer), Size = installer.Length };
                string path = Path.Combine(folder, "promod-install-9.9.9.exe");
                File.WriteAllBytes(path, installer);
                using (FileStream held = UpdateChecks.OpenChecked(signed, path))
                {
                    Check("the checked installer is opened", true, held != null);
                    Check("held from its start", 0L, held != null ? held.Position : -1);
                }
                File.WriteAllBytes(path, Encoding.ASCII.GetBytes("MZ the signed installez"));
                Check("an installer changed after the download is refused", null, UpdateChecks.OpenChecked(signed, path));
                File.WriteAllBytes(path, Encoding.ASCII.GetBytes("MZ the signed installer plus"));
                Check("an installer of another size is refused", null, UpdateChecks.OpenChecked(signed, path));
                File.Delete(path);
                Check("a missing installer is refused", null, UpdateChecks.OpenChecked(signed, path));
                Check("no release file: refused", null, UpdateChecks.OpenChecked(null, path));
            }
            finally { Directory.Delete(folder, true); }
        }

        // Server text can't open a rich-text tag, and is cut.
        private static void ServerTextEscaped()
        {
            string shown = RichText.Plain("<color=red><size=400>Text</size></color>");
            Check("no tag can open", false, shown.Contains("<") || shown.Contains(">"));
            Check("the text stays readable", "‹color=red›‹size=400›Text‹/size›‹/color›", shown);
            Check("long text cut to 300 and marked", 301, RichText.Plain(new string('x', 5000)).Length);
            Check("a shorter limit", "abc…", RichText.Plain("abcdef", 3));
            Check("controls become spaces, newlines stay", "a b\nc", RichText.Plain("a\u0007b\nc"));
            Check("null stays null", null, RichText.Plain(null));
            Check("plain text unchanged", "Ana · Surprise (i)", RichText.Plain("Ana · Surprise (i)"));
            Check("a surrogate pair is not split", "a…", Limits.Cut("a\U0001F600b", 2));
        }

        // An arena's scale must be finite and sane; a bad battle ticket is no battle.
        private static void ArenaScaleAndTickets()
        {
            foreach (float bad in new[] { float.NaN, float.PositiveInfinity, float.NegativeInfinity, 0f, -2f, 0.1f, 1e9f })
                Check("scale refused: " + bad, false, ArenaPack.SaneScale(bad));
            Check("the tests' scale", true, ArenaPack.SaneScale(2f));
            Check("the project's scale (about 330)", true, ArenaPack.SaneScale(329.3f));
            foreach (string units in new[] { "NaN", "Infinity", "1e30", "0.0001" })
            {
                var files = Pack(256, new JObject[0]);
                string manifest = Encoding.UTF8.GetString(files["manifest.json"]).Replace("\"unitsPerPixel\": 2.0", "\"unitsPerPixel\": " + units);
                files["manifest.json"] = Encoding.UTF8.GetBytes(manifest);
                Refused("a pack with unitsPerPixel " + units, files);
            }

            Func<string, JObject> battle = host => JObject.Parse("{\"seq\":1,\"host\":" + host + ",\"port\":27960,\"instanceId\":\"i\",\"campaignId\":\"c\",\"scene\":\"s\",\"name\":\"n\",\"generation\":\"g\",\"terrainCentre\":[1,2]}");
            Check("an IPv4 battle host", null, LobbySession.BadTicket(battle("\"203.0.113.9\"")));
            Check("an IPv6 battle host", null, LobbySession.BadTicket(battle("\"2001:db8::9\"")));
            foreach (string host in new[] { "\"battle.example.org\"", "\"1\"", "\"0x7f.1\"", "null", "5", "\"\"", "\"203.0.113.9:1\"" })
                Check("battle host refused: " + host, true, LobbySession.BadTicket(battle(host)) != null);
            foreach (string port in new[] { "0", "65536", "\"27960\"", "1.5", "-1" })
            {
                JObject ticket = battle("\"203.0.113.9\"");
                ticket["port"] = JToken.Parse(port);
                Check("battle port refused: " + port, true, LobbySession.BadTicket(ticket) != null);
            }
            JObject seated = battle("\"203.0.113.9\"");
            seated["joinToken"] = "0123456789abcdef0123456789abcdef";
            Check("a seat's join token", null, LobbySession.BadTicket(seated));
            Check("the join token is kept for the battle join", "0123456789abcdef0123456789abcdef", new LobbySession((u, b2, t, a2) => { }, () => 0).Enter(seated).JoinToken);
            Check("the battle join: the name, then the token after U+001F", "Ana#2\u001f0123456789abcdef0123456789abcdef",
                  BattleTicket.JoinName("Ana#2", "0123456789abcdef0123456789abcdef"));
            Check("the battle join of a spectator: the bare name", "Ana#2", BattleTicket.JoinName("Ana#2", null));
            seated["joinToken"] = JValue.CreateNull();
            Check("no join token (a spectator)", null, LobbySession.BadTicket(seated));
            foreach (string token in new[] { "\"short\"", "\"0123456789abcdef with space\"", "\"0123456789abcdeg\"", "5", "{}" })
            {
                seated["joinToken"] = JToken.Parse(token);
                Check("join token refused: " + token, true, LobbySession.BadTicket(seated) != null);
            }
            JObject nan = battle("\"203.0.113.9\"");
            nan["terrainCentre"] = new JArray(double.NaN, 0);
            Check("a NaN terrain centre refused", true, LobbySession.BadTicket(nan) != null);
            nan["terrainCentre"] = new JArray(1, 2);
            nan["scene"] = new JObject();
            Check("a scene that isn't text refused", true, LobbySession.BadTicket(nan) != null);
            // A lobby on the internet can't send the game to a LAN or loopback address.
            foreach (string lan in new[] { "\"10.0.0.5\"", "\"127.0.0.1\"", "\"192.168.1.20\"", "\"::1\"", "\"fe80::1\"", "\"169.254.0.1\"" })
            {
                Check("public lobby, battle at " + lan + " refused", true, LobbySession.BadTicket(battle(lan), "203.0.113.9") != null);
                Check("public named lobby, battle at " + lan + " refused", true, LobbySession.BadTicket(battle(lan), "lobby.example.org") != null);
                Check("LAN lobby, battle at " + lan + " allowed", null, LobbySession.BadTicket(battle(lan), "192.168.1.20"));
            }
            foreach (string local in new[] { "localhost", "127.0.0.1", "::1", "mypc", "mypc.local", "box.lan", "nas.home.arpa" })
                Check("a local lobby: " + local, true, LobbySession.LocalLobby(local));
            foreach (string remote in new[] { "203.0.113.9", "lobby.example.org", "2001:db8::1", "", null })
                Check("not a local lobby: " + (remote ?? "null"), false, LobbySession.LocalLobby(remote));
            Check("a public battle host from a public lobby", null, LobbySession.BadTicket(battle("\"198.51.100.2\""), "lobby.example.org"));
            Check("the lobby host from its URL", "lobby.example.org", LobbySession.LobbyHost("http://lobby.example.org:27960"));
            Check("an IPv6 lobby host from its URL", "2001:db8::1", LobbySession.LobbyHost("http://[2001:db8::1]:27960"));
            foreach (string name in new[] { "\"../x\"", "\"a b\"", "\"a/b\"", "\"a\\\\b\"", "\"\"", "\"" + new string('x', 65) + "\"" })
            {
                JObject odd = battle("\"203.0.113.9\"");
                odd["scene"] = JToken.Parse(name);
                Check("scene refused: " + name, true, LobbySession.BadTicket(odd) != null);
                odd["scene"] = "level1SUN_OWI_Solo";
                odd["generation"] = JToken.Parse(name);
                Check("generation refused: " + name, true, LobbySession.BadTicket(odd) != null);
            }
            JObject real = battle("\"203.0.113.9\"");
            real["scene"] = "level1SUN_OWI_Solo"; real["generation"] = "a1b2c3d4e5f6";
            Check("a real scene and generation pass", null, LobbySession.BadTicket(real, "203.0.113.9"));

            var server = new Scripted();
            double clock = 0;
            var session = new LobbySession(server.Post, () => clock);
            session.Join("http://lobby:1", "lobby:1", new JObject(), e => { });
            server.Answer(0, 200, "{\"ok\":true,\"token\":\"t\",\"name\":\"A\"}");
            session.Tick();
            server.Answer(1, 200, "{\"phase\":\"active\",\"battle\":" + battle("\"not.an.ip\"").ToString() + "}");
            Check("a bad ticket is no battle (no exception on every poll)", null, session.PendingBattle());
            Check("asked again, still none", null, session.PendingBattle());
            clock += 10;
            session.Tick();
            JObject good = battle("\"203.0.113.9\"");
            good["seq"] = 2;
            server.Answer(2, 200, "{\"phase\":\"active\",\"battle\":" + good.ToString() + "}");
            Check("the next good ticket is offered", 2, session.PendingBattle() != null ? session.PendingBattle().Value<int>("seq") : -1);
        }

        // A newest signed release older than 120 days is flagged.
        private static void StaleReleases()
        {
            DateTime now = new DateTime(2026, 12, 17, 12, 0, 0, DateTimeKind.Utc);
            Check("a release published 7 months ago is stale", true,
                  UpdateChecks.Stale(new Release { Published = "2026-05-01T10:00:00Z" }, now));
            Check("a release published a month ago is not", false,
                  UpdateChecks.Stale(new Release { Published = "2026-11-17T10:00:00Z" }, now));
            Check("exactly 120 days is not yet", false,
                  UpdateChecks.Stale(new Release { Published = "2026-08-19T12:00:00Z" }, now));
            Check("an unreadable date is not flagged", false, UpdateChecks.Stale(new Release { Published = "soon" }, now));
            Check("no release is not flagged", false, UpdateChecks.Stale(null, now));
        }

        // The log stays bounded within a session.
        private static void LogLimits()
        {
            string folder = Path.Combine(Path.GetTempPath(), "promod-l13-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(folder);
            try
            {
                string path = Path.Combine(folder, "promod.log");
                LogFile log = new LogFile(path, 1000);
                for (int i = 0; i < 500; i++) log.Write("line " + i + " " + new string('x', 30));
                Check("the log never passes its cap", true, new FileInfo(path).Length <= 1000);
                Check("the older lines rotate to promod.old.log", true, File.Exists(log.OldPath) && new FileInfo(log.OldPath).Length <= 1000);
                Check("the newest line is in the log", true, File.ReadAllText(path).Contains("line 499 "));
                Check("only two files", 2, Directory.GetFiles(folder).Length);
                LogFile big = new LogFile(Path.Combine(folder, "big.log"));
                big.Write(new string('y', 100000));
                Check("one line is cut", true, new FileInfo(Path.Combine(folder, "big.log")).Length <= LogFile.MaxLine + 10);
                File.WriteAllText(Path.Combine(folder, "full.log"), new string('z', 3000));
                new LogFile(Path.Combine(folder, "full.log"), 1000).Write("after a restart");
                Check("a log already over the cap rotates at the first line", true,
                      new FileInfo(Path.Combine(folder, "full.log")).Length < 100);
            }
            finally { Directory.Delete(folder, true); }

            // Text from a server stays on its own line in the log.
            Check("line breaks shown, not written", "joined\\n2026-01-01 00:00:00 fake line",
                  LogFile.OneLine("joined\r\n2026-01-01 00:00:00 fake line"));
            Check("lone CR, LF and Unicode breaks too", "a\\nb\\nc\\nd", LogFile.OneLine("a\rb\nc\u2028d"));
            Check("other controls become spaces", "a b", LogFile.OneLine("a\u0007b"));
            Check("null is empty", string.Empty, LogFile.OneLine(null));
        }

        // JSON from a server: no deeper than Limits.MaxJsonDepth (the game's
        // Newtonsoft.Json 7.0.1 has no limit, and ToString on a deep token
        // overflows the stack).
        private static void JsonDepth()
        {
            string deep = "{\"a\":" + new string('[', 100000) + new string(']', 100000) + "}";
            JObject body; string error;
            LobbySession.Interpret(200, deep, out body, out error);
            Check("a reply nested 100000 deep is refused", "HTTP 200", error);
            Check("and gives no body", true, body == null);
            string fine = "{\"a\":" + new string('[', 60) + new string(']', 60) + "}";
            LobbySession.Interpret(200, fine, out body, out error);
            Check("60 deep is read", true, error == null && body != null);
            LobbySession.Interpret(200, "{\"ok\":true} {\"ok\":false}", out body, out error);
            Check("text after the object is refused", "HTTP 200", error);
            LobbySession.Interpret(200, "{\"ok\":true} // note", out body, out error);
            Check("a trailing comment is fine", true, error == null && body != null);
            LobbySession.Interpret(500, "[1,2]", out body, out error);
            Check("an array is not an answer", "HTTP 500", error);
            bool threw = false;
            try { Limits.ParseObject("{\"x\":" + new string('{', 70).Replace("{", "{\"y\":") + "1" + new string('}', 70) + "}"); }
            catch (Exception) { threw = true; }
            Check("deep objects are refused too", true, threw);
            JsonDefaultsCapped();
        }

        // The loader caps JsonConvert.DefaultSettings, which the game's own
        // DeserializeObject<T>(string) reads with, keeping earlier defaults.
        private static void JsonDefaultsCapped()
        {
            Func<Newtonsoft.Json.JsonSerializerSettings> saved = Newtonsoft.Json.JsonConvert.DefaultSettings;
            try
            {
                // DeserializeObject<T>(string) builds its serializer with
                // CreateDefault, which reads DefaultSettings; the serializer
                // passes MaxDepth to its reader. (The 7.0.1 serializer itself
                // needs .NET Framework's permission classes, so it cannot read
                // here; the scratch check runs it with 12.0.2.)
                Newtonsoft.Json.JsonConvert.DefaultSettings = null;
                Check("defaults: no limit before", (int?)null, Newtonsoft.Json.JsonSerializer.CreateDefault().MaxDepth);
                Limits.CapJsonDefaults();
                Check("defaults: the serializer the game gets is capped", (int?)Limits.MaxJsonDepth,
                      Newtonsoft.Json.JsonSerializer.CreateDefault().MaxDepth);
                Func<Newtonsoft.Json.JsonSerializerSettings> capped = Newtonsoft.Json.JsonConvert.DefaultSettings;
                Limits.CapJsonDefaults();
                Check("defaults: capping twice changes nothing", true, capped == Newtonsoft.Json.JsonConvert.DefaultSettings);

                Newtonsoft.Json.JsonConvert.DefaultSettings = () => new Newtonsoft.Json.JsonSerializerSettings
                    { DateParseHandling = Newtonsoft.Json.DateParseHandling.None, MaxDepth = 500 };
                Limits.CapJsonDefaults();
                Newtonsoft.Json.JsonSerializerSettings kept = Newtonsoft.Json.JsonConvert.DefaultSettings();
                Check("defaults: earlier settings are kept", Newtonsoft.Json.DateParseHandling.None, kept.DateParseHandling);
                Check("defaults: a higher depth is lowered", (int?)Limits.MaxJsonDepth, kept.MaxDepth);
                Newtonsoft.Json.JsonConvert.DefaultSettings = () => new Newtonsoft.Json.JsonSerializerSettings { MaxDepth = 10 };
                Limits.CapJsonDefaults();
                Check("defaults: a lower depth stays", (int?)10, Newtonsoft.Json.JsonConvert.DefaultSettings().MaxDepth);
            }
            finally { Newtonsoft.Json.JsonConvert.DefaultSettings = saved; }
        }

        // The installer download follows one redirect, to https only.
        private static void ReleaseRedirects()
        {
            Uri github = UpdateChecks.DownloadRedirect(302, "https://github.com/x/y/releases/download/v1/promod-install-win-x64.exe");
            Check("a 302 to an https file host is followed", "github.com", github != null ? github.Host : null);
            foreach (int status in new[] { 301, 303, 307, 308 })
                Check("redirect status " + status, true, UpdateChecks.DownloadRedirect(status, "https://files.example.org/a.exe") != null);
            foreach (int status in new[] { 200, 304, 404, 0 })
                Check("not a redirect: " + status, null, UpdateChecks.DownloadRedirect(status, "https://files.example.org/a.exe"));
            foreach (string bad in new[] { null, "", "http://files.example.org/a.exe", "/v1/download/a.exe", "file:///C:/a.exe",
                                            "https://user:pass@files.example.org/a.exe", "https://files.example.org/a b.exe",
                                            "\\\\host\\share\\a.exe", "ftp://files.example.org/a.exe", "https://" + new string('a', 2100) + ".org/" })
                Check("refused redirect: " + (bad == null ? "null" : bad.Length > 60 ? bad.Substring(0, 60) : bad), null,
                      UpdateChecks.DownloadRedirect(302, bad));
        }
        // The official mark comes from the signed release, not the master.
        private static void OfficialMark()
        {
            Release release = new Release();
            release.OfficialServers.Add(Rules.ServerUrl("203.0.113.7:27960", UpdateChecks.DefaultServerPort));
            JObject official = JObject.Parse("{\"ruleset\":{\"id\":\"match\",\"hash\":\"abc123\",\"modified\":false}}");
            JObject modified = JObject.Parse("{\"ruleset\":{\"id\":\"match\",\"hash\":\"abc123\",\"modified\":true}}");
            JObject otherHash = JObject.Parse("{\"ruleset\":{\"id\":\"match\",\"hash\":\"zzz\",\"modified\":false}}");
            Check("a listed server with an unmodified ruleset is official", true, UpdateChecks.Official(release, "203.0.113.7:27960", official));
            Check("the default port matches", true, UpdateChecks.Official(release, "203.0.113.7", official));
            Check("an unlisted server copying the hash is not", false, UpdateChecks.Official(release, "198.51.100.9:27960", official));
            Check("another port of the listed host is not", false, UpdateChecks.Official(release, "203.0.113.7:27961", official));
            Check("a modified ruleset is not", false, UpdateChecks.Official(release, "203.0.113.7:27960", modified));
            Check("no signed release, no mark", false, UpdateChecks.Official(null, "203.0.113.7:27960", official));
            Check("a release that lists no servers, no mark", false, UpdateChecks.Official(new Release(), "203.0.113.7:27960", official));
            Check("no info yet, no mark", false, UpdateChecks.Official(release, "203.0.113.7:27960", null));
            release.OfficialHashes.Add("abc123");
            Check("a listed hash is official", true, UpdateChecks.Official(release, "203.0.113.7:27960", official));
            Check("an unlisted hash is not", false, UpdateChecks.Official(release, "203.0.113.7:27960", otherHash));
            Check("the master's listing flag is not read", true,
                  Rules.MasterList(JArray.Parse("[{\"address\":\"198.51.100.9\",\"port\":27960,\"official\":true}]"), out int _).Count == 1
                  && !UpdateChecks.Official(release, "198.51.100.9:27960", official));
        }
    }
}
