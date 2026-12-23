using System;
using System.Collections;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Reflection.Metadata;
using System.Reflection.Metadata.Ecma335;
using System.Reflection.PortableExecutable;
using System.Runtime.CompilerServices;
using System.Text.Json;
using System.Text.Json.Nodes;

// promod-client-items <Managed folder> <Promod.Client.dll> <item_templates.json> <output.json>
//
// The game's item list, rebuilt from the server's game data as objects of the
// game's own classes; ItemFixes of the built loader (with the tsv built into
// it) changes them as it does in the game. Writes
//   {"shipped": {...}, "fixed": {...}, "icons": [ids given an icon]}
// by item id.
// Only fields are touched, so nothing here needs the engine. Reflection,
// because the loader's classes are internal and the game is not a reference.
internal static class Program
{
    private static readonly string[] Classes = { "ModuleTemplate", "ShipUpgradeBookItemTemplate", "CannonTemplate" };
    private const BindingFlags Any = BindingFlags.Static | BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;

    private static int Main(string[] args)
    {
        string managed = args[0];
        AppDomain.CurrentDomain.AssemblyResolve += (_, wanted) =>
        {
            string name = new AssemblyName(wanted.Name).Name;
            // A patched copy keeps the shipped assembly as .pristine.dll.
            foreach (string file in new[] { name + ".pristine.dll", name + ".dll" })
                if (File.Exists(Path.Combine(managed, file))) return Assembly.LoadFrom(Path.Combine(managed, file));
            return null;
        };
        Assembly loader = Assembly.LoadFrom(Path.GetFullPath(args[1]));
        Assembly game = Assembly.Load("Assembly-CSharp");
        Type itemType = game.GetType("ItemTemplate", true);
        if (!Wired(loader)) return 1;

        var rows = JsonNode.Parse(File.ReadAllText(args[2])).AsArray().Select(r => r.AsObject()).ToList();
        var byId = new Dictionary<long, object>();
        var items = new List<object>();
        foreach (JsonObject row in rows)
        {
            Type type = game.GetType((string)row["__class"], true);
            object item = RuntimeHelpers.GetUninitializedObject(type);
            Fill(item, row);
            items.Add(item);
            byId[(long)row["Id"]] = item;
        }
        // Books point at the module they teach.
        Type reference = game.GetType("ItemTemplateReferenceBase", true);
        foreach (JsonObject row in rows)
            if ((string)row["__class"] == "ShipUpgradeBookItemTemplate" && row["Upgrade"]?["TemplateReference"]?["TemplateId"] is JsonNode id
                && byId.TryGetValue((long)id, out object taught))
            {
                object upgrade = Activator.CreateInstance(reference);
                Set(upgrade, "TemplateReference", taught);
                Set(byId[(long)row["Id"]], "Upgrade", upgrade);
            }
        Array templates = Array.CreateInstance(itemType, items.Count);
        for (int i = 0; i < items.Count; i++) templates.SetValue(items[i], i);

        // A gun's stat sheet, told apart by what the game data says of it.
        var sheets = new Dictionary<object, string>(ReferenceEqualityComparer.Instance);
        foreach (JsonObject row in rows)
            if ((string)row["__class"] == "CannonTemplate" && row["Template"] is JsonNode sheet)
            {
                object made = RuntimeHelpers.GetUninitializedObject(game.GetType("CannonTemplate", true).GetField("Template").FieldType);
                sheets[made] = sheet.ToJsonString();
                Set(byId[(long)row["Id"]], "Template", made);
            }

        // Every item gets an icon object of its own, to follow where it goes.
        Type sprite = itemType.GetField("SmallImage").FieldType;
        var icons = new Dictionary<object, string>(ReferenceEqualityComparer.Instance);
        object Icon(string name) { object s = RuntimeHelpers.GetUninitializedObject(sprite); icons[s] = name; return s; }
        foreach (object item in items) Set(item, "SmallImage", Icon("game:" + Get(item, "Id")));

        JsonObject Dump()
        {
            var result = new JsonObject();
            foreach (object item in items)
                if (Classes.Contains(item.GetType().Name)) result[Convert.ToString(Get(item, "Id"))] = Describe(item, icons, sheets);
            return result;
        }

        JsonObject shipped = Dump();
        string tsv;
        using (Stream data = loader.GetManifestResourceStream("nostalgia_items.tsv") ?? throw new Exception("nostalgia_items.tsv is not built into the loader"))
        using (var reader = new StreamReader(data)) tsv = reader.ReadToEnd();
        Type fixes = loader.GetType("Promod.Client.ItemFixes", true), rules = loader.GetType("Promod.Client.ItemRules", true);
        object plan = rules.GetMethod("Make", Any).Invoke(null, new[] { fixes.GetMethod("Describe", Any).Invoke(null, new object[] { templates }), tsv });
        // The exporter's icons, for every restored item but the hidden ones.
        var given = (IDictionary)Activator.CreateInstance(typeof(Dictionary<,>).MakeGenericType(typeof(long), sprite));
        foreach (object module in (IEnumerable)Get(plan, "Modules"))
            if (!(bool)Get(module, "Hidden")) given[Get(module, "Id")] = Icon("restored:" + Get(module, "Id"));
        int withIcon = (int)fixes.GetMethod("Apply", Any).Invoke(null, new[] { plan, templates, given });
        JsonObject changed = Dump();

        File.WriteAllText(args[3], new JsonObject { ["shipped"] = shipped, ["fixed"] = changed, ["icons"] = withIcon }.ToJsonString());
        Console.WriteLine($"{shipped.Count} modules, books and cannons; {shipped.Count(row => row.Value.ToJsonString() != changed[row.Key].ToJsonString())} changed");
        return 0;
    }

