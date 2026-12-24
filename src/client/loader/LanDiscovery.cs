using System;
using System.Collections.Generic;
using System.Net;
using System.Net.NetworkInformation;
using System.Net.Sockets;
using System.Text;
using System.Threading;

namespace Promod.Client
{
    // Games on this computer's network (the Offline / LAN page's), found
    // without typing an address. The game that runs one says so every two
    // seconds in a UDP broadcast on each of this computer's private networks
    // (a broadcast never crosses a router; time to live 1 too); every game
    // listens and lists what it hears as a server, marked as on the network.
    //
    // The announcement is one short line and nothing else:
    //   NAPROMOD1 <protocol> <port> <id>
    // no name, password, token or player: the list asks the server itself
    // (/promod/info) at the address the packet came from, as for any server,
    // and shows its name, players, password and version from there. Whatever
    // arrives is a stranger's: a packet that isn't exactly that line is
    // dropped, the address is the packet's own source and only a private one,
    // and the list holds at most MaxGames, each gone Expiry seconds after its
    // last announcement. The id, random per started game, keeps a game heard
    // on two networks (two adapters) to one row.
    //
    // Sockets work on threads of their own: nothing here waits in the game's
    // frame. No Unity in this file: the tests compile it.
    internal static class LanDiscovery
    {
        internal const int Port = 27955;           // UDP; the lobby ports start at 27960 (LocalGame.FirstPort)
        internal const string Magic = "NAPROMOD1";
        internal const int MaxPacket = 64, MaxGames = 32;
        internal const double Every = 2, Expiry = 8;

        internal static byte[] Announcement(int protocol, int port, string id)
        {
            return Encoding.ASCII.GetBytes(Magic + " " + protocol + " " + port + " " + id + "\n");
        }

        // A game's own id: 16 hex digits.
        internal static string NewId()
        {
            byte[] bytes = Guid.NewGuid().ToByteArray();
            var text = new StringBuilder(16);
            for (int i = 0; i < 8; i++) text.Append(bytes[i].ToString("x2"));
            return text.ToString();
        }

        // The announcement's port and id, or false for anything else.
        internal static bool Parse(byte[] data, int length, out int protocol, out int port, out string id)
        {
            protocol = port = 0;
            id = null;
            if (data == null || length < 1 || length > MaxPacket || length > data.Length) return false;
            for (int i = 0; i < length; i++)
                if (data[i] > 126 || (data[i] < 32 && !(data[i] == (byte)'\n' && i == length - 1))) return false;
            string[] fields = Encoding.ASCII.GetString(data, 0, length).TrimEnd('\n').Split(' ');
            if (fields.Length != 4 || fields[0] != Magic) return false;
            if (!Number(fields[1], 1, 999, out protocol) || !Number(fields[2], 1024, 65535, out port)) return false;
            if (fields[3].Length != 16) return false;
            foreach (char c in fields[3])
                if (!(c >= '0' && c <= '9' || c >= 'a' && c <= 'f')) return false;
            id = fields[3];
            return true;
        }

        private static bool Number(string text, int least, int most, out int value)
        {
            value = 0;
            if (text.Length == 0 || text.Length > 5) return false;
            foreach (char c in text) if (c < '0' || c > '9') return false;
            value = int.Parse(text);
            return value >= least && value <= most;
        }

        // An address a game on the network may have: private IPv4 (10/8,
        // 172.16/12, 192.168/16, 100.64/10, 169.254/16) or a VPN's own range,
        // not loopback.
        internal static bool NetworkSource(IPAddress address)
        {
            if (address == null || address.AddressFamily != AddressFamily.InterNetwork) return false;
            byte[] b = address.GetAddressBytes();
            if (b[0] == 127) return false;
            return VpnRange(address) || !Rules.IsPublic(address) && b[0] < 224 && b[0] != 0;
        }

        // The addresses Hamachi (25/8) and Radmin VPN (26/8) give: public on
        // paper, but used by nobody on the open internet.
        internal static bool VpnRange(IPAddress address)
        {
            byte[] b = address.GetAddressBytes();
            return b.Length == 4 && (b[0] == 25 || b[0] == 26);
        }

        // The games heard, by id. Not thread safe: the main thread's.
        internal sealed class Heard
        {
            private sealed class Game { public string Address; public double Last; }
            private readonly Dictionary<string, Game> games = new Dictionary<string, Game>();

            // True when it is a game not listed before.
            public bool Add(IPAddress source, byte[] data, int length, double now)
            {
                int protocol, port;
                string id;
                if (!NetworkSource(source) || !Parse(data, length, out protocol, out port, out id)) return false;
                Game game;
                if (games.TryGetValue(id, out game))
                {
                    game.Last = now;   // the address it was first heard at stays (two adapters: one row)
                    return false;
                }
                if (games.Count >= MaxGames) return false;
                games[id] = new Game { Address = source + ":" + port, Last = now };
                return true;
            }

            // The addresses of games no longer heard (gone from the list).
            public List<string> Expire(double now)
            {
                var gone = new List<string>();
                var ids = new List<string>();
                foreach (KeyValuePair<string, Game> game in games)
                    if (now - game.Value.Last > Expiry) { ids.Add(game.Key); gone.Add(game.Value.Address); }
                foreach (string id in ids) games.Remove(id);
                return gone;
            }

            public bool Listed(string address)
            {
                foreach (Game game in games.Values) if (game.Address == address) return true;
                return false;
            }

            public List<string> Addresses()
            {
                var addresses = new List<string>();
                foreach (Game game in games.Values) addresses.Add(game.Address);
                return addresses;
            }
        }

