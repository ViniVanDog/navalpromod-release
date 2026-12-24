using System;
using System.Collections.Generic;
using System.Globalization;
using Newtonsoft.Json.Linq;
using UnityEngine;

namespace Promod.Client
{
    // What is still drawn with IMGUI: the windows that must be answered, the
    // F8 hint in battle, and the plain lobby used when PromodPanelView can't
    // be built. The browser is PromodBrowserView.
    //
    // Large text throughout (Scale, FontSize). What waits on the player
    // blinks: his turn in the draft, Ready, joining a team, a new release.
    internal sealed partial class Driver
    {
        private const float Scale = 1.3f;   // widths and heights
        private const int FontSize = 17;    // labels, buttons, fields

        private bool showInBattle;
        private GUIStyle wrap;
        private float contentWidth = 900;

        // The native panel's colours (PromodPanelView).
        private static readonly Color Ink = new Color(.035f, .055f, .08f, .99f);
        private static readonly Dictionary<Color, Texture2D> solids = new Dictionary<Color, Texture2D>();

        private static Texture2D Solid(Color colour)
        {
            Texture2D texture;
            if (solids.TryGetValue(colour, out texture) && texture != null) return texture;
            texture = new Texture2D(1, 1) { hideFlags = HideFlags.HideAndDontSave };
            texture.SetPixel(0, 0, colour);
            texture.Apply();
            solids[colour] = texture;
            return texture;
        }

        // Text from a server (or a master), shown in a rich-text label: no tag
        // of its own opens, and it is cut (RichText.Plain).
        private static string P(string text) { return RichText.Plain(text); }

        private BrowserDialog dialog;              // fixed at each frame's Layout event
        private bool confirmAuto;           // the player ticked Automatic updates: asked first
        private string dismissedRelease;    // "Not now" for this version, until the next start

        private static GUILayoutOption W(float width) { return GUILayout.Width(width * Scale); }
        private static GUILayoutOption H(float height) { return GUILayout.Height(height * Scale); }
        private static float Pulse() { return Mathf.PingPong(Time.unscaledTime * 2.2f, 1f); }
        private static Color Blinking(Color color) { return Color.Lerp(color, Color.white, Pulse()); }

        private void OnGUI()
        {
            if (!PromodClient.Ready) return;
            // The lobby panel draws everything in a session: the skin is left alone (OnGUI runs several times a frame).
            if (token != null && panel.Showing) { FixLinkStage(); return; }
            int[] sizes = LargeText();
            try { Draw(); }
            finally { RestoreText(sizes); }
        }

        // The skin is the game's: larger while Promod draws, as it was after.
        // OnGUI runs several times a frame: the arrays are kept, not made anew.
        private readonly GUIStyle[] skinStyles = new GUIStyle[6];
        private readonly int[] skinSizes = new int[6];

        private GUIStyle[] Styles()
        {
            GUISkin skin = GUI.skin;
            skinStyles[0] = skin.label; skinStyles[1] = skin.button; skinStyles[2] = skin.toggle;
            skinStyles[3] = skin.textField; skinStyles[4] = skin.box; skinStyles[5] = skin.window;
            return skinStyles;
        }

        private int[] LargeText()
        {
            GUIStyle[] styles = Styles();
            int[] sizes = skinSizes;
            for (int i = 0; i < styles.Length; i++) { sizes[i] = styles[i].fontSize; styles[i].fontSize = FontSize; }
            if (wrap == null) wrap = new GUIStyle(GUI.skin.label) { wordWrap = true, richText = true };
            wrap.fontSize = FontSize;
            labelRichText = GUI.skin.label.richText;
            GUI.skin.label.richText = true;
            return sizes;
        }

        // The game's own skin as it was: sizes and the label's rich text.
        private void RestoreText(int[] sizes)
        {
            GUIStyle[] styles = Styles();
            for (int i = 0; i < styles.Length; i++) styles[i].fontSize = sizes[i];
            GUI.skin.label.richText = labelRichText;
        }

        private bool labelRichText;

