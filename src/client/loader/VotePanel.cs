using System;
using System.Collections.Generic;
using Newtonsoft.Json.Linq;
using UnityEngine;
using UnityEngine.UI;
using static Promod.Client.UiKit;

namespace Promod.Client
{
    // The votes after a round's results, on a screen of their own: first the
    // next set, three large cards, then its map, a grid of four by three
    // pictures with the one pointed at large beside them. A click votes; the
    // server counts and decides.
    internal sealed class VotePanel
    {
        private const int Columns = 4;
        private const float Tile = 232, Gap = 10;
        private static readonly Color Dim = new Color(.20f, .27f, .34f, 1);
        private readonly GameObject window;
        private readonly Text title, info;
        private readonly RectTransform body;
        private readonly Action<JObject> send;
        private readonly List<Sprite> pictures = new List<Sprite>();
        private readonly List<Card> cards = new List<Card>();
        private string shown = "", on, heading = "";
        private bool open;     // a click votes
        private bool closed;   // by the player, until the next round's votes

        private int pointed = -1;                       // the map under the mouse, or the last one that was
        private Image large; private Text largeName, largeWhy, largeVotes;
        private RectTransform left; private double most;   // the time bar, and the time the vote began with

        private sealed class Card { public Image Edge, Share, Badge; public Text Votes; public bool Yours, Over; }

        internal VotePanel(Transform parent, Action<JObject> send, Action changed)
        {
            this.send = send;
            // The whole screen, over the harbour: nothing of the lobby or the battle shows through.
            RectTransform box = Node(parent, "Vote"); Stretch(box); window = box.gameObject;
            box.gameObject.AddComponent<Image>().color = new Color(Ink.r, Ink.g, Ink.b, 1); box.gameObject.AddComponent<RectMask2D>();
            RectTransform scene = Node(box, "Harbour"); scene.anchorMin = scene.anchorMax = scene.pivot = new Vector2(.5f, .5f);
            Image harbour = scene.gameObject.AddComponent<Image>(); harbour.sprite = PromodTeamPick.Picture("harbour"); harbour.raycastTarget = false;
            harbour.color = new Color(1, 1, 1, .16f); harbour.enabled = harbour.sprite != null; harbour.maskable = true;
            AspectRatioFitter cover = scene.gameObject.AddComponent<AspectRatioFitter>(); cover.aspectMode = AspectRatioFitter.AspectMode.EnvelopeParent;
            if (harbour.sprite != null) cover.aspectRatio = harbour.sprite.rect.width / harbour.sprite.rect.height;

            title = Label(box, "", 28, Color.white, 0); Place(title.rectTransform, 0, 1, 1, 1, 200, -56, -200, -10); title.alignment = TextAnchor.MiddleCenter;
            info = Label(box, "", 14, Muted, 0); Place(info.rectTransform, 0, 1, 1, 1, 200, -84, -200, -58); info.alignment = TextAnchor.MiddleCenter;
            // The time left, a line that runs out towards its middle.
            RectTransform rail = Node(box, "Time"); Place(rail, .5f, 1, .5f, 1, -260, -92, 260, -88); Fill(rail, Dim);
            left = Node(rail, "Left"); Stretch(left); Fill(left, Gold);
            body = Node(box, "Choices"); Place(body, 0, 0, 1, 1, 24, 58, -24, -104);
            Button close = ButtonAt(box, Lang.T("common.close"), delegate { closed = true; window.SetActive(false); changed(); }, CardColour, 0);
            Place((RectTransform)close.transform, 1, 0, 1, 0, -174, 12, -24, 48);
            window.SetActive(false);
        }

        internal bool Shown { get { return window.activeSelf; } }
        internal bool Closed { get { return closed && on != null; } }
        internal void Open() { closed = false; window.SetActive(on != null); window.transform.SetAsLastSibling(); }

