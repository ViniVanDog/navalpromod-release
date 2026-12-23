using System.IO.Compression;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using AssetsTools.NET;
using AssetsTools.NET.Extra;
using AssetsTools.NET.Texture;

namespace Promod.UiExport;

// The port scene's fitting screen (ShipEquipmentUUI) and officer-perk panel
// (PerksPanelUUI), copied as data: RectTransforms, uGUI graphics and layouts,
// their sprites, and the slots the lobby fills. Never a port script or a
// serialized callback. The loader rebuilds them (PromodPortPresentation.cs).
public sealed class Exporter : IDisposable
{
    private const string Scene = "Client_Data/level9";   // OpenWorld_Port_UUI_Ex
    private static readonly HashSet<string> Presentation = new()
    {
        "Image", "Text", "HorizontalLayoutGroup", "VerticalLayoutGroup", "GridLayoutGroup",
        "ContentSizeFitter", "LayoutElement", "CanvasGroup", "ScrollRect", "Scrollbar", "Mask", "RectMask2D",
    };

    private readonly AssetsManager manager = new();
    private readonly AssetsFileInstance scene;
    private readonly string sourceSha;
    private readonly Dictionary<(int, long), string> scriptNames = new();

    public Exporter(string game)
    {
        string level = Path.Combine(game, Scene);
        string managed = Path.Combine(game, "Client_Data", "Managed");
        if (!File.Exists(level) || !File.Exists(Path.Combine(managed, "Assembly-CSharp.dll")))
            throw new InvalidOperationException($"{game} is not a Naval Action folder (no {Scene} or Managed/Assembly-CSharp.dll)");
        using (Stream tpk = Assembly.GetExecutingAssembly().GetManifestResourceStream("classdata.tpk")
                            ?? throw new InvalidOperationException("classdata.tpk was not built in"))
            manager.LoadClassPackage(tpk);
        scene = manager.LoadAssetsFile(level, true);
        manager.LoadClassDatabaseFromPackage(scene.file.Metadata.UnityVersion);
        manager.MonoTempGenerator = new MonoCecilTempGenerator(managed);
        sourceSha = Convert.ToHexString(SHA256.HashData(File.ReadAllBytes(level))).ToLowerInvariant();
    }

    public void Dispose() => manager.UnloadAll(true);

    // Both screens and the restored items' icons into <output>; one line each.
    public static string[] ExportAll(string game, string output)
    {
        using var exporter = new Exporter(game);
        var equipment = exporter.Equipment(Path.Combine(output, "Promod.PortEquipment.zip"));
        var perks = exporter.Perks(Path.Combine(output, "Promod.PortPerks.zip"));
        // An icon is worth less than an install: without them the items show none.
        string icons;
        try
        {
            var (written, missing) = ItemIconExport.Export(game, Path.Combine(output, ItemIconExport.FileName));
            icons = $"item icons: {written}" + (missing.Count > 0 ? $", not in this game: {string.Join(", ", missing)}" : "");
        }
        catch (Exception error) { icons = "item icons: not exported: " + error.Message; }
        return new[]
        {
            $"fitting screen: {equipment.nodes} nodes, {equipment.sprites} sprites, slots {equipment.slots}",
            $"perks panel: {perks.nodes} nodes, {perks.sprites} sprites, slots {perks.slots}",
            icons,
        };
    }

    public (int nodes, int sprites, string slots) Equipment(string output) => Dump("ShipEquipmentUUI", output, (refs, components, nodes) =>
    {
        var slots = new JsonObject();
        foreach (var (kind, field) in new[] { ("cannons", "DecksParent"), ("modules", "PersistentModulesParent"), ("books", "LernedUpgradesParent") })
        {
            long group = components[(long)refs[field]!["m_PathID"]!];
            slots[kind] = new JsonArray(nodes.Where(n => n["parent"] is JsonValue p && (long)p == group)
                .Select(n => (JsonNode)JsonValue.Create((long)n["id"]!)).ToArray());
        }
        return slots;
    });

