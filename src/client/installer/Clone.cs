using System.Runtime.InteropServices;

namespace Promod.Installer;

// The Promod copy of the game. Every file is the copy's own: a clone that
// costs no disk where the file system can (FileClone), else a copy, so a
// Steam update never reaches the copy. Hard links to the Steam files (one
// file, two names) are used only when asked (--share-files) or when the disk
// has no room for a copy; then Steam rewriting a file in place changes it in
// the copy too, which the loader notices (GameFileChecks) and a rerun
// repairs (Repair). What the patcher or the game writes is never linked:
// Client.exe, Client_Data/Managed and Config. Logs are not taken. Built in
// "<target>.partial" and renamed when complete, so an interrupted install
// simply starts again.
internal static class Clone
{
    private const string Pristine = "Assembly-CSharp.pristine.dll";
    public const string CopyManifest = "NAPromod-copy.json";   // GameFileChecks.CopyManifest in the loader
    public const int ManifestFormat = 2;   // 2: with source, build, the choice to share and the game's files; 1: the shared files only

    // How the copy got its files (for the installer's report).
    public sealed record Made(long Cloned, long Copied, long Linked);

    // A copy, or one a rebuild was making again when it stopped.
    public static bool IsComplete(string target) =>
        (SteamLibrary.IsGame(target) && File.Exists(Path.Combine(target, "Client_Data", "Managed", Pristine))) || RebuildPending(target);

    // What a run over `target` does with Steam's folder (Program.cs).
    public enum Step { Refuse, Make, FinishRebuild, Repair }

    // existing: a copy is there; pending: a rebuild stopped half way;
    // steamKnown/copyKnown: their game build is the one this installer knows.
    // A build it does not know is refused unless allowed (or the copy keeps
    // the known build and is only repaired and patched again).
    public static Step Choose(bool existing, bool pending, bool steamKnown, bool copyKnown, bool allowUnknown)
    {
        if (!steamKnown && !allowUnknown && !(existing && !pending && copyKnown)) return Step.Refuse;
        if (!existing) return Step.Make;
        return pending ? Step.FinishRebuild : Step.Repair;
    }

    // After a repair finds another build in Steam's folder: make the copy
    // again from it only when it is the known build or the player allowed one.
    public static bool RebuildOnOtherBuild(bool steamKnown, bool allowUnknown) => steamKnown || allowUnknown;

    public static Made Create(string source, string target, bool shareFiles = false)
    {
        if (Directory.Exists(target) && Directory.EnumerateFileSystemEntries(target).Any())
            throw new InvalidOperationException($"{target} exists and is not a Promod copy; choose another folder with --target");
        if (Directory.Exists(target)) Directory.Delete(target);
        string staging = target + ".partial";
        if (Directory.Exists(staging))
        {
            Console.WriteLine("Removing an unfinished copy from an earlier attempt...");
            Directory.Delete(staging, true);
        }
        Directory.CreateDirectory(staging);
        Hardening.Protect(staging);   // before anything is in it: all of it inherits that
        Made made = Fill(source, staging, shareFiles);
        Directory.Move(staging, target);
        return made;
    }