        private void Draw()
        {
            FixLinkStage();
            if (token != null && panel.Showing) return;   // PromodPanelView has everything
            if (PromodClient.InBattle())
            {
                if (token == null) return;
                if (!showInBattle)
                {
                    GUI.Label(new Rect(10, Screen.height - 36, 500, 32), Lang.T("browser.f8_promod_lobby"));
                    return;
                }
            }
            // The dialog is decided once per frame, so Layout and Repaint
            // draw the same controls.
            if (Event.current.type == EventType.Layout) dialog = token == null ? DialogDue() : BrowserDialog.None;
            if (token == null && prepared < PrepareSteps)
            {
                GUI.Label(new Rect(20, Screen.height - 50, 500, 40), Lang.T("browser.loading_promod"));
                return;
            }
            // Over the whole screen, as the native lobby panel.
            Rect area = new Rect(Screen.width * .008f, Screen.height * .012f, Screen.width * .984f, Screen.height * .976f);
            if (token == null)
            {
                if (dialog != BrowserDialog.None) DrawDialog(area);
                return;
            }
            GUI.DrawTexture(new Rect(0, 0, Screen.width, Screen.height), Solid(new Color(0, 0, 0, .72f)));
            GUI.DrawTexture(area, Solid(Ink));
            contentWidth = area.width - 40;
            GUILayout.BeginArea(new Rect(area.x + 20, area.y + 14, area.width - 40, area.height - 28));
            Lobby();
            GUILayout.EndArea();
        }

        // -- dialogs ----------------------------------------------------------

        private BrowserDialog DialogDue()
        {
            Release latest = Updater.Latest;
            return BrowserRules.Due(confirmAuto, LinkOpen, latest != null ? latest.Version : null, Updater.Offer, dismissedRelease, Updater.Postponed);
        }

        private static readonly Color WindowColour = new Color(.12f, .18f, .25f, 1);   // as the browser's password window

        private void DrawDialog(Rect behind)
        {
            float width = Mathf.Min(640 * Scale, Screen.width - 60), height = Mathf.Min(400 * Scale, Screen.height - 60);
            Rect box = new Rect((Screen.width - width) / 2, (Screen.height - height) / 2, width, height);
            GUI.color = new Color(0, 0, 0, .6f);
            GUI.DrawTexture(behind, Texture2D.whiteTexture);
            GUI.color = Color.white;
            GUI.DrawTexture(box, Solid(WindowColour));   // nothing behind it shows through
            GUILayout.BeginArea(new Rect(box.x + 18, box.y + 14, box.width - 36, box.height - 28));
            if (dialog == BrowserDialog.ConfirmAuto) ConfirmAutoDialog();
            else if (dialog == BrowserDialog.JoinLink) LinkDialog();
            else ReleaseDialog();
            GUILayout.EndArea();
        }

        private void ConfirmAutoDialog()
        {
            GUILayout.Label(Lang.T("browser.turn_on_automatic_updates_title"), wrap);
            GUILayout.Space(8);
            GUILayout.Label(Lang.T("browser.when_a_new_promod_release"), wrap);
            GUILayout.Label(Lang.T("browser.you_can_turn_this_off"), wrap);
            GUILayout.FlexibleSpace();
            GUILayout.BeginHorizontal();
            GUI.backgroundColor = Blinking(Color.green);
            if (GUILayout.Button(Lang.T("browser.turn_on"), W(160), H(38))) { confirmAuto = false; Updater.SetAuto(true); }
            GUI.backgroundColor = Color.white;
            if (GUILayout.Button(Lang.T("browser.cancel"), W(120), H(38))) confirmAuto = false;
            GUILayout.EndHorizontal();
        }

