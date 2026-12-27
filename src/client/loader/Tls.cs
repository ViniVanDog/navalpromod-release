using System;
using System.Collections.Generic;
using System.Globalization;
using System.Security.Cryptography;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // Encrypted lobby traffic. Servers may
    // serve the same lobby over TLS on another port (server.cfg's tls_port,
    // advertised as /promod/info "tlsPort"); masters may answer on https://.
    // No certificate authority is used: the game's Mono has no usable trust
    // store, so instead each
    // https:// endpoint is pinned to the SHA-256 of its certificate's
    // SubjectPublicKeyInfo ("sha256/<base64>", as openssl prints it, see
    // docs/hosts): pins from the signed release for the project's master and
    // official servers, otherwise the first key seen (as SSH does). The
    // project's default master alone has a public certificate, checked as such
    // (PublicCertificate.cs). A server
    // whose TLS port has answered once is never dialled in plain HTTP again;
    // one that has not yet is tried over TLS and, if that fails, over plain
    // HTTP as before (an older game's TLS may not reach every server).
    internal static class Tls
    {
        public const string PinPrefix = "sha256/";

        // The certificate's pin, or null when the DER is not a certificate.
        public static string Pin(byte[] certificate)
        {
            byte[] spki = SubjectPublicKeyInfo(certificate);
            if (spki == null) return null;
            using (SHA256 sha = SHA256.Create())
                return PinPrefix + Convert.ToBase64String(sha.ComputeHash(spki));
        }

        public static bool ValidPin(string pin)
        {
            if (pin == null || !pin.StartsWith(PinPrefix, StringComparison.Ordinal) || pin.Length != PinPrefix.Length + 44) return false;
            try { return Convert.FromBase64String(pin.Substring(PinPrefix.Length)).Length == 32; }
            catch (FormatException) { return false; }
        }

        // The DER of tbsCertificate.subjectPublicKeyInfo (RFC 5280 4.1), whole.
        public static byte[] SubjectPublicKeyInfo(byte[] der)
        {
            if (der == null) return null;
            int at = 0, start, length;
            // Certificate SEQUENCE, then tbsCertificate SEQUENCE: go inside each.
            if (!Element(der, at, der.Length, 0x30, out start, out length) || start + length != der.Length) return null;
            int end = start + length;
            if (!Element(der, start, end, 0x30, out start, out length)) return null;
            end = start + length;
            at = start;
            if (at < end && der[at] == 0xA0)   // [0] version, when present
            {
                if (!Element(der, at, end, 0xA0, out start, out length)) return null;
                at = start + length;
            }
            // serialNumber, signature, issuer, validity, subject; then the key.
            byte[] skip = { 0x02, 0x30, 0x30, 0x30, 0x30 };
            foreach (byte tag in skip)
            {
                if (!Element(der, at, end, tag, out start, out length)) return null;
                at = start + length;
            }
            int keyAt = at;
            if (!Element(der, at, end, 0x30, out start, out length)) return null;
            byte[] spki = new byte[start + length - keyAt];
            Array.Copy(der, keyAt, spki, 0, spki.Length);
            return spki;
        }

        // One DER element of the given tag at der[at], inside [at, end): its
        // contents' offset and length. Definite lengths only, up to 4 bytes.
        private static bool Element(byte[] der, int at, int end, byte tag, out int start, out int length)
        {
            start = length = 0;
            if (at < 0 || at + 2 > end || der[at] != tag) return false;
            int first = der[at + 1];
            int cursor = at + 2;
            if (first < 0x80) length = first;
            else
            {
                int bytes = first & 0x7f;
                if (bytes == 0 || bytes > 4 || cursor + bytes > end) return false;
                long value = 0;
                for (int i = 0; i < bytes; i++) value = (value << 8) | der[cursor++];
                if (value > int.MaxValue) return false;
                length = (int)value;
            }
            if (length < 0 || cursor + (long)length > end) return false;
            start = cursor;
            return true;
        }

        // "host:port" of an absolute URL, lower case, an IPv6 host in brackets.
        public static string Authority(Uri uri)
        {
            string host = uri.Host.ToLowerInvariant();
            if (host.IndexOf(':') >= 0 && !host.StartsWith("[", StringComparison.Ordinal)) host = "[" + host + "]";
            return host + ":" + uri.Port.ToString(CultureInfo.InvariantCulture);
        }

        public static string Authority(string url)
        {
            Uri uri;
            return url != null && Uri.TryCreate(url, UriKind.Absolute, out uri) ? Authority(uri) : null;
        }
    }

    // What the client knows of TLS endpoints (profile.json "tls"); thread-safe,
    // since certificates are checked on BestHTTP's threads.
    internal sealed class TlsBook
    {
        public const int MaxEntries = 256, MaxPins = 4;

        public enum Verdict { Accept, Remembered, Refuse }

        private readonly object gate = new object();
        // plain server "host:port" -> its TLS port
        private readonly Dictionary<string, int> ports = new Dictionary<string, int>();
        // https "host:port" -> the plain URL it stands for ("http://host:port"),
        // used while it has never answered
        private readonly Dictionary<string, string> back = new Dictionary<string, string>();
        // https "host:port" that answered once: never plain again
        private readonly List<string> confirmed = new List<string>();
        // https "host:port" -> the keys it may show
        private readonly Dictionary<string, List<string>> pins = new Dictionary<string, List<string>>();
        // https "host:port" pinned by the signed release: first use never replaces them
        private readonly List<string> signed = new List<string>();
        private bool changed;

        // The URL to dial for a server URL: its TLS port when one is known.
        public string Dial(string url)
        {
            Uri uri;
            if (url == null || !Uri.TryCreate(url, UriKind.Absolute, out uri) || uri.Scheme != "http") return url;
            lock (gate)
            {
                int port;
                if (!ports.TryGetValue(Tls.Authority(uri), out port)) return url;
                UriBuilder secure = new UriBuilder(uri) { Scheme = "https", Port = port };
                return secure.Uri.GetLeftPart(UriPartial.Authority) + uri.PathAndQuery.TrimEnd('/');
            }
        }

        // For an https:// URL that stands for a plain one and has never
        // answered: the plain URL to try instead; null otherwise.
        public string Fallback(string url)
        {
            Uri uri;
            if (url == null || !Uri.TryCreate(url, UriKind.Absolute, out uri) || uri.Scheme != "https") return null;
            lock (gate)
            {
                string authority = Tls.Authority(uri), plain;
                if (confirmed.Contains(authority) || !back.TryGetValue(authority, out plain)) return null;
                return plain + uri.PathAndQuery.TrimEnd('/');
            }
        }

        // A server's /promod/info "tlsPort", read from its plain URL: kept for
        // the next request. A confirmed TLS port is not moved by an answer
        // that came in plain HTTP; no tlsPort never removes one.
        public void Learn(string url, JToken tlsPort)
        {
            Uri uri;
            if (url == null || !Uri.TryCreate(url, UriKind.Absolute, out uri) || uri.Scheme != "http") return;
            JValue value = tlsPort as JValue;
            if (!Limits.IsWhole(value)) return;
            long port = (long)value.Value;
            if (port < 1 || port > 65535) return;
            lock (gate)
            {
                string plain = Tls.Authority(uri);
                int known;
                if (ports.TryGetValue(plain, out known) && (known == port || confirmed.Contains(SecureOf(uri, known)))) return;
                if (!ports.ContainsKey(plain) && ports.Count >= MaxEntries) return;
                if (known != 0) Drop(SecureOf(uri, known));   // one port a server: one that names another each time fills no book
                ports[plain] = (int)port;
                Stand(SecureOf(uri, (int)port), PlainBase(uri));
                changed = true;
            }
        }

        // What was learnt of a TLS port that never answered and is no longer
        // the server's; the signed release's pins stay.
        private void Drop(string authority)
        {
            back.Remove(authority);
            if (!signed.Contains(authority)) pins.Remove(authority);
        }

        // The server this game itself has just started (Offline / LAN) has no
        // TLS port; one remembered at that address was another server's.
        public void Plain(string url)
        {
            Uri uri;
            if (url == null || !Uri.TryCreate(url, UriKind.Absolute, out uri)) return;
            lock (gate) if (ports.Remove(Tls.Authority(uri))) changed = true;
        }

        // The release's own TLS port and pins for an official server.
        public void Official(string url, int tlsPort, IList<string> keys)
        {
            Uri uri;
            if (url == null || !Uri.TryCreate(url, UriKind.Absolute, out uri) || uri.Scheme != "http" || tlsPort < 1 || tlsPort > 65535) return;
            lock (gate)
            {
                string plain = Tls.Authority(uri);
                int known;
                if (!ports.TryGetValue(plain, out known) || known != tlsPort)
                {
                    if (!ports.ContainsKey(plain) && ports.Count >= MaxEntries) return;
                    ports[plain] = tlsPort;
                    changed = true;
                }
                Stand(SecureOf(uri, tlsPort), PlainBase(uri));
            }
            Trust(SecureOf(uri, tlsPort), keys);
        }

        // The project's master moved to https:// by the signed release: the
        // plain one it replaces is used until the new one has answered.
        public void Moved(string secureUrl, string plainUrl)
        {
            Uri secure, plain;
            if (secureUrl == null || plainUrl == null || !Uri.TryCreate(secureUrl, UriKind.Absolute, out secure) || secure.Scheme != "https"
                || !Uri.TryCreate(plainUrl, UriKind.Absolute, out plain) || plain.Scheme != "http") return;
            lock (gate) Stand(Tls.Authority(secure), PlainBase(plain));
        }

        private void Stand(string authority, string plain)
        {
            string known;
            if (back.TryGetValue(authority, out known) && known == plain) return;
            if (!back.ContainsKey(authority) && back.Count >= MaxEntries) return;
            back[authority] = plain;
            changed = true;
        }

        private static string SecureOf(Uri plain, int port)
        {
            return Tls.Authority(new UriBuilder(plain) { Scheme = "https", Port = port }.Uri);
        }

        private static string PlainBase(Uri plain)
        {
            return "http://" + Tls.Authority(plain);
        }

        // Pins from the signed release for an https "host:port": they replace
        // any kept before, and first use never changes them.
        public void Trust(string authority, IList<string> keys)
        {
            if (authority == null || keys == null) return;
            List<string> valid = new List<string>();
            foreach (string key in keys)
                if (Tls.ValidPin(key) && !valid.Contains(key) && valid.Count < MaxPins) valid.Add(key);
            if (valid.Count == 0) return;
            lock (gate)
            {
                List<string> known;
                if (pins.TryGetValue(authority, out known) && signed.Contains(authority) && Same(known, valid)) return;
                if (!pins.ContainsKey(authority) && pins.Count >= MaxEntries) return;
                pins[authority] = valid;
                if (!signed.Contains(authority)) signed.Add(authority);
                changed = true;
            }
        }

        // A certificate key seen on an https "host:port": accepted when pinned
        // there, remembered when nothing is pinned yet, refused otherwise.
        public Verdict Check(string authority, string pin)
        {
            if (authority == null || !Tls.ValidPin(pin)) return Verdict.Refuse;
            lock (gate)
            {
                List<string> known;
                if (pins.TryGetValue(authority, out known)) return known.Contains(pin) ? Verdict.Accept : Verdict.Refuse;
                if (pins.Count >= MaxEntries) return Verdict.Refuse;
                pins[authority] = new List<string> { pin };
                changed = true;
                return Verdict.Remembered;
            }
        }

        // An https:// request was answered: that endpoint is TLS from now on.
        public void Answered(string url)
        {
            string authority = Tls.Authority(url);
            if (authority == null || !url.StartsWith("https://", StringComparison.OrdinalIgnoreCase)) return;
            lock (gate)
            {
                if (confirmed.Contains(authority) || !back.ContainsKey(authority)) return;
                confirmed.Add(authority);
                changed = true;
            }
        }

        // When the player unfavourites a server: what was learnt of its TLS
        // goes (the signed release's pins stay), and is learnt again.
        public void Forget(string url)
        {
            Uri uri;
            if (url == null || !Uri.TryCreate(url, UriKind.Absolute, out uri) || uri.Scheme != "http") return;
            lock (gate)
            {
                string plain = Tls.Authority(uri);
                int port;
                if (!ports.TryGetValue(plain, out port)) return;
                string authority = SecureOf(uri, port);
                if (signed.Contains(authority)) return;
                pins.Remove(authority);
                ports.Remove(plain);
                back.Remove(authority);
                confirmed.Remove(authority);
                changed = true;
            }
        }

        public bool Pinned(string authority)
        {
            lock (gate) return authority != null && pins.ContainsKey(authority);
        }

        // True once after any change (for the profile to be saved).
        public bool TakeChanged()
        {
            lock (gate)
            {
                bool was = changed;
                changed = false;
                return was;
            }
        }

        private static bool Same(List<string> a, List<string> b)
        {
            if (a.Count != b.Count) return false;
            foreach (string item in a) if (!b.Contains(item)) return false;
            return true;
        }

        // -- profile.json "tls" -------------------------------------------------

        public JObject ToJson()
        {
            lock (gate)
            {
                JObject portsJson = new JObject(), pinsJson = new JObject(), backJson = new JObject();
                foreach (KeyValuePair<string, string> entry in back) backJson[entry.Key] = entry.Value;
                foreach (KeyValuePair<string, int> entry in ports) portsJson[entry.Key] = entry.Value;
                foreach (KeyValuePair<string, List<string>> entry in pins) pinsJson[entry.Key] = new JArray(entry.Value.ToArray());
                return new JObject
                {
                    { "ports", portsJson },
                    { "back", backJson },
                    { "confirmed", new JArray(confirmed.ToArray()) },
                    { "pins", pinsJson },
                    { "signed", new JArray(signed.ToArray()) },
                };
            }
        }

        // Anything malformed is left out; a damaged "tls" is an empty book.
        public static TlsBook Parse(JToken token)
        {
            TlsBook book = new TlsBook();
            JObject data = token as JObject;
            if (data == null) return book;
            JObject portsJson = data["ports"] as JObject;
            if (portsJson != null)
                foreach (JProperty entry in portsJson.Properties())
                {
                    JValue value = entry.Value as JValue;
                    if (book.ports.Count < MaxEntries && Plausible(entry.Name) && value != null && value.Type == JTokenType.Integer
                        && (long)value >= 1 && (long)value <= 65535)
                        book.ports[entry.Name] = (int)(long)value;
                }
            JObject backJson = data["back"] as JObject;
            if (backJson != null)
                foreach (JProperty entry in backJson.Properties())
                {
                    JValue value = entry.Value as JValue;
                    string plain = value != null && value.Type == JTokenType.String ? (string)value : null;
                    if (book.back.Count < MaxEntries && Plausible(entry.Name) && plain != null && plain.StartsWith("http://", StringComparison.Ordinal)
                        && Plausible(plain.Substring(7)))
                        book.back[entry.Name] = plain;
                }
            foreach (string authority in Strings(data["confirmed"]))
                if (book.back.ContainsKey(authority) && !book.confirmed.Contains(authority)) book.confirmed.Add(authority);
            JObject pinsJson = data["pins"] as JObject;
            if (pinsJson != null)
                foreach (JProperty entry in pinsJson.Properties())
                {
                    if (book.pins.Count >= MaxEntries || !Plausible(entry.Name)) continue;
                    List<string> keys = new List<string>();
                    foreach (string key in Strings(entry.Value))
                        if (Tls.ValidPin(key) && !keys.Contains(key) && keys.Count < MaxPins) keys.Add(key);
                    if (keys.Count > 0) book.pins[entry.Name] = keys;
                }
            foreach (string authority in Strings(data["signed"]))
                if (book.pins.ContainsKey(authority) && !book.signed.Contains(authority)) book.signed.Add(authority);
            return book;
        }

        private static bool Plausible(string authority)
        {
            Uri uri;
            return authority != null && authority.Length <= 300 && Uri.TryCreate("http://" + authority, UriKind.Absolute, out uri)
                   && Tls.Authority(uri) == authority;
        }

        private static List<string> Strings(JToken token)
        {
            List<string> values = new List<string>();
            JArray array = token as JArray;
            if (array != null)
                foreach (JToken item in array)
                    if (item.Type == JTokenType.String && values.Count < MaxEntries) values.Add((string)item);
            return values;
        }
    }
}
