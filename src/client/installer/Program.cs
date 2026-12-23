using System.Reflection;
using Promod.Installer;
using Promod.Patcher;
using Promod.UiExport;

// promod-install [--game <Steam's Naval Action folder>] [--target <folder>] [--no-shortcut] [--yes]
//                [--no-engine-patch] [--workers N] [--no-link] [--share-files] [--allow-unknown-build]
// promod-install --update --target <Promod copy> [--restart] [--wait-pid <game process>]
// promod-install --remove-link --target <Promod copy>
//
// Makes (or repairs) a Promod copy of Naval Action: the Steam folder is only
// read. The copy's files are its own (Clone.cs): a Steam update never
// reaches it. Run again over an existing copy, it repairs it (Clone.Repair:
// files missing or changed are taken again from Steam's folder) and patches
// it again; with a new game build in Steam's folder that this installer
// knows, it makes the copy again from it (Clone.Rebuild), keeping NAPromod/.
// --share-files links the copy's data to Steam's instead (no extra disk;
// Steam updates then reach it; an update keeps that choice). --allow-unknown-build patches a game build
// this installer does not know, at the player's own risk: servers refuse a
// build other than their own, and only the frame-rate fixes it can find by
// pattern are made (EnginePatch.ApplyFound).
// The copy's Client.exe gets the engine fixes (EnginePatch.cs; off with
// --no-engine-patch), and on Linux (Proton) at most 4 job workers.
//
// Before any work it asks to confirm the language it found (Texts.cs;
// NAPromod/language.txt) and, once per copy, whether Promod may update itself
// (NAPromod/update.json; --yes answers no). Then the player sees one bar
// (Screen.cs); what each step did goes to NAPromod/install.log. The loader, when the player says
// "Install now", runs a newer installer with --update: the copy is patched
// again as it is (engine fixes kept as they were), without Steam's folder,
// and with --restart the game starts again. --wait-pid names the game that
// started it: the update waits for it to exit before touching a file.
//
// The copy also gets the navalpromod:// server links (ProtocolLink.cs), for
// the installing user: a link opens the game on that server, which asks
// before joining. --no-link leaves the links as they are; --remove-link
// takes them away from a copy. An update keeps links that open another copy.
const string SteamAppId = "311310";
string? game = null, target = null;
bool shortcut = true, unattended = false, enginePatch = true, update = false, restart = false, link = true, removeLink = false;
bool shareFiles = false, allowUnknown = false;
int? workers = null, waitPid = null;
for (int i = 0; i < args.Length; i++)
{
    switch (args[i])
    {
        case "--game" when i + 1 < args.Length: game = args[++i]; break;
        case "--target" when i + 1 < args.Length: target = args[++i]; break;
        case "--no-shortcut": shortcut = false; break;
        case "--yes": unattended = true; break;
        case "--no-engine-patch": enginePatch = false; break;
        case "--workers" when i + 1 < args.Length && int.TryParse(args[i + 1], out var n): workers = n; i++; break;
        case "--update": update = true; break;
        case "--restart": restart = true; break;
        case "--no-link": link = false; break;
        case "--remove-link": removeLink = true; break;
        case "--share-files": shareFiles = true; break;
        case "--allow-unknown-build": allowUnknown = true; break;
        case "--wait-pid" when i + 1 < args.Length && int.TryParse(args[i + 1], out var pid): waitPid = pid; i++; break;
        default:
            Console.Error.WriteLine("usage: promod-install [--game <Naval Action folder>] [--target <folder>] [--no-shortcut] [--yes]"
                + " [--no-engine-patch] [--workers N] [--no-link] [--share-files] [--allow-unknown-build]\n       promod-install --update --target <Promod copy> [--restart] [--wait-pid <game process>]"
                + "\n       promod-install --remove-link --target <Promod copy>");
            return 2;
    }
}
if (update && target == null)
{
    Console.Error.WriteLine("--update needs --target <Promod copy>");
    return 2;
}
if (removeLink && target == null)
{
    Console.Error.WriteLine("--remove-link needs --target <Promod copy>");
    return 2;
}
if (update) unattended = true;
if (removeLink)
{
    string copy = Path.GetFullPath(target!);
    if (!Clone.IsComplete(copy))
    {
        Console.Error.WriteLine(copy + " is not a Promod copy.");
        return 1;
    }
    try { Console.WriteLine(ProtocolLink.Remove(copy)); }
    catch (Exception error) when (error is IOException or UnauthorizedAccessException or System.Security.SecurityException)
    {
        Console.Error.WriteLine("Could not remove the server links: " + error.Message);
        return 1;
    }
    return 0;
}