        // True when a vote has just begun, on the set or on its map.
        internal bool Show(JObject state, bool busy)
        {
            JObject vote = state["vote"] as JObject;   // none: no vote, or a server without them
            string now = vote == null ? null : vote.Value<string>("on");
            JArray choices = now == null ? null : vote["choices"] as JArray;
            if (choices == null) now = null;
            string key = Rules.VoteKey(now, choices);
            bool begun = now != null && now != on; if (begun) most = 0;
            on = now;
            if (key != shown) { shown = key; Build(choices); }
            if (now == null) { closed = false; if (window.activeSelf) window.SetActive(false); return false; }
            if (begun && !closed) Open();
            open = vote.Value<bool>("canVote") && !busy;
            heading = now == "set" ? Lang.T("lobby.vote_set") : Lang.T("lobby.vote_map", choices[0].Value<string>("setLabel"));
            info.text = vote.Value<bool>("canVote") ? Lang.T("lobby.vote_count", vote.Value<int>("voted"), vote.Value<int>("voters")) : Lang.T("lobby.vote_seats_only");
            for (int i = 0; i < cards.Count; i++)
            {
                Card card = cards[i]; int votes = choices[i].Value<int>("votes"); card.Yours = choices[i].Value<bool>("yours");
                card.Votes.text = votes == 0 ? "" : now == "map" ? votes.ToString() : Votes(votes);
                if (card.Badge != null) card.Badge.enabled = votes > 0;
                if (card.Share != null) card.Share.rectTransform.anchorMax = new Vector2(Mathf.Clamp01(votes / (float)Math.Max(1, vote.Value<int>("voters"))), 1);
                Edge(card);
            }
            if (now == "map") Large(choices);
            return begun;
        }

        internal void Clock(string time, double seconds)
        {
            if (!window.activeSelf) return;
            title.text = heading + "   " + time;
            most = Math.Max(most, seconds); float part = most <= 0 ? 0 : Mathf.Clamp01((float)(seconds / most));
            left.anchorMin = new Vector2(.5f - part / 2, 0); left.anchorMax = new Vector2(.5f + part / 2, 1);
        }

        private static string Votes(int votes) { return votes == 1 ? Lang.T("lobby.vote_one") : Lang.T("lobby.vote_many", votes); }
        private static void Edge(Card card) { card.Edge.color = card.Yours ? Gold : card.Over ? Color.white : Dim; }

        // The maps' pictures, about 9 MB: Unity frees none of them with the panel
        // (HideAndDontSave), so whoever destroys it calls this.
        internal void DropPictures()
        {
            foreach (Sprite old in pictures) ArenaPictures.Drop(old);
            pictures.Clear();
        }

        private void Build(JArray choices)
        {
            Clear(body); cards.Clear(); pointed = -1; large = null;
            DropPictures();
            if (choices == null) return;
            if (on == "set") Sets(choices); else Maps(choices);
        }

        private void Sets(JArray choices)
        {
            const float gap = 20; int count = choices.Count;
            for (int i = 0; i < count; i++)
            {
                JToken choice = choices[i]; string set = choice.Value<string>("set");
                RectTransform rect; Card card = Choice(new JObject(new JProperty("action", "vote"), new JProperty("set", set)), i, out rect);
                // Two cards are no wider than three would be.
                float wide = 1f / Math.Max(3, count), from = (1 - wide * count) / 2 + wide * i;
                Place(rect, from, .5f, from + wide, .5f, gap / 2, -300, -gap / 2, 300);
                Transform face = rect.Find("Face");
                // A painting, cut round its ship; the words stand on its dark foot.
                Image picture = Picture(face, PromodTeamPick.Picture(set == "line" ? "team-b" : set == "coastal" ? "team-a" : "harbour"));
                RectTransform view = picture.rectTransform; float ship = set == "line" ? .53f : set == "coastal" ? .62f : .67f;
                Place(view, .5f, 0, .5f, 1, 0, 130, 0, 0); view.pivot = new Vector2(ship, .5f);
                if (picture.sprite != null) view.sizeDelta = new Vector2((600 - 6 - 130) * picture.sprite.rect.width / picture.sprite.rect.height, view.sizeDelta.y);
                view.anchoredPosition = new Vector2(0, view.anchoredPosition.y);
                Image foot = Fill(Node(face, "Shade"), Color.white); foot.sprite = Shade(); Place(foot.rectTransform, 0, 0, 1, 0, 0, 130, 0, 300);
                Image ground = Fill(Node(face, "Ground"), new Color(.01f, .03f, .05f, 1)); Place(ground.rectTransform, 0, 0, 1, 0, 0, 0, 0, 131);
                Place(Line(face, choice.Value<string>("setLabel"), 32, Color.white, TextAnchor.MiddleCenter).rectTransform, 0, 0, 1, 0, 12, 108, -12, 164);
                Place(Line(face, Rates(choice["rates"] as JArray), 16, Gold, TextAnchor.MiddleCenter).rectTransform, 0, 0, 1, 0, 12, 74, -12, 106);
                // How many of the captains are for it.
                RectTransform rail = Node(face, "Rail"); Place(rail, 0, 0, 1, 0, 0, 0, 0, 52); Fill(rail, new Color(0, 0, 0, .35f));
                RectTransform share = Node(rail, "Share"); Stretch(share); card.Share = Fill(share, Blue); share.anchorMax = new Vector2(0, 1);
                card.Votes = Line(rail, "", 18, Color.white, TextAnchor.MiddleCenter); Stretch(card.Votes.rectTransform);
            }
        }

