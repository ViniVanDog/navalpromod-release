using System;
using System.Collections.Generic;
using UnityEngine;
using UnityEngine.EventSystems;
using UnityEngine.UI;
using static Promod.Client.UiKit;

namespace Promod.Client
{
    // The server browser, full screen over the login scene: the Servers page
    // (the list; a star for favourites; double click or Join to enter) and the
    // Captain page (nickname, flag, and room for the loadouts, which
    // PromodLoadoutView draws over it). Built once while the game loads, then
    // only its texts change. Driver fills it (Model) and does what it asks.
    internal sealed partial class PromodBrowserView : MonoBehaviour
    {
        internal sealed class Server
        {
            public string Address, Name, NameTip, Country, Map, State, Players, Ping, Rules, RulesTip;
            public Flags.Entry Flag;
            public int PingBand = -1;
            public bool Favourite, Locked, Joinable, Problem;   // Problem: Map says why it can't be joined
        }

        internal sealed class Model
        {
            public BrowserPage Page;
            public LocalModel Local = new LocalModel();
            public bool FavouritesOnly, AutoUpdates, Busy;
            public string Notice, Update, UpdateStatus, Empty, Name;
            public List<Server> Servers = new List<Server>();
            public List<DemoRow> Demos = new List<DemoRow>();
            public string DemoCount;
            public int FlagCode;
        }

        internal Action Refresh, Quit, Settings, OpenRelease, ToggleAuto, ToggleFavouritesOnly;
        internal Action<BrowserPage> OpenPage;
        internal Action<string> Star, Nickname;
        internal Action<string, string> Join;      // address, password
        internal Action<int> PickFlag;
        internal Func<string, bool> CopyInvite;    // address; true once on the clipboard

        private const float StarWidth = 34, FlagWidth = 46, PlayersWidth = 90, PingWidth = 76, JoinWidth = 90;
        private const float NameShare = .27f, AddressShare = .19f, MapShare = .18f, StateShare = .19f, RulesShare = .17f;
        private const int RowText = 13;
        private const float CaptainShare = .146f;   // a golden section taken four times: the rest is the loadouts'
        private static readonly Color RowColour = new Color(.085f, .12f, .16f, 1), PromptColour = new Color(.12f, .18f, .25f, 1), RateColour = new Color(.10f, .19f, .28f, 1), RateStepColour = new Color(.17f, .32f, .47f, 1),
                                      RowChosen = new Color(.14f, .26f, .38f, 1), StarOff = new Color(.38f, .45f, .52f, 1),
                                      StarOn = new Color(1f, .82f, .16f, 1);
        private static readonly Color[] PingColours = { new Color(.45f, .85f, .5f), new Color(.95f, .82f, .35f), new Color(.95f, .5f, .35f) };

        private Canvas canvas, serversPage, localPage, captainPage;
        private Button serversTab, localTab, captainTab, update, auto, favourites, invite;
        private Text notice, updateStatus, count, empty;
        private RectTransform list, loadouts, room, serversArea, localArea, captainArea;
        private InputField address, password, nickname, asked;
        private GameObject prompt;
        private Text promptTitle;
        private string promptAddress;
        private readonly Dictionary<string, ServerRow> rows = new Dictionary<string, ServerRow>();
        private readonly Dictionary<int, Image> flagFrames = new Dictionary<int, Image>();
        private Model model = new Model();
        private string lastClicked, invited;        // invited: the server whose link was copied
        private float lastClickAt;
        private bool shown, blocked;

        internal static PromodBrowserView Create(Transform parent)
        {
            Canvas canvas = Screen(parent, "Promod Browser", 28999);
            PromodBrowserView view = canvas.gameObject.AddComponent<PromodBrowserView>();
            view.canvas = canvas;
            view.Build();
            view.Pages();   // hidden until SetShown
            return view;
        }

        // The pages are canvases of their own, beside this one.
        private void OnDestroy()
        {
            foreach (Canvas page in new[] { serversPage, localPage, captainPage, demosPage }) if (page != null) Destroy(page.gameObject);
        }