// The questions are for someone at the keyboard.
bool asks = !unattended && !Console.IsInputRedirected;
int Finish(int code)
{
    if (asks) Screen.Ask("\n" + Texts.T("close") + "\n");
    return code;
}
Screen.Start();
if (Screen.Interactive) Texts.Use(update && Texts.Chosen(Path.GetFullPath(target!)) is string kept ? kept : Texts.Detect(null));

// An update runs with nobody watching (the game started it and closed):
// everything it says also goes to <copy>/NAPromod/update/install.log (only
// in a Promod copy: nothing is written into any other folder).
if (update && Clone.IsComplete(Path.GetFullPath(target!))) UpdateLog.Start(Path.GetFullPath(target!), args);
const string Header = "Naval Action Promod - free software (GNU AGPL 3.0)";
Console.WriteLine(Header);
Screen.Show(Header);
Screen.Show("");
if (update)
{
    int code = Update(Path.GetFullPath(target!), restart, waitPid, game);
    Console.WriteLine("Exit code " + code + ".");
    return Finish(code);
}
try
{
    game ??= SteamLibrary.FindGame()
        ?? throw new InvalidOperationException(Screen.Interactive ? Texts.T("not_found")
            : "Naval Action was not found in Steam. Install it, or name its folder with --game.");
    game = Path.GetFullPath(game);
    if (!SteamLibrary.IsGame(game)) throw new InvalidOperationException(Texts.T("not_game", game));
    Console.WriteLine("Game:   " + game);
    string steamBuild = Clone.BuildOf(game);
    bool knownBuild = steamBuild == PromodPatcher.KnownAssemblySha256;

    target = Path.GetFullPath(target ?? DefaultTarget(game));
    if (target.StartsWith(game.TrimEnd(Path.DirectorySeparatorChar) + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase)
        || string.Equals(target, game, StringComparison.OrdinalIgnoreCase))
        throw new InvalidOperationException("The Promod copy must be outside the Steam game folder.");
    bool existing = Clone.IsComplete(target), pending = Clone.RebuildPending(target);
    bool copyKnown = existing && !pending && Clone.BuildOf(target) == PromodPatcher.KnownAssemblySha256;
    var step = Clone.Choose(existing, pending, knownBuild, copyKnown, allowUnknown);
    if (step == Clone.Step.Refuse)
        throw new InvalidOperationException(Screen.Interactive ? Texts.T("unknown_build")
                                            : "This Naval Action is not the build Promod knows. Verify the game files in Steam and run the installer again"
                                            + " (or, at your own risk, with --allow-unknown-build).");
    if (!knownBuild && allowUnknown)
    {
        string unknown = "Steam has game build " + steamBuild[..12] + ", which this installer does not know (--allow-unknown-build). "
                         + "Promod may not work on it, and servers refuse a build other than their own.";
        Screen.Warn(unknown, unknown);
    }
    Console.WriteLine("Copy:   " + target);
    // Every question comes before the work, so the player can walk away.
    string? language = asks ? AskLanguage(target, game) : null;
    bool? automatic = AskAboutUpdates(target, asks);
    Hardening.WarnAboutParent(target);

    switch (step)
    {
        case Clone.Step.Make:
            Console.WriteLine("Making the Promod copy (the Steam files are only read)...");
            Console.WriteLine(Made(Clone.Create(game, target, shareFiles)));
            break;
        case Clone.Step.FinishRebuild:
            Console.WriteLine("An earlier run stopped while making the copy again: finishing it (NAPromod/ is kept)...");
            Hardening.ProtectExisting(target);
            Console.WriteLine(Made(Clone.Rebuild(game, target, shareFiles)));
            break;
        default:
            Console.WriteLine("A Promod copy is already there: repairing it and patching it again.");
            Hardening.ProtectExisting(target);
            var repaired = Clone.Repair(game, target, shareFiles);
            Console.WriteLine(Report(repaired));
            if (repaired.SameBuild) break;
            if (Clone.RebuildOnOtherBuild(knownBuild, allowUnknown))
            {
                Console.WriteLine("Steam has another game build: making the copy again from it (NAPromod/ is kept)...");
                Console.WriteLine(Made(Clone.Rebuild(game, target, shareFiles)));
            }
            else
                Console.WriteLine("Steam has a game build Promod does not know yet; the copy keeps the build Promod knows "
                                  + "and is patched again as it is.");
            break;
    }

    Progress.After(0);
    Console.WriteLine(PatchLoader(target, allowUnknown));
    Progress.After(0.3);

    // Measured under Proton only, so the worker cap stays off on Windows.
    int cap = workers ?? (OperatingSystem.IsWindows() ? EnginePatch.StockWorkerCap : EnginePatch.ProtonWorkerCap);
    try { Console.WriteLine(EnginePatch.Apply(target, enginePatch, cap)); }
    catch (InvalidOperationException error) when (allowUnknown && enginePatch)
    {
        Console.WriteLine("Engine fixes: " + error.Message + "; looking for them by pattern...");
        Console.WriteLine(EnginePatch.ApplyFound(target, cap));
    }
    catch (InvalidOperationException error) { Console.WriteLine("Engine fixes skipped: " + error.Message); }

    // Steam starts the game's own login otherwise; this also lets the
    // Promod client take a Steam ticket outside the Steam launcher.
    File.WriteAllText(Path.Combine(target, "steam_appid.txt"), SteamAppId);

    Progress.After(0.4);
    Console.WriteLine("Exporting the port interface from your game...");
    foreach (string line in Exporter.ExportAll(target, Path.Combine(target, "NAPromod", "ui"))) Console.WriteLine("  " + line);
    Console.WriteLine(LocalServer.Install(target));

    bool onDesktop = false;
    if (shortcut && OperatingSystem.IsWindows())
    {
        try
        {
            string? path = Shortcut.Desktop(target);
            if (path != null) { onDesktop = true; Console.WriteLine("Shortcut: " + path); }
        }
        catch (Exception error) { Console.WriteLine("No desktop shortcut (" + error.Message + ")."); }
    }

    if (link) Console.WriteLine(Links(() => ProtocolLink.Install(target)));

    if (language != null) Texts.Save(target, language);
    if (automatic is bool auto) SaveUpdates(target, auto);
    Progress.After(1);

    Console.WriteLine();
    Console.WriteLine("Done. Start " + Path.Combine(target, "Client.exe") + (OperatingSystem.IsWindows() ? " (or the desktop shortcut)." : "."));
    if (!OperatingSystem.IsWindows())
        Console.WriteLine("On Linux: add that Client.exe to Steam as a non-Steam game and run it with Proton.");
    Console.WriteLine("Keep Steam running so servers that check Steam accept you.");
    Screen.End();
    Screen.Show("\n" + Texts.T("done"));
    string client = Path.Combine(target, "Client.exe");
    Screen.Show(!OperatingSystem.IsWindows() ? Texts.T("start_linux", client) : onDesktop ? Texts.T("start") : Texts.T("start_file", client));
    Screen.Show(Texts.T("steam"));
    Screen.SaveDetails(Path.Combine(target, "NAPromod", "install.log"));
    return Finish(0);
}
catch (Exception error) when (error is InvalidOperationException or IOException or UnauthorizedAccessException or BadImageFormatException)
{
    Console.WriteLine("Install failed: " + error);
    Screen.End();
    Console.Error.WriteLine();
    Console.Error.WriteLine(Screen.Interactive ? Texts.T("failed", error.Message) : "Install failed: " + error.Message);
    if (Screen.SaveDetails(Path.Combine(Path.GetTempPath(), "promod-install-" + Guid.NewGuid().ToString("N")[..12] + ".log")) is string details) Console.Error.WriteLine(Texts.T("details", details));
    return Finish(1);
}

