using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text;

namespace Promod.Client
{
    // Client half of the lobby's item catalogue (server/lobby/economy.cpp:
    // install_sized_upgrades, install_elite_cannons, install_nostalgia_items).
    // The lobby and the battle server do not use the game's item list as
    // shipped, so the client must change its own the same way, or the fitting
    // screen shows other names, effects and icons than the ones that sail:
    //   1. an upgrade shipped as " - S", " - M" and " - L" is one upgrade: the
    //      M copy without the suffix, for every hull; S and L are hidden;
    //   2. "24pd Blomefield Elite" gives its stats to "24pd Blomefield";
    //   3. NOSTALGIA's books and upgrades come back on unused ids, hidden S/L
    //      copies among them (server/data/nostalgia_items.tsv, built in).
    // This file only works out the changes; ItemFixes makes them. No Unity
    // here: client/tests checks it without the game, and
    // server/tools/item_audit.py against the lobby and the battle server.
    internal static class ItemRules
    {
        internal enum Kind { Other, Module, Book, Cannon }

        internal sealed class Item
        {
            public long Id;
            public Kind Kind;
            public string Name;
            public bool NotUsed;
        }

        internal sealed class Family { public string Name; public long Kept, Small, Large; }

        internal sealed class ElitePair { public long Kept, Elite; }

        internal sealed class Mapping { public string Name; public bool Hidden; }

        internal sealed class Modifier
        {
            public string Slot;
            public bool SlotHidden;
            public int Multiplication;
            public float Absolute, Percentage;
            public List<Mapping> Mappings = new List<Mapping>();
        }

        internal sealed class RestoredModule
        {
            public long Id;
            public int ModuleType, PermanentType, ModuleLevel, Limitation, UpgradeGroup, BasePrice, MaxStack;
            public bool NotTradeable, Hidden;
            public string SortingGroup, Name, Description;
            public List<Modifier> Modifiers = new List<Modifier>();
        }

        internal sealed class RestoredBook
        {
            public long Id, Module;
            public int BasePrice;
            public bool NotTradeable;
            public string SortingGroup, Name;
        }

        internal sealed class Plan
        {
            public List<Family> Families = new List<Family>();
            public List<ElitePair> Elites = new List<ElitePair>();
            public List<RestoredModule> Modules = new List<RestoredModule>();
            public List<RestoredBook> Books = new List<RestoredBook>();
        }

        // Every change, worked out and checked before any is made: a bad file
        // or an item list this does not fit throws, and nothing is changed.
        internal static Plan Make(IEnumerable<Item> items, string tsv)
        {
            var byId = new Dictionary<long, Item>();
            var order = new List<Item>();
            foreach (Item item in items)
            {
                if (item == null || byId.ContainsKey(item.Id)) continue;
                byId[item.Id] = item;
                order.Add(item);
            }
            var plan = new Plan();
            plan.Families = Families(order);
            plan.Elites = Elites(order);
            var unused = new HashSet<long>();
            foreach (Item item in order) if (item.NotUsed) unused.Add(item.Id);
            foreach (Family family in plan.Families) { unused.Add(family.Small); unused.Add(family.Large); }
            Restored(plan, tsv);
            foreach (RestoredModule module in plan.Modules)
                if (!Is(byId, module.Id, Kind.Module) || !unused.Remove(module.Id))
                    throw new InvalidDataException("restored module " + module.Id + " is not an unused module of this game");
            foreach (RestoredBook book in plan.Books)
            {
                if (!Is(byId, book.Id, Kind.Book) || !unused.Remove(book.Id))
                    throw new InvalidDataException("restored book " + book.Id + " is not an unused book of this game");
                if (!Is(byId, book.Module, Kind.Module))
                    throw new InvalidDataException("restored book " + book.Id + " teaches " + book.Module + ", which is not a module");
            }
            return plan;
        }

        private static bool Is(Dictionary<long, Item> items, long id, Kind kind)
        {
            Item item;
            return items.TryGetValue(id, out item) && item.Kind == kind;
        }

        // "Extra Rum  - S" -> "Extra Rum", 'S'; false without a size.
        internal static bool SizedName(string name, out string family, out char size)
        {
            family = null; size = '\0';
            if (name == null) return false;
            int end = name.Length;
            while (end > 0 && Space(name[end - 1])) end--;
            if (end == 0) return false;
            size = name[end - 1];
            if (size != 'S' && size != 'M' && size != 'L') return false;
            int dash = end - 1;
            while (dash > 0 && Space(name[dash - 1])) dash--;
            if (dash == 0 || name[dash - 1] != '-') return false;
            var text = new StringBuilder();
            for (int i = 0; i < dash - 1; i++)
            {
                if (!Space(name[i])) text.Append(name[i]);
                else if (text.Length > 0 && text[text.Length - 1] != ' ') text.Append(' ');
            }
            family = text.ToString().Trim(' ');
            return true;
        }

