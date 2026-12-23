using System;
using System.Collections.Generic;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // GameFiles' checks without Unity, so client/tests runs them.
    internal static class GameFileChecks
    {
        public const string CopyManifest = "NAPromod-copy.json";

        // SHA-256 of a file as lower-case hex; throws when it cannot be read.
        public static string Sha256(string path)
        {
            using (FileStream stream = File.OpenRead(path))
            using (SHA256 sha = SHA256.Create())
            {
                StringBuilder text = new StringBuilder(64);
                foreach (byte b in sha.ComputeHash(stream)) text.Append(b.ToString("x2"));
                return text.ToString();
            }
        }

        // The shared files (relative paths) that changed since the installer
        // made the copy; null when the copy has no manifest. Throws on a bad one.
        public static List<string> ChangedSharedFiles(string root)
        {
            string manifest = Path.Combine(root, CopyManifest);
            if (!File.Exists(manifest)) return null;
            List<string> changed = new List<string>();
            JObject document = JObject.Parse(File.ReadAllText(manifest));
            foreach (JToken item in (JArray)document["files"])
            {
                string relative = item[0].Value<string>();
                FileInfo file = new FileInfo(Path.Combine(root, relative.Replace('/', Path.DirectorySeparatorChar)));
                if (!file.Exists || file.Length != item[1].Value<long>() || file.LastWriteTimeUtc.Ticks != item[2].Value<long>())
                    changed.Add(relative);
            }
            return changed;
        }
    }
}
