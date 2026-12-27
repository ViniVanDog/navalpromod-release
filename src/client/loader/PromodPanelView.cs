using System;
using System.Collections.Generic;
using System.Linq;
using Newtonsoft.Json;
using Newtonsoft.Json.Linq;
using UnityEngine;
using UnityEngine.Events;
using UnityEngine.UI;

namespace Promod.Client
{
    // Promod round: the team pick (PromodTeamPick), the pick/ban draft, the
    // ship and its fitting (PromodShipCard, FittingSlots), then the battle roster.
    public sealed class PromodPanelView : MonoBehaviour
    {
        private static readonly Color Ink = new Color(.035f, .055f, .08f, .99f);
        private static readonly Color Card = new Color(.065f, .095f, .13f, 1);
        private static readonly Color Muted = new Color(.62f, .70f, .76f, 1);
        private static readonly Color Gold = new Color(.88f, .73f, .43f, 1);
        private static readonly Color Blue = new Color(.22f, .49f, .73f, 1);
        private static readonly Color Red = new Color(.72f, .29f, .29f, 1);
        private const float ShipShare = .58f;   // of the ship page; narrower than the Captain tab's
        private Action<JObject> send;
        private Font font;
        private JObject state;
        private bool visible = true, busy, wasInBattle, wasDead;
        private readonly List<KeyValuePair<Button, bool>> draftButtons = new List<KeyValuePair<Button, bool>>();
        private string preset = "", choicesKey = "", rosterKey = "", draftKey = "", equipmentKey = "", lastPhase = "";
        private bool rebuildingShips;
        private float receivedAt;
        private GameObject full, mini, draftBox, fitBox;
        private PromodTeamPick teamPick;
        private Image backdrop, panelBack;
        private RectTransform bodyArea, rosterArea;
        private GameObject resultsWindow;
        private VotePanel votePanel;   // after the results: the next round's set, then its map
        private Button voteAgain;      // back to a vote closed
        private Transform resultsBody;
        private Text resultTitle, resultInfo;
        private Button lastResults;
        private JObject lastResult;
        private string resultGeneration = "", voteShown = "";   // the round whose votes took the results' place
        private Text title, clock, compact, notice, draftTitle, draftHint;
        private Transform draftGrid;
        private Dropdown shipSelector;
        private JObject equipment;         // the shown ship's, null until the server says
        private FittingSlots fitting;
        private GunPick guns;
        private Button claim, ready, unseat, concede, collapse, leave;
        // The game's battle menu, in the panel (Esc): see GameMenu.
        private GameObject gameMenu, linkRow;
        private Text linkText;
        private Action linkLeave, linkIgnore;
        private string linkFor;
        private Button menuSettings, menuSurrender, menuLeaveBattle, menuLeaveServer, menuQuit;
        private Button armed; private float armedUntil; private string armedText;
        private readonly Transform[] teamRows = new Transform[2];
        private readonly Text[] teamTitles = new Text[2];
        private readonly Image[] teamFlags = new Image[2];
        private readonly Text[] teamStats = new Text[2];
        private readonly Button[] seat = new Button[2];
        private readonly List<Button> watchButtons = new List<Button>();
        private JObject keptDraft;                       // shown while the ships load (Rules.ShownDraft)
        private readonly string[] teamKeys = new string[2];   // what each team's cards were made from (RefreshTeams)
        private readonly List<Button>[] teamWatch = { new List<Button>(), new List<Button>() };
        private Button resume, spectate;
        private Text loadoutNote;
        private RectTransform woodRow;
        private WoodPick wood;
        private string shownWood;      // the shown ship's, null until the server says
        // What waits on this player blinks: his turn's prompt and the button to press.
        private bool blinkNotice, blinkDraft;
        private readonly Dictionary<Image, Color> blinkBase = new Dictionary<Image, Color>();
        private Image arenaSmall, arenaLarge;   // the arena in the header, and large while the mouse is on it
        private Button careerButton;
        private Image careerFill;
        private GameObject careerPopup;
        private Text careerDetails;
        private string inspectedCareer = "";
        private JObject perks;
        private bool equipmentLocked;

        // The server left, or the language changed, in the middle of a vote.
        private void OnDestroy() { if (votePanel != null) votePanel.DropPictures(); }

        public static PromodPanelView Create(Transform parent, Action<JObject> request)
        {
            var host = new GameObject("Promod Lobby", typeof(RectTransform));
            host.transform.SetParent(parent, false);
            Canvas canvas = host.AddComponent<Canvas>();
            canvas.renderMode = RenderMode.ScreenSpaceOverlay; canvas.sortingOrder = 29000;
            CanvasScaler scaler = host.AddComponent<CanvasScaler>();
            scaler.uiScaleMode = CanvasScaler.ScaleMode.ScaleWithScreenSize;
            scaler.referenceResolution = new Vector2(1600, 900); scaler.matchWidthOrHeight = 1;
            host.AddComponent<GraphicRaycaster>();
            var view = host.AddComponent<PromodPanelView>();
            view.send = request; view.font = Ui.PanelFont(); view.Build(); return view;
        }

        public void Toggle()
        {
            visible = !visible; if (!visible) arenaLarge.gameObject.SetActive(false); full.SetActive(visible); mini.SetActive(!visible && !InBattle);
            if (!visible && careerPopup != null) careerPopup.SetActive(false);
            if (visible && state != null) RefreshTeams();
            PromodPanel.SyncBattleInput();
        }

        internal bool CapturesBattleInput { get { return visible && full != null && full.activeInHierarchy; } }
        internal bool Visible { get { return visible; } }

        private string Phase { get { return state == null ? "" : state.Value<string>("phase") ?? ""; } }
        private bool Drafting { get { return Phase == "draft-bans" || Phase == "draft-picks"; } }
        // The server's word and the game's own: a server can count a captain in
        // a battle this game has not entered (a rejoin, an arena still loading),
        // and the lobby must not hide itself then.
        private bool InBattle { get { return state != null && Rules.InBattle(state.Value<bool>("inBattle"), PromodClient.InBattle()); } }
        private int? Seat
        {
            get { return state == null || state["seat"] == null || state["seat"].Type == JTokenType.Null ? (int?)null : state.Value<int>("seat"); }
        }
        private JObject Draft { get { return state == null ? null : state["draft"] as JObject; } }

        public void Apply(JObject value, bool pending, string error)
        {
            state = value; receivedAt = Time.unscaledTime;
            timerState = null;  // the timer texts are built again (Update)
            busy = pending;  // before any rebuild below reads it
            JObject career = value["career"] as JObject;
            if (career != null)
            {
                careerButton.GetComponentInChildren<Text>().text = career.Value<string>("title") + "  ·  "
                    + career.Value<long>("xp") + (career.Value<bool>("maxRank") ? "" : " / " + career.Value<long>("nextRankXP")) + " XP  ▸";
                careerFill.rectTransform.anchorMax = new Vector2(Mathf.Clamp01(career.Value<float>("progress")), 1);
            }
            JToken own = Own();
            bool inBattle = InBattle, dead = own != null && !own.Value<bool>("alive");
            if (inBattle && (!wasInBattle || wasDead && !dead))
            {
                visible = false;
                resultsWindow.SetActive(false);
            }
            JObject result = value["roundResult"] as JObject;
            if (result != null && result.Value<string>("generation") != resultGeneration)
            {
                resultGeneration = result.Value<string>("generation");
                lastResult = (JObject)result.DeepClone();
                lastResult["map"] = value["map"].DeepClone();
                lastResult["teamNations"] = value["teamNations"].DeepClone();
                ShowResults(); visible = true;
            }
            if (dead && !wasDead) visible = true;
            // A seated captain sees the draft open, wherever the panel was.
            if (Phase != lastPhase && Rules.NextRoundBegun(Phase)) resultsWindow.SetActive(false);
            if (Phase != lastPhase && Seat != null && (Phase == "draft-bans" || Phase == "loadout")) visible = true;
            if (votePanel.Show(value, pending) && Seat != null) visible = true;
            if (votePanel.Shown && resultsWindow.activeSelf && voteShown != resultGeneration) { voteShown = resultGeneration; resultsWindow.SetActive(false); }
            voteAgain.gameObject.SetActive(votePanel.Closed);
            if (value.Value<bool>("inBattle") && !inBattle) visible = true;   // nothing else is on screen
            wasInBattle = inBattle; wasDead = dead; lastPhase = Phase;
            if (!visible) arenaLarge.gameObject.SetActive(false);   // hidden, it never hears that the mouse left
            full.SetActive(visible); mini.SetActive(!visible && !InBattle);
            PromodPanel.SyncBattleInput();
            if (!visible && careerPopup != null) careerPopup.SetActive(false);
            title.text = Rules.Title(value) + "  /  " + value.Value<string>("map") + "  ·  " + ModeName(value).ToUpperInvariant();
            JToken teams = value["teams"];
            // Teams sail under no nation: each captain flies his own flag.
            for (int team = 0; team < 2; team++)
            {
                teamTitles[team].text = TeamName(team).ToUpperInvariant();
                teamFlags[team].enabled = false;
            }
            bool joining = Rules.PicksTeam(Seat != null, own != null, Phase);
            bodyArea.gameObject.SetActive(!joining);
            Sprite arena = joining ? null : ArenaPictures.Of(value.Value<string>("mapId"));   // the team pick shows it itself
            if (arenaSmall.sprite != arena) arenaSmall.sprite = arenaLarge.sprite = arena;
            if (arenaSmall.gameObject.activeSelf != (arena != null)) arenaSmall.gameObject.SetActive(arena != null);
            if (arena == null) arenaLarge.gameObject.SetActive(false);
            backdrop.enabled = joining && backdrop.sprite != null; panelBack.color = backdrop.enabled ? new Color(Ink.r, Ink.g, Ink.b, .55f) : Ink;
            teamPick.Shown = joining; rosterArea.gameObject.SetActive(!joining); draftBox.SetActive(!joining && Drafting);
            fitBox.SetActive(!joining && !Drafting && Phase != "intermission");
            if (joining)
            {
                string phase = Phase;
                teamPick.Show(value, phase == "active" || phase == "loading" ? Lang.T("lobby.a_round_is_under_way")
                    : Drafting || phase == "loadout" ? Lang.T("lobby.this_rounds_draft_is_under")
                    : Lang.T("lobby.join_a_team_to_play"), ShipName);
            }
            List<JToken> choices = Choices();
            string choiceList = Phase + ":" + string.Join(",", choices.Select(c => c.Value<string>("preset")).ToArray());
            if (choicesKey != choiceList)
            {
                choicesKey = choiceList;
                JObject draft = Draft;
                string claimed = draft == null ? null : draft.Value<string>("ownClaim");
                if (!string.IsNullOrEmpty(claimed)) preset = claimed;
                if (Selected() == null) preset = choices.Count > 0 ? choices[0].Value<string>("preset") : "";
                BuildShipChoices();
            }
            // A failed equipment request is retried after the next successful
            // state poll; otherwise the fitting would stay empty indefinitely.
            string wanted = value.Value<string>("generation") + ":" + Phase + ":" + value.Value<bool>("equipmentLocked");
            if (!joining && !Drafting && Phase != "intermission" && (equipmentKey != wanted || equipment == null))
            {
                equipmentKey = wanted; RequestEquipment();
            }
            // Only what the team cards show: the engagement countdown and other
            // per-poll fields must not rebuild the lists every poll.
            string roster = string.Join("|", value["slots"].Select(r => r.Value<int>("slot") + "," + r.Value<int>("team") + ","
                    + r.Value<bool>("alive") + "," + r.Value<string>("controller") + ","
                    + r.Value<string>("name") + "," + r.Value<string>("preset") + "," + r.Value<string>("wood") + "," + r.Value<string>("commander") + ","
                    + (r["career"] == null ? "" : r["career"].Value<string>("title"))).ToArray())
                + ":" + value["ownSlot"] + ":" + value["watching"]
                + ":" + value["seat"] + ":" + string.Join("|", teams.Select(t => t["captains"] == null ? "" : t["captains"].ToString()).ToArray()) + ":" + (Draft == null ? "" : Draft["teams"].ToString(Formatting.None));
            if (rosterKey != roster) { rosterKey = roster; if (visible) RefreshTeams(); }
            string draftState = Draft == null ? "" : Phase + Seat + Draft["teams"].ToString(Formatting.None)
                + Draft["legalPicks"] + Draft["banOptions"] + Draft.Value<bool>("youPick") + Draft.Value<bool>("youBan");
            if (draftKey != draftState) { draftKey = draftState; if (Drafting) BuildDraftGrid(); }
            Status(pending, error); Update();
            if (careerPopup.activeSelf)
            {
                if (career != null && career.Value<string>("id") == inspectedCareer) ShowCareer(career);
                else foreach (JToken row in value["slots"])
                    if (row["career"] != null && row["career"].Value<string>("id") == inspectedCareer)
                        ShowCareer((JObject)row["career"]);
            }
        }

