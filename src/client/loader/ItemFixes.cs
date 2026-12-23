using System;
using System.Collections.Generic;
using System.IO;
using UnityEngine;

namespace Promod.Client
{
    // Makes ItemRules' changes in the game's item list, once per list, before
    // the browser opens. ItemScales sits on top of these values, so it must be
    // off then (it only ever is on inside a server session).
    internal static class ItemFixes
    {
        internal const string DataName = "nostalgia_items.tsv";

        private static ItemTemplateDB installed, failed;

        internal static void TryInstall()
        {
            ItemTemplateDB templates = ItemTemplateDB.Instance;
            if (templates == null || templates == installed || templates == failed) return;
            try
            {
                string tsv;
                using (Stream data = typeof(ItemFixes).Assembly.GetManifestResourceStream(DataName))
                {
                    if (data == null) throw new InvalidDataException(DataName + " was not built in");
                    using (var reader = new StreamReader(data)) tsv = reader.ReadToEnd();
                }
                ItemRules.Plan plan = ItemRules.Make(Describe(templates.ItemTemplates), tsv);
                int icons = Apply(plan, templates.ItemTemplates, ItemIcons.Load());
                installed = templates;
                Log.Info("item list as the servers have it: " + plan.Families.Count + " S/M/L upgrades merged, " + plan.Elites.Count
                    + " Elite cannons merged, " + plan.Modules.Count + " modules and " + plan.Books.Count + " books restored, "
                    + icons + " icons" + (icons == 0 ? " (run the installer again to export them)" : ""));
            }
            catch (Exception error)
            {
                failed = templates;
                Log.Error("the item list could not be matched to the servers'", error);
            }
        }

        // Exact classes, as the lobby's catalogue compares them.
        internal static List<ItemRules.Item> Describe(ItemTemplate[] templates)
        {
            var items = new List<ItemRules.Item>();
            foreach (ItemTemplate template in templates)
            {
                if (ReferenceEquals(template, null)) continue;
                Type type = template.GetType();
                items.Add(new ItemRules.Item
                {
                    Id = template.Id, Name = template.Name, NotUsed = template.NotUsed,
                    Kind = type == typeof(ModuleTemplate) ? ItemRules.Kind.Module
                        : type == typeof(ShipUpgradeBookItemTemplate) ? ItemRules.Kind.Book
                        : type == typeof(CannonTemplate) ? ItemRules.Kind.Cannon : ItemRules.Kind.Other,
                });
            }
            return items;
        }

        // Returns how many restored modules got an icon. Everything is looked up
        // first and the rest only sets fields, so it cannot stop half way. An id in "icons" gets that sprite; a restored module
        // without one shows none rather than the copy's it sits on.
        internal static int Apply(ItemRules.Plan plan, ItemTemplate[] templates, Dictionary<long, Sprite> icons)
        {
            var byId = new Dictionary<long, ItemTemplate>();
            foreach (ItemTemplate template in templates)
                if (!ReferenceEquals(template, null) && !byId.ContainsKey(template.Id)) byId[template.Id] = template;
            var changes = new List<Action>();
            int given = 0;
            // The game names the Bellona74 only "3rd Rate"; the lobby (hulls) calls her this too.
            ItemTemplate unnamed;
            if (byId.TryGetValue(359, out unnamed) && unnamed is ShipTemplate) changes.Add(delegate { unnamed.Name = "Bellona 74"; });
            foreach (ItemRules.Family row in plan.Families)
            {
                ItemRules.Family family = row;
                ModuleTemplate kept = (ModuleTemplate)byId[family.Kept], small = (ModuleTemplate)byId[family.Small], large = (ModuleTemplate)byId[family.Large];
                changes.Add(delegate
                {
                    kept.ModuleLevel = ModuleTemplate.EModuleLevel.Universal;
                    kept.Name = family.Name;
                    // The M copy's icon is marked with an M, the S copy's is plain.
                    if (!ReferenceEquals(small.SmallImage, null)) kept.SmallImage = small.SmallImage;
                    small.NotUsed = small.Hided = true;
                    large.NotUsed = large.Hided = true;
                });
            }
            foreach (ItemRules.ElitePair pair in plan.Elites)
            {
                CannonTemplate kept = (CannonTemplate)byId[pair.Kept], elite = (CannonTemplate)byId[pair.Elite];
                changes.Add(delegate
                {
                    kept.Template = elite.Template; kept.Weight = elite.Weight; kept.ItemWeight = elite.ItemWeight;
                    kept.BasicDamage = elite.BasicDamage; kept.ReloadTime = elite.ReloadTime; kept.ShipModifiers = elite.ShipModifiers;
                    elite.NotUsed = elite.Hided = true;
                });
            }
            foreach (ItemRules.RestoredModule row in plan.Modules)
            {
                ItemRules.RestoredModule source = row;
                ModuleTemplate module = (ModuleTemplate)byId[source.Id];
                ModuleTemplate.ModuleAttributeModifier[] modifiers = source.Modifiers.ConvertAll<ModuleTemplate.ModuleAttributeModifier>(Convert).ToArray();
                Sprite icon = null;
                if (icons != null && icons.TryGetValue(source.Id, out icon)) given++;
                changes.Add(delegate
                {
                    module.ModuleType = (ModuleTemplate.EModuleType)source.ModuleType;
                    module.PermanentType = (ModuleTemplate.EPermanentType)source.PermanentType;
                    module.ModuleLevel = (ModuleTemplate.EModuleLevel)source.ModuleLevel;
                    module.UpgradeGroup = (ModuleTemplate.EUpgradeGroup)source.UpgradeGroup;
                    module.Limitation1_Value = source.Limitation;
                    module.BasePrice = source.BasePrice; module.MaxStack = source.MaxStack;
                    module.NotTradeable = source.NotTradeable; module.NotUsed = false; module.Hided = source.Hidden;
                    module.SortingGroup = source.SortingGroup; module.Name = source.Name; module.Description = source.Description;
                    module.Modifiers = modifiers;
                    // A hidden row is a book's lesson: it keeps the game's icon.
                    if (!source.Hidden || !ReferenceEquals(icon, null)) module.SmallImage = icon;
                });
            }
            foreach (ItemRules.RestoredBook row in plan.Books)
            {
                ItemRules.RestoredBook source = row;
                ShipUpgradeBookItemTemplate book = (ShipUpgradeBookItemTemplate)byId[source.Id];
                ItemTemplateReferenceBase upgrade = new ItemTemplateReferenceBase { TemplateReference = byId[source.Module] };
                changes.Add(delegate
                {
                    book.Upgrade = upgrade; book.BasePrice = source.BasePrice; book.NotTradeable = source.NotTradeable;
                    book.SortingGroup = source.SortingGroup; book.Name = source.Name; book.NotUsed = book.Hided = false;
                });
            }
            foreach (Action change in changes) change();
            return given;
        }

        private static ModuleTemplate.ModuleAttributeModifier Convert(ItemRules.Modifier source)
        {
            return new ModuleTemplate.ModuleAttributeModifier
            {
                Slot = new StringEnum { Value = source.Slot, DoNotDraw = source.SlotHidden },
                Multiplication = (ModuleTemplate.ModuleAttributeModifier.EType)source.Multiplication,
                Absolute = source.Absolute, Percentage = source.Percentage,
                MappingIds = source.Mappings.ConvertAll(m => new StringEnum { Value = m.Name, DoNotDraw = m.Hidden }).ToArray(),
            };
        }
    }
}
