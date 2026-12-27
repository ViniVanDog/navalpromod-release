using System;
using System.Collections.Generic;
using Newtonsoft.Json.Linq;
using UnityEngine;
using NavalAction.Client.Battle;
using NavalAction.Client.Battle.CameraShipSystem;
using NavalAction.Client.Battle.Ship;

namespace Promod.Client
{
    // Host of the native-looking lobby (PromodPanelView) while a server is
    // joined. The Driver owns the session and the HTTP calls; this hands the
    // replies to the view, sends its actions back, and owns the mouse and the
    // camera while the panel is open in battle (F8, or Esc once the ship is
    // out of the fight; see GameMenu).
    public sealed class PromodPanel : MonoBehaviour
    {
        private static PromodPanel instance;
        private ScreenManager capturedScreen;
        private CameraManager capturedCamera;
        private bool savedInput, savedCursor, savedFreeze, savedSoftFreeze, savedCameraMoves;
        private PromodPanelView view;
        private Action<JObject> send;
        private int openedFrame = -1;
        // The last replies, handed to a rebuilt view (a language switch).
        private JObject lastState, lastEquipment;
        private bool lastActing;
        private string lastError;

        internal static PromodPanel Attach(GameObject host)
        {
            return host.AddComponent<PromodPanel>();
        }

        internal bool KeepsLoadouts = true;   // what the player changes here goes to their own loadouts
        internal bool Showing { get { return view != null; } }
        internal bool Covering { get { return view != null && view.CapturesBattleInput; } }

        // Open over a battle or in the lobby (the settings window lies on it).
        internal static bool Open { get { return instance != null && instance.view != null && instance.view.Visible; } }

        private void Awake()
        {
            instance = this;
            Lang.Changed += Rebuild;
        }

        // A server joined: its lobby; false if it can't be built (then the plain one).
        internal bool Begin(Action<JObject> request)
        {
            End();
            send = request;
            try { view = PromodPanelView.Create(transform, Send); }
            catch (Exception exception)
            {
                Log.Error("native lobby", exception);
                view = null;
            }
            return view != null;
        }

        internal void End()
        {
            if (view != null) Destroy(view.gameObject);
            view = null;
            send = null;
            lastState = lastEquipment = null;
            lastError = null;
            BattleTitle(null);
            ReleaseBattleInput();
        }

        internal void Reply(JObject reply, bool acting, string error)
        {
            if (view == null || reply == null) return;
            if (reply["equipment"] != null) { lastEquipment = reply; view.Equipment(reply, KeepsLoadouts); }
            else if (reply["rates"] != null)
            {
                lastState = reply; lastActing = acting; lastError = error;
                view.Apply(reply, acting, error);
            }
        }

        // The fit the view showed ahead of the server's answer failed: what the server last said comes back.
        internal void FitFailed() { if (view != null) view.FitFailed(); }

        // A fit of this ship waits to go after the answer just shown: its values stay shown.
        internal void FitAhead(string ship, JObject values) { if (view != null) view.FitAhead(ship, values); }

        internal void Status(bool acting, string error)
        {
            lastActing = acting; lastError = error;
            if (view != null) view.Status(acting, error);
        }

        // A server link waiting (null: none): the row that leaves for it or drops it.
        internal void Link(string address, Action leave, Action ignore)
        {
            if (view != null) view.Link(address, leave, ignore);
        }

        // The game's language changed: the view's texts are set as it is
        // built, so it is built again and given the last replies; it stays
        // open or folded as it was.
        private void Rebuild()
        {
            if (view == null || send == null) return;
            bool shown = view.Visible;
            Destroy(view.gameObject);
            view = null;
            try
            {
                view = PromodPanelView.Create(transform, Send);
                if (lastState != null) view.Apply(lastState, lastActing, lastError);
                if (lastEquipment != null) view.Equipment(lastEquipment, KeepsLoadouts);
                if (view.Visible != shown) view.Toggle();
            }
            catch (Exception exception) { Log.Error("native lobby, new language", exception); }
        }

        private void Send(JObject data)
        {
            if (send != null) send(data);
        }

        private void Update()
        {
            if (view == null) { CaptureBattleInput(); return; }
            // Esc closes it in battle, on release like the game's own check,
            // and not in the frame Esc opened it.
            if (view.Visible && PromodClient.InBattle() && Input.GetKeyUp(KeyCode.Escape) && !SettingsWindow.TakesKeys
                && Time.frameCount != openedFrame) view.Toggle();
            CaptureBattleInput();
        }

        // After the game's own Update, which sets each ship's name again every frame.
        private void LateUpdate() { HideNames(view != null && view.CapturesBattleInput); }

