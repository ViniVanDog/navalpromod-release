using System;
using System.Collections.Generic;
using UnityEngine;
using UnityEngine.UI;
using static Promod.Client.UiKit;

namespace Promod.Client
{
    // The Demos page: every battle recorded, to watch, keep or delete.
    internal sealed partial class PromodBrowserView
    {
        internal sealed class DemoRow
        {
            public string Path, Date, Server, Map, Battle, Result, Length, Size, Tip;
            public bool Kept, Watchable, Won, Lost;
        }

        internal Action<string> WatchDemo, KeepDemo, DeleteDemo;
        internal Action OpenDemos;

        private const float DateWidth = 130, LengthWidth = 66, SizeWidth = 76, DemoButtonWidth = 96;
        private Canvas demosPage;
        private RectTransform demosArea, demoList;
        private Button demosTab;
        private Text demoCount, demoEmpty, demoQuestion;
        private GameObject demoPrompt;
        private string demoAsked;
        private List<DemoRow> demosShown;

        private void BuildDemos(Transform page)
        {
            VBox(page, 8, 0);
            RectTransform tools = Row(page, "Tools", 32);
            Text heading = Label(tools, Lang.T("demos.title"), 20, Gold, 0); UiKit.Width(heading.transform, 190);
            demoCount = Label(tools, "", 14, Muted, 0); Flexible(demoCount.transform, 1);
            Button folder = ButtonAt(tools, Lang.T("demos.open_folder"), delegate { OpenDemos(); }, CardColour, 0); UiKit.Width(folder.transform, 220);

            RectTransform card = Box(page, "List", 8); Flexible(card, 1, true);
            RectTransform head = Row(card, "Columns", 22); Columns(head);
            UiKit.Width(Label(head, Lang.T("demos.date"), RowText, Muted, 0).transform, DateWidth);
            Flexible(Label(head, Lang.T("browser.column_server"), RowText, Muted, 0).transform, .3f);
            Flexible(Label(head, Lang.T("browser.column_map"), RowText, Muted, 0).transform, .24f);
            Flexible(Label(head, Lang.T("browser.column_battle"), RowText, Muted, 0).transform, .22f);
            Flexible(Label(head, Lang.T("demos.result"), RowText, Muted, 0).transform, .24f);
            UiKit.Width(Label(head, Lang.T("demos.length"), RowText, Muted, 0).transform, LengthWidth);
            UiKit.Width(Label(head, Lang.T("demos.size"), RowText, Muted, 0).transform, SizeWidth);
            UiKit.Width(Node(head, "Buttons"), 3 * DemoButtonWidth + 16);
            demoEmpty = Label(card, "", 16, Muted, 40);
            demoList = Scroll(card, "Demos"); VBox(demoList, 3, 0);
            Text note = Label(page, Lang.T("demos.shared_note"), 14, Muted, 24); note.alignment = TextAnchor.MiddleLeft;

            RectTransform veil = Node(page, "Delete"); veil.gameObject.AddComponent<LayoutElement>().ignoreLayout = true; Stretch(veil);
            veil.gameObject.AddComponent<Image>().color = new Color(0, 0, 0, .6f);
            RectTransform box = Node(veil, "Box"); box.gameObject.AddComponent<Image>().color = PromptColour; VBox(box, 12, 20);
            box.anchorMin = box.anchorMax = box.pivot = new Vector2(.5f, .5f); box.sizeDelta = new Vector2(640, 150);
            demoQuestion = Label(box, "", 18, Gold, 50);
            RectTransform buttons = Row(box, "Buttons", 34); buttons.GetComponent<HorizontalLayoutGroup>().spacing = 10;
            Flexible(ButtonAt(buttons, Lang.T("demos.delete"), delegate { string path = demoAsked; CloseDemoPrompt(); if (path != null) DeleteDemo(path); }, Blue, 0).transform, 1);
            Flexible(ButtonAt(buttons, Lang.T("browser.cancel"), CloseDemoPrompt, CardColour, 0).transform, 1);
            demoPrompt = veil.gameObject; demoPrompt.SetActive(false);
        }

        private void CloseDemoPrompt() { demoAsked = null; if (demoPrompt != null) demoPrompt.SetActive(false); }

        private void ShowDemos()
        {
            Set(demoCount, model.DemoCount);
            Line(demoEmpty, model.Demos.Count == 0 ? model.Empty : null);
            if (ReferenceEquals(demosShown, model.Demos)) return;   // the same list: nothing to build
            demosShown = model.Demos;
            UiKit.Clear(demoList);
            foreach (DemoRow each in model.Demos)
            {
                DemoRow row = each;
                RectTransform line = Row(demoList, "Demo", 28); Columns(line);
                line.gameObject.AddComponent<Image>().color = RowColour;
                UiKit.Width(Label(line, row.Date, RowText, Color.white, 0).transform, DateWidth);
                Text server = Label(line, row.Server, RowText, row.Watchable ? Color.white : Muted, 0); Flexible(server.transform, .3f);
                if (!string.IsNullOrEmpty(row.Tip)) HoverTip.Attach(server.gameObject, row.Tip, Ui.PanelFont());
                Flexible(Label(line, row.Map, RowText, Color.white, 0).transform, .24f);
                Flexible(Label(line, row.Battle, RowText, Muted, 0).transform, .22f);
                Flexible(Label(line, row.Result, RowText, !row.Watchable ? Warning : row.Won ? PingColours[0] : row.Lost ? PingColours[2] : Muted, 0).transform, .24f);
                UiKit.Width(Label(line, row.Length, RowText, Color.white, 0).transform, LengthWidth);
                UiKit.Width(Label(line, row.Size, RowText, Muted, 0).transform, SizeWidth);
                Button watch = ButtonAt(line, Lang.T("demos.watch"), delegate { WatchDemo(row.Path); }, row.Watchable ? Blue : CardColour, 0); UiKit.Width(watch.transform, DemoButtonWidth);
                watch.interactable = row.Watchable;
                Button keep = ButtonAt(line, Lang.T(row.Kept ? "demos.kept" : "demos.keep"), delegate { KeepDemo(row.Path); }, row.Kept ? Blue : CardColour, 0); UiKit.Width(keep.transform, DemoButtonWidth);
                Button delete = ButtonAt(line, Lang.T("demos.delete"), delegate
                {
                    demoAsked = row.Path; Set(demoQuestion, Lang.T("demos.delete_question", row.Date, row.Map));
                    demoPrompt.SetActive(true); demoPrompt.transform.SetAsLastSibling();
                }, CardColour, 0);
                UiKit.Width(delete.transform, DemoButtonWidth);
            }
        }
    }
}
