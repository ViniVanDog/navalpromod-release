using System;
using System.Collections.Generic;
using System.Globalization;
using Newtonsoft.Json.Linq;
using UnityEngine;

namespace Promod.Client
{
    // One Promod session at a time: browse, join, follow the lobby, and hand
    // the client to the battle when the server says so.
    internal sealed partial class Driver : MonoBehaviour
    {
        public const int DefaultPort = 27960;

        internal sealed class ServerEntry
        {
            public string Address;          // host:port, as typed or listed
            public JObject Info;            // the server's own /promod/info
            public float Ping = -1;
            public string Error;
            public bool FromMaster;
            public bool FromLan;            // heard on this computer's network (DriverLan)
            public string Country;          // the master's word for where it is ("DE"), or null
            // The browser's row as last described, and what it was described from (DriverBrowser.Describe).
            public PromodBrowserView.Server Shown;
            public JObject ShownInfo; public float ShownPing; public string ShownError, ShownCountry, ShownLanguage;
            public bool ShownFavourite, ShownLan; public object ShownRelease;
        }

        private Profile profile;

        // The ✓: listed in the newest signed release (UpdateChecks.Official).
        private static bool Official(ServerEntry entry)
        {
            return entry != null && UpdateChecks.Official(Updater.Latest, entry.Address, entry.Info);
        }

        // Browser.
        private readonly Dictionary<string, ServerEntry> servers = new Dictionary<string, ServerEntry>();
        private string browserError = string.Empty;

        // Session (LobbySession: the HTTP side).
        private LobbySession session;
        private LandSender land;   // arena land the server asked for, from this game
        private string serverAddress { get { return session.Address; } }
        private string token { get { return session.Token; } }
        private string joinedName { get { return session.Name; } }
        private JObject state { get { return session.State; } }
        private string lobbyError { get { return session.Error; } set { session.Error = value; } }
        private bool joining;
        private bool standardRules;         // the joined server's ruleset is a shipped one, unmodified
        private string place;               // otherwise, where the loadouts changed there are kept (Profile.PlaceId)
        private JObject shownEquipment;     // the last equipment reply
        private string kickMessage;
        private PromodPanel panel;
        private PromodBattleChat chat;

        private void Awake()
        {
            profile = Profile.Load();
            SettingsWindow.Demos = profile;
            Http.Book = profile.Tls;
            panel = PromodPanel.Attach(gameObject);
            chat = PromodBattleChat.Attach(gameObject);
            chat.PlayerName = () => DemoPlayer.Active ? DemoPlayer.Player : joinedName ?? profile.Name;
            chat.Covered = () => showInBattle || panel.Covering;
            session = new LobbySession(
                delegate(string url, JObject body, string token, LobbySession.Answer answer)
                {
                    Http.Post(url, body, token, delegate(JObject reply, string error, int status, float ms) { answer(reply, error, status); });
                },
                delegate { return Time.unscaledTime; });
            land = new LandSender(
                delegate(string url, JObject body, string token, LobbySession.Answer answer)
                {
                    Http.Post(url, body, token, delegate(JObject reply, string error, int status, float ms) { answer(reply, error, status); });
                },
                delegate { return Time.unscaledTime; });
            session.Sending = delegate { panel.Status(true, string.Empty); };
            session.Failed = delegate(string error)
            {
                panel.Status(false, error);
                if (session.FailedAction == "fit") panel.FitFailed();   // a fit shown ahead of its answer goes back
            };
            session.EquipmentReplied = delegate(JObject reply, JObject asked)
            {
                // A change the player made (fit, perks) goes to their loadouts,
                // or to this server's, if it has its own rules.
                Learn(standardRules, place, shownEquipment, reply, asked);
                shownEquipment = reply;
                CheckItems(reply["equipment"] as JObject);
                panel.Reply(reply, false, null);
                string ship = reply.Value<string>("equipmentPreset");
                JObject waiting = session.WaitingFit(ship);   // a later click of the ship, not sent yet
                if (waiting != null) panel.FitAhead(ship, waiting);
                panel.Status(false, reply.Value<string>("error"));
            };
            session.DemoSeal = DemoRecorder.Seal;
            session.StateReplied = delegate(JObject reply)
            {
                DemoRecorder.Seals(reply["demoSeals"] as JObject);
                ItemScales.Apply(reply["itemScales"] as JObject);  // the server's item values, in the game's screens
                FollowBattle();
                panel.Reply(reply, false, lobbyError);
            };
            session.Ended = Disconnect;
        }

