using System;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // The official Promod set, embedded in the loader: each battle set's
    // ships, and for each ship what the official rules offer in its module
    // and book slots and as officer perks. The Loadouts editor shows only
    // these: every server has the same items (rulesets change values, never
    // items), and a server with other rules says in its lobby what it leaves
    // off a ship.
    //
    // official_loadouts.json is written by the server's own rules code
    // (promod-server loadout-pool --write) and the tests fail when it falls
    // behind the rule files, so it never needs editing by hand.
    internal static class OfficialLoadouts
    {
        internal sealed class Set
        {
            public string Id, Label;
            public int? PerkLevel;             // every levelled perk at this level, if the set fixes one
            public List<Ship> Ships = new List<Ship>();   // every hull the set drafts, by rate, the strongest first
        }

        internal sealed class Ship
        {
            public int Id, Rate;      // template id; 1 to 7
            public string Preset;     // the name fittings are kept under
            public List<List<int>> Modules = new List<List<int>>(), Books = new List<List<int>>();   // the choices, slot by slot
            public List<int> Perks = new List<int>();
            public int PerkSlots;
            public List<List<int>> Guns = new List<List<int>>();   // the batteries, in GunPick.Modes' order: a gun per deck
            public List<int> Decks = new List<int>();              // where each deck stands in the gun panel (GunPick)
            public string GunFamily;                               // of the first battery, as the server names it
        }

        // A named pair of frame and planking, as template ids.
        internal sealed class Wood { public string Key; public int Frame, Planking; }

        // Everything in the file.
        internal sealed class Content
        {
            public List<Set> Sets = new List<Set>();
            public Dictionary<int, HashSet<int>> Clashes = new Dictionary<int, HashSet<int>>();
            public List<Wood> Woods = new List<Wood>();
            public string DefaultWood = string.Empty;   // of a ship whose captain chose none
        }

        internal const string Resource = "official_loadouts.json";
        private static Content content;
        private static Content Official { get { return content ?? (content = Read()); } }

        // The battle sets in the rotation's order; empty if the file is missing.
        internal static List<Set> Sets { get { return Official.Sets; } }
        internal static List<Wood> Woods { get { return Official.Woods; } }
        internal static string DefaultWood { get { return Official.DefaultWood; } }

        // The build of this name, else the default one; null without the file.
        internal static Wood WoodOf(string key)
        {
            return Woods.Find(wood => wood.Key == key) ?? Woods.Find(wood => wood.Key == DefaultWood);
        }

        private static readonly string[] WoodOrder = { "fast", "structure", "bow", "broadside", "stern", "thick", "repair", "crew", "leaks" };

        // Where a build stands in the list; unnamed ones last.
        internal static int WoodPlace(string key) { int at = Array.IndexOf(WoodOrder, key); return at < 0 ? WoodOrder.Length : at; }

        // A build this client knows.
        internal static bool IsWood(string key) { return key != null && Woods.Exists(wood => wood.Key == key); }

        internal static Set Find(string id)
        {
            foreach (Set set in Sets) if (set.Id == id) return set;
            return null;
        }

        internal static bool OffersPerk(int id)
        {
            return Sets.Exists(set => set.Ships.Exists(ship => ship.Perks.Contains(id)));
        }

        // Which battery a ship's saved guns are. A ship of two sets can have
        // other guns in each; saved in one, it is the same choice in the other
        // (as in the server's Promod::fitting). 0, the default: none saved.
        internal static int BatteryOf(Ship ship, List<int> saved) { return BatteryOf(Sets, ship, saved); }
        internal static int BatteryOf(List<Set> sets, Ship ship, List<int> saved)
        {
            int at = Battery(ship, saved);
            foreach (Set set in sets)
                foreach (Ship same in set.Ships)
                    if (at < 0 && same.Preset == ship.Preset) at = Battery(same, saved);
            return Math.Max(0, at);
        }
        private static int Battery(Ship ship, List<int> saved)
        {
            return ship.Guns.FindIndex(guns => guns.Count == saved.Count && Same(guns, saved));
        }
        private static bool Same(List<int> a, List<int> b)
        {
            for (int i = 0; i < a.Count; i++) if (a[i] != b[i]) return false;
            return true;
        }

        // A ship's saved items as the Captain tab shows them: an empty slot for
        // one no set offers there any more, as the servers leave it off.
        internal static List<int> StillOffered(string preset, string kind, List<int> saved) { return StillOffered(Sets, preset, kind, saved); }
        internal static List<int> StillOffered(List<Set> sets, string preset, string kind, List<int> saved)
        {
            var offered = new HashSet<int>();
            foreach (Set set in sets)
                foreach (Ship ship in set.Ships)
                {
                    if (ship.Preset != preset) continue;
                    if (kind == "perks") offered.UnionWith(ship.Perks);
                    else foreach (List<int> slot in kind == "modules" ? ship.Modules : ship.Books) offered.UnionWith(slot);
                }
            return kind == "perks" ? saved.FindAll(id => offered.Contains(id)) : saved.ConvertAll(id => offered.Contains(id) ? id : 0);
        }

        // Two items that cannot be on one ship together: two of one kind of
        // module, two books of one name, two levels of one perk.
        internal static bool Clash(int a, int b)
        {
            HashSet<int> others;
            return Official.Clashes.TryGetValue(a, out others) && others.Contains(b);
        }

        internal static Content Parse(string text)
        {
            Content found = new Content();
            JObject document = JObject.Parse(text);
            JObject byId = document["sets"] as JObject;
            JArray order = document["order"] as JArray;
            if (byId == null || order == null || document.Value<int>("schemaVersion") != 2) return found;
            List<List<int>> pools = new List<List<int>>();
            foreach (JToken pool in (document["pools"] as JArray) ?? new JArray()) pools.Add(Numbers(pool));
            foreach (JProperty item in ((document["clashes"] as JObject) ?? new JObject()).Properties())
                found.Clashes[int.Parse(item.Name)] = new HashSet<int>(Numbers(item.Value));
            foreach (JProperty wood in ((document["woods"] as JObject) ?? new JObject()).Properties())
            {
                List<int> pair = Numbers(wood.Value);
                if (pair.Count == 2) found.Woods.Add(new Wood { Key = wood.Name, Frame = pair[0], Planking = pair[1] });
            }
            found.DefaultWood = document.Value<string>("woodDefault") ?? string.Empty;
            foreach (JToken id in order)
            {
                JObject entry = byId[id.Value<string>()] as JObject;
                if (entry == null) continue;
                Set set = new Set { Id = id.Value<string>(), Label = entry.Value<string>("label") ?? id.Value<string>(),
                                    PerkLevel = entry.Value<int?>("perkLevel") };
                foreach (JToken given in (entry["ships"] as JArray) ?? new JArray())
                {
                    Ship ship = new Ship { Id = given.Value<int?>("templateId") ?? 0, Rate = given.Value<int?>("rate") ?? 0, Preset = given.Value<string>("preset"),
                                           PerkSlots = Math.Min(given.Value<int?>("perkSlots") ?? 0, Profile.MaxPerks) };
                    if (ship.Id <= 0 || !Profile.PresetName(ship.Preset)) continue;
                    foreach (int pool in Numbers(given["modules"])) ship.Modules.Add(Pool(pools, pool));
                    foreach (int pool in Numbers(given["books"])) ship.Books.Add(Pool(pools, pool));
                    ship.Perks = Pool(pools, given.Value<int?>("perks") ?? -1);
                    foreach (JToken battery in (given["guns"] as JArray) ?? new JArray()) ship.Guns.Add(Numbers(battery));
                    ship.Decks = Numbers(given["decks"]);
                    ship.GunFamily = given.Value<string>("gunFamily");
                    set.Ships.Add(ship);
                }
                found.Sets.Add(set);
            }
            return found;
        }

        private static List<int> Pool(List<List<int>> pools, int at) { return at >= 0 && at < pools.Count ? pools[at] : new List<int>(); }

        private static List<int> Numbers(JToken list)
        {
            List<int> numbers = new List<int>();
            foreach (JToken number in (list as JArray) ?? new JArray()) numbers.Add(number.Value<int>());
            return numbers;
        }

        private static Content Read()
        {
            try
            {
                using (Stream stream = Assembly.GetExecutingAssembly().GetManifestResourceStream(Resource))
                {
                    if (stream == null) return new Content();
                    using (StreamReader reader = new StreamReader(stream)) return Parse(reader.ReadToEnd());
                }
            }
            catch (Exception) { return new Content(); }
        }
    }
}