// The loader's update: the copy patched again with this installer's loader,
// its engine fixes as they were, the interface exported again.
static int Update(string target, bool restart, int? waitPid, string? game)
{
    try
    {
        if (!Clone.IsComplete(target))
            throw new InvalidOperationException(target + " is not a Promod copy; run the installer without --update");
        Console.WriteLine("Copy:   " + target);
        Hardening.ProtectExisting(target);
        WaitForGame(target, waitPid);
        var engine = EnginePatch.Current(target);   // read before a rebuild puts Client.exe back to stock
        if (RepairFromSteam(target, game) && engine == null)   // made again: the default fixes, as a first install
            engine = (true, OperatingSystem.IsWindows() ? EnginePatch.StockWorkerCap : EnginePatch.ProtonWorkerCap);
        Progress.After(0);
        Console.WriteLine(WhileInUse(() => PatchLoader(target)));
        Progress.After(0.3);
        try
        {
            if (engine is { } kept) Console.WriteLine(WhileInUse(() => EnginePatch.Apply(target, kept.enabled, kept.workerCap)));
            else Console.WriteLine("Engine fixes left as they are (Client.exe is not the known build).");
        }
        catch (InvalidOperationException error) { Console.WriteLine("Engine fixes skipped: " + error.Message); }
        Console.WriteLine("Exporting the port interface from your game...");
        foreach (string line in Exporter.ExportAll(target, Path.Combine(target, "NAPromod", "ui"))) Console.WriteLine("  " + line);
        Console.WriteLine(WhileInUse(() => LocalServer.Install(target)));
        Console.WriteLine(Links(() => ProtocolLink.Refresh(target)));
        Console.WriteLine("Updated.");
        Progress.After(1);
        Screen.End();
        Screen.Show("\n" + Texts.T("updated"));
        if (restart)
        {
            using var started = System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo(Path.Combine(target, "Client.exe"))
                { WorkingDirectory = target, UseShellExecute = false });
            Console.WriteLine("Starting the game again.");
        }
        return 0;
    }
    catch (Exception error) when (error is InvalidOperationException or IOException or UnauthorizedAccessException
                                  or BadImageFormatException or System.ComponentModel.Win32Exception)
    {
        Screen.End();
        Console.Error.WriteLine(Screen.Interactive ? Texts.T("update_failed", error.Message) : "Update failed: " + error.Message);
        Console.Error.WriteLine("Nothing is lost: run the Promod installer from its download as for a first install.");
        // The game asked for this update and closed: it starts again, as it was, and says
        // on its server list that the update did not install (Updater.LastFailure). Once:
        // the game installs again only when the player says so.
        if (restart) RestartAfterFailure(target, error.Message, waitPid);
        return 1;
    }
}