        // A new release: what it is, then what the player can do now.
        private void ReleaseDialog()
        {
            Release latest = Updater.Latest;
            GUI.contentColor = Blinking(Color.yellow);
            GUILayout.Label("<b><size=24>" + Lang.T("browser.promod_is_out", latest.Version) + "</size></b>", wrap);
            GUI.contentColor = Color.white;
            GUILayout.Label(Lang.T("browser.you_have_servers_on_the", Version.Text), wrap);
            GUILayout.Space(4);
            foreach (string note in latest.Notes) GUILayout.Label("· " + note, wrap);
            GUILayout.FlexibleSpace();
            if (!string.IsNullOrEmpty(Updater.Status)) GUILayout.Label(Updater.Status, wrap);
            GUILayout.BeginHorizontal();
            switch (Updater.Offer)
            {
                case Offer.Install when Updater.Ready:
                    GUILayout.Label(Lang.T("browser.it_is_downloaded_and_checked"), wrap);
                    GUILayout.EndHorizontal();
                    GUILayout.BeginHorizontal();
                    GUI.backgroundColor = Blinking(Color.green);
                    if (GUILayout.Button(Lang.T("browser.install_now_the_game_closes"), W(280), H(38))) Updater.InstallNow();
                    GUI.backgroundColor = Color.white;
                    if (GUILayout.Button(Lang.T("browser.later"), W(110), H(38))) { Updater.Postponed = true; dismissedRelease = latest.Version; }
                    break;
                case Offer.Install:
                    GUILayout.Label(Lang.T("browser.downloading_the_update"), wrap);
                    GUILayout.EndHorizontal();
                    GUILayout.BeginHorizontal();
                    if (GUILayout.Button(Lang.T("browser.later"), W(110), H(38))) { Updater.Postponed = true; dismissedRelease = latest.Version; }
                    break;
                case Offer.Notice when !Updater.Auto:
                    GUILayout.Label(Lang.T("browser.turn_on_automatic_updates_to"), wrap);
                    GUILayout.EndHorizontal();
                    GUILayout.BeginHorizontal();
                    GUI.backgroundColor = Blinking(Color.green);
                    if (GUILayout.Button(Lang.T("browser.turn_on_automatic_updates"), W(270), H(38))) Updater.SetAuto(true);
                    GUI.backgroundColor = Color.white;
                    if (GUILayout.Button(Lang.T("browser.not_now"), W(120), H(38))) dismissedRelease = latest.Version;
                    break;
                default:
                    if (GUILayout.Button("OK", W(120), H(38))) dismissedRelease = latest.Version;
                    break;
            }
            GUILayout.EndHorizontal();
        }

        // -- lobby ------------------------------------------------------------

        private void Lobby()
        {
            GUILayout.BeginHorizontal();
            GUILayout.Label("<b><size=22>" + P(state != null ? state.Value<string>("map") + " · " + Lang.Mode(state.Value<string>("mode"), state.Value<string>("modeLabel")) : serverAddress) + "</size></b>");
            GUILayout.FlexibleSpace();
            GUILayout.Label(Lang.T("browser.as", P(joinedName)), W(200));
            if (PromodClient.InBattle() && GUILayout.Button(Lang.T("common.close"), W(80), H(30))) showInBattle = false;
            if (GUILayout.Button(Lang.T("browser.disconnect"), W(110), H(30))) { Disconnect(null); return; }
            GUILayout.EndHorizontal();
            if (linkShown != LinkStage.None) GUILayout.Label(Lang.T("link.waiting", P(linkAddress)), wrap);   // Disconnect, then it asks
            if (!string.IsNullOrEmpty(kickMessage)) GUILayout.Label("<color=orange>" + P(kickMessage) + "</color>", wrap);
            if (!string.IsNullOrEmpty(lobbyError)) GUILayout.Label("<color=orange>" + P(lobbyError) + "</color>", wrap);
            if (state == null) { GUILayout.Label(Lang.T("browser.waiting_for_the_server")); return; }
            string phase = state.Value<string>("phase");
            GUILayout.Label(Lang.T("browser.phase", "<b>" + P(Lang.Phase(phase)) + "</b>") + Seconds(state.Value<float?>("phaseSecondsLeft"))
                + (phase == "active" ? "   " + Lang.T("browser.battle_time_left", Seconds(state.Value<float?>("secondsLeft"))) : "")
                + (phase == "waiting" ? "   " + Lang.T("browser.each_team_needs_captains", state.Value<int>("minPerTeam")) : ""));
            Teams();
            JObject draft = state["draft"] as JObject;
            if (draft != null) Draft(draft);
            if (phase == "active") Battle();
        }

        // A hull's name from this round's ship choices; its id when unknown.
        private string ShipName(string hull)
        {
            JArray choices = state == null ? null : state["shipChoices"] as JArray;
            if (choices != null)
                foreach (JToken choice in choices)
                    if (choice.Value<string>("preset") == hull) return choice.Value<string>("name") ?? hull;
            return hull;
        }

