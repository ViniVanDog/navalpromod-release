using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // One file of a release, as release.json lists it.
    internal sealed class ReleaseFile
    {
        public string Sha256;
        public long Size;
    }

    // A release manifest whose signature checked out.
    internal sealed class Release
    {
        public string Version;
        public int Protocol;
        public string GameBuild;
        public string Published;
        public List<string> Notes = new List<string>();
        public Dictionary<string, ReleaseFile> Files = new Dictionary<string, ReleaseFile>();
        // "downloads": {"<name>": "https://..."}: where a file is also
        // published (a GitHub release), tried before the master's
        // /v1/download/<name>. Only from the signed text, only for a file it
        // lists, only https (UpdateChecks.DownloadAddress).
        public Dictionary<string, string> Downloads = new Dictionary<string, string>();
        // the official servers (as server URLs, Rules.ServerUrl) and the
        // official ruleset hashes, from the signed manifest's "official".
        public List<string> OfficialServers = new List<string>();
        public List<string> OfficialHashes = new List<string>();
        // "official": {"tls": {"host:port": {"port": TLS port, "pins": [...]}}}:
        // an official server's TLS port and its key pins (Tls), by server URL.
        public Dictionary<string, TlsEndpoint> OfficialTls = new Dictionary<string, TlsEndpoint>();
        // "master": {"url": "https://...", "pins": [...]}: the project's
        // master over TLS, which replaces Profile.DefaultMaster in a profile
        // that still has it; null when the release names none (or not https).
        public string Master;
        public List<string> MasterPins = new List<string>();
        public string Text;  // the signed text itself
    }

    internal sealed class TlsEndpoint
    {
        public int Port;
        public List<string> Pins = new List<string>();
    }

    // What the browser does about a release.
    internal enum Offer
    {
        None,       // nothing newer
        Notice,     // a line in the browser only (auto-update off, or nothing it can install)
        Install,    // download the installer; then ask "Install now?"
        Reinstall,  // a new game build: the installer must be run again from Steam's folder
    }

    // NAPromod/update.json: whether the player lets Promod update itself
    // (asked once by the installer; the browser's toggle changes it). It
    // always asks before installing.
    internal sealed class UpdateSettings
    {
        public bool Auto;
        public bool Asked;

        public static UpdateSettings Parse(string text)
        {
            UpdateSettings settings = new UpdateSettings();
            if (string.IsNullOrEmpty(text)) return settings;
            try
            {
                JObject json = JObject.Parse(text);
                settings.Auto = json["auto"] != null && json["auto"].Type == JTokenType.Boolean && (bool)json["auto"];
                settings.Asked = json["asked"] != null && json["asked"].Type == JTokenType.Boolean && (bool)json["asked"];
            }
            catch (Exception) { }  // damaged: off, as a new install that said no
            return settings;
        }

        public string ToJson()
        {
            return new JObject { { "auto", Auto }, { "asked", Asked } }.ToString(Newtonsoft.Json.Formatting.Indented) + "\n";
        }
    }

    // Update manifests (src/tools/sign_release.py): signed with RSA PKCS#1
    // v1.5 over SHA-256. Checked here with plain code, no crypto library: the
    // game's Mono may lack SHA-256 signatures, and the same code runs in the
    // tests. Only the public key's work (s^e mod n) is done; nothing secret.
    internal static class UpdateChecks
    {
        public const string InstallerName = "promod-install-win-x64.exe";
        public const long MaxInstaller = 256L * 1024 * 1024;
        private const int MaxNotes = 20, MaxText = 300, MaxOfficial = 64;

        // The manifest, when the signature matches the key and it parses; null
        // and why otherwise.
        public static Release Read(string manifest, string signatureBase64, string modulusBase64, int exponent, out string error)
        {
            error = null;
            if (manifest == null || signatureBase64 == null) { error = "no release"; return null; }
            byte[] signature;
            try { signature = Convert.FromBase64String(signatureBase64.Trim()); }
            catch (FormatException) { error = "signature is not base64"; return null; }
            if (!VerifyPkcs1Sha256(Encoding.UTF8.GetBytes(manifest), signature, Convert.FromBase64String(modulusBase64), exponent))
            {
                error = "release signature does not match the project's key";
                return null;
            }
            try
            {
                JObject json = Limits.ParseObject(manifest);
                Release release = new Release { Text = manifest };
                release.Version = (string)json["version"];
                release.Protocol = (int)json["protocol"];
                release.GameBuild = (string)json["gameBuild"] ?? "";
                release.Published = (string)json["published"] ?? "";
                JArray notes = json["notes"] as JArray;
                if (notes != null)
                    foreach (JToken note in notes)
                        if (note.Type == JTokenType.String && release.Notes.Count < MaxNotes)
                        {
                            string text = (string)note;
                            release.Notes.Add(text.Length > MaxText ? text.Substring(0, MaxText) : text);
                        }
                JObject files = json["files"] as JObject;
                if (files != null)
                    foreach (KeyValuePair<string, JToken> file in files)
                        release.Files[file.Key] = new ReleaseFile { Sha256 = (string)file.Value["sha256"], Size = (long)file.Value["size"] };
                JObject downloads = json["downloads"] as JObject;
                if (downloads != null)
                    foreach (JProperty download in downloads.Properties())
                    {
                        Uri address = download.Value.Type == JTokenType.String ? DownloadAddress((string)download.Value) : null;
                        if (address != null && release.Files.ContainsKey(download.Name)) release.Downloads[download.Name] = address.AbsoluteUri;
                    }
                JObject official = json["official"] as JObject;
                if (official != null)
                {
                    JArray listed = official["servers"] as JArray;
                    if (listed != null)
                        foreach (JToken server in listed)
                        {
                            string url = server.Type == JTokenType.String ? Rules.ServerUrl((string)server, DefaultServerPort) : null;
                            if (url != null && release.OfficialServers.Count < MaxOfficial) release.OfficialServers.Add(url);
                        }
                    JArray hashes = official["rulesetHashes"] as JArray;
                    if (hashes != null)
                        foreach (JToken hash in hashes)
                            if (hash.Type == JTokenType.String && ((string)hash).Length > 0 && ((string)hash).Length <= MaxText
                                && release.OfficialHashes.Count < MaxOfficial)
                                release.OfficialHashes.Add((string)hash);
                    JObject tls = official["tls"] as JObject;
                    if (tls != null)
                        foreach (JProperty server in tls.Properties())
                        {
                            string url = Rules.ServerUrl(server.Name, DefaultServerPort);
                            JObject given = server.Value as JObject;
                            JValue port = given != null ? given["port"] as JValue : null;
                            if (url == null || port == null || port.Type != JTokenType.Integer || (long)port < 1 || (long)port > 65535
                                || release.OfficialTls.Count >= MaxOfficial) continue;
                            TlsEndpoint endpoint = new TlsEndpoint { Port = (int)(long)port, Pins = Pins(given["pins"]) };
                            if (endpoint.Pins.Count > 0) release.OfficialTls[url] = endpoint;
                        }
                }
                JObject master = json["master"] as JObject;
                if (master != null)
                {
                    JValue given = master["url"] as JValue;
                    string url = given != null && given.Type == JTokenType.String ? Rules.MasterUrl((string)given) : null;
                    List<string> pins = Pins(master["pins"]);
                    if (url != null && url.StartsWith("https://", StringComparison.OrdinalIgnoreCase) && pins.Count > 0)
                    {
                        release.Master = url;
                        release.MasterPins = pins;
                    }
                }
                if (ParseVersion(release.Version) == null) { error = "release version unreadable"; return null; }
                return release;
            }
            catch (Exception exception)
            {
                error = "release manifest unreadable: " + exception.Message;
                return null;
            }
        }

        public const int DefaultServerPort = 27960;

        // Valid key pins (Tls.ValidPin), at most TlsBook.MaxPins.
        private static List<string> Pins(JToken token)
        {
            List<string> pins = new List<string>();
            JArray given = token as JArray;
            if (given != null)
                foreach (JToken pin in given)
                    if (pin.Type == JTokenType.String && Tls.ValidPin((string)pin) && !pins.Contains((string)pin) && pins.Count < TlsBook.MaxPins)
                        pins.Add((string)pin);
            return pins;
        }

        // The installer's note that the last update did not install (Program.cs RestartAfterFailure):
        // its text, once, cut to one short line; the note is gone after. Null when there is none.
        public const string FailedNote = "failed.txt";
        public static string TakeFailedNote(string updateFolder)
        {
            string note = System.IO.Path.Combine(updateFolder, FailedNote);
            try
            {
                if (!System.IO.File.Exists(note)) return null;
                string why = System.IO.File.ReadAllText(note);
                System.IO.File.Delete(note);
                why = why.Replace('\r', ' ').Replace('\n', ' ').Trim();
                return Limits.Cut(why.Length > 0 ? why : "?", 300);
            }
            catch (Exception) { return null; }
        }

        // A signed release older than the running client: not used for the official list or
        // the key pins (an old one replayed could bring back pins since retired). A client
        // newer than every release, a developer's, shows no ✓.
        public static bool OlderThan(Release release, string clientVersion)
        {
            return release != null && IsNewer(clientVersion, release.Version);
        }

        // Whether a check's newest release takes the place of the one kept: not when it is older.
        public static bool Replaces(Release kept, Release offered)
        {
            return offered != null && (kept == null || !IsNewer(kept.Version, offered.Version));
        }

        // What a signed release says of TLS, kept in the book; and the
        // project's master moved elsewhere in a profile that still has the
        // default. True when masters changed.
        public static bool ApplyTls(Release release, TlsBook book, List<string> masters)
        {
            if (release == null || book == null) return false;
            foreach (KeyValuePair<string, TlsEndpoint> server in release.OfficialTls)
                book.Official(server.Key, server.Value.Port, server.Value.Pins);
            // The default master is checked by its public certificate instead
            // (PublicCertificate): its key changes at every renewal.
            if (release.Master == null || release.Master == Profile.DefaultMaster) return false;
            book.Trust(Tls.Authority(release.Master), release.MasterPins);
            book.Moved(release.Master, Profile.PlainMaster);
            int at = masters != null ? masters.IndexOf(Profile.DefaultMaster) : -1;
            if (at < 0) return false;
            if (masters.Contains(release.Master)) masters.RemoveAt(at);
            else masters[at] = release.Master;
            return true;
        }

        // the ✓ on a server. The master's "official" is not used: a server is
        // official when the newest signed release lists its address and the
        // ruleset it reports is unmodified, with a hash the release lists (any,
        // when it lists none).
        public static bool Official(Release release, string address, JObject info)
        {
            if (release == null || release.OfficialServers.Count == 0 || address == null || info == null) return false;
            string url = Rules.ServerUrl(address, DefaultServerPort);
            if (url == null || !release.OfficialServers.Exists(listed => string.Equals(listed, url, StringComparison.OrdinalIgnoreCase)))
                return false;
            JObject rules = info["ruleset"] as JObject;
            JValue modified = rules != null ? rules["modified"] as JValue : null;
            if (modified == null || modified.Type != JTokenType.Boolean || (bool)modified) return false;
            if (release.OfficialHashes.Count == 0) return true;
            JValue hash = rules["hash"] as JValue;
            return hash != null && hash.Type == JTokenType.String && release.OfficialHashes.Contains((string)hash);
        }

        public static Offer Decide(Release release, string current, string copyBuild, bool auto)
        {
            if (release == null || !IsNewer(release.Version, current)) return Offer.None;
            if (!auto) return Offer.Notice;
            if (Version.ValidBuild(release.GameBuild) && Version.ValidBuild(copyBuild) && release.GameBuild != copyBuild)
                return Offer.Reinstall;
            ReleaseFile installer;
            if (!release.Files.TryGetValue(InstallerName, out installer) || !ValidSha(installer.Sha256) ||
                installer.Size <= 0 || installer.Size > MaxInstaller)
                return Offer.Notice;
            return Offer.Install;
        }

        // A download is the installer the release names: its size and sha256.
        // a master may keep its release files elsewhere (the master's
        // --files-url answers /v1/download/<name> with a 302). The download
        // follows that one redirect only to an absolute https:// address with
        // no user name or password in it; the bytes are still held to the
        // signed size and checked against the signed sha256 (Matches).
        public static Uri DownloadRedirect(int status, string location)
        {
            if (status != 301 && status != 302 && status != 303 && status != 307 && status != 308) return null;
            return DownloadAddress(location);
        }

        // An address a release file may be fetched from: absolute https://,
        // a host, no user name or password, no space or control character.
        public static Uri DownloadAddress(string location)
        {
            if (string.IsNullOrEmpty(location) || location.Length > 2048) return null;
            foreach (char c in location)
                if (c <= ' ' || c == 127) return null;
            Uri target;
            if (!Uri.TryCreate(location, UriKind.Absolute, out target)) return null;
            if (target.Scheme != Uri.UriSchemeHttps || !string.IsNullOrEmpty(target.UserInfo) || target.Host.Length == 0) return null;
            return target;
        }

        // Where to fetch a release file from, in order: its signed
        // "downloads" address, if any, then the master that gave the release.
        public static List<string> Sources(Release release, string name, string master)
        {
            List<string> sources = new List<string>();
            string published;
            if (release != null && release.Downloads.TryGetValue(name, out published)) sources.Add(published);
            if (master != null) sources.Add(master + "/v1/download/" + name);
            return sources;
        }

        public static bool Matches(ReleaseFile file, byte[] data)
        {
            return file != null && data != null && data.LongLength == file.Size && Sha256Hex(data) == file.Sha256;
        }

        // The downloaded installer, opened so that no one can change or
        // replace it while it is open (others may read it), if it still is
        // the file the release names; null otherwise. Hold it until the
        // installer has started.
        public static FileStream OpenChecked(ReleaseFile file, string path)
        {
            if (file == null || path == null) return null;
            FileStream held = null;
            try
            {
                held = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read);
                if (held.Length != file.Size || held.Length > MaxInstaller) { held.Close(); return null; }
                string sha;
                using (SHA256 hash = SHA256.Create())
                {
                    StringBuilder text = new StringBuilder(64);
                    foreach (byte b in hash.ComputeHash(held)) text.Append(b.ToString("x2"));
                    sha = text.ToString();
                }
                if (sha != file.Sha256) { held.Close(); return null; }
                held.Position = 0;
                return held;
            }
            catch (Exception)
            {
                if (held != null) held.Close();
                return null;
            }
        }

        // Releases carry their signed "published" time. When the newest
        // release the masters offer was published more than StaleDays ago,
        // the browser says it may be out of date.
        public const int StaleDays = 120;

        public static bool Stale(Release newest, DateTime nowUtc)
        {
            if (newest == null) return false;
            DateTime published;
            if (!DateTime.TryParseExact(newest.Published, "yyyy-MM-dd'T'HH:mm:ss'Z'", CultureInfo.InvariantCulture,
                                        DateTimeStyles.AdjustToUniversal | DateTimeStyles.AssumeUniversal, out published))
                return false;
            return (nowUtc - published).TotalDays > StaleDays;
        }

        private static bool ValidSha(string text)
        {
            if (text == null || text.Length != 64) return false;
            foreach (char c in text)
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
            return true;
        }

        // Newer than ours: a signed older or equal release (an old one
        // replayed) is never offered.
        public static bool IsNewer(string candidate, string current)
        {
            int[] a = ParseVersion(candidate), b = ParseVersion(current);
            if (a == null || b == null) return false;
            for (int i = 0; i < 3; i++)
                if (a[i] != b[i]) return a[i] > b[i];
            return false;
        }

        // "1.2.3" -> {1, 2, 3}; anything else null.
        public static int[] ParseVersion(string text)
        {
            if (string.IsNullOrEmpty(text)) return null;
            string[] parts = text.Split('.');
            if (parts.Length != 3) return null;
            int[] numbers = new int[3];
            for (int i = 0; i < 3; i++)
            {
                if (parts[i].Length == 0 || parts[i].Length > 6) return null;
                foreach (char c in parts[i]) if (c < '0' || c > '9') return null;
                numbers[i] = int.Parse(parts[i]);
            }
            return numbers;
        }

        public static string Sha256Hex(byte[] data)
        {
            using (SHA256 sha = SHA256.Create())
            {
                StringBuilder text = new StringBuilder(64);
                foreach (byte b in sha.ComputeHash(data)) text.Append(b.ToString("x2"));
                return text.ToString();
            }
        }

        private static readonly byte[] Sha256DigestInfo =
            { 0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x01, 0x05, 0x00, 0x04, 0x20 };

        // RSASSA-PKCS1-v1_5 with SHA-256 (RFC 8017 8.2.2), modulus big-endian.
        public static bool VerifyPkcs1Sha256(byte[] data, byte[] signature, byte[] modulus, int exponent)
        {
            int start = 0;
            while (start < modulus.Length && modulus[start] == 0) start++;
            int k = modulus.Length - start;
            if (k < 64 || signature.Length != k || exponent < 3) return false;
            uint[] n = ToLimbs(modulus, start, k), s = ToLimbs(signature, 0, k);
            if ((n[0] & 1) == 0 || Compare(s, n) >= 0) return false;
            byte[] em = FromLimbs(ModPow(s, exponent, n), k);
            byte[] hash;
            using (SHA256 sha = SHA256.Create()) hash = sha.ComputeHash(data);
            int tail = Sha256DigestInfo.Length + hash.Length;
            if (k < tail + 11 || em[0] != 0 || em[1] != 1 || em[k - tail - 1] != 0) return false;
            for (int i = 2; i < k - tail - 1; i++) if (em[i] != 0xff) return false;
            bool same = true;
            for (int i = 0; i < Sha256DigestInfo.Length; i++) same &= em[k - tail + i] == Sha256DigestInfo[i];
            for (int i = 0; i < hash.Length; i++) same &= em[k - hash.Length + i] == hash[i];
            return same;
        }

        // -- s^e mod n, Montgomery multiplication on 32-bit limbs (little-endian).

        private static uint[] ModPow(uint[] value, int exponent, uint[] n)
        {
            uint inverse = MontgomeryInverse(n[0]);
            uint[] rr = RSquared(n);
            uint[] baseM = MontMul(value, rr, n, inverse);
            uint[] one = new uint[n.Length];
            one[0] = 1;
            uint[] result = MontMul(one, rr, n, inverse);  // 1 in Montgomery form
            for (int bit = 31; bit >= 0; bit--)
            {
                result = MontMul(result, result, n, inverse);
                if (((exponent >> bit) & 1) != 0) result = MontMul(result, baseM, n, inverse);
            }
            return MontMul(result, one, n, inverse);
        }

        // -n^-1 mod 2^32 (n odd), by Newton's iteration.
        private static uint MontgomeryInverse(uint n0)
        {
            uint x = n0;
            for (int i = 0; i < 5; i++) x *= 2 - n0 * x;
            return unchecked(0u - x);
        }

        // R^2 mod n, R = 2^(32 limbs): 1 doubled 2*32*limbs times, reduced each time.
        private static uint[] RSquared(uint[] n)
        {
            uint[] x = new uint[n.Length];
            x[0] = 1;
            for (int i = 0; i < 64 * n.Length; i++)
            {
                uint carry = 0;
                for (int j = 0; j < x.Length; j++)
                {
                    uint next = x[j] >> 31;
                    x[j] = (x[j] << 1) | carry;
                    carry = next;
                }
                if (carry != 0 || Compare(x, n) >= 0) Subtract(x, n);
            }
            return x;
        }

        private static uint[] MontMul(uint[] a, uint[] b, uint[] n, uint inverse)
        {
            int s = n.Length;
            uint[] t = new uint[s + 2];
            for (int i = 0; i < s; i++)
            {
                ulong carry = 0;
                for (int j = 0; j < s; j++)
                {
                    ulong v = t[j] + (ulong)a[j] * b[i] + carry;
                    t[j] = (uint)v;
                    carry = v >> 32;
                }
                ulong top = t[s] + carry;
                t[s] = (uint)top;
                t[s + 1] = (uint)(top >> 32);
                uint m = unchecked(t[0] * inverse);
                carry = (t[0] + (ulong)m * n[0]) >> 32;
                for (int j = 1; j < s; j++)
                {
                    ulong v = t[j] + (ulong)m * n[j] + carry;
                    t[j - 1] = (uint)v;
                    carry = v >> 32;
                }
                top = t[s] + carry;
                t[s - 1] = (uint)top;
                t[s] = t[s + 1] + (uint)(top >> 32);
                t[s + 1] = 0;
            }
            uint[] result = new uint[s];
            Array.Copy(t, result, s);
            if (t[s] != 0 || Compare(result, n) >= 0) Subtract(result, n);
            return result;
        }

        private static int Compare(uint[] a, uint[] b)
        {
            for (int i = a.Length - 1; i >= 0; i--)
                if (a[i] != b[i]) return a[i] > b[i] ? 1 : -1;
            return 0;
        }

        private static void Subtract(uint[] a, uint[] b)
        {
            long borrow = 0;
            for (int i = 0; i < a.Length; i++)
            {
                long v = (long)a[i] - b[i] - borrow;
                a[i] = (uint)v;
                borrow = v < 0 ? 1 : 0;
            }
        }

        private static uint[] ToLimbs(byte[] bigEndian, int start, int length)
        {
            uint[] limbs = new uint[(length + 3) / 4];
            for (int i = 0; i < length; i++)
            {
                int fromEnd = length - 1 - i;
                limbs[fromEnd / 4] |= (uint)bigEndian[start + i] << (8 * (fromEnd % 4));
            }
            return limbs;
        }

        private static byte[] FromLimbs(uint[] limbs, int length)
        {
            byte[] bytes = new byte[length];
            for (int i = 0; i < length; i++)
            {
                int fromEnd = length - 1 - i;
                bytes[i] = (byte)(limbs[fromEnd / 4] >> (8 * (fromEnd % 4)));
            }
            return bytes;
        }
    }
}
