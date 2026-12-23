namespace Promod.Patcher;

// promod-patcher --game <Naval Action folder> --loader <Promod.Client.dll>
// promod-patcher --game <folder> --restore
// promod-patcher --game <folder> --verify   (checks a patched copy; PatchVerifier.cs)
// promod-patcher --game <folder> --check-loader <Promod.Client.dll>   (game members the
//   loader uses that this folder's assemblies lack; LoaderReferences.cs)
// promod-patcher --game <folder> --find-engine-fixes   (where EnginePatch.ApplyFound's
//   patterns match in Client.exe; changes nothing)
// either, or alone: [--engine on|off] [--workers N]  (Client.exe, EnginePatch.cs;
//   --workers 128 = the game's own count)
// (see PromodPatcher.cs)
internal static class Program
{
    private const string Usage = "usage: promod-patcher --game <Naval Action folder> (--loader Promod.Client.dll | --restore | --verify | --find-engine-fixes | --check-loader Promod.Client.dll)"
        + " [--engine on|off] [--workers N]";

    private static int Main(string[] args)
    {
        string? game = null, loader = null, engine = null, checkLoader = null;
        int? workers = null;
        bool restore = false, allowUnknown = false, verify = false, find = false;
        for (var i = 0; i < args.Length; i++)
        {
            switch (args[i])
            {
                case "--game" when i + 1 < args.Length: game = args[++i]; break;
                case "--loader" when i + 1 < args.Length: loader = args[++i]; break;
                case "--restore": restore = true; break;
                case "--verify": verify = true; break;
                case "--find-engine-fixes": find = true; break;
                case "--check-loader" when i + 1 < args.Length: checkLoader = args[++i]; break;
                case "--allow-unknown-build": allowUnknown = true; break;
                case "--engine" when i + 1 < args.Length && args[i + 1] is "on" or "off": engine = args[++i]; break;
                case "--workers" when i + 1 < args.Length && int.TryParse(args[i + 1], out var n): workers = n; i++; break;
                default:
                    Console.Error.WriteLine(Usage);
                    return 2;
            }
        }
        bool engineOnly = engine is not null || workers is not null;
        if (game is null || (!restore && !verify && !find && checkLoader is null && loader is null && !engineOnly))
        {
            Console.Error.WriteLine(Usage);
            return 2;
        }
        try
        {
            if (checkLoader is not null)
            {
                var missing = LoaderReferences.Missing(checkLoader, Path.Combine(game, "Client_Data", "Managed"));
                Console.WriteLine(LoaderReferences.Report(missing));
                return missing.Count == 0 ? 0 : 1;
            }
            if (find)
            {
                var (caps, loops) = EnginePatch.FindFixes(File.ReadAllBytes(Path.Combine(game, "Client.exe")));
                Console.WriteLine("worker cap: " + (caps.Count == 0 ? "no match" : string.Join(", ", caps.Select(at => "0x" + at.ToString("x")))));
                Console.WriteLine("stock wake loop: " + (loops.Count == 0 ? "no match" : string.Join(", ", loops.Select(at => "0x" + at.ToString("x")))));
                return caps.Count == 1 && loops.Count == 1 ? 0 : 1;
            }
            if (verify)
            {
                var (report, ok) = PatchVerifier.Verify(game);
                Console.WriteLine(report);
                return ok ? 0 : 1;
            }
            if (restore) Console.WriteLine(PromodPatcher.Restore(game));
            else if (loader is not null) Console.WriteLine(PromodPatcher.Patch(game, loader, allowUnknown));
            if (engineOnly)
                Console.WriteLine(EnginePatch.Apply(game, engine != "off", workers ?? EnginePatch.StockWorkerCap));
            return 0;
        }
        catch (Exception error) when (error is InvalidOperationException or IOException or BadImageFormatException)
        {
            Console.Error.WriteLine("promod-patcher: " + error.Message);
            return 1;
        }
    }
}
