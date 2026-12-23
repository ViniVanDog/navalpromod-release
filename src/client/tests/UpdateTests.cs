using System;
using System.Collections.Generic;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    internal static partial class Program
    {
        // Signed release manifests: .NET's own RSA signs, the loader's
        // managed check (no crypto library in the game's Mono) verifies.
        private static void UpdateManifests()
        {
            string build = new string('a', 64), other = new string('b', 64);
            byte[] installer = Encoding.ASCII.GetBytes("MZ installer bytes");
            using (RSA key = RSA.Create(3072))
            using (RSA stranger = RSA.Create(3072))
            {
                RSAParameters pub = key.ExportParameters(false);
                string modulus = Convert.ToBase64String(pub.Modulus);
                int exponent = (pub.Exponent[0] << 16) | (pub.Exponent[1] << 8) | pub.Exponent[2];
                Func<string, string> manifest = delegate(string version)
                {
                    JObject files = new JObject
                    {
                        { UpdateChecks.InstallerName, new JObject { { "sha256", UpdateChecks.Sha256Hex(installer) }, { "size", installer.Length } } },
                    };
                    return new JObject
                    {
                        { "format", 1 }, { "version", version }, { "protocol", 2 }, { "gameBuild", build },
                        { "published", "2026-12-20T10:00:00Z" }, { "notes", new JArray("Better ships", 5, "Fewer fires") }, { "files", files },
                    }.ToString() + "\n";
                };
                Func<RSA, string, string> sign = delegate(RSA signer, string text)
                {
                    return Convert.ToBase64String(signer.SignData(Encoding.UTF8.GetBytes(text), HashAlgorithmName.SHA256, RSASignaturePadding.Pkcs1));
                };
                string good = manifest("0.2.0"), error;

                Release release = UpdateChecks.Read(good, sign(key, good), modulus, exponent, out error);
                Check("signed release read", "0.2.0/2/2 notes/" + build, release == null ? error
                    : release.Version + "/" + release.Protocol + "/" + release.Notes.Count + " notes/" + release.GameBuild);
                Check("its installer listed", true, release != null && UpdateChecks.Matches(release.Files[UpdateChecks.InstallerName], installer));
                Check("a changed download refused", false, release != null &&
                    UpdateChecks.Matches(release.Files[UpdateChecks.InstallerName], Encoding.ASCII.GetBytes("MZ installer bytez")));

                string tampered = good.Replace("Better", "Worse");
                Check("tampered manifest", null, UpdateChecks.Read(tampered, sign(key, good), modulus, exponent, out error));
                Check("tampered: why", "release signature does not match the project's key", error);
                Check("signed by another key", null, UpdateChecks.Read(good, sign(stranger, good), modulus, exponent, out error));
                byte[] flipped = Convert.FromBase64String(sign(key, good));
                flipped[flipped.Length / 2] ^= 1;
                Check("one bit of the signature", null, UpdateChecks.Read(good, Convert.ToBase64String(flipped), modulus, exponent, out error));
                Check("short signature", null, UpdateChecks.Read(good, Convert.ToBase64String(new byte[16]), modulus, exponent, out error));
                Check("not base64", null, UpdateChecks.Read(good, "%%%", modulus, exponent, out error));
                Check("no signature", null, UpdateChecks.Read(good, null, modulus, exponent, out error));
                // Where the files are also published (a GitHub release): only
                // from the signed text, only for a listed file, only https.
                Check("no downloads: the master only", "http://m.example:27950/v1/download/" + UpdateChecks.InstallerName,
                      string.Join("|", UpdateChecks.Sources(release, UpdateChecks.InstallerName, "http://m.example:27950").ToArray()));
                JObject withDownloads = JObject.Parse(good);
                withDownloads["downloads"] = new JObject
                {
                    { UpdateChecks.InstallerName, "https://github.com/o/r/releases/download/v0.2.0/" + UpdateChecks.InstallerName },
                    { "not-listed.exe", "https://github.com/o/r/releases/download/v0.2.0/not-listed.exe" },
                };
                string published = withDownloads.ToString() + "\n";
                Release mirrored = UpdateChecks.Read(published, sign(key, published), modulus, exponent, out error);
                Check("signed downloads: the file host first, then the master",
                      "https://github.com/o/r/releases/download/v0.2.0/" + UpdateChecks.InstallerName + "|http://m.example:27950/v1/download/" + UpdateChecks.InstallerName,
                      mirrored == null ? error : string.Join("|", UpdateChecks.Sources(mirrored, UpdateChecks.InstallerName, "http://m.example:27950").ToArray()));
                Check("downloads: only for files the release lists", 1, mirrored == null ? -1 : mirrored.Downloads.Count);
                foreach (string address in new[] { "http://github.com/o/r/a.exe", "https://user:pw@github.com/a.exe", "https://github.com/a b.exe",
                                                   "/v1/download/a.exe", "ftp://github.com/a.exe", "https://github.com/a.exe\n" })
                {
                    JObject wrong = JObject.Parse(good);
                    wrong["downloads"] = new JObject { { UpdateChecks.InstallerName, address } };
                    string text = wrong.ToString() + "\n";
                    Release read = UpdateChecks.Read(text, sign(key, text), modulus, exponent, out error);
                    Check("download address refused: " + address.Trim(), 0, read == null ? -1 : read.Downloads.Count);
                }
                Check("a download address that is not text", 0, ((Func<int>)delegate
                {
                    JObject wrong = JObject.Parse(good);
                    wrong["downloads"] = new JObject { { UpdateChecks.InstallerName, 5 } };
                    string text = wrong.ToString() + "\n";
                    Release read = UpdateChecks.Read(text, sign(key, text), modulus, exponent, out error);
                    return read == null ? -1 : read.Downloads.Count;
                })());
                string bad = "{\"version\": \"two\"}";
                Check("signed but no version", null, UpdateChecks.Read(bad, sign(key, bad), modulus, exponent, out error));
                // Both public key exponents a key may have.
                using (RSA small = RSA.Create(2048))
                {
                    RSAParameters smallPub = small.ExportParameters(false);
                    Check("2048-bit key", true, UpdateChecks.VerifyPkcs1Sha256(Encoding.UTF8.GetBytes(good),
                        Convert.FromBase64String(sign(small, good)), smallPub.Modulus, 65537));
                }

                // What the browser offers.
                Check("same version", Offer.None, UpdateChecks.Decide(release, "0.2.0", build, true));
                Check("older (replayed) release", Offer.None, UpdateChecks.Decide(release, "0.3.0", build, true));
                Check("newer, auto off", Offer.Notice, UpdateChecks.Decide(release, "0.1.0", build, false));
                Check("newer, auto on", Offer.Install, UpdateChecks.Decide(release, "0.1.0", build, true));
                Check("newer, other game build", Offer.Reinstall, UpdateChecks.Decide(release, "0.1.0", other, true));
                Check("newer, game build unknown here", Offer.Install, UpdateChecks.Decide(release, "0.1.0", null, true));
                release.Files.Remove(UpdateChecks.InstallerName);
                Check("newer, no installer listed", Offer.Notice, UpdateChecks.Decide(release, "0.1.0", build, true));
                Check("no release", Offer.None, UpdateChecks.Decide(null, "0.1.0", build, true));
            }

            // The key built into the loader is the committed public key.
            string pem = Environment.GetEnvironmentVariable("PROMOD_RELEASE_PUB");
            if (!string.IsNullOrEmpty(pem))
                using (RSA committed = RSA.Create())
                {
                    committed.ImportFromPem(File.ReadAllText(pem));
                    RSAParameters numbers = committed.ExportParameters(false);
                    Check("ReleaseKey.cs is release-key.pub.pem", Convert.ToBase64String(numbers.Modulus), ReleaseKey.Modulus);
                    Check("ReleaseKey.cs exponent", 65537, ReleaseKey.Exponent);
                }
            // A release signed by sign_release.py (openssl), read as the loader reads it.
            string sample = Environment.GetEnvironmentVariable("PROMOD_SIGNED_SAMPLE");
            if (!string.IsNullOrEmpty(sample))
                using (RSA signer = RSA.Create())
                {
                    signer.ImportFromPem(File.ReadAllText(Path.Combine(sample, "key.pub.pem")));
                    string text = File.ReadAllText(Path.Combine(sample, "release.json"));
                    string signature = File.ReadAllText(Path.Combine(sample, "release.json.sig"));
                    string modulus = Convert.ToBase64String(signer.ExportParameters(false).Modulus), why;
                    Release signed = UpdateChecks.Read(text, signature, modulus, 65537, out why);
                    Check("sign_release.py's manifest verifies", "9.9.9", signed == null ? why : signed.Version);
                    byte[] payload = File.ReadAllBytes(Path.Combine(sample, "promod-install-win-x64.exe"));
                    Check("its file matches", true, signed != null && UpdateChecks.Matches(signed.Files[UpdateChecks.InstallerName], payload));
                    Check("the signed official servers are read", "http://203.0.113.7:27960|http://official.example.org:27960",
                          signed == null ? null : string.Join("|", signed.OfficialServers.ToArray()));
                    Check("the signed official ruleset hashes are read", "abc123",
                          signed == null ? null : string.Join("|", signed.OfficialHashes.ToArray()));
                    Check("sign_release.py --download-base: the installer's address there",
                          "https://github.com/o/r/releases/download/v9.9.9/" + UpdateChecks.InstallerName,
                          signed == null || !signed.Downloads.ContainsKey(UpdateChecks.InstallerName) ? null : signed.Downloads[UpdateChecks.InstallerName]);
                    Check("signed with another key", null, UpdateChecks.Read(text, signature, ReleaseKey.Modulus, ReleaseKey.Exponent, out why));
                }

            Check("1.10.0 > 1.9.9", true, UpdateChecks.IsNewer("1.10.0", "1.9.9"));
            Check("0.1.1 > 0.1.0", true, UpdateChecks.IsNewer("0.1.1", "0.1.0"));
            Check("0.1.0 = 0.1.0", false, UpdateChecks.IsNewer("0.1.0", "0.1.0"));
            string updateFolder = Path.Combine(Path.GetTempPath(), "promod-update-note-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(updateFolder);
            Check("no note: no failure shown", null, UpdateChecks.TakeFailedNote(updateFolder));
            File.WriteAllText(Path.Combine(updateFolder, UpdateChecks.FailedNote), "Access denied\r\nto Client.exe\n");
            Check("the installer's note: one line", "Access denied  to Client.exe", UpdateChecks.TakeFailedNote(updateFolder));
            Check("shown once: the note is gone", false, File.Exists(Path.Combine(updateFolder, UpdateChecks.FailedNote)));
            Check("and not again", null, UpdateChecks.TakeFailedNote(updateFolder));
            Directory.Delete(updateFolder, true);
            Check("a release older than the client is not used", true, UpdateChecks.OlderThan(new Release { Version = "0.0.9" }, "0.1.0"));
            Check("the client's own release is", false, UpdateChecks.OlderThan(new Release { Version = "0.1.0" }, "0.1.0"));
            Check("a newer release is", false, UpdateChecks.OlderThan(new Release { Version = "0.2.0" }, "0.1.0"));
            Check("a first release is kept", true, UpdateChecks.Replaces(null, new Release { Version = "0.1.0" }));
            Check("a newer release replaces the one kept", true, UpdateChecks.Replaces(new Release { Version = "0.1.0" }, new Release { Version = "0.1.1" }));
            Check("the same release again is kept", true, UpdateChecks.Replaces(new Release { Version = "0.1.1" }, new Release { Version = "0.1.1" }));
            Check("an older release replayed is not", false, UpdateChecks.Replaces(new Release { Version = "0.1.1" }, new Release { Version = "0.1.0" }));
            Check("unreadable version", false, UpdateChecks.IsNewer("0.2", "0.1.0"));
            Check("signs are not digits", false, UpdateChecks.IsNewer("+1.0.0", "0.1.0"));

            UpdateSettings settings = UpdateSettings.Parse(null);
            Check("no update.json: off", "False/False", settings.Auto + "/" + settings.Asked);
            settings = UpdateSettings.Parse(new UpdateSettings { Auto = true, Asked = true }.ToJson());
            Check("update.json kept", "True/True", settings.Auto + "/" + settings.Asked);
            Check("damaged update.json: off", false, UpdateSettings.Parse("{auto: tru").Auto);
            Check("auto must be a boolean", false, UpdateSettings.Parse("{\"auto\": \"yes\"}").Auto);
        }
    }
}
