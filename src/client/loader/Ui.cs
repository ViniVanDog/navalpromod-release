using System.IO;
using System.Reflection;
using UnityEngine;

namespace Promod.Client
{
    // The native-looking lobby uses the game's own port interface, exported
    // from the player's install into NAPromod/ui/ (Promod ships no game art).
    internal static class Ui
    {
        internal const string Equipment = "Promod.PortEquipment.zip";
        internal const string Perks = "Promod.PortPerks.zip";
        private static Font font;

        internal static string Folder { get { return Path.Combine(Log.Folder, "ui"); } }

        internal static Font PanelFont()
        {
            if (font != null) return font;
            Font loaded = Resources.Load<Font>("fonts/opensans-semibold");
            font = loaded != null ? loaded : Resources.GetBuiltinResource<Font>("Arial.ttf");
            return font;
        }

        // Both exports present; only the dev tour still compares with them.
        internal static bool Exported { get { return Has(Equipment) && Has(Perks); } }

        internal static Stream Open(string name)
        {
            string path = Path.Combine(Folder, name);
            if (File.Exists(path)) return File.OpenRead(path);
            return Assembly.GetExecutingAssembly().GetManifestResourceStream(name);
        }

        private static bool Has(string name)
        {
            if (File.Exists(Path.Combine(Folder, name))) return true;
            return Assembly.GetExecutingAssembly().GetManifestResourceInfo(name) != null;
        }
    }
}
