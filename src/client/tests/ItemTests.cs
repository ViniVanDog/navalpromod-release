using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Reflection;

namespace Promod.Client
{
    // ItemRules: how the client's item list becomes the lobby's. On a small
    // made-up list, so it runs without game data; tools/item_audit.py checks
    // the real one against the lobby and the battle server.
    internal static partial class Program
    {
        private static ItemRules.Item Module(long id, string name, bool notUsed = false)
        {
            return new ItemRules.Item { Id = id, Name = name, NotUsed = notUsed, Kind = ItemRules.Kind.Module };
        }

        private static ItemRules.Item Cannon(long id, string name, bool notUsed = false)
        {
            return new ItemRules.Item { Id = id, Name = name, NotUsed = notUsed, Kind = ItemRules.Kind.Cannon };
        }

        private static List<ItemRules.Item> SampleItems()
        {
            return new List<ItemRules.Item>
            {
                Module(1, "Rum Rations - S"), Module(2, "Rum Rations - M"), Module(3, "Rum Rations - L"),
                Module(4, "Two Sizes - S"), Module(5, "Two Sizes - M"),
                Module(6, "Twice - S"), Module(7, "Twice - S"), Module(8, "Twice - M"), Module(9, "Twice - L"),
                Module(10, "Retired - S"), Module(11, "Retired - M"), Module(12, "Retired - L", true),
                Module(13, "Plain upgrade"), Module(14, "Old lesson", true),
                new ItemRules.Item { Id = 20, Name = "Old book", NotUsed = true, Kind = ItemRules.Kind.Book },
                new ItemRules.Item { Id = 21, Name = "Some ship - S", Kind = ItemRules.Kind.Other },
                Cannon(30, "24pd Blomefield"), Cannon(31, "24pd Blomefield Elite", true),
                Cannon(32, "9pd Elite", true), Cannon(33, "6pd"), Cannon(34, "6pd"), Cannon(35, "6pd Elite", true),
                Cannon(36, "4pd", true), Cannon(37, "4pd Elite", true),
            };
        }

        private const string SampleTsv =
            "# a comment\n" +
            "lootclass\t1\t0.5\n" +
            "module\t1\t900\t1\t23\t0\t0\t1\t500\t0\t1\t0\tmodule:crew\tExtra Rum\tMore rum\r\n" +
            "modifier\t1\tDECK_ALL\t1\t1\t0.0\t-2.5\tCANNON_RELOAD_TIME:0,MARINES_LEVEL:1\n" +
            "modifier\t1\tNONE\t0\t0\t0.05000000074505806\t1e-1\tSHIP_MAX_SPEED:0\n" +
            "module\t14\t901\t0\t0\t0\t3\t4\t800\t1\t0\t1\t-\tLesson\t-\n" +
            "book\t20\t14\t20000\t0\tbook:crew\tA Lesson\n" +
            "admiralty\t77\t1\t2\t3\t4\tnot for Promod\n";

