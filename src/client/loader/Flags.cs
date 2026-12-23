using System;
using System.Collections.Generic;
using UnityEngine;

namespace Promod.Client
{
    // The flags the game lets ships fly (Resources Client/Flags/Data/<nation>/<id>),
    // each once, and Promod's own for Portugal (OwnFlags). A captain's flag is nation*1000 + id, or 0 for no flag of his
    // own (the team's, Neutral's plain cloth); the patched FlagController
    // decodes it (PromodClient.FindFlagData). NationalBase + nation, a
    // nation's flag in DesignDB's NationsMap, is an older code for a flag that
    // is also in those folders: still decoded, no longer offered.
    internal static class Flags
    {
        internal sealed class Entry
        {
            public int Code;
            public string Title;
            public string Country;
            public Texture2D Texture;
            public bool National;                        // its country's main flag

            // The cloth alone: the game's 2:1 flag textures have the rope's
            // edge on the left and nothing past 82 % of their width.
            public Rect Cloth
            {
                get { return Texture.width == Texture.height * 2 ? new Rect(.08f, .02f, .74f, .97f) : new Rect(0, 0, 1, 1); }
            }
        }

        internal sealed class Nation
        {
            public int Id;
            public string Name;
            public List<Entry> Flags;
        }

        // 90000 + nation: a national flag. Below the server's 99999 limit,
        // above every nation*1000 + id code.
        internal const int NationalBase = 90000;

        private static List<Nation> nations;
        private static readonly Dictionary<int, FlagDataScriptableObject> national = new Dictionary<int, FlagDataScriptableObject>();

        // A nation's national flag as the game's flag data, or null.
        internal static FlagDataScriptableObject National(int nationId)
        {
            FlagDataScriptableObject flag;
            if (national.TryGetValue(nationId, out flag)) return flag;
            if (DesignDB.Instance == null || DesignDB.Instance.NationsMap == null) return null;
            global::Nation[] list = DesignDB.Instance.NationsMap.Nations;
            if (list == null || nationId < 0 || nationId >= list.Length || list[nationId] == null || list[nationId].Flag == null) return null;
            flag = ScriptableObject.CreateInstance<FlagDataScriptableObject>();
            flag.Id = NationalBase + nationId;
            flag.NationId = nationId;
            flag.Title = NationName(nationId, list[nationId].Name);
            flag.Texture = list[nationId].Flag;
            flag.Enabled = true;
            national[nationId] = flag;
            return flag;
        }

        private static string NationName(int id, string fallback)
        {
            string name = I2.Loc.LocalizationManager.GetTranslation("Nation/Name/" + id);
            return string.IsNullOrEmpty(name) ? fallback : name;
        }

        // The game files its foreign flags under España, France, Pirates and
        // Great Britain, but each one's Description starts with its real
        // country's code ("SE - National", "DE - HRE", "PL - Courland"). The
        // picker shows them under that country (the game's legacy nation
        // slots 6-13 and their names); the code stays the owning folder's,
        // which is what ships and the server decode.
        private static readonly Dictionary<int, string> countryNames = new Dictionary<int, string>
        {
            { 6, "Danmark-Norge" }, { 7, "Sverige" }, { 8, "United States" }, { 10, "Russian Empire" },
            { 11, "Kingdom of Prussia" }, { 12, "Commonwealth of Poland" }, { 13, "China" },
        };

