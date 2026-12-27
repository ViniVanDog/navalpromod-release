using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using Newtonsoft.Json;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // NAPromod/profile.json: the player's nickname, flag, client key, master
    // servers, remembered servers (and their TLS ports and key pins, Tls.cs)
    // and saved loadouts: for each ship its wood, guns, modules, books and
    // officer perks, edited in the browser's Loadouts before joining. They are the
    // player's own: sent to each server joined, which checks them against its
    // rules on use (what a ship cannot take there is left off, and the server
    // says why). A server never writes here: what the player changes in a
    // lobby, and nothing else a server answers, is kept (Learn): in their own
    // loadouts when the server's rules are unmodified, otherwise in that
    // server's own ("servers", PlaceId).
    //
    // The client key identifies the player on servers that do not check
    // Steam. It never leaves the PC: each server joined gets a key made from
    // it and that server's address (Rules.ServerKey). A new profile's key is
    // random. A key saved by a client older than per-server keys (no
    // "keyScheme" 2 in profile.json) is replaced once by a
    // random one and kept only as "retiredKey". That costs no career: those
    // servers knew the player by the old key itself, and servers from
    // protocol 3 on never saw it. Deleting the "key" line makes a new one at the next start:
    // every server then sees a new player. Nothing in the game does that.
    internal sealed class Profile
    {
        public const int NameLength = 24;
        // The project's master server; a new profile starts with it. "masters"
        // is set in profile.json only; an empty list there stays empty.
        public const string DefaultMaster = "https://master.navalpromod.org";
        // The same master in plain http, used by older profiles: a
        // profile that has it moves to the one above (Load), which falls back
        // to this one until TLS has worked once on this PC (TlsBook.Moved).
        public const string PlainMaster = "http://master.navalpromod.org:27950";

        public string Name = string.Empty;
        public int Flag;
        public string Key;
        // Keys made since per-server keys (Rules.ServerKey); older ones are replaced at load.
        public const int KeyScheme = 2;
        public string RetiredKey;   // the key an older client used, kept for the player's records only
        public List<string> Masters = new List<string> { DefaultMaster };
        public List<string> Favourites = new List<string>();
        public List<string> History = new List<string>();
        public string LastAddress = string.Empty;
        public JObject Fittings = new JObject();   // hull preset -> {cannons, modules, books, perks: ids by slot, 0 empty; wood: the build's name}
        // Set -> {perks, books}: the legacy per-set loadout. Still sent to
        // older servers; no longer edited.
        public JObject Sets = new JObject();
        // Servers with their own rules: PlaceId -> {preset: fitting}, only the ships the
        // player changed there; the one changed last comes last. The other ships sail
        // there with the player's own loadouts.
        public JObject Places = new JObject();
        public const int MaxPlaces = 50;
        // Demos: each battle recorded, and how many and how much of them is kept (0: no limit).
        public bool DemoRecord = true;
        public int DemoMost = DemoStore.DefaultMost, DemoMegabytes = DemoStore.DefaultMegabytes;
        public TlsBook Tls = new TlsBook();        // servers' TLS ports and key pins (Tls.cs)

        // The official battle sets, in the rotation's order (official_loadouts.json).
        public static string[] OfficialSets
        {
            get
            {
                List<string> ids = new List<string>();
                foreach (OfficialLoadouts.Set set in OfficialLoadouts.Sets) ids.Add(set.Id);
                return ids.Count > 0 ? ids.ToArray() : new[] { "line", "frigates", "coastal" };
            }
        }
        public const int MaxBooks = 5, MaxPerks = 8;

        private static string FilePath { get { return Path.Combine(Log.Folder, "profile.json"); } }

        public static Profile Load()
        {
            Profile profile = new Profile();
            bool retired = false;
            try
            {
                if (File.Exists(FilePath))
                {
                    JObject data = JObject.Parse(File.ReadAllText(FilePath, Encoding.UTF8));
                    profile.Name = data.Value<string>("name") ?? string.Empty;
                    profile.Flag = data.Value<int?>("flag") ?? 0;
                    profile.Key = data.Value<string>("key");
                    profile.RetiredKey = data.Value<string>("retiredKey");
                    JValue scheme = data["keyScheme"] as JValue;
                    bool current = scheme != null && scheme.Type == JTokenType.Integer && (long)scheme == KeyScheme;
                    if (!current && !string.IsNullOrEmpty(profile.Key))
                    {
                        // A key from an older client: retired.
                        profile.RetiredKey = profile.Key;
                        profile.Key = null;
                        retired = true;
                    }
                    profile.LastAddress = data.Value<string>("lastAddress") ?? string.Empty;
                    if (data["masters"] != null) profile.Masters = Strings(data["masters"]);
                    profile.Favourites = Strings(data["favourites"]);
                    profile.History = Strings(data["history"]);
                    profile.Fittings = CleanFittings(data["fittings"] as JObject);
                    profile.Places = CleanPlaces(data["servers"] as JObject);
                    profile.Tls = TlsBook.Parse(data["tls"]);
                    if (data["demos"] is JObject demos)
                    {
                        profile.DemoRecord = demos["record"] == null || demos["record"].Type != JTokenType.Boolean || (bool)demos["record"];
                        profile.DemoMost = Limit(demos["most"], DemoStore.DefaultMost);
                        profile.DemoMegabytes = Limit(demos["megabytes"], DemoStore.DefaultMegabytes);
                    }
                    profile.Sets = data["sets"] is JObject ? CleanSets((JObject)data["sets"]) : CleanSets(OlderSets(data, profile.Fittings));
                    JValue perShip = data["perShip"] as JValue;
                    if (perShip == null || perShip.Type != JTokenType.Boolean || !(bool)perShip) profile.GiveShipsTheirSets();
                }
            }
            catch (Exception exception)
            {
                // Kept for the player to recover (the key is his identity on
                // servers that do not check Steam); a new profile starts.
                Log.Error("profile", exception);
                profile = new Profile();
                try
                {
                    string damaged = FilePath + ".damaged";
                    if (File.Exists(damaged)) File.Delete(damaged);
                    File.Move(FilePath, damaged);
                    Log.Info("profile.json could not be read; kept as profile.json.damaged, a new profile starts");
                }
                catch (Exception moving) { Log.Error("profile keep damaged", moving); }
            }
            if (string.IsNullOrEmpty(profile.Key) || profile.Key.Length < 16)
            {
                profile.Key = NewKey();
                Log.Info(retired ? "client key from an older client replaced by a random one (kept as retiredKey)" : "client key made at random");
                profile.Save();
            }
            profile.SecureMaster();
            return profile;
        }

        // A limit typed by hand may be any whole number; anything else is the usual one.
        private static int Limit(JToken value, int usual)
        {
            return value != null && value.Type == JTokenType.Integer && (long)value >= 0 && (long)value <= int.MaxValue ? (int)value : usual;
        }

        // The project's master over https://, wherever the profile names it.
        private void SecureMaster()
        {
            int at = Masters.IndexOf(PlainMaster);
            if (at >= 0)
            {
                if (Masters.Contains(DefaultMaster)) Masters.RemoveAt(at);
                else Masters[at] = DefaultMaster;
                Save();
                Log.Info("the project's master server is asked over https from now on");
            }
            Tls.Moved(DefaultMaster, PlainMaster);
        }

        // Loadout clicks: written a moment later, once, however many came (SaveSoon, SaveIfDue);
        // Save writes at once and covers what was waiting.
        public const double SaveDelay = 1.0;
        private double saveDue = double.NaN;
        public bool SavePending { get { return !double.IsNaN(saveDue); } }

        // A change worth keeping that need not stop the frame: written SaveDelay after the first one.
        public void SaveSoon(double now) { if (!SavePending) saveDue = now + SaveDelay; }

        // From the frame loop: true when the waiting change was written.
        public bool SaveIfDue(double now)
        {
            if (!SavePending || now < saveDue) return false;
            Save();
            return true;
        }

        // On the way out (Quit, the menu's Exit): nothing waiting is lost.
        public void Flush() { if (SavePending) Save(); }

        public void Save()
        {
            saveDue = double.NaN;
            try
            {
                JObject data = new JObject();
                data["name"] = Name;
                data["flag"] = Flag;
                data["key"] = Key;
                data["keyScheme"] = KeyScheme;
                if (!string.IsNullOrEmpty(RetiredKey)) data["retiredKey"] = RetiredKey;
                data["lastAddress"] = LastAddress;
                data["masters"] = new JArray(Masters.ToArray());
                data["favourites"] = new JArray(Favourites.ToArray());
                data["history"] = new JArray(History.ToArray());
                data["perShip"] = true;
                data["demos"] = new JObject { { "record", DemoRecord }, { "most", DemoMost }, { "megabytes", DemoMegabytes } };
                // Fittings and Sets are written as they stand, never put inside "data": a token given a parent
                // stays in it, so each later Save and Loadouts() would copy every loadout (Newtonsoft copies a
                // token that has one). Same text as data.ToString() with them inside.
                StringWriter text = new StringWriter(CultureInfo.InvariantCulture);
                using (JsonTextWriter writer = new JsonTextWriter(text) { Formatting = Formatting.Indented })
                {
                    writer.WriteStartObject();
                    foreach (JProperty field in data.Properties()) field.WriteTo(writer);
                    writer.WritePropertyName("fittings"); Fittings.WriteTo(writer);
                    writer.WritePropertyName("sets"); Sets.WriteTo(writer);
                    writer.WritePropertyName("servers"); Places.WriteTo(writer);
                    writer.WritePropertyName("tls"); Tls.ToJson().WriteTo(writer);
                    writer.WriteEndObject();
                }
                string temporary = FilePath + ".tmp";
                File.WriteAllText(temporary, text.ToString(), Encoding.UTF8);
                // One step, so a crash never leaves the player without a profile.
                if (File.Exists(FilePath)) File.Replace(temporary, FilePath, null);
                else File.Move(temporary, FilePath);
            }
            catch (Exception exception) { Log.Error("profile save", exception); }
        }

        // The name a server with its own rules has in Places: its address as dialled, always with
        // the port. The player's own Offline / LAN game is one place whatever its port; null: no address.
        public static string PlaceId(string address, int defaultPort, bool own)
        {
            string host;
            int port;
            if (own) return OwnGame;
            if (!Rules.Address(address, defaultPort, out host, out port)) return null;
            return (host.IndexOf(':') >= 0 ? "[" + host + "]" : host).ToLowerInvariant() + ":" + port.ToString(CultureInfo.InvariantCulture);
        }
        public const string OwnGame = "own game";

        // The loadouts sent with a join. At a place (PlaceId) the ships changed there go as they were left there.
        public JObject Loadouts(string place = null)
        {
            JObject fittings = (JObject)Fittings.DeepClone(), there = place != null ? Places[place] as JObject : null;
            if (there != null)
                foreach (JProperty ship in there.Properties())
                    if (fittings[ship.Name] != null || fittings.Count < MaxFittings) fittings[ship.Name] = ship.Value.DeepClone();
            foreach (string set in OfficialSets) Set(set);   // an older server gives a set left out the first books it finds
            // Copies: the join's body must not change with a loadout edited while it is sent.
            return new JObject(new JProperty("perShip", true), new JProperty("fittings", fittings), new JProperty("sets", Sets.DeepClone()));
        }

        // One ship's modules, books or perks ("modules", "books", "perks").
        public List<int> Fitted(string preset, string kind)
        {
            List<int> ids = new List<int>();
            JObject fitting = Fittings[preset] as JObject;
            JArray list = fitting != null ? fitting[kind] as JArray : null;
            if (list != null) foreach (JToken id in list) ids.Add(id.Value<int>());
            return ids;
        }

        public void Fit(string preset, string kind, List<int> ids)
        {
            if (!PresetName(preset) || (Fittings[preset] == null && Fittings.Count >= MaxFittings)) return;
            JObject fitting = Fittings[preset] as JObject;
            if (fitting == null) Fittings[preset] = fitting = new JObject();
            fitting[kind] = new JArray(ids.ToArray());
        }

        // The name of the ship's wood (OfficialLoadouts.Woods); null: not chosen.
        public string Wood(string preset) { return Text(Within(Fittings, preset, "wood")); }

        public void FitWood(string preset, string key)
        {
            if (!SetName(key) || !PresetName(preset) || (Fittings[preset] == null && Fittings.Count >= MaxFittings)) return;
            JObject fitting = Fittings[preset] as JObject;
            if (fitting == null) Fittings[preset] = fitting = new JObject();
            fitting["wood"] = key;
        }

        // From books and perks per battle set to per ship: each ship gets its
        // set's, a ship of two sets those of the first that has any. The books
        // in an older fitting were a copy of the set's of that day.
        private void GiveShipsTheirSets()
        {
            foreach (JProperty entry in Fittings.Properties()) { JObject fitting = (JObject)entry.Value; fitting.Remove("books"); fitting.Remove("perks"); }
            foreach (OfficialLoadouts.Set set in OfficialLoadouts.Sets)
            {
                JObject kit = Sets[set.Id] as JObject;
                if (kit == null) continue;
                foreach (OfficialLoadouts.Ship ship in set.Ships)
                    foreach (string kind in new[] { "books", "perks" })
                        if (((JArray)kit[kind]).Count > 0 && Fitted(ship.Preset, kind).Count == 0)
                        {
                            List<int> ids = new List<int>();
                            foreach (JToken id in (JArray)kit[kind]) ids.Add(id.Value<int>());
                            Fit(ship.Preset, kind, ids);
                        }
            }
        }

        // One set's older loadout, made (empty) if missing.
        private JObject Set(string set)
        {
            JObject kit = Sets[set] as JObject;
            if (kit == null) Sets[set] = kit = new JObject();
            if (!(kit["perks"] is JArray)) kit["perks"] = new JArray();
            if (!(kit["books"] is JArray)) kit["books"] = new JArray();
            return kit;
        }

        // Before 0.2: perks per ship class and books in each hull's fitting.
        // The first perk list and the first books carry over, to every set.
        private static JObject OlderSets(JObject data, JObject fittings)
        {
            JObject sets = new JObject();
            JArray perks = PerkList(data["perks"]), books = FirstBooks(fittings);
            if (perks.Count == 0 && books.Count == 0) return sets;
            foreach (string set in OfficialSets)
                sets[set] = new JObject(new JProperty("perks", perks.DeepClone()), new JProperty("books", books.DeepClone()));
            return sets;
        }

        private static JArray PerkList(JToken value)
        {
            if (value is JArray) return (JArray)value.DeepClone();
            JObject byClass = value as JObject;
            if (byClass != null)
                foreach (JProperty entry in byClass.Properties())
                    if (entry.Value is JArray && ((JArray)entry.Value).Count > 0) return (JArray)entry.Value.DeepClone();
            return new JArray();
        }

        // Before 0.2 books were kept in each hull's fitting: the first with any carries over.
        private static JArray FirstBooks(JObject fittings)
        {
            foreach (JProperty entry in fittings.Properties())
            {
                JArray books = entry.Value is JObject ? entry.Value["books"] as JArray : null;
                if (books == null) continue;
                foreach (JToken book in books)
                    if (book.Type == JTokenType.Integer && book.Value<long>() != 0) return (JArray)books.DeepClone();
            }
            return new JArray();
        }

        public const int MaxFittings = 200, MaxSets = 16, MaxIds = 32, MaxPresetName = 64, MaxSetName = 32;

        // What the player changed in a lobby: the server's equipment replies
        // for one ship in one set, before and after. Only the slots that
        // differ are taken, so what that server leaves off a ship is not lost,
        // and only ids are read from it. False: nothing to learn; true: learnt, for the caller to save.
        // asked: the call "after" answers. Only what it asked for is taken, so a server can't change
        // a loadout by itself: a poll, a look at a ship or another ship's answer teaches nothing.
        public bool Learn(JObject before, JObject after, JObject asked)
        {
            if (before == null || after == null || asked == null || Text(asked["preset"]) != Text(after["equipmentPreset"])) return false;
            string preset = Text(after["equipmentPreset"]), set = Text(Within(after, "loadout", "set"));
            if (!PresetName(preset) || Text(before["equipmentPreset"]) != preset || set == null || Text(Within(before, "loadout", "set")) != set) return false;
            bool changed = false;
            foreach (string kind in new[] { "cannons", "modules", "books" })
            {
                JArray was = Ids(Within(before, "equipment", "values", kind)), now = Ids(Within(after, "equipment", "values", kind));
                if (was == null || now == null) continue;
                if (kind == "cannons") { if (asked["cannonMode"] == null) continue; }
                else now = Asked(was, now, Ids(Within(asked, "values", kind)));
                if (JToken.DeepEquals(was, now)) continue;
                Fit(preset, kind, kind == "cannons" ? List(now) : BrowserRules.Learn(Fitted(preset, kind), List(was), List(now)));   // a battery is chosen whole
                changed = true;
            }
            JArray had = Ids(Within(before, "perks", "selected")), has = Among(Ids(Within(after, "perks", "selected")), Ids(asked["perks"]));
            if (had != null && has != null && !JToken.DeepEquals(had, has))
            {
                List<int> perks = BrowserRules.LearnPerks(Fitted(preset, "perks"), List(had), List(has), OfficialLoadouts.OffersPerk);
                if (perks.Count > MaxIds) perks.RemoveRange(MaxIds, perks.Count - MaxIds);
                Fit(preset, "perks", perks);
                changed = true;
            }
            string wood = Text(Within(after, "equipment", "wood"));
            if (SetName(wood) && Text(asked["wood"]) == wood && Text(Within(before, "equipment", "wood")) != null && Text(Within(before, "equipment", "wood")) != wood)
            {
                FitWood(preset, wood);
                changed = true;
            }
            // Written by the caller, a moment later (SaveSoon): this runs on the main thread on every fit in a lobby.
            return changed;
        }

        // The same change, at a server with its own rules: learnt for that place only. A ship changed there
        // for the first time starts from the player's own loadout, which stays as it is.
        public bool LearnAt(string place, JObject before, JObject after, JObject asked)
        {
            if (place == null || after == null) return false;
            string preset = Text(after["equipmentPreset"]);
            if (!PresetName(preset)) return false;
            JObject there = Places[place] as JObject ?? new JObject();
            if (there[preset] == null && there.Count >= MaxFittings) return false;
            JToken from = there[preset] ?? Fittings[preset];
            Profile page = new Profile();
            if (from != null) page.Fittings[preset] = from.DeepClone();
            JArray perks = Ids(Within(from, "perks")), wanted = asked != null ? Ids(asked["perks"]) : null;
            if (!page.Learn(before, after, asked)) return false;
            // Perks have no slots, and a server may take fewer than the player has. Learn adds the player's
            // own it was not showing, and next time one of those would sail in the place of a perk taken off
            // here. So here: what this server kept ("saved"), of the perks asked for and the player's own.
            JArray saved = Ids(Within(after, "saved", "perks"));
            if (wanted != null && saved != null)
            {
                if (perks != null) foreach (JToken perk in perks) wanted.Add(perk);
                page.Fittings[preset]["perks"] = Among(saved, wanted);
            }
            there = (JObject)there.DeepClone();
            there[preset] = page.Fittings[preset].DeepClone();
            Places.Remove(place);
            Places[place] = there;   // last: the most recent
            while (Places.Count > MaxPlaces) Places.First.Remove();
            return true;
        }

        private static JObject CleanPlaces(JObject given)
        {
            JObject places = new JObject();
            if (given == null) return places;
            foreach (JProperty entry in given.Properties())
            {
                string name = entry.Name == OwnGame ? OwnGame : PlaceId(entry.Name, 0, false);
                JObject fittings = CleanFittings(entry.Value as JObject);
                if (name != entry.Name || fittings.Count == 0) continue;
                places[name] = fittings;
                if (places.Count > MaxPlaces) places.First.Remove();
            }
            return places;
        }

        // The slots as the server has them now, but only the changes the player asked for (or a slot
        // emptied, where the server refused the item); any other slot as it was.
        private static JArray Asked(JArray was, JArray now, JArray asked)
        {
            JArray slots = new JArray();
            for (int i = 0; i < now.Count; i++)
            {
                long before = i < was.Count ? (long)was[i] : 0, given = (long)now[i];
                bool wanted = asked != null && i < asked.Count && (long)asked[i] != before;
                slots.Add(wanted && (given == (long)asked[i] || given == 0) ? given : before);
            }
            return slots;
        }

        // The ids that are also in "allowed", each once; null if either is missing.
        private static JArray Among(JArray ids, JArray allowed)
        {
            if (ids == null || allowed == null) return null;
            HashSet<long> left = new HashSet<long>();
            foreach (JToken id in allowed) left.Add((long)id);
            JArray among = new JArray();
            foreach (JToken id in ids) if (left.Remove((long)id)) among.Add((long)id);
            return among;
        }

        private static JToken Within(JToken token, params string[] path)
        {
            foreach (string step in path) { JObject inside = token as JObject; token = inside != null ? inside[step] : null; }
            return token;
        }

        private static List<int> List(JArray ids)
        {
            List<int> list = new List<int>();
            foreach (JToken id in ids) list.Add(id.Value<int>());
            return list;
        }

        // A ship preset's name as the game has it ("Surprise", "BrigMR",
        // "Diana (i)"): letters, digits, spaces and _ - ' . ( ), at most 64.
        public static bool PresetName(string name)
        {
            if (string.IsNullOrEmpty(name) || name.Length > MaxPresetName || name.Trim() != name) return false;
            foreach (char c in name)
                if (!(char.IsLetterOrDigit(c) || c == ' ' || "_-'.()".IndexOf(c) >= 0)) return false;
            return true;
        }

        // A battle set's id, as rulesets name them ("line", "frigates", "coastal").
        public static bool SetName(string name)
        {
            if (string.IsNullOrEmpty(name) || name.Length > MaxSetName) return false;
            foreach (char c in name)
                if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
            return true;
        }

        // A list of item ids (0: an empty slot), at most MaxIds; null otherwise.
        private static JArray Ids(JToken token)
        {
            JArray given = token as JArray;
            if (given == null || given.Count > MaxIds) return null;
            JArray ids = new JArray();
            foreach (JToken item in given)
            {
                if (item.Type != JTokenType.Integer) return null;
                long id;
                try { id = (long)item; }
                catch (OverflowException) { return null; }
                if (id < 0 || id > int.MaxValue) return null;
                ids.Add(id);
            }
            return ids;
        }

        // {cannons, modules, books, perks}: lists of ids; {wood}: a name; nothing else; null otherwise.
        private static JObject CleanFitting(JToken token)
        {
            JObject given = token as JObject;
            if (given == null || given.Count == 0 || given.Count > 5) return null;
            JObject fitting = new JObject();
            foreach (JProperty kind in given.Properties())
            {
                if (kind.Name == "wood")
                {
                    if (!SetName(Text(kind.Value))) return null;
                    fitting["wood"] = Text(kind.Value);
                    continue;
                }
                if (kind.Name != "cannons" && kind.Name != "modules" && kind.Name != "books" && kind.Name != "perks") return null;
                JArray ids = Ids(kind.Value);
                if (ids == null) return null;
                fitting[kind.Name] = ids;
            }
            return fitting;
        }

        // profile.json's fittings and sets: the well-formed ones, a bounded number.
        private static JObject CleanFittings(JObject given)
        {
            JObject fittings = new JObject();
            if (given == null) return fittings;
            foreach (JProperty entry in given.Properties())
            {
                JObject fitting = CleanFitting(entry.Value);
                if (PresetName(entry.Name) && fitting != null && fittings.Count < MaxFittings) fittings[entry.Name] = fitting;
            }
            return fittings;
        }

        private static JObject CleanSets(JObject given)
        {
            JObject sets = new JObject();
            if (given == null) return sets;
            foreach (JProperty entry in given.Properties())
            {
                JObject kit = entry.Value as JObject;
                if (!SetName(entry.Name) || kit == null || sets.Count >= MaxSets) continue;
                JObject clean = new JObject();
                clean["perks"] = Ids(kit["perks"]) ?? new JArray();
                clean["books"] = Ids(kit["books"]) ?? new JArray();
                sets[entry.Name] = clean;
            }
            return sets;
        }

        private static string Text(JToken token)
        {
            JValue value = token as JValue;
            return value != null && value.Type == JTokenType.String ? (string)value : null;
        }

        public void Remember(string address)
        {
            History.Remove(address);
            History.Insert(0, address);
            if (History.Count > 20) History.RemoveRange(20, History.Count - 20);
            LastAddress = address;
            Save();
        }

        public static string CleanName(string value)
        {
            if (value == null) return string.Empty;
            StringBuilder name = new StringBuilder();
            foreach (char c in value)
            {
                if (char.IsControl(c) || ",:=\\".IndexOf(c) >= 0) continue;
                if (c == ' ' && (name.Length == 0 || name[name.Length - 1] == ' ')) continue;
                name.Append(c);
            }
            string text = name.ToString().Trim();
            return text.Length > NameLength ? text.Substring(0, NameLength) : text;
        }

        private static List<string> Strings(JToken token)
        {
            List<string> values = new List<string>();
            JArray array = token as JArray;
            if (array == null) return values;
            foreach (JToken item in array)
            {
                string value = item.Type == JTokenType.String ? (string)item : null;
                if (!string.IsNullOrEmpty(value) && !values.Contains(value)) values.Add(value);
            }
            return values;
        }

        private static string NewKey()
        {
            byte[] bytes = new byte[32];
            RandomNumberGenerator.Create().GetBytes(bytes);   // not IDisposable in .NET 3.5
            return Encode(bytes);
        }

        private static string Encode(byte[] bytes)
        {
            const string alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
            StringBuilder key = new StringBuilder(bytes.Length);
            foreach (byte b in bytes) key.Append(alphabet[b & 63]);
            return key.ToString();
        }
    }
}
