using System;
using System.Collections.Generic;
using System.Net;
using System.Reflection;
using NavalAction.Client.Battle;
using NavalAction.Client.Battle.Bootstrap;
using UnityEngine;

namespace Promod.Client
{
    // The patched client's entry points (client/patcher):
    //
    //   ClientApplicationStateManager.Start()  -> Attach()
    //   LoginUUI.Start(), instead of the shard
    //   list and the Steam login                -> OnLoginScreen(loginUUI)
    //   BackendBattleAdapter.DoLeaveBattle()    -> LeaveBattle()
    //   BackendMonitorAdapter.KickMe(reason)    -> Kicked(reason)
    //
    // The copy plays Promod only and opens on the server browser; the standard
    // game is Steam's own install. The patcher takes the shard list and the
    // Steam login out of LoginUUI.Start, so the client never opens the game's
    // AMQP, XMPP or shard connections: a Promod server is HTTP for the lobby
    // and RakNet for the battle.
    public static class PromodClient
    {
        private static Driver driver;

        // The login scene has loaded, so the game's design data has too.
        internal static bool Ready { get; private set; }

        // The installer's choice or the settings window's; else the game's own language.
        internal static LanguageChoice Language { get; private set; }

        public static void Attach()
        {
            try
            {
                if (driver != null) return;
                Limits.CapJsonDefaults();  // before the game parses its backend's JSON
                Language = new LanguageChoice(System.IO.Path.Combine(Log.Folder, "language.txt"));
                Lang.Code = () => Language.Code(I2.Loc.LocalizationManager.CurrentLanguageCode, Ready);
                Log.Info("Promod client " + Version.Text + " attached");
                GameObject host = new GameObject("Promod");
                UnityEngine.Object.DontDestroyOnLoad(host);
                driver = host.AddComponent<Driver>();
            }
            catch (Exception exception) { Log.Error("Attach", exception); }
        }

        public static void OnLoginScreen(object loginUUI)
        {
            try
            {
                Ready = true;
                HideStockLogin(loginUUI);
                Attach();
                driver.OnMenu();
            }
            catch (Exception exception) { Log.Error("OnLoginScreen", exception); }
        }

        // true: the stock DoLeaveBattle, which tells a backend, does not run.
        // The game menu's Leave reaches here while that menu is the open
        // screen (InGameMenu.ProcessLeaveBattle switches back to the HUD only
        // afterwards); Rules.Leave decides.
        public static bool LeaveBattle()
        {
            try
            {
                ScreenManager screen = ScreenManager.Instance;
                bool fromGameMenu = screen != null && screen.CurrentState == ScreenManager.EState.INGAME_MENU;
                switch (Rules.Leave(driver != null, fromGameMenu))
                {
                    case Rules.LeaveAction.MenuOnly: BackToMenu(); break;
                    case Rules.LeaveAction.LeaveServer:
                        if (DemoPlayer.Active) { driver.LeaveBattle(null); break; }
                        Log.Info("left the battle from the game menu: leaving the server");
                        driver.LeaveServer();
                        break;
                    default: driver.LeaveBattle(null); break;
                }
            }
            catch (Exception exception) { Log.Error("LeaveBattle", exception); }
            return true;
        }

        // true: the stock KickMe, which asks a backend, does not run.
        public static bool Kicked(string reason)
        {
            try
            {
                Log.Info("kicked: " + reason);
                if (driver != null) driver.LeaveBattle(reason);
                else BackToMenu();
            }
            catch (Exception exception) { Log.Error("Kicked", exception); }
            return true;
        }

        // The stock login scene stays as the browser's backdrop; its panels go.
        private static void HideStockLogin(object loginUUI)
        {
            if (loginUUI == null) return;
            foreach (FieldInfo field in loginUUI.GetType().GetFields(BindingFlags.Instance | BindingFlags.Public))
            {
                if (field.FieldType == typeof(GameObject) && field.Name.EndsWith("Panel", StringComparison.Ordinal))
                {
                    Hide(field.GetValue(loginUUI) as GameObject);
                }
                else if (field.FieldType == typeof(GameObject[]) && field.Name.StartsWith("Shard", StringComparison.Ordinal))
                {
                    GameObject[] panels = field.GetValue(loginUUI) as GameObject[];
                    if (panels == null) continue;
                    foreach (GameObject panel in panels) Hide(panel);
                }
            }
        }

        private static void Hide(GameObject panel)
        {
            if (panel != null) panel.SetActive(false);
        }

