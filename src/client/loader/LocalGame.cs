using System;
using System.Collections.Generic;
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

        internal sealed class Arena { public string Id, Name; }

        internal sealed class Choices
        {
            public bool Bots = true;
            public string Map = AnyMap, Set = "", Password = "";
        }

        // arenas/maps.json of the server beside the game.
        internal static List<Arena> Arenas(string json)
        {
            var arenas = new List<Arena>();
            foreach (JToken each in (JArray)JObject.Parse(json)["maps"])
            {
                string id = each.Value<string>("id"), name = each.Value<string>("name");
                bool? enabled = each.Value<bool?>("enabled");
                if (!string.IsNullOrEmpty(id) && id.IndexOf('@') > 0 && enabled != false) arenas.Add(new Arena { Id = id, Name = name ?? id });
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
        internal static List<string> Chosen(List<Arena> arenas, string map, string set)
        {
            var ids = new List<string>();
            foreach (Arena arena in arenas)
                if ((map == AnyMap || arena.Name == map) && (set.Length == 0 || arena.Id.EndsWith("@" + set, StringComparison.Ordinal))) ids.Add(arena.Id);
            return ids;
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
        internal static string Config(Choices choices, string player, int port, List<string> arenas)
        {
            return "; Written by the game (Offline / LAN) each time it starts this server.\n"
                + "[server]\n"
                + "name = " + Value(player, 40) + "\n"
                + "port = " + port + "\n"
                + "bind = 0.0.0.0\n"
                + "network_only = on\n"
                + "public_ip =\n"
                + "password = " + Value(choices.Password, PasswordLength) + "\n"
                + "bots = " + (choices.Bots ? "fill" : "off") + "\n"
                + "ruleset = public\n"
                + "maps = " + string.Join(", ", arenas.ToArray()) + "\n"
                + "[paths]\nstate = state\n" + ServerFiles
                + "[master]\nurls =\n"
                + "[update]\nauto = off\n";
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