    // Copies `source` into the empty folder `staging` and writes the manifest.
    private static Made Fill(string source, string staging, bool shareFiles)
    {
        long cloned = 0, copied = 0, linked = 0;
        var files = GameFiles(source).Where(file => !Skip(Path.GetRelativePath(source, file))).ToList();
        // Linked unless there is room for a copy (decided once a clone has
        // been tried: a clone needs no room).
        bool link = shareFiles, decided = shareFiles;
        Progress.BeginCopy(files.Sum(file => new FileInfo(file).Length));
        var shared = new List<object[]>();   // [relative path, size, last write ticks] of each hard link
        foreach (string file in files)
        {
            string relative = Path.GetRelativePath(source, file);
            string destination = Path.Combine(staging, relative);
            Directory.CreateDirectory(Path.GetDirectoryName(destination)!);
            long size = new FileInfo(file).Length;
            if (link && !MustCopy(relative))
            {
                if (TryHardLink(file, destination))
                {
                    linked += size;
                    shared.Add(new object[] { relative.Replace('\\', '/'), size, File.GetLastWriteTimeUtc(destination).Ticks });
                    Progress.Copied(size);
                    continue;
                }
                link = false;   // another volume or file system: copy the rest
                Console.WriteLine("Hard links are not possible here; copying the game instead.");
                RequireFreeSpace(staging, files.Sum(f => new FileInfo(f).Length));
            }
            if (FileClone.Make(file, destination)) cloned += size;
            else
            {
                copied += size;
                if (!decided)
                {
                    decided = true;
                    long rest = files.Sum(f => new FileInfo(f).Length);
                    if (!HasFreeSpace(staging, rest))
                    {
                        Screen.Warn($"Not enough free space for a copy of its own ({rest / 1048576} MB): the copy shares the game's "
                                    + "files with Steam's folder, so after a Steam update run the installer again.",
                                    Texts.T("share_space", rest / 1048576));
                        link = true;
                    }
                    else Console.WriteLine("This disk cannot clone files: the copy is a full copy of the game.");
                }
            }
            decided = decided || FileClone.Clones;
        }
        // A source that was patched before brings its own shipped assembly.
        string managed = Path.Combine(staging, "Client_Data", "Managed");
        if (!File.Exists(Path.Combine(managed, Pristine)))
            File.Copy(Path.Combine(managed, "Assembly-CSharp.dll"), Path.Combine(managed, Pristine));
        WriteManifest(staging, source, shared, files.Select(file => Path.GetRelativePath(source, file)), shareFiles);
        return new Made(cloned, copied, linked);
    }

    // The files of a game folder. A link to a folder is followed (a player
    // may have moved part of the game to another disk), but never one that
    // leads back to a folder above it. A Wine prefix's dosdevices (z: is /)
    // is never entered: under Wine a link does not say where it leads.
    public static IEnumerable<string> GameFiles(string folder)
    {
        foreach (string file in Directory.EnumerateFiles(folder)) yield return file;
        foreach (string inner in Directory.EnumerateDirectories(folder))
        {
            var info = new DirectoryInfo(inner);
            if (info.Name.Equals("dosdevices", StringComparison.OrdinalIgnoreCase)) continue;
            if (info.LinkTarget != null)
            {
                string? real = info.ResolveLinkTarget(true)?.FullName;
                if (real == null || Within(Path.GetFullPath(folder), real)) continue;
            }
            foreach (string file in GameFiles(inner)) yield return file;
        }
    }

    private static bool Within(string path, string folder) =>
        (path.TrimEnd(Path.DirectorySeparatorChar) + Path.DirectorySeparatorChar)
        .StartsWith(folder.TrimEnd(Path.DirectorySeparatorChar) + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase);

    // The files in a copy. Links are neither followed nor listed: what they
    // lead to is not the copy's. A copy started by client/dev/run_proton.sh
    // holds a Wine prefix, with a link to / in it.
    private static IEnumerable<string> CopyFiles(string target) =>
        Directory.EnumerateFiles(target, "*", new EnumerationOptions
            { RecurseSubdirectories = true, AttributesToSkip = FileAttributes.ReparsePoint, IgnoreInaccessible = false });

    // NAPromod-copy.json: where the copy came from, its game build, whether
    // the player chose to share files, every file taken from the game (what a
    // rebuild may remove), and the files that are hard links to Steam's with
    // their size and time. The loader compares those at start: a change means
    // Steam rewrote a file in place, under both names
    // (GameFileChecks.ChangedSharedFiles).
    private static void WriteManifest(string target, string source, IEnumerable<object[]> shared, IEnumerable<string> taken, bool share)
    {
        var document = new Dictionary<string, object>
        {
            ["format"] = ManifestFormat,
            ["source"] = Path.GetFullPath(source),
            ["build"] = BuildOf(target),
            ["share"] = share,
            ["game"] = taken.Select(path => path.Replace('\\', '/')).ToList(),
            ["files"] = shared.ToList(),
        };
        WriteWhole(Path.Combine(target, CopyManifest), System.Text.Json.JsonSerializer.Serialize(document));
    }