        private static void ItemChecks()
        {
            SizedNames();
            ItemRules.Plan plan = ItemRules.Make(SampleItems(), SampleTsv);
            Check("only a family with one active copy of each size", "Rum Rations:1,2,3",
                  string.Join(";", plan.Families.Select(f => f.Name + ":" + f.Small + "," + f.Kept + "," + f.Large)));
            Check("an Elite gun needs one active regular gun", "30<31", string.Join(";", plan.Elites.Select(p => p.Kept + "<" + p.Elite)));
            Check("restored modules", "1 Extra Rum;14 Lesson", string.Join(";", plan.Modules.Select(m => m.Id + " " + m.Name)));
            ItemRules.RestoredModule rum = plan.Modules[0], lesson = plan.Modules[1];
            Check("a restored module's kind", "1 23 0 0 1", string.Join(" ", rum.ModuleType, rum.PermanentType, rum.ModuleLevel, rum.Limitation, rum.UpgradeGroup));
            Check("price, stack of at least one, trade", "500 1 True", string.Join(" ", rum.BasePrice, rum.MaxStack, rum.NotTradeable));
            Check("category and text, no carriage return", "module:crew|More rum", rum.SortingGroup + "|" + rum.Description);
            Check("shown or a book's lesson", "False True", rum.Hidden + " " + lesson.Hidden);
            Check("a dash is empty text", "|", lesson.SortingGroup + "|" + lesson.Description);
            Check("hull limit", 3, lesson.Limitation);
            Check("effects kept with their module, in order", "2 0", rum.Modifiers.Count + " " + lesson.Modifiers.Count);
            Check("an effect's slot", "DECK_ALL True 1", rum.Modifiers[0].Slot + " " + rum.Modifiers[0].SlotHidden + " " + rum.Modifiers[0].Multiplication);
            Check("several effects on one value", "CANNON_RELOAD_TIME:False,MARINES_LEVEL:True",
                  string.Join(",", rum.Modifiers[0].Mappings.Select(m => m.Name + ":" + m.Hidden)));
            Check("effect values", true, rum.Modifiers[0].Percentage == -2.5f && rum.Modifiers[1].Absolute == 0.05f && rum.Modifiers[1].Percentage == 0.1f);
            Check("restored book", "20 14 A Lesson", plan.Books[0].Id + " " + plan.Books[0].Module + " " + plan.Books[0].Name);

            // Anything that does not fit throws before a single change is made.
            Refused("an item still in use", "module\t13\t1\t1\t0\t0\t0\t0\t1\t1\t0\t0\t-\tX\t-\n", "13 is not an unused module");
            Refused("the M copy a family keeps", "module\t2\t1\t1\t0\t0\t0\t0\t1\t1\t0\t0\t-\tX\t-\n", "2 is not an unused module");
            Refused("an item this game lacks", "module\t999\t1\t1\t0\t0\t0\t0\t1\t1\t0\t0\t-\tX\t-\n", "999 is not an unused module");
            Refused("an item of another kind", "module\t31\t1\t1\t0\t0\t0\t0\t1\t1\t0\t0\t-\tX\t-\n", "31 is not an unused module");
            Refused("the same item twice", SampleTsv + "module\t1\t1\t1\t0\t0\t0\t0\t1\t1\t0\t0\t-\tX\t-\n", "twice");
            Refused("a short row", "module\t1\t1\n", "needs 15 fields, has 3");
            Refused("a number that is not one", "module\tone\t1\t1\t0\t0\t0\t0\t1\t1\t0\t0\t-\tX\t-\n", "nostalgia_items.tsv");
            Refused("an effect without its flag", SampleTsv + "modifier\t1\tNONE\t0\t0\t0\t0\tSHIP_MAX_SPEED\n", "bad effect");
            Refused("effects for a module with no row", SampleTsv + "modifier\t3\tNONE\t0\t0\t0\t0\tSHIP_MAX_SPEED:0\n", "module 3");
            Refused("a book that is in use", SampleTsv + "book\t13\t14\t1\t0\t-\tX\n", "13 is not an unused book");
            Refused("a book that teaches a gun", SampleTsv.Replace("book\t20\t14", "book\t20\t30"), "not a module");
            Refused("an empty file", "", "no modules");

            // The file built into the loader, whole.
            string tsv;
            using (var reader = new StreamReader(Assembly.GetExecutingAssembly().GetManifestResourceStream("nostalgia_items.tsv"))) tsv = reader.ReadToEnd();
            var carriers = new List<ItemRules.Item>();
            foreach (string[] row in tsv.Split('\n').Select(line => line.Split('\t')))
                if (row[0] == "module") carriers.Add(Module(long.Parse(row[1]), "unused", true));
                else if (row[0] == "book") carriers.Add(new ItemRules.Item { Id = long.Parse(row[1]), NotUsed = true, Kind = ItemRules.Kind.Book });
            ItemRules.Plan shipped = ItemRules.Make(carriers, tsv);
            Check("the shipped file: modules, books, effects", "107 27 303",
                  shipped.Modules.Count + " " + shipped.Books.Count + " " + shipped.Modules.Sum(m => m.Modifiers.Count));
            var icons = File.ReadAllLines(Path.Combine(Environment.GetEnvironmentVariable("PROMOD_LOADER_SOURCES") ?? "../loader", "../uiexport/item_icons.tsv"))
                .Where(line => line.Length > 0 && line[0] != '#').Select(line => long.Parse(line.Split('\t')[0])).ToList();
            Check("an icon for every restored item shown", "",
                  string.Join(",", shipped.Modules.Where(m => !m.Hidden).Select(m => m.Id).Except(icons).Concat(icons.Except(shipped.Modules.Select(m => m.Id)))));

            // The offer the full audit pinned (tools/item_audit.py), as far as it
            // can be checked without game data: restored items by their restored
            // names, and no size copy offered.
            var pinned = new HashSet<KeyValuePair<long, string>>();   // every place in every set
            string offer = Path.Combine(Environment.GetEnvironmentVariable("PROMOD_LOADER_SOURCES") ?? "../loader", "../../server/tests/offered_items.json");
            foreach (var kind in Newtonsoft.Json.Linq.JObject.Parse(File.ReadAllText(offer)).Properties())
                foreach (var place in ((Newtonsoft.Json.Linq.JObject)kind.Value).Properties())
                    foreach (var item in ((Newtonsoft.Json.Linq.JObject)place.Value).Properties()) pinned.Add(new KeyValuePair<long, string>(long.Parse(item.Name), (string)item.Value));
            Check("the pinned offer is there", true, pinned.Count > 40);
            Check("the pinned offer names restored items as restored", "",
                  string.Join(",", pinned.Where(p => shipped.Modules.Any(m => m.Id == p.Key && m.Name.Trim() != p.Value.Trim())).Select(p => p.Value)));
            Check("no S, M or L copy in the pinned offer", "",
                  string.Join(",", pinned.Where(p => ItemRules.SizedName(p.Value, out _, out _)).Select(p => p.Value)));

            Check("the server's name is ours", true, ItemRules.Same("Extra Rum", "Extra Rum"));
            Check("spaces around a name do not matter", true, ItemRules.Same("Extra Rum ", "Extra Rum"));
            Check("another item's name does", false, ItemRules.Same("Master Rum Rations - S", "Extra Rum"));
            Check("an item the client lacks", false, ItemRules.Same(null, "Extra Rum"));
            Check("a server that sends no name is not checked", true, ItemRules.Same("Extra Rum", null));
        }

