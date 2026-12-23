using System.Security.Cryptography;
using Promod.Installer;
using Mono.Cecil;
using Mono.Cecil.Cil;
using Promod.Patcher;

// promod-installer-tests [scratch folder]: see the .csproj.
int failures = 0, checks = 0;
void Check<T>(string what, T expected, T actual)
{
    checks++;
    if (EqualityComparer<T>.Default.Equals(expected, actual)) return;
    failures++;
    Console.WriteLine("FAIL " + what + ": expected " + expected + ", got " + actual);
}

string scratch = Path.Combine(args.Length > 0 ? args[0] : Path.GetTempPath(), "promod-installer-tests-" + Environment.ProcessId);
Directory.CreateDirectory(scratch);
string? cloneDir = Environment.GetEnvironmentVariable("PROMOD_CLONE_DIR");
try
{
    Choosing();
    Languages(scratch);
    Bars(scratch);
    WinePaths();
    Copies(scratch, expectClones: false);
    if (!string.IsNullOrEmpty(cloneDir))
    {
        string there = Path.Combine(cloneDir, "promod-installer-tests-" + Environment.ProcessId);
        Directory.CreateDirectory(there);
        try { Copies(there, expectClones: true); }
        finally { Directory.Delete(there, true); }
    }
    else Console.WriteLine("clones not checked (set PROMOD_CLONE_DIR to a folder on btrfs or XFS)");
    EngineByPattern(scratch);
    LoaderCheck(scratch);
}
finally { Directory.Delete(scratch, true); }
Console.WriteLine(failures == 0 ? $"installer logic: {checks} checks passed" : $"installer logic: {failures} of {checks} checks failed");
return failures == 0 ? 0 : 1;

// --- what a run does ---------------------------------------------------
void Choosing()
{
    Check("new copy, known build", Clone.Step.Make, Clone.Choose(false, false, true, false, false));
    Check("new copy, unknown build", Clone.Step.Refuse, Clone.Choose(false, false, false, false, false));
    Check("new copy, unknown build allowed", Clone.Step.Make, Clone.Choose(false, false, false, false, true));
    Check("copy, known build", Clone.Step.Repair, Clone.Choose(true, false, true, true, false));
    Check("known copy, Steam updated: kept and repaired", Clone.Step.Repair, Clone.Choose(true, false, false, true, false));
    Check("unknown copy, unknown Steam", Clone.Step.Refuse, Clone.Choose(true, false, false, false, false));
    Check("unknown copy, Steam back to known", Clone.Step.Repair, Clone.Choose(true, false, true, false, false));
    Check("rebuild stopped, known Steam", Clone.Step.FinishRebuild, Clone.Choose(true, true, true, false, false));
    Check("rebuild stopped, unknown Steam", Clone.Step.Refuse, Clone.Choose(true, true, false, true, false));
    Check("rebuild stopped, unknown Steam allowed", Clone.Step.FinishRebuild, Clone.Choose(true, true, false, false, true));
    Check("other build: rebuilt when known", true, Clone.RebuildOnOtherBuild(true, false));
    Check("other build: kept when unknown", false, Clone.RebuildOnOtherBuild(false, false));
    Check("other build: rebuilt when allowed", true, Clone.RebuildOnOtherBuild(false, true));
}