        // A fit or perks the server kept ("saved"), learnt into the loadouts and written a moment later.
        // Only what the player asked for: "asked" is the call this answers.
        private void Learn(bool standard, string at, JObject before, JObject reply, JObject asked)
        {
            if (reply["saved"] != null && (standard ? profile.Learn(before, reply, asked) : profile.LearnAt(at, before, reply, asked))) profile.SaveSoon(Time.unscaledTime);
        }

        // Any way out (Quit, the menu's Exit, closing the window) passes here.
        private void OnApplicationQuit() { if (profile != null) profile.Flush(); StopLan(); EndRecording(); QuitWatchdog.Arm(); }

        // The browser and the Captain page are built in the language of the
        // moment: Prepare builds them again (builtLanguage).
        private void LanguageChanged()
        {
            Log.Info("language: " + Lang.Current);
        }

        private void Update()
        {
            Http.Deliver();
            Ping.Deliver();
            // The game's language, read once a frame: on a switch in its options
            // the panel rebuilds (Lang.Changed) and so do the browser and Captain pages.
            if (Lang.Refresh()) LanguageChanged();
            if (!PromodClient.Ready) return;
            WatchLinks();
            ItemFixes.TryInstall();   // before any server's ItemScales, and before the browser's books
            Updater.Tick(profile.Masters);
            if (profile.Tls.TakeChanged() | Updater.MastersChanged) profile.Save();
            profile.SaveIfDue(Time.unscaledTime);   // loadout clicks, once a moment later (Profile.SaveSoon)
            Updater.MastersChanged = false;
            Arenas.Update();
            DemoRecorder.Tick();
            DemoPlayer.Tick();
            DemoTick();
            if (PromodClient.InBattle()) FrameStats.Tick(state != null ? state.Value<string>("mapId") : null);
            else if (CaptainShown) FrameStats.TickCaptain();   // the loadouts: so a stutter there comes with numbers too
            else FrameStats.Reset();
            SendPendingJoin();
            ExpireSteamTicket();
            session.Tick();
            if (session.LandWanted != null && Arenas.Ready(session.Url, session.ArenaSha, arenaBytes))
                land.Tick(session.Url, session.Token, Arenas.GameLand);
            LocalTick();
            LanTick();
            BrowserTick();
            // In a Promod battle Esc opens the Promod panel once the ship is
            // out of the fight (OnEscape); F8 opens it at any time.
            if (token != null && PromodClient.InBattle()) GameMenu.Hook(escape ?? (escape = OnEscape));
            else GameMenu.Unhook();
            if (Input.GetKeyDown(KeyCode.F8) && !SettingsWindow.TakesKeys && token != null && PromodClient.InBattle())
            {
                if (panel.Showing) panel.ToggleFromKey();
                else showInBattle = !showInBattle;
            }
        }

        // After every Update (the network's too) and before the window is drawn.
        private void LateUpdate()
        {
            if (token == null || state == null || !PromodClient.InBattle() || !PromodClient.ConnectionLostShown()
                || !Rules.RoundOver(state.Value<string>("phase"), session.PendingBattle() != null)) return;
            Log.Info("the last round's battle closed: on to the next");
            PromodClient.HideConnectionLost();
            LeaveBattle(null);
        }

        private Func<bool> escape;

        // GUIManager's final escape handler: true keeps the game menu shut.
        // While the captain's ship sails, the game's menu opens as usual.
        private bool OnEscape()
        {
            if (token == null || !PromodClient.InBattle()) return false;
            string phase = state != null ? state.Value<string>("phase") : null;
            if (Rules.Escape(true, phase, OwnSlotAlive(), GameMenu.OwnShipAfloat()) == Rules.EscapeTarget.GameMenu) return false;
            Log.Info("Esc: Promod panel (ship out of the fight or round over)");
            if (panel.Showing) panel.OpenFromEscape();
            else showInBattle = !showInBattle;
            return true;
        }

