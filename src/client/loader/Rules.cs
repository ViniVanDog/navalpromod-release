using System;
using System.Collections.Generic;
using System.Linq;
using System.Globalization;
using System.Net;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // The client's decisions, on plain values only (no Unity, no game types),
    // so client/tests can check them without the game.
    internal static class Rules
    {
        internal enum EscapeTarget { GameMenu, PromodPanel }

        internal enum LeaveAction { MenuOnly, BackToLobby, LeaveServer }

        // Esc in battle. While the round is on and the server and the game
        // both have the captain's ship afloat, the game's own menu opens;
        // once it is sunk or struck, or the round is over, the Promod panel.
        // ownSlotAlive: the server's row for his slot (null: no slot).
        internal static EscapeTarget Escape(bool promodBattle, string phase, bool? ownSlotAlive, bool shipAfloat)
        {
            if (!promodBattle) return EscapeTarget.GameMenu;
            bool sailing = phase == "active" && ownSlotAlive == true && shipAfloat;
            return sailing ? EscapeTarget.GameMenu : EscapeTarget.PromodPanel;
        }

        // The game's leave-battle call (BackendBattleAdapter.DoLeaveBattle).
        // From the game menu (its Leave) the player leaves the server too;
        // the end of a round, a lost connection and the panel's "Sair da
        // batalha" come with the HUD open and keep the session.
        internal static LeaveAction Leave(bool haveDriver, bool fromGameMenu)
        {
            if (!haveDriver) return LeaveAction.MenuOnly;
            return fromGameMenu ? LeaveAction.LeaveServer : LeaveAction.BackToLobby;
        }

        // Which choices a vote has: its cards are built again only when these change, not with each vote.
        public static string VoteKey(string on, JArray choices)
        {
            return on == null || choices == null ? "" : on + "=" + string.Join("|", choices.Select(c => c.Value<string>("set") + ":" + c.Value<string>("map")).ToArray());
        }

        // The battle server closes the last round's connections when the next round
        // is ready. The game takes that for a lost connection: its window says 60 s to
        // a kick, and it leaves after 10 s. Not lost: the round is over (no phase but
        // "active" is a battle), or the next battle is already offered.
        internal static bool RoundOver(string phase, bool nextOffered) { return nextOffered || phase != null && phase != "active"; }

        // In a battle: the server counts the captain in one and this game has it on screen.
        internal static bool InBattle(bool server, bool game) { return server && game; }

        // The team pick page: for who has no team. A captain of the round under way
        // has one (back after a lost connection, their seat may be gone).
        internal static bool PicksTeam(bool seated, bool captain, string phase)
        {
            return !seated && !(captain && phase == "active");
        }

        internal const int StandardTeam = 5, LargestTeam = 25;

        // Ships per team, from a lobby state or a server's info; 5 on a server from before 0.1.2.
        internal static int TeamSize(JObject from)
        {
            JValue size = from == null ? null : from["teamSize"] as JValue;
            if (size == null || size.Type != JTokenType.Integer) return StandardTeam;
            long given;
            try { given = (long)size; } catch (OverflowException) { return StandardTeam; }
            return given < 1 || given > LargestTeam ? StandardTeam : (int)given;
        }

        // "PROMOD 5v5": the size of the battle, however many are seated; some may sit it out.
        internal static string Title(JObject state)
        {
            int size = TeamSize(state);
            return "PROMOD " + size + "v" + size;
        }

        // Who sails the team's pick at this place, null for nobody yet. A team may
        // bring a ship twice, so it goes by place; an older server lists them by ship.
        internal static string CaptainOf(JToken side, int place)
        {
            var captains = side["captains"] as JArray;
            if (captains != null) return place < captains.Count ? (string)captains[place] : null;
            var picks = side["picks"] as JArray; var claims = side["claims"] as JObject;
            return picks == null || claims == null || place >= picks.Count ? null : claims.Value<string>((string)picks[place]);
        }

        // The wood of the pick at this place, as CaptainOf.
        internal static string WoodOf(JToken side, int place)
        {
            var woods = side["pickWoods"] as JArray;
            if (woods != null) return place < woods.Count ? (string)woods[place] : null;
            var picks = side["picks"] as JArray; var byShip = side["woods"] as JObject;
            return picks == null || byShip == null || place >= picks.Count ? null : byShip.Value<string>((string)picks[place]);
        }

        // Whether nobody sails one of the team's ships of this kind yet.
        internal static bool HullFree(JToken side, string hull)
        {
            var picks = side["picks"] as JArray;
            for (int i = 0; picks != null && i < picks.Count; i++)
                if ((string)picks[i] == hull && CaptainOf(side, i) == null) return true;
            return false;
        }

        // The draft the team lists show. While the ships load the server has
        // sent neither: the lists keep the draft just finished (kept), not empty seats.
        internal static JObject ShownDraft(JObject state, ref JObject kept)
        {
            string phase = state.Value<string>("phase");
            JObject draft = state["draft"] as JObject;
            JArray slots = state["slots"] as JArray;
            if (phase == "active") { kept = null; return null; }
            if (draft != null) return kept = draft;
            if (phase != "loading" || slots != null && slots.Count > 0) kept = null;
            return kept;
        }

        // Whose turn it is: only while a team picks one ship after another, or its captains take theirs.
        internal static bool ShowsTurn(JObject draft, JToken side, string phase)
        {
            return !FreePick(draft) && (phase == "draft-picks" || !string.IsNullOrEmpty(side.Value<string>("claimant")));
        }

        // Who a team waits for: several pick at once in a big one. Empty: the AI.
        internal static List<string> OnTurn(JToken side)
        {
            string taking = side.Value<string>("claimant");
            if (!string.IsNullOrEmpty(taking)) return new List<string> { taking };
            var turns = side["pickers"] as JArray;
            if (turns != null) return turns.Select(who => (string)who).ToList();
            string picker = side.Value<string>("picker");   // a server before several picked at once
            return string.IsNullOrEmpty(picker) ? new List<string>() : new List<string> { picker };
        }

        // Picks in the player's team before their own turn: 0 it is theirs, -1 they have none to wait for.
        internal static int PicksBefore(JObject draft)
        {
            JToken before = draft == null ? null : draft["picksBefore"];
            return before == null || before.Type == JTokenType.Null ? -1 : (int)before;
        }

        // "You pick next, in 0:20 at most": the text and its values, null when there is no turn to wait for.
        internal static string WaitText(JObject draft)
        {
            int before = PicksBefore(draft);
            if (before == 0 && !draft.Value<bool>("youPick")) return Lang.T("lobby.pick_first");
            if (before < 1) return null;
            JToken wait = draft["pickWait"];
            if (wait == null || wait.Type == JTokenType.Null)
                return before == 1 ? Lang.T("lobby.pick_next") : Lang.T("lobby.pick_after", before);
            string time = Clock((double)wait);
            return before == 1 ? Lang.T("lobby.pick_next_in", time) : Lang.T("lobby.pick_after_in", before, time);
        }

        // The last round's scoreboard makes way for the next one. Not only for its
        // draft: a short one can pass between two polls, or while the game stood still.
        internal static bool NextRoundBegun(string phase)
        {
            return phase != null && (phase.StartsWith("draft", StringComparison.Ordinal) || phase == "loadout" || phase == "loading" || phase == "active");
        }

        // Seated, but this round has fewer ships than captains (0.1.2): they sail in a later one.
        internal static bool SitsOut(JObject state)
        {
            JValue sits = state == null ? null : state["sitsOut"] as JValue;
            return sits != null && sits.Type == JTokenType.Boolean && (bool)sits;
        }

        // What a slot's card shows, for telling whether it must be made again. Not
        // the idle countdown, which moves with every poll and is on no card.
        internal static string CardKey(JToken row)
        {
            JObject slot = row as JObject;
            if (slot == null) return "";
            var text = new StringBuilder();
            // By name: a career put back by SlotCareers comes last in its row.
            foreach (JProperty field in slot.Properties().OrderBy(each => each.Name, StringComparer.Ordinal))
                if (field.Name != "engageLeft") text.Append(field.Name).Append('=').Append(field.Value.ToString(Newtonsoft.Json.Formatting.None)).Append(',');
            return text.ToString();
        }

        internal static bool FreePick(JObject draft) { return draft != null && draft.Value<string>("pickMode") == "free"; }

        // The slots a player with no ship in the round under way may take over: the
        // living bots of a team with room, the players staying within one of each
        // other (the lobby's team_allowed).
        internal static List<int> BotsForNewcomer(JObject state)
        {
            var free = new List<int>();
            var rows = state["slots"] as JArray;
            if (rows == null || state.Value<string>("phase") != "active" || state.Value<int?>("ownSlot") != null) return free;
            var humans = new int[2];
            foreach (JToken row in rows) if (row.Value<bool?>("bot") != true) humans[row.Value<int>("team")]++;
            foreach (JToken row in rows)
            {
                int team = row.Value<int>("team");
                if (row.Value<bool?>("bot") == true && row.Value<bool>("alive") && row.Value<string>("commander") == null
                    && humans[team] <= humans[1 - team]) free.Add(row.Value<int>("slot"));
            }
            return free;
        }

        // Seconds left on a server clock received `age` seconds ago.
        internal static double Countdown(double serverSecondsLeft, double age)
        {
            return Math.Max(0, serverSecondsLeft - Math.Max(0, age));
        }

        // mm:ss, whole seconds down; negative reads 00:00.
        internal static string Clock(double seconds)
        {
            int whole = seconds > 0 ? (int)seconds : 0;
            return (whole / 60).ToString("00", CultureInfo.InvariantCulture) + ":" + (whole % 60).ToString("00", CultureInfo.InvariantCulture);
        }

        // A server address as typed or listed ("host", "host:port",
        // "http://host:port/", "[IPv6]:port") -> its lobby URL; null when
        // unusable. Game servers speak plain HTTP (anyone hosts one).
        internal static string ServerUrl(string address, int defaultPort)
        {
            string host;
            int port;
            if (!Address(address, defaultPort, out host, out port)) return null;
            return "http://" + (host.IndexOf(':') >= 0 ? "[" + host + "]" : host) + ":" + port;
        }

        // The host and port of a server address; false when it is not one: a
        // host is a name of letters, digits, dots and hyphens, an IPv4
        // address, or an IPv6 address in brackets; nothing after the port.
        internal static bool Address(string address, int defaultPort, out string host, out int port)
        {
            host = null;
            port = 0;
            string text = (address ?? string.Empty).Trim();
            if (text.StartsWith("http://", StringComparison.OrdinalIgnoreCase)) text = text.Substring(7);
            text = text.TrimEnd('/');
            if (text.Length == 0) return false;
            string portText = null;
            if (text[0] == '[')
            {
                int close = text.IndexOf(']');
                if (close < 0) return false;
                host = text.Substring(1, close - 1);
                string rest = text.Substring(close + 1);
                if (rest.Length > 0)
                {
                    if (rest[0] != ':') return false;
                    portText = rest.Substring(1);
                }
                IPAddress ip;
                if (!IPAddress.TryParse(host, out ip) || ip.AddressFamily != AddressFamily.InterNetworkV6 || host.IndexOf('%') >= 0) return false;
            }
            else
            {
                int colon = text.LastIndexOf(':');
                if (colon >= 0)
                {
                    if (text.IndexOf(':') != colon) return false;   // IPv6 needs brackets
                    portText = text.Substring(colon + 1);
                    host = text.Substring(0, colon);
                }
                else host = text;
                if (!HostName(host)) return false;
            }
            if (portText == null) port = defaultPort;
            else if (portText.Length == 0 || portText.Length > 5
                     || !int.TryParse(portText, NumberStyles.None, CultureInfo.InvariantCulture, out port)) return false;
            return port > 0 && port < 65536;
        }

        // Letters, digits, dots and hyphens; no empty label.
        internal static bool HostName(string host)
        {
            if (string.IsNullOrEmpty(host) || host.Length > 253) return false;
            foreach (string label in host.Split('.'))
            {
                if (label.Length == 0 || label.Length > 63 || label[0] == '-' || label[label.Length - 1] == '-') return false;
                foreach (char c in label)
                    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-')) return false;
            }
            return true;
        }

        // -- master listings ----------------------------------------------------

        // At most this many servers are taken from one master's list.
        internal const int MaxMasterServers = 500;

        // A server a master lists -> "host:port", or null for one a master may
        // not send a client to: a host that is not a plain name or IP address,
        // a port that is not 1-65535, and loopback, private, shared (CGNAT),
        // link-local, multicast or unspecified addresses. Addresses the player typed
        // (Direct connect, Favourites) are not filtered.
        internal static string MasterAddress(string host, long port)
        {
            if (host == null || port < 1 || port > 65535) return null;
            IPAddress ip;
            string address;
            if (host.IndexOf(':') >= 0)
            {
                if (!IPAddress.TryParse(host, out ip) || ip.AddressFamily != AddressFamily.InterNetworkV6 || host.IndexOf('%') >= 0) return null;
                address = "[" + host + "]:" + port;
            }
            else
            {
                if (!HostName(host)) return null;
                if (StrictIPv4(host)) ip = IPAddress.Parse(host);
                else
                {
                    // A name: its last label starts with a letter (as every
                    // top-level domain does), so no resolver reads it as a
                    // number ("2130706433", "127.1", "0x7f000001").
                    string last = host.Substring(host.LastIndexOf('.') + 1);
                    if (!char.IsLetter(last[0])) return null;
                    string lower = host.ToLowerInvariant();
                    if (lower == "localhost" || lower.EndsWith(".localhost", StringComparison.Ordinal)) return null;
                    ip = null;
                }
                address = host + ":" + port;
            }
            return ip == null || IsPublic(ip) ? address : null;
        }

        // A master's /v1/servers "servers" list -> its usable entries
        // (address, official), at most MaxMasterServers; dropped counts the
        // rest (malformed, private, or past the limit).
        internal sealed class Listing
        {
            public string Address;
            public bool Official;
            public string Country;   // two capital letters ("DE"), or null
        }

        internal static List<Listing> MasterList(JArray list, out int dropped)
        {
            List<Listing> taken = new List<Listing>();
            dropped = 0;
            if (list == null) return taken;
            foreach (JToken item in list)
            {
                JObject listing = item as JObject;
                JValue given = listing != null ? listing["address"] as JValue : null;
                JValue port = listing != null ? listing["port"] as JValue : null;
                string address = null;
                if (taken.Count < MaxMasterServers && given != null && given.Type == JTokenType.String
                    && port != null && port.Type == JTokenType.Integer && port.Value is long)
                    address = MasterAddress((string)given, (long)port.Value);
                if (address == null) { dropped++; continue; }
                JValue official = listing["official"] as JValue;
                taken.Add(new Listing
                {
                    Address = address,
                    Official = official != null && official.Type == JTokenType.Boolean && (bool)official,
                    Country = CountryCode(listing["country"]),
                });
            }
            return taken;
        }

        // A listing's "country" (ISO 3166, from the master's address table).
        internal static string CountryCode(JToken token)
        {
            JValue value = token as JValue;
            string code = value != null && value.Type == JTokenType.String ? (string)value : null;
            return code != null && code.Length == 2 && code[0] >= 'A' && code[0] <= 'Z' && code[1] >= 'A' && code[1] <= 'Z' ? code : null;
        }

        // Four decimal numbers 0-255, no leading zeros.
        internal static bool StrictIPv4(string text)
        {
            string[] parts = text.Split('.');
            if (parts.Length != 4) return false;
            foreach (string part in parts)
            {
                if (part.Length == 0 || part.Length > 3 || (part.Length > 1 && part[0] == '0')) return false;
                foreach (char c in part) if (c < '0' || c > '9') return false;
                if (int.Parse(part, CultureInfo.InvariantCulture) > 255) return false;
            }
            return true;
        }

        // Whether a URL's host is a name (not an IPv4 or IPv6 address).
        internal static bool IsName(string url)
        {
            Uri uri;
            return Uri.TryCreate(url, UriKind.Absolute, out uri) && uri.HostNameType == UriHostNameType.Dns;
        }

        // A name a master listed may be asked for its /promod/info only when it
        // resolves, and only to public addresses (Ping.CheckPublic).
        internal static bool ListedReachable(IPAddress[] addresses)
        {
            if (addresses == null || addresses.Length == 0) return false;
            foreach (IPAddress address in addresses)
                if (address == null || !IsPublic(address)) return false;
            return true;
        }

        // Not loopback, private, shared, link-local, multicast, reserved or unspecified.
        internal static bool IsPublic(IPAddress ip)
        {
            byte[] b = ip.GetAddressBytes();
            if (ip.AddressFamily == AddressFamily.InterNetworkV6)
            {
                bool mapped = true;   // ::ffff:a.b.c.d is the IPv4 address
                for (int i = 0; i < 10; i++) mapped &= b[i] == 0;
                if (mapped && b[10] == 0xff && b[11] == 0xff) return IsPublic(new IPAddress(new[] { b[12], b[13], b[14], b[15] }));
                bool zero = true;     // :: and ::1
                for (int i = 0; i < 15; i++) zero &= b[i] == 0;
                if (zero && (b[15] == 0 || b[15] == 1)) return false;
                if ((b[0] & 0xfe) == 0xfc) return false;                  // fc00::/7
                if (b[0] == 0xfe && (b[1] & 0xc0) == 0x80) return false;  // fe80::/10
                if (b[0] == 0xff) return false;                           // multicast
                return true;
            }
            if (b.Length != 4) return false;
            if (b[0] == 0 || b[0] == 10 || b[0] == 127) return false;
            if (b[0] == 100 && (b[1] & 0xc0) == 64) return false;        // 100.64/10
            if (b[0] == 169 && b[1] == 254) return false;                // 169.254/16
            if (b[0] == 172 && (b[1] & 0xf0) == 16) return false;        // 172.16/12
            if (b[0] == 192 && b[1] == 168) return false;                // 192.168/16
            if (b[0] >= 224) return false;                               // multicast, reserved, broadcast
            return true;
        }

        // -- the master's own address -------------------------------------------

        // A master server's URL as the player saves it: http:// or https://, a
        // host (and port), no path, query or user; null otherwise.
        internal static string MasterUrl(string text)
        {
            string url = (text ?? string.Empty).Trim().TrimEnd('/');
            string scheme = url.StartsWith("https://", StringComparison.OrdinalIgnoreCase) ? "https://"
                : url.StartsWith("http://", StringComparison.OrdinalIgnoreCase) ? "http://" : null;
            if (scheme == null) return null;
            string rest = url.Substring(scheme.Length);
            string host;
            int port;
            if (rest.Length == 0 || !Address(rest, scheme == "https://" ? 443 : 80, out host, out port)) return null;
            return scheme + rest;
        }

        // -- the client key a server sees ---------------------------------------

        // The profile's key never leaves the PC: each server gets its own key,
        // HMAC-SHA256(profile key, "NAPromod server key 1\n" + host + ":" +
        // port) in lower-case hex, host as the player dialled it (lower case;
        // an IPv6 address in brackets). The same server dialled by another
        // name is another identity there.
        internal const string ServerKeyLabel = "NAPromod server key 1\n";

        internal static string ServerKey(string profileKey, string host, int port)
        {
            if (string.IsNullOrEmpty(profileKey) || string.IsNullOrEmpty(host)) return null;
            string dialled = (host.IndexOf(':') >= 0 ? "[" + host + "]" : host).ToLowerInvariant();
            byte[] mac;
            using (HMACSHA256 hmac = new HMACSHA256(Encoding.UTF8.GetBytes(profileKey)))
                mac = hmac.ComputeHash(Encoding.UTF8.GetBytes(ServerKeyLabel + dialled + ":" + port.ToString(CultureInfo.InvariantCulture)));
            StringBuilder hex = new StringBuilder(64);
            foreach (byte b in mac) hex.Append(b.ToString("x2", CultureInfo.InvariantCulture));
            return hex.ToString();
        }

        // The key for a server address as typed or listed; null when it is not one.
        internal static string JoinKey(string profileKey, string address, int defaultPort)
        {
            string host;
            int port;
            return Address(address, defaultPort, out host, out port) ? ServerKey(profileKey, host, port) : null;
        }

        // -- the Steam ticket ---------------------------------------------------

        // Seconds a Steam ticket stays valid after the join leaves, if the
        // server has not answered by then: long enough for its check with
        // Valve.
        internal const double SteamTicketSeconds = 5;

        // A Steam ticket goes only to a server whose own /promod/info says it
        // checks Steam; any other server never sees one.
        internal static bool WantsSteamTicket(JObject info)
        {
            if (info == null) return false;
            JValue value = info["verifiedSteam"] as JValue;
            return value != null && value.Type == JTokenType.Boolean && (bool)value;
        }

        // The ticket is cancelled once the server answers, or this long after it left.
        internal static bool TicketExpired(double sentAt, double now)
        {
            return now - sentAt >= SteamTicketSeconds;
        }
    }
}
