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
        private bool localLoaded;
        private string localError, localRefused;   // localRefused: why the last request to it failed
        private float localNext, localUntil;

        // The page's settings as last changed, and what the server made of them.
        private const float CheckAfter = .6f;   // seconds without a change
        private string checkFor, checkSeen, checkMade;
        private float checkAt;
        private LocalGame.Outcome checkHeard, localOutcome;   // checkHeard: from another thread

        private void CheckTick()
        {
            LocalGame.Outcome heard = System.Threading.Interlocked.Exchange(ref checkHeard, null);
            if (heard != null && checkMade == checkFor) { localOutcome = heard; Changed(); }
            if (page != BrowserPage.Local || token != null || local.Address != null || browser == null) return;
            // Written out only after a change: this runs every frame.
            if (browser.LocalTouched)
            {
                browser.LocalTouched = false;
                string changed = LocalServer.Installed ? localChoices.Save() : checkSeen;
                if (changed != checkSeen) { checkSeen = changed; checkAt = Time.realtimeSinceStartup + CheckAfter; }
            }
            string now = checkSeen;
            if (now == null || now == checkFor || Time.realtimeSinceStartup < checkAt) return;
            checkFor = checkMade = now; localOutcome = null;
            try { local.Check(localChoices, answer => { if (checkMade == now) System.Threading.Interlocked.Exchange(ref checkHeard, answer); }); }
            catch (Exception exception) { Log.Error("checking the Offline / LAN settings", exception); }
            Changed();
        }

        private void PlayLocal()
        {
            localError = null;
            if (local.Running) { if (local.Ready) Join(local.Address, local.Password); return; }
            string name = Profile.CleanName(profile.Name);
            if (name.Length == 0) { OpenPage(BrowserPage.Captain); JoinFailed(Lang.T("browser.choose_a_nickname_in_the"), null); return; }
            LocalServer.Save(localChoices);
            JToken wanted = LocalRules.At(localChoices.Rules, LocalRules.Server, "port");
            int port = wanted == null ? LocalGame.FreePort(LocalGame.PortFree) : LocalGame.TypedPort((int)wanted, LocalGame.PortFree);
            List<LocalGame.Arena> arenas = LocalGame.Chosen(LocalArenas(), localChoices.Map, localChoices.Set);
            if (port == 0 || arenas.Count == 0) localError = Lang.T("local.failed", port == 0 ? PortsNeeded(wanted == null ? LocalGame.FirstPort : (int)wanted) : "maps");
            else
            {
                try
                {
                    local.Start(localChoices, name, port, arenas);
                    if (localOutcome == null) checkFor = null;   // Start ended a check under way: it is made again after Stop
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

        private static string PortsNeeded(int port) { return "UDP/TCP " + port + ", " + (port + LocalGame.AdminOffset); }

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
            CheckTick();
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
                Address = local.Shared, Error = localError, Outcome = checkFor == checkSeen ? localOutcome : null,
            };
        }
    }
}
