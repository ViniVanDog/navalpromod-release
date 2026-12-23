using System.Text;

namespace Promod.Installer;

// What the player sees: the questions, one bar, what needs their attention,
// and the end. Everything else the installer says is written with
// Console.WriteLine as ever and kept for the log file (NAPromod/install.log;
// an update's own log, UpdateLog.cs). With the output sent to a file or a
// pipe there is no screen: every line goes there, in English, and no bar.
internal static class Screen
{
    private const int Width = 40;
    private static TextWriter? window;
    private static readonly StringWriter details = new();
    private static readonly List<string> warnings = new();
    private static int shown = -1;

    public static bool Interactive => window != null;

    public static void Start()
    {
        if (Console.IsOutputRedirected) return;
        try { Console.OutputEncoding = new UTF8Encoding(false); }
        catch (Exception error) when (error is IOException or PlatformNotSupportedException) { }
        window = Console.Out;
        Console.SetOut(details);
        Progress.Changed += Bar;
    }

    public static void Show(string text) => window?.WriteLine(text);

    public static string? Ask(string question)
    {
        (window ?? Console.Out).Write(question);
        return Console.ReadLine()?.Trim();
    }

    // Shown under the bar once it is done: a line in the middle would break it.
    public static void Warn(string english, string shownText)
    {
        Console.WriteLine("WARNING: " + english);
        warnings.Add(shownText);
    }

    public static string BarText(double part)
    {
        int percent = (int)(Math.Clamp(part, 0, 1) * 100), filled = percent * Width / 100;
        return "[" + new string('#', filled) + new string('-', Width - filled) + "] " + percent.ToString().PadLeft(3) + "%";
    }

    private static void Bar(double part)
    {
        int percent = (int)(Math.Clamp(part, 0, 1) * 100);
        if (percent <= shown) return;   // never backwards
        shown = percent;
        window!.Write("\r" + BarText(part));
        window.Flush();
    }

    // The bar's line ends, and the warnings follow it.
    public static void End()
    {
        if (window == null) return;
        if (shown >= 0) window.WriteLine();
        shown = -1;
        foreach (string warning in warnings)
        {
            window.WriteLine();
            window.WriteLine("! " + warning);
        }
        warnings.Clear();
    }

    // The details kept so far, in `file`; null when there is no screen (they
    // were printed) or the file can't be written.
    public static string? SaveDetails(string file)
    {
        if (window == null) return null;
        try
        {
            // A new file only (never one already there, nor a link someone left in a shared folder).
            using (var stream = new FileStream(file, FileMode.CreateNew, FileAccess.Write))
            using (var writer = new StreamWriter(stream, new UTF8Encoding(false)))
                writer.Write(details.ToString());
            return file;
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException) { return null; }
    }
}
