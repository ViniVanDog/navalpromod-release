using System;
using System.Collections.Generic;
using System.Globalization;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    internal enum BrowserPage { Servers, Local, Captain, Demos }

    internal enum BrowserDialog { None, ConfirmAuto, JoinLink, Release }

    // The browser's and updater's decisions, without Unity, so the client
    // tests check them (DriverGui, Updater and ItemScales only draw or apply).
    internal static class BrowserRules
    {
        // The window that must be answered first: turning automatic updates
        // on, then a new release (until "Not now" for that version, or
        // "Later" on an installable one).
        public static BrowserDialog Due(bool confirmAuto, string latestVersion, Offer offer, string dismissed, bool postponed)
        {
            return Due(confirmAuto, false, latestVersion, offer, dismissed, postponed);
        }

        // A server link the player opened comes before a release notice: he
        // has just asked for it. Turning automatic updates on is answered first.
        public static BrowserDialog Due(bool confirmAuto, bool joinLink, string latestVersion, Offer offer, string dismissed, bool postponed)
        {
            if (confirmAuto) return BrowserDialog.ConfirmAuto;
            if (joinLink) return BrowserDialog.JoinLink;
            if (latestVersion == null || offer == Offer.None || dismissed == latestVersion) return BrowserDialog.None;
            if (offer == Offer.Install && postponed) return BrowserDialog.None;
            return BrowserDialog.Release;
        }

        // Servers: what the masters list, the favourites, and those joined
        // before while they answer (an old test server on this PC does not
        // linger); "Favourites only" keeps the favourites alone.
        public static bool Shows(string address, bool fromMaster, bool answered, ICollection<string> favourites, ICollection<string> history,
                                 bool favouritesOnly)
        {
            if (favourites.Contains(address)) return true;
            return !favouritesOnly && (fromMaster || (answered && history.Contains(address)));
        }

        // A second click on the same server within this joins it.
        public const float DoubleClickSeconds = .45f;

        public static bool DoubleClick(string lastAddress, float lastAt, string address, float now)
        {
            return lastAddress != null && lastAddress == address && now >= lastAt && now - lastAt <= DoubleClickSeconds;
        }

        // Whether a point (the middle is 0,0; up is +y) lies in a five-pointed
        // star of that radius, one point up.
        public static bool InStar(float x, float y, float radius)
        {
            const double fifth = Math.PI * 2 / 5, inner = .382;   // the inner corners of a regular star
            double distance = Math.Sqrt(x * x + y * y);
            if (distance > radius) return false;
            double angle = Math.Abs(Math.IEEERemainder(Math.Atan2(x, y), fifth));   // from the nearest point, 0 to a tenth of a turn
            // Inside the edge from that point (radius, 0) to the inner corner beside it.
            double cx = radius * inner * Math.Cos(fifth / 2), cy = radius * inner * Math.Sin(fifth / 2);
            double px = distance * Math.Cos(angle), py = distance * Math.Sin(angle);
            return (cx - radius) * py - cy * (px - radius) >= 0;
        }

        // The ship the loadouts show: the one last looked at in the set, else
        // the set's first (its strongest of the highest rate); 0: none.
        public static int ShipOf(List<OfficialLoadouts.Ship> ships, int last)
        {
            return ships.Exists(s => s.Id == last) ? last : ships.Count > 0 ? ships[0].Id : 0;
        }

        // 0 good, 1 fair, 2 poor; -1 not measured.
        public static int PingBand(float milliseconds)
        {
            return milliseconds < 0 ? -1 : milliseconds < 80 ? 0 : milliseconds < 160 ? 1 : 2;
        }

        // Portugal's flags are Promod's own (OwnFlags): a nation number the game
        // has no slot for. A flag's code holds its place here, so new ones go
        // at the end.
        public const int Portugal = 20;
        public static readonly string[] PortugalFlags =
        {
            "Ordem de Cristo", "Portugal 1640", "Portugal 1706", "União Ibérica 1580", "Galeão da Índia",
            "Mercante da Índia", "Mercante do Brasil", "Companhia do Comércio de Pernambuco", "Capitania de Minas Gerais",
            "Maranhão", "Capitania do Rio de Janeiro", "Bandeira da Armada", "Bandeira Triangular", "Província Cisplatina",
            "Província do Rio Grande do Sul", "Estandarte do Príncipe Imperial", "Estandarte Imperial Brasileiro",
        };

        // The game's nation slot whose flag stands for a server's country, or
        // -1: the game has no flag for most (the row shows the code instead).
        private static readonly Dictionary<string, int> serverCountries = new Dictionary<string, int>
        {
            { "ES", 2 }, { "FR", 3 }, { "GB", 4 }, { "NL", 5 }, { "DK", 6 }, { "SE", 7 }, { "US", 8 },
            { "RU", 10 }, { "DE", 11 }, { "PL", 12 }, { "CN", 13 }, { "PT", Portugal },
        };

        public static int ServerCountry(string country)
        {
            int nation;
            return country != null && serverCountries.TryGetValue(country, out nation) ? nation : -1;
        }

        // Of a country's flags, the one the game itself calls national
        // ("US - National"; Britain's is just "National"): a better one than,
        // say, its privateers'.
        public static bool NationalFlag(string description)
        {
            return description == "National" || description != null && description.EndsWith(" - National", StringComparison.Ordinal);
        }

        // A flag's name as listed: the game writes Chris Condent's with a
        // Cyrillic C, which would sort after every other name.
        public static string FlagTitle(string title)
        {
            return (title ?? "").Replace('\u0421', 'C').Trim();
        }

        // The installer's arguments for "Install now": the copy, start the
        // game again, and wait for this game (its process id) to exit first.
        public static string InstallArguments(string copy, int gameProcess)
        {
            return "--update --target \"" + copy.TrimEnd('\\', '/') + "\" --restart --wait-pid " + gameProcess;
        }

        // The game files foreign flags under España, France, Pirates and
        // Great Britain; each Description starts with its real country's code
        // ("SE - National", "DE - HRE"). The picker's tab for it: that
        // country's nation slot (legacy 6-13 included), else the folder's.
        private static readonly Dictionary<string, int> flagCountries = new Dictionary<string, int>
        {
            { "ES", 2 }, { "FR", 3 }, { "VP", 5 }, { "DK", 6 }, { "SE", 7 }, { "US", 8 },
            { "RU", 10 }, { "DE", 11 }, { "PL", 12 }, { "CN", 13 },
        };

        public static int FlagCountry(string description, int folder)
        {
            if (description == null) return folder;
            int dash = description.IndexOf(" - ", StringComparison.Ordinal);
            int country;
            return dash > 0 && flagCountries.TryGetValue(description.Substring(0, dash).Trim(), out country) ? country : folder;
        }

        // A loadout with "id" in slot "at" (0 empties it). An item held in
        // another slot changes places with what was here, and what cannot be
        // fitted with it (clash) goes. Modules and books keep their slots
        // (slot i of the ship), perks (packed) are a plain list.
        public static List<int> Put(IList<int> chosen, int at, int id, int slots, bool packed, Func<int, int, bool> clash)
        {
            List<int> list = new List<int>();
            for (int i = 0; i < slots; i++) list.Add(i < chosen.Count ? chosen[i] : 0);
            if (at >= 0 && at < slots)
            {
                int held = id == 0 ? -1 : list.IndexOf(id);
                if (held >= 0) list[held] = list[at];
                list[at] = id;
                if (id != 0)
                    for (int i = 0; i < slots; i++) if (i != at && list[i] != 0 && clash(list[i], id)) list[i] = 0;
            }
            if (packed) list.RemoveAll(each => each == 0);
            while (list.Count > 0 && list[list.Count - 1] == 0) list.RemoveAt(list.Count - 1);
            return list;
        }

        // The other held items that go when "id" is chosen for slot "at".
        public static List<int> Replaced(IList<int> chosen, int at, int id, Func<int, int, bool> clash)
        {
            List<int> gone = new List<int>();
            for (int i = 0; i < chosen.Count; i++)
                if (i != at && chosen[i] != 0 && chosen[i] != id && clash(chosen[i], id)) gone.Add(chosen[i]);
            return gone;
        }

        // The player's own list after a change in a server's lobby: only the
        // slots the player changed there. What that server left off a ship
        // (it showed the slot empty before and after) stays.
        // As many whole effects as fit in "most" letters, then "…"; the first always.
        public static string FirstEffects(string effects, int most)
        {
            if (effects.Length <= most) return effects;
            int end = effects.IndexOf(EffectSeparator, StringComparison.Ordinal);
            if (end < 0) return effects;
            for (int next = end; next >= 0 && next <= most; next = effects.IndexOf(EffectSeparator, next + 1, StringComparison.Ordinal)) end = next;
            return effects.Substring(0, end) + EffectSeparator + "…";
        }

        // The number in the name Unity gives a drop-down's line ("Item 3: text"), else -1.
        public static int PickedLine(string name)
        {
            int at;
            if (name == null || !name.StartsWith("Item ", StringComparison.Ordinal)) return -1;
            int end = name.IndexOf(':');
            return int.TryParse(end < 0 ? name.Substring(5) : name.Substring(5, end - 5), out at) ? at : -1;
        }

        // A fit's values: the equipment's, with one kind's slots set to "items" (0 past them). A new object;
        // the equipment, which the player's loadouts learn from, is left as it is.
        public static JObject FitValues(JObject equipment, string kind, IList<int> items)
        {
            JObject values = (JObject)equipment["values"].DeepClone();
            JArray slots = values[kind] as JArray;
            if (slots != null) for (int i = 0; i < slots.Count; i++) slots[i] = i < items.Count ? items[i] : 0;
            return values;
        }

        public static List<int> Learn(IList<int> own, IList<int> shown, IList<int> now)
        {
            List<int> list = new List<int>(own);
            for (int i = 0; i < now.Count; i++)
            {
                if ((i < shown.Count ? shown[i] : 0) == now[i]) continue;
                while (list.Count <= i) list.Add(0);
                list[i] = now[i];
            }
            while (list.Count > 0 && list[list.Count - 1] == 0) list.RemoveAt(list.Count - 1);
            return list;
        }

        // The same for perks, which have no slots: what is chosen now, and the
        // player's own ones the server was not showing (offered: a perk the
        // official rules know; another level of one shown is not).
        public static List<int> LearnPerks(IList<int> own, IList<int> shown, IList<int> now, Func<int, bool> offered)
        {
            List<int> list = new List<int>(now);
            foreach (int perk in own) if (!shown.Contains(perk) && !list.Contains(perk) && offered(perk)) list.Add(perk);
            return list;
        }

        // -- a ship's numbers (PromodShipCard) --------------------------------------

        public static string NumberText(float value, bool fine)
        {
            return value.ToString(fine ? "F2" : "F0", CultureInfo.InvariantCulture);
        }

        // "+0.37", "-120"; nothing for a bonus too small to show.
        public static string BonusText(float bonus, bool fine)
        {
            if (Math.Abs(bonus) < .01f) return "";
            return (bonus > 0 ? "+" : "") + NumberText(bonus, fine);
        }

        // BaseShipInfoUUI.GetAttributeModifierInfo: below 1 an absolute change
        // is a share too.
        public static string EffectText(float absolute, float relative)
        {
            bool whole = Math.Abs(absolute) > 1E-05f;
            float amount = whole ? absolute : relative;
            if (Math.Abs(amount) <= 1E-05f) return "";
            bool percent = !whole || Math.Abs(amount) < 1;
            return (amount > 0 ? "+" : "") + Math.Round(percent ? amount * 100f : amount, 2).ToString(CultureInfo.InvariantCulture) + (percent ? "%" : "");
        }

        // The effects of which less is better: the lobby's own list
        // (src/server/lobby/rules.cpp, directions; the tests compare them),
        // and the card's turning inertia.
        private static readonly HashSet<string> lowerIsBetter = new HashSet<string>
        {
            "TurnInertia", "SHIP_TURNING_ACCELERATION_TIME",
            "CANNON_CREW_REQUIRED", "CANNON_DISPERSION_PER100M", "CANNON_DISPERSION_VERTICAL_PER100M", "CANNON_RELOAD_TIME",
            "REPAIR_MODULE_TIME", "RUDDER_HALFTURN_TIME", "SAILING_CREW_REQUIRED", "SHIP_MAX_ROLL_ANGLE",
            "SHIP_REPAIR_ARMOR_CREW_REQUIREMENT", "SHIP_REPAIR_SAIL_CREW_REQUIREMENT", "SHIP_STRUCTURE_LEAKS_PER_SECOND",
            "MAST_DAMAGE_MODIFIER", "PERK_SAIL_DAMAGE_MODIFIER", "PERK_HEEL_DEGREES_MODIFIER", "PERK_EMERGENCY_REPAIR_COOLDOWN_MODIFIER",
            "PERK_MORTAR_RELOAD_TIME_MODIFIER", "PERK_MORTAR_DISPERSION_MODIFIER", "PERK_CARRONADE_DISPERSION_MODIFIER",
            "PERK_REPAIR_REDUCE_TIMER_ARMOR", "PERK_REPAIR_REDUCE_TIMER_SAILS", "PERK_REPAIR_REDUCE_TIMER_CREW",
        };
        private static readonly HashSet<string> higherIsBetter = new HashSet<string>
        {
            "Speed", "TurnRate", "PeakYard", "Crew", "Sides", "Bow", "Stern", "Hull", "Sails", "TotalMasts",
            "ARMOR_THICKNESS", "CANNON_BASIC_DAMAGE", "CANNON_BASIC_PENETRATION", "CANNON_DISPERSION_REDUCTION_SPEED", "CANNON_MAX_ANGLE",
            "CANNON_MIN_ANGLE", "CREW_DAMAGE_RECEIVED_DECREASE_PERCENT", "CREW_TRANSFER_SPEED", "FIREZONE_HORIZONTAL_ROTATION_SPEED",
            "FIREZONE_MAX_HORIZONTAL_ANGLE", "FIRE_DECREASE_RATE", "HOLE_DECREASE_RATE", "MAST_BOTTOM_SECTION_HP", "MAST_MIDDLE_SECTION_HP",
            "MAST_TOP_SECTION_HP", "MAST_PHYSICS_JIB_SAIL_FORCE_BONUS", "MAST_PHYSICS_MAIN_SAIL_FORCE_BONUS",
            "MAST_PHYSICS_SPANKER_SAIL_FORCE_BONUS", "MAST_THICKNESS", "MODULE_BASE_HP", "RAM_DECREASE_RATE", "REPAIR_PERCENT",
            "RHEA_TURN_SPEED", "SAIL_DECREASING_SPEED", "SHIP_ACCELERATION_MODIFIER", "SHIP_MAX_SPEED", "SHIP_PHYSICS_ACC_COEF",
            "SHIP_TURNING_SPEED", "SHIP_TURNING_SPEED_RHEAS", "WATER_PUMP_BAILING", "PERK_PUMP_WATER_BAILING_MODIFIER", "PERK_START_ALL_GUNS_LOADED",
        };

        // 1: more is better, -1: less is, 0: neither, or not known.
        public static int Better(string key)
        {
            return lowerIsBetter.Contains(key) ? -1 : higherIsBetter.Contains(key) ? 1 : 0;
        }

        internal sealed class EffectChange
        {
            public string Key;
            public bool Changed;
            public float Difference;
        }

        // The effects to list: those there now, then (after: a preview, or
        // null) the ones it adds.
        public static List<EffectChange> Compare(List<KeyValuePair<string, float>> before, List<KeyValuePair<string, float>> after)
        {
            List<EffectChange> list = new List<EffectChange>();
            foreach (KeyValuePair<string, float> each in before)
            {
                int at = after == null ? -1 : after.FindIndex(e => e.Key == each.Key);
                float difference = after == null ? 0 : (at >= 0 ? after[at].Value : 0) - each.Value;
                list.Add(new EffectChange { Key = each.Key, Difference = difference, Changed = Math.Abs(difference) > 1E-05f });
            }
            if (after != null)
                foreach (KeyValuePair<string, float> each in after)
                    if (!before.Exists(e => e.Key == each.Key)) list.Add(new EffectChange { Key = each.Key, Difference = each.Value, Changed = true });
            return list;
        }

        // The game's effects text on one line: "Cannons\nReload: -5%\n" reads
        // "Cannons Reload: -5%". Each effect once (the game has one for each
        // mast section); the separator stays at the end of a wrapped line.
        public const string EffectSeparator = "\u00a0\u00a0·  ";
        public static string OneLineEffects(string text)
        {
            List<string> effects = new List<string>();
            string heading = "";
            foreach (string each in (text ?? "").Split('\n'))
            {
                string line = each.Trim();
                if (line.Length == 0) continue;
                if (line.IndexOf(':') < 0) { heading = line + " "; continue; }
                if (!effects.Contains(heading + line)) effects.Add(heading + line);
                heading = "";
            }
            return string.Join(EffectSeparator, effects.ToArray());
        }

        // A server's values for one item: effect (or "*") -> factor, only
        // numbers from 0 to 3 (as the battle server reads the roster).
        public static Dictionary<string, float> Factors(JObject effects)
        {
            Dictionary<string, float> factors = new Dictionary<string, float>();
            if (effects == null) return factors;
            foreach (JProperty effect in effects.Properties())
            {
                if (effect.Value.Type != JTokenType.Float && effect.Value.Type != JTokenType.Integer) continue;
                float factor = effect.Value.Value<float>();
                if (factor >= 0 && factor <= 3) factors[effect.Name] = factor;
            }
            return factors;
        }

        // One game modifier carries several effects with one value: grouped
        // by factor (a named effect over "*", else 1), in the modifier's
        // order, as indices into its effects.
        public static List<KeyValuePair<float, List<int>>> Groups(IList<string> effects, Dictionary<string, float> factors)
        {
            float every;
            bool hasEvery = factors.TryGetValue("*", out every);
            List<KeyValuePair<float, List<int>>> groups = new List<KeyValuePair<float, List<int>>>();
            for (int i = 0; i < effects.Count; i++)
            {
                float factor;
                if (effects[i] == null || !factors.TryGetValue(effects[i], out factor)) factor = hasEvery ? every : 1f;
                int at = groups.FindIndex(g => g.Key == factor);
                if (at < 0) groups.Add(new KeyValuePair<float, List<int>>(factor, new List<int> { i }));
                else groups[at].Value.Add(i);
            }
            return groups;
        }

        // The battle server takes a chat line of this many bytes (kMaxBattleChatBytes).
        public const int ChatBytes = 256;

        // What was typed, as it can be sent: one line, within the server's limit.
        public static string ChatText(string typed)
        {
            string text = Plain(typed);
            while (System.Text.Encoding.UTF8.GetByteCount(text) > ChatBytes)
                text = text.Substring(0, text.Length - (text.Length > 1 && char.IsLowSurrogate(text[text.Length - 1]) ? 2 : 1));
            return text;
        }

        // A received name or line, for the game's rich text: its tags disarmed.
        public static string ChatShown(string text) { return Plain(text).Replace('<', '(').Replace('>', ')'); }

        private static string Plain(string text)
        {
            var plain = new System.Text.StringBuilder();
            foreach (char c in text ?? "") plain.Append(char.IsControl(c) ? ' ' : c);
            return plain.ToString().Trim();
        }
    }
}