        private static void SizedNames()
        {
            foreach (var (name, expected) in new[]
            {
                ("Rum Rations - S", "Rum Rations|S"), ("Rum  Rations -L ", "Rum Rations|L"), ("Rum-M", "Rum|M"), ("A - B - M", "A - B|M"),
                ("Rum Rations", null), ("Rum Rations - XL", null), ("Rum S", null), ("S", null), ("", null), (null, null), ("Bow figure - Thor", null),
            })
                Check("sized name \"" + name + "\"", expected, ItemRules.SizedName(name, out string family, out char size) ? family + "|" + size : null);
        }

        private static void Refused(string what, string tsv, string why)
        {
            string error = null;
            try { ItemRules.Make(SampleItems(), tsv); }
            catch (InvalidDataException refused) { error = refused.Message; }
            Check("refuses " + what, true, error != null && error.Contains(why));
        }

        // dev/run_proton.sh: the game's first argument is always the name of a
        // configuration, or no battle works (Client.exe takes a flag for one).
        private static void ProtonLauncher()
        {
            if (OperatingSystem.IsWindows()) return;
            string folder = Path.Combine(Path.GetTempPath(), "promod-launcher-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(folder);
            try
            {
                string proton = Path.Combine(folder, "proton");
                File.WriteAllText(proton, "#!/bin/sh\nshift 2\necho \"args: $*\"\n");
                File.SetUnixFileMode(proton, UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute);
                string script = Path.Combine(Environment.GetEnvironmentVariable("PROMOD_LOADER_SOURCES") ?? "../loader", "../dev/run_proton.sh");
                foreach (var (given, expected) in new[]
                {
                    ("", "args: "), ("-screen-fullscreen 0", "args: dev -screen-fullscreen 0"),
                    ("local -screen-fullscreen 0", "args: local -screen-fullscreen 0"),
                })
                {
                    var start = new ProcessStartInfo("bash") { RedirectStandardOutput = true };
                    foreach (string argument in new[] { script, folder }.Concat(given.Split(' ', StringSplitOptions.RemoveEmptyEntries))) start.ArgumentList.Add(argument);
                    start.Environment["PROTON"] = proton;
                    using Process run = Process.Start(start);
                    string last = run.StandardOutput.ReadToEnd().TrimEnd('\n').Split('\n').Last();
                    run.WaitForExit();
                    Check("run_proton.sh \"" + given + "\"", expected, last);
                }
            }
            finally { Directory.Delete(folder, true); }
        }
    }
}