    // The changes below are called here directly; in the game the driver has to
    // call them. Read from the built loader's own code.
    private static bool Wired(Assembly loader)
    {
        Type driver = loader.GetType("Promod.Client.Driver", true), fixes = loader.GetType("Promod.Client.ItemFixes", true);
        // The file itself: GetMethodBody would load every library a method names.
        using var file = new PEReader(File.OpenRead(loader.Location));
        MetadataReader metadata = file.GetMetadataReader();
        bool Calls(MethodBase caller, MethodInfo target)
        {
            if (caller == null) return false;
            int at = metadata.GetMethodDefinition((MethodDefinitionHandle)MetadataTokens.Handle(caller.MetadataToken)).RelativeVirtualAddress;
            byte[] code = at == 0 ? Array.Empty<byte>() : file.GetMethodBody(at).GetILBytes();
            for (int i = 0; i + 4 < code.Length; i++)   // call or callvirt, then the method's token
                if ((code[i] == 0x28 || code[i] == 0x6F) && BitConverter.ToInt32(code, i + 1) == target.MetadataToken) return true;
            return false;
        }
        bool ok = true;
        void Need(MethodBase[] callers, Type type, string method, string why)
        {
            if (callers.Any(caller => Calls(caller, type.GetMethod(method, Any)))) return;
            ok = false;
            Console.Error.WriteLine($"the built loader never calls {type.Name}.{method}: {why}");
        }
        MethodBase[] update = { driver.GetMethod("Update", Any) };
        Need(update, fixes, "TryInstall", "the game would show its own item list, not the servers'");
        Need(new[] { driver }.Concat(driver.GetNestedTypes(Any)).SelectMany(t => t.GetMethods(Any | BindingFlags.DeclaredOnly)).ToArray<MethodBase>(),
            driver, "CheckItems", "a difference from the server would not be logged");
        return ok;
    }

