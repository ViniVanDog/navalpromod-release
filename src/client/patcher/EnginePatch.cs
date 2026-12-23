using System.Security.Cryptography;

namespace Promod.Patcher;

// Client.exe (Unity 5.6.0f3 player) job-system fixes: one ReleaseSemaphore
// per signal instead of one per woken worker, no idle Sleep(0) spin, and the
// particle systems' update jobs scheduled as one batch. A 25 v 25 battle
// under Proton went from 4-7 to ~35 FPS.
//
// Optionally the job-worker cap: CreateJobQueue starts CPUs - 1 workers (27
// on a 28-thread PC) and each wake-up is a system call under Wine. Best
// measured under Proton: 3-5 workers; 4 is the chosen cap. Not measured on
// Windows: the installer caps on Linux only.
//
// Every byte is checked against the known player build first; the Promod copy
// owns its Client.exe (Clone copies it), so it is changed in place.
public static class EnginePatch
{
    public const int StockWorkerCap = 0x80;
    public const int ProtonWorkerCap = 4;
    public const string BackupSuffix = ".before-engine-perf";
    private const int TextStart = 0x600;
    private const int TextSize = 0x10abc00;
    private const string StockTextSha256 = "d5ad32031821026dced2d6a7eba04103e032e3ebbcb15d023ecd4186d7ff9d9b";
    // Low bytes of `cmp ebx,0x80` and `mov ebx,0x80` in CreateJobQueue.
    private static readonly int[] WorkerCapOffsets = { 4844627, 4844634 };
    // .data1 file padding that the particle cave uses for its globals.
    private const int CaveGlobalsOffset = 0x1502900;
    private const int CaveGlobalsSize = 0x30;

    private const string Cave =
        "49837f10010f85e5000000488b41e080b8a84b0000000f85d400000080b89841000000740d83b8a8410000010f84be00"
        + "00008b05b0f653003d000001000f83ad0000005356574883ec204889cb4c89c685c0755048833da4f65300007417488d"
        + "0d9bf65300e8b6033fff48c7058bf653000000000048833d63f6530000752531c9ba0000100041b80030000041b90400"
        + "0000ff15580d000048890541f653004885c0743548833b0074084889d9e86e033fff488b0527f653008b0d29f6530048"
        + "8934c848899cc800000800ff0517f653004883c4205f5e5bc34889d9488d159de852ff4989f04531c94883c4205f5e5b"
        + "e9cb033fff448b0decf553004585c97475534883ec30488d0de3f5530048c70100000000488d15640000004c8b05bef5"
        + "530048c744242000000000c744242800000000e808063fff488b05a1f553008b0da3f553000f1005a4f5530031d24c8b"
        + "84d000000800410f1100ffc239ca72ee0f110599f55300c70577f55300000000004883c4305b4c8b6540448b6d30c389"
        + "d2488b0cd1e9f6e752ff";

    private sealed record Site(int Offset, byte[] Stock, byte[] Patched);

    private static readonly Site[] Sites =
    {
        Hex(0x238, "1cba", "00bc"),            // .text VirtualSize 0x10aba1c -> 0x10abc00
        Hex(0x378, "4000", "0002"),            // .data1 VirtualSize 0x40 -> 0x200
        Hex(0x49d65e, "3bdf7d1b85db7911488b4e104533c0418d5001ff1559f7c000ffc33bdf7ce5",
                      "85db791b31c085ff0f48c729d87e10488b4e1089c24531c0ff1554f7c00090"),  // one ReleaseSemaphore
        Hex(0x49e762, "7d39", "9090"),         // no idle Sleep(0) spin
        Hex(0x5dae81, "e85a16ecff", "e89a11ad00"),              // particles: per-system schedule
        Hex(0x5dbb9e, "4c8b6540448b6d30", "e87205ad00909090"),  // particles: the batch
        Hex(0x10ac020, new string('0', Cave.Length), Cave),     // particles: the cave
    };

    private enum State { Stock, Patched, Partial, Unknown }

    private static Site Hex(int offset, string stock, string patched) =>
        new(offset, Convert.FromHexString(stock), Convert.FromHexString(patched));

