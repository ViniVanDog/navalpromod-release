using System;
using System.Collections.Generic;
using System.Linq;
using System.Net;
using System.Net.NetworkInformation;
using System.Net.Sockets;
using System.Text;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // A game on this computer (the Offline / LAN page): what its server.cfg
    // says. Nothing here is ever listed: a master is only for a server
    // started by hand, so the file always names none, and there is no choice
    // that changes it. No Unity in this file: the tests compile it.
    internal static class LocalGame
    {
        internal const string AnyMap = "";
        internal const int FirstPort = 27960, PortStep = 20, PortTries = 20, AdminOffset = 9;
        internal const int PasswordLength = 64;
        internal static readonly string[] Sets = { "", "line", "frigates", "coastal" };   // "": all

        // NAPromod/local/server.cfg -> NAPromod/server.
        private const string ServerFiles = "gamedata = ../server/gamedata\ndatapack = ../server/gamedata.pak\narenas = ../server/arenas\n"
            + "listener = ../server/native/bin/promod-battle" + Exe + "\n";
#if NETCOREAPP
        private const string Exe = "";       // the tests run the Linux server
#else
        private const string Exe = ".exe";
#endif

        internal sealed class Arena { public string Id, Name; public List<string> Sets; }

        internal sealed class Choices
        {
            public bool Bots = true;
            public string Map = AnyMap, Set = "", Password = "";
            public string Base = "public";             // the ruleset it starts from
            public JObject Rules = new JObject();      // what the player changed in it (LocalRules)

            // For the next start of the game; the password is not written down.
            public string Save()
            {
                return new JObject(new JProperty("base", Base), new JProperty("map", Map), new JProperty("set", Set), new JProperty("bots", Bots), new JProperty("rules", Rules)).ToString();
            }

            // One line for a friend to paste. The password, the port and the
            // networks let in are this host's own and stay out of it.
            public string Share()
            {
                JObject shared = JObject.Parse(Save());
                foreach (string own in Own) LocalRules.Put((JObject)shared["rules"], null, LocalRules.Server, own);
                return shared.ToString(Newtonsoft.Json.Formatting.None);
            }

            // What a friend copied, with whatever a chat put around it; false, and nothing changed, when it isn't that.
            public bool Take(string text)
            {
                int from = (text ?? "").IndexOf('{'), to = (text ?? "").LastIndexOf('}');
                if (from < 0 || to < from || to - from > MostShared) return false;
                JObject given;
                try { given = Limits.ParseObject(text.Substring(from, to - from + 1)); }   // nested without end it would crash the game
                catch (Newtonsoft.Json.JsonException) { return false; }
                if (!(given["rules"] is JObject)) return false;
                JObject before = Rules;
                Base = "public"; Set = "";
                Load(given.ToString());
                foreach (string own in Own)
                {
                    JToken mine = LocalRules.At(before, LocalRules.Server, own);
                    LocalRules.Put(Rules, mine == null ? null : mine.DeepClone(), LocalRules.Server, own);
                }
                return true;
            }
            private static readonly string[] Own = { "port", "networks" };
            private const int MostShared = 100000;

            // A file from another version, or edited by hand: what can't be used is left out.
            public void Load(string text)
            {
                JObject saved = Limits.ParseObject(text);
                string basis = LocalRules.Show(saved["base"] as JValue), set = LocalRules.Show(saved["set"] as JValue);
                if (Array.IndexOf(LocalRules.Bases, basis) >= 0) Base = basis;
                if (Array.IndexOf(Sets, set) >= 0) Set = set;
                Map = LocalRules.Show(saved["map"] as JValue);
                Bots = LocalRules.Show(saved["bots"] as JValue) != "false";
                Rules = LocalRules.Clean(saved["rules"] as JObject);
            }
        }

        // Beside NAPromod/local, as deep, so the server's files are where Config
        // says; it uses the game data local/state has unpacked.
        internal const string CheckFolder = "check";

        // What the server says a host's settings come to (promod-server --check).
        internal sealed class Outcome
        {
            internal sealed class Set { public int TeamSize, Copies, Bans; public double Cap, Floor; public Set Grown; }   // Grown: with every slot taken, null when it does not grow
            public readonly Dictionary<string, Set> Sets = new Dictionary<string, Set>();
            public string Wrong;   // in its own words, why it would not start

            internal static Outcome Read(List<string> lines)
            {
                var made = new Outcome();
                foreach (string line in lines)
                {
                    if (!line.StartsWith("CHECK {", StringComparison.Ordinal)) { made.Wrong = Reason(line) ?? made.Wrong; continue; }
                    foreach (JProperty set in JObject.Parse(line.Substring(6)).Properties())
                    {
                        JToken most = set.Value["grown"];
                        made.Sets[set.Name] = new Set { TeamSize = (int)set.Value["teamSize"], Copies = (int)set.Value["copies"], Bans = (int)set.Value["bans"], Cap = (double)set.Value["cap"], Floor = (double)set.Value["floor"],
                            Grown = most == null ? null : new Set { TeamSize = (int)most["teamSize"], Copies = (int)most["copies"], Bans = (int)most["bans"], Cap = (double)most["cap"] } };
                    }
                }
                if (made.Sets.Count > 0) made.Wrong = null;
                return made;
            }
        }

        // arenas/maps.json of the server beside the game.
        internal static List<Arena> Arenas(string json)
        {
            var arenas = new List<Arena>();
            foreach (JToken each in (JArray)JObject.Parse(json)["maps"])
            {
                string id = each.Value<string>("id"), name = each.Value<string>("name");
                bool? enabled = each.Value<bool?>("enabled");
                JArray modes = each["modes"] as JArray;     // the battle sets; the id may be any name
                if (string.IsNullOrEmpty(id) || modes == null || enabled == false) continue;
                List<string> sets = modes.Select(mode => mode.ToString()).Where(mode => mode.Length > 0 && Sets.Contains(mode)).ToList();
                if (sets.Count > 0) arenas.Add(new Arena { Id = id, Name = name ?? id, Sets = sets });
            }
            return arenas;
        }

        internal static List<string> MapNames(List<Arena> arenas)
        {
            var names = new List<string>();
            foreach (Arena arena in arenas) if (!names.Contains(arena.Name)) names.Add(arena.Name);
            return names;
        }

        // The arenas to play: those of that map and that battle set.
        internal static List<Arena> Chosen(List<Arena> arenas, string map, string set)
        {
            var chosen = new List<Arena>();
            foreach (Arena arena in arenas)
                if ((map == AnyMap || arena.Name == map) && (set.Length == 0 || arena.Sets.Contains(set))) chosen.Add(arena);
            return chosen;
        }

        // One value in server.cfg: one line, and no " ;" or " #", which start a comment there.
        internal static string Value(string text, int limit)
        {
            var clean = new StringBuilder();
            foreach (char c in text ?? "")
            {
                if (char.IsControl(c) || c == '\u2028' || c == '\u2029') continue;
                clean.Append((c == ';' || c == '#') && (clean.Length == 0 || char.IsWhiteSpace(clean[clean.Length - 1])) ? '_' : c);
            }
            string value = clean.ToString().Trim();
            return value.Length > limit ? value.Substring(0, limit).Trim() : value;
        }

        // One game on this computer that anyone on its network may join: it
        // listens on every address of this computer, with or without a network
        // (the player joins it at 127.0.0.1), and takes joins only from this
        // computer and private networks (network_only), never from the internet,
        // password or not. No public_ip: each player is sent to the battle at
        // the address they joined from. Paths are relative to the file.
        internal static string Config(Choices choices, string player, int port, List<Arena> arenas, JObject draft = null, bool check = false)
        {
            Func<string, string, string> chosen = delegate(string key, string without)
            {
                string value = LocalRules.Show(LocalRules.At(choices.Rules, LocalRules.Server, key));
                return value.Length == 0 ? without : value == "true" ? "on" : value == "false" ? "off" : Value(value, 200);
            };
            List<string> sets = arenas.SelectMany(arena => arena.Sets).ToList();
            return "; Written by the game (Offline / LAN) each time it starts this server.\n"
                + "[server]\n"
                + "name = " + chosen("name", Value(player, 40)) + "\n"
                + "port = " + port + "\n"
                + "bind = 0.0.0.0\n"
                + "network_only = on\n"
                + "networks = " + chosen("networks", "") + "\n"
                + "motd = " + chosen("motd", "") + "\n"
                + "max_players = " + LocalRules.Players(choices.Rules, draft, sets, choices.Base) + "\n"
                + "players_per_ip = " + chosen("players_per_ip", "1") + "\n"
                + "connections_per_ip = " + chosen("connections_per_ip", "16") + "\n"
                + "ready_up_timeout = " + chosen("ready_up_timeout", "120") + "\n"
                + "visitors_watch = " + chosen("visitors_watch", "off") + "\n"
                + "public_ip =\n"
                + "password = " + Value(choices.Password, PasswordLength) + "\n"
                + "bots = " + (choices.Bots ? "fill" : "off") + "\n"
                + "ruleset = " + (choices.Base == "match" ? "match" : "public") + "\n"
                + "maps = " + string.Join(", ", arenas.Select(arena => arena.Id).ToArray()) + "\n"
                + "[paths]\nstate = " + (check ? "../local/state" : "state") + "\n" + (OwnRules(choices) ? "rulesets = rulesets\n" : "") + ServerFiles
                + "[master]\nurls =\n"
                + "[update]\nauto = off\n";
        }

        // Whether the server needs a ruleset of its own, in NAPromod/local/rulesets.
        internal static bool OwnRules(Choices choices)
        {
            return choices.Rules.Properties().Any(section => section.Name != LocalRules.Server);
        }

        // The first port free for the lobby (TCP), the battle (UDP) and the
        // server's own commands; 0: none.
        internal static int FreePort(Func<int, bool> free)
        {
            for (int i = 0; i < PortTries; i++)
            {
                int port = FirstPort + i * PortStep;
                if (free(port) && free(port + AdminOffset)) return port;
            }
            return 0;
        }

        // The port the host typed, when the server can have it and the one for its commands; else 0.
        internal static int TypedPort(int port, Func<int, bool> free) { return free(port) && free(port + AdminOffset) ? port : 0; }

        internal static bool PortFree(int port)
        {
            try
            {
                using (var tcp = new Socket(AddressFamily.InterNetwork, SocketType.Stream, ProtocolType.Tcp))
                using (var udp = new Socket(AddressFamily.InterNetwork, SocketType.Dgram, ProtocolType.Udp))
                {
                    tcp.ExclusiveAddressUse = true; udp.ExclusiveAddressUse = true;
                    tcp.Bind(new IPEndPoint(IPAddress.Any, port)); udp.Bind(new IPEndPoint(IPAddress.Any, port));
                    return true;
                }
            }
            catch (SocketException) { return false; }
        }

        // This computer's address on its network; null without one. A UDP
        // socket "connected" to a far address sends nothing: it only makes
        // the system pick the way out, and so the address.
        internal static string NetworkAddress()
        {
            try
            {
                using (var probe = new Socket(AddressFamily.InterNetwork, SocketType.Dgram, ProtocolType.Udp))
                {
                    probe.Connect(new IPEndPoint(IPAddress.Parse("192.0.2.1"), 9));
                    string found = Usable(((IPEndPoint)probe.LocalEndPoint).Address);
                    if (found != null) return found;
                }
            }
            catch (SocketException) { }   // no way out (a switch without a router): ask the network cards
            try
            {
                foreach (NetworkInterface card in NetworkInterface.GetAllNetworkInterfaces())
                {
                    if (card.OperationalStatus != OperationalStatus.Up) continue;
                    foreach (UnicastIPAddressInformation each in card.GetIPProperties().UnicastAddresses)
                    {
                        string found = Usable(each.Address);
                        if (found != null) return found;
                    }
                }
            }
            catch (Exception exception) { Log.Error("network address", exception); }
            return null;
        }

        // Every address friends can join at: this network's, then those of
        // Hamachi, Radmin VPN, ZeroTier, Tailscale and the like. vpn: one of
        // those, else null; it is the one a friend far away needs.
        internal static List<string> Addresses(out string vpn)
        {
            var found = new List<string>();
            vpn = null;
            string first = NetworkAddress();
            if (first != null) found.Add(first);
            try
            {
                foreach (NetworkInterface card in NetworkInterface.GetAllNetworkInterfaces())
                {
                    if (card.OperationalStatus != OperationalStatus.Up) continue;
                    foreach (UnicastIPAddressInformation each in card.GetIPProperties().UnicastAddresses)
                    {
                        string address = Usable(each.Address);
                        if (address == null || !IsVpn(card.Name + " " + card.Description, each.Address)) continue;
                        vpn = vpn ?? address;
                        if (!found.Contains(address)) found.Add(address);
                    }
                }
            }
            catch (Exception exception) { Log.Error("network addresses", exception); }
            return found;
        }

        private static readonly string[] VpnCards = { "hamachi", "radmin", "zerotier", "tailscale", "wireguard", "openvpn", "softether", "tap-windows" };

        internal static bool IsVpn(string card, IPAddress address)
        {
            string name = card.ToLowerInvariant();
            return LanDiscovery.VpnRange(address) || VpnCards.Any(each => name.Contains(each));
        }

        internal static string Usable(IPAddress address)
        {
            if (address.AddressFamily != AddressFamily.InterNetwork) return null;
            byte[] b = address.GetAddressBytes();
            return b[0] == 0 || b[0] == 127 || b[0] == 169 && b[1] == 254 ? null : address.ToString();
        }

        // The reason in the server's own words, from a line of its log.
        internal static string Reason(string line)
        {
            int at = (line ?? "").IndexOf(" ERROR ", StringComparison.Ordinal);
            if (at < 0) return null;
            string text = line.Substring(at + 7);
            int colon = text.IndexOf(": ", StringComparison.Ordinal);
            return colon >= 0 ? text.Substring(colon + 2) : text;
        }
    }
}