// The installer's texts and the language it offers.
void Languages(string folder)
{
    var english = Texts.Table("en");
    static string Holes(string text) => string.Join(",", System.Text.RegularExpressions.Regex.Matches(text, @"\{\d\}").Select(hole => hole.Value).Order());
    foreach (var (code, _) in Texts.Languages)
    {
        var table = Texts.Table(code);
        Check(code + ": every text", string.Join(",", english.Keys.Order()), string.Join(",", table.Keys.Order()));
        Check(code + ": same placeholders", "", string.Join(",", english.Keys.Where(key => table.TryGetValue(key, out string? text) && Holes(text) != Holes(english[key]))));
        Check(code + ": y is a yes", true, table["yes"].Split(' ').Contains("y"));
        Check(code + ": n is no yes", false, table["yes"].Split(' ').Any(word => word is "" or "n" or "no"));
    }
    foreach (var (named, code) in new (string?, string?)[] { ("brazilian", "pt"), ("Portuguese (Brazil)", "pt"), ("pt_BR.UTF-8", "pt"), ("pt-BR", "pt"), ("English", "en"),
                 ("en_US.UTF-8", "en"), ("latam", "es"), ("Russian", "ru"), ("de", "de"), ("polish", "pl"), ("schinese", null), ("C", null), ("C.UTF-8", null), ("zh-CN", null), ("", null), (null, null) })
        Check("language of '" + named + "'", code, Texts.Match(named));
    Check("Enter keeps the language", "pt", Texts.Answer("", "pt"));
    Check("no input keeps the language", "pt", Texts.Answer(null, "pt"));
    Check("a number picks a language", "es", Texts.Answer(" 3 ", "pt"));
    foreach (string wrong in new[] { "0", "8", "-1", "y" }) Check("'" + wrong + "' asks again", null, Texts.Answer(wrong, "pt"));
    string apps = Path.Combine(folder, "library", "steamapps"), copy = Path.Combine(folder, "language-copy");
    Directory.CreateDirectory(Path.Combine(apps, "common", "Naval Action"));
    File.WriteAllText(Path.Combine(apps, "appmanifest_311310.acf"), "\"AppState\"\n{\n\t\"UserConfig\"\n\t{\n\t\t\"language\"\t\t\"french\"\n\t}\n}\n");
    Check("Steam's language for the game", "fr", Texts.Detect(Path.Combine(apps, "common", "Naval Action")));
    Check("no choice yet", null, Texts.Chosen(copy));
    Texts.Save(copy, "pl");
    Check("the choice is kept", "pl", Texts.Chosen(copy));
    string file = Path.Combine(copy, "NAPromod", Texts.FileName);
    File.WriteAllText(file, "pl\nen\n");
    Texts.Save(copy, "pl");
    Check("the same choice leaves the loader's line", "pl\nen\n", File.ReadAllText(file));
    Texts.Save(copy, "de");
    Check("a new choice starts over", "de\n", File.ReadAllText(file));
}

// The bar moves inside a big file and never ends the copy early.
void Bars(string folder)
{
    Check("bar at 0", "[" + new string('-', 40) + "]   0%", Screen.BarText(0));
    Check("bar at 45", "[" + new string('#', 18) + new string('-', 22) + "]  45%", Screen.BarText(0.45));
    Check("bar at 100", "[" + new string('#', 40) + "] 100%", Screen.BarText(1));
    string from = Path.Combine(folder, "big"), to = Path.Combine(folder, "big-copy");
    byte[] content = new byte[20 << 20];
    new Random(1).NextBytes(content);
    File.WriteAllBytes(from, content);
    var seen = new List<double>();
    void Seen(double part) => seen.Add(part);
    Progress.Changed += Seen;
    Progress.BeginCopy(content.Length);
    bool cloned = FileClone.Make(from, to);
    Progress.Changed -= Seen;
    Check("the copy holds the same", true, File.ReadAllBytes(to).AsSpan().SequenceEqual(content));
    Check("the copy keeps the time", File.GetLastWriteTimeUtc(from), File.GetLastWriteTimeUtc(to));
    Check("the bar moves inside a file", true, cloned || seen.Count(part => part > 0 && part < 0.9) >= 3);
    Check("a finished copy is at 90%", "0.90", seen[^1].ToString("0.00"));
    Check("the bar never goes back", true, seen.SequenceEqual(seen.Order()));
    FileClone.Reset();
}

void WinePaths()
{
    Check("Linux path under Wine", @"Z:\home\me\.steam\steam\steamapps\common\Naval Action",
          Clone.ForThisSystem("/home/me/.steam/steam/steamapps/common/Naval Action", true));
    Check("Linux path on Linux", "/home/me/Naval Action", Clone.ForThisSystem("/home/me/Naval Action", false));
    Check("Wine path on Linux", "/home/me/Naval Action", Clone.ForThisSystem(@"Z:\home\me\Naval Action", false));
    Check("Windows path on Windows", @"D:\Steam\Naval Action", Clone.ForThisSystem(@"D:\Steam\Naval Action", true));
}

