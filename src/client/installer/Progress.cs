namespace Promod.Installer;

// How far the install is, 0 to 1, for the screen's one bar. Copying the
// game is nearly all of the time and three files are nearly all of the game,
// so it counts bytes, inside a file too (FileClone).
internal static class Progress
{
    private const double CopyShare = 0.9;   // the rest: patching and exporting
    private static long total, done;

    public static event Action<double>? Changed;

    public static void BeginCopy(long bytes) { total = bytes; done = 0; Changed?.Invoke(0); }

    public static void Copied(long bytes)
    {
        done += bytes;
        if (total > 0) Changed?.Invoke(CopyShare * Math.Clamp((double)done / total, 0, 1));
    }

    // A step after the copy: 0 to 1 of what is left.
    public static void After(double part) => Changed?.Invoke(CopyShare + (1 - CopyShare) * part);
}