        private static string Seconds(float? value)
        {
            return value.HasValue && value.Value > 0 ? "  " + Mathf.CeilToInt(value.Value) + " s" : "";
        }

        private void Teams()
        {
            JArray teams = state["teams"] as JArray;
            if (teams == null) return;
            int? seat = state.Value<int?>("seat");
            GUILayout.BeginHorizontal();
            foreach (JToken team in teams)
            {
                int index = team.Value<int>("team");
                GUILayout.BeginVertical(GUI.skin.box, W(330));
                // During the draft the team's BR is its picks' (the battle's rows are empty).
                JObject drafting = state["draft"] as JObject;
                float br = drafting != null && drafting["teams"] is JArray sides && sides.Count > index
                    ? sides[index].Value<float>("br") : team.Value<float>("br");
                GUILayout.Label("<b>" + Lang.T("browser.team", index == 0 ? "A" : "B") + "</b>  ·  " + Lang.T("browser.captains", team.Value<int>("seated"))
                    + "  ·  BR " + br + "/" + team.Value<float>("maxBR"), wrap);
                if (seat == index) GUILayout.Label(Lang.T("browser.you_are_on_this_team"));
                else
                {
                    bool was = GUI.enabled;
                    GUI.enabled = was && team.Value<bool>("canSeat");
                    if (seat == null) GUI.backgroundColor = Blinking(Color.green);
                    if (GUILayout.Button(Lang.T("browser.join_team", index == 0 ? "A" : "B"), H(34))) Act("seat", new JObject { ["team"] = index });
                    GUI.backgroundColor = Color.white;
                    GUI.enabled = was;
                }
                GUILayout.EndVertical();
            }
            GUILayout.EndHorizontal();
            JObject lobby = state["lobbyReady"] as JObject;
            if (lobby != null)
            {
                GUILayout.BeginHorizontal();
                GUILayout.Label((lobby.Value<bool>("teamsFull") ? Lang.T("browser.ready_up", lobby.Value<int>("count"), lobby.Value<int>("needed"))
                    : Lang.T("browser.ready_up_waiting_for_full", lobby.Value<int>("count"), lobby.Value<int>("needed"))));
                bool ready = lobby.Value<bool>("ready");
                bool was = GUI.enabled;
                GUI.enabled = was && !ready;
                if (!ready) GUI.backgroundColor = Blinking(Color.green);
                if (GUILayout.Button(ready ? Lang.T("common.ready_done") : Lang.T("common.ready"), W(130), H(34))) Act("ready");
                GUI.backgroundColor = Color.white;
                GUI.enabled = was;
                GUILayout.EndHorizontal();
            }
        }

        private void Draft(JObject draft)
        {
            GUILayout.BeginVertical(GUI.skin.box);
            JArray bans = draft["bans"] as JArray;
            GUILayout.Label(Lang.T("browser.draft", "<b>" + P(Lang.Phase(draft.Value<string>("phase"))) + "</b>") + Seconds(draft.Value<float?>("secondsLeft"))
                + "   " + Lang.T("browser.bans", bans != null && bans.Count > 0 ? P(string.Join(", ", Array.ConvertAll(Strings(bans), ShipName))) : Lang.T("browser.none")), wrap);
            JArray teams = draft["teams"] as JArray;
            if (teams != null)
            {
                foreach (JToken team in teams)
                {
                    List<string> picks = new List<string>();
                    foreach (string pick in Strings(team["picks"] as JArray))
                    {
                        string captain = Rules.CaptainOf(team, picks.Count);
                        picks.Add(captain != null ? ShipName(pick) + " (" + captain + ")" : ShipName(pick));
                    }
                    GUILayout.Label(Lang.T("browser.picks", P(string.Join(", ", picks.ToArray()))), wrap);
                }
            }
            if (draft.Value<bool>("youBan")) Choices(Lang.T("browser.your_turn_ban_a_hull"), draft["banOptions"] as JArray, "ban");
            if (draft.Value<bool>("youPick")) Choices(Lang.T("browser.your_turn_pick_a_hull"), draft["legalPicks"] as JArray, "pick");
            else if (Rules.WaitText(draft) != null) GUILayout.Label("<b>" + P(Rules.WaitText(draft)) + "</b>", wrap);
            int? seat = state.Value<int?>("seat");
            if (draft.Value<bool>("youClaim") && seat.HasValue && teams != null)
            {
                List<string> open = new List<string>();
                foreach (string pick in Strings(teams[seat.Value]["picks"] as JArray))
                    if (!open.Contains(pick) && Rules.HullFree(teams[seat.Value], pick)) open.Add(pick);
                Choices(Lang.T("browser.your_turn_take_a_ship"), new JArray(open.ToArray()), "claim");
            }
            if (draft.Value<string>("phase") == "loadout" && !draft.Value<bool>("ready") && !Rules.SitsOut(state))
            {
                string own = draft.Value<string>("ownClaim");
                GUILayout.Label(own != null ? Lang.T("browser.your_ship", "<b>" + P(ShipName(own)) + "</b>") : Lang.T("browser.no_ship_claimed"));
                GUI.backgroundColor = Blinking(Color.green);
                if (GUILayout.Button(Lang.T("common.ready"), W(130), H(34))) Act("ready");
                GUI.backgroundColor = Color.white;
            }
            GUILayout.EndVertical();
        }

