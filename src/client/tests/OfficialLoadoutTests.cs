using System.Collections.Generic;

namespace Promod.Client
{
    // official_loadouts.json, embedded in the loader (OfficialLoadouts.cs).
    // Its contents are checked against the rules by the server
    // (promod-server loadout-pool --check); here, that the client reads it.
    internal static partial class Program
    {
        private static void OfficialSet()
        {
            List<OfficialLoadouts.Set> sets = OfficialLoadouts.Sets;
            Check("the official set is embedded, its battle sets in the rotation's order", "line frigates coastal",
                  string.Join(" ", Profile.OfficialSets));
            foreach (OfficialLoadouts.Set set in sets)
            {
                Check(set.Id + ": every ship has three module slots, five book slots and five perks to fill, each with choices", true,
                      set.Ships.TrueForAll(s => s.Modules.Count == 3 && s.Books.Count == 5 && s.PerkSlots == 5 && s.Modules.TrueForAll(c => c.Count > 5)
                                                && s.Books.TrueForAll(c => c.Count > 5) && s.Perks.Count > 5));
                Check(set.Id + ": every ship once, by rate, the set's own rates only", set.Id == "line" ? "1 2 3" : set.Id == "frigates" ? "3 4 5" : "5 6 7", Rates(set.Ships));
                Check(set.Id + ": more ships than rates", true, set.Ships.Count > 3 && new HashSet<int>(set.Ships.ConvertAll(s => s.Id)).Count == set.Ships.Count);
                Check(set.Id + ": the ship last looked at is kept, another set's is not", set.Ships[2].Id + " " + set.Ships[0].Id,
                      BrowserRules.ShipOf(set.Ships, set.Ships[2].Id) + " " + BrowserRules.ShipOf(set.Ships, -1));
                Check(set.Id + ": slots within what a profile keeps", true, set.Ships.TrueForAll(s => s.Modules.Count <= Profile.MaxIds && s.Books.Count <= Profile.MaxIds && s.PerkSlots <= Profile.MaxPerks));
            }
            foreach (OfficialLoadouts.Set set in sets)
                Check(set.Id + ": every ship has its three batteries, a gun for every deck", true,
                      set.Ships.TrueForAll(s => s.Decks.Count > 0 && s.Guns.Count == 3 && s.GunFamily != null && s.Guns.TrueForAll(g => g.Count == s.Decks.Count && g.TrueForAll(id => id > 0))));
            var here = new OfficialLoadouts.Ship { Preset = "Two", Guns = new List<List<int>> { new List<int> { 1, 2 }, new List<int> { 1, 3 }, new List<int> { 4, 3 } } };
            var there = new OfficialLoadouts.Ship { Preset = "Two", Guns = new List<List<int>> { new List<int> { 5, 6 }, new List<int> { 5, 3 }, new List<int> { 4, 3 } } };
            var both = new List<OfficialLoadouts.Set> { new OfficialLoadouts.Set { Ships = { here } }, new OfficialLoadouts.Set { Ships = { there } } };
            Check("saved guns: the battery they are, here or in the ship's other set; else the default", "1 2 1 0 0 0",
                  OfficialLoadouts.BatteryOf(both, here, new List<int> { 1, 3 }) + " " + OfficialLoadouts.BatteryOf(both, here, new List<int> { 4, 3 }) + " " + OfficialLoadouts.BatteryOf(both, here, new List<int> { 5, 3 }) + " "
                  + OfficialLoadouts.BatteryOf(both, here, new List<int>()) + " " + OfficialLoadouts.BatteryOf(both, here, new List<int> { 9, 9 }) + " " + OfficialLoadouts.BatteryOf(both, here, new List<int> { 1 }));
            foreach (OfficialLoadouts.Set set in sets)
                Check(set.Id + ": no Fireship, no other upgrade that burns the own ship, no Floating Battery, no Christmas items", true,
                      set.Ships.TrueForAll(s => s.Modules.TrueForAll(c => !c.Exists(id => id == 107 || id == 124 || id == 527 || id == 555 || id == 962 || id == 1118 || id >= 3214 && id <= 3220))));
            string first = sets[0].Ships[0].Preset; int known = sets[0].Ships[0].Modules[0][0], perk = sets[0].Ships[0].Perks[0];
            Check("a saved item no longer offered shows as an empty slot; a perk goes", "0," + known + " " + perk,
                  string.Join(",", OfficialLoadouts.StillOffered(first, "modules", new List<int> { 124, known })) + " " + string.Join(",", OfficialLoadouts.StillOffered(first, "perks", new List<int> { 1, perk })));
            Check("a set without ships shows none", 0, BrowserRules.ShipOf(new List<OfficialLoadouts.Ship>(), 5));
            Check("the two books called Rigging cannot go together, either way round", "True True False",
                  OfficialLoadouts.Clash(203, 205) + " " + OfficialLoadouts.Clash(205, 203) + " " + OfficialLoadouts.Clash(203, 148));
            Check("two plankings cannot go together; a planking and a pump can", "True False", OfficialLoadouts.Clash(961, 3174) + " " + OfficialLoadouts.Clash(961, 1734));
            Check("nine woods, the default among them, each a frame and a planking", "9 broadside True", OfficialLoadouts.Woods.Count + " " + OfficialLoadouts.WoodOf(null).Key + " "
                  + OfficialLoadouts.Woods.TrueForAll(w => w.Frame > 0 && w.Planking > 0 && w.Frame != w.Planking && OfficialLoadouts.WoodPlace(w.Key) < 9));
            Check("a wood by name; an unknown name is the default", "2366+2378 broadside", OfficialLoadouts.WoodOf("fast").Frame + "+" + OfficialLoadouts.WoodOf("fast").Planking
                  + " " + OfficialLoadouts.WoodOf("seasoned").Key);
            Check("a wood this client knows", "True False False", OfficialLoadouts.IsWood("fast") + " " + OfficialLoadouts.IsWood(null) + " " + OfficialLoadouts.IsWood("<b>new"));
            string three = string.Join(BrowserRules.EffectSeparator, new[] { "Speed 1%", "Turn 2%", "Crew 3%" });
            Check("whole effects only, as many as fit; at least the first", three + "|" + three.Replace("Crew 3%", "…") + "|" + three.Substring(0, 8) + BrowserRules.EffectSeparator + "…|Long effect",
                  BrowserRules.FirstEffects(three, three.Length) + "|" + BrowserRules.FirstEffects(three, three.Length - 1) + "|" + BrowserRules.FirstEffects(three, 2) + "|" + BrowserRules.FirstEffects("Long effect", 4));
            Check("the line of a drop-down", "3 12 -1 -1 -1", BrowserRules.PickedLine("Item 3: Bow: a + b") + " " + BrowserRules.PickedLine("Item 12") + " "
                  + BrowserRules.PickedLine("Item") + " " + BrowserRules.PickedLine("Item x: 3") + " " + BrowserRules.PickedLine(null));
            OfficialLoadouts.Content content = OfficialLoadouts.Parse(
                "{\"schemaVersion\": 2, \"woods\": {\"x\": [1, 2], \"short\": [1]}, \"woodDefault\": \"x\", \"order\": [\"b\", \"a\", \"gone\"], \"pools\": [[1, 2], [3], [4, 5]], \"clashes\": {\"1\": [2]}, \"sets\": {"
                + "\"a\": {\"label\": \"A\", \"perkLevel\": 2, \"ships\": [{\"templateId\": 7, \"rate\": 3, \"preset\": \"Seven\", \"modules\": [0, 1], \"books\": [1], \"perks\": 2, \"perkSlots\": 99},"
                + " {\"templateId\": 8, \"preset\": \"<bad>\"}]}, \"b\": {\"perkLevel\": null}}}");
            List<OfficialLoadouts.Set> parsed = content.Sets;
            Check("woods are read; one that is no pair is skipped", "1 x 1 2 x", content.Woods.Count + " " + content.Woods[0].Key + " " + content.Woods[0].Frame + " " + content.Woods[0].Planking + " " + content.DefaultWood);
            Check("sets follow the order; a set the order names but the file lacks is skipped", "b a",
                  parsed.ConvertAll(s => s.Id).Count == 2 ? parsed[0].Id + " " + parsed[1].Id : "?");
            Check("a ship's choices come from the pools; a ship without a proper name is skipped", "1 1,2 3 3 4,5",
                  parsed[1].Ships.Count + " " + string.Join(",", parsed[1].Ships[0].Modules[0]) + " " + string.Join(",", parsed[1].Ships[0].Modules[1]) + " "
                  + string.Join(",", parsed[1].Ships[0].Books[0]) + " " + string.Join(",", parsed[1].Ships[0].Perks));
            Check("perk slots stay within a profile's; the fixed level is read", Profile.MaxPerks + " 2 False", parsed[1].Ships[0].PerkSlots + " " + parsed[1].PerkLevel + " " + parsed[0].PerkLevel.HasValue);
            Check("clashes are read", true, content.Clashes[1].Contains(2));
            Check("another schema version is not read", 0, OfficialLoadouts.Parse("{\"schemaVersion\": 1, \"order\": [], \"sets\": {}}").Sets.Count);
        }

        // The rates in the order they come, one entry per run of ships.
        private static string Rates(List<OfficialLoadouts.Ship> ships)
        {
            List<string> runs = new List<string>();
            foreach (OfficialLoadouts.Ship ship in ships)
                if (runs.Count == 0 || runs[runs.Count - 1] != ship.Rate.ToString()) runs.Add(ship.Rate.ToString());
            return string.Join(" ", runs.ToArray());
        }
    }
}