        // Where the loadouts go: screen pixels, top-left origin.
        internal Rect LoadoutArea
        {
            get
            {
                var corners = new Vector3[4]; loadouts.GetWorldCorners(corners);
                return new Rect(corners[0].x, UnityEngine.Screen.height - corners[2].y, corners[2].x - corners[0].x, corners[2].y - corners[0].y);
            }
        }

        // blocked: an IMGUI window is up (a new release), which clicks would pass through.
        internal void SetShown(bool visible, bool behindWindow)
        {
            if (shown == visible && blocked == behindWindow) return;
            shown = visible; blocked = behindWindow;
            if (!visible) { ClosePrompt(); CloseDemoPrompt(); lastClicked = null; }
            Pages();
        }

        private void Pages()
        {
            UiKit.Show(canvas, shown);
            UiKit.Show(serversPage, shown && model.Page == BrowserPage.Servers);
            UiKit.Show(localPage, shown && model.Page == BrowserPage.Local);
            UiKit.Show(captainPage, shown && model.Page == BrowserPage.Captain);
            UiKit.Show(demosPage, shown && model.Page == BrowserPage.Demos);
            if (blocked) foreach (Canvas each in new[] { canvas, serversPage, localPage, captainPage, demosPage }) each.GetComponent<GraphicRaycaster>().enabled = false;
        }

        // -- building -----------------------------------------------------------

        private void Build()
        {
            RectTransform back = Node(transform, "Back"); Stretch(back);
            back.gameObject.AddComponent<Image>().color = new Color(0, 0, 0, .72f);
            RectTransform root = Node(transform, "Browser");
            root.anchorMin = new Vector2(.008f, .012f); root.anchorMax = new Vector2(.992f, .988f); root.offsetMin = root.offsetMax = Vector2.zero;
            root.gameObject.AddComponent<Image>().color = Ink;
            VBox(root, 8, 16);

            RectTransform head = Row(root, "Head", 36);
            Text title = Label(head, "NAVAL ACTION PROMOD", 24, Gold, 0); UiKit.Width(title.transform, 360);
            Text version = Label(head, Version.Text, 14, Muted, 0); UiKit.Width(version.transform, 70);
            serversTab = ButtonAt(head, Lang.T("browser.servers"), delegate { OpenPage(BrowserPage.Servers); }, Blue, 0); UiKit.Width(serversTab.transform, 130);
            localTab = ButtonAt(head, Lang.T("local.tab"), delegate { OpenPage(BrowserPage.Local); }, CardColour, 0); UiKit.Width(localTab.transform, 170);
            captainTab = ButtonAt(head, Lang.T("browser.captain"), delegate { OpenPage(BrowserPage.Captain); }, CardColour, 0); UiKit.Width(captainTab.transform, 130);
            demosTab = ButtonAt(head, Lang.T("demos.tab"), delegate { OpenPage(BrowserPage.Demos); }, CardColour, 0); UiKit.Width(demosTab.transform, 120);
            Flexible(Node(head, "Gap"), 1);
            update = ButtonAt(head, "", delegate { OpenRelease(); }, CardColour, 0); UiKit.Width(update.transform, 220);
            auto = ButtonAt(head, "", delegate { ToggleAuto(); }, CardColour, 0); UiKit.Width(auto.transform, 230);
            Button settings = ButtonAt(head, Lang.T("lobby.options"), delegate { Settings(); }, CardColour, 0); UiKit.Width(settings.transform, 130);
            Button quit = ButtonAt(head, Lang.T("browser.quit"), delegate { Quit(); }, CardColour, 0); UiKit.Width(quit.transform, 100);
            notice = Label(root, "", 15, Warning, 24);
            updateStatus = Label(root, "", 14, Muted, 20);

            room = Node(root, "Pages"); Flexible(room, 1, true);
            serversPage = Page("Servers", out serversArea); BuildServers(serversArea);
            localPage = Page("Local", out localArea); BuildLocal(localArea);
            captainPage = Page("Captain", out captainArea); BuildCaptain(captainArea);
            demosPage = Page("Demos", out demosArea); BuildDemos(demosArea);
            Canvas.ForceUpdateCanvases();
            Place();
        }