        // The server's "alive" for the captain's own slot; null: no slot.
        private bool? OwnSlotAlive()
        {
            if (state == null) return null;
            JToken own = state["ownSlot"];
            if (own == null || own.Type == JTokenType.Null || !(state["slots"] is JArray slots)) return null;
            foreach (JToken row in slots)
                if (row.Value<int>("slot") == own.Value<int>()) return row.Value<bool>("alive");
            return null;
        }

        // The panel's "Sair do servidor": the session ends, back to the browser.
        public void LeaveServer() { Disconnect(null); }

        // The login scene loaded: the browser, or the lobby of the server joined.
        public void OnMenu()
        {
            showInBattle = false;
            if (token == null && servers.Count == 0) Refresh();
        }

        // -- browser ----------------------------------------------------------

        private void Refresh()
        {
            browserError = string.Empty;
            foreach (string master in profile.Masters)
            {
                string masterUrl = Rules.MasterUrl(master);
                if (masterUrl == null) { browserError = Lang.T("browser.not_a_master_server_url", RichText.Plain(master, 100)); continue; }
                string url = masterUrl + "/v1/servers";
                Http.Get(url, delegate(JObject body, string error, int status, float ms)
                {
                    if (error != null) { browserError = "master " + masterUrl + ": " + error; return; }
                    int dropped;
                    // Only public servers, and a bounded number (Rules.MasterAddress).
                    foreach (Rules.Listing listing in Rules.MasterList(body["servers"] as JArray, out dropped))
                    {
                        // The listing's "official" is not used: see Official(entry).
                        Probe(listing.Address, true);
                        if (listing.Country != null && servers.ContainsKey(listing.Address)) servers[listing.Address].Country = listing.Country;
                    }
                    if (dropped > 0) Log.Info("master " + masterUrl + ": " + dropped + " listings left out (private, malformed or past " + Rules.MaxMasterServers + ")");
                });
            }
            foreach (string address in profile.Favourites) Probe(address, false);
            foreach (string address in profile.History) Probe(address, false);
            foreach (string address in lanHeard.Addresses()) Probe(address, false);
        }

        private void Probe(string address, bool fromMaster)
        {
            string url = Http.ServerUrl(address, DefaultPort);
            if (url == null) return;
            ServerEntry entry;
            if (!servers.TryGetValue(address, out entry)) servers[address] = entry = new ServerEntry { Address = address };
            entry.FromMaster |= fromMaster;
            bool listedOnly = entry.FromMaster && !Typed(address);
            if (listedOnly && Rules.IsName(url))
            {
                // A name only a master gave: asked nothing until it is known
                // to resolve to public addresses alone (Rules.ListedReachable).
                Ping.CheckPublic(url, delegate(float verdict)
                {
                    if (verdict > 0) { AskInfo(address, url, entry); return; }
                    entry.Error = Lang.T("browser.not_a_public_address");
                    entry.Info = null;
                    entry.Ping = -1;
                });
            }
            else AskInfo(address, url, entry);
            Ping.Measure(url, delegate(float ms) { if (entry.Error == null) entry.Ping = ms; }, listedOnly);
        }

        private void AskInfo(string address, string url, ServerEntry entry)
        {
            Http.Get(url + "/promod/info", delegate(JObject body, string error, int status, float ms)
            {
                if (error == null) profile.Tls.Learn(Rules.ServerUrl(address, DefaultPort), body["tlsPort"]);
                entry.Error = error;
                entry.Info = error == null ? ServerInfo.Clean(body) : null;
                if (error != null) entry.Ping = -1;
            });
        }

        // An address the player gave: a favourite or one joined before.
        private bool Typed(string address)
        {
            return profile.Favourites.Contains(address) || profile.History.Contains(address);
        }

        private static bool Compatible(JObject info)
        {
            return Version.Incompatible(info, GameFiles.Build) == null;
        }

        // -- joining ------------------------------------------------------------

