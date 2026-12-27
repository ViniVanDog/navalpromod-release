using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text.RegularExpressions;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // Everything a host can tune, for the Offline / LAN page. What the player
    // changes is kept apart ("changes": a ruleset.json with only the changed
    // values, plus a "server" section for server.cfg) and laid over the public
    // or match ruleset when the server starts. The server checks it all again;
    // e2e_local.py checks that this table and the server's own agree.
    // No Unity in this file: the tests compile it.
    internal static class LocalRules
    {
        internal enum Kind { Whole, Number, Switch, Pick, Text }

        internal sealed class Option
        {
            public string Section, Key, Label;    // Label: its text, in lang/
            public Kind Kind;
            public double Low, High;
            public bool Above;                    // more than Low, not Low itself
            public string Default = "";           // when neither the ruleset nor the draft rules say
            public string Blank;                  // what an empty box means when there is no such value: a text in lang/
            public string[] Values, Texts;        // of a Pick
            public string Id { get { return Section + "." + Key; } }
        }

        internal const string Server = "server", Format = "format", Sailing = "sailing", Battle = "battle", Sets = "sets", Items = "items";
        internal static readonly string[] Bases = { "public", "match" };
        internal static readonly string[] SetIds = { "line", "frigates", "coastal" };
        internal static readonly string[] Guns = { "medium", "long", "navy", "blomefield", "congreve", "carronade", "obusier" };
        internal const string Fallback = "fallback";
        internal const int MostShips = 25, Rates = 7;
        internal const double MostFactor = 3;
        internal const int MostFactors = 200;      // in a whole ruleset (ruleset.cpp kMaxItems)
        internal const string Offered = "offered";

        internal static readonly Option[] Options =
        {
            Text(Server, "name", "local.opt_name", 48, "local.your_name"), Text(Server, "motd", "local.opt_motd", 200, "local.none"),
            Whole(Server, "port", "local.opt_port", 1024, 65000, "", "local.automatic"), Whole(Server, "max_players", "local.opt_max_players", 2, 64, "", "local.automatic"),
            Whole(Server, "players_per_ip", "local.opt_players_per_ip", 0, 64, "1"), Whole(Server, "connections_per_ip", "local.opt_connections_per_ip", 0, 256, "16"),
            Whole(Server, "ready_up_timeout", "local.opt_ready_up_timeout", 0, 3600, "120"),
            Switch(Server, "visitors_watch", "local.opt_visitors_watch", "false"), Text(Server, "networks", "local.opt_networks", 200, "local.none"),

            Whole(Format, "minPerTeam", "local.opt_min_per_team", 1, 25, ""), Switch(Format, "readyUp", "local.opt_ready_up", ""),
            Switch(Format, "autoGrow", "local.opt_auto_grow", "false"),
            Number(Format, "roundMinutes", "local.opt_round_minutes", 1, 60, ""), Number(Format, "intermission", "local.opt_intermission", 3, 300, ""),
            Number(Format, "voteSeconds", "local.opt_vote_seconds", 0, 120, "15"),
            Number(Format, "banSeconds", "local.opt_ban_seconds", 5, 300, "30"), Number(Format, "pickSeconds", "local.opt_pick_seconds", 5, 300, "20"),
            Number(Format, "freePickSeconds", "local.opt_free_pick_seconds", 5, 900, "60"), Number(Format, "claimSeconds", "local.opt_claim_seconds", 5, 300, "15"),
            Number(Format, "loadoutSeconds", "local.opt_loadout_seconds", 30, 900, "180"), Switch(Format, "hiddenBans", "local.opt_hidden_bans", "false"),
            Pick(Format, "banner", "local.opt_banner", "rotating", new[] { "captain", "rotating" }, new[] { "local.one_captain", "local.new_captain" }),
            Pick(Format, "banOrder", "local.opt_ban_order", "first", new[] { "first", "interleaved" }, new[] { "local.before_picks", "local.between_picks" }),

            Pick(Sailing, "model", "local.opt_model", "", new[] { "nostalgia", "legacy" }, new[] { "local.nostalgia", "local.legacy" }),
            Above(Sailing, "heelScale", "local.opt_heel", 10, ""), Above(Sailing, "sailRateScale", "local.opt_sail_rate", 10, ""),
            Above(Battle, "floodingScale", "local.opt_flooding", 10, ""), Above(Battle, "leakRepairScale", "local.opt_leak_repair", 100, "2.5"),
            Number(Battle, "leakRepairStopped", "local.opt_leak_repair_stopped", 1, 20, "3"), Above(Battle, "cannonFlightScale", "local.opt_flight", 5, ""),
            Above(Battle, "cannonDispersionScale", "local.opt_dispersion", 2, ""), Number(Battle, "fireChanceScale", "local.opt_fire", 0, 10, ""),
            Whole(Battle, "repairUses", "local.opt_repairs", 0, 100, ""), Whole(Battle, "engageSeconds", "local.opt_engage_seconds", 0, 1800, "180"),
            Whole(Battle, "engageGrace", "local.opt_engage_grace", 0, 1800, "300"), Whole(Battle, "engageDamage", "local.opt_engage_damage", 0, 20, "2"),
            Whole(Battle, "mercy", "local.opt_mercy", 0, 5, "3"),
            Pick(Battle, "daylight", "local.opt_daylight", "sweep", new[] { "sweep", "hold" }, new[] { "local.sun_moves", "local.sun_holds" }),
            Switch(Battle, "spawnRandom", "local.opt_spawn_random", "true"), Number(Battle, "spawnDistanceMin", "local.opt_distance_min", 100, 5000, "400"),
            Number(Battle, "spawnDistanceMax", "local.opt_distance_max", 100, 5000, "800"), Number(Battle, "spawnGapMin", "local.opt_gap_min", 1.5, 10, "2"),
            Number(Battle, "spawnGapMax", "local.opt_gap_max", 1.5, 10, "3"), Number(Battle, "spawnAngle", "local.opt_angle", 0, 90, "45"),

            Number(Battle, "botSkill", "local.opt_bot_skill", 0, 1, "0.7"), Number(Battle, "botSkillSpread", "local.opt_bot_spread", 0, .5, "0.1"),
            Whole(Battle, "botMaxOnPlayer", "local.opt_bot_max", 0, 25, "0"), Switch(Battle, "botRepairs", "local.opt_bot_repairs", "false"),
            Switch(Battle, "botMatchAim", "local.opt_bot_match", "true"), Number(Battle, "botMaxMiss", "local.opt_bot_miss", 0, .2, "0.02"),
        };

        // Of one battle set, as the page shows them. The size and the ships of
        // each rate have buttons of their own (SetSize, SetShips), so do guns.
        // The Battle Rating limits and how many of the same ship a team may
        // bring are left to the server, which fits them to the size: chosen
        // by hand they are how a server ends up refusing to start.
        internal static readonly Option[] SetOptions =
        {
            Pick(Sets, "pickMode", "local.opt_pick_mode", "draft", new[] { "draft", "free" }, new[] { "local.draft", "local.free" }),
            Whole(Sets, "bansPerTeam", "local.opt_bans", 0, 6, ""), Whole(Sets, "upgradeSlots", "local.opt_upgrades", 0, 3, "3"),
            Whole(Sets, "bookSlots", "local.opt_books", 0, 5, "5"), Whole(Sets, "perkSlots", "local.opt_perks", 0, 5, "5"),
        };
        private static readonly Option Size = Whole(Sets, "teamSize", "", 1, MostShips, "5");

        private static Option Text(string section, string key, string label, int most, string blank) { return new Option { Blank = blank, Section = section, Key = key, Label = label, Kind = Kind.Text, High = most }; }
        private static Option Switch(string section, string key, string label, string without) { return new Option { Section = section, Key = key, Label = label, Kind = Kind.Switch, Default = without }; }
        private static Option Whole(string section, string key, string label, double low, double high, string without, string blank = null) { return new Option { Blank = blank, Section = section, Key = key, Label = label, Kind = Kind.Whole, Low = low, High = high, Default = without }; }
        private static Option Number(string section, string key, string label, double low, double high, string without, string blank = null) { return new Option { Blank = blank, Section = section, Key = key, Label = label, Kind = Kind.Number, Low = low, High = high, Default = without }; }
        private static Option Above(string section, string key, string label, double high, string without) { return new Option { Section = section, Key = key, Label = label, Kind = Kind.Number, High = high, Above = true, Default = without }; }
        private static Option Pick(string section, string key, string label, string without, string[] values, string[] texts) { return new Option { Section = section, Key = key, Label = label, Kind = Kind.Pick, Default = without, Values = values, Texts = texts }; }

        // -- one value -----------------------------------------------------------

        // What was typed or chosen, as the ruleset holds it; false: not a value this option takes.
        internal static bool Read(Option option, string typed, out JToken value)
        {
            value = null;
            string text = (typed ?? "").Trim();
            if (option.Kind == Kind.Text)
            {
                value = LocalGame.Value(text, (int)option.High);
                return option.Key != "networks" || Networks((string)value);
            }
            if (option.Kind == Kind.Switch) { value = text == "true"; return text == "true" || text == "false"; }
            if (option.Kind == Kind.Pick) { value = text; return Array.IndexOf(option.Values, text) >= 0; }
            double number;
            if (!double.TryParse(text.Replace(',', '.'), NumberStyles.AllowDecimalPoint | NumberStyles.AllowLeadingSign, CultureInfo.InvariantCulture, out number)) return false;
            if (double.IsNaN(number)) return false;
            if (option.Above ? number <= option.Low : number < option.Low) return false;
            if (number > option.High || option.Kind == Kind.Whole && number != Math.Floor(number)) return false;
            if (number == Math.Floor(number)) value = (long)number; else value = number;
            return true;
        }

        // 30.0.0.0/8 or 203.0.113.7, with commas between them: what the server takes.
        private static bool Networks(string text)
        {
            const string part = "(25[0-5]|2[0-4][0-9]|1?[0-9]?[0-9])", one = part + @"(\." + part + @"){3}(/([89]|[12][0-9]|3[0-2]))?";
            return text.Length == 0 || Regex.IsMatch(text, "^" + one + "( *, *" + one + ")*$");
        }

        internal static string Show(JToken value)
        {
            if (value == null || value.Type == JTokenType.Null) return "";
            if (value.Type == JTokenType.Boolean) return (bool)value ? "true" : "false";
            return value.Type == JTokenType.Float ? ((double)value).ToString("0.####", CultureInfo.InvariantCulture) : value.ToString();
        }

        // -- the changes -----------------------------------------------------------

        internal static JToken At(JObject from, params string[] path)
        {
            JToken at = from;
            foreach (string step in path)
            {
                JObject parent = at as JObject;
                at = parent != null ? parent[step] : null;
                if (at == null) return null;
            }
            return at;
        }

        // null takes the value out, and any section left empty by it.
        internal static void Put(JObject into, JToken value, params string[] path)
        {
            if (path.Length == 1)
            {
                if (value == null) into.Remove(path[0]); else into[path[0]] = value;
                return;
            }
            JObject child = into[path[0]] as JObject;
            if (child == null)
            {
                if (value == null) return;
                into[path[0]] = child = new JObject();
            }
            Put(child, value, path.Skip(1).ToArray());
            if (!child.HasValues) into.Remove(path[0]);
        }

        internal static string[] Path(Option option, string set) { return option.Section == Sets ? new[] { Sets, set, option.Key } : new[] { option.Section, option.Key }; }

        // How many values differ from the ruleset started from.
        internal static int Count(JToken changes)
        {
            JObject section = changes as JObject;
            if (section == null) return changes == null ? 0 : 1;
            int count = 0;
            foreach (JProperty each in section.Properties()) count += each.Name == "shipsPerRate" ? 1 : Count(each.Value);
            return count;
        }

        // Saved changes with everything this version cannot take left out.
        // Bans a team the host's settings ask for.
        internal static int Bans(JObject changes, JObject basis, JObject draft, string set)
        {
            Option bans = SetOptions.First(option => option.Key == "bansPerTeam");
            string given = Show(At(changes, Path(bans, set))), own = Own(bans, set, basis, draft);
            return int.Parse(given.Length > 0 ? given : own);
        }

        internal static JObject Clean(JObject saved)
        {
            var kept = new JObject();
            if (saved == null) return kept;
            foreach (Option option in Options) Keep(option, null, saved, kept);
            foreach (string set in SetIds)
            {
                foreach (Option option in SetOptions) Keep(option, set, saved, kept);
                Keep(Size, set, saved, kept);
                JObject ships = At(saved, Sets, set, "shipsPerRate") as JObject, guns = At(saved, Sets, set, "guns") as JObject;
                if (ships != null)
                {
                    int[] given = new int[Rates];
                    for (int rate = 1; rate <= Rates; rate++) given[rate - 1] = Small(ships[rate.ToString()]);
                    if (given.Sum() >= 1 && given.Sum() <= MostShips) Put(kept, ByRate(given), Sets, set, "shipsPerRate");
                }
                if (guns != null)
                    foreach (JProperty gun in guns.Properties())
                        if (gun.Value.Type == JTokenType.String && Array.IndexOf(Guns, (string)gun.Value) >= 0 && (gun.Name == Fallback || IsRate(gun.Name)))
                            Put(kept, gun.Value.DeepClone(), Sets, set, "guns", gun.Name);
                KeepItems(At(saved, Sets, set, Items) as JObject, kept, Sets, set, Items);
            }
            KeepItems(saved[Items] as JObject, kept, Items);
            return kept;
        }

        private static void Keep(Option option, string set, JObject saved, JObject kept)
        {
            JToken value = At(saved, Path(option, set)), read;
            if (value is JValue && Read(option, Show(value), out read) && Show(read).Length > 0) Put(kept, read, Path(option, set));
        }

        private static void KeepItems(JObject items, JObject kept, params string[] path)
        {
            if (items == null) return;
            foreach (JProperty item in items.Properties())
            {
                long id;
                JObject effects = item.Value as JObject;
                if (effects == null || !long.TryParse(item.Name, NumberStyles.None, CultureInfo.InvariantCulture, out id)) continue;
                foreach (JProperty effect in effects.Properties())
                {
                    if (effect.Name == Offered && effect.Value.Type == JTokenType.Boolean) Put(kept, effect.Value.DeepClone(), path.Concat(new[] { item.Name, Offered }).ToArray());
                    bool number = effect.Value.Type == JTokenType.Integer || effect.Value.Type == JTokenType.Float;
                    if (number && (double)effect.Value >= 0 && (double)effect.Value <= MostFactor && Factors(kept) < MostFactors)
                        Put(kept, effect.Value.DeepClone(), path.Concat(new[] { item.Name, effect.Name }).ToArray());
                }
            }
        }

        // Takes out what this game has no item for (another version's settings, or
        // a line edited by hand): the server would refuse to start, and the page
        // has no box to clear it in. effects: the names of an item's effects,
        // null when there is no such item; listed: whether the page offers it.
        // Returns how many values went.
        internal static int DropUnknown(JObject changes, Func<long, ICollection<string>> effects, Func<long, bool> listed)
        {
            int dropped = DropUnknown(changes, effects, listed, Items);
            foreach (string set in SetIds) dropped += DropUnknown(changes, effects, listed, Sets, set, Items);
            return dropped;
        }

        private static int DropUnknown(JObject changes, Func<long, ICollection<string>> effects, Func<long, bool> listed, params string[] path)
        {
            JObject items = At(changes, path) as JObject;
            if (items == null) return 0;
            int dropped = 0;
            foreach (JProperty item in items.Properties().ToList())
            {
                long id = long.Parse(item.Name, CultureInfo.InvariantCulture);
                ICollection<string> known = effects(id);
                foreach (string name in ((JObject)item.Value).Properties().Select(each => each.Name).ToList())
                {
                    if (name == Offered ? listed(id) : known != null && known.Count > 0 && (name == "*" || known.Contains(name))) continue;
                    Put(changes, null, path.Concat(new[] { item.Name, name }).ToArray());
                    dropped++;
                }
            }
            return dropped;
        }

        // Whether players may fit the item: the set's own word, else the one for all ships.
        internal static bool IsOffered(JObject changes, string set, long id)
        {
            JToken own = set.Length == 0 ? null : At(changes, Sets, set, Items, id.ToString(), Offered);
            return (own ?? At(changes, Items, id.ToString(), Offered) ?? true).Value<bool>();
        }

        internal static void Offer(JObject changes, string set, long id, bool on)
        {
            bool without = set.Length == 0 || IsOffered(changes, "", id);
            JToken value = on == without ? null : new JValue(on);
            if (set.Length == 0) Put(changes, value, Items, id.ToString(), Offered); else Put(changes, value, Sets, set, Items, id.ToString(), Offered);
        }

        // How many strengths are changed, of every set: the server takes MostFactors.
        internal static int Factors(JObject changes)
        {
            Func<JObject, int> of = items => items == null ? 0 : items.Properties().Sum(item => ((JObject)item.Value).Properties().Count(effect => effect.Name != Offered));
            return of(changes[Items] as JObject) + SetIds.Sum(set => of(At(changes, Sets, set, Items) as JObject));
        }

        private static bool IsRate(string text) { return text.Length == 1 && text[0] >= '1' && text[0] <= '7'; }
        private static int Small(JToken value) { return value != null && value.Type == JTokenType.Integer ? (int)Math.Max(0, Math.Min(MostShips + 1, (double)value)) : 0; }

        // -- ships and guns by rate --------------------------------------------------

        private static readonly int[] StandardShips = { 2, 2, 1 };

        private static JObject ByRate(int[] ships)
        {
            var given = new JObject();
            for (int rate = 1; rate <= Rates; rate++) if (ships[rate - 1] > 0) given[rate.ToString()] = ships[rate - 1];
            return given;
        }

        // The set's own ships of each rate, first rate first (draft_rules.json).
        internal static int[] OwnShips(JObject draft, string set)
        {
            int[] ships = new int[Rates];
            JArray rates = At(draft, Sets, set, "rates") as JArray;
            for (int i = 0; rates != null && i < rates.Count && i < 3; i++) ships[(int)rates[i] - 1] = StandardShips[i];
            return ships;
        }

        internal static int[] Ships(JObject changes, JObject draft, string set)
        {
            JObject given = At(changes, Sets, set, "shipsPerRate") as JObject;
            if (given == null) return OwnShips(draft, set);
            int[] ships = new int[Rates];
            for (int rate = 1; rate <= Rates; rate++) ships[rate - 1] = Small(given[rate.ToString()]);
            return ships;
        }

        // False: no team that size. The set's own numbers again are no change.
        internal static bool SetShips(JObject changes, JObject draft, string set, int rate, int count)
        {
            int[] ships = Ships(changes, draft, set);
            ships[rate - 1] = count;
            if (count < 0 || ships.Sum() < 1 || ships.Sum() > MostShips) return false;
            PutShips(changes, draft, set, ships);
            return true;
        }

        // In a free pick no ships of each rate means any rate, so there they are always written.
        private static void PutShips(JObject changes, JObject draft, string set, int[] ships)
        {
            Put(changes, null, Sets, set, "teamSize");
            Put(changes, !Free(changes, set) && ships.SequenceEqual(OwnShips(draft, set)) ? null : ByRate(ships), Sets, set, "shipsPerRate");
        }

        // A team of that many ships, by rate: one more ship is one more step
        // of the row. The first five are the set's own team; up to 13 they
        // are the mixes that left the most to choose from in a draft.
        private static readonly Dictionary<string, int[]> Steps = new Dictionary<string, int[]>
        {
            { "line", new[] { 1, 2, 3, 1, 2, 3, 3, 3, 4, 4, 4, 4, 3 } }, { "frigates", new[] { 3, 4, 5, 3, 4, 5, 5, 5, 4, 5, 3, 4, 5 } }, { "coastal", new[] { 5, 6, 7, 5, 6, 5, 6, 7, 6, 7, 5, 6, 7 } },
        };
        private static int[] Mix(string set, int size)
        {
            int[] ships = new int[Rates], steps = Steps[set];
            for (int i = 0; i < size; i++) ships[steps[i % steps.Length] - 1]++;
            return ships;
        }

        // False: no team that size.
        internal static bool SetSize(JObject changes, JObject draft, string set, int size)
        {
            if (size < 1 || size > MostShips) return false;
            if (AnyRate(changes, set)) Put(changes, size == 5 ? null : (JToken)size, Sets, set, "teamSize");
            else PutShips(changes, draft, set, Mix(set, size));
            return true;
        }

        // Bans and picks need to know the rates; a free pick may leave them open.
        internal static void SetFree(JObject changes, JObject draft, string set, bool free)
        {
            if (free == Free(changes, set)) return;
            int size = TeamSize(changes, draft, set);
            bool any = AnyRate(changes, set);
            Put(changes, free ? (JToken)"free" : null, Sets, set, "pickMode");
            if (any) PutShips(changes, draft, set, Mix(set, size));
        }

        internal static void SetAnyRate(JObject changes, JObject draft, string set, bool any)
        {
            if (!Free(changes, set) || any == AnyRate(changes, set)) return;
            int size = TeamSize(changes, draft, set);
            if (!any) { PutShips(changes, draft, set, Mix(set, size)); return; }
            Put(changes, null, Sets, set, "shipsPerRate");
            SetSize(changes, draft, set, size);
        }

        internal static bool Free(JObject changes, string set) { return Show(At(changes, Sets, set, "pickMode")) == "free"; }
        // Free pick of any rate: only then does the team size stand by itself.
        internal static bool AnyRate(JObject changes, string set) { return Free(changes, set) && At(changes, Sets, set, "shipsPerRate") == null; }

        internal static int TeamSize(JObject changes, JObject draft, string set)
        {
            if (!AnyRate(changes, set)) return Ships(changes, draft, set).Sum();
            JToken size = At(changes, Sets, set, "teamSize");
            return size != null ? (int)size : 5;
        }

        // The rates a team of the set has, for the guns.
        internal static List<int> RatesOf(JObject changes, JObject draft, string set)
        {
            int[] ships = Ships(changes, draft, set);
            return Enumerable.Range(1, Rates).Where(rate => ships[rate - 1] > 0).ToList();
        }

        // The guns the rules give that rate when the host says nothing.
        internal static string OwnGuns(JObject draft, string set, string rate)
        {
            if (rate == Fallback) return Show(At(draft, "gunFamilies", Fallback));
            JArray rates = At(draft, Sets, set, "rates") as JArray, guns = At(draft, "gunFamilies", "byRate") as JArray;
            if (rates == null || guns == null || guns.Count == 0) return "";
            int place = 0;
            while (place < rates.Count && (int)rates[place] < rate[0] - '0') place++;
            return Show(guns[Math.Min(place, guns.Count - 1)]);
        }

        // -- ready battle sizes --------------------------------------------------------

        internal static readonly int[] Sizes = { 1, 5, 8, 12, 25 };
        internal const int MostDrafted = 13;   // past this a draft leaves two teams nearly the same ships

        // Makes the set play at that size, the way that suits it: up to 13 ships with bans and picks, a duel or a bigger battle with any ship.
        internal static void Resize(JObject changes, JObject draft, string set, int size)
        {
            foreach (string key in new[] { "teamSize", "shipsPerRate", "pickMode" }) Put(changes, null, Sets, set, key);
            if (size == 1 || size > MostDrafted) Put(changes, "free", Sets, set, "pickMode");
            SetSize(changes, draft, set, size);
        }

        // -- what is shown when nothing is changed ----------------------------------------

        private static readonly Dictionary<string, string[]> InDraft = new Dictionary<string, string[]>
        {
            { "format.banSeconds", new[] { "phaseSeconds", "bans" } }, { "format.pickSeconds", new[] { "phaseSeconds", "pick" } },
            { "format.claimSeconds", new[] { "phaseSeconds", "claim" } }, { "format.loadoutSeconds", new[] { "phaseSeconds", "loadout" } },
            { "format.hiddenBans", new[] { "hiddenBans" } }, { "format.banner", new[] { "banner" } }, { "format.banOrder", new[] { "banOrder" } },
            { "battle.engageSeconds", new[] { "engagement", "seconds" } }, { "battle.engageGrace", new[] { "engagement", "grace" } },
            { "battle.engageDamage", new[] { "engagement", "damage" } }, { "battle.mercy", new[] { "engagement", "mercy" } },
        };

        // The ruleset's own value, else the draft rules', else the server's.
        internal static string Own(Option option, string set, JObject basis, JObject draft)
        {
            JToken value = option.Section == Server ? null : At(basis, Path(option, set));
            string[] inDraft;
            if (value == null && option.Section == Sets) value = option.Key == "bansPerTeam" ? At(draft, Sets, set, "bans", "perTeam") : At(draft, Sets, set, option.Key);
            else if (value == null && InDraft.TryGetValue(option.Id, out inDraft)) value = At(draft, inDraft);
            return value is JValue ? Show(value) : option.Default;
        }

        // -- the ruleset the server reads -----------------------------------------------------

        // basis: rulesets/public or match. The parts that must fit together are
        // made to: a team is as big as its rates say, guns only of rates the
        // set has, no bans in a free pick.
        internal static JObject Document(JObject basis, JObject changes, JObject draft)
        {
            JObject made = (JObject)basis.DeepClone();
            foreach (JProperty section in changes.Properties()) if (section.Name != Server) Lay(made, section);
            // No more captains asked for than the biggest team has seats.
            int most = SetIds.Max(set => TeamSize(changes, draft, set));
            if (most > 0 && Small(At(made, Format, "minPerTeam")) > most) made[Format]["minPerTeam"] = most;
            // The two ends of a range, one of them typed past the other's usual value: the other follows.
            Follow(changes, made, "spawnDistanceMin", "spawnDistanceMax");
            Follow(changes, made, "spawnGapMin", "spawnGapMax");
            JObject sets = made[Sets] as JObject;
            if (sets == null) return made;
            foreach (string set in SetIds)
            {
                JObject mine = sets[set] as JObject;
                if (mine == null) continue;
                JObject changed = new JObject(new JProperty(Sets, new JObject(new JProperty(set, mine.DeepClone()))));
                if (AnyRate(changed, set)) { if (mine["teamSize"] == null) mine["teamSize"] = 5; }
                else if (mine["shipsPerRate"] != null) mine["teamSize"] = Ships(changed, draft, set).Sum();
                else mine.Remove("teamSize");
                if (Free(changed, set)) mine.Remove("bansPerTeam");
                JObject guns = mine["guns"] as JObject;
                if (guns != null)
                {
                    List<int> rates = RatesOf(changed, draft, set);
                    foreach (string rate in guns.Properties().Select(gun => gun.Name).ToList())
                        if (rate != Fallback && !rates.Contains(rate[0] - '0')) guns.Remove(rate);
                    if (!guns.HasValues) mine.Remove("guns");
                }
                if (!mine.HasValues) sets.Remove(set);
            }
            if (!sets.HasValues) made.Remove(Sets);
            return made;
        }

        private static void Follow(JObject changes, JObject made, string low, string high)
        {
            Func<string, double> value = key => (double)(At(made, Battle, key) ?? double.Parse(Options.First(each => each.Key == key).Default, CultureInfo.InvariantCulture));
            if (value(low) <= value(high)) return;
            bool lowTyped = At(changes, Battle, low) != null;
            made[Battle][lowTyped ? high : low] = At(made, Battle, lowTyped ? low : high).DeepClone();
        }

        private static void Lay(JObject over, JProperty change)
        {
            JObject under = over[change.Name] as JObject, given = change.Value as JObject;
            // The ships of each rate are one value: the host's list, whole.
            if (under == null || given == null || change.Name == "shipsPerRate") { over[change.Name] = change.Value.DeepClone(); return; }
            foreach (JProperty each in given.Properties()) Lay(under, each);
        }

        // Room for both teams of the biggest battle, unless the host says how
        // many; never fewer than a round waits for before it starts.
        internal static int Players(JObject changes, JObject draft, ICollection<string> sets, string basis)
        {
            JToken given = At(changes, Server, "max_players"), least = At(changes, Format, "minPerTeam");
            int most = Show(At(changes, Format, "autoGrow")) == "true" ? 2 * MostShips : 16;   // teams that grow need slots to grow into
            foreach (string set in SetIds) if (sets.Count == 0 || sets.Contains(set)) most = Math.Max(most, 2 * TeamSize(changes, draft, set));
            if (given == null) return most;
            int start = Math.Min(least != null ? (int)least : basis == "match" ? 5 : 1, SetIds.Max(set => TeamSize(changes, draft, set)));
            return Math.Max((int)given, 2 * start);
        }
    }
}