        // A page: its own screen-wide canvas beside this one, with its content kept over this canvas's room for it.
        private Canvas Page(string name, out RectTransform area)
        {
            Canvas page = Screen(transform.parent, "Promod " + name, 29000);
            area = Node(page.transform, name);
            area.anchorMin = area.anchorMax = area.pivot = Vector2.zero;
            return page;
        }

        private void Place()
        {
            var corners = new Vector3[4]; room.GetWorldCorners(corners);
            foreach (KeyValuePair<Canvas, RectTransform> page in new Dictionary<Canvas, RectTransform> { { serversPage, serversArea }, { localPage, localArea }, { captainPage, captainArea }, { demosPage, demosArea } })
            {
                Fit(page.Key);
                Vector2 at = corners[0] / page.Key.scaleFactor, size = (corners[2] - corners[0]) / page.Key.scaleFactor;
                if (page.Value.anchoredPosition != at) page.Value.anchoredPosition = at;
                if (page.Value.sizeDelta != size) page.Value.sizeDelta = size;
            }
        }

        private void BuildServers(Transform page)
        {
            VBox(page, 8, 0);
            RectTransform tools = Row(page, "Tools", 32);
            Text heading = Label(tools, Lang.T("browser.servers_title"), 20, Gold, 0); UiKit.Width(heading.transform, 190);
            count = Label(tools, "", 14, Muted, 0); Flexible(count.transform, 1);
            favourites = ButtonAt(tools, "", delegate { ToggleFavouritesOnly(); }, CardColour, 0); UiKit.Width(favourites.transform, 220);
            // A link to paste in Discord or a chat: it opens the game on the chosen server.
            invite = ButtonAt(tools, "", delegate { if (lastClicked != null && CopyInvite(lastClicked)) { invited = lastClicked; ShowInvite(); } }, CardColour, 0);
            UiKit.Width(invite.transform, 240);
            Button refresh = ButtonAt(tools, Lang.T("browser.refresh"), delegate { Refresh(); }, Blue, 0); UiKit.Width(refresh.transform, 160);

            RectTransform card = Box(page, "List", 8); Flexible(card, 1, true);
            RectTransform head = Row(card, "Columns", 22); Columns(head);
            UiKit.Width(Node(head, "Star"), StarWidth); UiKit.Width(Node(head, "Flag"), FlagWidth);
            Flexible(Label(head, Lang.T("browser.column_server"), RowText, Muted, 0).transform, NameShare);
            Flexible(Label(head, Lang.T("browser.address"), RowText, Muted, 0).transform, AddressShare);
            Flexible(Label(head, Lang.T("browser.column_map"), RowText, Muted, 0).transform, MapShare);
            Flexible(Label(head, Lang.T("browser.column_battle"), RowText, Muted, 0).transform, StateShare);
            UiKit.Width(Label(head, Lang.T("browser.column_players"), RowText, Muted, 0).transform, PlayersWidth);
            UiKit.Width(Label(head, Lang.T("browser.column_ping"), RowText, Muted, 0).transform, PingWidth);
            Flexible(Label(head, Lang.T("browser.column_rules"), RowText, Muted, 0).transform, RulesShare);
            UiKit.Width(Node(head, "Join"), JoinWidth);
            empty = Label(card, "", 16, Muted, 40);
            list = Scroll(card, "Servers");
            VBox(list, 3, 0);

            RectTransform direct = Box(page, "Direct", 8);
            RectTransform line = Row(direct, "Line", 32); line.GetComponent<HorizontalLayoutGroup>().spacing = 8;
            Text label = Label(line, Lang.T("browser.direct_connect"), 15, Gold, 0); UiKit.Width(label.transform, 180);
            Action join = delegate { if (address.text.Trim().Length > 0) Join(address.text.Trim(), password.text); };
            address = Field(line, Lang.T("browser.address_or_address_port"), 64, false, join); UiKit.Width(address.transform, 380);
            password = Field(line, Lang.T("browser.password_if_it_has_one"), 64, true, join); UiKit.Width(password.transform, 280);
            Button go = ButtonAt(line, Lang.T("browser.join"), delegate { join(); }, Blue, 0); UiKit.Width(go.transform, 130);
            Text hint = Label(line, Lang.T("browser.double_click_a_server_to"), 14, Muted, 0);
            hint.alignment = TextAnchor.MiddleRight; Flexible(hint.transform, 1);
            BuildPrompt(page);
        }

