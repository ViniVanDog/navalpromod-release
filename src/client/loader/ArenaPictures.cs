using System;
using System.IO;
using System.Reflection;
using UnityEngine;

namespace Promod.Client
{
    // A picture of the round's arena for the lobby (art/arenas, drawn by the
    // arena maker). An arena cut from the game's own map is looked up by its
    // land's hash, so a picture never shows another coast; others by their id.
    // Only the arena on screen is kept in memory.
    internal static class ArenaPictures
    {
        private static string shown;
        private static Sprite sprite;

        // Null when Promod has no picture of it.
        internal static Sprite Of(string arena)
        {
            string name = Arenas.PictureName(arena);
            if (name == shown) return sprite;
            shown = name;
            Drop(sprite);
            return sprite = Load(name);
        }

        internal static void Drop(Sprite old)
        {
            if (old == null) return;
            UnityEngine.Object.Destroy(old.texture); UnityEngine.Object.Destroy(old);
        }

        // A picture of the caller's own, to Drop when done with it.
        internal static Sprite Load(string name)
        {
            if (name == null) return null;
            try
            {
                using (Stream stream = Assembly.GetExecutingAssembly().GetManifestResourceStream("arenas/" + name + ".jpg"))
                {
                    if (stream == null) return null;
                    byte[] bytes = new byte[stream.Length];
                    int read = 0;
                    while (read < bytes.Length) read += stream.Read(bytes, read, bytes.Length - read);
                    Texture2D texture = new Texture2D(2, 2, TextureFormat.RGB24, false) { hideFlags = HideFlags.HideAndDontSave, wrapMode = TextureWrapMode.Clamp };
                    texture.LoadImage(bytes, true);
                    return Sprite.Create(texture, new Rect(0, 0, texture.width, texture.height), new Vector2(.5f, .5f), 100, 0, SpriteMeshType.FullRect);
                }
            }
            catch (Exception exception) { Log.Error("the picture of arena " + name, exception); return null; }
        }
    }
}