    private static JsonObject Describe(object item, Dictionary<object, string> icons, Dictionary<object, string> sheets)
    {
        var result = new JsonObject { ["class"] = item.GetType().Name };
        foreach (string name in new[] { "Name", "Description", "SortingGroup", "NotUsed", "Hided", "NotTradeable", "BasePrice", "MaxStack", "ItemWeight",
                                        "ModuleType", "PermanentType", "ModuleLevel", "UpgradeGroup", "Limitation1_Value",
                                        "Weight", "BasicDamage", "ReloadTime", "Caliber", "Type" })
        {
            FieldInfo field = item.GetType().GetField(name);
            if (field == null) continue;
            object value = field.GetValue(item);
            result[name] = value switch
            {
                null => null, string s => s, bool b => b ? 1 : 0, float f => (double)f, _ => Convert.ToInt64(value),
            };
        }
        foreach (string name in new[] { "Modifiers", "ShipModifiers" })
            if (item.GetType().GetField(name) is { } field)
                result[name] = new JsonArray(((IEnumerable)field.GetValue(item) ?? Array.Empty<object>()).Cast<object>().Select(Modifier).ToArray());
        if (item.GetType().GetField("Upgrade") is { } taught && taught.GetValue(item) is { } upgrade && Get(upgrade, "TemplateReference") is { } module)
            result["Upgrade"] = Convert.ToInt64(Get(module, "Id"));
        if (item.GetType().Name == "CannonTemplate" && Get(item, "Template") is { } gunSheet) result["Template"] = JsonNode.Parse(sheets[gunSheet]);
        object icon = Get(item, "SmallImage");
        result["icon"] = icon == null ? null : icons[icon];
        return result;
    }

    private static JsonNode Modifier(object modifier) => new JsonObject
    {
        ["slot"] = (string)Get(Get(modifier, "Slot"), "Value"), ["slotHidden"] = (bool)Get(Get(modifier, "Slot"), "DoNotDraw") ? 1 : 0,
        ["multiplication"] = Convert.ToInt64(Get(modifier, "Multiplication")),
        ["absolute"] = (double)(float)Get(modifier, "Absolute"), ["percentage"] = (double)(float)Get(modifier, "Percentage"),
        ["effects"] = new JsonArray(((IEnumerable)Get(modifier, "MappingIds")).Cast<object>()
            .Select(m => (JsonNode)((string)Get(m, "Value") + ":" + ((bool)Get(m, "DoNotDraw") ? 1 : 0))).ToArray()),
    };

    // Plain fields by name; modifiers as the game's own objects. References to
    // other assets are left out.
    private static void Fill(object target, JsonObject row)
    {
        foreach (FieldInfo field in target.GetType().GetFields(BindingFlags.Instance | BindingFlags.Public))
        {
            if (!row.TryGetPropertyValue(field.Name, out JsonNode value) || value == null) continue;
            Type type = field.FieldType;
            if (type == typeof(string)) field.SetValue(target, (string)value);
            else if (type == typeof(bool)) field.SetValue(target, value.GetValueKind() == JsonValueKind.True || (value.GetValueKind() == JsonValueKind.Number && (double)value != 0));
            else if (type == typeof(int)) field.SetValue(target, (int)value);
            else if (type == typeof(float)) field.SetValue(target, (float)(double)value);
            else if (type.IsEnum) field.SetValue(target, Enum.ToObject(type, (int)value));
            else if (type.IsArray && (type.GetElementType()!.Name is "ModuleAttributeModifier" or "StringEnum"))
            {
                JsonArray rows = value.AsArray();
                Array made = Array.CreateInstance(type.GetElementType(), rows.Count);
                for (int i = 0; i < rows.Count; i++)
                {
                    object element = Activator.CreateInstance(type.GetElementType());
                    Fill(element, rows[i].AsObject());
                    made.SetValue(element, i);
                }
                field.SetValue(target, made);
            }
            else if (type.Name == "StringEnum")
            {
                object made = Activator.CreateInstance(type);
                Fill(made, value.AsObject());
                field.SetValue(target, made);
            }
        }
    }

    private static object Get(object target, string field) => target.GetType().GetField(field, Any).GetValue(target);
    private static void Set(object target, string field, object value) => target.GetType().GetField(field, Any).SetValue(target, value);
}
