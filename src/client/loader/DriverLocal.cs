using System;
using System.Collections.Generic;
using Newtonsoft.Json.Linq;
using UnityEngine;

namespace Promod.Client
{
    // The Offline / LAN page's side in the driver: starts the server beside
    // the game, joins it as soon as it answers, and stops it.
    internal sealed partial class Driver
    {
        private const float LocalAsk = .5f, LocalWait = 90;   // the first start also unpacks the game data

        private readonly LocalServer local = new LocalServer();
        private readonly LocalGame.Choices localChoices = new LocalGame.Choices();
        private List<LocalGame.Arena> localArenas;
        private string localError, localRefused;   // localRefused: why the last request to it failed
        private float localNext, localUntil;

        private void PlayLocal()
        {
            localError = null;
            if (local.Running) { if (local.Ready) Join(local.Address, local.Password); return; }
            string name = Profile.CleanName(profile.Name);
            if (name.Length == 0) { OpenPage(BrowserPage.Captain); JoinFailed(Lang.T("browser.choose_a_nickname_in_the"), null); return; }
            int port = LocalGame.FreePort(LocalGame.PortFree);
            List<string> arenas = LocalGame.Chosen(LocalArenas(), localChoices.Map, localChoices.Set);
            if (port == 0 || arenas.Count == 0) localError = Lang.T("local.failed", port == 0 ? "UDP/TCP " + LocalGame.FirstPort : "maps");
            else
            {
                try
                {
                    local.Start(localChoices, name, port, arenas);
                    profile.Tls.Plain(Rules.ServerUrl(local.Address, DefaultPort));
                    localUntil = Time.realtimeSinceStartup + LocalWait; localNext = 0; localRefused = null;
                }
                catch (Exception exception)
                {
                    Log.Error("local server", exception);
                    localError = Lang.T("local.failed", exception.Message);
                }
            }
            Changed();
        }

        private void StopLocal()
        {
            if (token != null && serverAddress == local.Address) PromodClient.LeaveServer();
            local.Stop(); localError = null;
            Changed();
        }

        private List<LocalGame.Arena> LocalArenas()
        {
            if (localArenas != null) return localArenas;
            try { localArenas = LocalServer.Arenas(); }
            catch (Exception exception) { Log.Error("local server's maps", exception); localArenas = new List<LocalGame.Arena>(); }
            return localArenas;
        }

        // Every frame: has the started server answered, or ended by itself?
        private void LocalTick()
        {
            if (local.Address == null) return;
            if (!local.Running)
            {
                localError = Lang.T("local.failed", local.Reason ?? "NAPromod/local/server.log");
                Log.Info("the local server ended: " + (local.Reason ?? "no reason given"));
                local.Stop(); Changed();
                return;
            }
            if (local.Ready || Time.realtimeSinceStartup < localNext) return;
            if (Time.realtimeSinceStartup > localUntil)
            {
                localError = Lang.T("local.failed", "NAPromod/local/server.log");
                Log.Info("the local server did not answer in " + LocalWait + " s: " + (localRefused ?? "no reply to any request"));
                local.Stop(); Changed();
                return;
            }
            localNext = Time.realtimeSinceStartup + LocalAsk;
            string asked = local.Address;
            Http.Get(Http.ServerUrl(asked, DefaultPort) + "/promod/info", delegate(JObject body, string error, int status, float ms)
            {
                if (error != null) localRefused = error + " (HTTP " + status + ", " + ms.ToString("0") + " ms)";
                if (error != null || local.Address != asked || local.Ready) return;
                local.Ready = true;
                Changed();
                if (token == null) Join(asked, local.Password);
            });
        }

        private PromodBrowserView.LocalModel LocalPage()
        {
            return new PromodBrowserView.LocalModel
            {
                Installed = LocalServer.Installed, Starting = local.Address != null && !local.Ready, Running = local.Ready,
                Address = local.Shared, Error = localError,
            };
        }
    }
}