// --- the copy ----------------------------------------------------------
void Copies(string root, bool expectClones)
{
    string label = expectClones ? " (clones)" : "";
    FileClone.Reset();
    string steam = FakeGame(Path.Combine(root, "steam"), "build one");
    string copy = Path.Combine(root, "copy");
    var made = Clone.Create(steam, copy);
    Check("made" + label + ": nothing shared", 0L, made.Linked);
    Check("made" + label + ": cloned", expectClones, made.Cloned > 0 && made.Copied == 0);
    Check("made" + label + ": copied", !expectClones, made.Copied > 0 && made.Cloned == 0);
    Check("made" + label + ": no partial folder left", false, Directory.Exists(copy + ".partial"));
    Check("made" + label + ": pristine assembly", "build one", Read(copy, "Client_Data/Managed/Assembly-CSharp.pristine.dll"));
    Check("made" + label + ": logs and steam_appid.txt not taken", false,
          File.Exists(Path.Combine(copy, "output.log")) || File.Exists(Path.Combine(copy, "steam_appid.txt")));
    Check("made" + label + ": data taken", "level zero", Read(copy, "Client_Data/level0"));
    Check("made" + label + ": no shared files in the manifest", 0, Clone.SharedFiles(copy).Count);
    Check("made" + label + ": manifest names the source", Path.GetFullPath(steam), Clone.SourceOf(copy));
    Check("made" + label + ": a complete copy", true, Clone.IsComplete(copy));
    Check("made" + label + ": the build", Sha("build one"), Clone.BuildOf(copy));
    Check("Steam's build", Sha("build one"), Clone.BuildOf(steam));
    // Steam writing its own file in place does not reach a copy of its own.
    WriteInPlace(steam, "Client_Data/level0", "level ZERO");
    Check("made" + label + ": Steam's write in place does not reach the copy", "level zero", Read(copy, "Client_Data/level0"));

    // A rerun: Steam changed a file (above), added one, the copy lost one;
    // the copy's own files and NAPromod/ stay as they are.
    Write(steam, "Client_Data/StreamingAssets/new.bundle", "a new bundle");
    File.Delete(Path.Combine(copy, "Client_Data/sharedassets0.assets"));
    Write(copy, "Client.exe", "patched exe");
    Write(copy, "Config/settings.cfg", "my settings");
    Write(copy, "NAPromod/update.json", "{}");
    Write(steam, "NAPromod/stray.txt", "never taken");
    var repaired = Clone.Repair(steam, copy);
    Check("repair" + label + ": same build", true, repaired.SameBuild);
    Check("repair" + label + ": added", 2, repaired.Added);
    Check("repair" + label + ": taken again", 1, repaired.Refreshed);
    Check("repair" + label + ": nothing shared", 0, repaired.Unshared + repaired.StillShared);
    Check("repair" + label + ": changed file", "level ZERO", Read(copy, "Client_Data/level0"));
    Check("repair" + label + ": new file", "a new bundle", Read(copy, "Client_Data/StreamingAssets/new.bundle"));
    Check("repair" + label + ": lost file", "assets", Read(copy, "Client_Data/sharedassets0.assets"));
    Check("repair" + label + ": Client.exe is the copy's", "patched exe", Read(copy, "Client.exe"));
    Check("repair" + label + ": Config is the copy's", "my settings", Read(copy, "Config/settings.cfg"));
    Check("repair" + label + ": NAPromod is the copy's", false, File.Exists(Path.Combine(copy, "NAPromod/stray.txt")));
    Check("repair" + label + ": no temporary files", 0, Directory.EnumerateFiles(copy, "*.promod-new", SearchOption.AllDirectories).Count());
    var again = Clone.Repair(steam, copy);
    Check("repair twice" + label + ": nothing to do", 0, again.Added + again.Refreshed + again.Unshared);

    // Steam gets another build: the repair changes nothing and says so.
    Write(steam, "Client_Data/Managed/Assembly-CSharp.dll", "build two");
    Write(steam, "Client_Data/level1", "a new level");
    File.Delete(Path.Combine(steam, "Client_Data/resources.assets"));
    string before = Tree(copy);
    var other = Clone.Repair(steam, copy);
    Check("other build" + label + ": seen", false, other.SameBuild);
    Check("other build" + label + ": Steam's build", Sha("build two"), other.SteamBuild);
    Check("other build" + label + ": nothing shared drifted", 0, other.DriftedUnderOtherBuild.Count);
    Check("other build" + label + ": the copy is unchanged", before, Tree(copy));

    // ... and the copy is made again from it, in place.
    Write(copy, "Client.exe.before-engine-perf", "old stock exe");
    Write(copy, "Client_Data/Managed/Promod.Client.dll", "the loader");
    var rebuilt = Clone.Rebuild(steam, copy);
    Check("rebuild" + label + ": nothing shared", 0L, rebuilt.Linked);
    Check("rebuild" + label + ": new build", Sha("build two"), Clone.BuildOf(copy));
    Check("rebuild" + label + ": new pristine", "build two", Read(copy, "Client_Data/Managed/Assembly-CSharp.pristine.dll"));
    Check("rebuild" + label + ": Client.exe from Steam", "stock exe", Read(copy, "Client.exe"));
    Check("rebuild" + label + ": old stock exe removed", false, File.Exists(Path.Combine(copy, "Client.exe.before-engine-perf")));
    Check("rebuild" + label + ": old loader removed (the patcher puts it back)", false,
          File.Exists(Path.Combine(copy, "Client_Data/Managed/Promod.Client.dll")));
    Check("rebuild" + label + ": file the new build has not removed", false, File.Exists(Path.Combine(copy, "Client_Data/resources.assets")));
    Check("rebuild" + label + ": new file", "a new level", Read(copy, "Client_Data/level1"));
    Check("rebuild" + label + ": Config kept", "my settings", Read(copy, "Config/settings.cfg"));
    Check("rebuild" + label + ": NAPromod kept", "{}", Read(copy, "NAPromod/update.json"));
    Check("rebuild" + label + ": done", false, Clone.RebuildPending(copy));
    Check("rebuild" + label + ": same build now", true, Clone.Repair(steam, copy).SameBuild);

    // What the player keeps in the copy stays, and nothing behind a link is
    // touched: a Wine prefix's dosdevices/z: leads to /, here to `outside`.
    string outside = Path.Combine(root, "outside");
    Write(outside, "home/letters.txt", "not the copy's");
    Write(outside, "Client_Data/Managed/other.dll", "not the copy's");
    Write(copy, "backup/Promod.Client.dll", "my backup");
    Write(copy, "play.sh", "my script");
    Write(copy, "Client_Data/StreamingAssets/mine.txt", "my file");
    Write(copy, "Client_Data/Managed/old.dll", "left by the old build");
    Directory.CreateDirectory(Path.Combine(copy, ".protonprefix/pfx/dosdevices"));
    Directory.CreateSymbolicLink(Path.Combine(copy, ".protonprefix/pfx/dosdevices/z:"), outside);
    Directory.CreateSymbolicLink(Path.Combine(copy, "Client_Data/Managed/linked"), Path.Combine(outside, "Client_Data/Managed"));
    string untouched = Tree(outside);
    Write(steam, "Client_Data/Managed/Assembly-CSharp.dll", "build three");
    File.Delete(Path.Combine(steam, "Client_Data/level1"));
    Clone.Rebuild(steam, copy);
    Check("rebuild with a link" + label + ": nothing outside the copy is touched", untouched, Tree(outside));
    Check("rebuild" + label + ": the player's files stay", "my backup,my script,my file", Read(copy, "backup/Promod.Client.dll") + ","
          + Read(copy, "play.sh") + "," + Read(copy, "Client_Data/StreamingAssets/mine.txt"));
    Check("rebuild" + label + ": the old build's files go", false, File.Exists(Path.Combine(copy, "Client_Data/level1"))
          || File.Exists(Path.Combine(copy, "Client_Data/Managed/old.dll")));
    // The same for a copy without the list of the game's files (an older installer's) and one without any manifest.
    foreach (string manifest in new[] { "{\"format\":1,\"files\":[]}", "" })
    {
        if (manifest == "") File.Delete(Path.Combine(copy, Clone.CopyManifest));
        else File.WriteAllText(Path.Combine(copy, Clone.CopyManifest), manifest);
        Write(copy, "Client_Data/oldlevel", "left by the old build");
        Clone.Rebuild(steam, copy);
        string which = manifest == "" ? "no manifest" : "format 1";
        Check("rebuild, " + which + label + ": nothing outside the copy is touched", untouched, Tree(outside));
        Check("rebuild, " + which + label + ": the player's files stay", true, File.Exists(Path.Combine(copy, "backup/Promod.Client.dll"))
              && File.Exists(Path.Combine(copy, "play.sh")));
        Check("rebuild, " + which + label + ": the old build's files go", false, File.Exists(Path.Combine(copy, "Client_Data/oldlevel")));
    }
    // A game folder with such a link: not followed back up; one that leads elsewhere is.
    string moved = Path.Combine(root, "moved"), part = Path.Combine(root, "part");
    FakeGame(moved, "build one");
    Write(part, "a.bundle", "on another disk");
    Directory.CreateSymbolicLink(Path.Combine(moved, "up"), root);
    Directory.CreateSymbolicLink(Path.Combine(moved, "Client_Data/StreamingAssets"), part);
    Write(moved, ".protonprefix/pfx/dosdevices/z/letters.txt", "as a link under Wine looks");
    var found = Clone.GameFiles(moved).Select(f => Path.GetRelativePath(moved, f)).ToList();
    Check("game folder with links" + label + ": the part on another disk is found", true, found.Contains("Client_Data/StreamingAssets/a.bundle"));
    Check("game folder with links" + label + ": a link back up is not followed", false, found.Any(f => f.StartsWith("up")));
    Check("game folder with links" + label + ": a Wine prefix's drives are not entered", false, found.Any(f => f.Contains("letters")));
    Directory.Delete(moved, true);
    Directory.Delete(part, true);
    Directory.Delete(outside, true);

    // Times a FAT disk rounded: the same files, not taken again.
    string level = Path.Combine(copy, "Client_Data/level0");
    File.SetLastWriteTimeUtc(level, File.GetLastWriteTimeUtc(level).AddSeconds(1.5));
    Check("repair" + label + ": a time rounded to 2 s is the same file", 0, Clone.Repair(steam, copy).Refreshed);

    // A rebuild that stopped half way is still a copy, and is finished.
    File.WriteAllText(Path.Combine(copy, Clone.RebuildMarker), "x");
    File.Delete(Path.Combine(copy, "Client_Data/Managed/Assembly-CSharp.pristine.dll"));
    File.Delete(Path.Combine(copy, "Client.exe"));
    Check("stopped rebuild" + label + ": still a copy", true, Clone.IsComplete(copy));
    Check("stopped rebuild" + label + ": pending", true, Clone.RebuildPending(copy));
    Clone.Rebuild(steam, copy);
    Check("stopped rebuild" + label + ": finished", true, Clone.IsComplete(copy) && !Clone.RebuildPending(copy)
          && File.Exists(Path.Combine(copy, "Client.exe")));
    Directory.Delete(copy, true);
    Directory.Delete(steam, true);

    if (expectClones) return;   // hard links: on any Linux file system
    // --share-files: the data are hard links to Steam's (code never is).
    FileClone.Reset();
    steam = FakeGame(Path.Combine(root, "steam"), "build one");
    made = Clone.Create(steam, copy, shareFiles: true);
    Check("shared: linked", true, made.Linked > 0);
    var shared = Clone.SharedFiles(copy);
    Check("shared: data in the manifest", true, shared.Contains("Client_Data/level0") && shared.Contains("Client_Data/resources.assets"));
    Check("shared: code never", false, shared.Any(Clone.Code) || shared.Contains("Client.exe") || shared.Any(f => f.StartsWith("Config/")));
    WriteInPlace(steam, "Client_Data/level0", "level ZERO");
    Check("shared: Steam's write in place reaches the copy", "level ZERO", Read(copy, "Client_Data/level0"));
    // Steam gets another build, rewriting a shared file in place: the copy now holds the new data.
    Write(steam, "Client_Data/Managed/Assembly-CSharp.dll", "build two");
    WriteInPlace(steam, "Client_Data/resources.assets", "NEW RESOURCES");
    var drift = Clone.Repair(steam, copy);
    Check("shared, other build: drift found", "Client_Data/level0,Client_Data/resources.assets",
          string.Join(",", drift.DriftedUnderOtherBuild));
    // Back to one build: the repair makes the shared files the copy's own.
    Write(steam, "Client_Data/Managed/Assembly-CSharp.dll", "build one");
    var unshared = Clone.Repair(steam, copy);
    Check("shared, rerun: made the copy's own", shared.Count, unshared.Unshared);
    Check("shared, rerun: none left", 0, Clone.SharedFiles(copy).Count);
    WriteInPlace(steam, "Client_Data/level0", "level 0 again");
    Check("shared, rerun: Steam's write no longer reaches the copy", "level ZERO", Read(copy, "Client_Data/level0"));
    Check("shared, rerun without the choice: not recorded", false, Clone.Shares(copy));
    // Rerun with --share-files: linked to Steam's again, and an update (which reads the choice) keeps it.
    var relinked = Clone.Repair(steam, copy, shareFiles: true);
    Check("share again: linked", shared.Count, relinked.StillShared);
    Check("share again: recorded", true, Clone.Shares(copy));
    Write(steam, "Client_Data/level0", "level 0, new file");
    Write(steam, "Client_Data/level9", "an added level");
    var kept = Clone.Repair(steam, copy, Clone.Shares(copy));
    Check("share kept: files", shared.Count + 1, kept.StillShared);
    Check("share kept: added and taken again", "1,1", kept.Added + "," + kept.Refreshed);
    Check("share kept: Steam's new file", "level 0, new file", Read(copy, "Client_Data/level0"));
    Check("share kept: code never", false, Clone.SharedFiles(copy).Any(Clone.MustCopy));
    Write(steam, "Client_Data/Managed/Assembly-CSharp.dll", "build two");
    Clone.Rebuild(steam, copy, Clone.Shares(copy));
    Check("share kept through a rebuild", true, Clone.Shares(copy) && Clone.SharedFiles(copy).Contains("Client_Data/level9"));
    // A manifest cut short (a power cut mid-write): read as none, nothing thrown; the next repair writes it whole.
    string cutManifest = Path.Combine(copy, Clone.CopyManifest);
    File.WriteAllText(cutManifest, "{\"format\": 1, \"files\": [[\"Client_Da");
    Check("cut manifest: shared files read without it", true, Clone.SharedFiles(copy).Count > 0);
    Check("cut manifest: nothing to unshare", 0, Clone.UnshareCode(copy));
    Check("cut manifest: no share choice", false, Clone.Shares(copy));
    Clone.Repair(steam, copy);
    Check("cut manifest: written whole again", true, System.Text.Json.Nodes.JsonNode.Parse(File.ReadAllText(cutManifest)) is System.Text.Json.Nodes.JsonObject);
    Check("cut manifest: no temporary file left", false, File.Exists(cutManifest + ".tmp"));
    // Free space is asked of the folder itself, not of /.
    if (Directory.Exists("/dev/shm"))
        Check("free space: another disk's is its own", true,
              Math.Abs(Clone.FreeSpace("/dev/shm")!.Value - new DriveInfo("/dev/shm").AvailableFreeSpace) < 64L << 20);
    Directory.Delete(copy, true);
    Directory.Delete(steam, true);
}