        // Only for a server chosen in the list.
        private void ShowInvite()
        {
            bool any = lastClicked != null && rows.ContainsKey(lastClicked);
            if (invite.gameObject.activeSelf != any) invite.gameObject.SetActive(any);
            if (any) Caption(invite, invited == lastClicked ? Lang.T("link.copied") : Lang.T("link.copy_invite"));
        }

        // Direct connect filled in, to be joined by hand.
        internal void Direct(string where) { address.text = where; password.text = ""; }

        private static void Columns(RectTransform row)
        {
            HorizontalLayoutGroup group = row.GetComponent<HorizontalLayoutGroup>();
            group.spacing = 8; group.padding = new RectOffset(6, 4, 2, 2);
        }

        // A server with a password asks for it here.
        private void BuildPrompt(Transform page)
        {
            RectTransform veil = Node(page, "Password"); veil.gameObject.AddComponent<LayoutElement>().ignoreLayout = true; Stretch(veil);
            veil.gameObject.AddComponent<Image>().color = new Color(0, 0, 0, .6f);
            RectTransform box = Node(veil, "Box"); box.gameObject.AddComponent<Image>().color = PromptColour; VBox(box, 12, 20);
            box.anchorMin = box.anchorMax = box.pivot = new Vector2(.5f, .5f); box.sizeDelta = new Vector2(640, 210);
            promptTitle = Label(box, "", 18, Gold, 30);
            asked = Field(box, Lang.T("browser.has_password"), 64, true, Answer); UiKit.Height(asked.transform, 42);
            RectTransform buttons = Row(box, "Buttons", 34); buttons.GetComponent<HorizontalLayoutGroup>().spacing = 10;
            Flexible(ButtonAt(buttons, Lang.T("browser.join"), Answer, Blue, 0).transform, 1);
            Flexible(ButtonAt(buttons, Lang.T("browser.cancel"), ClosePrompt, CardColour, 0).transform, 1);
            prompt = veil.gameObject; prompt.SetActive(false);
        }

        private void Answer()
        {
            string to = promptAddress, secret = asked.text;
            ClosePrompt();
            if (to != null) Join(to, secret);
        }

        private void ClosePrompt()
        {
            promptAddress = null;
            if (prompt != null && prompt.activeSelf) { asked.text = ""; prompt.SetActive(false); }
        }

        private void BuildCaptain(Transform page)
        {
            RectTransform left = Box(page, "Captain", 8);
            left.anchorMin = Vector2.zero; left.anchorMax = new Vector2(CaptainShare, 1); left.offsetMin = left.offsetMax = Vector2.zero;
            loadouts = Node(page, "Loadouts");
            loadouts.anchorMin = new Vector2(CaptainShare + .006f, 0); loadouts.anchorMax = Vector2.one; loadouts.offsetMin = loadouts.offsetMax = Vector2.zero;
            // In the loadouts' header, right of the sets and over the modules; here, so it is there without them too.
            nickname = Field(loadouts, Lang.T("browser.nickname_hint"), Profile.NameLength, false, null);
            RectTransform box = (RectTransform)nickname.transform;
            box.anchorMin = new Vector2(PromodLoadoutView.ShipShare, 1); box.anchorMax = Vector2.one;
            box.offsetMin = new Vector2(PromodLoadoutView.ColumnOffset, -PromodLoadoutView.Margin - PromodLoadoutView.HeadHeight * PromodPanelView.TextScale);
            box.offsetMax = new Vector2(-PromodLoadoutView.Margin, -PromodLoadoutView.Margin);
            nickname.gameObject.AddComponent<Hover>();
            nickname.onEndEdit.AddListener(delegate(string typed) { Nickname(typed); });
            flagList = UiKit.Scroll(left, "Flags");
            VBox(flagList, (int)FlagGap, 0);
            flagScroll = ScrollBar(flagList);
        }