        private void Maps(JArray choices)
        {
            // The pictures, and the one pointed at beside them, are centred together.
            float grid = Columns * Tile + (Columns - 1) * Gap, side = 560, all = grid + 28 + side;
            for (int i = 0; i < choices.Count; i++)
            {
                JToken choice = choices[i]; string map = choice.Value<string>("map");
                RectTransform rect; Card card = Choice(new JObject(new JProperty("action", "vote"), new JProperty("map", map)), i, out rect);
                float x = -all / 2 + i % Columns * (Tile + Gap), y = -(i / Columns) * (Tile + Gap);
                Place(rect, .5f, 1, .5f, 1, x, y - Tile, x + Tile, y);
                Transform face = rect.Find("Face");
                Sprite sprite = ArenaPictures.Load(Arenas.PictureName(map)); if (sprite != null) pictures.Add(sprite);
                Picture(face, sprite);
                Image shade = Fill(Node(face, "Shade"), Color.white); shade.sprite = Shade(); Place(shade.rectTransform, 0, 0, 1, 0, 0, 0, 0, 110);
                Place(Line(face, choice.Value<string>("name"), 18, Color.white, TextAnchor.LowerLeft).rectTransform, 0, 0, 1, 0, 10, 6, -10, 68);
                if (choice.Value<string>("why") == "favourite")
                {
                    Image star = Fill(Node(face, "Favourite"), Gold); star.sprite = Star(true); Place(star.rectTransform, 0, 1, 0, 1, 8, -34, 34, -8);
                }
                card.Badge = Fill(Node(face, "Badge"), Blue); Place(card.Badge.rectTransform, 1, 1, 1, 1, -42, -40, 0, 0); card.Badge.enabled = false;
                card.Votes = Line(card.Badge.transform, "", 18, Color.white, TextAnchor.MiddleCenter); Stretch(card.Votes.rectTransform);
            }
            float at = -all / 2 + grid + 28;
            RectTransform view = Node(body, "Large"); Place(view, .5f, 1, .5f, 1, at, -side, at + side, 0); Fill(view, Dim);
            large = Picture(view, null); Place(large.rectTransform, 0, 0, 1, 1, 2, 2, -2, -2);
            // Its name below, down to the foot of the grid.
            float high = 3 * Tile + 2 * Gap - side;
            RectTransform about = Node(body, "About"); Place(about, .5f, 1, .5f, 1, at, -side - high, at + side, -side); Fill(about, CardColour);
            largeName = Line(about, "", 28, Color.white, TextAnchor.MiddleLeft); Place(largeName.rectTransform, 0, 1, 1, 1, 18, -72, -18, -14);
            largeWhy = Line(about, "", 16, Gold, TextAnchor.MiddleLeft); Place(largeWhy.rectTransform, 0, 1, .5f, 1, 18, -118, 0, -80);
            largeVotes = Line(about, "", 18, Color.white, TextAnchor.MiddleRight); Place(largeVotes.rectTransform, .5f, 1, 1, 1, 0, -118, -18, -80);
        }