string FakeGame(string folder, string build)
{
    Write(folder, "Client.exe", "stock exe");
    Write(folder, "UnityPlayer.dll", "player");
    Write(folder, "Client_Data/Managed/Assembly-CSharp.dll", build);
    Write(folder, "Client_Data/Managed/UnityEngine.dll", "engine");
    Write(folder, "Client_Data/Mono/mono.dll", "mono");
    Write(folder, "Client_Data/Mono/etc/mono/config", "mono config");
    Write(folder, "Client_Data/level0", "level zero");
    Write(folder, "Client_Data/resources.assets", "resources");
    Write(folder, "Client_Data/sharedassets0.assets", "assets");
    Write(folder, "Config/settings.cfg", "default settings");
    Write(folder, "output.log", "a log");
    Write(folder, "steam_appid.txt", "311310");
    // Times far apart from "now", as Steam's files are.
    foreach (string file in Directory.EnumerateFiles(folder, "*", SearchOption.AllDirectories))
        File.SetLastWriteTimeUtc(file, new DateTime(2024, 5, 1, 12, 0, 0, DateTimeKind.Utc));
    return folder;
}

static void Write(string root, string relative, string text)
{
    string path = Path.Combine(root, relative);
    Directory.CreateDirectory(Path.GetDirectoryName(path)!);
    string fresh = path + ".test-new";
    File.WriteAllText(fresh, text);
    File.Move(fresh, path, true);   // a new file, as Steam's updates write them
}

