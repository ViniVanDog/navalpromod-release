using System.Reflection;
using System.Runtime.InteropServices;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace Promod.Installer;

// The installer's words, one file per language (lang/<code>.json, the same
// languages as the game's loader/lang), and the language the player most
// likely wants: what Naval Action is set to, else Steam's language for it,
// else Steam's own, else the system's. The player confirms it or picks
// another; the choice goes to NAPromod/language.txt, which the loader reads
// (loader/LanguageChoice.cs).
internal static class Texts
{
    public const string English = "en", FileName = "language.txt";
    public static readonly (string code, string name)[] Languages =
    {
        ("en", "English"), ("pt", "Português"), ("es", "Español"), ("fr", "Français"), ("de", "Deutsch"), ("ru", "Русский"), ("pl", "Polski"),
    };

    private static readonly Dictionary<string, string> english = Table(English);
    private static Dictionary<string, string> table = english;

    public static void Use(string code) => table = Table(code);

    public static string T(string key, params object[] args)
    {
        string text = table.TryGetValue(key, out string? own) ? own : english[key];
        return args.Length == 0 ? text : string.Format(text, args);
    }

    public static Dictionary<string, string> Table(string code)
    {
        using Stream file = Assembly.GetExecutingAssembly().GetManifestResourceStream("installer-lang/" + code + ".json")
                            ?? throw new InvalidOperationException("no texts for " + code);
        return JsonSerializer.Deserialize<Dictionary<string, string>>(file)!;
    }

    public static string Name(string code) => Languages.First(language => language.code == code).name;

    // "brazilian" (Steam), "Portuguese (Brazil)" (the game), "pt_BR.UTF-8"
    // (Linux) or "pt-BR" (Windows): the code, or null for none of ours.
    public static string? Match(string? named)
    {
        if (string.IsNullOrWhiteSpace(named)) return null;
        string name = named.Trim().ToLowerInvariant();
        foreach (var (word, code) in new[] { ("english", "en"), ("portuguese", "pt"), ("brazilian", "pt"), ("spanish", "es"), ("latam", "es"),
                                             ("french", "fr"), ("german", "de"), ("russian", "ru"), ("polish", "pl") })
            if (name.StartsWith(word, StringComparison.Ordinal)) return code;
        string language = Regex.Match(name, "^([a-z]{2,3})(?=$|[-_.@])").Value;
        return Languages.Any(known => known.code == language) ? language : null;
    }

    // The answer to the language question: a number from the list, or nothing
    // for the one offered; null asks again.
    public static string? Answer(string? typed, string offered)
    {
        if (string.IsNullOrWhiteSpace(typed)) return offered;
        return int.TryParse(typed.Trim(), out int number) && number >= 1 && number <= Languages.Length ? Languages[number - 1].code : null;
    }

    // `game`: Steam's Naval Action folder, when it was found.
    public static string Detect(string? game)
    {
        foreach (Func<string?> source in new Func<string?>[] { InGame, () => ForGame(game), OfSteam, OfSystem })
        {
            try { if (Match(source()) is string code) return code; }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException or System.Security.SecurityException) { }
        }
        return English;
    }

    // What the player picked in the game's options (Unity's PlayerPrefs).
    private static string? InGame()
    {
        if (!OperatingSystem.IsWindows()) return null;
        using var prefs = Microsoft.Win32.Registry.CurrentUser.OpenSubKey(@"Software\Game-Labs\Naval Action");
        string? name = prefs?.GetValueNames().FirstOrDefault(value => value.StartsWith("UserLanguage_h", StringComparison.Ordinal));
        return name != null && prefs!.GetValue(name) is byte[] text ? System.Text.Encoding.UTF8.GetString(text).TrimEnd('\0') : null;
    }

    // <library>/steamapps/common/Naval Action: its manifest is two folders up.
    private static string? ForGame(string? game)
    {
        if (game == null) return null;
        string? apps = Path.GetDirectoryName(Path.GetDirectoryName(game.TrimEnd('/', '\\')));
        return apps == null ? null : VdfLanguage(Path.Combine(apps, "appmanifest_311310.acf"));
    }

    private static string? OfSteam() => OperatingSystem.IsWindows()
        ? Microsoft.Win32.Registry.GetValue(@"HKEY_CURRENT_USER\Software\Valve\Steam", "Language", null) as string
        : VdfLanguage(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".steam", "registry.vdf"));

    private static string? VdfLanguage(string file)
    {
        if (!File.Exists(file)) return null;
        var match = Regex.Match(File.ReadAllText(file), "\"language\"\\s+\"([^\"]+)\"", RegexOptions.IgnoreCase);
        return match.Success ? match.Groups[1].Value : null;
    }

    private static string? OfSystem()
    {
        if (OperatingSystem.IsWindows())
        {
            var name = new char[85];
            int length = GetUserDefaultLocaleName(name, name.Length);
            return length > 1 ? new string(name, 0, length - 1) : null;
        }
        return new[] { "LC_ALL", "LC_MESSAGES", "LANG" }.Select(Environment.GetEnvironmentVariable).FirstOrDefault(value => !string.IsNullOrEmpty(value));
    }

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetUserDefaultLocaleName([Out] char[] name, int size);

    // The choice a copy holds, or null.
    public static string? Chosen(string copy)
    {
        string file = Path.Combine(copy, "NAPromod", FileName);
        return File.Exists(file) ? Match(File.ReadLines(file).FirstOrDefault()) : null;
    }

    // Kept as it is when nothing changes: the loader adds a line of its own.
    public static void Save(string copy, string code)
    {
        if (Chosen(copy) == code) return;
        Directory.CreateDirectory(Path.Combine(copy, "NAPromod"));
        File.WriteAllText(Path.Combine(copy, "NAPromod", FileName), code + "\n");
    }
}
