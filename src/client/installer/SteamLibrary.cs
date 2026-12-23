using System.Text.RegularExpressions;

namespace Promod.Installer;

// Where Steam keeps Naval Action: every library in libraryfolders.vdf.
internal static class SteamLibrary
{
    private const string Folder = "Naval Action";

    public static string? FindGame()
    {
        foreach (string steam in SteamRoots())
        {
            foreach (string library in Libraries(steam))
            {
                string game = Path.Combine(library, "steamapps", "common", Folder);
                if (IsGame(game)) return game;
            }
        }
        return null;
    }

    public static bool IsGame(string folder) =>
        File.Exists(Path.Combine(folder, "Client.exe"))
        && File.Exists(Path.Combine(folder, "Client_Data", "Managed", "Assembly-CSharp.dll"));

    private static IEnumerable<string> SteamRoots()
    {
        var roots = new List<string>();
        if (OperatingSystem.IsWindows())
        {
            string? registered = Microsoft.Win32.Registry.GetValue(@"HKEY_CURRENT_USER\Software\Valve\Steam", "SteamPath", null) as string;
            if (!string.IsNullOrEmpty(registered)) roots.Add(registered.Replace('/', '\\'));
            string x86 = Environment.GetFolderPath(Environment.SpecialFolder.ProgramFilesX86);
            if (!string.IsNullOrEmpty(x86)) roots.Add(Path.Combine(x86, "Steam"));
        }
        else
        {
            string home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
            roots.Add(Path.Combine(home, ".steam", "steam"));
            roots.Add(Path.Combine(home, ".local", "share", "Steam"));
            roots.Add(Path.Combine(home, ".var", "app", "com.valvesoftware.Steam", ".local", "share", "Steam"));
        }
        return roots.Where(Directory.Exists).Distinct();
    }

    private static IEnumerable<string> Libraries(string steam)
    {
        yield return steam;
        string vdf = Path.Combine(steam, "steamapps", "libraryfolders.vdf");
        if (!File.Exists(vdf)) yield break;
        foreach (Match match in Regex.Matches(File.ReadAllText(vdf), "\"path\"\\s+\"([^\"]+)\""))
            yield return match.Groups[1].Value.Replace("\\\\", "\\");
    }
}
