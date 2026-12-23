using System;
using System.Collections.Generic;
using System.Globalization;
using System.Net;
using UnityEngine;

namespace Promod.Client
{
    // Games on this computer's network in the server list (LanDiscovery):
    // heard on the main thread twice a second, asked for their info as any
    // server, and gone once no longer heard. The local server this game runs
    // is announced while it answers.
    internal sealed partial class Driver
    {
        private const float LanEvery = .5f;

        private LanDiscovery.Listener lanListener;
        private readonly LanDiscovery.Heard lanHeard = new LanDiscovery.Heard();
        private LanDiscovery.Announcer lanAnnouncer;
        private bool lanTried;
        private float lanNext;

        private void LanTick()
        {
            if (!lanTried)
            {
                lanTried = true;
                try { lanListener = new LanDiscovery.Listener(); }
                catch (Exception exception) { Log.Info("games on the network are not listed: " + exception.Message); }  // port taken, or no sockets
            }
            AnnounceLocal();
            if (lanListener == null || Time.realtimeSinceStartup < lanNext) return;
            lanNext = Time.realtimeSinceStartup + LanEvery;
            double now = Time.realtimeSinceStartup;
            foreach (KeyValuePair<IPAddress, byte[]> packet in lanListener.Take())
                if (lanHeard.Add(packet.Key, packet.Value, packet.Value.Length, now))
                {
                    List<string> listed = lanHeard.Addresses();
                    string address = listed[listed.Count - 1];
                    ServerEntry entry;
                    if (!servers.TryGetValue(address, out entry)) servers[address] = entry = new ServerEntry { Address = address };
                    entry.FromLan = true;
                    Probe(address, false);
                    Changed();
                }
            foreach (string gone in lanHeard.Expire(now))
            {
                ServerEntry entry;
                if (!servers.TryGetValue(gone, out entry)) continue;
                entry.FromLan = false;
                if (!entry.FromMaster && !Typed(gone)) servers.Remove(gone);
                Changed();
            }
        }

        // While this game's local server answers, the network hears of it.
        private void AnnounceLocal()
        {
            bool up = local.Ready && local.Address != null;
            if (up && lanAnnouncer == null)
            {
                int port;
                string text = local.Address.Substring(local.Address.LastIndexOf(':') + 1);
                if (int.TryParse(text, NumberStyles.None, CultureInfo.InvariantCulture, out port))
                    lanAnnouncer = new LanDiscovery.Announcer(Version.Protocol, port);
            }
            else if (!up && lanAnnouncer != null)
            {
                lanAnnouncer.Dispose();
                lanAnnouncer = null;
            }
        }

        private void StopLan()
        {
            if (lanAnnouncer != null) lanAnnouncer.Dispose();
            if (lanListener != null) lanListener.Dispose();
            lanAnnouncer = null; lanListener = null;
        }
    }
}
