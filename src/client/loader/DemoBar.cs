using System;
using NavalAction.Client.Battle.Ship;
using UnityEngine;
using UnityEngine.UI;
using static Promod.Client.UiKit;

namespace Promod.Client
{
    // Over a demo as it plays: the time, whose view it is and the keys (H
    // hides it). At its end, the choice to watch it again or go back.
    internal sealed class DemoBar : MonoBehaviour
    {
        private Canvas canvas;
        private const float KeysFor = 12;   // seconds, after the start and each other view
        private GameObject bar, end, keys;
        private DemoCamera.View shown;
        private float since;
        private bool was, before, escape;
        private Text time, view;
        private bool hidden;

        internal Action Again, Back;
        // The end window is up: the mouse is its own (PromodPanel).
        internal static bool Asking { get; private set; }

        internal static DemoBar Create(Transform parent)
        {
            Canvas made = Screen(parent, "Promod Demo", 28500);
            DemoBar bar = made.gameObject.AddComponent<DemoBar>();
            bar.canvas = made;
            bar.Build();
            return bar;
        }

        private void Build()
        {
            RectTransform line = Node(transform, "Bar"); bar = line.gameObject;
            line.anchorMin = line.anchorMax = line.pivot = new Vector2(.5f, 1); line.sizeDelta = new Vector2(860, 0); line.anchoredPosition = new Vector2(0, -70);   // under the clock: the bottom is the ship's own panels
            line.gameObject.AddComponent<ContentSizeFitter>().verticalFit = ContentSizeFitter.FitMode.PreferredSize;
            Image back = line.gameObject.AddComponent<Image>(); back.color = new Color(Ink.r, Ink.g, Ink.b, .78f); back.raycastTarget = false;
            VBox(line, 2, 6);
            RectTransform top = Row(line, "Now", 22);
            time = Label(top, "", 16, Gold, 0); UiKit.Width(time.transform, 230);
            view = Label(top, "", 16, Color.white, 0); Flexible(view.transform, 1);
            Text list = Label(line, Lang.T("demos.keys"), 13, Muted, 20); list.alignment = TextAnchor.MiddleLeft; keys = list.gameObject;

            RectTransform veil = Node(transform, "End"); Stretch(veil); veil.gameObject.AddComponent<Image>().color = new Color(0, 0, 0, .45f); end = veil.gameObject;
            RectTransform box = Node(veil, "Box"); box.gameObject.AddComponent<Image>().color = Ink; VBox(box, 12, 20);
            box.anchorMin = box.anchorMax = box.pivot = new Vector2(.5f, .5f); box.sizeDelta = new Vector2(560, 140);
            Label(box, Lang.T("demos.over"), 22, Gold, 36);
            RectTransform buttons = Row(box, "Buttons", 38); buttons.GetComponent<HorizontalLayoutGroup>().spacing = 10;
            Flexible(ButtonAt(buttons, Lang.T("demos.watch_again"), delegate { Again(); }, Blue, 0).transform, 1);
            Flexible(ButtonAt(buttons, Lang.T("demos.back"), delegate { Back(); }, CardColour, 0).transform, 1);
            end.SetActive(false);
        }

        private void Update()
        {
            Fit(canvas);
            bool playing = DemoPlayer.Playing;
            Asking = playing && DemoPlayer.Ended;
            bool hud = playing && ScreenManager.Instance != null && ScreenManager.Instance.CurrentState == ScreenManager.EState.INGAME_HUD;
            // The game's own keys rest: 1 to 9 would change the shot on the recorder's
            // panel, Enter open the chat. Its menu, which Escape opens here, has them back.
            Rest(hud);
            if (Input.GetKeyDown(KeyCode.Escape)) escape = hud && before && !Asking;
            if (escape && hud && Input.GetKeyUp(KeyCode.Escape)) { escape = false; Rest(false); ScreenManager.Instance.GotoState(ScreenManager.EState.INGAME_MENU); }
            before = hud;
            if (playing && Input.GetKeyDown(KeyCode.H)) hidden = !hidden;
            UiKit.Show(canvas, hud);
            if (!playing) { was = false; return; }
            if (!was || shown != DemoCamera.Now) { was = true; shown = DemoCamera.Now; since = Time.unscaledTime; }
            if (end.activeSelf != Asking) { end.SetActive(Asking); PromodPanel.SyncBattleInput(); }
            if (bar.activeSelf == hidden) bar.SetActive(!hidden);
            if (hidden) return;
            bool list = Time.unscaledTime - since < KeysFor;
            if (keys.activeSelf != list) keys.SetActive(list);
            string now = Lang.T("demos.bar_time", Clock(DemoPlayer.Clock), Clock(DemoPlayer.LengthMs));
            if (time.text != now) time.text = now;
            string whose = Whose();
            if (view.text != whose) view.text = whose;
        }

        private void OnDestroy() { Asking = false; Rest(false); }

        private static void Rest(bool rest)
        {
            bool now;
            lock (cInput.LockingList) if (cInput.LockingList.TryGetValue("promodDemo", out now) ? now != rest : rest) cInput.LockingList["promodDemo"] = rest;
        }

        private static string Whose()
        {
            if (DemoCamera.Now == DemoCamera.View.Free) return Lang.T("demos.view_free");
            if (DemoCamera.Now == DemoCamera.View.Eyes) return Lang.T("demos.view_eyes", DemoPlayer.Player);
            ClientShipController ship = DemoCamera.Followed;
            return ship == null ? "" : Lang.T(DemoCamera.Ours(ship) ? "demos.view_own" : "demos.view_enemy", RichText.Plain(ship.GetPlayerName(), 40), RichText.Plain(ship.GetShipName(), 40));
        }

        internal static string Clock(double ms)
        {
            int seconds = (int)Math.Max(0, ms / 1000);
            return seconds / 60 + ":" + (seconds % 60).ToString("00");
        }
    }
}