        // The C++ lobby's isspace: ASCII only.
        private static bool Space(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

        // Only a family with exactly one active copy of each size.
        private static List<Family> Families(List<Item> items)
        {
            var sizes = new Dictionary<string, List<long>[]>(StringComparer.Ordinal);
            var names = new List<string>();
            foreach (Item item in items)
            {
                string name; char size;
                if (item.Kind != Kind.Module || item.NotUsed || !SizedName(item.Name, out name, out size)) continue;
                List<long>[] copies;
                if (!sizes.TryGetValue(name, out copies))
                {
                    sizes[name] = copies = new[] { new List<long>(), new List<long>(), new List<long>() };
                    names.Add(name);
                }
                copies["SML".IndexOf(size)].Add(item.Id);
            }
            var result = new List<Family>();
            foreach (string name in names)
            {
                List<long>[] copies = sizes[name];
                if (copies[0].Count == 1 && copies[1].Count == 1 && copies[2].Count == 1)
                    result.Add(new Family { Name = name, Small = copies[0][0], Kept = copies[1][0], Large = copies[2][0] });
            }
            return result;
        }

        private const string EliteSuffix = " Elite";

        // The Elite copies are unused in the game's data; only the regular gun
        // has to be active, and the only one of its name.
        private static List<ElitePair> Elites(List<Item> items)
        {
            var regular = new Dictionary<string, List<long>>(StringComparer.Ordinal);
            var elites = new List<Item>();
            foreach (Item item in items)
            {
                if (item.Kind != Kind.Cannon || item.Name == null) continue;
                if (item.Name.EndsWith(EliteSuffix, StringComparison.Ordinal)) { elites.Add(item); continue; }
                if (item.NotUsed) continue;
                List<long> copies;
                if (!regular.TryGetValue(item.Name, out copies)) regular[item.Name] = copies = new List<long>();
                copies.Add(item.Id);
            }
            var result = new List<ElitePair>();
            foreach (Item elite in elites)
            {
                List<long> copies;
                if (regular.TryGetValue(elite.Name.Substring(0, elite.Name.Length - EliteSuffix.Length), out copies) && copies.Count == 1)
                    result.Add(new ElitePair { Kept = copies[0], Elite = elite.Id });
            }
            return result;
        }

        // The tsv's module, modifier and book rows. Its Admiralty and loot rows
        // are the open world's.
        private static void Restored(Plan plan, string tsv)
        {
            var modules = new Dictionary<long, RestoredModule>();
            var modifiers = new List<KeyValuePair<long, Modifier>>();
            foreach (string line in (tsv ?? string.Empty).Split('\n'))
            {
                string row = line.TrimEnd('\r');
                if (row.Length == 0 || row[0] == '#') continue;
                string[] f = row.Split('\t');
                try
                {
                    if (f[0] == "module")
                    {
                        Need(f, 15);
                        var module = new RestoredModule
                        {
                            Id = Int(f[1]), ModuleType = Int(f[3]), PermanentType = Int(f[4]), ModuleLevel = Int(f[5]),
                            Limitation = Int(f[6]), UpgradeGroup = Int(f[7]), BasePrice = Int(f[8]), MaxStack = Math.Max(1, Int(f[9])),
                            NotTradeable = Int(f[10]) != 0, Hidden = Int(f[11]) != 0,
                            SortingGroup = Text(f[12]), Name = f[13], Description = Text(f[14]),
                        };
                        if (modules.ContainsKey(module.Id)) throw new InvalidDataException("module " + module.Id + " twice");
                        modules[module.Id] = module;
                        plan.Modules.Add(module);
                    }
                    else if (f[0] == "modifier")
                    {
                        Need(f, 8);
                        modifiers.Add(new KeyValuePair<long, Modifier>(Int(f[1]), ReadModifier(f)));
                    }
                    else if (f[0] == "book")
                    {
                        Need(f, 7);
                        plan.Books.Add(new RestoredBook
                        {
                            Id = Int(f[1]), Module = Int(f[2]), BasePrice = Int(f[3]), NotTradeable = Int(f[4]) != 0,
                            SortingGroup = Text(f[5]), Name = f[6],
                        });
                    }
                }
                catch (FormatException error) { throw new InvalidDataException("nostalgia_items.tsv: \"" + row + "\": " + error.Message); }
                catch (OverflowException error) { throw new InvalidDataException("nostalgia_items.tsv: \"" + row + "\": " + error.Message); }
            }
            if (plan.Modules.Count == 0) throw new InvalidDataException("nostalgia_items.tsv holds no modules");
            foreach (KeyValuePair<long, Modifier> entry in modifiers)
            {
                RestoredModule module;
                if (!modules.TryGetValue(entry.Key, out module))
                    throw new InvalidDataException("nostalgia_items.tsv: a modifier for module " + entry.Key + ", which has no row");
                module.Modifiers.Add(entry.Value);
            }
        }

        // modifier <module> <slot> <slot hidden> <Multiplication> <Absolute> <Percentage> <effect:hidden,...>
        private static Modifier ReadModifier(string[] f)
        {
            var result = new Modifier
            {
                Slot = f[2], SlotHidden = Int(f[3]) != 0, Multiplication = Int(f[4]),
                Absolute = float.Parse(f[5], NumberStyles.Float, CultureInfo.InvariantCulture),
                Percentage = float.Parse(f[6], NumberStyles.Float, CultureInfo.InvariantCulture),
            };
            foreach (string mapping in f[7].Split(','))
            {
                if (mapping.Length == 0) continue;
                int colon = mapping.LastIndexOf(':');
                if (colon <= 0) throw new InvalidDataException("nostalgia_items.tsv: bad effect " + mapping);
                result.Mappings.Add(new Mapping { Name = mapping.Substring(0, colon), Hidden = Int(mapping.Substring(colon + 1)) != 0 });
            }
            return result;
        }

        private static void Need(string[] fields, int count)
        {
            if (fields.Length != count)
                throw new InvalidDataException("nostalgia_items.tsv: a '" + fields[0] + "' row needs " + count + " fields, has " + fields.Length);
        }

        private static int Int(string value) { return int.Parse(value, NumberStyles.AllowLeadingSign, CultureInfo.InvariantCulture); }

        private static string Text(string value) { return value == "-" ? string.Empty : value; }

        // -- the safety net -----------------------------------------------------

        // Whether the client's item is the one the server names. A server that
        // sends no name is not checked.
        internal static bool Same(string ours, string server)
        {
            return string.IsNullOrEmpty(server) || (ours != null && string.Equals(ours.Trim(), server.Trim(), StringComparison.Ordinal));
        }
    }
}