    // Written beside, then moved over the old one: a power cut mid-write
    // leaves the old manifest or the new, never half of one.
    private static void WriteWhole(string path, string text)
    {
        string fresh = path + ".tmp";
        File.WriteAllText(fresh, text);
        File.Move(fresh, path, true);
    }

    // The game build a folder holds: the SHA-256 of its shipped
    // Assembly-CSharp.dll (the pristine one where it was patched).
    public static string BuildOf(string game)
    {
        string managed = Path.Combine(game, "Client_Data", "Managed");
        string pristine = Path.Combine(managed, Pristine);
        return Promod.Patcher.PromodPatcher.Sha256(File.Exists(pristine) ? pristine : Path.Combine(managed, "Assembly-CSharp.dll"));
    }

    // The Steam folder a copy was made from, as its manifest records it, or null.
    public static string? SourceOf(string target)
    {
        var document = ReadManifest(target);
        return document?["source"] is System.Text.Json.Nodes.JsonValue value && value.TryGetValue(out string? source)
            ? ForThisSystem(source, OperatingSystem.IsWindows()) : null;
    }

    // An update under Wine reads a path the Linux installer wrote, and the
    // Linux installer one an update under Wine wrote: Z: is /.
    public static string ForThisSystem(string source, bool windows)
    {
        if (windows) return source.StartsWith('/') ? "Z:" + source.Replace('/', '\\') : source;
        return source.StartsWith("Z:\\", StringComparison.OrdinalIgnoreCase) ? source[2..].Replace('\\', '/') : source;
    }

    // Whether the player chose --share-files for this copy: an update, which
    // has no one to ask, keeps to it.
    public static bool Shares(string target) =>
        ReadManifest(target)?["share"] is System.Text.Json.Nodes.JsonValue value && value.TryGetValue(out bool share) && share;

    // The game's files in the copy as its manifest lists them, or null when
    // it has no such list (made by an older installer).
    private static ISet<string>? TakenFiles(string target)
    {
        if (ReadManifest(target)?["game"] is not System.Text.Json.Nodes.JsonArray files) return null;
        return files.Select(file => (string?)file ?? "").ToHashSet(StringComparer.OrdinalIgnoreCase);
    }

    private static System.Text.Json.Nodes.JsonObject? ReadManifest(string target)
    {
        string path = Path.Combine(target, CopyManifest);
        if (!File.Exists(path)) return null;
        try { return System.Text.Json.Nodes.JsonNode.Parse(File.ReadAllText(path)) as System.Text.Json.Nodes.JsonObject; }
        catch (System.Text.Json.JsonException) { return null; }
    }

    // What a rerun found and did (Repair).
    public sealed record Repaired(bool SameBuild, string CopyBuild, string SteamBuild, int Refreshed, int Added, int Unshared,
                                  int StillShared, IReadOnlyList<string> DriftedUnderOtherBuild, bool Share = false);

