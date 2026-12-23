using System.Runtime.Versioning;

namespace Promod.Installer;

internal static class Shortcut
{
    public const string Name = "Naval Action Promod";

    // A desktop shortcut to the patched Client.exe (Windows).
    [SupportedOSPlatform("windows")]
    public static string? Desktop(string target)
    {
        string desktop = Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory);
        if (string.IsNullOrEmpty(desktop)) return null;
        Type shellType = Type.GetTypeFromProgID("WScript.Shell")
            ?? throw new PlatformNotSupportedException("Windows Script Host is not available");
        dynamic shell = Activator.CreateInstance(shellType)!;
        string path = Path.Combine(desktop, Name + ".lnk");
        dynamic shortcut = shell.CreateShortcut(path);
        shortcut.TargetPath = Path.Combine(target, "Client.exe");
        shortcut.WorkingDirectory = target;
        shortcut.IconLocation = Path.Combine(target, "Client.exe") + ",0";
        shortcut.Description = Name;
        shortcut.Save();
        return path;
    }
}
