#nullable enable
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Reflection;
using System.Runtime.Versioning;
using System.Text;
using Microsoft.Win32;
using Promod.Client;

namespace Promod.Installer;

// navalpromod:// server links, for the user who installs (no administrator
// rights, nothing system-wide). The handler lives in the copy's NAPromod
// folder and works on that copy only; it never passes the link to the game
// (see loader/JoinLink.cs).
//
// Windows: NAPromod/promod-join.exe (embedded in this installer), registered
// under HKEY_CURRENT_USER\Software\Classes\navalpromod with the command
//   "<copy>\NAPromod\promod-join.exe" "%1"
// Linux: NAPromod/promod-join.sh, a desktop entry
// (~/.local/share/applications/navalpromod-join.desktop) for the
// x-scheme-handler/navalpromod type, made the default with xdg-mime (or in
// ~/.config/mimeapps.list when xdg-mime is missing).
//
// The newest install takes the links; --no-link leaves them as they are,
// --remove-link takes them away from this copy.
internal static class ProtocolLink
{
    public const string HandlerExe = "promod-join.exe";
    public const string HandlerScript = "promod-join.sh";
    public const string DesktopFile = "navalpromod-join.desktop";
    private const string ClassesKey = @"Software\Classes\" + JoinLink.Scheme;

    // Writes the handler and registers it. Returns a line for the console.
    public static string Install(string target)
    {
        string folder = Path.Combine(target, "NAPromod");
        Directory.CreateDirectory(folder);
        if (OperatingSystem.IsWindows())
        {
            string handler = WriteHandler(folder);
            RegisterWindows(target, handler);
            return "Server links: navalpromod:// opens this copy (" + handler + ").";
        }
        if (OperatingSystem.IsLinux())
        {
            string script = Path.Combine(folder, HandlerScript);
            File.WriteAllText(script, Script());
            File.SetUnixFileMode(script, UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute
                                         | UnixFileMode.GroupRead | UnixFileMode.GroupExecute | UnixFileMode.OtherRead | UnixFileMode.OtherExecute);
            string desktop = RegisterLinux(script);
            return "Server links: navalpromod:// writes the server for this copy (" + desktop + "). Start the game from Steam to join.";
        }
        return "Server links are not set up on this system.";
    }

    // An update: the handler file is refreshed, and the link registered again
    // only when it already points at this copy (or at nothing).
    public static string Refresh(string target)
    {
        string folder = Path.Combine(target, "NAPromod");
        if (OperatingSystem.IsWindows())
        {
            string? command = WindowsCommand();
            string mine = Command(Path.Combine(folder, HandlerExe));
            if (command != null && !string.Equals(command, mine, StringComparison.OrdinalIgnoreCase))
            {
                if (File.Exists(Path.Combine(folder, HandlerExe))) WriteHandler(folder);
                return "Server links open another Promod copy; left as they are.";
            }
            return Install(target);
        }
        if (OperatingSystem.IsLinux())
        {
            string script = Path.Combine(folder, HandlerScript);
            string desktop = Path.Combine(ApplicationsFolder(), DesktopFile);
            if (File.Exists(desktop) && !File.ReadAllText(desktop).Contains(DesktopQuote(script), StringComparison.Ordinal))
                return "Server links go to another Promod copy; left as they are.";
            return Install(target);
        }
        return "Server links are not set up on this system.";
    }

    public static string Remove(string target)
    {
        string folder = Path.Combine(target, "NAPromod");
        if (OperatingSystem.IsWindows())
        {
            string? command = WindowsCommand();
            if (command != null && string.Equals(command, Command(Path.Combine(folder, HandlerExe)), StringComparison.OrdinalIgnoreCase))
                Registry.CurrentUser.DeleteSubKeyTree(ClassesKey, false);
            File.Delete(Path.Combine(folder, HandlerExe));
            File.Delete(Path.Combine(folder, JoinLink.PendingFile));
            return "Server links no longer open this copy.";
        }
        if (OperatingSystem.IsLinux())
        {
            string script = Path.Combine(folder, HandlerScript);
            string desktop = Path.Combine(ApplicationsFolder(), DesktopFile);
            if (File.Exists(desktop) && File.ReadAllText(desktop).Contains(DesktopQuote(script), StringComparison.Ordinal)) File.Delete(desktop);
            File.Delete(script);
            File.Delete(Path.Combine(folder, JoinLink.PendingFile));
            return "Server links no longer go to this copy.";
        }
        return "Nothing to remove on this system.";
    }