// The same file, new content: what reaches every name of a hard link.
static void WriteInPlace(string root, string relative, string text)
{
    using var file = new FileStream(Path.Combine(root, relative), FileMode.Open, FileAccess.Write);
    file.SetLength(0);
    var bytes = System.Text.Encoding.UTF8.GetBytes(text);
    file.Write(bytes);
}

static string Read(string root, string relative) => File.ReadAllText(Path.Combine(root, relative));

static string Sha(string text) => Convert.ToHexString(SHA256.HashData(System.Text.Encoding.UTF8.GetBytes(text))).ToLowerInvariant();

static string Tree(string root) => string.Join("\n", Directory.EnumerateFiles(root, "*", SearchOption.AllDirectories)
    .OrderBy(f => f, StringComparer.Ordinal)
    .Select(f => Path.GetRelativePath(root, f) + " " + File.ReadAllText(f) + " " + File.GetLastWriteTimeUtc(f).Ticks));

// --- the engine fixes on a build the installer does not know -----------
void EngineByPattern(string root)
{
    // The known build's sites (EnginePatch.Sites), placed elsewhere in made-up bytes.
    byte[] stockLoop = Convert.FromHexString("3bdf7d1b85db7911488b4e104533c0418d5001ff1559f7c000ffc33bdf7ce5");
    byte[] fixedLoop = Convert.FromHexString("85db791b31c085ff0f48c729d87e10488b4e1089c24531c0ff1554f7c00090");
    byte[] cap = Convert.FromHexString("81fb800000007e05bb80000000");
    var random = new Random(7);
    byte[] Made(int size)
    {
        var bytes = new byte[size];
        random.NextBytes(bytes);
        return bytes;
    }
    string game = Path.Combine(root, "engine");
    Directory.CreateDirectory(game);
    string exe = Path.Combine(game, "Client.exe");

    var bytes = Made(1 << 20);
    stockLoop.CopyTo(bytes, 300_000);
    cap.CopyTo(bytes, 700_001);
    var (caps, loops) = EnginePatch.FindFixes(bytes);
    Check("pattern: one cap", "700001", string.Join(",", caps));
    Check("pattern: one wake loop", "300000", string.Join(",", loops));
    File.WriteAllBytes(exe, bytes);
    string report = EnginePatch.ApplyFound(game, 4);
    var after = File.ReadAllBytes(exe);
    Check("by pattern: the known build's fixed wake loop", Convert.ToHexString(fixedLoop), Convert.ToHexString(after, 300_000, fixedLoop.Length));
    Check("by pattern: cap bytes", "4,4", after[700_003] + "," + after[700_010]);
    int changed = 0;
    for (int i = 0; i < bytes.Length; i++) if (bytes[i] != after[i]) changed++;
    Check("by pattern: nothing else changed", true, changed <= fixedLoop.Length + 2);
    Check("by pattern: stock kept beside it", Convert.ToHexString(SHA256.HashData(bytes)),
          Convert.ToHexString(SHA256.HashData(File.ReadAllBytes(exe + ".before-engine-perf"))));
    Check("by pattern: report", true, report.Contains("at most 4 job workers") && report.Contains("one ReleaseSemaphore per signal"));
    // Again: the loop is seen as fixed, the cap moves.
    report = EnginePatch.ApplyFound(game, 128);
    after = File.ReadAllBytes(exe);
    Check("by pattern twice: already fixed", true, report.Contains("(already)"));
    Check("by pattern twice: cap back", "128,128", after[700_003] + "," + after[700_010]);
    Check("by pattern twice: loop unchanged", Convert.ToHexString(fixedLoop), Convert.ToHexString(after, 300_000, fixedLoop.Length));

    // Two matches (or none): left out, and the file is not written.
    File.Delete(exe + ".before-engine-perf");
    bytes = Made(1 << 20);
    stockLoop.CopyTo(bytes, 100_000);
    stockLoop.CopyTo(bytes, 500_000);
    var notCap = Convert.FromHexString("81fb800000007e05bb40000000");   // cmp 0x80, mov 0x40: not the cap
    notCap.CopyTo(bytes, 800_000);
    File.WriteAllBytes(exe, bytes);
    report = EnginePatch.ApplyFound(game, 4);
    Check("ambiguous: file unchanged", Convert.ToHexString(SHA256.HashData(bytes)), Convert.ToHexString(SHA256.HashData(File.ReadAllBytes(exe))));
    Check("ambiguous: no backup made", false, File.Exists(exe + ".before-engine-perf"));
    Check("ambiguous: reported", true, report.Contains("worker cap not found (0 matches)") && report.Contains("(2 stock, 0 patched matches)"));
    // A worker cap out of range is refused.
    bool refused = false;
    try { EnginePatch.ApplyFound(game, 0); } catch (InvalidOperationException) { refused = true; }
    Check("worker cap 0 refused", true, refused);
}

