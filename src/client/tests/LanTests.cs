using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Net;
using System.Net.Sockets;
using System.Text;
using System.Threading;

namespace Promod.Client
{
    // Games on the network (LanDiscovery): the announcement, what a hostile
    // packet gets (nothing), the list's caps and expiry, and a real socket
    // round trip on this computer.
    internal static partial class Program
    {
        private static void LanGames()
        {
            string id = LanDiscovery.NewId();
            Check("lan: an id is 16 hex digits", 16, id.Length);
            byte[] said = LanDiscovery.Announcement(3, 27960, id);
            Check("lan: the announcement", "NAPROMOD1 3 27960 " + id + "\n", Encoding.ASCII.GetString(said));
            int protocol, port;
            string heardId;
            Check("lan: read back", true, LanDiscovery.Parse(said, said.Length, out protocol, out port, out heardId) && protocol == 3 && port == 27960 && heardId == id);
            Check("lan: nothing in it but the line", true, said.Length <= LanDiscovery.MaxPacket);
            string[] refused =
            {
                "", "NAPROMOD1", "NAPROMOD1 3 27960", "NAPROMOD2 3 27960 " + id, "NAPROMOD1 3 27960 " + id + " extra",
                "NAPROMOD1 3 80 " + id, "NAPROMOD1 3 70000 " + id, "NAPROMOD1 0 27960 " + id, "NAPROMOD1 3 2796x " + id,
                "NAPROMOD1 3 27960 " + id.ToUpperInvariant().Replace("A", "G"), "NAPROMOD1 3 27960 0123", "NAPROMOD1  3 27960 " + id,
                "NAPROMOD1 3 27960 " + id + "\n\n", "NAPROMOD1 3\t27960 " + id, "NAPROMOD1 -3 27960 " + id,
                "NAPROMOD1 3 27960 " + new string('a', 40),
            };
            foreach (string text in refused)
            {
                byte[] bytes = Encoding.ASCII.GetBytes(text);
                Check("lan: refused " + text.Replace("\n", "\\n").Replace("\t", "\\t"), false, LanDiscovery.Parse(bytes, bytes.Length, out protocol, out port, out heardId));
            }
            byte[] binary = { 0x4e, 0x41, 0x00, 0xff, 0x10 };
            Check("lan: binary junk refused", false, LanDiscovery.Parse(binary, binary.Length, out protocol, out port, out heardId));
            Check("lan: a length past the buffer refused", false, LanDiscovery.Parse(said, said.Length + 5, out protocol, out port, out heardId));
            Check("lan: too long refused", false, LanDiscovery.Parse(new byte[200], 200, out protocol, out port, out heardId));

            Check("lan: a private source", true, LanDiscovery.NetworkSource(IPAddress.Parse("192.168.1.20")));
            foreach (string vpn in new[] { "25.1.2.3", "26.200.0.9", "100.64.0.1" }) Check("lan: a VPN's source: " + vpn, true, LanDiscovery.NetworkSource(IPAddress.Parse(vpn)));
            foreach (string far in new[] { "24.0.0.1", "27.0.0.1", "203.0.113.5", "8.8.8.8", "127.0.0.1", "224.0.0.1", "255.255.255.255", "0.0.0.0", "::1", "fd00::1" })
                Check("lan: not a network source: " + far, false, LanDiscovery.NetworkSource(IPAddress.Parse(far)));

            // The list: one row per game id, the packet's own address, at most MaxGames, gone once quiet.
            var heard = new LanDiscovery.Heard();
            IPAddress near = IPAddress.Parse("192.168.1.20"), other = IPAddress.Parse("10.0.0.5");
            Check("lan: a new game", true, heard.Add(near, said, said.Length, 0));
            Check("lan: listed at the packet's address and its port", "192.168.1.20:27960", string.Join(",", heard.Addresses().ToArray()));
            Check("lan: heard again: not new", false, heard.Add(near, said, said.Length, 1));
            Check("lan: the same game on a second adapter: still one row", false, heard.Add(other, said, said.Length, 1));
            Check("lan: one row", 1, heard.Addresses().Count);
            Check("lan: from the internet: not listed", false, heard.Add(IPAddress.Parse("203.0.113.5"), LanDiscovery.Announcement(3, 27980, LanDiscovery.NewId()), 33, 1));
            for (int i = 0; i < LanDiscovery.MaxGames + 10; i++)
            {
                byte[] flood = LanDiscovery.Announcement(3, 30000 + i, LanDiscovery.NewId());
                heard.Add(IPAddress.Parse("10.0.1." + (i % 250 + 1)), flood, flood.Length, 2);
            }
            Check("lan: a flood of games stops at the cap", LanDiscovery.MaxGames, heard.Addresses().Count);
            Check("lan: nothing gone yet", 0, heard.Expire(1 + LanDiscovery.Expiry - 0.5).Count);
            heard.Add(near, said, said.Length, 9);
            List<string> gone = heard.Expire(2 + LanDiscovery.Expiry + 0.5);
            Check("lan: the quiet ones gone", LanDiscovery.MaxGames - 1, gone.Count);
            Check("lan: the one still heard stays", true, heard.Listed("192.168.1.20:27960"));
            Check("lan: and not long after it stops", 1, heard.Expire(9 + LanDiscovery.Expiry + 0.5).Count);

            Check("lan: broadcast of a /24", "192.168.1.255", LanDiscovery.Broadcast(near, IPAddress.Parse("255.255.255.0")).ToString());
            Check("lan: broadcast of a /16", "10.0.255.255", LanDiscovery.Broadcast(other, IPAddress.Parse("255.255.0.0")).ToString());
            Check("lan: no mask: this network's own", "255.255.255.255", LanDiscovery.Broadcast(near, null).ToString());
            Check("lan: a mask with no hosts: this network's own", "255.255.255.255", LanDiscovery.Broadcast(near, IPAddress.Parse("255.255.255.255")).ToString());
            Check("lan: a mask that isn't one: this network's own", "255.255.255.255", LanDiscovery.Broadcast(near, IPAddress.Parse("0.0.0.0")).ToString());
            var watch = Stopwatch.StartNew();
            LanDiscovery.Networks();
            Check("lan: this computer's networks read quickly (on the announcer's thread)", true, watch.ElapsedMilliseconds < 2000);

            // A real round trip on this computer: what the listener hears, handed to the main thread.
            int testPort = 0;
            LanDiscovery.Listener listener = null;
            for (int candidate = 47955; candidate < 47975 && listener == null; candidate++)
            {
                try { listener = new LanDiscovery.Listener(candidate); testPort = candidate; }
                catch (SocketException) { }
            }
            if (listener == null) { Console.WriteLine("skip: lan socket (no free UDP port)"); return; }
            using (listener)
            using (var sender = new Socket(AddressFamily.InterNetwork, SocketType.Dgram, ProtocolType.Udp))
            {
                sender.SendTo(said, new IPEndPoint(IPAddress.Loopback, testPort));
                sender.SendTo(new byte[300], new IPEndPoint(IPAddress.Loopback, testPort));   // too long: never handed on
                var got = new List<KeyValuePair<IPAddress, byte[]>>();
                for (int wait = 0; wait < 40 && got.Count == 0; wait++) { Thread.Sleep(50); got.AddRange(listener.Take()); }
                Thread.Sleep(100); got.AddRange(listener.Take());
                Check("lan: the listener hands on what arrived, from its own address", "127.0.0.1 " + said.Length,
                      got.Count == 1 ? got[0].Key + " " + got[0].Value.Length : "count " + got.Count);
                // The announcer, on a network this computer has: heard by the listener as a game.
                if (LanDiscovery.Networks().Count > 0)
                {
                    using (new LanDiscovery.Announcer(3, 28000, testPort))
                    {
                        var heardNow = new LanDiscovery.Heard();
                        bool found = false;
                        for (int wait = 0; wait < 60 && !found; wait++)
                        {
                            Thread.Sleep(50);
                            foreach (KeyValuePair<IPAddress, byte[]> packet in listener.Take())
                                found |= heardNow.Add(packet.Key, packet.Value, packet.Value.Length, 0);
                        }
                        if (found) Check("lan: an announced game is heard at its network address", true, heardNow.Addresses()[0].EndsWith(":28000"));
                        else Console.WriteLine("skip: lan broadcast (this computer's network drops broadcasts to itself)");
                    }
                }
                else Console.WriteLine("skip: lan broadcast (no private network on this computer)");
                Check("lan: loopback is not a game on the network", false, new LanDiscovery.Heard().Add(got.Count > 0 ? got[0].Key : IPAddress.Loopback, said, said.Length, 0));
            }
        }
    }
}