        public void Status(bool pending, string error)
        {
            busy = pending;
            if (notice == null) return;
            JObject draft = Draft;
            string phase = Phase;
            notice.text = !string.IsNullOrEmpty(error) ? Limits.Cut(error, Limits.MaxMessage) : state == null ? Lang.T("lobby.connecting_to_promod")
                : phase == "intermission" ? Lang.T("lobby.round_over_the_next_draft")
                : Rules.SitsOut(state) ? Lang.T("lobby.sits_out")
                : phase == "draft-bans" ? (draft != null && draft.Value<bool>("youBan")
                    ? Lang.T("lobby.you_were_drawn_to_ban") : BanRoundText(draft) + (Rules.WaitText(draft) != null ? "  " + Rules.WaitText(draft) : ""))
                : phase == "draft-picks" ? (Rules.FreePick(draft) ? (Seat == null || draft.Value<bool>("youPick") ? Lang.T("lobby.free_pick_choose") : Lang.T("lobby.free_pick_change"))
                    : draft != null && draft.Value<bool>("youPick")
                    ? Lang.T("lobby.your_turn_pick_the_ship") : Rules.WaitText(draft) ?? Lang.T("lobby.ship_picks_under_way_each"))
                : phase == "loadout" ? (Seat == null ? Lang.T("lobby.choose_a_team_for_the")
                    : draft != null && draft.Value<bool>("youClaim") ? Lang.T("lobby.your_turn_pick_your_ship")
                    : draft != null && draft.Value<bool>("choosing") ? Lang.T("lobby.ships_are_picked_in_the")
                    : "")
                : phase == "loading" ? Lang.T("lobby.preparing_the_ships")
                : phase == "waiting" && Seat != null ? WaitingText()
                : Own() != null ? BotToTake() ? Lang.T("lobby.lost_take_over") : Lang.T("lobby.in_battle_f8_opens_or")
                : Seat != null ? Lang.T("lobby.you_join_the_next_draft")
                : "";   // the team pick says it
            notice.color = !string.IsNullOrEmpty(error) ? new Color(1, .6f, .45f) : Muted;
            JObject career = state == null ? null : state["career"] as JObject;
            JObject reward = career == null ? null : career["lastReward"] as JObject;
            if (string.IsNullOrEmpty(error) && phase == "intermission"
                && reward != null && reward.Value<string>("generation") == state.Value<string>("generation"))
            {
                bool promoted = reward.Value<int>("rankAfter") > reward.Value<int>("rankBefore");
                notice.text = (promoted ? Lang.T("lobby.promotion", career.Value<string>("title")) : Lang.T("lobby.round_over"))
                    + "  " + Lang.T("lobby.round_xp", reward.Value<long>("xp"));
                if (promoted) notice.color = Gold;
            }
            teamPick.Busy = pending;
            for (int team = 0; team < 2; team++)
            {
                teamPick.Join(team).interactable = !pending && state != null && state["teams"][team].Value<bool>("canSeat");
                seat[team].interactable = !pending && state != null && state["teams"][team].Value<bool>("canSeat");
                seat[team].gameObject.SetActive(state != null && (Own() == null || !Own().Value<bool>("alive")));
                seat[team].GetComponentInChildren<Text>().text = Seat == team ? Lang.T("lobby.your_team") : Lang.T("lobby.join_this_team");
            }
            unseat.gameObject.SetActive(Seat != null && InBattle);
            collapse.gameObject.SetActive(InBattle);
            unseat.interactable = !pending && (Own() == null || !Own().Value<bool>("alive") || phase != "active");
            lastResults.gameObject.SetActive(lastResult != null); lastResults.interactable = !pending;
            JObject vote = state == null ? null : state["concede"] as JObject;
            bool conceding = vote != null && (vote.Value<bool>("available") || vote.Value<bool>("yours"));
            concede.gameObject.SetActive(conceding); concede.interactable = !pending;
            if (conceding)
                concede.GetComponentInChildren<Text>().text = (vote.Value<bool>("yours") ? Lang.T("lobby.withdraw_surrender") : Lang.T("lobby.surrender_the_round"))
                    + "  " + vote.Value<int>("votes") + "/" + vote.Value<int>("needed");
            bool loadout = phase == "loadout" && Seat != null && !Rules.SitsOut(state);
            bool locked = state == null || state.Value<bool>("equipmentLocked");
            if (shipSelector != null) shipSelector.interactable = !pending && (Own() == null || loadout);
            fitting.Busy(pending || locked);
            guns.Pick.interactable = !pending && !locked && equipment != null;
            wood.Pick.interactable = !pending && !locked && shownWood != null;
            string claimed = draft == null ? null : draft.Value<string>("ownClaim");
            // Ruleset ready-up: before the draft, every seated captain presses Pronto.
            JObject lobby = state == null ? null : state["lobbyReady"] as JObject;
            claim.gameObject.SetActive(loadout); ready.gameObject.SetActive(loadout || lobby != null);
            bool myTurn = draft != null && draft.Value<bool>("youClaim");
            claim.interactable = !pending && myTurn && Selected() != null && !TakenByTeammate(preset);
            claim.GetComponentInChildren<Text>().text = !string.IsNullOrEmpty(claimed) ? Lang.T("lobby.ship_chosen")
                : myTurn ? Lang.T("lobby.sail_this_ship") : Lang.T("lobby.wait_for_your_turn");
            ready.interactable = !pending && (lobby != null ? !lobby.Value<bool>("ready")
                                                             : draft != null && !draft.Value<bool>("ready"));
            foreach (KeyValuePair<Button, bool> entry in draftButtons) entry.Key.interactable = !pending && entry.Value;
            ready.GetComponentInChildren<Text>().text = lobby != null
                ? (lobby.Value<bool>("ready") ? Lang.T("lobby.ready_done_count", lobby.Value<int>("count"), lobby.Value<int>("needed"))
                    : Lang.T("lobby.ready_count", lobby.Value<int>("count"), lobby.Value<int>("needed")))
                : draft != null && draft.Value<bool>("ready") ? Lang.T("common.ready_done") : Lang.T("common.ready");
            bool active = phase == "active";
            bool entered = state != null && (Own() != null || state.Value<bool>("watching"));
            resume.gameObject.SetActive(active && entered && !InBattle);
            resume.interactable = !pending;
            spectate.gameObject.SetActive(active && !entered); spectate.interactable = !pending;
            foreach (Button button in watchButtons) if (button != null) button.interactable = !pending && active;
            foreach (Button button in draftGrid.GetComponentsInChildren<Button>()) if (pending) button.interactable = false;
            bool yourBan = phase == "draft-bans" && draft != null && draft.Value<bool>("youBan");
            bool yourPick = phase == "draft-picks" && draft != null && draft.Value<bool>("youPick");
            blinkDraft = yourBan || yourPick;
            blinkNotice = string.IsNullOrEmpty(error) && (blinkDraft || (phase == "loadout" && myTurn && string.IsNullOrEmpty(claimed)));
            nextBlink = 0;   // the notice's pulse colour back at once, not up to a step later (Update)
        }

        // Ban rounds: each team bans one ship per round, in one or more rounds.
        // The battle set in the player's language; the server's label otherwise.
        private static string ModeName(JObject state)
        {
            return Lang.Mode(state.Value<string>("mode"), state.Value<string>("modeLabel")) ?? "";
        }

        private static string BanRoundText(JObject draft)
        {
            int rounds = draft == null ? 1 : draft.Value<int?>("banRounds") ?? 1;
            int round = draft == null ? 1 : draft.Value<int?>("banRound") ?? 1;
            return rounds > 1
                ? Lang.T("lobby.ban_round_of_each_team", round, rounds)
                : Lang.T("lobby.bans_each_team_bans_one");
        }

        // Before the draft: what it waits for (players per team, then Ready).
        private string WaitingText()
        {
            int needed = state.Value<int?>("minPerTeam") ?? 1;
            int a = state["teams"][0].Value<int>("seated"), b = state["teams"][1].Value<int>("seated");
            JObject lobby = state["lobbyReady"] as JObject;
            if (a < needed || b < needed)
                return Lang.T("lobby.waiting_for_players_the_draft", needed, TeamName(0), a, TeamName(1), b);
            if (lobby != null)
                return Lang.T("lobby.teams_are_full_the_draft", lobby.Value<int>("count"), lobby.Value<int>("needed"));
            return Lang.T("lobby.the_draft_starts_in_a");
        }