// --- the game members the loader uses (LoaderReferences) ----------------
void LoaderCheck(string root)
{
    // A made-up game: Assembly-CSharp with Game.Ship { void Sink(); int Guns; }
    // and Game.Port, and a loader that uses all of them; then a "new build"
    // without Sink and Port.
    string known = Path.Combine(root, "known"), changed = Path.Combine(root, "changed");
    Directory.CreateDirectory(known);
    Directory.CreateDirectory(changed);
    MakeGame(Path.Combine(known, "Assembly-CSharp.dll"), withSink: true, withPort: true);
    MakeGame(Path.Combine(changed, "Assembly-CSharp.dll"), withSink: false, withPort: false);
    string loader = Path.Combine(root, "Promod.Client.dll");
    MakeLoader(Path.Combine(known, "Assembly-CSharp.dll"), loader);
    Check("loader check, known build: nothing missing", "", string.Join(",", LoaderReferences.Missing(loader, known)));
    Check("loader check, new build: what it lacks", "Game.Port,Game.Port::.ctor,Game.Ship::Sink",
          string.Join(",", LoaderReferences.Missing(loader, changed)));
    // The private members the loader names in HiddenMembers.
    string hidden = Path.Combine(root, "Hidden.dll");
    MakeLoader(Path.Combine(known, "Assembly-CSharp.dll"), hidden, "Game.Ship::crew", "Game.Ship::Guns", "Game.Ship::Reload", "Game.Gone::x");
    Check("loader check, private members: the public, the renamed and the gone",
          "Game.Gone::x (private),Game.Ship::Guns (private),Game.Ship::Reload (private)", string.Join(",", LoaderReferences.Missing(hidden, known)));
    Check("loader check report", true, LoaderReferences.Report(LoaderReferences.Missing(loader, changed)).Contains("lacks 3 game members"));
    Check("loader check, known build report", true, LoaderReferences.Report(new List<string>()).StartsWith("Promod's loader: every"));
    // No Assembly-CSharp at all: every game type is missing, nothing throws.
    string empty = Path.Combine(root, "empty");
    Directory.CreateDirectory(empty);
    Check("loader check, no game assembly", true, LoaderReferences.Missing(loader, empty).Contains("Game.Ship"));
}