    // enabled: the three fixes on (false: back to stock); workerCap: 1-127, or
    // StockWorkerCap for Unity's own count.
    public static string Apply(string game, bool enabled, int workerCap)
    {
        if (workerCap < 1 || workerCap > StockWorkerCap)
            throw new InvalidOperationException($"worker cap {workerCap}: use 1-127, or {StockWorkerCap} for the game's own count");
        var exe = Path.Combine(game, "Client.exe");
        var bytes = File.ReadAllBytes(exe);
        var state = Inspect(bytes);
        if (state == State.Unknown)
            throw new InvalidOperationException("Client.exe is not the known player build; it was not changed");
        if (state == State.Stock && !File.Exists(exe + BackupSuffix)) File.Copy(exe, exe + BackupSuffix);
        foreach (var site in Sites) (enabled ? site.Patched : site.Stock).CopyTo(bytes, site.Offset);
        foreach (var offset in WorkerCapOffsets) bytes[offset] = (byte)workerCap;
        if (Inspect(bytes) != (enabled ? State.Patched : State.Stock))
            throw new InvalidOperationException("Client.exe engine patch: the result does not check out; nothing written");
        var temporary = exe + ".promod-tmp";
        File.WriteAllBytes(temporary, bytes);
        if (!OperatingSystem.IsWindows()) File.SetUnixFileMode(temporary, File.GetUnixFileMode(exe));
        File.Move(temporary, exe, overwrite: true);
        var workers = workerCap == StockWorkerCap ? "the game's own worker count" : $"at most {workerCap} job workers";
        return $"Client.exe: engine fixes {(enabled ? "on" : "off")}, {workers}";
    }

    // --allow-unknown-build: a Client.exe that is not the known build gets
    // only the fixes found by their own bytes, each exactly once, and each
    // left out when it is not: the worker cap (CreateJobQueue's
    // `cmp ebx,0x80` then `mov ebx,0x80`) and the one ReleaseSemaphore per
    // signal (its call's RIP-relative address moved with it). The idle-spin
    // fix (two bytes with no context known) and the particle batching (code
    // in a cave that calls into this build) are only made on the known build.
    public static string ApplyFound(string game, int workerCap)
    {
        if (workerCap < 1 || workerCap > StockWorkerCap)
            throw new InvalidOperationException($"worker cap {workerCap}: use 1-127, or {StockWorkerCap} for the game's own count");
        var exe = Path.Combine(game, "Client.exe");
        var bytes = File.ReadAllBytes(exe);
        var report = new List<string>();
        var changed = false;
        var caps = FindCap(bytes);
        if (caps.Count == 1)
        {
            changed |= bytes[caps[0] + 2] != workerCap || bytes[caps[0] + 9] != workerCap;
            bytes[caps[0] + 2] = bytes[caps[0] + 9] = (byte)workerCap;
            report.Add(workerCap == StockWorkerCap ? "the game's own worker count" : $"at most {workerCap} job workers");
        }
        else report.Add($"worker cap not found ({caps.Count} matches), left as it is");
        var stock = Find(bytes, SemaphoreStock);
        var patched = Find(bytes, SemaphorePatched);
        if (stock.Count == 1 && patched.Count == 0)
        {
            var at = stock[0];
            var target = at + SemaphoreStockCallEnd + BitConverter.ToInt32(bytes, at + SemaphoreStockDisplacement);
            var replacement = (byte[])SemaphoreReplacement.Clone();
            BitConverter.GetBytes(target - (at + SemaphorePatchedCallEnd)).CopyTo(replacement, SemaphorePatchedDisplacement);
            replacement.CopyTo(bytes, at);
            changed = true;
            report.Add("one ReleaseSemaphore per signal");
        }
        else if (stock.Count == 0 && patched.Count == 1) report.Add("one ReleaseSemaphore per signal (already)");
        else report.Add($"ReleaseSemaphore fix not found ({stock.Count} stock, {patched.Count} patched matches), left out");
        report.Add("no idle-spin or particle fixes on an unknown build");
        if (changed)
        {
            if (!File.Exists(exe + BackupSuffix)) File.Copy(exe, exe + BackupSuffix);
            var temporary = exe + ".promod-tmp";
            File.WriteAllBytes(temporary, bytes);
            if (!OperatingSystem.IsWindows()) File.SetUnixFileMode(temporary, File.GetUnixFileMode(exe));
            File.Move(temporary, exe, overwrite: true);
        }
        return "Client.exe (unknown build): " + string.Join("; ", report);
    }