        private static float Pulse() { return Mathf.PingPong(Time.unscaledTime * 2.2f, 1f); }

        private void Blink(Button button, bool on)
        {
            Image image = button == null ? null : button.targetGraphic as Image;
            if (image == null) return;
            Color normal;
            if (!blinkBase.TryGetValue(image, out normal)) { normal = image.color; blinkBase[image] = normal; }
            image.color = on && button.interactable && button.gameObject.activeInHierarchy ? Color.Lerp(normal, Color.white, Pulse() * .55f) : normal;
        }

        private void Blinking()
        {
            if (notice != null && blinkNotice) notice.color = Color.Lerp(Gold, Color.white, Pulse());
            if (draftTitle != null) draftTitle.color = blinkDraft ? Color.Lerp(Gold, Color.white, Pulse()) : Gold;
            Blink(ready, true);
            Blink(claim, true);
            for (int team = 0; team < 2; team++) Blink(teamPick.Join(team), Seat == null);
        }

        // A server link opened meanwhile: a row of its own under the header, so it covers nothing.
        private void BuildLink(Transform panel)
        {
            RectTransform row = Row(panel, "Server link", 34); linkRow = row.gameObject;
            linkText = Label(row, "", 15, Gold, 0); Flexible(linkText.transform, 1);
            Width(ButtonAt(row, Lang.T("link.leave_and_join"), delegate { linkLeave(); }, Blue, 32).transform, 220);
            Width(ButtonAt(row, Lang.T("link.ignore"), delegate { linkIgnore(); }, Card, 32).transform, 170);
            linkRow.SetActive(false);
        }

        internal void Link(string address, Action leave, Action ignore)
        {
            if (linkFor == address) return;
            linkFor = address; linkLeave = leave; linkIgnore = ignore;
            if (address != null) linkText.text = Lang.T("link.waiting", address);
            linkRow.SetActive(address != null);
        }

        // What the timer texts were last built from (Update): they change at
        // most once a second, so they are not built again every frame.
        private GridLayoutGroup hullGrid;
        private const float BlinkSteps = 15;
        private JToken confirmedValues;   // the server's values while a fit shown ahead of its answer is out (Fit)
        private float nextBlink;
        private JObject timerState;
        private int timerLeft, timerIdle;
        private bool timerRecent;
        private string timerLanguage;

        private void Update()
        {
            GameMenuStatus();
            if (state == null) return;
            // A colour change redraws the panel's whole canvas: the pulse moves in steps, BlinkSteps a second, not every frame.
            if (Time.unscaledTime >= nextBlink) { nextBlink = Time.unscaledTime + 1f / BlinkSteps; Blinking(); }
            // Keep four compact illustrated cards where they fit, and wrap
            // on narrower canvases without clipping the final column.
            if (hullGrid == null) hullGrid = draftGrid.GetComponent<GridLayoutGroup>();
            float gridWidth = ((RectTransform)draftGrid.parent).rect.width;
            int columns = Mathf.Clamp((int)((gridWidth + 4) / 224), 1, 4);
            hullGrid.constraintCount = columns;
            hullGrid.cellSize = new Vector2(Mathf.Max(1, (gridWidth - 4 * (columns - 1)) / columns), 64);
            bool active = Phase == "active";
            double left = Rules.Countdown(state.Value<double>(active ? "secondsLeft" : "phaseSecondsLeft"), Time.unscaledTime - receivedAt);
            double extension = state.Value<double>("lastExtension");
            bool recent = extension > 0 && active
                && state.Value<double>("extensionAge") + Time.unscaledTime - receivedAt < 6;
            JToken engageLeft = state["engageLeft"];
            bool engaging = active && engageLeft != null && engageLeft.Type != JTokenType.Null;
            double idle = engaging ? Rules.Countdown(engageLeft.Value<double>(), Time.unscaledTime - receivedAt) : 0;
            // Everything the texts below show: the whole seconds the clocks
            // read, the idle warning (-2 none, -1 the hull giving way), the
            // extension notice and the language; the rest is in the state.
            int leftWhole = left > 0 ? (int)left : 0;
            int idleKey = !engaging || idle >= 60 ? -2 : idle <= 0 ? -1 : (int)idle;
            string language = Lang.Current;
            if (timerState == state && timerLeft == leftWhole && timerIdle == idleKey && timerRecent == recent
                && timerLanguage == language) return;
            timerState = state; timerLeft = leftWhole; timerIdle = idleKey; timerRecent = recent; timerLanguage = language;
            string time = Clock(left);
            int bonus = (int)Math.Round(extension, MidpointRounding.AwayFromZero);
            string added = recent ? "   +" + Clock(bonus) : "";
            string engage = "";
            if (engaging && idle < 60)
                engage = "   " + (idle <= 0 ? Lang.T("lobby.no_engagement_hull_giving_way") : Lang.T("lobby.no_engagement", Clock(idle)));
            string label = active ? "" : PhaseLabel() + " ";
            votePanel.Clock(time, leftWhole);
            clock.text = Phase == "waiting" || Phase == "" ? "" : label + time + added;
            compact.text = (active ? "" : PhaseLabel() + " ") + time + added + engage + "   ·   F8";
            // In battle the native timer panel carries "<map> - F8" (and the
            // no-combat warning) in place of "Patrulha solo"; no extra bar.
            PromodPanel.BattleTitle((RichText.Plain(state.Value<string>("map"), 60) ?? "Promod") + (engage.Length > 0 ? "  ·" + engage : "") + " - F8");
            compact.color = engage.Length > 0 ? new Color(1, .6f, .45f) : Color.white;
            if (Drafting && draftTitle != null) draftTitle.text = DraftTitle() + "   " + time;
        }

        // Whose turn it is, the name in gold (the stats line takes rich text;
        // a name cannot open a tag).
        // At most two names: a card has no room for the five of a 25v25.
        private static string Turns(List<string> names)
        {
            return names.Count == 0 ? Turn(null) : string.Join(", ", names.Take(2).Select(name => Turn(name)).ToArray()) + (names.Count > 2 ? " +" + (names.Count - 2) : "");
        }

        private static string Turn(string name)
        {
            return name == null ? Lang.T("lobby.ai") : "<color=#" + ColorUtility.ToHtmlStringRGB(Gold) + ">" + RichText.Plain(name, 60) + "</color>";
        }

        private string PhaseLabel()
        {
            switch (Phase)
            {
                case "draft-bans": return Lang.T("lobby.bans_title");
                case "draft-picks": return Lang.T("lobby.picks");
                case "loadout": return Draft != null && Draft.Value<bool>("choosing") ? Lang.T("lobby.ship_choice") : Lang.T("lobby.preparation");
                case "loading": return Lang.T("lobby.loading");
                case "intermission": return Lang.T("lobby.round_over_title");
                default: return "";
            }
        }

        private static string Clock(double seconds) { return Rules.Clock(seconds); }

        private void BuildResults()
        {
            RectTransform box = Box(full.transform, "Resultado da batalha", 8);
            box.anchorMin = new Vector2(.01f, .025f); box.anchorMax = new Vector2(.99f, .975f);
            box.offsetMin = box.offsetMax = Vector2.zero;
            box.GetComponent<Image>().color = Ink;
            resultTitle = Label(box, Lang.T("lobby.result"), 38, Gold, 52);
            resultInfo = Label(box, "", 16, Muted, 30);
            resultsBody = Row(box, "Estatísticas por equipe", 0); Flexible(resultsBody, 1, true);
            ButtonAt(box, Lang.T("lobby.continue"), delegate { resultsWindow.SetActive(false); PromodPanel.SyncBattleInput(); }, Blue, 36);
            resultsWindow = box.gameObject; resultsWindow.SetActive(false);
            votePanel = new VotePanel(full.transform, send, delegate { voteAgain.gameObject.SetActive(true); });
        }

        private void ShowResults()
        {
            if (lastResult == null) return;
            string outcome = lastResult.Value<string>("outcome");
            resultTitle.text = outcome == "victory" ? Lang.T("lobby.victory") : outcome == "defeat" ? Lang.T("lobby.defeat")
                : outcome == "draw" ? Lang.T("lobby.draw_title") : Lang.T("lobby.battle_result");
            resultTitle.color = outcome == "victory" ? new Color(.4f, .9f, .55f)
                : outcome == "defeat" ? new Color(1, .4f, .35f) : Gold;
            int winner = lastResult.Value<int>("winner");
            string winningNation = winner < 0 ? Lang.T("lobby.draw") : Lang.T("lobby.won", TeamName(winner));
            resultInfo.text = lastResult.Value<string>("map") + "  ·  " + Clock(lastResult.Value<double>("seconds"))
                + "  ·  " + winningNation;
            Clear(resultsBody);
            for (int team = 0; team < 2; team++)
            {
                RectTransform side = Box(resultsBody, "Resultado equipe " + team, 4); Flexible(side, 1);
                JToken totals = lastResult["teams"][team];
                Label(side, TeamName(team).ToUpperInvariant(), 22, team == winner ? Gold : Muted, 32);
                Label(side, Lang.T("lobby.damage_dealt", totals.Value<double>("hullDamage").ToString("N0"))
                    + "  ·  " + Lang.T("lobby.ships_lost", totals.Value<int>("lost")), 15, Muted, 26);
                ResultRow(side, Lang.T("lobby.captain_ship"), Lang.T("lobby.damage"), Lang.T("lobby.kills"), Lang.T("lobby.assists"), "XP", null);
                Transform scroll = Scroll(side, "Placar");
                foreach (JToken row in lastResult["rows"])
                {
                    if (row.Value<int>("team") != team) continue;
                    string status = row.Value<string>("status"), wood = WoodPick.Tag(row.Value<string>("wood"));
                    if (wood.Length > 0) wood = "\n" + wood;
                    string details = row.Value<string>("name") + "\n" + row.Value<string>("ship") + wood
                        + "\n" + (status == "sunk" ? Lang.T("lobby.sunk") : status == "struck" ? Lang.T("lobby.struck") : Lang.T("lobby.afloat"))
                        + "\n" + Lang.T("lobby.damage_taken", row.Value<double>("damageTaken").ToString("N0"))
                        + "\n" + Lang.T("lobby.enemy_crew_killed", row.Value<double>("crewKilled").ToString("N0"));
                    // Aim accuracy: the median gap of this captain's shots from the server's ideal shot.
                    if (row.Value<int?>("aimShots") > 0)
                        details += "\n" + Lang.T("lobby.aim", row.Value<double>("aimGap").ToString("0.0"), row.Value<int>("aimShots"));
                    ResultRow(scroll, row.Value<string>("name") + "\n" + row.Value<string>("ship") + wood,
                        row.Value<double>("hullDamage").ToString("N0"), row.Value<int>("kills").ToString(),
                        row.Value<int>("assists").ToString(), row.Value<int>("xp").ToString(), details);
                }
            }
            resultsWindow.SetActive(true); resultsWindow.transform.SetAsLastSibling();
            PromodPanel.SyncBattleInput();
        }