static void MakeGame(string path, bool withSink, bool withPort)
{
    using var assembly = AssemblyDefinition.CreateAssembly(new AssemblyNameDefinition("Assembly-CSharp", new Version(0, 0, 0, 0)),
                                                           "Assembly-CSharp", ModuleKind.Dll);
    var module = assembly.MainModule;
    var ship = new TypeDefinition("Game", "Ship", TypeAttributes.Public | TypeAttributes.Class, module.TypeSystem.Object);
    ship.Fields.Add(new FieldDefinition("Guns", FieldAttributes.Public, module.TypeSystem.Int32));
    ship.Fields.Add(new FieldDefinition("crew", FieldAttributes.Private, module.TypeSystem.Int32));
    if (withSink) ship.Methods.Add(Body(new MethodDefinition("Sink", MethodAttributes.Public, module.TypeSystem.Void)));
    ship.Methods.Add(Constructor(module));
    module.Types.Add(ship);
    if (withPort)
    {
        var port = new TypeDefinition("Game", "Port", TypeAttributes.Public | TypeAttributes.Class, module.TypeSystem.Object);
        port.Methods.Add(Constructor(module));
        module.Types.Add(port);
    }
    assembly.Write(path);
}

static MethodDefinition Constructor(ModuleDefinition module) =>
    Body(new MethodDefinition(".ctor", MethodAttributes.Public | MethodAttributes.HideBySig | MethodAttributes.SpecialName
                              | MethodAttributes.RTSpecialName, module.TypeSystem.Void));

