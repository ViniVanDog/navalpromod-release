using System.IO.Compression;
using System.Reflection;
using AssetsTools.NET;
using AssetsTools.NET.Extra;

namespace Promod.UiExport;

// The icons of the items Promod restores (loader/ItemFixes.cs), from the
// player's own game: item_icons.tsv names a sprite of resources.assets for
// each. The file is only read: in a test copy it is Steam's own, hard-linked.
public static class ItemIconExport
{
    public const string FileName = "Promod.ItemIcons.zip";
    private const string Resources = "Client_Data/resources.assets";

    public static List<(long item, long pathId, string name)> Table()
    {
        using Stream data = Assembly.GetExecutingAssembly().GetManifestResourceStream("item_icons.tsv")
                            ?? throw new InvalidOperationException("item_icons.tsv was not built in");
        using var reader = new StreamReader(data);
        var rows = new List<(long, long, string)>();
        while (reader.ReadLine() is { } line)
        {
            if (line.Length == 0 || line[0] == '#') continue;
            string[] f = line.Split('\t');
            rows.Add((long.Parse(f[0]), long.Parse(f[1]), f[2]));
        }
        return rows;
    }

    // <output>: <item id>.png for every sprite found; the count, and what was not.
    public static (int written, List<string> missing) Export(string game, string output)
    {
        var manager = new AssetsManager();
        var missing = new List<string>();
        var files = new Dictionary<long, byte[]>();
        try
        {
            using (Stream tpk = Assembly.GetExecutingAssembly().GetManifestResourceStream("classdata.tpk")
                                ?? throw new InvalidOperationException("classdata.tpk was not built in"))
                manager.LoadClassPackage(tpk);
            string path = Path.Combine(game, Resources);
            if (!File.Exists(path)) throw new InvalidOperationException(path + " is missing");
            AssetsFileInstance resources = manager.LoadAssetsFile(
                new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite), path, true);
            manager.LoadClassDatabaseFromPackage(resources.file.Metadata.UnityVersion);
            foreach (var (item, pathId, name) in Table())
            {
                AssetFileInfo info = resources.file.GetAssetInfo(pathId);
                AssetTypeValueField sprite = info != null && info.TypeId == (int)AssetClassID.Sprite ? manager.GetBaseField(resources, info) : null;
                if (sprite == null || sprite["m_Name"].AsString != name) { missing.Add(item + " (" + name + ")"); continue; }
                files[item] = Exporter.SpritePixels(manager, resources, sprite).png;
            }
        }
        finally { manager.UnloadAll(true); }
        Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(output))!);
        string temporary = output + ".tmp";
        File.Delete(temporary);
        using (var archive = ZipFile.Open(temporary, ZipArchiveMode.Create))
            foreach (var (item, png) in files)
                using (var stream = archive.CreateEntry(item + ".png", CompressionLevel.Optimal).Open())
                    stream.Write(png);
        File.Move(temporary, output, true);
        return (files.Count, missing);
    }
}
