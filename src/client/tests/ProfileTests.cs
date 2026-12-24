using System;
using System.Collections.Generic;
using System.Linq;
using System.IO;
using System.Threading;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // NAPromod/profile.json (Profile.cs): what the player keeps between games.
    internal static partial class Program
    {
        private static void ProfileKeeping()
        {
            string folder = Path.Combine(Path.GetTempPath(), "promod-profile-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(folder);
            string before = Log.Folder;
            Log.Folder = folder;
            string file = Path.Combine(folder, "profile.json");
            try
            {
                // a key saved since per-server keys is kept.
                File.WriteAllText(file, "{\"key\":\"ExistingRandomKey_0123456789abcdef\",\"keyScheme\":2}");
                Check("a key saved since per-server keys is kept", "ExistingRandomKey_0123456789abcdef", Profile.Load().Key);
                // An older client's key is replaced once, and kept aside.
                File.WriteAllText(file, "{\"key\":\"OlderClientsKey_0123456789abcdef\",\"name\":\"Ana\"}");
                Profile migrated = Profile.Load();
                Check("an older client's key is replaced", false, migrated.Key == "OlderClientsKey_0123456789abcdef");
                Check("the replacement is random, 32 characters", 32, migrated.Key.Length);
                Check("the older key is kept as retiredKey", "OlderClientsKey_0123456789abcdef", migrated.RetiredKey);
                Check("the rest of the profile is kept", "Ana", migrated.Name);
                JObject written = JObject.Parse(File.ReadAllText(file));
                Check("the replacement is saved with keyScheme 2", "2 OlderClientsKey_0123456789abcdef",
                      written.Value<int>("keyScheme") + " " + written.Value<string>("retiredKey"));
                Check("replaced once: the next start keeps the new key", migrated.Key, Profile.Load().Key);
                File.WriteAllText(file, "{\"key\":\"OlderClientsKey_0123456789abcdef\",\"keyScheme\":\"2\"}");
                Check("keyScheme must be the number 2", false, Profile.Load().Key == "OlderClientsKey_0123456789abcdef");
                File.Delete(file);
                string first = Profile.Load().Key;
                File.Delete(file);
                Check("deleting profile.json gives a new random key", false, first == Profile.Load().Key);
                File.Delete(file);

                Profile fresh = Profile.Load();
                Check("a new profile gets a client key of 32 characters", 32, fresh.Key.Length);
                Check("the key uses only safe characters", true,
                      fresh.Key.Trim("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_".ToCharArray()).Length == 0);
                Check("the key is saved at once", true, File.Exists(file));
                Check("a new profile lists the project's master", Profile.DefaultMaster, string.Join(" ", fresh.Masters.ToArray()));
                Check("the same key after a restart", fresh.Key, Profile.Load().Key);
                Check("another player gets another key", false, fresh.Key == NewProfileKey());

                fresh.Name = "Ana";
                fresh.Flag = 3014;
                fresh.Favourites.Add("203.0.113.5:27960");
                fresh.Masters.Clear();  // a player who wants no master list
                fresh.Fit("Surprise", "modules", new List<int> { 1, 2 });
                fresh.Fit("Surprise", "books", new List<int> { 0, 3 });
                fresh.Fit("Surprise", "perks", new List<int> { 7, 8 });
                fresh.Fit("Cerberus", "modules", new List<int> { 4 });
                for (int i = 0; i < 25; i++) fresh.Remember("10.0.0." + i + ":27960");
                fresh.Remember("10.0.0.3:27960");

                Profile again = Profile.Load();
                Check("nickname kept", "Ana", again.Name);
                Check("flag kept", 3014, again.Flag);
                Check("favourites kept", "203.0.113.5:27960", string.Join(" ", again.Favourites.ToArray()));
                Check("an emptied master list stays empty", 0, again.Masters.Count);
                Func<Profile, string, string> ship = (p, name) => string.Join(" | ", new[] { "modules", "books", "perks" }.Select(k => string.Join(",", p.Fitted(name, k))).ToArray());
                Check("each ship keeps its own modules, books and perks", "1,2 | 0,3 | 7,8; 4 |  | ", ship(again, "Surprise") + "; " + ship(again, "Cerberus"));
                JObject loadouts = again.Loadouts();
                Check("the join sends them per ship, and the sets an older server reads", "True True line frigates coastal",
                      (bool)loadouts["perShip"] + " " + JToken.DeepEquals(loadouts["fittings"], again.Fittings) + " "
                      + string.Join(" ", ((JObject)loadouts["sets"]).Properties().Select(p => p.Name).ToArray()));

                // A change in a lobby (Driver, on a server with unmodified rules).
                // Each answer here did what was asked: "asking" is a call for all it shows.
                Func<JObject, JObject> asking = answer => new JObject { ["preset"] = answer["equipmentPreset"], ["values"] = answer["equipment"]["values"], ["cannonMode"] = "default",
                                                                        ["wood"] = answer["equipment"]["wood"], ["perks"] = answer["perks"]["selected"] };
                Func<Profile, JObject, JObject, bool> learn = (p, before, after) => p.Learn(before, after, asking(after));
                Func<Profile, string, JObject, JObject, bool> learnAt = (p, at, before, after) => p.LearnAt(at, before, after, asking(after));
                Func<string, string, string, string, string, string, JObject> reply = (preset, set, guns, modules, books, perks) => JObject.Parse(
                    "{\"equipmentPreset\":\"" + preset + "\",\"loadout\":{\"set\":\"" + set + "\"},\"equipment\":{\"values\":{\"cannons\":" + guns + ",\"modules\":" + modules
                    + ",\"books\":" + books + "}},\"perks\":{\"selected\":" + perks + "}}");
                JObject shown = reply("Surprise", "frigates", "[9]", "[0,2,0]", "[0,3,0]", "[7,8]");   // this server leaves module 1 off
                Check("a module changed there is learnt, and the one left off is not lost", "True 1,2,6 | 0,3 | 7,8",
                      learn(again, shown, reply("Surprise", "frigates", "[9]", "[0,2,6]", "[0,3,0]", "[7,8]")) + " " + ship(again, "Surprise"));
                Check("a perk taken off there is learnt", "True 1,2,6 | 0,3 | 8", learn(again, shown, reply("Surprise", "frigates", "[9]", "[0,2,0]", "[0,3,0]", "[8]")) + " " + ship(again, "Surprise"));
                Check("so are the guns", "True [5]", learn(again, shown, reply("Surprise", "frigates", "[5]", "[0,2,0]", "[0,3,0]", "[7,8]")) + " "
                      + again.Fittings["Surprise"]["cannons"].ToString(Newtonsoft.Json.Formatting.None));
                Func<JObject, string, JObject> sailing = (answer, build) => { JObject with = (JObject)answer.DeepClone(); with["equipment"]["wood"] = build; return with; };
                JObject broadside = sailing(shown, "broadside");
                Check("a ship's wood: none chosen; the server's default is not the player's choice", "False ", learn(again, shown, broadside) + " " + again.Wood("Surprise"));
                Check("a wood chosen there is learnt", "True stern", learn(again, broadside, sailing(shown, "stern")) + " " + again.Wood("Surprise"));
                Check("no wood of a strange name", "False stern", learn(again, broadside, sailing(shown, "<b>x")) + " " + again.Wood("Surprise"));
                again.FitWood("Cerberus", "fast"); again.Save();
                Check("the woods are kept over a restart and sent with a join", "stern fast fast", Profile.Load().Wood("Surprise") + " " + Profile.Load().Wood("Cerberus") + " "
                      + (string)Profile.Load().Loadouts()["fittings"]["Cerberus"]["wood"]);
                Check("a ship nobody chose a wood for has none", true, again.Wood("Ocean") == null);
                // A server with its own rules: loadouts of its own, kept over a restart.
                Func<Profile, string, string, string> sent = (p, at, name) => { JToken f = p.Loadouts(at)["fittings"][name]; return f == null ? "none" : f.ToString(Newtonsoft.Json.Formatting.None); };
                string own = again.Fittings.ToString(), there = Profile.PlaceId("Example.org", 27960, false);
                Check("a place: the address with its port, and one for the player's own game", "example.org:27960 [::1]:5 own game True", there + " " + Profile.PlaceId("[::1]:5", 27960, false)
                      + " " + Profile.PlaceId("127.0.0.1:41234", 27960, true) + " " + (Profile.PlaceId("", 27960, false) == null));
                Check("the first visit sends the player's own", own, again.Loadouts(there)["fittings"].ToString());
                Check("a change there is learnt", true, learnAt(again, there, shown, reply("Surprise", "frigates", "[9]", "[0,2,4]", "[0,3,0]", "[7,8]")));
                Check("the player's own stay as they were", own, again.Fittings.ToString());
                again.Save();
                Profile later = Profile.Load();
                Check("after a restart that server gets the ship as left there, what it hides kept", "[1,2,4]", later.Loadouts(there)["fittings"]["Surprise"]["modules"].ToString(Newtonsoft.Json.Formatting.None));
                Check("its other ships are the player's own", sent(later, null, "Cerberus"), sent(later, there, "Cerberus"));
                Check("every other server and the official ones get the player's own", own + own, later.Loadouts()["fittings"].ToString() + later.Loadouts("example.org:27961")["fittings"]);
                Check("a second change goes on from the first", "True [1,5,4]", learnAt(later, there, reply("Surprise", "frigates", "[9]", "[0,2,4]", "[0,3,0]", "[7,8]"), reply("Surprise", "frigates", "[9]", "[0,5,4]", "[0,3,0]", "[7,8]"))
                      + " " + later.Loadouts(there)["fittings"]["Surprise"]["modules"].ToString(Newtonsoft.Json.Formatting.None));
                Check("nothing changed there: nothing kept", "False False 1", learnAt(later, "b:1", shown, shown) + " " + learnAt(later, null, shown, reply("Surprise", "frigates", "[9]", "[0,2,4]", "[0,3,0]", "[7,8]")) + " " + later.Places.Count);
                for (int i = 1; i <= Profile.MaxPlaces; i++) learnAt(later, "10.0.0." + i + ":1", shown, reply("Surprise", "frigates", "[9]", "[0,2,4]", "[0,3,0]", "[7,8]"));
                Check("the server changed longest ago goes first", Profile.MaxPlaces + " True", later.Places.Count + " " + (later.Places[there] == null));
                string onDisk = Path.Combine(Log.Folder, "profile.json"), whole = File.ReadAllText(onDisk);
                JObject strange = JObject.Parse(whole);
                strange["servers"] = JObject.Parse("{\"<b>\":{\"Surprise\":{\"modules\":[1]}},\"a:1\":{\"Surprise\":{\"modules\":\"x\"}},\"b:2\":7,\"c:3\":{\"Surprise\":{\"modules\":[1]}}}");
                File.WriteAllText(onDisk, strange.ToString());
                Check("on load, only well-formed servers stay", "c:3", string.Join(" ", Profile.Load().Places.Properties().Select(p => p.Name).ToArray()));
                strange.Remove("servers"); File.WriteAllText(onDisk, strange.ToString());
                Check("a profile from before has none", 0, Profile.Load().Places.Count);
                File.WriteAllText(onDisk, whole);
                string sources = Environment.GetEnvironmentVariable("PROMOD_LOADER_SOURCES");
                if (!string.IsNullOrEmpty(sources))
                {
                    string driver = File.ReadAllText(Path.Combine(sources, "Driver.cs"));
                    Check("the game joins with that server's loadouts and learns into them", "True True True", driver.Contains("key, profile.Loadouts(place), password") + " "
                          + driver.Contains("place = standardRules ? null : Profile.PlaceId(address, DefaultPort, address == local.Address);") + " "
                          + driver.Contains("(standard ? profile.Learn(before, reply, asked) : profile.LearnAt(at, before, reply, asked))"));
                }
                string was = again.Fittings.ToString();
                Check("the same reply twice teaches nothing", false, learn(again, shown, shown));
                Check("another ship's reply before it: nothing", false, learn(again, reply("Cerberus", "frigates", "[1]", "[0]", "[0]", "[]"), shown));
                Check("another set's reply before it (other rules): nothing", false, learn(again, shown, reply("Surprise", "line", "[1]", "[0]", "[0]", "[]")));
                Check("no reply before it: nothing", false, learn(again, null, shown));
                Check("values that are not ids: nothing", false, learn(again, shown, reply("Surprise", "frigates", "\"x\"", "[-1]", "{}", "[\"a\"]")));
                Check("and the loadouts are as they were", was, again.Fittings.ToString());
                Check("what is learnt is saved", was, Profile.Load().Fittings.ToString());

                // Only what the player asked for is learnt: a server can't write to the loadouts by itself.
                JObject changed = sailing(reply("Surprise", "frigates", "[6]", "[1,5,6]", "[4,3,0]", "[7,9]"), "fast"), from = sailing(shown, "broadside");
                Check("an answer to a poll, a look at the ship or another ship's fit teaches nothing", "False False False False", again.Learn(from, changed, null) + " " + again.Learn(from, changed, new JObject())
                      + " " + again.Learn(from, changed, JObject.Parse("{\"action\":\"equipment\",\"preset\":\"Surprise\"}")) + " " + again.Learn(from, changed, JObject.Parse("{\"preset\":\"Cerberus\",\"wood\":\"fast\"}")));
                Check("nor at a server with its own rules", "False " + again.Places.Count, again.LearnAt("c:3", from, changed, JObject.Parse("{\"action\":\"equipment\",\"preset\":\"Surprise\"}")) + " " + again.Places.Count);
                Check("and the loadouts are as they were", was, again.Fittings.ToString());
                Func<string, string> onlyAsked = asked => { Profile page = new Profile(); page.Learn(from, changed, JObject.Parse("{\"preset\":\"Surprise\"," + asked + "}")); return page.Fittings.ToString(Newtonsoft.Json.Formatting.None); };
                Check("a module asked for: that slot alone", "{\"Surprise\":{\"modules\":[0,5]}}", onlyAsked("\"values\":{\"modules\":[0,5,0],\"books\":[0,3,0]}"));
                Check("another item than the one asked for: nothing", "{}", onlyAsked("\"values\":{\"modules\":[0,8,0],\"books\":[0,3,0]}"));
                Check("a wood asked for: the wood alone", "{\"Surprise\":{\"wood\":\"fast\"}}", onlyAsked("\"wood\":\"fast\""));
                Check("guns asked for: the guns alone", "{\"Surprise\":{\"cannons\":[6]}}", onlyAsked("\"cannonMode\":\"default\""));
                Check("perks asked for: only those of them it kept", "{\"Surprise\":{\"perks\":[7]}}", onlyAsked("\"perks\":[7,3]"));

                // A server that takes fewer perks than the player has: one taken off there stays off.
                int[] five = OfficialLoadouts.Sets[0].Ships[0].Perks.Take(5).ToArray();
                Profile few = new Profile(); few.Fit("Surprise", "perks", five.ToList());
                Func<int[], int[], JObject> two = (selected, kept) => { JObject r = reply("Surprise", "line", "[9]", "[0]", "[0]", "[" + string.Join(",", selected) + "]"); r["saved"] = new JObject { ["perks"] = new JArray(kept) }; return r; };
                Func<JObject, string> held = p => p["perks"].ToString(Newtonsoft.Json.Formatting.None);
                few.LearnAt("a:1", two(new[] { five[0], five[1] }, five), two(new[] { five[1] }, new[] { five[1] }), new JObject { ["preset"] = "Surprise", ["perks"] = new JArray(five[1]) });
                Check("fewer perks there: the one left is the only one next time", "[" + five[1] + "]", held((JObject)few.Loadouts("a:1")["fittings"]["Surprise"]));
                Check("the player's own keep all five", "[" + string.Join(",", five) + "]", held((JObject)few.Loadouts()["fittings"]["Surprise"]));
                few.LearnAt("b:1", two(new[] { five[0], five[1] }, five), two(new[] { five[1] }, new[] { five[1], five[4], 99999 }), new JObject { ["preset"] = "Surprise", ["perks"] = new JArray(five[1]) });
                Check("one it turned off but kept for the player stays; one nobody asked for does not", "[" + five[1] + "," + five[4] + "]", held((JObject)few.Loadouts("b:1")["fittings"]["Surprise"]));

                // Loadouts from before they were per ship (no "perShip"): each ship gets its set's.
                File.WriteAllText(file, "{\"key\":\"" + again.Key + "\",\"keyScheme\":2,\"fittings\":{\"Ocean\":{\"cannons\":[7],\"modules\":[4,5],\"books\":[99]}},"
                    + "\"sets\":{\"line\":{\"perks\":[],\"books\":[5,0,6]},\"frigates\":{\"perks\":[3,4],\"books\":[8]},\"coastal\":{\"perks\":[],\"books\":[]}}}");
                Profile split = Profile.Load();
                Check("a ship gets its set's books and keeps its modules", "4,5 | 5,0,6 | ", ship(split, "Ocean"));
                Check("a ship of two sets: the first set's books, the second's perks where the first has none", " | 5,0,6 | 3,4", ship(split, "Implacable"));
                Check("a frigate: the frigates' ones", " | 8 | 3,4", ship(split, "Essex"));
                split.Fit("Ocean", "books", new List<int>()); split.Save();
                Check("done once: a slot emptied later stays empty", "4,5 |  | ", ship(Profile.Load(), "Ocean"));
                // A profile from before 0.2: perks per ship class, books in each fitting.
                File.WriteAllText(file, "{\"key\":\"" + again.Key + "\",\"fittings\":{\"A\":{\"books\":[0,0]},\"B\":{\"books\":[5,0,6]}},"
                    + "\"perks\":{\"x\":[],\"largest\":[3,4],\"smallest\":[9]}}");
                Check("an older profile: its first perk list and first books go to every ship", " | 5,0,6 | 3,4", ship(Profile.Load(), "Surprise"));
                again.Save();
                Check("history: last joined first", "10.0.0.3:27960", again.History[0]);
                Check("history: at most 20, each once", "20 1", again.History.Count + " " + again.History.FindAll(a => a == "10.0.0.3:27960").Count);
                Check("history: the oldest dropped", false, again.History.Contains("10.0.0.0:27960"));
                Check("last address kept", "10.0.0.3:27960", again.LastAddress);

                File.WriteAllText(file, "{\"name\":\"Bea\",\"key\":\"short\",\"masters\":[\"a\",\"a\",5,\"\",\"b\"]}");
                Profile cleaned = Profile.Load();
                Check("a key too short is replaced", 32, cleaned.Key.Length);
                Check("lists drop repeats, blanks and non-text", "a b", string.Join(" ", cleaned.Masters.ToArray()));

                // The project's previous plain-http master default.
                File.WriteAllText(file, "{\"key\":\"" + again.Key + "\",\"masters\":[\"http://mine.example:27950\",\"" + Profile.PlainMaster + "\"]}");
                Profile moved = Profile.Load();
                Check("the old default master moves to https", "http://mine.example:27950 " + Profile.DefaultMaster, string.Join(" ", moved.Masters.ToArray()));
                Check("and is saved so", Profile.DefaultMaster, (string)JObject.Parse(File.ReadAllText(file))["masters"][1]);
                Check("plain http until https has answered once", Profile.PlainMaster + "/v1/servers", moved.Tls.Fallback(Profile.DefaultMaster + "/v1/servers"));
                moved.Tls.Answered(Profile.DefaultMaster + "/v1/servers");
                moved.Save();
                Check("then never again, also after a restart", null, Profile.Load().Tls.Fallback(Profile.DefaultMaster + "/v1/servers"));
                File.WriteAllText(file, "{\"key\":\"" + again.Key + "\",\"masters\":[\"" + Profile.DefaultMaster + "\",\"" + Profile.PlainMaster + "\"]}");
                Check("not listed twice", Profile.DefaultMaster, string.Join(" ", Profile.Load().Masters.ToArray()));

                Check("nickname: controls and , : = \\ removed, spaces folded", "Ana Maria", Profile.CleanName("  Ana,:=\\\t  Maria\n "));
                Check("nickname: at most 24 characters", Profile.NameLength, Profile.CleanName(new string('x', 40)).Length);
                Check("nickname: null is empty", string.Empty, Profile.CleanName(null));

                // A file that cannot be read is kept aside, not overwritten.
                string key = cleaned.Key;
                File.WriteAllText(file, "{\"name\":\"Ana\",\"key\":\"" + key + "\", broken");
                Profile restarted = Profile.Load();
                Check("a damaged profile is kept as profile.json.damaged", true,
                      File.Exists(file + ".damaged") && File.ReadAllText(file + ".damaged").Contains(key));
                Check("a damaged profile: a new one starts", true, File.Exists(file) && restarted.Key != key);

                // Saving never leaves a moment without profile.json.
                Profile saver = Profile.Load();
                bool missing = false, stop = false;
                Thread watcher = new Thread(() =>
                {
                    while (!Volatile.Read(ref stop))
                        if (!File.Exists(file)) { missing = true; return; }
                });
                watcher.Start();
                for (int i = 0; i < 3000 && !missing; i++) { saver.Flag = i; saver.Save(); }
                Volatile.Write(ref stop, true);
                watcher.Join();
                Check("profile.json is never missing while saving", false, missing);
                Check("the last save is the one kept", 2999, Profile.Load().Flag);
            }
            finally
            {
                Log.Folder = before;
                Directory.Delete(folder, true);
            }
        }

        private static string NewProfileKey()
        {
            string folder = Path.Combine(Path.GetTempPath(), "promod-profile-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(folder);
            string before = Log.Folder;
            Log.Folder = folder;
            try { return Profile.Load().Key; }
            finally { Log.Folder = before; Directory.Delete(folder, true); }
        }
    }
}
