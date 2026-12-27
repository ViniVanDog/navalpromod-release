using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text.RegularExpressions;

namespace Promod.Client
{
    // The demos folder: NAPromod/demos holds what the game records and makes
    // room there by itself; demos/kept is the player's and is never cleaned.
    // Only files the recorder named are ever removed on their own. No Unity.
    internal sealed class DemoStore
    {
        internal const string Extension = ".napdemo";
        internal const int DefaultMost = 50, DefaultMegabytes = 1024;
        internal const long SpareBytes = 500L * 1024 * 1024;   // left free on the disk whatever the limits
        // The settings' choices; 0: no limit.
        internal static readonly int[] Counts = { 10, 20, 50, 100, 200, 0 };
        internal static readonly int[] Megabytes = { 250, 500, 1024, 2048, 5120, 0 };

        private static readonly Regex Ours = new Regex(@"^\d{4}-\d\d-\d\d_\d{6}(-\d+)?\.napdemo$");
        private readonly string folder;

        internal DemoStore(string folder) { this.folder = folder; }

        internal string Folder { get { return folder; } }
        internal string KeptFolder { get { return Path.Combine(folder, "kept"); } }

        internal string NewPath(DateTime now)
        {
            Directory.CreateDirectory(folder);
            string name = now.ToString("yyyy-MM-dd_HHmmss", CultureInfo.InvariantCulture);
            return Free(folder, name + Extension);
        }

        // The file being recorded, which nobody else may open until it is done.
        internal static Stream Create(string path) { return new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.None); }

        // The keys of the servers that signed demos recorded here, by their
        // fingerprint, one a line with the server's name: a friend's demo signed
        // with one of them comes from a server the player has been on.
        private const int MostKeys = 200;
        private string Keys { get { return Path.Combine(folder, "servers.txt"); } }

        internal void Met(string key, string server)
        {
            List<string> lines = File.Exists(Keys) ? new List<string>(File.ReadAllLines(Keys)) : new List<string>();
            string line = key + " " + RichText.Plain(server ?? "", 80).Replace('\n', ' ');
            if (lines.Contains(line)) return;
            lines.RemoveAll(each => each.StartsWith(key + " ", StringComparison.Ordinal));
            lines.Add(line);
            if (lines.Count > MostKeys) lines.RemoveRange(0, lines.Count - MostKeys);
            Directory.CreateDirectory(folder);
            File.WriteAllLines(Keys, lines.ToArray());
        }

        // The name a server had when it signed a demo here; null: never met.
        internal string ServerOf(string key)
        {
            if (key == null || !File.Exists(Keys)) return null;
            foreach (string line in File.ReadAllLines(Keys))
                if (line.StartsWith(key + " ", StringComparison.Ordinal)) return line.Substring(key.Length + 1);
            return null;
        }

        // Every demo, the newest first, by name: ours begin with the date.
        internal List<string> All()
        {
            var all = new List<string>();
            foreach (string where in new[] { folder, KeptFolder })
                if (Directory.Exists(where)) all.AddRange(Directory.GetFiles(where, "*" + Extension));
            all.Sort((a, b) => string.CompareOrdinal(Path.GetFileName(b), Path.GetFileName(a)));
            return all;
        }

        internal bool Kept(string path) { return string.Equals(Path.GetDirectoryName(Path.GetFullPath(path)), Path.GetFullPath(KeptFolder), StringComparison.OrdinalIgnoreCase); }

        // To demos/kept, or back; the new path.
        internal string Keep(string path, bool keep)
        {
            string to = keep ? KeptFolder : folder;
            if (Kept(path) == keep) return path;
            Directory.CreateDirectory(to);
            string moved = Free(to, Path.GetFileName(path));
            File.Move(path, moved);
            return moved;
        }

        // The player's own Delete: a demo in one of the two folders, nothing else.
        internal void Delete(string path)
        {
            string at = Path.GetDirectoryName(Path.GetFullPath(path));
            if (!path.EndsWith(Extension, StringComparison.OrdinalIgnoreCase)
                || !(Kept(path) || string.Equals(at, Path.GetFullPath(folder), StringComparison.OrdinalIgnoreCase)))
                throw new InvalidOperationException("not a demo of this folder: " + path);
            File.Delete(path);
        }

        // Makes room: the oldest recorded demos past either limit. busy: the
        // one being recorded or watched, which counts but stays.
        internal List<string> Clean(int most, int megabytes, params string[] busy)
        {
            var gone = new List<string>();
            if (!Directory.Exists(folder)) return gone;
            var files = new List<FileInfo>();
            foreach (string path in Directory.GetFiles(folder, "*" + Extension))
                if (Ours.IsMatch(Path.GetFileName(path))) files.Add(new FileInfo(path));
            files.Sort((a, b) => string.CompareOrdinal(a.Name, b.Name));
            long bytes = 0;
            foreach (FileInfo file in files) bytes += file.Length;
            int count = files.Count;
            foreach (FileInfo file in files)
            {
                if ((most <= 0 || count <= most) && (megabytes <= 0 || bytes <= megabytes * 1024L * 1024L)) break;
                if (Array.Exists(busy, each => each != null && string.Equals(Path.GetFullPath(each), file.FullName, StringComparison.OrdinalIgnoreCase))) continue;
                long size = file.Length;
                try { file.Delete(); }
                catch (IOException) { continue; }                  // open in another program: next time
                catch (UnauthorizedAccessException) { continue; }
                count--; bytes -= size; gone.Add(file.Name);
            }
            return gone;
        }

        private static string Free(string where, string name)
        {
            string path = Path.Combine(where, name), stem = Path.GetFileNameWithoutExtension(name);
            for (int i = 2; File.Exists(path); i++) path = Path.Combine(where, stem + "-" + i + Extension);
            return path;
        }
    }
}