    // PerksPanelUUI.Items: the officer's SelectedPerkItemUUI slots, in order.
    public (int nodes, int sprites, string slots) Perks(string output) => Dump("PerksPanelUUI", output, (refs, components, nodes) =>
        new JsonObject
        {
            ["perks"] = new JsonArray(refs["Items"]!.AsArray()
                .Select(item => (JsonNode)JsonValue.Create(components[(long)item!["m_PathID"]!])).ToArray()),
        });

    private (int, int, string) Dump(string sourceClass, string output,
        Func<JsonObject, Dictionary<long, long>, List<JsonObject>, JsonObject> slotsOf)
    {
        var sprites = new Dictionary<string, (byte[] png, JsonObject info)>();
        var nodes = new List<JsonObject>();
        var components = new Dictionary<long, long>();   // component path id -> its GameObject's

        AssetFileInfo behaviour = scene.file.GetAssetsOfType(AssetClassID.MonoBehaviour)
            .FirstOrDefault(info => ClassOf(info) == sourceClass)
            ?? throw new InvalidOperationException(sourceClass + " not found in " + Scene);
        JsonObject refs = (JsonObject)Json(manager.GetBaseField(scene, behaviour));
        long rootGo = (long)refs["m_GameObject"]!["m_PathID"]!;

        string Sprite(AssetTypeValueField pointer)
        {
            long pathId = pointer["m_PathID"].AsLong;
            if (pathId == 0) return "";
            int fileId = pointer["m_FileID"].AsInt;
            string key = $"{fileId}-{pathId}";
            if (!sprites.ContainsKey(key)) sprites[key] = ExportSprite(manager.GetExtAsset(scene, pointer));
            return key;
        }

        void Visit(long goPathId, long? parent)
        {
            AssetTypeValueField go = manager.GetBaseField(scene, scene.file.GetAssetInfo(goPathId));
            var parts = go["m_Component"]["Array"].Children
                .Select(pair => scene.file.GetAssetInfo(pair["component"]["m_PathID"].AsLong)).ToList();
            AssetFileInfo rect = parts.FirstOrDefault(p => p != null && p.TypeId == (int)AssetClassID.RectTransform);
            if (rect == null) return;
            AssetTypeValueField r = manager.GetBaseField(scene, rect);
            var rectJson = new JsonObject();
            foreach (string key in new[] { "m_AnchorMin", "m_AnchorMax", "m_AnchoredPosition", "m_SizeDelta", "m_Pivot", "m_LocalScale", "m_LocalRotation" })
                rectJson[key] = Json(r[key]);
            var node = new JsonObject
            {
                ["id"] = goPathId, ["name"] = go["m_Name"].AsString,
                ["parent"] = parent.HasValue ? JsonValue.Create(parent.Value) : null,
                ["active"] = go["m_IsActive"].AsBool, ["rect"] = rectJson, ["graphics"] = new JsonArray(),
            };
            nodes.Add(node);
            foreach (AssetFileInfo part in parts)
            {
                if (part == null) continue;
                components[part.PathId] = goPathId;
                string kind = ClassOf(part);
                if (!Presentation.Contains(kind) && kind != "Localize") continue;
                AssetTypeValueField field = manager.GetBaseField(scene, part);
                var data = (JsonObject)Json(field);
                if (kind == "Localize")
                {
                    node["term"] = data["mTerm"]?.DeepClone() ?? "";
                    continue;
                }
                if (kind == "Image") data["sprite"] = Sprite(field["m_Sprite"]);
                if (kind == "Text")
                {
                    AssetTypeValueField font = field["m_FontData"]["m_Font"];
                    data["fontName"] = font["m_PathID"].AsLong != 0 ? manager.GetExtAsset(scene, font).baseField["m_Name"].AsString : "";
                }
                ((JsonArray)node["graphics"]!).Add(new JsonObject { ["type"] = kind, ["data"] = data });
            }
            foreach (AssetTypeValueField child in r["m_Children"]["Array"].Children)
            {
                AssetTypeValueField transform = manager.GetBaseField(scene, scene.file.GetAssetInfo(child["m_PathID"].AsLong));
                Visit(transform["m_GameObject"]["m_PathID"].AsLong, goPathId);
            }
        }

        Visit(rootGo, null);

        JsonNode Resolve(JsonNode value)
        {
            if (value is JsonObject pointer && pointer.ContainsKey("m_PathID"))
            {
                long path = (long)pointer["m_PathID"]!;
                return (long)pointer["m_FileID"]! != 0 ? 0 : components.TryGetValue(path, out long go) ? go : path;
            }
            if (value is JsonArray list) return new JsonArray(list.Select(v => Resolve(v)).ToArray());
            return value?.DeepClone();
        }

        // uGUI scroll references point to components; the exported hierarchy
        // is keyed by GameObject.
        foreach (JsonObject node in nodes)
            foreach (JsonObject graphic in ((JsonArray)node["graphics"]!).Cast<JsonObject>())
            {
                string type = (string)graphic["type"]!;
                string[] fields = type == "ScrollRect" ? new[] { "m_Content", "m_Viewport", "m_HorizontalScrollbar", "m_VerticalScrollbar" }
                    : type == "Scrollbar" ? new[] { "m_HandleRect", "m_TargetGraphic" } : Array.Empty<string>();
                var data = (JsonObject)graphic["data"]!;
                foreach (string field in fields) data[field] = Resolve(data[field] ?? 0);
            }

        JsonObject slots = slotsOf(refs, components, nodes);
        var bindings = new JsonObject();
        foreach (var (key, value) in refs)
            if (!key.StartsWith("m_", StringComparison.Ordinal)) bindings[key] = Resolve(value);
        var spriteInfo = new JsonObject();
        foreach (var (key, value) in sprites) spriteInfo[key] = value.info;
        var result = new JsonObject
        {
            ["schema"] = 1, ["sourceScene"] = "OpenWorld_Port_UUI_Ex", ["sourceClass"] = sourceClass,
            ["sourceSha256"] = sourceSha, ["root"] = rootGo, ["nodes"] = new JsonArray(nodes.ToArray()),
            ["bindings"] = bindings, ["slots"] = slots, ["sprites"] = spriteInfo,
        };
        Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(output))!);
        string temporary = output + ".tmp";
        using (var archive = ZipFile.Open(temporary, ZipArchiveMode.Create))
        {
            using (var stream = archive.CreateEntry("layout.json", CompressionLevel.Optimal).Open())
                stream.Write(Encoding.UTF8.GetBytes(result.ToJsonString()));
            foreach (var (key, value) in sprites)
                using (var stream = archive.CreateEntry(key + ".png", CompressionLevel.Optimal).Open())
                    stream.Write(value.png);
        }
        File.Move(temporary, output, true);
        return (nodes.Count, sprites.Count, string.Join(", ", slots.Select(s => s.Key + " " + s.Value!.AsArray().Count)));
    }

    // A component's kind: its Unity class, or a MonoBehaviour's script class.
    private string ClassOf(AssetFileInfo info)
    {
        if (info.TypeId != (int)AssetClassID.MonoBehaviour)
            return ((AssetClassID)info.TypeId).ToString();
        AssetTypeValueField header = manager.GetBaseField(scene, info, AssetReadFlags.SkipMonoBehaviourFields);
        AssetTypeValueField script = header["m_Script"];
        var key = (script["m_FileID"].AsInt, script["m_PathID"].AsLong);
        if (!scriptNames.TryGetValue(key, out string name))
        {
            try { name = manager.GetExtAsset(scene, script).baseField?["m_ClassName"].AsString ?? ""; }
            catch (Exception) { name = ""; }
            scriptNames[key] = name;
        }
        return name;
    }

    // The sprite's own pixels, cut from its (atlas) texture, as a PNG.
    private (byte[], JsonObject) ExportSprite(AssetExternal sprite) => SpritePixels(manager, sprite.file, sprite.baseField);

    internal static (byte[] png, JsonObject info) SpritePixels(AssetsManager manager, AssetsFileInstance owner, AssetTypeValueField field)
    {
        AssetTypeValueField rd = field["m_RD"];
        AssetExternal texture = manager.GetExtAsset(owner, rd["texture"]);
        TextureFile file = TextureFile.ReadTextureFile(texture.baseField);
        file.FillPictureData(texture.file);
        byte[] bgra = file.DecodeTextureRaw(file.pictureData)
            ?? throw new InvalidOperationException("texture " + file.m_Name + " could not be decoded");
        AssetTypeValueField rect = rd["textureRect"];
        int x = (int)Math.Round(rect["x"].AsFloat), y = (int)Math.Round(rect["y"].AsFloat);
        int w = (int)Math.Round(rect["width"].AsFloat), h = (int)Math.Round(rect["height"].AsFloat);
        int width = file.m_Width;
        // The decoded rows run bottom-up, as Unity's rect counts; PNG rows top-down.
        var rgba = new byte[w * h * 4];
        for (int row = 0; row < h; row++)
        {
            int source = ((y + h - 1 - row) * width + x) * 4;
            for (int column = 0; column < w; column++)
            {
                int s = source + column * 4, d = (row * w + column) * 4;
                rgba[d] = bgra[s + 2]; rgba[d + 1] = bgra[s + 1]; rgba[d + 2] = bgra[s]; rgba[d + 3] = bgra[s + 3];
            }
        }
        AssetTypeValueField border = field["m_Border"];
        var info = new JsonObject
        {
            ["border"] = new JsonArray(Num(border["x"]), Num(border["y"]), Num(border["z"]), Num(border["w"])),
            ["ppu"] = Num(field["m_PixelsToUnits"]),
        };
        return (Png.Encode(w, h, rgba), info);
    }

    private static JsonNode Num(AssetTypeValueField field) => JsonValue.Create((double)field.AsFloat);

    // A field as UnityPy's read_typetree gives it: objects by field name,
    // vectors as lists, bools as booleans, other numbers as numbers.
    private static JsonNode Json(AssetTypeValueField field)
    {
        AssetTypeTemplateField template = field.TemplateField;
        if (template.IsArray)
        {
            if (template.ValueType == AssetValueType.ByteArray)
                return new JsonArray(field.AsByteArray.Select(b => (JsonNode)JsonValue.Create((int)b)).ToArray());
            return new JsonArray(field.Children.Select(Json).ToArray());
        }
        if (field.Value != null && template.ValueType != AssetValueType.None)
        {
            switch (template.ValueType)
            {
                case AssetValueType.Bool: return JsonValue.Create(field.AsBool);
                case AssetValueType.String: return JsonValue.Create(field.AsString);
                case AssetValueType.Float: return JsonValue.Create((double)field.AsFloat);
                case AssetValueType.Double: return JsonValue.Create(field.AsDouble);
                case AssetValueType.UInt64: return JsonValue.Create(field.AsULong);
                case AssetValueType.Int64: return JsonValue.Create(field.AsLong);
                case AssetValueType.UInt32: return JsonValue.Create(field.AsUInt);
                case AssetValueType.ByteArray: return new JsonArray(field.AsByteArray.Select(b => (JsonNode)JsonValue.Create((int)b)).ToArray());
                default: return JsonValue.Create(field.AsLong);
            }
        }
        // vector/map/set: one "Array" child holds the elements.
        if (field.Children.Count == 1 && field.Children[0].TemplateField.IsArray && field.Children[0].FieldName == "Array")
            return Json(field.Children[0]);
        var result = new JsonObject();
        foreach (AssetTypeValueField child in field.Children) result[child.FieldName] = Json(child);
        return result;
    }
}
