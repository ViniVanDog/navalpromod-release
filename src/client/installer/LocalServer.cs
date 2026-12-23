using System.IO.Compression;
using System.Reflection;

namespace Promod.Installer;

// The server of the game's Offline / LAN page: the Windows server (the game
// is a Windows program on Linux too) in <copy>/NAPromod/server. Its careers
// and settings are beside it, in NAPromod/local, so replacing it keeps them.
internal static class LocalServer
{
    public static string Install(string target)
    {
        using Stream? packed = Assembly.GetExecutingAssembly().GetManifestResourceStream("local-server.zip");
        if (packed == null) return "This installer has no server for Offline / LAN games.";
        string folder = Path.Combine(target, "NAPromod", "server"), fresh = folder + ".new";
        if (Directory.Exists(fresh)) Directory.Delete(fresh, true);
        using (var zip = new ZipArchive(packed)) zip.ExtractToDirectory(fresh);
        // The game's local server ends with the game; until then this fails
        // with the old one whole.
        if (File.Exists(Path.Combine(folder, "promod-server.exe"))) File.Delete(Path.Combine(folder, "promod-server.exe"));
        if (Directory.Exists(folder)) Directory.Delete(folder, true);
        Directory.Move(fresh, folder);
        return "The server for Offline / LAN games is in " + folder + ".";
    }
}