// The note the game reads at its next start (the loader's Updater.FailedNote), then the game.
static void RestartAfterFailure(string target, string why, int? waitPid)
{
    try
    {
        string folder = Path.Combine(target, "NAPromod", "update");
        Directory.CreateDirectory(folder);
        string note = Path.Combine(folder, "failed.txt");   // the loader's Updater.FailedNote
        File.WriteAllText(note + ".tmp", why.Length > 300 ? why[..300] : why);
        File.Move(note + ".tmp", note, true);
    }
    catch (Exception error) when (error is IOException or UnauthorizedAccessException) { }
    string game = Path.Combine(target, "Client.exe");
    if (!File.Exists(game)) return;
    // Not a second game: none while the one that asked is still running.
    if (waitPid is int pid)
    {
        try
        {
            using var running = System.Diagnostics.Process.GetProcessById(pid);
            if (!running.HasExited) { Console.WriteLine("The game is still running: not started again."); return; }
        }
        catch (ArgumentException) { }   // gone
        catch (InvalidOperationException) { }
    }
    try
    {
        using var started = System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo(game)
            { WorkingDirectory = target, UseShellExecute = false });
        Console.WriteLine("Starting the game again, as it was.");
    }
    catch (System.ComponentModel.Win32Exception error) { Console.Error.WriteLine("The game did not start: " + error.Message); }
}