static MethodDefinition Body(MethodDefinition method)
{
    method.Body.GetILProcessor().Emit(OpCodes.Ret);
    return method;
}

// A loader whose one method news a Ship and a Port, reads Guns and calls Sink.
static void MakeLoader(string game, string path, params string[] hidden)
{
    using var gameAssembly = AssemblyDefinition.ReadAssembly(game);
    using var assembly = AssemblyDefinition.CreateAssembly(new AssemblyNameDefinition("Promod.Client", new Version(1, 0, 0, 0)),
                                                           "Promod.Client", ModuleKind.Dll);
    var module = assembly.MainModule;
    var ship = gameAssembly.MainModule.GetType("Game.Ship");
    var port = gameAssembly.MainModule.GetType("Game.Port");
    var client = new TypeDefinition("Promod.Client", "PromodClient", TypeAttributes.Public | TypeAttributes.Class, module.TypeSystem.Object);
    var use = new MethodDefinition("Use", MethodAttributes.Public | MethodAttributes.Static, module.TypeSystem.Int32);
    var il = use.Body.GetILProcessor();
    il.Emit(OpCodes.Newobj, module.ImportReference(port.Methods.Single(m => m.IsConstructor)));
    il.Emit(OpCodes.Pop);
    il.Emit(OpCodes.Newobj, module.ImportReference(ship.Methods.Single(m => m.IsConstructor)));
    il.Emit(OpCodes.Dup);
    il.Emit(OpCodes.Call, module.ImportReference(ship.Methods.Single(m => m.Name == "Sink")));
    il.Emit(OpCodes.Ldfld, module.ImportReference(ship.Fields.Single(f => f.Name == "Guns")));
    il.Emit(OpCodes.Ret);
    client.Methods.Add(use);
    module.Types.Add(client);
    if (hidden.Length > 0)
    {
        var names = new TypeDefinition("Promod.Client", "HiddenMembers", TypeAttributes.Class | TypeAttributes.Abstract | TypeAttributes.Sealed,
                                       module.TypeSystem.Object);
        foreach (string name in hidden)
            names.Fields.Add(new FieldDefinition("M" + names.Fields.Count, FieldAttributes.Assembly | FieldAttributes.Static | FieldAttributes.Literal
                             | FieldAttributes.HasDefault, module.TypeSystem.String) { Constant = name });
        module.Types.Add(names);
    }
    assembly.Write(path);
}