        private void ResultRow(Transform parent, string captain, string damage, string kills, string assists, string xp, string tip)
        {
            RectTransform row = Row(parent, "Linha do placar", tip == null ? 26 : 4 + 21 * captain.Split('\n').Length);
            Text name = Label(row, captain, 14, Color.white, 0); Flexible(name.transform, 1);
            if (tip != null) HoverTip.Attach(name.gameObject, tip, font);
            string[] values = { damage, kills, assists, xp }; int[] widths = { 100, 42, 42, 64 };
            for (int i = 0; i < values.Length; i++)
            {
                Text text = Label(row, values[i], 14, Muted, 0); Width(text.transform, widths[i]);
                text.alignment = TextAnchor.MiddleRight;
            }
        }

        // A ship's frame and planking, the width of its card: too long for beside its picture.
        private void WoodLine(Transform parent, string wood)
        {
            if (wood.Length == 0) return;
            HoverTip.Attach(Label(parent, wood, 11, Muted, 16).gameObject, wood, font);
        }

        private void Build()
        {
            full = Rect(transform, "Lobby").gameObject; Stretch((RectTransform)full.transform);
            full.AddComponent<Image>().color = new Color(0, 0, 0, .72f);
            // Behind the team pick; a round's own pages are on plain ink.
            RectTransform scene = Rect(full.transform, "Harbour"); scene.anchorMin = scene.anchorMax = scene.pivot = new Vector2(.5f, .5f);
            backdrop = scene.gameObject.AddComponent<Image>(); backdrop.sprite = PromodTeamPick.Picture("harbour"); backdrop.raycastTarget = false; backdrop.enabled = false;
            AspectRatioFitter cover = scene.gameObject.AddComponent<AspectRatioFitter>(); cover.aspectMode = AspectRatioFitter.AspectMode.EnvelopeParent;
            if (backdrop.sprite != null) cover.aspectRatio = backdrop.sprite.rect.width / backdrop.sprite.rect.height;
            RectTransform panel = Rect(full.transform, "Panel");
            panel.anchorMin = new Vector2(.008f, .012f); panel.anchorMax = new Vector2(.992f, .988f);
            panel.offsetMin = panel.offsetMax = Vector2.zero;
            panelBack = panel.gameObject.AddComponent<Image>(); panelBack.color = Ink; VBox(panel, 4, 6);
            RectTransform header = Row(panel, "Header", 38);
            RectTransform small = Rect(header, "Arena"); Width(small, 38); arenaSmall = small.gameObject.AddComponent<Image>(); arenaSmall.preserveAspect = true;
            small.gameObject.AddComponent<Pointer>().Over = delegate(bool over)
            {
                arenaLarge.gameObject.SetActive(over && arenaLarge.sprite != null);
                arenaLarge.transform.SetAsLastSibling();
            };
            RectTransform large = Rect(full.transform, "Arena large"); large.anchorMin = large.anchorMax = large.pivot = new Vector2(0, 1);
            large.anchoredPosition = new Vector2(20, -62); large.sizeDelta = new Vector2(512, 512);
            arenaLarge = large.gameObject.AddComponent<Image>(); arenaLarge.raycastTarget = false; arenaLarge.preserveAspect = true;
            small.gameObject.SetActive(false); large.gameObject.SetActive(false);
            title = Label(header, "PROMOD", 24, Gold, 0); Flexible(title.transform, 1);
            // The career and its rank bar sit in the header, between the
            // title and the phase clock.
            careerButton = ButtonAt(header, Lang.T("lobby.your_career"), delegate
            {
                if (state != null && state["career"] != null) ShowCareer((JObject)state["career"]);
            }, Card, 30);
            Width(careerButton.transform, 330);
            // Along the button's lower edge.
            RectTransform progress = Rect(careerButton.transform, "Progresso de patente"); Element(progress).ignoreLayout = true;
            progress.anchorMin = Vector2.zero; progress.anchorMax = new Vector2(1, 0); progress.pivot = new Vector2(.5f, 0); progress.sizeDelta = new Vector2(0, 4); progress.anchoredPosition = Vector2.zero;
            Image track = progress.gameObject.AddComponent<Image>(); track.color = Card * 2; track.raycastTarget = false;
            RectTransform fill = Rect(progress, "XP"); Stretch(fill);
            careerFill = fill.gameObject.AddComponent<Image>(); careerFill.color = Gold; careerFill.raycastTarget = false;
            clock = Label(header, "", 18, Color.white, 0); Width(clock.transform, 230);
            clock.alignment = TextAnchor.MiddleRight;
            // Collapsing only means something in battle (the lobby has
            // nowhere to go); Status shows it then.
            collapse = ButtonAt(header, Lang.T("lobby.back_to_the_game_f8"), Toggle, Card, 38); Width(collapse.transform, 170);
            leave = ButtonAt(header, Lang.T("browser.leave_server"), PromodClient.LeaveServer, Card, 30); Width(leave.transform, 170);
            BuildLink(panel);
            // The game menu's actions, for when Esc brings this panel (ship out of the fight).
            RectTransform menu = Row(panel, "Menu do jogo", 34); gameMenu = menu.gameObject;
            Text menuLabel = Label(menu, Lang.T("lobby.menu"), 14, Gold, 0); Width(menuLabel.transform, 60);
            menuSettings = ButtonAt(menu, Lang.T("lobby.options"), OpenSettings, Card, 32);
            menuSurrender = ButtonAt(menu, Lang.T("lobby.strike_your_colours"), delegate { Confirm(menuSurrender, GameMenu.Surrender); }, Card, 32);
            menuLeaveBattle = ButtonAt(menu, Lang.T("lobby.leave_the_battle_stay_on"), delegate { GameMenu.LeaveBattle(); }, Card, 32);
            menuLeaveServer = ButtonAt(menu, Lang.T("lobby.leave_the_server"), delegate { Confirm(menuLeaveServer, PromodClient.LeaveServer); }, Card, 32);
            menuQuit = ButtonAt(menu, Lang.T("lobby.quit_the_game"), delegate { Confirm(menuQuit, GameMenu.Quit); }, new Color(.45f, .16f, .14f, 1), 32);
            foreach (Button button in new[] { menuSettings, menuSurrender, menuLeaveBattle, menuLeaveServer, menuQuit })
                Flexible(button.transform, 1);
            gameMenu.SetActive(false);
            teamPick = new PromodTeamPick(panel, new[] { TeamName(0), TeamName(1) }, new[] { Blue, Red },
                                          delegate(int team) { send(new JObject(new JProperty("action", "seat"), new JProperty("team", team))); },
                                          delegate(int slot) { Call("take", slot); });
            teamPick.Shown = false;
            RectTransform body = Row(panel, "Body", 0); Flexible(body, 1, true); bodyArea = body;
            RectTransform centre = Rect(body, "Rodada"); Flexible(centre, 2.8f);
            VBox(centre, 0, 0);

            RectTransform draft = Box(centre, "Draft", 4); Flexible(draft, 1, true); draftBox = draft.gameObject;
            draftTitle = Label(draft, "DRAFT", 18, Gold, 30);
            draftHint = Label(draft, "", 14, Muted, 40);
            draftGrid = Grid(draft, "Navios do modo");

            RectTransform ships = Box(centre, "Seleção de navio", 4); Flexible(ships, 1, true); fitBox = ships.gameObject;
            RectTransform pick = Row(ships, "Navio", 42);
            shipSelector = ShipDropdown(pick); Flexible(shipSelector.transform, 1);
            claim = ButtonAt(pick, Lang.T("lobby.sail_this_ship"), delegate
            {
                send(new JObject(new JProperty("action", "claim"), new JProperty("hull", preset)));
            }, Blue, 42);
            Width(claim.transform, 230);
            ready = ButtonAt(pick, Lang.T("common.ready"), delegate { Call("ready"); }, Gold, 42); Width(ready.transform, 120);
            // What of the player's loadout this ship leaves off here, and why
            // (the server's answer; the Captain tab edits it).
            loadoutNote = Label(ships, "", 13, new Color(1, .72f, .45f), 0);
            loadoutNote.supportRichText = true; loadoutNote.gameObject.SetActive(false);
            // As in the Captain tab: left the ship, right what is fitted on it.
            RectTransform sides = Row(ships, "Fitting sides", 0); Flexible(sides, 1, true); sides.GetComponent<HorizontalLayoutGroup>().spacing = 8;
            RectTransform left = Rect(sides, "Ship side"); Flexible(left, ShipShare); VBox(left, 4, 0);
            woodRow = Row(left, "Madeira", 30);
            Text woodLabel = Label(woodRow, Lang.T("loadout.hull"), 14, Gold, 0); Width(woodLabel.transform, 84);
            wood = new WoodPick(woodRow, delegate(string key)
            {
                send(new JObject(new JProperty("action", "fit"), new JProperty("preset", preset), new JProperty("wood", key)));
            }, delegate(string key) { fitting.PreviewWood(key); });
            Flexible(wood.Pick.transform, 1);
            woodRow.gameObject.SetActive(false);
            wood.Pick.targetGraphic.color = Card * 1.5f;
            RectTransform sheet = Rect(left, "Ship card"); Flexible(sheet, 1, true);
            guns = new GunPick(left, delegate(int mode)
            {
                send(new JObject(new JProperty("action", "fit"), new JProperty("preset", preset), new JProperty("cannonMode", GunPick.Modes[mode])));
            });
            RectTransform right = Rect(sides, "Fitting"); Flexible(right, 1 - ShipShare); right.gameObject.AddComponent<Image>().color = Ink;
            fitting = FittingSlots.Create(right, new PromodShipCard(sheet));
            fitting.Changed = Fit;
            rosterArea = Row(body, "Equipes", 0); Flexible(rosterArea, 1.5f);
            for (int team = 0; team < 2; team++)
            {
                int selectedTeam = team; Color color = team == 0 ? Blue : Red;
                RectTransform column = Box(rosterArea, team == 0 ? "Equipe azul" : "Equipe vermelha", 4); Flexible(column, 1);
                RectTransform heading = Row(column, "Nação", 34);
                RectTransform flag = Rect(heading, "Bandeira"); Width(flag, 48);
                teamFlags[team] = flag.gameObject.AddComponent<Image>(); teamFlags[team].preserveAspect = true;
                flag.gameObject.SetActive(false);
                teamTitles[team] = Label(heading, TeamName(team).ToUpperInvariant(), 20, color, 0);
                Flexible(teamTitles[team].transform, 1);
                teamStats[team] = Label(column, Lang.T("lobby.waiting"), 14, Muted, 44); teamStats[team].supportRichText = true;
                teamRows[team] = Scroll(column, "Cinco capitães");
                seat[team] = ButtonAt(column, Lang.T("lobby.join_this_team"), delegate
                {
                    send(new JObject(new JProperty("action", "seat"), new JProperty("team", selectedTeam)));
                }, color, 42);
            }
            RectTransform footer = Row(panel, "Footer", 36);
            notice = Label(footer, Lang.T("lobby.connecting_to_promod"), 14, Muted, 0); Flexible(notice.transform, 1);
            unseat = ButtonAt(footer, Lang.T("lobby.spectator"), delegate { Call("unseat"); }, Card, 40); Width(unseat.transform, 120);
            lastResults = ButtonAt(footer, Lang.T("lobby.last_result"), ShowResults, Card, 32); Width(lastResults.transform, 150);
            lastResults.gameObject.SetActive(false);
            voteAgain = ButtonAt(footer, Lang.T("lobby.vote_open"), delegate { votePanel.Open(); voteAgain.gameObject.SetActive(false); }, Blue, 32); Width(voteAgain.transform, 120);
            voteAgain.gameObject.SetActive(false);
            // The round ends for the team once every captain of it votes.
            concede = ButtonAt(footer, Lang.T("lobby.surrender_the_round"), delegate
            {
                JObject vote = state == null ? null : state["concede"] as JObject;
                send(new JObject(new JProperty("action", "concede"),
                                 new JProperty("vote", vote == null || !vote.Value<bool>("yours"))));
            }, new Color(.45f, .16f, .14f, 1), 40);
            Width(concede.transform, 230); concede.gameObject.SetActive(false);
            spectate = ButtonAt(footer, Lang.T("lobby.watch_the_battle"), delegate { Call("watch"); }, Card, 40); Width(spectate.transform, 180);
            resume = ButtonAt(footer, Lang.T("lobby.back_to_the_battle"), delegate { Call("resume"); }, Blue, 40);
            Width(resume.transform, 180); resume.gameObject.SetActive(false);
            // A small bar under the native battle clock, clear of the ship
            // status (top left) and the target panel (top right).
            RectTransform bar = Rect(transform, "Battle bar");
            bar.anchorMin = bar.anchorMax = bar.pivot = new Vector2(.5f, 1);
            bar.anchoredPosition = new Vector2(0, -68); bar.sizeDelta = new Vector2(330, 22);
            Button open = ButtonAt(bar, "", Toggle, new Color(.035f, .055f, .08f, .55f), 22);
            Stretch((RectTransform)open.transform);
            compact = open.GetComponentInChildren<Text>(); compact.fontSize = 12;
            compact.horizontalOverflow = HorizontalWrapMode.Overflow;
            mini = bar.gameObject; mini.SetActive(false);
            BuildResults(); Status(false, "");
            RectTransform popup = Box(transform, "Carreira", 18);
            popup.anchorMin = popup.anchorMax = popup.pivot = new Vector2(.5f, .5f);
            popup.sizeDelta = new Vector2(620, 560);
            Label(popup, Lang.T("lobby.promod_career"), 22, Gold, 34);
            Transform details = Scroll(popup, "Estatísticas da carreira");
            careerDetails = Label(details, "", 17, Color.white, 470);
            ButtonAt(popup, Lang.T("common.close"), delegate { careerPopup.SetActive(false); }, Blue, 38);
            careerPopup = popup.gameObject; careerPopup.SetActive(false);
        }

