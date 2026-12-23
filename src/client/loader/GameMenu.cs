using System;
using NavalAction.Client.App;
using NavalAction.Client.Battle;
using NavalAction.Client.Battle.Ship;
using NavalAction.Common.Data.Ship;
using UnityEngine;

namespace Promod.Client
{
    // The game's own battle menu (InGameMenu) and the Promod panel. While the
    // captain's ship sails, Esc opens the game's menu as usual; once it is
    // sunk or struck, or the round is over, Esc opens the Promod panel
    // instead (a final escape handler with GUIManager, which the battle HUD
    // asks before it opens its menu). F8 opens the panel at any time. The
    // panel offers the menu's actions too, next to the server's.
    internal static class GameMenu
    {
        private static GUIManager hooked;
        private static Func<bool> handler;

        // Called every frame while a Promod battle runs. GUIManager clears
        // its escape handlers on every scene change (OnSceneChanged), so the
        // handler is put back each time instead of trusting it is still there.
        internal static void Hook(Func<bool> onEscape)
        {
            GUIManager gui = GUIManager.Instance;
            if (gui == null) return;
            if (hooked != gui || handler != onEscape) Unhook();
            gui.RemoveFinalEscapeHanlder(onEscape);
            gui.AddFinalEscapeHandler(onEscape);
            hooked = gui; handler = onEscape;
        }

        internal static void Unhook()
        {
            if (hooked != null && handler != null) hooked.RemoveFinalEscapeHanlder(handler);
            hooked = null; handler = null;
        }

        private static ClientShipController OwnShip()
        {
            IngameHUDProvider hud = IngameHUDProvider.Instance;
            return hud != null ? hud.ClientShip : null;
        }

        // The rule the game menu greys its Leave button by
        // (IngameMenuStateHandler.Update): no ship, a sunk ship, or the
        // battle allows it.
        internal static bool CanLeave()
        {
            BattleClient battle = BattleClient.Instance;
            if (battle == null || !PromodClient.InBattle()) return false;
            ClientShipController ship = OwnShip();
            if (ship == null || ship.GetShipStatus() == ShipStatus.DEATH) return true;
            var info = battle.GetClientBattleInformationManager();
            var ships = battle.GetClientShipsManager();
            if (info == null || ships == null) return false;
            float left, max;
            return info.GetLeaveByOtherReasonAllowed() && ships.GetLeaveByActivityAllowed(out left, out max)
                || info.GetLeaveByCompetitionAllowed();
        }

        // The captain's own ship is in the fight: loaded, afloat, not struck.
        internal static bool OwnShipAfloat()
        {
            ClientShipController ship = OwnShip();
            if (ship == null || !ship.GetLiveStatus()) return false;
            ShipStatus status = ship.GetShipStatus();
            return status == ShipStatus.ALIVE || status == ShipStatus.FLOODING;
        }

        internal static bool CanSurrender()
        {
            ClientShipController ship = OwnShip();
            return PromodClient.InBattle() && ship != null && ship.GetShipStatus() != ShipStatus.DEATH;
        }

        internal static void Surrender()
        {
            ClientShipController ship = OwnShip();
            if (CanSurrender()) ship.StartSurrender();
        }

        // InGameMenu.ProcessLeaveBattle without the fleet commands (a Promod
        // captain has no fleet): ends in DoLeaveBattle, which the patcher
        // routes to the Driver (back to the lobby, still on the server).
        internal static void LeaveBattle()
        {
            if (!CanLeave()) return;
            BattleClient.Instance.LeaveBattle(false);
            PlayerInformation.TimeSinceStartupToLeaveBattleSafely = -1f;
        }

        // Whether Options can open: the settings window has no button for it
        // otherwise.
        internal static bool HasOptions()
        {
            InGameMenu menu = Menu();
            return ScreenManager.Instance != null && menu != null && menu.btnOptions != null;
        }

        // The options window belongs to the game menu's prefab: open the menu
        // and press its Options button. Closing the options returns to it.
        internal static bool Options()
        {
            ScreenManager screen = ScreenManager.Instance;
            InGameMenu menu = Menu();
            if (screen == null || menu == null || menu.btnOptions == null) return false;
            screen.GotoState(ScreenManager.EState.INGAME_MENU);
            menu.btnOptions.onClick.Invoke();
            return true;
        }

        internal static void Quit() { ApplicationManager.Exit(); }

        private static InGameMenu Menu()
        {
            if (InGameMenu.Instance != null) return InGameMenu.Instance;
            foreach (InGameMenu menu in Resources.FindObjectsOfTypeAll<InGameMenu>())
                if (menu.gameObject.scene.IsValid()) return menu;
            return null;
        }
    }
}