    // A rerun over an existing copy. With the same game build in Steam's
    // folder, every file Steam has that the copy lacks or holds in another
    // version (size or time) is taken again, and the files still linked to
    // Steam's become the copy's own where the disk has room; with shareFiles
    // the data files are linked to Steam's instead. The copy's own
    // files (Client.exe, Client_Data/Managed, Config, NAPromod) are never
    // touched. With another build in Steam's folder nothing is changed: the
    // caller decides (Rebuild). Rewrites the manifest either way.
    public static Repaired Repair(string source, string target, bool shareFiles = false)
    {
        string copyBuild = BuildOf(target), steamBuild = BuildOf(source);
        ISet<string> shared = SharedFiles(target);
        var manifest = ReadManifest(target);
        var recorded = new Dictionary<string, (long size, long ticks)>(StringComparer.OrdinalIgnoreCase);
        if (manifest?["files"] is System.Text.Json.Nodes.JsonArray entries)
            foreach (var entry in entries)
                if (entry is System.Text.Json.Nodes.JsonArray item && item.Count >= 3 && (string?)item[0] is string path)
                    recorded[path.Replace('\\', '/')] = ((long)item[1]!, (long)item[2]!);
        if (copyBuild != steamBuild)
        {
            // Steam rewrote these in place: the copy has the other build's data.
            var drifted = recorded.Where(pair =>
            {
                var file = new FileInfo(Path.Combine(target, pair.Key));
                return !file.Exists || file.Length != pair.Value.size || file.LastWriteTimeUtc.Ticks != pair.Value.ticks;
            }).Select(pair => pair.Key).OrderBy(path => path, StringComparer.Ordinal).ToList();
            return new Repaired(false, copyBuild, steamBuild, 0, 0, 0, shared.Count, drifted);
        }
        int refreshed = 0, added = 0, unshared = 0;
        var stillShared = new List<object[]>();
        var taken = GameFiles(source).Select(file => (file, relative: Path.GetRelativePath(source, file).Replace('\\', '/')))
            .Where(item => !Skip(item.relative)).ToList();
        var files = taken.Where(item => !Own(item.relative)).ToList();
        long sharedBytes = files.Where(item => shared.Contains(item.relative)).Sum(item => new FileInfo(item.file).Length);
        bool unshare = !shareFiles && (FileClone.Clones || HasFreeSpace(target, sharedBytes));
        Progress.BeginCopy(files.Sum(item => new FileInfo(item.file).Length));
        foreach (var (file, relative) in files)
        {
            string destination = Path.Combine(target, relative.Replace('/', Path.DirectorySeparatorChar));
            var steam = new FileInfo(file);
            var mine = new FileInfo(destination);
            bool missing = !mine.Exists, linked = !missing && shared.Contains(relative), same = !missing && Same(mine, steam);
            if (missing) Directory.CreateDirectory(Path.GetDirectoryName(destination)!);
            if ((shareFiles && !MustCopy(relative)) || (linked && !unshare))
            {
                // Linked and the same: one file under two names. Else linked
                // (again): after Steam put a new file in its place, the copy's
                // name still names the old one.
                if ((linked && same) || Relink(file, destination))
                {
                    if (missing) added++; else if (!same) refreshed++;
                    stillShared.Add(new object[] { relative, steam.Length, steam.LastWriteTimeUtc.Ticks });
                    Progress.Copied(steam.Length);
                    continue;
                }
            }
            if (missing)
            {
                FileClone.Make(file, destination);
                added++;
            }
            else if (linked)
            {
                FileClone.Replace(file, destination);
                if (unshare) unshared++; else refreshed++;
            }
            else if (!same)
            {
                FileClone.Replace(file, destination);
                refreshed++;
            }
            else Progress.Copied(steam.Length);   // nothing to do
        }
        WriteManifest(target, source, stillShared, taken.Select(item => item.relative), shareFiles);
        return new Repaired(true, copyBuild, steamBuild, refreshed, added, unshared, stillShared.Count, Array.Empty<string>(), shareFiles);
    }

    // The same size and time. FAT keeps times to 2 seconds and exFAT to a
    // hundredth: an exact comparison would take every file again each run.
    private static bool Same(FileInfo mine, FileInfo steam) =>
        mine.Length == steam.Length && (mine.LastWriteTimeUtc - steam.LastWriteTimeUtc).Duration() <= TimeSpan.FromSeconds(2);

    // Makes `destination` a hard link to `source` in place of what is there.
    private static bool Relink(string source, string destination)
    {
        string fresh = destination + ".promod-new";
        if (File.Exists(fresh)) File.Delete(fresh);
        if (!TryHardLink(source, fresh)) return false;
        File.Move(fresh, destination, true);
        return true;
    }

