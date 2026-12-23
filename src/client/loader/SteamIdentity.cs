using System;
using System.Text;
using Steamworks;
using UnityEngine;

namespace Promod.Client
{
    // The Steam ticket a server with verify_steam checks with Valve, taken
    // only for a server whose /promod/info says verifiedSteam (Driver.Join)
    // and cancelled soon after. The game starts Steam only from its own login
    // button, which Promod replaces, so this starts it. Without Steam a client
    // joins without a ticket, and only
    // servers that do not verify Steam take it.
    internal static class SteamIdentity
    {
        private static bool tried, running;

        internal sealed class Ticket
        {
            public string SteamId;
            public string Hex;
            public HAuthTicket Handle;
            public float ReadyAt;   // Steam registers a new ticket with Valve first
            public bool Cancelled;
        }

        internal static Ticket Take()
        {
            if (!tried)
            {
                tried = true;
                try { running = SteamAPI.Init(); }
                catch (Exception exception) { Log.Info("Steam unavailable: " + exception.Message); running = false; }
                Log.Info(running ? "Steam running" : "Steam not running: joining without a Steam ticket");
            }
            if (!running) return null;
            try
            {
                byte[] buffer = new byte[1024];
                uint size;
                HAuthTicket handle = SteamUser.GetAuthSessionTicket(buffer, buffer.Length, out size);
                CSteamID id = SteamUser.GetSteamID();
                if (handle == HAuthTicket.Invalid || size == 0 || size > buffer.Length || id.m_SteamID == 0) return null;
                StringBuilder hex = new StringBuilder((int)size * 2);
                for (int i = 0; i < size; i++) hex.Append(buffer[i].ToString("x2"));
                return new Ticket { SteamId = id.m_SteamID.ToString(), Hex = hex.ToString(), Handle = handle,
                                    ReadyAt = Time.unscaledTime + 1f };
            }
            catch (Exception exception)
            {
                Log.Info("Steam ticket failed: " + exception.Message);
                return null;
            }
        }

        internal static void Pump()
        {
            if (running) SteamAPI.RunCallbacks();
        }

        // After the server answered, or Rules.SteamTicketSeconds after the
        // join left: the ticket's work is done. Once per ticket.
        internal static void Cancel(Ticket ticket)
        {
            if (!running || ticket == null || ticket.Cancelled) return;
            ticket.Cancelled = true;
            try { SteamUser.CancelAuthTicket(ticket.Handle); }
            catch (Exception exception) { Log.Info("Steam ticket cancel failed: " + exception.Message); }
        }
    }
}
