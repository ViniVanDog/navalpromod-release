using System;
using System.Collections.Generic;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // A server's item values (its ruleset tunes how strong a book, upgrade or
    // perk is; never which ones exist), shown in the game's own screens.
    //
    // Quake's rule: the server is the authority. Its battle server applies
    // these values to every ship; the client only draws. So the client puts
    // the numbers the server sends ("itemScales" in each state reply: item id
    // -> effect, or "*" for every one, -> factor) into the game's item
    // templates while it is on that server, so the port's stat panels and
    // tooltips show what will actually sail, and puts the game's own numbers
    // back when it leaves or the server sends none.
    internal static class ItemScales
    {
        private static readonly Dictionary<ModuleTemplate, ModuleTemplate.ModuleAttributeModifier[]> originals =
            new Dictionary<ModuleTemplate, ModuleTemplate.ModuleAttributeModifier[]>();
        private static JObject applied;   // what is in the templates now; null: the game's own

        // Goes up each time the templates' values change, so what was worked out from them
        // (the fitting lists' effects texts and ship numbers, FittingSlots) is made again.
        internal static int Version { get; private set; }

        // The server's values; null or {} puts the game's own back. Every state reply carries them: the
        // same values (the usual case) are compared in place, not written out as text on each poll.
        internal static void Apply(JObject scales)
        {
            bool none = scales == null || !scales.HasValues;
            if (none ? applied == null : applied != null && JToken.DeepEquals(scales, applied)) return;
            Restore();
            if (none || ItemTemplateDB.Instance == null) return;
            int count = 0;
            foreach (JProperty item in scales.Properties())
            {
                long id;
                JObject effects = item.Value as JObject;
                if (!long.TryParse(item.Name, out id) || effects == null) continue;
                ModuleTemplate module = ItemTemplateDB.Instance.GetItemTemplate(id) as ModuleTemplate;
                if (module == null || module.Modifiers == null) continue;
                Dictionary<string, float> factors = BrowserRules.Factors(effects);
                originals[module] = module.Modifiers;
                module.Modifiers = Scaled(module.Modifiers, factors);
                count++;
            }
            applied = (JObject)scales.DeepClone();
            Version++;
            Log.Info("server item values: " + count + " items tuned");
        }

        internal static void Restore()
        {
            if (applied == null && originals.Count == 0) return;
            foreach (KeyValuePair<ModuleTemplate, ModuleTemplate.ModuleAttributeModifier[]> entry in originals)
                entry.Key.Modifiers = entry.Value;
            originals.Clear();
            applied = null;
            Version++;
        }

        // One modifier can carry several effects with one value: it is split
        // so each effect gets its own factor (a named effect over "*").
        private static ModuleTemplate.ModuleAttributeModifier[] Scaled(ModuleTemplate.ModuleAttributeModifier[] modifiers,
                                                                       Dictionary<string, float> factors)
        {
            List<ModuleTemplate.ModuleAttributeModifier> result = new List<ModuleTemplate.ModuleAttributeModifier>();
            foreach (ModuleTemplate.ModuleAttributeModifier modifier in modifiers)
            {
                if (modifier == null || modifier.MappingIds == null) { result.Add(modifier); continue; }
                List<string> names = new List<string>();
                foreach (StringEnum id in modifier.MappingIds) names.Add(id == null ? null : id.Value);
                foreach (KeyValuePair<float, List<int>> group in BrowserRules.Groups(names, factors))
                {
                    ModuleTemplate.ModuleAttributeModifier copy = (ModuleTemplate.ModuleAttributeModifier)modifier.Clone();
                    copy.MappingIds = group.Value.ConvertAll(i => modifier.MappingIds[i]).ToArray();
                    copy.Absolute = modifier.Absolute * group.Key;
                    copy.Percentage = modifier.Percentage * group.Key;
                    result.Add(copy);
                }
            }
            return result.ToArray();
        }
    }
}