        // The fit's own call failed (PromodPanel.FitFailed): what the server last said is shown again.
        internal void FitFailed()
        {
            if (confirmedValues == null || equipment == null) return;
            equipment["values"] = confirmedValues; confirmedValues = null;
            fitting.Show(Fitted());
        }

        // A later fit of this ship still waits to go (LobbySession.WaitingFit) when an earlier one's
        // answer came (Equipment): what it sends stays shown, so the next click builds on it, not on
        // that answer, and the pick does not blink out meanwhile.
        internal void FitAhead(string ship, JObject values)
        {
            if (ship != preset || equipment == null || values == null) return;
            if (confirmedValues == null) confirmedValues = equipment["values"].DeepClone();
            equipment["values"] = values.DeepClone();
            fitting.Show(Fitted());
        }

        // Modules and books go with the whole fitting, perks on their own.
        private void Fit(string kind, List<int> items)
        {
            if (kind == "perks")
            {
                send(new JObject(new JProperty("action", "perks"), new JProperty("preset", preset), new JProperty("perks", new JArray(items.Where(i => i != 0)))));
                return;
            }
            JObject values = BrowserRules.FitValues(equipment, kind, items);
            send(new JObject(new JProperty("action", "fit"), new JProperty("preset", preset), new JProperty("values", values.DeepClone())));
            // Shown at once rather than after the server's answer; its equipment reply (Equipment) then shows
            // what it kept, which differs only if it left something off. A failed call puts back what the
            // server last said (Status).
            if (confirmedValues == null) confirmedValues = equipment["values"].DeepClone();
            equipment["values"] = values;
            fitting.Show(Fitted());
        }

        // The shown ship as the server has it, for the card and the slots.
        private FittingSlots.Model Fitted()
        {
            if (equipment == null || ItemTemplateDB.Instance == null) return null;
            var model = new FittingSlots.Model { Key = preset, Locked = equipmentLocked, Hull = ItemTemplateDB.Instance.GetItemTemplate(equipment.Value<int>("templateId")) as ShipTemplate,
                                                 Wood = shownWood == null ? null : OfficialLoadouts.WoodOf(shownWood), PerkLevel = perks == null ? null : perks.Value<int?>("level") };
            Action<JToken> known = choice =>
            {
                ItemTemplate item = ItemTemplateDB.Instance.GetItemTemplate(choice.Value<int>("id"));
                if (item == null || !ItemRules.Same(item.Name, choice.Value<string>("name"))) model.Names[choice.Value<int>("id")] = choice.Value<string>("name");
            };
            foreach (string kind in new[] { "modules", "books" })
            {
                model.Held[kind] = equipment["values"][kind].Select(i => (int)i).ToList();
                model.Choices[kind] = model.Held[kind].Select(i => new List<int>()).ToList();
                foreach (JToken slot in equipment["slots"].Where(s => s.Value<string>("kind") == kind))
                {
                    int at = slot.Value<int>("index"); if (at < 0 || at >= model.Choices[kind].Count || slot["choices"] == null) continue;
                    foreach (JToken choice in slot["choices"]) if (choice.Value<int>("id") != 0) { known(choice); model.Choices[kind][at].Add(choice.Value<int>("id")); }
                }
            }
            model.Held["perks"] = new List<int>(); model.Choices["perks"] = new List<List<int>>();
            if (perks == null) return model;
            model.Held["perks"] = perks["selected"].Select(i => (int)i).ToList();
            // Points: a perk with levels costs its own and the lower ones' (Economy.officer_perk_points_spent);
            // a fixed level has none. Of one perk only one level can be held.
            var costs = new Dictionary<int, int>(); var ladder = new Dictionary<int, int>(); var offered = new List<int>(); int group = 0;
            foreach (JToken perk in perks["groups"])
            {
                int total = 0; group++;
                foreach (JToken choice in perk["choices"])
                {
                    int id = choice.Value<int>("id"), cost = choice.Value<int?>("cost") ?? 0; total += cost; known(choice); offered.Add(id);
                    costs[id] = perk.Value<bool>("levelBased") ? total : cost; if (perk.Value<bool>("levelBased")) ladder[id] = group;
                }
            }
            for (int i = 0; i < Math.Max(perks.Value<int>("maxPerks"), model.Held["perks"].Count); i++) model.Choices["perks"].Add(offered);
            model.Clash = (a, b) => OfficialLoadouts.Clash(a, b) || ladder.ContainsKey(a) && ladder.ContainsKey(b) && ladder[a] == ladder[b];
            int budget = perks.Value<int?>("budget") ?? 0;
            if (model.PerkLevel == null)
                model.Refused = (kind, items) => kind == "perks" && items.Sum(i => costs.ContainsKey(i) ? costs[i] : 0) > budget ? Lang.T("lobby.not_enough_points") : null;
            return model;
        }

        private void ShowGuns()
        {
            if (equipment == null) { guns.Show(null, null, null, 0, null); return; }
            List<int> fitted = equipment["values"]["cannons"].Select(i => (int)i).ToList();
            var names = new Dictionary<int, string>(); var decks = new List<int>();
            foreach (JToken slot in equipment["slots"].Where(x => x.Value<string>("kind") == "cannons").OrderBy(x => x.Value<int>("index")))
            {
                decks.Add(slot.Value<int>("nativeSlot"));
                foreach (JToken choice in slot["choices"] ?? new JArray())
                {
                    int id = choice.Value<int>("id"); if (!fitted.Contains(id) || ItemTemplateDB.Instance == null) continue;
                    ItemTemplate item = ItemTemplateDB.Instance.GetItemTemplate(id);
                    if (item == null || !ItemRules.Same(item.Name, choice.Value<string>("name"))) names[id] = choice.Value<string>("name");
                }
            }
            guns.Show(fitted, decks, equipment.Value<string>("gunFamilyLabel"), Array.IndexOf(GunPick.Modes, equipment.Value<string>("cannonMode")), names);
        }

        private string DraftTitle()
        {
            JObject draft = Draft;
            if (draft == null) return "DRAFT";
            if (Phase == "draft-bans")
            {
                string round = draft.Value<int>("banRounds") > 1 ? " · " + Lang.T("lobby.round", draft.Value<int>("banRound"), draft.Value<int>("banRounds")) : "";
                return (draft.Value<bool>("youBan") ? Lang.T("lobby.ban_your_choice") : Lang.T("lobby.bans_title")) + round;
            }
            if (Rules.FreePick(draft)) return Lang.T("lobby.free_pick_title");
            // Both teams pick at once; the title follows the viewer's team.
            int turn = draft["turn"] == null || draft["turn"].Type == JTokenType.Null ? -1 : draft.Value<int>("turn");
            if (turn < 0) return Lang.T("lobby.picks");
            int before = Rules.PicksBefore(draft);
            List<string> now = Rules.OnTurn(draft["teams"][turn]);
            return draft.Value<bool>("youPick") ? Lang.T("lobby.pick_your_turn")
                : before == 1 ? Lang.T("lobby.pick_you_next") : before > 1 ? Lang.T("lobby.pick_until_you", before)
                : Lang.T("lobby.pick_turn_of", now.Count == 0 ? Lang.T("lobby.ai") : now[0] + (now.Count > 1 ? " +" + (now.Count - 1) : ""));
        }