        // Every nation with a flag, foreign flags under their own country. A
        // cloth filed twice (Kronštádt's, under Pirates and Russia) is listed
        // once; nation 0 has no flags of its own.
        internal static List<Nation> All()
        {
            if (nations != null) return nations;
            List<Nation> found = new List<Nation>();
            if (DesignDB.Instance == null || DesignDB.Instance.NationsMap == null) return found;
            global::Nation[] list = DesignDB.Instance.NationsMap.Nations;
            Dictionary<int, Nation> byId = new Dictionary<int, Nation>();
            Func<int, Nation> group = delegate(int id)
            {
                Nation nation;
                if (byId.TryGetValue(id, out nation)) return nation;
                string fallback;
                if (!countryNames.TryGetValue(id, out fallback)) fallback = "Nation " + id;
                bool known = id < list.Length && list[id] != null;
                nation = new Nation { Id = id, Name = NationName(id, known ? list[id].Name : fallback), Flags = new List<Entry>() };
                byId[id] = nation;
                return nation;
            };
            byTexture.Clear();
            for (int id = 1; id < list.Length && id < 90; id++)
            {
                if (list[id] == null) continue;
                foreach (FlagDataScriptableObject flag in Folder(id))
                {
                    if (flag == null || flag.Texture == null || byTexture.ContainsKey(flag.Texture)) continue;
                    byTexture[flag.Texture] = id * 1000 + flag.Id;
                    Nation nation = group(BrowserRules.FlagCountry(flag.Description, id));
                    nation.Flags.Add(new Entry
                    {
                        Code = id * 1000 + flag.Id,
                        Title = BrowserRules.FlagTitle(string.IsNullOrEmpty(flag.Title) ? nation.Name + " " + flag.Id : LocalizationHelper.GetTranslation(flag.Title)),
                        Country = nation.Name,
                        Texture = flag.Texture,
                        National = BrowserRules.NationalFlag(flag.Description),
                    });
                }
            }
            Nation portugal = new Nation { Id = BrowserRules.Portugal, Name = "Portugal", Flags = new List<Entry>() };
            for (int i = 0; i < BrowserRules.PortugalFlags.Length; i++)
            {
                FlagDataScriptableObject flag = OwnFlags.Find(portugal.Id * 1000 + i);
                if (flag == null) continue;
                byTexture[flag.Texture] = portugal.Id * 1000 + i;
                portugal.Flags.Add(new Entry { Code = portugal.Id * 1000 + i, Title = flag.Title, Country = portugal.Name, Texture = flag.Texture, National = i == 0 });
            }
            byId[portugal.Id] = portugal;
            List<int> ids = new List<int>(byId.Keys);
            ids.Sort();
            foreach (int id in ids) if (byId[id].Flags.Count > 0) found.Add(byId[id]);
            nations = found;
            int total = 0;
            foreach (Nation nation in found) total += nation.Flags.Count;
            Log.Info("flags: " + found.Count + " nations, " + total + " flags");
            return nations;
        }

        // Every enabled flag in a nation's folder. The game's FindFlagsData
        // walks ids 0, 1, 2... and stops at the first missing one, but the
        // folders have gaps (España's foreign flags sit at 20-87), so more
        // than half were never seen. Each entry is named by its id; it is
        // loaded through FindFlagData, as ships decode it.
        private static List<FlagDataScriptableObject> Folder(int nationId)
        {
            List<int> ids = new List<int>();
            foreach (FlagDataScriptableObject asset in Resources.LoadAll<FlagDataScriptableObject>("Client/Flags/Data/" + nationId))
            {
                int id;
                if (asset != null && int.TryParse(asset.name, out id) && !ids.Contains(id)) ids.Add(id);
            }
            ids.Sort();
            List<FlagDataScriptableObject> found = new List<FlagDataScriptableObject>();
            foreach (int id in ids)
            {
                FlagDataScriptableObject flag = FlagsData.FindFlagData(nationId, id);
                if (flag != null && flag.Enabled) found.Add(flag);
            }
            return found;
        }

        private static readonly Dictionary<Texture2D, int> byTexture = new Dictionary<Texture2D, int>();

        // No flag of the captain's own: the plain cloth a ship of ours then flies.
        internal static Entry None(string title)
        {
            FlagDataScriptableObject plain = National(0);
            return plain == null ? null : new Entry { Code = 0, Title = title, Texture = plain.Texture };
        }

        // The listed flag for a saved code: an older national code is that
        // nation's own, a second filing the first's; else 0, the plain one.
        internal static int Shown(int code)
        {
            if (code == 0 || DesignDB.Instance == null) return 0;
            if (code >= NationalBase)
            {
                Nation nation = All().Find(each => each.Id == code - NationalBase);
                return nation == null ? 0 : Own(nation).Code;
            }
            All();
            FlagDataScriptableObject flag = PromodClient.FindFlagData(0, code);
            int listed;
            return flag != null && flag.Texture != null && byTexture.TryGetValue(flag.Texture, out listed) ? listed : 0;
        }

        // The flag that stands for a server's country ("DE"), or null.
        internal static Entry OfCountry(string country)
        {
            int slot = BrowserRules.ServerCountry(country);
            Nation nation = slot < 0 ? null : All().Find(each => each.Id == slot);
            return nation == null ? null : Own(nation);
        }

        private static Entry Own(Nation nation) { return nation.Flags.Find(flag => flag.National) ?? nation.Flags[0]; }
    }
}