        private const float FlagHeight = 50, FlagGap = 3;
        private RectTransform flagList;
        private ScrollRect flagScroll;

        // "No flag", then every flag a ship can fly, by name, its country under it. Once, when the game's data is in.
        internal void SetFlags(List<Flags.Entry> flags)
        {
            if (flagFrames.Count > 0) return;
            foreach (Flags.Entry entry in flags)
            {
                int code = entry.Code;
                RectTransform cell = Node(flagList, "Flag " + code); UiKit.Height(cell, FlagHeight);
                Image frame = cell.gameObject.AddComponent<Image>(); frame.color = RowColour;
                Button button = cell.gameObject.AddComponent<Button>(); button.targetGraphic = frame; cell.gameObject.AddComponent<Hover>();
                button.onClick.AddListener(delegate { PickFlag(code); });
                RawImage picture = Picture(cell, entry);
                picture.rectTransform.anchorMin = Vector2.zero; picture.rectTransform.anchorMax = new Vector2(0, 1); picture.rectTransform.pivot = new Vector2(0, .5f);
                picture.rectTransform.sizeDelta = new Vector2(58, -6); picture.rectTransform.anchoredPosition = new Vector2(3, 0);
                bool alone = string.IsNullOrEmpty(entry.Country);
                Text title = Label(cell, entry.Title, 11, Color.white, 0); Stretch(title.rectTransform);
                title.rectTransform.offsetMin = new Vector2(68, alone ? 2 : 18); title.rectTransform.offsetMax = new Vector2(-4, -2);
                if (!alone)
                {
                    Text country = Label(cell, entry.Country, 9, Muted, 0); Stretch(country.rectTransform);
                    country.rectTransform.anchorMax = new Vector2(1, 0);
                    country.rectTransform.offsetMin = new Vector2(68, 2); country.rectTransform.offsetMax = new Vector2(-4, 18);
                }
                flagFrames[code] = frame;
            }
        }

        private static RawImage Picture(Transform parent, Flags.Entry entry)
        {
            RawImage picture = Node(parent, "Picture").gameObject.AddComponent<RawImage>();
            picture.raycastTarget = false;
            SetPicture(picture, entry);
            return picture;
        }

        private static void SetPicture(RawImage picture, Flags.Entry entry)
        {
            picture.enabled = entry != null;
            if (entry == null) return;
            picture.texture = entry.Texture;
            picture.uvRect = entry.Cloth;
        }

        // -- showing --------------------------------------------------------------

        internal void Show(Model next)
        {
            bool turned = next.Page != model.Page;
            model = next;
            Fit(canvas);
            Place();
            if (turned) { ClosePrompt(); CloseDemoPrompt(); Pages(); if (next.Page == BrowserPage.Captain) ToOwnFlag(); }
            SetColour(serversTab, next.Page == BrowserPage.Servers ? Blue : CardColour);
            SetColour(localTab, next.Page == BrowserPage.Local ? Blue : CardColour);
            SetColour(captainTab, next.Page == BrowserPage.Captain ? Blue : CardColour);
            SetColour(demosTab, next.Page == BrowserPage.Demos ? Blue : CardColour);
            Line(notice, next.Notice); Line(updateStatus, next.UpdateStatus);
            bool news = !string.IsNullOrEmpty(next.Update);
            if (update.gameObject.activeSelf != news) update.gameObject.SetActive(news);
            if (news) Caption(update, next.Update);
            Caption(auto, next.AutoUpdates ? Lang.T("browser.automatic_updates_on") : Lang.T("browser.automatic_updates_off"));
            if (next.Page == BrowserPage.Captain) ShowCaptain();
            else if (next.Page == BrowserPage.Local) MarkLocal();
            else if (next.Page == BrowserPage.Demos) ShowDemos();
            else ShowServers();
        }

        private void ShowCaptain()
        {
            if (!nickname.isFocused && nickname.text != next(model.Name)) nickname.text = next(model.Name);
            foreach (KeyValuePair<int, Image> flag in flagFrames)
            {
                Color colour = flag.Key == model.FlagCode ? Blue : RowColour;
                if (flag.Value.color != colour) flag.Value.color = colour;
            }
        }

