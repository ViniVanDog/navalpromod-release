using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // The arena pack's plain-C# half (no Unity, no game), checked by
    // client/tests: decoding the pack into the canvas the battle server grounds
    // ships on, and the cache that fetches each pack once per hash. Arenas.cs
    // draws the result in the game.

    // The canvas the pieces paste into, rows bottom-up as Unity's textures.
    internal sealed class ArenaCanvas
    {
        public string Profile;
        public int Size;
        public float UnitsPerPixel;
        public int Pieces;
        public byte[] Alpha;
    }

    internal static class ArenaPack
    {
        public const string Format = "NAPROMOD1";
        public const string Base = "ocean";

        // `entry` reads one file of the zip, or throws when it is missing.
        public static ArenaCanvas Decode(Func<string, byte[]> entry)
        {
            JObject manifest = Limits.ParseObject(Encoding.UTF8.GetString(entry("manifest.json")));
            if (manifest.Value<string>("format") != Format || manifest.Value<string>("base") != Base)
                throw new InvalidDataException("not an ocean-base Promod arena pack");
            int canvas = manifest.Value<int>("canvas");
            float units = manifest.Value<float>("unitsPerPixel");
            if (canvas < 256 || canvas > 8192 || !SaneScale(units))
                throw new InvalidDataException("bad canvas " + canvas + " or scale " + units);
            byte[] alpha = new byte[canvas * canvas];
            bool[] taken = new bool[canvas * canvas];
            int count = 0;
            JArray pieces = manifest["pieces"] as JArray;
            if (pieces == null) throw new InvalidDataException("no pieces");
            foreach (JToken item in pieces)
            {
                int id = (int)item["id"], x = (int)item["x"], y = (int)item["y"], w = (int)item["w"], h = (int)item["h"];
                if (x < 0 || y < 0 || w <= 0 || h <= 0 || (long)x + w > canvas || (long)y + h > canvas)
                    throw new InvalidDataException("piece " + id + " leaves the canvas");
                byte[] piece = entry("pieces/" + id + ".alpha");
                if (piece.Length != (long)w * h) throw new InvalidDataException("piece " + id + " has the wrong size");
                for (int row = 0; row < h; row++)  // piece rows run top-down, as the server's PNG
                {
                    int start = (canvas - 1 - (y + row)) * canvas + x;
                    for (int column = 0; column < w; column++)
                    {
                        if (taken[start + column]) throw new InvalidDataException("piece " + id + " overlaps another");
                        taken[start + column] = true;
                    }
                    Buffer.BlockCopy(piece, row * w, alpha, start, w);
                }
                count++;
            }
            return new ArenaCanvas
            {
                Profile = manifest.Value<string>("profile"), Size = canvas, UnitsPerPixel = units,
                Pieces = count, Alpha = alpha,
            };
        }

        // World units per canvas pixel: the game's world scale is 2 / this.
        // The project's packs use about 330 (docs/devs/Arena packs.md), the
        // tests 2; NaN, infinities and absurd scales are refused.
        public const float MinUnitsPerPixel = 0.5f, MaxUnitsPerPixel = 10000f;

        public static bool SaneScale(float units)
        {
            return !float.IsNaN(units) && !float.IsInfinity(units) && units >= MinUnitsPerPixel && units <= MaxUnitsPerPixel;
        }

        // A pack is named by its sha256: exactly 64 lower-case hex digits,
        // since the name becomes a file name in the cache and a URL path.
        public static bool ValidSha(string sha)
        {
            if (sha == null || sha.Length != 64) return false;
            foreach (char c in sha)
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
            return true;
        }

        // The zip's entries, read before they are extracted: one entry at
        // most the largest canvas (8192 x 8192 alpha), all of them at most a
        // little more, and no entry claiming more than deflate can give
        // (about 1032 to 1) from its compressed size. Null when allowed.
        public const long MaxEntry = 8192L * 8192, MaxTotal = MaxEntry + 4 * 1024 * 1024;
        public const long MaxRatio = 1100;

        public static string EntryRefused(string name, long uncompressed, long compressed, long totalBefore)
        {
            if (uncompressed < 0 || compressed < 0) return name + ": bad sizes";
            if (uncompressed > MaxEntry) return name + " is too large (" + uncompressed + " bytes)";
            if (totalBefore + uncompressed > MaxTotal) return "the pack unpacks to too much (over " + MaxTotal + " bytes)";
            if (uncompressed > 1024 && uncompressed / Math.Max(1, compressed) > MaxRatio) return name + " is compressed beyond what deflate can do";
            return null;
        }

        public static string Sha256(byte[] data)
        {
            using (SHA256 hash = SHA256.Create())
            {
                StringBuilder text = new StringBuilder(64);
                foreach (byte b in hash.ComputeHash(data)) text.Append(b.ToString("x2", CultureInfo.InvariantCulture));
                return text.ToString();
            }
        }

        public static string Short(string sha) { return sha.Length > 12 ? sha.Substring(0, 12) : sha; }
    }

    // An entry's bytes as it is extracted, refused past the size the zip
    // declared (an entry that inflates to more than it says).
    internal sealed class CappedBuffer : MemoryStream
    {
        private readonly long cap;

        public CappedBuffer(long cap) { this.cap = cap; }

        public override void Write(byte[] buffer, int offset, int count)
        {
            if (Position + count > cap) throw new InvalidDataException("a zip entry inflates past its declared size");
            base.Write(buffer, offset, count);
        }

        public override void WriteByte(byte value)
        {
            if (Position + 1 > cap) throw new InvalidDataException("a zip entry inflates past its declared size");
            base.WriteByte(value);
        }
    }

    // Each pack is fetched once per hash from <server>/promod/content/<sha256>
    // and kept as <folder>/<sha256>.zip, checked against its hash at every load,
    // so every server with the same pack shares one download. A damaged file is
    // fetched again. A failed download stays shown until a retry, at most one
    // every RetrySeconds, succeeds.
    internal sealed class ArenaCache
    {
        public delegate void Fetched(byte[] body, string error);
        public delegate void Fetch(string url, long maxBytes, Fetched done);

        public const double RetrySeconds = 5;

        private readonly string folder;
        private readonly Fetch fetch;                     // url, most bytes, callback (may answer later)
        private readonly Func<byte[], string> load;       // pack -> null once loaded, else why not
        private readonly Func<double> now;

        private string loadedSha, fetchingSha, failedSha;
        private double retryAt;

        public ArenaCache(string folder, Fetch fetch, Func<byte[], string> load, Func<double> now)
        {
            this.folder = folder;
            this.fetch = fetch;
            this.load = load;
            this.now = now;
        }

        // Why the last pack could not be had; null once it is loaded.
        public string Failure { get; private set; }

        // <folder>/<sha>.zip; null for a name that is not a sha256 or a
        // path that would leave the folder.
        public string PathOf(string sha)
        {
            if (!ArenaPack.ValidSha(sha)) return null;
            string root = Path.GetFullPath(folder).TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar) + Path.DirectorySeparatorChar;
            string path = Path.GetFullPath(Path.Combine(root, sha + ".zip"));
            if (!path.StartsWith(root, StringComparison.OrdinalIgnoreCase) || Path.GetDirectoryName(path) + Path.DirectorySeparatorChar != root)
                return null;
            if (!Directory.Exists(folder)) Directory.CreateDirectory(folder);
            return path;
        }

        // True once the pack with this hash is loaded; otherwise starts (or
        // continues) loading it from the cache or the server. maxBytes: the
        // size the server advertised (0: unknown), the download's limit.
        public bool Ready(string serverUrl, string sha, long maxBytes = 0)
        {
            if (string.IsNullOrEmpty(sha)) return true;   // a server without a pack: the game's own terrain
            if (sha == loadedSha) return true;
            if (!ArenaPack.ValidSha(sha))
            {
                if (Failure == null || failedSha != sha) Fail(sha, "connection.arena_pack_bad_name");
                return false;
            }
            if (sha == fetchingSha) return false;
            if (sha == failedSha && now() < retryAt) return false;
            string cached;
            bool caches = true;
            try { cached = PathOf(sha); }
            catch (Exception exception) { Log.Error("arena pack cache folder", exception); cached = null; caches = false; }   // fetched, not kept
            if (cached == null && caches) { Fail(sha, "connection.arena_pack_bad_name"); return false; }
            // The cache is only a saving: a file that can't be read (locked by an antivirus,
            // no rights) is fetched again rather than stopping the join or the battle.
            try
            {
                if (cached != null && File.Exists(cached))
                {
                    byte[] data = File.ReadAllBytes(cached);
                    if (ArenaPack.Sha256(data) == sha && Load(data, sha)) return true;
                    Log.Info("arena pack " + ArenaPack.Short(sha) + " in the cache is damaged; fetching it again");
                    File.Delete(cached);
                }
            }
            catch (Exception exception) { Log.Error("arena pack cache", exception); }
            fetchingSha = sha;
            Log.Info("fetching arena pack " + ArenaPack.Short(sha));
            fetch(serverUrl.TrimEnd('/') + "/promod/content/" + sha, Limits.ArenaDownload(maxBytes), delegate(byte[] body, string error)
            {
                fetchingSha = null;
                if (error != null) { Fail(sha, "connection.arena_pack_download_failed", error); return; }
                if (body == null || ArenaPack.Sha256(body) != sha) { Fail(sha, "connection.arena_pack_bad_hash"); return; }
                if (cached != null)
                {
                    try
                    {
                        string temporary = cached + ".tmp";
                        File.WriteAllBytes(temporary, body);
                        if (File.Exists(cached)) File.Delete(cached);
                        File.Move(temporary, cached);
                    }
                    catch (Exception exception) { Log.Error("arena pack cache", exception); }
                }
                Load(body, sha);
            });
            return sha == loadedSha;  // a fetch may answer at once
        }

        private bool Load(byte[] data, string sha)
        {
            string error = load(data);
            if (error != null) { Fail(sha, "connection.arena_pack_unreadable", error); return false; }
            loadedSha = sha;
            failedSha = null;
            Failure = null;
            return true;
        }

        // Shown to the player in their language; logged in English.
        private void Fail(string sha, string text, params object[] args)
        {
            failedSha = sha;
            retryAt = now() + RetrySeconds;
            Failure = Lang.T(text, args);
            Log.Info(Lang.InEnglish(text, args));
        }
    }
}