        // The draft's ship buttons, by hull: made once for the round's ships, then repainted on each ban,
        // pick or nomination instead of being destroyed and made again.
        private sealed class DraftButton { public Button Button; public Image Back, Icon; public Text Caption; }
        private readonly Dictionary<string, DraftButton> draftHulls = new Dictionary<string, DraftButton>();
        private string draftHullsFor, draftAction;

        private void BuildDraftGrid()
        {
            JObject draft = Draft;
            draftButtons.Clear();
            if (draft == null) { Clear(draftGrid); draftHulls.Clear(); draftHullsFor = null; return; }
            draftTitle.text = DraftTitle();
            var bans = new HashSet<string>(draft["bans"].Select(b => (string)b));
            var allowed = new HashSet<string>();
            bool banning = Phase == "draft-bans" && draft.Value<bool>("youBan");
            // In a free pick a captain with a ship may still change it.
            bool free = Rules.FreePick(draft);
            bool picking = Phase == "draft-picks" && (draft.Value<bool>("youPick") || free && draft["legalPicks"] != null);
            JToken options = banning ? draft["banOptions"] : picking ? draft["legalPicks"] : null;
            if (options != null) foreach (JToken hull in options) allowed.Add((string)hull);
            var picked = new HashSet<string>();
            // Several of a ship allowed: how many the player's own team has.
            bool copies = (draft.Value<int?>("copiesPerShip") ?? 1) > 1; var own = new Dictionary<string, int>();
            for (int team = 0; team < 2; team++)
            {
                JToken side = draft["teams"][team];
                string nomination = side.Value<string>("nomination");
                if (!string.IsNullOrEmpty(nomination)) bans.Add(nomination);
                if (copies && Seat != null && team != Seat) continue;
                foreach (JToken hull in side["picks"])
                {
                    int had; own.TryGetValue((string)hull, out had); own[(string)hull] = had + 1;
                    picked.Add((string)hull);
                }
            }
            draftHint.text = banning ? (draft.Value<bool>("hiddenBans")
                    ? Lang.T("lobby.ban_hint_hidden")
                    : Lang.T("lobby.ban_hint_open"))
                : free ? Lang.T("lobby.free_pick_hint")
                : picking ? Lang.T("lobby.your_turn_pick_the_ship_hint")
                : Lang.T("lobby.each_player_picks_their_own");
            draftAction = banning ? "ban" : "pick";   // read when a button is pressed
            string ships = Lang.Current + "|" + string.Join("|", state["shipChoices"].Select(c => c.Value<string>("preset") + ":" + c.Value<string>("name")).ToArray());
            if (ships != draftHullsFor) { Clear(draftGrid); draftHulls.Clear(); draftHullsFor = ships; }
            foreach (JToken choice in state["shipChoices"])
            {
                string hull = choice.Value<string>("preset");
                // Banned or picked instead of the rate: a card has no room for both.
                string tag = bans.Contains(hull) ? Lang.T("lobby.banned_tag") : picked.Contains(hull) ? Lang.T("lobby.picked_tag") + (copies ? " ×" + own[hull] : "") : null;
                string text = choice.Value<string>("name") + "\n" + (tag ?? PromodLoadoutView.RateName(choice.Value<int>("rate"))) + " · "
                    + choice.Value<double>("br").ToString("0.#") + " BR";
                Color colour = bans.Contains(hull) ? new Color(.25f, .1f, .1f, 1) : picked.Contains(hull) ? new Color(.12f, .2f, .27f, 1) : Card;
                DraftButton made;
                if (!draftHulls.TryGetValue(hull, out made))
                {
                    Button button = ButtonAt(draftGrid, text, delegate
                    {
                        send(new JObject(new JProperty("action", draftAction), new JProperty("hull", hull)));
                    }, colour, 0);
                    made = new DraftButton { Button = button, Back = (Image)button.targetGraphic, Caption = button.GetComponentInChildren<Text>() };
                    made.Caption.fontSize = 13;
                    made.Icon = HullImage(button.transform, hull, 72, 48);
                    if (made.Icon != null)
                    {
                        RectTransform rect = made.Icon.rectTransform;
                        rect.anchorMin = rect.anchorMax = rect.pivot = new Vector2(0, .5f);
                        rect.anchoredPosition = new Vector2(4, 0);
                        made.Caption.rectTransform.offsetMin = new Vector2(80, 2);
                        made.Caption.rectTransform.offsetMax = new Vector2(-4, -2);
                        made.Caption.alignment = TextAnchor.MiddleLeft;
                    }
                    draftHulls[hull] = made;
                }
                if (made.Caption.text != text) made.Caption.text = text;
                if (made.Back.color != colour) made.Back.color = colour;
                made.Button.interactable = !busy && allowed.Contains(hull);
                draftButtons.Add(new KeyValuePair<Button, bool>(made.Button, allowed.Contains(hull)));
                if (made.Icon != null)
                {
                    Color tint = new Color(1, 1, 1, bans.Contains(hull) ? .35f : 1);
                    if (made.Icon.color != tint) made.Icon.color = tint;
                }
            }
        }

        private void ShowCareer(JObject career)
        {
            inspectedCareer = career.Value<string>("id");
            JToken stats = career["stats"];
            JObject reward = career["lastReward"] as JObject;
            careerDetails.text = career.Value<string>("name") + "\n" + career.Value<string>("title")
                + "\n\n" + career.Value<long>("xp") + " XP"
                + (career.Value<bool>("maxRank") ? " · " + Lang.T("lobby.highest_rank") : "\n" + Lang.T("lobby.xp_to_the_next_rank", career.Value<long>("xpToNext")))
                + "\n\n" + Lang.T("lobby.rounds", stats.Value<long>("rounds"))
                + "\n" + Lang.T("lobby.victories_defeats_draws", stats.Value<long>("wins"), stats.Value<long>("losses"), stats.Value<long>("draws"))
                + "\n" + Lang.T("lobby.kills_ships_lost", stats.Value<long>("kills"), stats.Value<long>("shipsLost"))
                + "\n" + Lang.T("lobby.damage_dealt_to_enemy_ships", stats.Value<double>("hullDamage").ToString("0"))
                + (reward == null ? "" : "\n\n" + Lang.T("lobby.last_round_xp", reward.Value<long>("xp")))
                + "\n\n" + Lang.T("lobby.ranks_are_cosmetic");
            careerPopup.SetActive(true);
            careerPopup.transform.SetAsLastSibling();
        }

        private List<JToken> Choices()
        {
            var all = new List<JToken>();
            if (state == null) return all;
            foreach (JToken choice in state["shipChoices"]) all.Add(choice);
            JObject draft = Draft;
            int? team = Seat;
            if (Phase != "loadout" || draft == null || team == null) return all;
            var picks = draft["teams"][team.Value]["picks"].Select(p => (string)p).Distinct().ToList();
            return picks.Select(p => all.FirstOrDefault(c => c.Value<string>("preset") == p)).Where(c => c != null).ToList();
        }

        private void BuildShipChoices()
        {
            rebuildingShips = true;
            shipSelector.ClearOptions();
            var labels = new List<string>(); int selected = 0;
            JObject draft = Draft;
            int? team = Seat;
            JToken side = draft != null && team != null ? draft["teams"][team.Value] : null;
            foreach (JToken item in Choices())
            {
                string hull = item.Value<string>("preset");
                if (hull == preset) selected = labels.Count;
                string captain = null;
                if (side != null)
                {
                    int place = 0;
                    foreach (JToken pick in side["picks"])
                    {
                        string who = Rules.CaptainOf(side, place++);
                        if ((string)pick == hull && who != null) captain = captain == null ? who : captain + ", " + who;
                    }
                }
                labels.Add(item.Value<string>("name") + "  ·  " + PromodLoadoutView.RateName(item.Value<int>("rate")) + "  ·  "
                    + item.Value<double>("br").ToString("0.#") + " BR" + (captain != null ? "  ·  " + captain : ""));
            }
            shipSelector.AddOptions(labels); shipSelector.value = selected; shipSelector.RefreshShownValue();
            rebuildingShips = false;
        }

        private void RequestEquipment()
        {
            if (string.IsNullOrEmpty(preset)) return;
            equipment = null; confirmedValues = null; shownWood = null; fitting.Show(null); ShowGuns();
            send(new JObject(new JProperty("action", "equipment"), new JProperty("preset", preset)));
        }

        public void Equipment(JObject reply, bool keepsLoadouts)
        {
            if (reply.Value<string>("equipmentPreset") != preset) return;
            // The answer to a fit shown at once (Fit) that kept everything: what is drawn is already right,
            // so the slots and the guns are not built again.
            bool same = equipment != null && confirmedValues != null && equipmentLocked == reply.Value<bool>("equipmentLocked")
                        && JToken.DeepEquals(equipment, reply["equipment"]) && JToken.DeepEquals(perks, reply["perks"]);
            // The panel's own copy: a fit shown ahead (Fit) changes it, and the reply itself stays as the server
            // sent it, for the player's loadouts to learn from (Driver, Profile.Learn).
            equipment = (JObject)reply["equipment"].DeepClone(); equipmentLocked = reply.Value<bool>("equipmentLocked"); confirmedValues = null;
            shownWood = ((JObject)reply["equipment"]).Value<string>("wood");
            woodRow.gameObject.SetActive(shownWood != null);   // an older server has none
            if (shownWood != null) wood.Show(shownWood);
            perks = reply["perks"] as JObject;
            LoadoutNote(reply["loadout"] as JObject, keepsLoadouts);
            if (!same) { ShowGuns(); fitting.Show(Fitted()); }
            Status(false, "");   // this was the answer: nothing to wait for until the next poll
        }

        private void LoadoutNote(JObject loadout, bool kept)
        {
            List<string> notes = new List<string>();
            if (!kept)
                notes.Add(Lang.T("lobby.this_server_has_its_own"));
            if (loadout != null && loadout.Value<bool?>("perShip") != true)
                notes.Add(Lang.T("lobby.this_server_is_older_than"));
            JArray left = loadout == null ? null : loadout["leftOff"] as JArray;
            if (left != null && left.Count > 0)
            {
                List<string> lines = new List<string>();
                foreach (JToken item in left)
                {
                    string kind = item.Value<string>("kind");
                    string why = RichText.Plain(Lang.Server(item.Value<string>("reasonId"), item["reasonArgs"] as JArray, item.Value<string>("reason")), 200);
                    string named = RichText.Plain(item.Value<string>("name"), 80);
                    lines.Add(kind == "books" ? Lang.T("lobby.left_off_book", named, why)
                              : kind == "modules" ? Lang.T("lobby.left_off_module", named, why) : Lang.T("lobby.left_off_perk", named, why));
                }
                // A rich-text label: the server's words can't open a tag (RichText).
                notes.Add(Lang.T("lobby.left_off_this_ship_here") + "  " + Limits.Cut(string.Join("  ·  ", lines.ToArray()), 1500));
            }
            loadoutNote.text = string.Join("\n", notes.ToArray());
            loadoutNote.gameObject.SetActive(notes.Count > 0);
        }