        // Opens the long list at the captain's own flag.
        private void ToOwnFlag()
        {
            Image own;
            if (!flagFrames.TryGetValue(model.FlagCode, out own)) return;
            float view = flagScroll.viewport.rect.height, hidden = flagFrames.Count * (FlagHeight + FlagGap) - FlagGap - view;
            if (hidden <= 0) return;
            float middle = own.transform.GetSiblingIndex() * (FlagHeight + FlagGap) + FlagHeight / 2;
            flagScroll.verticalNormalizedPosition = 1 - Mathf.Clamp01((middle - view / 2) / hidden);
        }

        private static string next(string text) { return text ?? string.Empty; }

        private void ShowServers()
        {
            Set(count, Lang.T("browser.shown", model.Servers.Count));
            Caption(favourites, Lang.T("browser.favourites_only")); SetColour(favourites, model.FavouritesOnly ? Blue : CardColour);
            Line(empty, model.Servers.Count == 0 ? model.Empty : null);
            var gone = new HashSet<string>(rows.Keys);   // each Remove is then one look-up, not a walk of the list
            for (int i = 0; i < model.Servers.Count; i++)
            {
                Server server = model.Servers[i];
                ServerRow row;
                if (!rows.TryGetValue(server.Address, out row)) rows[server.Address] = row = new ServerRow(this, list, server.Address);
                gone.Remove(server.Address);
                if (row.Root.GetSiblingIndex() != i) row.Root.SetSiblingIndex(i);
                row.Show(server);
            }
            foreach (string each in gone) { Destroy(rows[each].Root.gameObject); rows.Remove(each); }
            ShowInvite();
        }

        private void Update()
        {
            if (!shown) return;
            if (update.gameObject.activeSelf)
                update.targetGraphic.color = Color.Lerp(CardColour, Gold, .25f + .5f * Mathf.PingPong(Time.unscaledTime * 1.4f, 1));
            if (promptAddress != null && Input.GetKeyDown(KeyCode.Escape)) ClosePrompt();
            if (demoAsked != null && Input.GetKeyDown(KeyCode.Escape)) CloseDemoPrompt();
        }

        private static void Set(Text text, string value) { if (text.text != (value ?? "")) text.text = value ?? ""; }
        private static void Line(Text text, string value)   // takes no room when empty
        {
            Set(text, value);
            bool any = !string.IsNullOrEmpty(value);
            if (text.gameObject.activeSelf != any) text.gameObject.SetActive(any);
        }
        private static void SetColour(Button button, Color colour) { if (button.targetGraphic.color != colour) button.targetGraphic.color = colour; }

        // -- the rows -------------------------------------------------------------

        private void Clicked(string where)
        {
            bool second = BrowserRules.DoubleClick(lastClicked, lastClickAt, where, Time.unscaledTime);
            if (lastClicked != where) invited = null;
            lastClicked = where; lastClickAt = second ? float.NegativeInfinity : Time.unscaledTime;
            foreach (ServerRow row in rows.Values) row.Paint();
            ShowInvite();
            if (second) Enter(where);
        }

        private void Enter(string where)
        {
            Server server = model.Servers.Find(each => each.Address == where);
            if (server == null || !server.Joinable || model.Busy) return;
            if (!server.Locked) { Join(where, ""); return; }
            promptAddress = where;
            Set(promptTitle, Lang.T("browser.password_for", server.Name));
            prompt.SetActive(true); prompt.transform.SetAsLastSibling();
            asked.text = ""; asked.ActivateInputField();
        }

        private sealed class ServerRow
        {
            internal readonly RectTransform Root;
            private readonly PromodBrowserView view;
            private readonly string address;
            private readonly Image back, star;
            private readonly RawImage flag;
            private readonly Text code, name, where, map, state, players, ping, rules;
            private readonly Button join;
            private readonly CanvasGroup joinGroup;
            private readonly HoverTip nameTip, tip;
            private bool over;
            private Server server = new Server();