    // -- Windows ------------------------------------------------------------

    private static string WriteHandler(string folder)
    {
        string path = Path.Combine(folder, HandlerExe), staged = path + ".new";
        using (Stream resource = Assembly.GetExecutingAssembly().GetManifestResourceStream(HandlerExe)
                                 ?? throw new InvalidOperationException("the installer was built without " + HandlerExe))
        using (FileStream file = File.Create(staged))
            resource.CopyTo(file);
        File.Move(staged, path, true);
        return path;
    }

    // The command Windows runs: the link is one quoted argument and the
    // handler checks it (a link has no quote or space: JoinLink.Parse).
    public static string Command(string handler) => "\"" + handler + "\" \"%1\"";

    [SupportedOSPlatform("windows")]
    private static void RegisterWindows(string target, string handler)
    {
        using RegistryKey key = Registry.CurrentUser.CreateSubKey(ClassesKey, true);
        key.SetValue("", "URL:Naval Action Promod server");
        key.SetValue("URL Protocol", "");
        using (RegistryKey icon = key.CreateSubKey("DefaultIcon", true))
            icon.SetValue("", "\"" + Path.Combine(target, "Client.exe") + "\",0");
        using RegistryKey command = key.CreateSubKey(@"shell\open\command", true);
        command.SetValue("", Command(handler));
    }

    [SupportedOSPlatform("windows")]
    private static string? WindowsCommand()
    {
        using RegistryKey? command = Registry.CurrentUser.OpenSubKey(ClassesKey + @"\shell\open\command");
        return command?.GetValue("") as string;
    }

    // -- Linux --------------------------------------------------------------