    // Byte patterns; null is any byte.
    private static readonly byte?[] CapPattern = Pattern("81 fb ?? 00 00 00 ?? ?? bb ?? 00 00 00");
    // The stock wake loop: cmp ebx,edi; jge; test ebx,ebx; jns; mov rcx,[rsi+10]; xor r8d,r8d;
    // lea edx,[r8+1]; call [rip+disp32]; inc ebx; cmp ebx,edi; jl.
    private static readonly byte?[] SemaphoreStock = Pattern("3b df 7d 1b 85 db 79 11 48 8b 4e 10 45 33 c0 41 8d 50 01 ff 15 ?? ?? ?? ?? ff c3 3b df 7c e5");
    private static readonly byte?[] SemaphorePatched = Pattern("85 db 79 1b 31 c0 85 ff 0f 48 c7 29 d8 7e 10 48 8b 4e 10 89 c2 45 31 c0 ff 15 ?? ?? ?? ?? 90");
    private static readonly byte[] SemaphoreReplacement = Convert.FromHexString("85db791b31c085ff0f48c729d87e10488b4e1089c24531c0ff150000000090");
    private const int SemaphoreStockDisplacement = 21, SemaphoreStockCallEnd = 25;
    private const int SemaphorePatchedDisplacement = 26, SemaphorePatchedCallEnd = 30;

    private static byte?[] Pattern(string text) =>
        text.Split(' ').Select(part => part == "??" ? (byte?)null : Convert.ToByte(part, 16)).ToArray();

    // Every offset where `pattern` matches.
    public static IReadOnlyList<int> Find(byte[] bytes, byte?[] pattern)
    {
        var found = new List<int>();
        var first = pattern[0] ?? throw new ArgumentException("a pattern starts with a known byte");
        for (int at = Array.IndexOf(bytes, first); at >= 0 && at <= bytes.Length - pattern.Length; at = Array.IndexOf(bytes, first, at + 1))
        {
            int i = 1;
            while (i < pattern.Length && (pattern[i] is not byte b || bytes[at + i] == b)) i++;
            if (i == pattern.Length) found.Add(at);
        }
        return found;
    }

    // `cmp ebx,N` and `mov ebx,N` with the same N: the worker cap's two bytes.
    private static List<int> FindCap(byte[] bytes) =>
        Find(bytes, CapPattern).Where(at => bytes[at + 2] == bytes[at + 9] && bytes[at + 2] != 0).ToList();

    // For tests: where the patterns find the worker cap and the stock wake loop.
    public static (IReadOnlyList<int> cap, IReadOnlyList<int> semaphore) FindFixes(byte[] bytes) =>
        (FindCap(bytes), Find(bytes, SemaphoreStock));

    // The fixes and worker cap a copy has now (an update keeps them), or
    // null when Client.exe is not the known build or is half patched.
    public static (bool enabled, int workerCap)? Current(string game)
    {
        var bytes = File.ReadAllBytes(Path.Combine(game, "Client.exe"));
        var state = Inspect(bytes);
        if (state != State.Stock && state != State.Patched) return null;
        return (state == State.Patched, bytes[WorkerCapOffsets[0]]);
    }

    private static State Inspect(byte[] bytes)
    {
        if (bytes.Length < Math.Max(TextStart + TextSize, CaveGlobalsOffset + CaveGlobalsSize)) return State.Unknown;
        var patched = 0;
        foreach (var site in Sites)
        {
            var current = bytes.AsSpan(site.Offset, site.Stock.Length);
            if (current.SequenceEqual(site.Patched)) patched++;
            else if (!current.SequenceEqual(site.Stock)) return State.Unknown;
        }
        // The code must be the known build once the patch sites and the
        // worker cap are back at their stock values.
        var text = bytes.AsSpan(TextStart, TextSize).ToArray();
        foreach (var site in Sites)
            if (site.Offset >= TextStart && site.Offset < TextStart + TextSize)
                site.Stock.CopyTo(text, site.Offset - TextStart);
        foreach (var offset in WorkerCapOffsets) text[offset - TextStart] = StockWorkerCap;
        if (Convert.ToHexString(SHA256.HashData(text)).ToLowerInvariant() != StockTextSha256
            || bytes.AsSpan(CaveGlobalsOffset, CaveGlobalsSize).ContainsAnyExcept((byte)0))
            return State.Unknown;
        return patched == 0 ? State.Stock : patched == Sites.Length ? State.Patched : State.Partial;
    }
}