        // A join waiting for its Steam ticket to reach Valve.
        private JObject pendingJoin;
        private string pendingUrl, pendingAddress;
        private SteamIdentity.Ticket pendingTicket;
        private long pendingArenaBytes;
        // A Steam ticket sent with a join: cancelled when the server answers,
        // or Rules.SteamTicketSeconds after it left, whichever comes first.
        private SteamIdentity.Ticket liveTicket;
        private double liveTicketSent;
        private long arenaBytes;   // the joined server's advertised arena pack size

        private void Join(string address, string password)
        {
            string url = Http.ServerUrl(address, DefaultPort);
            string name = Profile.CleanName(profile.Name);
            if (joining) return;
            if (DemoPlayer.Active) LeaveBattle(null);   // a server link clicked while a demo plays
            kickMessage = null;
            Changed();
            if (url == null) { JoinFailed(Lang.T("browser.not_a_server_address", RichText.Plain(address, 100)), null); return; }
            if (name.Length == 0) { OpenPage(BrowserPage.Captain); JoinFailed(Lang.T("browser.choose_a_nickname_in_the"), null); return; }
            joining = true;
            browserError = Lang.T("browser.joining", RichText.Plain(address, 100));
            // The server's own /promod/info, read now, says whether it checks
            // Steam: only then does a Steam ticket go with the join.
            Http.Get(url + "/promod/info", delegate(JObject body, string error, int status, float ms)
            {
                JObject info = error == null ? ServerInfo.Clean(body) : null;
                if (error == null) profile.Tls.Learn(Rules.ServerUrl(address, DefaultPort), body["tlsPort"]);
                ServerEntry entry;
                if (info != null && servers.TryGetValue(address, out entry)) entry.Info = info;
                StartJoin(url, address, name, password, info);
            });
        }

        private void StartJoin(string url, string address, string name, string password, JObject info)
        {
            // The server gets its own key, never the profile's (Rules.ServerKey).
            string key = Rules.JoinKey(profile.Key, address, DefaultPort);
            if (key == null) { joining = false; JoinFailed(Lang.T("browser.not_a_server_address", RichText.Plain(address, 100)), null); return; }
            standardRules = ServerInfo.Standard(info);
            place = standardRules ? null : Profile.PlaceId(address, DefaultPort, address == local.Address);
            long advertised = info != null ? info.Value<long?>("arenaPackBytes") ?? 0 : 0;
            SteamIdentity.Ticket ticket = Rules.WantsSteamTicket(info) ? SteamIdentity.Take() : null;
            JObject body = LobbySession.JoinBody(name, profile.Flag, key, profile.Loadouts(place), password,
                ticket != null ? ticket.SteamId : null, ticket != null ? ticket.Hex : null, GameFiles.Build);
            if (ticket != null)
            {
                pendingJoin = body; pendingUrl = url; pendingAddress = address; pendingTicket = ticket; pendingArenaBytes = advertised;
                return;   // sent from Update once Steam has registered the ticket
            }
            SendJoin(url, address, body, null, advertised);
        }

        private void SendPendingJoin()
        {
            SteamIdentity.Pump();
            if (pendingJoin == null || Time.unscaledTime < pendingTicket.ReadyAt) return;
            JObject body = pendingJoin;
            pendingJoin = null;
            SendJoin(pendingUrl, pendingAddress, body, pendingTicket, pendingArenaBytes);
        }

        private void ExpireSteamTicket()
        {
            if (liveTicket == null || !Rules.TicketExpired(liveTicketSent, Time.unscaledTime)) return;
            SteamIdentity.Cancel(liveTicket);
            liveTicket = null;
        }

        private void SendJoin(string url, string address, JObject body, SteamIdentity.Ticket ticket, long advertised)
        {
            if (ticket != null)
            {
                liveTicket = ticket;
                liveTicketSent = Time.unscaledTime;
            }
            session.Join(url, address, body, delegate(string error)
            {
                joining = false;
                SteamIdentity.Cancel(ticket);
                if (ReferenceEquals(liveTicket, ticket)) liveTicket = null;
                if (error != null) { JoinFailed(error, session.RefusalCode); return; }
                arenaBytes = advertised;
                shownEquipment = null;
                panel.KeepsLoadouts = standardRules;
                Arenas.Ready(session.Url, session.ArenaSha, arenaBytes);  // fetch it while the draft runs
                land.Begin(session.Token, session.LandWanted);
                browserError = string.Empty;
                if (address != local.Address) profile.Remember(address);   // it is gone with the game
                if (panel.Begin(Send)) Log.Info("native lobby open");
                else Log.Info("plain lobby: the port interface is not exported to " + Ui.Folder);
                Log.Info("joined " + address + " as " + joinedName);
                Action<string, string> done = joinDone;
                joinDone = null;
                if (done != null) done(null, null);
            });
        }