        // Listens on the discovery port on its own thread; Take hands the
        // main thread what arrived (at most MaxGames * 4 packets kept).
        internal sealed class Listener : IDisposable
        {
            private readonly Socket socket;
            private readonly Thread thread;
            private readonly object gate = new object();
            private readonly Queue<KeyValuePair<IPAddress, byte[]>> arrived = new Queue<KeyValuePair<IPAddress, byte[]>>();
            private volatile bool stopped;

            public Listener(int port = Port)
            {
                socket = new Socket(AddressFamily.InterNetwork, SocketType.Dgram, ProtocolType.Udp);
                socket.SetSocketOption(SocketOptionLevel.Socket, SocketOptionName.ReuseAddress, true);
                socket.EnableBroadcast = true;
                socket.ReceiveTimeout = 500;
                socket.Bind(new IPEndPoint(IPAddress.Any, port));
                thread = new Thread(Run) { IsBackground = true, Name = "Promod LAN listener" };
                thread.Start();
            }

            private void Run()
            {
                byte[] buffer = new byte[MaxPacket + 1];   // one more: a longer packet is seen as too long
                while (!stopped)
                {
                    EndPoint from = new IPEndPoint(IPAddress.Any, 0);
                    int got;
                    try { got = socket.ReceiveFrom(buffer, ref from); }
                    catch (SocketException) { continue; }        // the timeout, or one bad packet
                    catch (ObjectDisposedException) { return; }
                    if (got < 1 || got > MaxPacket) continue;
                    byte[] data = new byte[got];
                    Array.Copy(buffer, data, got);
                    lock (gate)
                        if (arrived.Count < MaxGames * 4) arrived.Enqueue(new KeyValuePair<IPAddress, byte[]>(((IPEndPoint)from).Address, data));
                }
            }

            public List<KeyValuePair<IPAddress, byte[]>> Take()
            {
                var taken = new List<KeyValuePair<IPAddress, byte[]>>();
                lock (gate) while (arrived.Count > 0) taken.Add(arrived.Dequeue());
                return taken;
            }

            public void Dispose()
            {
                stopped = true;
                try { socket.Close(); } catch (Exception) { }
            }
        }

        // Says every Every seconds, on its own thread, that a game runs at
        // this port: to each private network's broadcast address, from that
        // network's own address, and nowhere with no network.
        internal sealed class Announcer : IDisposable
        {
            private readonly byte[] packet;
            private readonly int to;
            private readonly Thread thread;
            private readonly AutoResetEvent wake = new AutoResetEvent(false);
            private volatile bool stopped;

            public Announcer(int protocol, int port, int to = Port)
            {
                packet = Announcement(protocol, port, NewId());
                this.to = to;
                thread = new Thread(Run) { IsBackground = true, Name = "Promod LAN announcer" };
                thread.Start();
            }

            private void Run()
            {
                while (!stopped)
                {
                    foreach (KeyValuePair<IPAddress, IPAddress> network in Networks()) Send(network.Key, network.Value);
                    wake.WaitOne(TimeSpan.FromSeconds(Every));
                }
            }

            private void Send(IPAddress own, IPAddress broadcast)
            {
                try
                {
                    using (var socket = new Socket(AddressFamily.InterNetwork, SocketType.Dgram, ProtocolType.Udp))
                    {
                        socket.EnableBroadcast = true;
                        socket.Ttl = 1;
                        socket.Bind(new IPEndPoint(own, 0));
                        socket.SendTo(packet, new IPEndPoint(broadcast, to));
                    }
                }
                catch (SocketException) { }   // that network is down or refuses broadcasts: the others still go
            }

            public void Dispose()
            {
                stopped = true;
                wake.Set();
            }
        }

        // This computer's private IPv4 addresses that are up, each with its
        // network's broadcast address (all ones where the mask can't be read).
        internal static List<KeyValuePair<IPAddress, IPAddress>> Networks()
        {
            var found = new List<KeyValuePair<IPAddress, IPAddress>>();
            NetworkInterface[] adapters;
            try { adapters = NetworkInterface.GetAllNetworkInterfaces(); }
            catch (Exception) { return found; }   // Wine/Mono without the call: no announcement
            foreach (NetworkInterface adapter in adapters)
            {
                try
                {
                    if (adapter.OperationalStatus != OperationalStatus.Up || adapter.NetworkInterfaceType == NetworkInterfaceType.Loopback) continue;
                    foreach (UnicastIPAddressInformation unicast in adapter.GetIPProperties().UnicastAddresses)
                    {
                        if (!NetworkSource(unicast.Address)) continue;
                        IPAddress mask = null;
                        try { mask = unicast.IPv4Mask; } catch (Exception) { }
                        found.Add(new KeyValuePair<IPAddress, IPAddress>(unicast.Address, Broadcast(unicast.Address, mask)));
                        if (found.Count >= 8) return found;
                    }
                }
                catch (Exception) { }   // one adapter that can't be read: the others still count
            }
            return found;
        }

        internal static IPAddress Broadcast(IPAddress own, IPAddress mask)
        {
            byte[] a = own.GetAddressBytes(), m = mask != null ? mask.GetAddressBytes() : null;
            // No mask, a bad one, or one that leaves no host part: all ones (this network only, never routed).
            if (m == null || m.Length != 4 || (m[0] == 255 && m[1] == 255 && m[2] == 255 && m[3] >= 254) || m[0] != 255)
                return IPAddress.Broadcast;
            var b = new byte[4];
            for (int i = 0; i < 4; i++) b[i] = (byte)(a[i] | ~m[i]);
            return new IPAddress(b);
        }
    }
}
