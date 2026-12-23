namespace Promod.Installer;

// Where a new Promod copy goes when --target is not given. Hard links need
// the game's own volume, and old Unity players can fail below a non-ASCII
// folder. On Windows the user's own profile is preferred over the old
// default (<drive>:\Games\NavalPromod) when it is on the game's volume and
// its path is ASCII. A complete copy at the old default is still used. Windows
// paths are handled as text here, so this reads the same on any system.
internal static class Placement
{
    public static string DefaultTarget(string game, string userProfile, bool windows, Func<string, bool> isComplete)
    {
        if (!windows) return Path.Combine(userProfile, "Games", "NavalPromod");
        string legacy = (DriveRoot(game) ?? "C:\\") + "Games\\NavalPromod";
        if (isComplete(legacy)) return legacy;
        if (SameVolume(game, userProfile) && Ascii(userProfile)) return userProfile.TrimEnd('\\') + "\\Games\\NavalPromod";
        return legacy;
    }

    // "C:\" for a path on drive C, else null (a share, a relative path).
    public static string? DriveRoot(string path) =>
        path.Length >= 2 && char.IsAsciiLetter(path[0]) && path[1] == ':' ? char.ToUpperInvariant(path[0]) + ":\\" : null;

    public static bool SameVolume(string a, string b) => DriveRoot(a) is string root && root == DriveRoot(b);

    public static bool Ascii(string path) => path.All(c => c >= 0x20 && c < 0x7f);
}