        // The game writes the ships' names with its old interface (OnGUI), over everything else: not while the panel is up.
        private bool namesHidden;
        private void HideNames(bool hidden)
        {
            if (!hidden && !namesHidden) return;
            namesHidden = hidden;   // while it is up, every frame: a ship may have come since
            ClientEntityManager entities = BattleClient.Instance == null ? null : BattleClient.Instance.GetClientEntityManager();
            if (entities == null || !entities.TheClientShipsManager) return;
            Dictionary<int, BaseEntity>.Enumerator ships = entities.TheClientShipsManager.EntitiesEnumerator;
            while (ships.MoveNext())
            {
                ClientShipController ship = ships.Current.Value as ClientShipController;
                if (ship != null && ship.shipScreenInfo != null) ship.shipScreenInfo.SetCulling(hidden);
            }
        }

        internal void ToggleFromKey()
        {
            if (view == null) return;
            view.Toggle();
            if (view.Visible) openedFrame = Time.frameCount;
        }

        // Esc in battle once the ship is out of the fight, from the HUD
        // (GameMenu): open the panel; the game's menu stays shut.
        internal void OpenFromEscape()
        {
            if (view == null || view.Visible) return;
            view.Toggle(); openedFrame = Time.frameCount;
        }

        // Called before either native battle HUD's Update (client patcher).
        // While the panel owns input, the HUD must not lock the cursor or
        // unfreeze the camera.
        public static bool HandleBattlePanelInput()
        {
            return instance != null && instance.CaptureBattleInput();
        }

        internal static void SyncBattleInput() { HandleBattlePanelInput(); }

        private bool CaptureBattleInput()
        {
            ScreenManager screen = ScreenManager.Instance;
            bool wanted = (view != null && view.CapturesBattleInput || DemoBar.Asking)
                && screen != null && screen.CurrentState == ScreenManager.EState.INGAME_HUD;
            if (!wanted || capturedScreen != null && capturedScreen != screen) ReleaseBattleInput();
            if (!wanted) return false;
            if (capturedScreen == null)
            {
                capturedScreen = screen;
                savedInput = screen.LockInput; savedCursor = screen.LockCursor;
                capturedCamera = CameraManager.Instance;
                if (capturedCamera != null)
                {
                    savedFreeze = capturedCamera.FreezeCamera;
                    savedSoftFreeze = capturedCamera.FreezeCameraSoftMode;
                    savedCameraMoves = capturedCamera.FreezeCameraAllowCameraMovesOnly;
                }
            }
            screen.LockInput = true;
            if (screen.LockCursor) screen.LockCursor = false;
            if (capturedCamera != null) capturedCamera.SetFreezeCamera(true, false, false);
            return true;
        }

        private void ReleaseBattleInput()
        {
            if (capturedScreen != null)
            {
                capturedScreen.LockInput = savedInput;
                if (capturedScreen == ScreenManager.Instance
                    && capturedScreen.CurrentState == ScreenManager.EState.INGAME_HUD)
                    capturedScreen.LockCursor = savedCursor;
            }
            if (capturedCamera != null && capturedCamera == CameraManager.Instance)
                capturedCamera.SetFreezeCamera(savedFreeze, savedSoftFreeze, savedCameraMoves);
            capturedScreen = null; capturedCamera = null;
        }

        private void OnDisable() { ReleaseBattleInput(); }
        private void OnDestroy()
        {
            Lang.Changed -= Rebuild;
            ReleaseBattleInput();
            if (instance == this) instance = null;
        }

        // The native timer panel names the battle "Patrulha solo"
        // (Battle/TimerPanel/SoloPatrol); it reads "<map> - F8" instead while
        // a Promod battle runs, and the game's own text comes back after.
        private static readonly string[] TitleTerms = { "Battle/TimerPanel/SoloPatrol", "Battle/TimerPanel/Patrol" };
        private static Dictionary<string, string[]> savedTitles;
        private static string shownTitle;

        internal static void BattleTitle(string text)
        {
            if (text == shownTitle) return;
            foreach (I2.Loc.LanguageSource source in I2.Loc.LocalizationManager.Sources)
            {
                if (source == null) continue;
                foreach (string key in TitleTerms)
                {
                    I2.Loc.TermData term = source.GetTermData(key);
                    if (term == null) continue;
                    if (savedTitles == null) savedTitles = new Dictionary<string, string[]>();
                    string saved = source.GetHashCode() + "|" + key;
                    if (!savedTitles.ContainsKey(saved)) savedTitles[saved] = (string[])term.Languages.Clone();
                    for (int language = 0; language < term.Languages.Length; language++)
                        term.Languages[language] = text ?? savedTitles[saved][language];
                }
            }
            shownTitle = text;
        }
    }
}