// The game that started the update is closing. Under Wine its files open
// exclusively while it still maps them (only writing fails), so the game's
// own process is waited for first; then its assembly must be free.
static void WaitForGame(string target, int? waitPid)
{
    if (waitPid is int pid)
    {
        try
        {
            using var game = System.Diagnostics.Process.GetProcessById(pid);
            Console.WriteLine("Waiting for the game (process " + pid + ") to close...");
            if (game.WaitForExit(60_000)) Console.WriteLine("The game has closed.");
            else if (!game.ProcessName.Equals("Client", StringComparison.OrdinalIgnoreCase)
                     && !game.ProcessName.Equals("Client.exe", StringComparison.OrdinalIgnoreCase))   // its name under Proton, seen from Linux
            {
                // The number now names another program (the game closed and the
                // number was given again): it is not ended.
                Console.WriteLine("Process " + pid + " is " + game.ProcessName + ", not the game: left running.");
            }
            else
            {
                // It asked for this update and is meant to be closing: one
                // stuck in its shutdown is ended, as the player would have to.
                Console.WriteLine("The game is still running after a minute: ending it.");
                game.Kill();
                Console.WriteLine(game.WaitForExit(15_000) ? "The game has closed." : "The game would not end; trying anyway.");
            }
        }
        catch (ArgumentException) { Console.WriteLine("The game (process " + pid + ") has already closed."); }
        catch (InvalidOperationException) { }
        catch (System.ComponentModel.Win32Exception) { }
    }
    string assembly = Path.Combine(target, "Client_Data", "Managed", "Assembly-CSharp.dll");
    for (int waited = 0; ; waited++)
    {
        try
        {
            using (new FileStream(assembly, FileMode.Open, FileAccess.ReadWrite, FileShare.None)) return;
        }
        catch (IOException) when (waited < 120)
        {
            if (waited == 0) Console.WriteLine("Waiting for the game to close...");
            Thread.Sleep(1000);
        }
    }
}

// A file the game still maps can't be written ("user-mapped section"):
// tried again for up to a minute before giving up.
static T WhileInUse<T>(Func<T> step)
{
    for (int attempt = 0; ; attempt++)
    {
        try { return step(); }
        catch (IOException error) when (attempt < 30)
        {
            if (attempt == 0) Console.WriteLine("A game file is still in use (" + error.Message.Trim() + "); waiting...");
            Thread.Sleep(2000);
        }
    }
}

// An update repairs the copy from the Steam folder it was made from (its
// manifest says which; else the one SteamLibrary finds), and makes it again
// when Steam has the game build this installer knows and the copy another.
// Without a Steam folder it patches the copy as it is.
static bool RepairFromSteam(string target, string? game)
{
    string? source = game ?? Clone.SourceOf(target);
    if (source == null || !SteamLibrary.IsGame(source)) source = SteamLibrary.FindGame();
    if (source == null || !SteamLibrary.IsGame(source))
    {
        if (Clone.RebuildPending(target))
            throw new InvalidOperationException("an earlier run stopped while making the copy again, and Steam's Naval Action folder was not found to finish it");
        Console.WriteLine("Steam's Naval Action folder was not found: the copy is patched again as it is.");
        return false;
    }
    Console.WriteLine("Game:   " + source);
    bool steamKnown = Clone.BuildOf(source) == PromodPatcher.KnownAssemblySha256, share = Clone.Shares(target);
    if (!Clone.RebuildPending(target))
    {
        var repaired = WhileInUse(() => Clone.Repair(source, target, share));
        Console.WriteLine(Report(repaired));
        if (repaired.SameBuild) return false;
        if (!Clone.RebuildOnOtherBuild(steamKnown, false))
        {
            Console.WriteLine("Steam has another game build than the copy's; the copy is patched again as it is.");
            return false;
        }
        Console.WriteLine("Steam has the game build this Promod knows: making the copy again from it (NAPromod/ is kept)...");
    }
    else if (steamKnown) Console.WriteLine("An earlier run stopped while making the copy again: finishing it (NAPromod/ is kept)...");
    else
        // Half the old build and half the new: patching it would only hide that.
        throw new InvalidOperationException("an earlier run stopped while making the copy again, and Steam's folder no longer has the build Promod "
                                            + "knows; verify the game files in Steam and update again, or run the installer with --allow-unknown-build");
    Console.WriteLine(WhileInUse(() => Made(Clone.Rebuild(source, target, share))));
    File.WriteAllText(Path.Combine(target, "steam_appid.txt"), SteamAppId);
    return true;
}