        // The map pointed at; before that your vote, then the one ahead.
        private void Large(JArray choices)
        {
            if (large == null) return;
            int at = pointed;
            for (int i = 0; at < 0 && i < choices.Count; i++) if (choices[i].Value<bool>("yours")) at = i;
            if (at < 0) { at = 0; for (int i = 1; i < choices.Count; i++) if (choices[i].Value<int>("votes") > choices[at].Value<int>("votes")) at = i; }
            JToken choice = choices[at];
            large.sprite = cards[at].Edge.transform.Find("Face/Picture").GetComponent<Image>().sprite; large.enabled = large.sprite != null;
            largeName.text = choice.Value<string>("name");
            largeWhy.text = choice.Value<string>("why") == "favourite" ? Lang.T("lobby.vote_favourite") : "";
            largeVotes.text = choice.Value<int>("votes") == 0 ? "" : Votes(choice.Value<int>("votes"));
            maps = choices;
        }
        private JArray maps;

        private Card Choice(JObject vote, int at, out RectTransform rect)
        {
            rect = Node(body, "Choice");
            Card card = new Card { Edge = rect.gameObject.AddComponent<Image>() }; cards.Add(card);
            // An edge: gold on your vote, white under the mouse.
            RectTransform face = Node(rect, "Face"); Place(face, 0, 0, 1, 1, 3, 3, -3, -3); Fill(face, CardColour); face.gameObject.AddComponent<RectMask2D>();
            Pointer pointer = rect.gameObject.AddComponent<Pointer>();
            pointer.Clicked = delegate { if (open) send((JObject)vote.DeepClone()); };
            pointer.Over = delegate(bool over)
            {
                card.Over = over && open; Edge(card);
                if (over && large != null && maps != null) { pointed = at; Large(maps); }
            };
            return card;
        }

        private static void Place(RectTransform rect, float fromX, float fromY, float toX, float toY, float left, float bottom, float right, float top)
        {
            rect.anchorMin = new Vector2(fromX, fromY); rect.anchorMax = new Vector2(toX, toY);
            rect.offsetMin = new Vector2(left, bottom); rect.offsetMax = new Vector2(right, top);
        }

        private static Image Fill(RectTransform rect, Color colour)
        {
            Image image = rect.gameObject.AddComponent<Image>(); image.color = colour; image.raycastTarget = false; return image;
        }

        private static Image Picture(Transform parent, Sprite sprite)
        {
            RectTransform view = Node(parent, "Picture"); Stretch(view);
            Image picture = Fill(view, Color.white); picture.sprite = sprite; picture.enabled = sprite != null; return picture;
        }

        private static Text Line(Transform parent, string text, int size, Color colour, TextAnchor place)
        {
            Text line = Label(parent, text, size, colour, 0); line.alignment = place; line.resizeTextMinSize = 12; return line;
        }

        // Drawn here once: the dark foot of a picture, under its name.
        private static Sprite shade;
        private static Sprite Shade() { return shade != null ? shade : (shade = Down(v => new Color(.01f, .03f, .05f, Mathf.SmoothStep(1, 0, v)))); }
        private static Sprite Down(Func<float, Color> colour)   // from 0 at the foot to 1 at the top
        {
            const int high = 256; var texture = new Texture2D(1, high, TextureFormat.ARGB32, false) { hideFlags = HideFlags.HideAndDontSave, wrapMode = TextureWrapMode.Clamp };
            for (int y = 0; y < high; y++) texture.SetPixel(0, y, colour(y / (high - 1f)));
            texture.Apply(); return Sprite.Create(texture, new Rect(0, 0, 1, high), new Vector2(.5f, .5f), 100, 0, SpriteMeshType.FullRect);
        }

        // "1st rate  ·  2nd rate  ·  3rd rate"
        private static string Rates(JArray rates)
        {
            var names = new List<string>();
            if (rates != null) foreach (JToken rate in rates) names.Add(PromodLoadoutView.RateName(rate.Value<int>()));
            return string.Join("  ·  ", names.ToArray());
        }
    }
}
