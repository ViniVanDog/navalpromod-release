#if NETCOREAPP
#nullable disable
#endif
using System;
using System.Globalization;
using System.Net;
using System.Net.Sockets;
using System.Text;

namespace Promod.Client
{
    // Server links: navalpromod://host:port opens the game on that server.
    //
    // Any web page can fire such a link, so it carries a server address and
    // nothing else: a host (a name of letters, digits, dots and hyphens, an
    // IPv4 address, or an IPv6 address in brackets), an optional port and an
    // optional final slash. No user name, password, path, query, fragment,
    // percent-escape, space or quote; anything else is not a link.
    //
    // The link never reaches the game's command line. The handler (promod-join
    // on Windows, promod-join.sh on Linux) checks it, writes the address alone
    // to NAPromod/join-link.txt (PendingText) and starts the game when it is
    // not running. The game reads that file (ReadPending), checks it again,
    // and asks the player before joining; a password is asked in the game.
    //
    // Plain C# 7.3 and .NET 3.5, no Unity and no Json: the loader, the
    // Windows handler, the installer and the client tests compile this file.
    internal static class JoinLink
    {
        public const string Scheme = "navalpromod";
        public const int DefaultPort = 27960;            // Driver.DefaultPort
        public const int MaxLink = 300;                  // characters, link as given
        public const string PendingFile = "join-link.txt";
        public const int MaxPendingBytes = 1024;
        public const string PendingHeader = "navalpromod-join 1";
        // A link waits this long for the game to start and read it, then it
        // is dropped (a link clicked yesterday never joins today).
        public const long PendingSeconds = 600;
        // The website's invite page: https, so Discord and chat apps make
        // it clickable; it hands the address to the navalpromod:// link.
        public const string InvitePage = "https://navalpromod.org/join/#";

        // A link -> "host:port" (host lower-case, port explicit), or null.
        public static string Parse(string link)
        {
            if (link == null || link.Length == 0 || link.Length > MaxLink) return null;
            string prefix = Scheme + "://";
            if (link.Length <= prefix.Length || string.Compare(link, 0, prefix, 0, prefix.Length, StringComparison.OrdinalIgnoreCase) != 0)
                return null;
            string rest = link.Substring(prefix.Length);
            if (rest.EndsWith("/", StringComparison.Ordinal)) rest = rest.Substring(0, rest.Length - 1);
            foreach (char c in rest)
                if (!Allowed(c)) return null;
            return Address(rest);
        }

        // Letters, digits, '.', '-', ':' and the brackets of an IPv6 host:
        // the characters of a host and port, and nothing that a shell, a
        // command line or a URL would read as anything else.
        private static bool Allowed(char c)
        {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
                   || c == '.' || c == '-' || c == ':' || c == '[' || c == ']';
        }

        // "host", "host:port" or "[IPv6]:port" -> "host:port", or null.
        public static string Address(string text)
        {
            if (string.IsNullOrEmpty(text) || text.Length > MaxLink) return null;
            string host, portText = null;
            bool v6 = false;
            if (text[0] == '[')
            {
                int close = text.IndexOf(']');
                if (close < 2) return null;
                host = text.Substring(1, close - 1);
                string after = text.Substring(close + 1);
                if (after.Length > 0)
                {
                    if (after[0] != ':') return null;
                    portText = after.Substring(1);
                }
                IPAddress ip;
                if (host.IndexOf('%') >= 0 || host.IndexOf('[') >= 0 || host.IndexOf(']') >= 0
                    || !IPAddress.TryParse(host, out ip) || ip.AddressFamily != AddressFamily.InterNetworkV6) return null;
                host = ip.ToString().ToLowerInvariant();
                v6 = true;
            }
            else
            {
                if (text.IndexOf('[') >= 0 || text.IndexOf(']') >= 0) return null;
                int colon = text.IndexOf(':');
                if (colon >= 0)
                {
                    if (text.IndexOf(':', colon + 1) >= 0) return null;   // IPv6 needs brackets
                    portText = text.Substring(colon + 1);
                    host = text.Substring(0, colon);
                }
                else host = text;
                if (!HostName(host)) return null;
                host = host.ToLowerInvariant();
            }
            int port = DefaultPort;
            if (portText != null)
            {
                if (portText.Length == 0 || portText.Length > 5) return null;
                foreach (char c in portText) if (c < '0' || c > '9') return null;
                port = int.Parse(portText, NumberStyles.None, CultureInfo.InvariantCulture);
            }
            if (port < 1 || port > 65535) return null;
            return (v6 ? "[" + host + "]" : host) + ":" + port.ToString(CultureInfo.InvariantCulture);
        }

