using System;
using System.Collections.Generic;
using System.IO;
using Ionic.Zip;
using UnityEngine;

namespace Promod.Client
{
    // The restored items' icons: sprites of the player's own game that no item
    // uses any more, exported by the installer (uiexport/ItemIconExport.cs)
    // into NAPromod/ui/Promod.ItemIcons.zip as <item id>.png. Without the file
    // the items show no icon.
    internal static class ItemIcons
    {
        internal const string FileName = "Promod.ItemIcons.zip";
        private static Dictionary<long, Sprite> loaded;

        internal static Dictionary<long, Sprite> Load()
        {
            if (loaded != null) return loaded;
            var icons = new Dictionary<long, Sprite>();
            try
            {
                using (Stream file = Ui.Open(FileName))
                {
                    if (file == null) return icons;
                    using (ZipFile zip = ZipFile.Read(file))
                        foreach (ZipEntry entry in zip)
                        {
                            long id;
                            if (!entry.FileName.EndsWith(".png", StringComparison.Ordinal)
                                || !long.TryParse(entry.FileName.Substring(0, entry.FileName.Length - 4), out id)) continue;
                            byte[] png;
                            using (var bytes = new MemoryStream()) { entry.Extract(bytes); png = bytes.ToArray(); }
                            Texture2D texture = new Texture2D(2, 2, TextureFormat.ARGB32, false) { wrapMode = TextureWrapMode.Clamp };
                            if (!texture.LoadImage(png)) { UnityEngine.Object.Destroy(texture); continue; }
                            Sprite sprite = Sprite.Create(texture, new Rect(0, 0, texture.width, texture.height), new Vector2(.5f, .5f), 100);
                            // Kept across scenes, as the item list is.
                            texture.hideFlags = sprite.hideFlags = HideFlags.DontUnloadUnusedAsset;
                            icons[id] = sprite;
                        }
                }
            }
            catch (Exception error) { Log.Error("item icons", error); }
            return loaded = icons;
        }
    }
}