    private static string ApplicationsFolder()
    {
        string? data = Environment.GetEnvironmentVariable("XDG_DATA_HOME");
        if (string.IsNullOrEmpty(data) || !Path.IsPathRooted(data))
            data = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".local", "share");
        return Path.Combine(data, "applications");
    }

    private static string RegisterLinux(string script)
    {
        string applications = ApplicationsFolder();
        Directory.CreateDirectory(applications);
        string desktop = Path.Combine(applications, DesktopFile);
        File.WriteAllText(desktop, DesktopEntry(script));
        bool defaulted = Run("xdg-mime", "default", DesktopFile, "x-scheme-handler/" + JoinLink.Scheme);
        if (!defaulted) MimeAppsDefault();
        Run("update-desktop-database", applications);
        return desktop;
    }

    public static string DesktopEntry(string script)
    {
        return "[Desktop Entry]\n"
            + "Type=Application\n"
            + "Name=Naval Action Promod server link\n"
            + "Comment=Joins a Naval Action Promod server from a navalpromod:// link\n"
            + "Exec=" + DesktopQuote(script) + " %u\n"
            + "Terminal=false\n"
            + "NoDisplay=true\n"
            + "MimeType=x-scheme-handler/" + JoinLink.Scheme + ";\n";
    }

    // A desktop entry's Exec argument: in double quotes, with ", `, $ and \
    // escaped, and % doubled (the Desktop Entry Specification).
    public static string DesktopQuote(string path)
    {
        var quoted = new StringBuilder("\"");
        foreach (char c in path)
        {
            if (c == '"' || c == '`' || c == '$' || c == '\\') quoted.Append('\\');
            if (c == '%') quoted.Append('%');
            quoted.Append(c);
        }
        return quoted.Append('"').ToString();
    }

    // Without xdg-mime: the default in ~/.config/mimeapps.list.
    private static void MimeAppsDefault()
    {
        string? config = Environment.GetEnvironmentVariable("XDG_CONFIG_HOME");
        if (string.IsNullOrEmpty(config) || !Path.IsPathRooted(config))
            config = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".config");
        Directory.CreateDirectory(config);
        string file = Path.Combine(config, "mimeapps.list");
        string text = File.Exists(file) ? File.ReadAllText(file) : string.Empty;
        File.WriteAllText(file, MimeApps(text));
    }

    // mimeapps.list with the link's default set (other lines kept).
    public static string MimeApps(string text)
    {
        string entry = "x-scheme-handler/" + JoinLink.Scheme + "=" + DesktopFile;
        var lines = new List<string>(text.Replace("\r\n", "\n").Split('\n'));
        if (lines.Count > 0 && lines[^1].Length == 0) lines.RemoveAt(lines.Count - 1);
        lines.RemoveAll(line => line.StartsWith("x-scheme-handler/" + JoinLink.Scheme + "=", StringComparison.Ordinal));
        int section = lines.FindIndex(line => line.Trim() == "[Default Applications]");
        if (section < 0) { lines.Add("[Default Applications]"); section = lines.Count - 1; }
        lines.Insert(section + 1, entry);
        return string.Join("\n", lines) + "\n";
    }

    private static bool Run(string program, params string[] arguments)
    {
        try
        {
            var start = new ProcessStartInfo(program) { UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true };
            foreach (string argument in arguments) start.ArgumentList.Add(argument);
            using Process? process = Process.Start(start);
            if (process == null) return false;
            process.WaitForExit(15_000);
            return process.HasExited && process.ExitCode == 0;
        }
        catch (System.ComponentModel.Win32Exception) { return false; }   // not installed
    }

    // The Linux handler. It finds the copy from its own place, checks the
    // link with the same rules as JoinLink.Parse (the game checks it again),
    // writes the address alone and says what to do in a desktop notice.
    public static string Script() => """
        #!/bin/sh
        # navalpromod:// server link handler for Naval Action Promod (written by
        # promod-install; changes here are overwritten). The link is checked and
        # only its host and port are written to join-link.txt beside this file;
        # the game reads it, checks it again and asks before joining.
        LC_ALL=C
        export LC_ALL
        [ "$#" -eq 1 ] || exit 2
        link=$1
        say() {
            if command -v notify-send >/dev/null 2>&1; then
                notify-send --app-name="Naval Action Promod" "Naval Action Promod" "$1" >/dev/null 2>&1 || true
            fi
            printf '%s\n' "$1" >&2
        }
        [ "${#link}" -le 300 ] || { say "This is not a Promod server link."; exit 2; }
        case $link in
            *[!A-Za-z0-9.:/\[\]-]*) say "This is not a Promod server link."; exit 2 ;;
        esac
        scheme=$(printf '%s' "$link" | cut -c1-14 | tr 'A-Z' 'a-z')
        [ "$scheme" = "navalpromod://" ] || { say "This is not a Promod server link."; exit 2; }
        rest=${link#??????????????}
        rest=${rest%/}
        if ! printf '%s\n' "$rest" | grep -Eqx '([A-Za-z0-9-]{1,63}\.)*[A-Za-z0-9-]{1,63}(:[0-9]{1,5})?|\[[0-9A-Fa-f:.]{2,45}\](:[0-9]{1,5})?'; then
            say "This is not a Promod server link."
            exit 2
        fi
        here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd) || exit 3
        [ -f "$here/../Client.exe" ] || { say "The Promod copy of Naval Action is not beside $here."; exit 3; }
        now=$(date +%s)
        printf 'navalpromod-join 1\n%s\n%s\n' "$now" "$rest" > "$here/join-link.txt.new" && mv -f "$here/join-link.txt.new" "$here/join-link.txt" || exit 4
        say "Server $rest: start Naval Action Promod (or switch to it) and it will ask you to join."
        """ + "\n";
}