        // Letters, digits, dots and hyphens; no empty label; a label neither
        // starts nor ends with a hyphen. A name that is all digits and dots
        // must be a plain dotted IPv4 address (no "2130706433", no "010.1.1.1").
        public static bool HostName(string host)
        {
            if (string.IsNullOrEmpty(host) || host.Length > 253) return false;
            bool numeric = true;
            foreach (string label in host.Split('.'))
            {
                if (label.Length == 0 || label.Length > 63 || label[0] == '-' || label[label.Length - 1] == '-') return false;
                foreach (char c in label)
                {
                    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-')) return false;
                    if (c < '0' || c > '9') numeric = false;
                }
            }
            return !numeric || DottedIPv4(host);
        }

        private static bool DottedIPv4(string host)
        {
            string[] parts = host.Split('.');
            if (parts.Length != 4) return false;
            foreach (string part in parts)
            {
                if (part.Length == 0 || part.Length > 3 || (part.Length > 1 && part[0] == '0')) return false;
                if (int.Parse(part, CultureInfo.InvariantCulture) > 255) return false;
            }
            return true;
        }

        // The link for a server address, or null when it is not one.
        public static string LinkFor(string address)
        {
            string checkedAddress = Address(address);
            return checkedAddress == null ? null : Scheme + "://" + checkedAddress;
        }

        // The https invite (the website's join page) for a server address, or null.
        public static string InviteFor(string address)
        {
            string checkedAddress = Address(address);
            return checkedAddress == null ? null : InvitePage + checkedAddress;
        }

        // What the handler writes: a header, when (Unix seconds, UTC), the address.
        public static string PendingText(string address, long unixNow)
        {
            string checkedAddress = Address(address);
            if (checkedAddress == null) return null;
            return PendingHeader + "\n" + unixNow.ToString(CultureInfo.InvariantCulture) + "\n" + checkedAddress + "\n";
        }

        // NAPromod/join-link.txt as read by the game -> "host:port", or null
        // when it is not one the handler wrote in the last PendingSeconds
        // (or written more than a minute "in the future": a clock that moved).
        public static string ReadPending(string text, long unixNow)
        {
            if (text == null || text.Length > MaxPendingBytes) return null;
            string[] lines = text.Replace("\r\n", "\n").Split('\n');
            int count = lines.Length;
            if (count > 0 && lines[count - 1].Length == 0) count--;
            if (count != 3 || lines[0] != PendingHeader) return null;
            long at;
            if (lines[1].Length == 0 || lines[1].Length > 12
                || !long.TryParse(lines[1], NumberStyles.None, CultureInfo.InvariantCulture, out at)) return null;
            if (at < unixNow - PendingSeconds || at > unixNow + 60) return null;
            foreach (char c in lines[2])
                if (!Allowed(c)) return null;
            return Address(lines[2]);
        }

        public static long UnixNow()
        {
            return (long)(DateTime.UtcNow - new DateTime(1970, 1, 1, 0, 0, 0, DateTimeKind.Utc)).TotalSeconds;
        }

        // An address of this computer or a private network, for the dialog's
        // note: a link to one is shown as such before the player says yes.
        public static bool LocalNetwork(string address)
        {
            string text = Address(address);
            if (text == null) return false;
            string host = text.Substring(0, text.LastIndexOf(':'));
            if (host.StartsWith("[", StringComparison.Ordinal)) host = host.Substring(1, host.Length - 2);
            if (host == "localhost" || host.EndsWith(".localhost", StringComparison.Ordinal) || host.EndsWith(".local", StringComparison.Ordinal)) return true;
            IPAddress ip;
            if (!IPAddress.TryParse(host, out ip)) return false;
            byte[] b = ip.GetAddressBytes();
            // ::ffff:a.b.c.d is the IPv4 address a.b.c.d (as in Rules.IsPublic).
            if (b.Length == 16 && b[10] == 0xff && b[11] == 0xff && Array.TrueForAll(new[] { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 }, i => b[i] == 0))
                b = new[] { b[12], b[13], b[14], b[15] };
            if (b.Length == 4)
                return b[0] == 10 || b[0] == 127 || b[0] == 0 || (b[0] == 172 && (b[1] & 0xf0) == 16) || (b[0] == 192 && b[1] == 168)
                       || (b[0] == 169 && b[1] == 254) || (b[0] == 100 && (b[1] & 0xc0) == 64);
            bool loopback = true;
            for (int i = 0; i < 15; i++) loopback &= b[i] == 0;
            if (loopback && b[15] <= 1) return true;
            return (b[0] & 0xfe) == 0xfc || (b[0] == 0xfe && (b[1] & 0xc0) == 0x80);
        }

        // For a log line: the given text, printable ASCII only and cut short.
        public static string Shown(string text)
        {
            if (text == null) return "(none)";
            StringBuilder shown = new StringBuilder();
            foreach (char c in text)
            {
                if (shown.Length >= 80) { shown.Append('…'); break; }
                shown.Append(c >= ' ' && c < 127 ? c : '?');
            }
            return shown.ToString();
        }
    }
}