static string Report(Clone.Repaired repaired)
{
    if (!repaired.SameBuild)
    {
        string line = "Steam's folder has game build " + repaired.SteamBuild[..12] + ", the copy " + repaired.CopyBuild[..12] + ".";
        if (repaired.DriftedUnderOtherBuild.Count > 0)
            line += " Steam rewrote " + repaired.DriftedUnderOtherBuild.Count + " files the copy shares with it (" + repaired.DriftedUnderOtherBuild[0]
                    + (repaired.DriftedUnderOtherBuild.Count > 1 ? ", ..." : "") + "): they now hold the other build's data.";
        return line;
    }
    var parts = new List<string>();
    if (repaired.Added > 0) parts.Add(repaired.Added + " files added");
    if (repaired.Refreshed > 0) parts.Add(repaired.Refreshed + " files taken again");
    if (repaired.Unshared > 0) parts.Add(repaired.Unshared + " files shared with Steam's folder made the copy's own");
    if (repaired.StillShared > 0) parts.Add(repaired.StillShared + " files shared with Steam's folder"
                                               + (repaired.Share ? " (--share-files)" : " still (not enough free space for copies)"));
    return "Repair: " + (parts.Count == 0 ? "the copy matches Steam's folder." : string.Join(", ", parts) + ".");
}

static string Made(Clone.Made made)
{
    var parts = new List<string>();
    if (made.Cloned > 0) parts.Add(made.Cloned / 1048576 + " MB cloned (no extra disk)");
    if (made.Copied > 0) parts.Add(made.Copied / 1048576 + " MB copied");
    if (made.Linked > 0) parts.Add(made.Linked / 1048576 + " MB shared with Steam's folder");
    return "  " + string.Join(", ", parts);
}

static string PatchLoader(string target, bool allowUnknown = false)
{
    string loader = Path.Combine(Path.GetTempPath(), "Promod.Client." + Guid.NewGuid().ToString("N") + ".dll");
    try
    {
        using (Stream resource = Assembly.GetExecutingAssembly().GetManifestResourceStream("Promod.Client.dll")
                                 ?? throw new InvalidOperationException("the installer was built without Promod.Client.dll"))
        using (FileStream file = File.Create(loader))
            resource.CopyTo(file);
        return PromodPatcher.Patch(target, loader, allowUnknown);
    }
    finally
    {
        if (File.Exists(loader)) File.Delete(loader);
    }
}

// The language found (Texts.Detect), or the one this copy was given before:
// Enter keeps it, a number picks another.
static string AskLanguage(string target, string game)
{
    string offered = Texts.Chosen(target) ?? Texts.Detect(game);
    Texts.Use(offered);
    Screen.Show(Texts.T("language", Texts.Name(offered)));
    Screen.Show("  " + string.Join("  ", Texts.Languages.Select((language, at) => (at + 1) + " " + language.name)));
    string? picked;
    while ((picked = Texts.Answer(Screen.Ask("> "), offered)) == null) { }
    Texts.Use(picked);
    Screen.Show("");
    return picked;
}

// Once per copy: may Promod update itself? Null when it was asked before;
// unattended installs say no.
static bool? AskAboutUpdates(string target, bool asks)
{
    string file = Path.Combine(target, "NAPromod", "update.json");
    if (File.Exists(file) && File.ReadAllText(file).Contains("\"asked\": true")) return null;
    if (!asks) return false;
    string answer = (Screen.Ask(Texts.T("updates") + " ") ?? "").ToLowerInvariant();
    Screen.Show("");
    return answer.Length > 0 && Texts.T("yes").Split(' ').Contains(answer);
}

// NAPromod/update.json, which the game's browser can change later.
static void SaveUpdates(string target, bool auto)
{
    string folder = Path.Combine(target, "NAPromod");
    Directory.CreateDirectory(folder);
    File.WriteAllText(Path.Combine(folder, "update.json"), "{\n  \"auto\": " + (auto ? "true" : "false") + ",\n  \"asked\": true\n}\n");
    Console.WriteLine("Automatic updates " + (auto ? "on" : "off") + " (change it in the game's server browser).");
}

// Server links are a convenience: one that can't be set up never fails the install.
static string Links(Func<string> step)
{
    try { return step(); }
    catch (Exception error) when (error is IOException or UnauthorizedAccessException or InvalidOperationException
                                  or System.Security.SecurityException)
    {
        return "Server links not set up (" + error.Message + "); join by address in the game's browser.";
    }
}

// See Placement.DefaultTarget.
static string DefaultTarget(string game) =>
    Placement.DefaultTarget(game, Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), OperatingSystem.IsWindows(),
                            Clone.IsComplete);
