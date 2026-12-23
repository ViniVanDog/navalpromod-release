using System;
using System.Collections.Generic;
using UnityEngine;
using UnityEngine.UI;
using static Promod.Client.UiKit;

namespace Promod.Client
{
    // The Offline / LAN page: a battle against bots on this computer alone,
    // or one that others on the same network can join.
    internal sealed partial class PromodBrowserView
    {
        internal sealed class LocalModel
        {
            public bool Installed, Starting, Running;
            public string Address, Error;   // Address: where friends on the network join; null with no network
        }

        internal Action PlayLocal, StopLocal, CopyLocal;
        internal LocalGame.Choices Local;
        internal Func<List<LocalGame.Arena>> LocalArenas;

        private static readonly string[] SetTexts = { "local.any", "common.line", "common.frigates", "common.coastal" };
        private readonly List<Action> localMarks = new List<Action>();
        private readonly List<Selectable> localControls = new List<Selectable>();
        private RectTransform localBox, localPassword, localBots;
        private Button localPlay, localStop, localCopy;
        private Text localHint, localStatus;
        private InputField localSecret;
        private bool localBuilt;

        private void BuildLocal(Transform page) { localBox = Box(page, "Local", 8); Stretch(localBox); }

        // When first opened: by then the driver has given the choices and the maps.
        private void FillLocal()
        {
            if (localBuilt) return;
            localBuilt = true;
            VerticalLayoutGroup group = localBox.GetComponent<VerticalLayoutGroup>();
            group.spacing = 12; group.padding = new RectOffset(24, 24, 18, 18);
            Label(localBox, Lang.T("local.title"), 20, Gold, 30);
            localHint = Label(localBox, Lang.T("local.lan_hint"), 14, Muted, 24);
            Label(localBox, Lang.T("local.frames_hint"), 14, Warning, 24);
            RectTransform row = LocalLine("local.set");
            for (int i = 0; i < LocalGame.Sets.Length; i++)
            {
                string set = LocalGame.Sets[i];
                LocalPick(row, Lang.T(SetTexts[i]), () => Local.Set == set, delegate { Local.Set = set; });
            }
            row = LocalLine("local.map");
            List<string> names = LocalGame.MapNames(LocalArenas());
            var texts = new List<string> { Lang.T("local.any") }; texts.AddRange(names);
            Dropdown maps = Choice(row, "Map", "", delegate(int chosen) { Local.Map = chosen == 0 ? LocalGame.AnyMap : names[chosen - 1]; ShowLocal(); });
            Flexible(maps.transform, 1); localControls.Add(maps);
            Fill(maps, texts, Local.Map == LocalGame.AnyMap ? 0 : names.IndexOf(Local.Map) + 1);
            localBots = row = LocalLine("local.bots");
            LocalPick(row, Lang.T("settings.on"), () => Local.Bots, delegate { Local.Bots = true; });
            LocalPick(row, Lang.T("settings.off"), () => !Local.Bots, delegate { Local.Bots = false; });
            localPassword = row = LocalLine("local.password");
            localSecret = Field(row, Lang.T("local.password_hint"), LocalGame.PasswordLength, false, null);
            localSecret.text = Local.Password; Flexible(localSecret.transform, 1); localControls.Add(localSecret);
            localSecret.onValueChanged.AddListener(delegate(string typed) { Local.Password = typed; });
            row = Row(localBox, "Buttons", 40); row.GetComponent<HorizontalLayoutGroup>().spacing = 10;
            localPlay = ButtonAt(row, "", delegate { PlayLocal(); }, Blue, 0); UiKit.Width(localPlay.transform, 320);
            localStop = ButtonAt(row, Lang.T("local.stop"), delegate { StopLocal(); }, CardColour * 2, 0); UiKit.Width(localStop.transform, 220);
            localCopy = ButtonAt(row, Lang.T("local.copy"), delegate { CopyLocal(); }, CardColour * 2, 0); UiKit.Width(localCopy.transform, 260);
            localStatus = Label(localBox, "", 16, Color.white, 60);
        }

        private RectTransform LocalLine(string text)
        {
            RectTransform row = Row(localBox, text, 36);
            Text label = Label(row, Lang.T(text), 15, Muted, 0); UiKit.Width(label.transform, 220);
            return row;
        }

        private void LocalPick(Transform row, string text, Func<bool> chosen, Action choose)
        {
            Button button = ButtonAt(row, text, delegate { choose(); ShowLocal(); }, PromptColour, 0); UiKit.Width(button.transform, 260);
            Image image = button.GetComponent<Image>(); localControls.Add(button);
            localMarks.Add(delegate { image.color = chosen() ? Blue : PromptColour; });
        }

        private void ShowLocal()
        {
            FillLocal();
            LocalModel now = model.Local;
            bool up = now.Running || now.Starting, any = LocalGame.Chosen(LocalArenas(), Local.Map, Local.Set).Count > 0;
            foreach (Action mark in localMarks) mark();
            // A started server keeps its settings: they are changed after Stop.
            foreach (Selectable control in localControls) if (control.interactable == up) control.interactable = !up;
            On(localStop.transform, up); On(localCopy.transform, now.Running && now.Address != null);
            Caption(localPlay, Lang.T(now.Starting ? "local.starting" : now.Running ? "browser.join" : "local.play"));
            localPlay.interactable = now.Installed && any && !now.Starting && !model.Busy;
            localStatus.color = now.Error != null || !now.Installed || !any ? Warning : Color.white;
            Put(localStatus, !now.Installed ? Lang.T("local.not_installed") : now.Error != null ? RichText.Plain(now.Error, 300)
                : now.Starting ? Lang.T("local.starting_hint")
                : now.Running ? now.Address != null ? Lang.T("local.running_lan", now.Address) : Lang.T("local.running") + " " + Lang.T("local.no_network")
                : !any ? Lang.T("local.no_map") : "");
        }

        private static void On(Transform part, bool shown) { if (part.gameObject.activeSelf != shown) part.gameObject.SetActive(shown); }
        private static void Put(Text label, string text) { if (label.text != text) label.text = text; }
    }
}
