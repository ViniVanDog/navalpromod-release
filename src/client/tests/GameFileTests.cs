using System;
using System.IO;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    internal static partial class Program
    {
        private static void GameBuildAndCopy()
        {
            string ours = new string('a', 64), theirs = new string('b', 64);
            JObject info = new JObject { ["protocol"] = Version.Protocol, ["gameBuild"] = ours };
            Check("same build and protocol: compatible", null, Version.Incompatible(info, ours));
            Check("another build: refused", "other game build", Version.Incompatible(info, theirs));
            Check("our build unknown: no build check", null, Version.Incompatible(info, ""));
            info["gameBuild"] = "";
            Check("server build unknown: no build check", null, Version.Incompatible(info, theirs));
            info["protocol"] = Version.Protocol + 1;
            Check("newer server: update", "update Promod", Version.Incompatible(info, ours));
            info["protocol"] = Version.Protocol - 1;
            Check("older server", "older Promod server", Version.Incompatible(info, ours));
            Check("no answer", "no answer", Version.Incompatible(null, ours));

            string root = Path.Combine(Path.GetTempPath(), "promod-copy-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(Path.Combine(root, "Client_Data"));
            try
            {
                Check("no manifest: nothing to check", true, GameFileChecks.ChangedSharedFiles(root) == null);
                string shared = Path.Combine(Path.Combine(root, "Client_Data"), "level0");
                File.WriteAllText(shared, "abc");
                FileInfo file = new FileInfo(shared);
                JArray files = new JArray { new JArray("Client_Data/level0", file.Length, file.LastWriteTimeUtc.Ticks),
                                            new JArray("Client_Data/gone", 1, 0) };
                File.WriteAllText(Path.Combine(root, GameFileChecks.CopyManifest), new JObject { ["format"] = 1, ["files"] = files }.ToString());
                Check("a missing shared file is reported", "Client_Data/gone", string.Join(",", GameFileChecks.ChangedSharedFiles(root).ToArray()));
                File.AppendAllText(shared, "d");
                Check("a rewritten shared file is reported", 2, GameFileChecks.ChangedSharedFiles(root).Count);
                // The installer's format 2 (Clone.WriteManifest): where the copy came from and its build; no shared files by default.
                File.WriteAllText(Path.Combine(root, GameFileChecks.CopyManifest),
                    new JObject { ["format"] = 2, ["source"] = "/home/me/Naval Action", ["build"] = "3074d0e8", ["files"] = new JArray() }.ToString());
                Check("format 2, nothing shared: nothing changed", 0, GameFileChecks.ChangedSharedFiles(root).Count);
                Check("sha256 of a file", "88d4266fd4e6338d13b845fcf289579d209c897823b9217da3e161936f031589",
                      GameFileChecks.Sha256(shared));
            }
            finally
            {
                Directory.Delete(root, true);
            }
        }
    }
}