    // A new game build in Steam's folder: the copy is made again from it in
    // place, so its path, the shortcut and the server links stay the same,
    // and nothing the game or the update log holds open has to move. Every
    // file Steam has is taken again (Client.exe, Client_Data/Managed and the
    // data alike; Config only where the copy has none: it holds the player's
    // game settings), the files the old build had and the new one does not
    // are removed, and NAPromod/ and whatever else the player keeps in the
    // folder stay (Leftover). A marker file says a rebuild is
    // under way until it is done, so a rerun after a failure finishes it
    // (RebuildPending). The patcher patches the copy afterwards.
    public const string RebuildMarker = "NAPromod-copy.rebuilding";

    public static bool RebuildPending(string target) => File.Exists(Path.Combine(target, RebuildMarker));

    public static Made Rebuild(string source, string target, bool shareFiles = false)
    {
        bool chosen = shareFiles;
        File.WriteAllText(Path.Combine(target, RebuildMarker), BuildOf(source));
        if (!shareFiles && !HasFreeSpace(target, RebuildNeeds(source, target)))
        {
            Screen.Warn("Not enough free space for the new build's files of their own: the copy shares them with Steam's folder, "
                        + "so after a Steam update run the installer again.", Texts.T("share_space", RebuildNeeds(source, target) / 1048576));
            shareFiles = true;
        }
        long cloned = 0, copied = 0, linked = 0;
        var shared = new List<object[]>();
        var steamFiles = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        ISet<string>? taken = TakenFiles(target);
        Progress.BeginCopy(GameFiles(source).Sum(file => new FileInfo(file).Length));
        // Without a manifest SharedFiles is a guess that takes in the player's files too.
        ISet<string> wasShared = ReadManifest(target) == null ? new HashSet<string>() : SharedFiles(target);
        foreach (string file in GameFiles(source))
        {
            string relative = Path.GetRelativePath(source, file).Replace('\\', '/');
            if (Skip(relative) || relative.StartsWith("NAPromod/", StringComparison.OrdinalIgnoreCase)
                || relative.Equals(CopyManifest, StringComparison.OrdinalIgnoreCase) || relative.Equals(RebuildMarker, StringComparison.OrdinalIgnoreCase))
                continue;
            steamFiles.Add(relative);
            string destination = Path.Combine(target, relative.Replace('/', Path.DirectorySeparatorChar));
            Directory.CreateDirectory(Path.GetDirectoryName(destination)!);
            bool exists = File.Exists(destination);
            if (relative.StartsWith("Config/", StringComparison.Ordinal) && exists) continue;   // the player's settings
            long size = new FileInfo(file).Length;
            if (shareFiles && !MustCopy(relative))
            {
                if (Relink(file, destination))
                {
                    linked += size;
                    shared.Add(new object[] { relative, size, File.GetLastWriteTimeUtc(destination).Ticks });
                    Progress.Copied(size);
                    continue;
                }
                shareFiles = false;
                Console.WriteLine("Hard links are not possible here; copying the game instead.");
            }
            bool clone = exists ? FileClone.Replace(file, destination) : FileClone.Make(file, destination);
            if (clone) cloned += size; else copied += size;
        }
        foreach (string file in CopyFiles(target).ToList())
        {
            string relative = Path.GetRelativePath(target, file).Replace('\\', '/');
            if (!steamFiles.Contains(relative) && Leftover(relative, taken, wasShared)) File.Delete(file);
        }
        string managed = Path.Combine(target, "Client_Data", "Managed");
        File.Copy(Path.Combine(managed, "Assembly-CSharp.dll"), Path.Combine(managed, Pristine), true);
        WriteManifest(target, source, shared, steamFiles, chosen);
        File.Delete(Path.Combine(target, RebuildMarker));
        return new Made(cloned, copied, linked);
    }

    // Whether a file the new build has not is the old build's, to be removed:
    // one the manifest says came from the game, one in Managed/ (the old
    // loader and pristine assembly), or the old Client.exe kept beside it by
    // the engine fixes, which is not this build's stock file. Anything else is
    // the player's. A copy from an older installer lists only its shared
    // files, so there all of Client_Data/ counts as the game's.
    private static bool Leftover(string relative, ISet<string>? taken, ISet<string> shared)
    {
        if (relative.StartsWith("NAPromod/", StringComparison.OrdinalIgnoreCase) || relative.StartsWith("Config/", StringComparison.Ordinal)
            || Skip(relative)) return false;
        return relative.StartsWith("Client_Data/Managed/", StringComparison.Ordinal) || relative == "Client.exe" + Promod.Patcher.EnginePatch.BackupSuffix
            || (taken == null ? relative.StartsWith("Client_Data/", StringComparison.Ordinal) || shared.Contains(relative)
                              : taken.Contains(relative));
    }

