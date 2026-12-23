using System;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using UnityEngine;

namespace Promod.Client
{
    // Portugal's flags, which the game has none of: Promod's own designs
    // (art/flags), codes
    // BrowserRules.Portugal * 1000 + their place in BrowserRules.PortugalFlags.
    // The rope edge and the older ones' cloth are the game's, so they are not
    // shipped: each design is painted onto the plain flag of the player's game.
    internal static class OwnFlags
    {
        private const int Edge = 43;                 // where the cloth starts in the game's 512x256 flags
        private static readonly Dictionary<int, FlagDataScriptableObject> painted = new Dictionary<int, FlagDataScriptableObject>();
        private static Color32[] plain;              // the game's plain flag
        private static int width, height;

        // The flag as the game's flag data, or null: no such flag, or it can't be painted.
        internal static FlagDataScriptableObject Find(int code)
        {
            int id = code - BrowserRules.Portugal * 1000;
            if (id < 0 || id >= BrowserRules.PortugalFlags.Length) return null;
            FlagDataScriptableObject flag;
            if (painted.TryGetValue(id, out flag)) return flag;
            try
            {
                Texture2D texture = Paint(code);
                if (texture == null) return null;    // the game's data isn't in yet: asked again later
                flag = ScriptableObject.CreateInstance<FlagDataScriptableObject>();
                flag.hideFlags = HideFlags.HideAndDontSave;
                flag.Id = id;
                flag.NationId = BrowserRules.Portugal;
                flag.Title = BrowserRules.PortugalFlags[id];
                flag.Texture = texture;
                flag.Enabled = true;
            }
            catch (Exception exception) { Log.Error("Portugal's flag " + code, exception); flag = null; }
            return painted[id] = flag;
        }

        private static Texture2D Paint(int code)
        {
            if (plain == null)
            {
                FlagDataScriptableObject neutral = Flags.National(0);
                if (neutral == null) return null;
                plain = neutral.Texture.GetPixels32();
                width = neutral.Texture.width; height = neutral.Texture.height;
            }
            bool woven = false;                      // on its own cloth, not the game's
            byte[] file = Read("flags/" + code + ".png");
            if (file == null) { woven = true; file = Read("flags/" + code + "-woven.png"); }
            if (file == null) throw new FileNotFoundException("flags/" + code);
            var art = new Texture2D(2, 2, TextureFormat.ARGB32, false);
            Color32[] design; int columns;
            try
            {
                if (!art.LoadImage(file) || art.width != width - Edge || art.height != height)
                    throw new InvalidDataException("a design of " + art.width + "x" + art.height + " for a flag of " + width + "x" + height);
                design = art.GetPixels32(); columns = art.width;
            }
            finally { UnityEngine.Object.Destroy(art); }
            var flag = (Color32[])plain.Clone();
            for (int y = 0; y < height; y++)
                for (int x = 0; x < columns; x++)
                {
                    Color32 d = design[y * columns + x];
                    int at = y * width + Edge + x;
                    if (woven) { flag[at] = d; continue; }
                    Color32 c = flag[at];
                    flag[at] = new Color32((byte)(c.r * d.r / 255), (byte)(c.g * d.g / 255), (byte)(c.b * d.b / 255), c.a);
                }
            // Kept readable: the game packs the flags of a battle into one texture.
            var texture = new Texture2D(width, height, TextureFormat.ARGB32, true)
            {
                name = "promod_flag_" + code, hideFlags = HideFlags.HideAndDontSave, wrapMode = TextureWrapMode.Clamp,
            };
            texture.SetPixels32(flag);
            texture.Apply(true, false);
            return texture;
        }

        private static byte[] Read(string name)
        {
            using (Stream stream = Assembly.GetExecutingAssembly().GetManifestResourceStream(name))
            {
                if (stream == null) return null;
                var bytes = new byte[stream.Length]; int read = 0;
                while (read < bytes.Length) read += stream.Read(bytes, read, bytes.Length - read);
                return bytes;
            }
        }
    }
}