        private static string ClassLabel(string shipClass)
        {
            return shipClass == "largest" ? Lang.T("lobby.largest_class") : shipClass == "middle" ? Lang.T("lobby.middle_class")
                : shipClass == "smallest" ? Lang.T("lobby.smallest_class") : Lang.T("lobby.all_ships");
        }

        private static string TeamName(int team)
        {
            return team == 0 ? Lang.T("lobby.team_a") : Lang.T("lobby.team_b");
        }

        private Dropdown ShipDropdown(Transform parent)
        {
            Dropdown dropdown = UiKit.Choice(parent, "Navio", Lang.T("lobby.choose_your_ship"), delegate(int selected)
            {
                List<JToken> choices = Choices();
                if (rebuildingShips || state == null || selected >= choices.Count) return;
                preset = choices[selected].Value<string>("preset");
                RequestEquipment(); RefreshTeams(); Status(busy, "");
            });
            Height(dropdown.transform, 42);
            return dropdown;
        }

        private void RefreshTeams()
        {
            if (state == null) return;
            watchButtons.Clear(); JToken own = Own();
            JObject draft = Rules.ShownDraft(state, ref keptDraft);
            bool drafting = draft != null;
            for (int team = 0; team < 2; team++)
            {
                JToken summary = state["teams"][team];
                JToken members = summary["captains"];
                // A team's cards are made again only when what they show of it changed: a sinking or a pick on
                // one side leaves the other side's cards as they are. Its stats line is set either way.
                int side_ = team;
                string key = Lang.Current + "|" + drafting + "|" + Phase + "|" + Seat + "|" + state.Value<bool>("watching") + "|" + state.Value<string>("name")
                    + "|" + Rules.CardKey(own) + "|" + (members == null ? "" : members.ToString(Formatting.None))
                    + "|" + string.Join(";", state["slots"].Where(r => r.Value<int>("team") == side_).Select(r => Rules.CardKey(r)).ToArray())
                    + "|" + string.Join(",", Rules.BotsForNewcomer(state).Select(n => n.ToString()).ToArray())   // who may take a bot goes by both teams
                    + "|" + (drafting ? draft["teams"][team].ToString(Formatting.None) : "");
                bool rebuild = key != teamKeys[team];
                if (rebuild) { teamKeys[team] = key; Clear(teamRows[team]); teamWatch[team].Clear(); }
                // Before a draft there are no ships yet: the seats.
                if (rebuild && !drafting && !state["slots"].Any(row => row.Value<int>("team") == team))
                    for (int i = 0; i < Math.Max(Rules.TeamSize(state), members == null ? 0 : members.Count()); i++)
                        Height(PromodTeamPick.Seat(teamRows[team], i, members != null && i < members.Count() ? (string)members[i] : null, ""), 46);
                if (drafting)
                {
                    JToken side = draft["teams"][team];
                    teamStats[team].text = Lang.T("lobby.br_left", side.Value<double>("br").ToString("0.#"), side.Value<double>("remaining").ToString("0.#"))
                        // A set's minimum, until the team's picks reach it (a server before it sends none).
                        + ((summary.Value<double?>("minBR") ?? 0) > side.Value<double>("br") && summary.Value<double>("minBR") < summary.Value<double>("maxBR")
                            ? "  ·  " + Lang.T("lobby.br_min", summary.Value<double>("minBR").ToString("0.#")) : "")
                        + "\n" + Lang.T("lobby.captains", summary.Value<int>("seated"))
                        + (Rules.FreePick(draft) ? "" : "  ·  " + Lang.T("lobby.bans_by", RichText.Plain(side.Value<string>("banner"), 60) ?? Lang.T("lobby.ai")))
                        + (Rules.ShowsTurn(draft, side, Phase) ? "  ·  " + Lang.T("lobby.turn_of", Turns(Rules.OnTurn(side))) : "");
                    string nomination = side.Value<string>("nomination");
                    if (!rebuild) { }
                    else if (!string.IsNullOrEmpty(nomination))
                        Label(teamRows[team], (side.Value<bool>("banByAi") ? Lang.T("lobby.banned_ship_ai", ShipName(nomination)) : Lang.T("lobby.banned_ship", ShipName(nomination))), 14, Muted, 22);
                    else if (side.Value<bool>("nominated"))
                        Label(teamRows[team], Lang.T("lobby.ban_chosen_shown_once_both"), 14, Muted, 22);
                    int index = 0;
                    if (rebuild) foreach (JToken hull in side["picks"])
                    {
                        string preset = (string)hull;
                        string captain = Rules.CaptainOf(side, index);
                        RectTransform card = Box(teamRows[team], "Escolha " + index, 3);
                        card.GetComponent<Image>().color = Ink;
                        string build = WoodPick.Tag(Rules.WoodOf(side, index));
                        RectTransform heading = Row(card, "Casco escolhido", 46);
                        HullImage(heading, preset, 72, 42);
                        RectTransform details = Rect(heading, "Navio e capitão"); Flexible(details, 1); VBox(details, 0, 0);
                        Text ship = Label(details, (side["pickByAi"][index].Value<bool>() ? Lang.T("lobby.ship_ai", ShipName(preset)) : ShipName(preset)), 15, Color.white, 24);
                        HoverTip.Attach(ship.gameObject, ShipName(preset), font);
                        Label(details, captain ?? Lang.T("lobby.no_captain"), 13, captain != null ? Gold : Muted, 20);
                        WoodLine(card, build);
                        index++;
                    }
                }
                else
                {
                    teamStats[team].text = Lang.T("lobby.br_max", summary.Value<double>("br").ToString("0.#"), summary.Value<double>("maxBR").ToString("0.#"))
                        + "\n" + Lang.T("lobby.afloat_of", summary.Value<int>("alive"), Math.Max(1, state["slots"].Count(r => r.Value<int>("team") == side_)))
                        + "  ·  " + Lang.T("lobby.in_battle", summary.Value<int>("humans"))
                        + "  ·  " + Lang.T("lobby.on_the_team", summary.Value<int>("seated"));
                    int? myTeam = own != null ? own.Value<int>("team") : Seat;
                    bool canWatch = own != null ? !own.Value<bool>("alive") : state.Value<bool>("watching") && Seat != null;
                    List<int> newcomer = Rules.BotsForNewcomer(state);
                    if (rebuild) foreach (JToken row in state["slots"])
                    {
                        if (row.Value<int>("team") != team) continue;
                        bool self = own != null && own.Value<int>("slot") == row.Value<int>("slot");
                        RectTransform card = Box(teamRows[team], "Capitão " + row.Value<int>("slot"), 3);
                        card.GetComponent<Image>().color = self ? new Color(.14f, .23f, .29f) : Ink;
                        string build = WoodPick.Tag(row.Value<string>("wood"));
                        RectTransform heading = Row(card, "Casco e capitão", 50);
                        Image hull = HullImage(heading, row.Value<string>("preset"), 72, 44);
                        if (hull != null && !row.Value<bool>("alive")) hull.color = new Color(1, 1, 1, .35f);
                        RectTransform details = Rect(heading, "Capitão e navio"); Flexible(details, 1); VBox(details, 0, 0);
                        Text captainName = Label(details, row.Value<string>("name") + (self ? "  ·  " + Lang.T("lobby.you") : ""), 16,
                            row.Value<bool>("alive") ? Color.white : Muted, 24);
                        HoverTip.Attach(captainName.gameObject, row.Value<string>("name"), font);
                        Text shipName = Label(details, ShipName(row.Value<string>("preset")) + "  ·  " + row.Value<double>("br").ToString("0.#") + " BR"
                            + (row.Value<bool>("alive") ? "" : "  ·  " + Lang.T("lobby.out_of_the_fight")), 13, Muted, 22);
                        HoverTip.Attach(shipName.gameObject, ShipName(row.Value<string>("preset")), font);
                        WoodLine(card, build);
                        // A captain's career; a bot's row has Take over in its place.
                        bool bot = row.Value<bool?>("bot") ?? false;
                        JObject career = bot ? null : row["career"] as JObject;
                        if (career != null)
                            ButtonAt(card, career.Value<string>("title") + " · " + career.Value<long>("xp") + " XP  ▸",
                                delegate { ShowCareer(career); }, Card, 28);
                        string commander = row.Value<string>("commander");
                        bool mine = commander != null && commander == state.Value<string>("name");
                        if (commander != null)
                            Label(card, mine ? Lang.T("lobby.you_command") : Lang.T("lobby.commanded_by", commander), 13, Gold, 20);
                        // A sunk captain may take over a living bot of their team; a player with no ship this
                        // round (joined after it began) a living bot of either (the lobby keeps the teams even).
                        if (bot && commander == null && row.Value<bool>("alive")
                            && (own != null ? canWatch && row.Value<int>("team") == myTeam : newcomer.Contains(row.Value<int>("slot"))))
                        {
                            int taken = row.Value<int>("slot");
                            teamWatch[team].Add(ButtonAt(card, Lang.T("lobby.take_over"), delegate { Call("take", taken); }, Blue, 28));
                        }
                        if (canWatch && !mine && row.Value<bool>("alive") && row.Value<int>("team") == myTeam)
                        {
                            int slot = row.Value<int>("slot"); RectTransform actions = Row(card, "Ações", 28);
                            Button watch = ButtonAt(actions, Lang.T("lobby.watch"), delegate { Call("watch", slot); }, Card, 28);
                            Flexible(watch.transform, 1); teamWatch[team].Add(watch);
                        }
                    }
                }
                seat[team].GetComponentInChildren<Text>().text = Seat == team ? Lang.T("lobby.your_team") : Lang.T("lobby.join_this_team");
                watchButtons.AddRange(teamWatch[team]);
            }
        }

        private bool TakenByTeammate(string hull)
        {
            JObject draft = Draft;
            int? team = Seat;
            return draft != null && team != null && !Rules.HullFree(draft["teams"][team.Value], hull);
        }

        private string ShipName(string hull)
        {
            if (state != null) foreach (JToken choice in state["shipChoices"])
                if (choice.Value<string>("preset") == hull) return choice.Value<string>("name");
            return hull;
        }