    // Disk a rebuild may need (a file is replaced by writing the new one
    // beside it): the files now shared with Steam's folder (their blocks
    // stay Steam's), what the new build adds, and the largest file.
    private static long RebuildNeeds(string source, string target)
    {
        ISet<string> shared = SharedFiles(target);
        long steamTotal = 0, sharedBytes = 0, largest = 0;
        foreach (string file in GameFiles(source))
        {
            long size = new FileInfo(file).Length;
            steamTotal += size;
            largest = Math.Max(largest, size);
            if (shared.Contains(Path.GetRelativePath(source, file).Replace('\\', '/'))) sharedBytes += size;
        }
        long copyTotal = CopyFiles(target)
            .Where(file => !shared.Contains(Path.GetRelativePath(target, file).Replace('\\', '/'))).Sum(file => new FileInfo(file).Length);
        return sharedBytes + Math.Max(0, steamTotal - sharedBytes - copyTotal) + largest;
    }

    // The copy's own files: what the patcher, the game and Promod write.
    public static bool Own(string relative)
    {
        string path = relative.Replace('\\', '/');
        return path == "Client.exe" || path.StartsWith("Client_Data/Managed/", StringComparison.Ordinal)
            || path.StartsWith("Config/", StringComparison.Ordinal) || path.StartsWith("NAPromod/", StringComparison.OrdinalIgnoreCase)
            || path.Equals(CopyManifest, StringComparison.OrdinalIgnoreCase) || path.Equals(RebuildMarker, StringComparison.OrdinalIgnoreCase)
            || path.StartsWith("Client.exe.", StringComparison.Ordinal);
    }

    private static bool Skip(string relative)
    {
        string name = Path.GetFileName(relative);
        return name.EndsWith(".log", StringComparison.OrdinalIgnoreCase) || name.Equals("steam_appid.txt", StringComparison.OrdinalIgnoreCase);
    }

    // Code is always copied too (every .exe and .dll, and the Mono runtime's
    // folder): a hard link would keep the Steam file's permissions.
    public static bool MustCopy(string relative)
    {
        string path = relative.Replace('\\', '/');
        return path == "Client.exe" || path.StartsWith("Client_Data/Managed/", StringComparison.Ordinal)
            || path.StartsWith("Config/", StringComparison.Ordinal) || Code(path);
    }

    public static bool Code(string relative)
    {
        string path = relative.Replace('\\', '/');
        return path.EndsWith(".dll", StringComparison.OrdinalIgnoreCase) || path.EndsWith(".exe", StringComparison.OrdinalIgnoreCase)
            || path.StartsWith("Client_Data/Mono/", StringComparison.OrdinalIgnoreCase)
            || path.StartsWith("Client_Data/MonoBleedingEdge/", StringComparison.OrdinalIgnoreCase)
            || path.StartsWith("MonoBleedingEdge/", StringComparison.OrdinalIgnoreCase)
            || path.StartsWith("Client_Data/Plugins/", StringComparison.OrdinalIgnoreCase);
    }