            internal ServerRow(PromodBrowserView view, Transform list, string address)
            {
                this.view = view; this.address = address;
                Root = Row(list, "Server " + address, 26); Columns(Root);
                back = Root.gameObject.AddComponent<Image>(); Root.gameObject.AddComponent<Hover>();
                Pointer pointer = Root.gameObject.AddComponent<Pointer>();
                pointer.Clicked = delegate { view.Clicked(address); };
                pointer.Over = delegate(bool inside) { over = inside; Paint(); };

                RectTransform starCell = Node(Root, "Star"); UiKit.Width(starCell, StarWidth);
                starCell.gameObject.AddComponent<Image>().color = Color.clear;   // the whole cell takes the click
                Button toggle = starCell.gameObject.AddComponent<Button>(); toggle.transition = Selectable.Transition.None;
                toggle.onClick.AddListener(delegate { view.Star(address); });
                star = Node(starCell, "Shape").gameObject.AddComponent<Image>(); star.raycastTarget = false; star.preserveAspect = true;
                Stretch(star.rectTransform); star.rectTransform.offsetMin = new Vector2(5, 3); star.rectTransform.offsetMax = new Vector2(-5, -3);

                RectTransform flagCell = Node(Root, "Flag"); UiKit.Width(flagCell, FlagWidth);
                flag = Picture(flagCell, null);
                flag.rectTransform.anchorMin = flag.rectTransform.anchorMax = flag.rectTransform.pivot = new Vector2(.5f, .5f);
                flag.rectTransform.sizeDelta = new Vector2(40, 26);
                code = Label(flagCell, "", RowText, Muted, 0); code.alignment = TextAnchor.MiddleCenter; Stretch(code.rectTransform);

                name = Cell("Name", NameShare, Color.white);
                where = Cell("Address", AddressShare, Muted); where.text = address;
                map = Cell("Map", MapShare, Color.white);
                state = Cell("Battle", StateShare, Muted);
                players = Cell("Players", 0, Color.white); UiKit.Width(players.transform, PlayersWidth);
                ping = Cell("Ping", 0, Color.white); UiKit.Width(ping.transform, PingWidth);
                rules = Cell("Rules", RulesShare, Color.white);
                nameTip = HoverTip.Attach(name.gameObject, "", Ui.PanelFont());
                tip = HoverTip.Attach(rules.gameObject, "", Ui.PanelFont());
                join = ButtonAt(Root, Lang.T("browser.join"), delegate { view.Enter(address); }, Blue, 0); UiKit.Width(join.transform, JoinWidth);
                joinGroup = join.gameObject.AddComponent<CanvasGroup>();
                Paint();
            }

            private Text Cell(string column, float share, Color colour)
            {
                Text text = Label(Root, "", RowText, colour, 0); text.name = column;
                if (share > 0) Flexible(text.transform, share);
                return text;
            }

            internal void Show(Server next)
            {
                if (ReferenceEquals(next, server)) { Paint(); return; }   // described again only when it changed; Join still follows Busy
                server = next;
                Sprite shape = UiKit.Star(next.Favourite);
                if (star.sprite != shape) star.sprite = shape;
                star.color = next.Favourite ? StarOn : StarOff;
                SetPicture(flag, next.Flag);
                Set(code, next.Flag == null ? next.Country : "");
                Set(name, next.Name); nameTip.Text = next.NameTip;
                name.color = next.Joinable ? Color.white : Muted;
                Set(map, next.Map); Set(state, next.State);
                map.color = next.Problem ? Warning : Color.white;
                Set(players, next.Players); Set(ping, next.Ping);
                ping.color = next.PingBand < 0 ? Muted : PingColours[next.PingBand];
                Set(rules, next.Rules); tip.Text = next.RulesTip;
                Paint();
            }

            internal void Paint()
            {
                bool chosen = view.lastClicked == address;
                Color colour = chosen ? RowChosen : RowColour;
                if (back.color != colour) back.color = colour;
                bool offer = over && server.Joinable && !view.model.Busy;
                joinGroup.alpha = offer ? 1 : 0; joinGroup.blocksRaycasts = offer;
            }
        }
    }
}