        private Image HullImage(Transform parent, string hull, float width, float height)
        {
            if (state == null || ItemTemplateDB.Instance == null) return null;
            JToken choice = state["shipChoices"].FirstOrDefault(c => c.Value<string>("preset") == hull);
            if (choice == null) return null;
            ShipTemplate ship = ItemTemplateDB.Instance.GetItemTemplate(choice.Value<int>("templateId")) as ShipTemplate;
            // BlueprintItemUUI uses the recipe result's SmallImage: the hull
            // sprite, rather than the fully rigged LargeImage in ship info.
            if (ship == null || ship.SmallImage == null) return null;
            RectTransform rect = Rect(parent, "Casco " + hull); Width(rect, width); Height(rect, height);
            rect.sizeDelta = new Vector2(width, height);
            Image image = rect.gameObject.AddComponent<Image>(); image.sprite = ship.SmallImage;
            image.preserveAspect = true; image.raycastTarget = false;
            return image;
        }

        // The own ship is lost and a bot of the team can be taken over.
        private bool BotToTake()
        {
            JToken own = Own();
            return own != null && !own.Value<bool>("alive") && state["slots"].Any(r => (r.Value<bool?>("bot") ?? false)
                && r.Value<bool>("alive") && r.Value<string>("commander") == null && r.Value<int>("team") == own.Value<int>("team"));
        }

        private JToken Own()
        {
            if (state == null || state["ownSlot"] == null || state["ownSlot"].Type == JTokenType.Null) return null;
            foreach (JToken row in state["slots"]) if (row.Value<int>("slot") == state.Value<int>("ownSlot")) return row;
            return null;
        }
        private JToken Selected()
        {
            return Choices().FirstOrDefault(choice => choice.Value<string>("preset") == preset);
        }
        private void Call(string action, int? slot = null)
        {
            JObject data = new JObject(new JProperty("action", action)); if (slot.HasValue) data["slot"] = slot.Value; send(data);
        }
        private static RectTransform Rect(Transform parent, string name)
        {
            var host = new GameObject(name, typeof(RectTransform)); host.transform.SetParent(parent, false); return (RectTransform)host.transform;
        }
        private static void Stretch(RectTransform rect)
        {
            rect.anchorMin = Vector2.zero; rect.anchorMax = Vector2.one; rect.offsetMin = rect.offsetMax = Vector2.zero;
        }
        private static LayoutElement Element(Transform transform)
        {
            return transform.GetComponent<LayoutElement>() ?? transform.gameObject.AddComponent<LayoutElement>();
        }
        private static void Height(Transform transform, float height)
        {
            LayoutElement element = Element(transform);
            element.minHeight = element.preferredHeight = height;
            // A row's layout group reports a flexible height of its own. A
            // preferred height alone still lets headers/footers take the
            // space intended for the equipment panel.
            element.flexibleHeight = 0;
        }
        private static void Width(Transform transform, float width)
        {
            LayoutElement element = Element(transform);
            element.minWidth = element.preferredWidth = width; element.flexibleWidth = 0;
        }
        private static void Flexible(Transform transform, float weight, bool vertical = false)
        {
            if (vertical) Element(transform).flexibleHeight = weight;
            else
            {
                LayoutElement element = Element(transform);
                element.flexibleWidth = weight; element.minWidth = element.preferredWidth = 0;
            }
        }
        private static void VBox(Transform transform, int spacing, int padding)
        {
            var group = transform.gameObject.AddComponent<VerticalLayoutGroup>(); group.spacing = spacing;
            group.padding = new RectOffset(padding, padding, padding, padding);
            group.childForceExpandHeight = false; group.childForceExpandWidth = true;
            group.childControlHeight = group.childControlWidth = true;
        }
        private static RectTransform Row(Transform parent, string name, float height)
        {
            RectTransform rect = Rect(parent, name); var group = rect.gameObject.AddComponent<HorizontalLayoutGroup>();
            group.spacing = 4; group.childForceExpandHeight = true; group.childForceExpandWidth = false;
            group.childControlHeight = group.childControlWidth = true; if (height > 0) Height(rect, height * TextScale); return rect;
        }
        private static RectTransform Box(Transform parent, string name, int padding)
        {
            RectTransform rect = Rect(parent, name); rect.gameObject.AddComponent<Image>().color = Card; VBox(rect, 3, Math.Min(padding, 8)); return rect;
        }
        // Larger text for every label and button, shrinking back toward the
        // original size only where a long text would not fit.
        internal const float TextScale = 1.25f;
        internal static int Scaled(int size) { return Mathf.RoundToInt(size * TextScale); }
        private Text Label(Transform parent, string content, int size, Color color, float height)
        {
            RectTransform rect = Rect(parent, "Label"); Text label = rect.gameObject.AddComponent<Text>();
            label.font = font; label.fontSize = Scaled(size); label.color = color; label.supportRichText = false;
            label.resizeTextForBestFit = true; label.resizeTextMinSize = size; label.resizeTextMaxSize = Scaled(size);
            if (height > 0) height *= TextScale;
            label.raycastTarget = false; label.alignment = TextAnchor.MiddleLeft;
            label.horizontalOverflow = HorizontalWrapMode.Wrap; label.verticalOverflow = VerticalWrapMode.Truncate;
            label.text = content; if (height > 0) Height(rect, height); return label;
        }
        // The game's own window lies under this panel: put it away for it.
        private void OpenSettings()
        {
            Action all = delegate { if (GameMenu.Options() && visible) Toggle(); };
            SettingsWindow.Open(GameMenu.HasOptions() ? all : null);
        }
        // The game menu row shows only in a battle; Leave follows the game's
        // own rule, as its menu greys the button.
        private void GameMenuStatus()
        {
            if (gameMenu == null) return;
            bool battle = PromodClient.InBattle();
            if (gameMenu.activeSelf != battle) gameMenu.SetActive(battle);
            if (leave.gameObject.activeSelf == battle) leave.gameObject.SetActive(!battle);
            if (!battle) return;
            // A bot's ship taken over is not theirs to strike (their own is lost).
            JToken lost = Own();
            bool settings = SettingsWindow.Available;
            if (menuSettings.gameObject.activeSelf != settings) menuSettings.gameObject.SetActive(settings);
            menuSurrender.interactable = GameMenu.CanSurrender() && (lost == null || lost.Value<bool>("alive"));
            menuLeaveBattle.interactable = GameMenu.CanLeave();
            if (armed != null && Time.unscaledTime > armedUntil) Disarm();
        }

        // Surrender, leaving the server and quitting take a second click
        // within 4 s ("Confirmar?").
        private void Confirm(Button button, Action action)
        {
            if (armed == button) { Disarm(); action(); return; }
            Disarm();
            armed = button; armedUntil = Time.unscaledTime + 4;
            Text caption = button.GetComponentInChildren<Text>();
            armedText = caption.text; caption.text = Lang.T("lobby.confirm");
        }

        private void Disarm()
        {
            if (armed == null) return;
            Text caption = armed.GetComponentInChildren<Text>();
            caption.text = armedText; armed = null;
        }

        private Button ButtonAt(Transform parent, string text, UnityAction click, Color color, float height)
        {
            RectTransform rect = Rect(parent, "Button " + text); if (height > 0) Height(rect, height * TextScale);
            Image image = rect.gameObject.AddComponent<Image>(); image.color = color;
            Button button = rect.gameObject.AddComponent<Button>(); button.targetGraphic = image; rect.gameObject.AddComponent<Hover>();
            ColorBlock colors = button.colors; colors.highlightedColor = Color.white;
            colors.pressedColor = new Color(.8f, .8f, .8f); colors.disabledColor = new Color(.4f, .4f, .4f); button.colors = colors;
            button.onClick.AddListener(click); Text caption = Label(rect, text, 15, Color.white, 0);
            caption.alignment = TextAnchor.MiddleCenter; Stretch(caption.rectTransform);
            caption.rectTransform.offsetMin = new Vector2(5, 2); caption.rectTransform.offsetMax = new Vector2(-5, -2); return button;
        }
        // Ship cards in rows of four that wrap and scroll.
        private static Transform Grid(Transform parent, string name)
        {
            RectTransform rect = Rect(parent, name); Flexible(rect, 1, true);
            ScrollRect scroll = rect.gameObject.AddComponent<ScrollRect>(); scroll.horizontal = false;
            scroll.movementType = ScrollRect.MovementType.Clamped; scroll.scrollSensitivity = 28;
            RectTransform viewport = Rect(rect, "Viewport"); Stretch(viewport);
            viewport.gameObject.AddComponent<Image>().color = Color.clear; viewport.gameObject.AddComponent<RectMask2D>();
            RectTransform content = Rect(viewport, "Content");
            content.anchorMin = new Vector2(0, 1); content.anchorMax = Vector2.one; content.pivot = new Vector2(0, 1);
            content.offsetMin = content.offsetMax = Vector2.zero;
            GridLayoutGroup grid = content.gameObject.AddComponent<GridLayoutGroup>();
            grid.cellSize = new Vector2(210, 56); grid.spacing = new Vector2(4, 4);
            grid.constraint = GridLayoutGroup.Constraint.FixedColumnCount; grid.constraintCount = 4;
            content.gameObject.AddComponent<ContentSizeFitter>().verticalFit = ContentSizeFitter.FitMode.PreferredSize;
            scroll.viewport = viewport; scroll.content = content; return content;
        }
        private static Transform Scroll(Transform parent, string name)
        {
            RectTransform rect = Rect(parent, name); Flexible(rect, 1, true);
            ScrollRect scroll = rect.gameObject.AddComponent<ScrollRect>(); scroll.horizontal = false;
            scroll.movementType = ScrollRect.MovementType.Clamped; scroll.scrollSensitivity = 28;
            RectTransform viewport = Rect(rect, "Viewport"); Stretch(viewport);
            viewport.gameObject.AddComponent<Image>().color = Color.clear; viewport.gameObject.AddComponent<RectMask2D>();
            RectTransform content = Rect(viewport, "Content");
            content.anchorMin = new Vector2(0, 1); content.anchorMax = Vector2.one; content.pivot = new Vector2(0, 1);
            content.offsetMin = content.offsetMax = Vector2.zero; VBox(content, 4, 0);
            content.gameObject.AddComponent<ContentSizeFitter>().verticalFit = ContentSizeFitter.FitMode.PreferredSize;
            scroll.viewport = viewport; scroll.content = content; return content;
        }
        private static void Clear(Transform parent)
        {
            foreach (Transform child in parent) { child.gameObject.SetActive(false); Destroy(child.gameObject); }
        }
    }
}