    // A copy made by an older installer: its code files that are still hard
    // links to Steam's become copies of their own (so Hardening can limit
    // them), and leave the shared list. Returns how many.
    public static int UnshareCode(string target)
    {
        string manifestPath = Path.Combine(target, CopyManifest);
        var document = ReadManifest(target);   // none, or unreadable: nothing listed to unshare
        if (document?["files"] is not System.Text.Json.Nodes.JsonArray files) return 0;
        var keep = new System.Text.Json.Nodes.JsonArray();
        int unshared = 0;
        foreach (var entry in files.ToList())
        {
            string? relative = entry is System.Text.Json.Nodes.JsonArray item && item.Count > 0 ? (string?)item[0] : null;
            if (relative == null || !Code(relative) || relative.Contains("..") || Path.IsPathRooted(relative))
            {
                files.Remove(entry);
                keep.Add(entry);
                continue;
            }
            string file = Path.Combine(target, relative.Replace('/', Path.DirectorySeparatorChar));
            if (File.Exists(file))
            {
                string fresh = file + ".promod-copy";
                File.Delete(fresh);
                File.Copy(file, fresh);
                File.SetLastWriteTimeUtc(fresh, File.GetLastWriteTimeUtc(file));
                File.Move(fresh, file, true);   // the link's name now names a file of its own
                unshared++;
            }
        }
        document["files"] = keep;
        WriteWhole(manifestPath, document.ToJsonString());
        return unshared;
    }

    // The copy's files that are hard links to Steam's (relative, with /).
    // A copy without the list, from before it existed, counts every file
    // outside its own folders as shared.
    public static ISet<string> SharedFiles(string target)
    {
        var shared = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        // An unreadable manifest is taken as none: every file outside the copy's own folders counts as shared.
        {
            var document = ReadManifest(target);
            if (document?["files"] is System.Text.Json.Nodes.JsonArray files)
            {
                foreach (var entry in files)
                    if (entry is System.Text.Json.Nodes.JsonArray item && item.Count > 0 && (string?)item[0] is string relative)
                        shared.Add(relative.Replace('\\', '/'));
                return shared;
            }
        }
        foreach (string file in CopyFiles(target))
        {
            string relative = Path.GetRelativePath(target, file).Replace('\\', '/');
            bool own = relative == "Client.exe" || relative.StartsWith("Client_Data/Managed/", StringComparison.Ordinal)
                || relative.StartsWith("Config/", StringComparison.Ordinal);   // what those installers copied
            if (!own && !relative.StartsWith("NAPromod/", StringComparison.OrdinalIgnoreCase)
                && !relative.Equals(CopyManifest, StringComparison.OrdinalIgnoreCase))
                shared.Add(relative);
        }
        return shared;
    }

    private static bool HasFreeSpace(string folder, long bytes) => FreeSpace(folder) is not long free || free >= bytes + 256L * 1024 * 1024;

    private static void RequireFreeSpace(string folder, long bytes)
    {
        if (!HasFreeSpace(folder, bytes))
            throw new IOException($"not enough free space for the copy: {bytes / 1048576} MB needed, {FreeSpace(folder) / 1048576} MB free");
    }

    // Free space where `folder` (which exists) is, or null when the system
    // does not say (the copy itself then reports a full disk). Asked of the
    // folder, not of its path's root: another disk may be mounted on the way
    // to it, and on Linux the root is always /.
    public static long? FreeSpace(string folder)
    {
        string full = Path.GetFullPath(folder);
        if (OperatingSystem.IsWindows()) return GetDiskFreeSpaceExW(full, out ulong free, out _, out _) ? (long)Math.Min(free, long.MaxValue) : null;
        try { return new DriveInfo(full).AvailableFreeSpace; }
        catch (Exception error) when (error is ArgumentException or IOException or UnauthorizedAccessException) { return null; }
    }

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true, EntryPoint = "GetDiskFreeSpaceExW")]
    private static extern bool GetDiskFreeSpaceExW(string folder, out ulong free, out ulong total, out ulong allFree);

    private static bool TryHardLink(string existing, string link)
    {
        try
        {
            return OperatingSystem.IsWindows() ? CreateHardLinkW(link, existing, IntPtr.Zero) : LinkUnix(existing, link) == 0;
        }
        catch (Exception) { return false; }
    }

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true, EntryPoint = "CreateHardLinkW")]
    private static extern bool CreateHardLinkW(string newFile, string existingFile, IntPtr securityAttributes);

    [DllImport("libc", SetLastError = true, EntryPoint = "link")]
    private static extern int LinkUnix(string oldPath, string newPath);
}