        // FlagController.LoadDLCFlag's lookup (client patcher): a flag id of
        // Flags.NationalBase or more is that nation's national flag, one of
        // 1000 or more nation*1000 + id, so a captain flies any nation's
        // flag; a smaller one is the team's nation's, as the game reads it.
        public static FlagDataScriptableObject FindFlagData(int nationId, int id)
        {
            if (id >= Flags.NationalBase) return Flags.National(id - Flags.NationalBase);
            if (id / 1000 == BrowserRules.Portugal) return OwnFlags.Find(id);
            if (id >= 1000)
            {
                nationId = id / 1000;
                id %= 1000;
            }
            return FlagsData.FindFlagData(nationId, id);
        }

        // -- state changes ----------------------------------------------------

        // The state the game enters from a backend's PlayerState(Instance),
        // filled from the server's "battle" object instead.
        internal static bool EnterBattle(BattleTicket ticket)
        {
            ClientApplicationStateManager manager = ClientApplicationStateManager.Instance;
            if (manager == null) return false;
            // LobbySession.PendingBattle offers only valid tickets; checked again here.
            IPAddress host;
            if (ticket.Host == null || !IPAddress.TryParse(ticket.Host, out host) || ticket.Port < 1 || ticket.Port > 65535) return false;
            SetField(manager, HiddenMembers.PlayerName, ticket.Name);
            SetField(manager, HiddenMembers.Permissions, new List<string>());
            SetField(manager, HiddenMembers.IsAdmin, false);
            OpenWorldClient.Name = ticket.Name;
            OpenWorldClient.Ticket = string.Empty;
            ClientApplicationStateManager.BattleStateParams parameters = new ClientApplicationStateManager.BattleStateParams();
            parameters.InstanceId = ticket.InstanceId;
            parameters.CampaignId = ticket.CampaignId;
            parameters.Address = new IPEndPoint(host, ticket.Port);
            parameters.InstanceFullPath = "promod/" + ticket.Generation;
            // The name the battle join carries, with the seat's join token after
            // U+001F (battle_guard.h split_join_token); the name shown stays plain.
            parameters.PlayerGUID = BattleTicket.JoinName(ticket.Name, ticket.JoinToken);
            parameters.SceneName = ticket.Scene;
            parameters.IsOpenWorld = false;
            // PlayerCenteredCoordinates space is minus the world position.
            parameters.OpenWorldCenterX = -ticket.CentreX;
            parameters.OpenWorldCenterZ = -ticket.CentreZ;
            parameters.bTestMode = false;
            Log.Info("entering battle " + ticket.Host + ":" + ticket.Port + " " + ticket.Scene + " as " + ticket.Name);
            manager.ForceSetState(ClientApplicationStateManager.EClientState.Battle, parameters);
            return true;
        }

        internal static void LeaveServer()
        {
            try { if (driver != null) driver.LeaveServer(); }
            catch (Exception exception) { Log.Error("LeaveServer", exception); }
        }

        internal static void BackToMenu()
        {
            ClientApplicationStateManager manager = ClientApplicationStateManager.Instance;
            if (manager == null) return;
            ClientApplicationStateManager.NoneStateParams parameters = new ClientApplicationStateManager.NoneStateParams();
            manager.ForceSetState(ClientApplicationStateManager.EClientState.None, parameters);
        }

        // The game's "connection lost" window: is it up; and away with it.
        private static readonly FieldInfo ConnectionLost =
            typeof(BattleClient).GetField(HiddenMembers.Name(HiddenMembers.ConnectionLost), BindingFlags.Instance | BindingFlags.NonPublic);
        internal static bool ConnectionLostShown()
        {
            return ConnectionLost != null && BattleClient.Instance != null && (bool)ConnectionLost.GetValue(BattleClient.Instance);
        }
        internal static void HideConnectionLost() { ConnectionLost.SetValue(BattleClient.Instance, false); }

        internal static bool InBattle()
        {
            ClientApplicationStateManager manager = ClientApplicationStateManager.Instance;
            return manager != null && manager.CurrentState == ClientApplicationStateManager.EClientState.Battle;
        }

        private static void SetField(object target, string member, object value)
        {
            FieldInfo field = target.GetType().GetField(HiddenMembers.Name(member), BindingFlags.Instance | BindingFlags.NonPublic);
            if (field == null) Log.Info("state manager field not found: " + member);
            else field.SetValue(target, value);
        }
    }
}