        // Once per session, in the log: whether the fitting screen's items are
        // the server's (PromodPanelView.Fitted shows the server's names if not).
        private bool itemsChecked;

        private void CheckItems(JObject equipment)
        {
            JArray slots = equipment != null ? equipment["slots"] as JArray : null;
            if (itemsChecked || slots == null || ItemTemplateDB.Instance == null) return;
            itemsChecked = true;
            var seen = new HashSet<int>();
            var wrong = new List<string>();
            foreach (JToken slot in slots)
                foreach (JToken choice in slot["choices"] as JArray ?? new JArray())
                {
                    int id = choice.Value<int>("id");
                    string name = choice.Value<string>("name");
                    if (id == 0 || !seen.Add(id)) continue;
                    ItemTemplate item = ItemTemplateDB.Instance.GetItemTemplate(id);
                    string ours = item != null ? item.Name : null;
                    if (!ItemRules.Same(ours, name)) wrong.Add(id + " \"" + ours + "\" is \"" + name + "\"");
                }
            if (wrong.Count == 0) Log.Info("item list matches the server: " + seen.Count + " items");
            else Log.Info("item list differs from the server: " + wrong.Count + " of " + seen.Count + " items: "
                + string.Join("; ", wrong.GetRange(0, Math.Min(5, wrong.Count)).ToArray()));
        }

        // A join that did not happen: the browser's line, and the server
        // link's dialog when the join came from it (DriverLink).
        private void JoinFailed(string error, string code)
        {
            browserError = error;
            Changed();
            Action<string, string> done = joinDone;
            joinDone = null;
            if (done != null) done(error, code);
        }

        private void Disconnect(string why)
        {
            itemsChecked = false;
            Log.Info("left " + serverAddress + (why != null ? ": " + why : string.Empty));
            // A fit made just before leaving is still learnt, from its own answer, against
            // this server's last reply (not the next server's: a copy of both here).
            JObject before = shownEquipment;
            bool standard = standardRules;
            string at = place;
            shownEquipment = null;
            session.End(delegate(JObject reply, JObject asked)
            {
                Learn(standard, at, before, reply, asked);
                before = reply;
            });
            panel.End();
            ItemScales.Restore();
            browserError = why ?? string.Empty;
            if (PromodClient.InBattle()) PromodClient.BackToMenu();
            Refresh();
        }

        // -- the lobby ------------------------------------------------------

        private void Act(string action, JObject extra = null) { session.Act(action, extra); }

        // An action from either lobby; the next free moment if a call is out.
        private void Send(JObject data) { session.Send(data); }

        // The server hands a seat in the battle over with a "battle" object;
        // each hand-off has a new seq, so a battle left is never re-entered.
        private void FollowBattle()
        {
            JObject battle = session.PendingBattle();
            if (battle == null || PromodClient.InBattle()) return;
            if (!Arenas.Ready(session.Url, session.ArenaSha, arenaBytes))
            {
                if (Arenas.Failure != null) lobbyError = Arenas.Failure;
                return;   // the next poll asks again
            }
            if (Arenas.WrongLand(state != null ? state.Value<string>("mapId") : null))
            {
                lobbyError = Lang.T("connection.arena_land_differs");
                return;
            }
            BattleTicket ticket = session.Enter(battle);
            if (!PromodClient.EnterBattle(ticket)) { lobbyError = Lang.T("browser.the_game_is_not_ready"); return; }
            Record(ticket);
        }

        // Leave, the end of a round, a lost connection or a kick.
        public void LeaveBattle(string reason)
        {
            kickMessage = Limits.Cut(reason, Limits.MaxMessage);
            EndRecording();
            if (token != null) session.Left();
            DemoPlayer.Stop();
            watched = null;
            PromodClient.BackToMenu();
        }
    }
}