        // The player's turn: its title blinks.
        private void Choices(string title, JArray hulls, string action)
        {
            if (hulls == null) return;
            GUI.contentColor = Blinking(Color.yellow);
            GUILayout.Label("<b><size=20>" + title + "</size></b>");
            GUI.contentColor = Color.white;
            int perRow = Math.Max(1, (int)(contentWidth / (160 * Scale)));
            int column = 0;
            GUILayout.BeginHorizontal();
            foreach (string hull in Strings(hulls))
            {
                if (GUILayout.Button(P(ShipName(hull)), W(155), H(32))) Act(action, new JObject { ["hull"] = hull });
                if (++column % perRow == 0) { GUILayout.EndHorizontal(); GUILayout.BeginHorizontal(); }
            }
            GUILayout.EndHorizontal();
        }

        private void Battle()
        {
            GUILayout.BeginHorizontal();
            bool captain = state["ownSlot"] != null && state["ownSlot"].Type != JTokenType.Null;
            if (!PromodClient.InBattle() && (captain || state.Value<bool>("watching")))
                if (GUILayout.Button(Lang.T("browser.return_to_battle"), W(170), H(34))) Act("resume");
            if (!captain && !state.Value<bool>("watching") && GUILayout.Button(Lang.T("browser.spectate"), W(130), H(34))) Act("watch");
            JObject concede = state["concede"] as JObject;
            if (concede != null && concede.Value<bool>("available"))
            {
                bool yours = concede.Value<bool>("yours");
                if (GUILayout.Button((yours ? Lang.T("browser.withdraw_surrender", concede.Value<int>("votes"), concede.Value<int>("needed"))
                    : Lang.T("browser.vote_to_surrender", concede.Value<int>("votes"), concede.Value<int>("needed"))), W(260), H(34)))
                    Act("concede", new JObject { ["vote"] = !yours });
            }
            GUILayout.EndHorizontal();
            JArray slots = state["slots"] as JArray;
            if (slots == null) return;
            GUILayout.BeginHorizontal();
            for (int team = 0; team < 2; team++)
            {
                GUILayout.BeginVertical(GUI.skin.box, W(440));
                foreach (JToken row in slots)
                {
                    if (row.Value<int>("team") != team) continue;
                    bool alive = row.Value<bool>("alive");
                    GUILayout.BeginHorizontal();
                    GUILayout.Label((alive ? "" : "<color=grey>") + P(row.Value<string>("name")) + " · " + (alive ? P(row.Value<string>("preset")) : Lang.T("browser.sunk", P(row.Value<string>("preset"))) + "</color>"), W(420));
                    GUILayout.EndHorizontal();
                }
                GUILayout.EndVertical();
            }
            GUILayout.EndHorizontal();
        }

        private static string[] Strings(JArray array)
        {
            if (array == null) return new string[0];
            List<string> values = new List<string>();
            foreach (JToken item in array) values.Add(item.Type == JTokenType.Null ? "?" : item.ToString());
            return values.ToArray();
        }
    }
}
