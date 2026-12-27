using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using Newtonsoft.Json.Linq;
using UnityEngine;
using UnityEngine.UI;
using static Promod.Client.UiKit;

namespace Promod.Client
{
    // The first thing a joined server shows: two sides, each with its painting,
    // its captains and empty seats, and the button that joins it. The pictures
    // (art/) are Promod's own, none of them the game's.
    internal sealed class PromodTeamPick
    {
        // As many rows as fill the card; a bigger team scrolls.
        private const int Filling = 8;
        private static readonly Dictionary<string, Sprite> pictures = new Dictionary<string, Sprite>();

        private sealed class Side
        {
            internal Text Count, Strength;
            internal RectTransform List;
            internal Image Picture;
            internal Button Join;
            internal string Shown;
        }

        private readonly GameObject root;
        private readonly Text hint, arenaName;
        private readonly GameObject arenaCard;
        private readonly Image arenaPicture;
        private readonly Side[] sides = new Side[2];
        private readonly Action<int> take;
        private readonly List<Button> takes = new List<Button>();

        internal PromodTeamPick(Transform parent, string[] names, Color[] colours, Action<int> join, Action<int> take)
        {
            this.take = take;
            RectTransform page = Node(parent, "Team pick"); Flexible(page, 1, true); VBox(page, 8, 10); root = page.gameObject;
            Text title = Label(page, Lang.T("lobby.choose_your_side"), 28, Gold, 38); title.alignment = TextAnchor.MiddleCenter;
            hint = Label(page, "", 15, Color.white, 24); hint.alignment = TextAnchor.MiddleCenter;
            RectTransform row = Row(page, "Sides", 0); Flexible(row, 1, true); row.GetComponent<HorizontalLayoutGroup>().spacing = 22;
            for (int i = 0; i < 2; i++)
            {
                if (i == 1)
                {
                    // Between the sides: the arena they fight over.
                    RectTransform middle = Node(row, "Arena"); UiKit.Width(middle, 340); VBox(middle, 6, 0); arenaCard = middle.gameObject;
                    Flexible(Node(middle, "Above"), 1, true);
                    RectTransform view = Node(middle, "Arena picture"); UiKit.Height(view, 340); arenaPicture = view.gameObject.AddComponent<Image>(); arenaPicture.raycastTarget = false; arenaPicture.preserveAspect = true;
                    arenaName = Label(middle, "", 20, Color.white, 30); arenaName.alignment = TextAnchor.MiddleCenter;
                    Flexible(Node(middle, "Below"), 1, true);
                    arenaCard.SetActive(false);
                }
                int team = i; Side side = sides[i] = new Side();
                RectTransform card = Node(row, "Side " + i); Flexible(card, 1); card.gameObject.AddComponent<Image>().color = new Color(.035f, .055f, .08f, .9f); VBox(card, 0, 0);
                RectTransform edge = Node(card, "Colour"); UiKit.Height(edge, 5); edge.gameObject.AddComponent<Image>().color = colours[i];
                // The painting fills its frame, whatever the shape, and joins too.
                RectTransform frame = Node(card, "Painting"); Flexible(frame, 1.15f, true); frame.gameObject.AddComponent<RectMask2D>();
                RectTransform art = Node(frame, "Picture"); side.Picture = art.gameObject.AddComponent<Image>(); side.Picture.sprite = Picture(i == 0 ? "team-a" : "team-b");
                art.anchorMin = art.anchorMax = art.pivot = new Vector2(.5f, .5f);
                AspectRatioFitter cover = art.gameObject.AddComponent<AspectRatioFitter>(); cover.aspectMode = AspectRatioFitter.AspectMode.EnvelopeParent;
                cover.aspectRatio = side.Picture.sprite == null ? 2 : side.Picture.sprite.rect.width / side.Picture.sprite.rect.height;
                side.Picture.color = Dim; side.Picture.enabled = side.Picture.sprite != null;
                Pointer pointer = art.gameObject.AddComponent<Pointer>();
                pointer.Clicked = delegate { if (side.Join.interactable) join(team); };
                pointer.Over = delegate(bool over) { side.Picture.color = over && side.Join.interactable ? Color.white : Dim; };
                RectTransform plate = Node(frame, "Plate"); plate.anchorMin = Vector2.zero; plate.anchorMax = new Vector2(1, 0); plate.pivot = new Vector2(.5f, 0); plate.sizeDelta = new Vector2(0, 62);
                Image shade = plate.gameObject.AddComponent<Image>(); shade.color = new Color(.02f, .03f, .05f, .72f); shade.raycastTarget = false;
                HorizontalLayoutGroup line = plate.gameObject.AddComponent<HorizontalLayoutGroup>(); line.padding = new RectOffset(18, 18, 4, 4);
                line.childControlHeight = line.childControlWidth = true; line.childForceExpandWidth = false;
                Flexible(Label(plate, names[i].ToUpperInvariant(), 28, Color.Lerp(colours[i], Color.white, .45f), 0).transform, 1);
                side.Count = Label(plate, "", 19, Color.white, 0); side.Count.alignment = TextAnchor.MiddleRight; UiKit.Width(side.Count.transform, 230);
                RectTransform under = Node(card, "Captains"); Flexible(under, 1, true); VBox(under, 4, 8);
                side.Strength = Label(under, "", 13, Muted, 20);
                side.List = Node(under, "Seats"); Flexible(side.List, 1, true); VBox(side.List, 4, 0);
                side.Join = ButtonAt(under, Lang.T("lobby.join_this_team"), delegate { join(team); }, colours[i], 46);
                side.Join.GetComponentInChildren<Text>().fontSize = PromodPanelView.Scaled(18); side.Join.GetComponentInChildren<Text>().resizeTextMaxSize = PromodPanelView.Scaled(18);
            }
        }

        private static readonly Color Dim = new Color(.82f, .82f, .82f, 1);
        internal bool Shown { get { return root.activeSelf; } set { if (root.activeSelf != value) root.SetActive(value); } }
        internal Button Join(int team) { return sides[team].Join; }
        internal bool Busy { set { foreach (Button each in takes) if (each != null) each.interactable = !value; } }

        internal void Show(JObject state, string note, Func<string, string> shipName)
        {
            List<int> free = Rules.BotsForNewcomer(state);
            Sprite arena = ArenaPictures.Of(state.Value<string>("mapId"));
            if (arenaPicture.sprite != arena) arenaPicture.sprite = arena;
            if (arenaCard.activeSelf != (arena != null)) arenaCard.SetActive(arena != null);
            arenaName.text = state.Value<string>("map");
            hint.text = free.Count > 0 ? Lang.T("lobby.round_take_a_bot") : note;
            int seats = Rules.TeamSize(state);
            bool fighting = state.Value<string>("phase") == "active" || state.Value<string>("phase") == "loading";
            for (int team = 0; team < 2; team++)
            {
                Side side = sides[team]; JToken summary = state["teams"][team];
                List<string> captains = summary["captains"] == null ? new List<string>() : summary["captains"].Select(c => (string)c).ToList();
                int seated = Math.Max(captains.Count, summary.Value<int?>("seated") ?? 0);
                side.Count.text = seated == 1 ? Lang.T("lobby.seated_captain", seated, seats) : Lang.T("lobby.seated_captains", seated, seats);
                // During a round: who fights in what; else the seats.
                var lines = new List<KeyValuePair<string, string>>();
                var bots = new List<int>();   // the slot to take over on that line, or -1
                if (fighting)
                    foreach (JToken row in state["slots"].Where(r => r.Value<int>("team") == team))
                    {
                        bots.Add(free.Contains(row.Value<int>("slot")) ? row.Value<int>("slot") : -1);
                        lines.Add(new KeyValuePair<string, string>(row.Value<string>("name"), shipName(row.Value<string>("preset")) + (row.Value<bool>("alive") ? "" : "  ·  " + Lang.T("lobby.out_of_the_fight"))));
                    }
                bool slots = lines.Count > 0;
                if (!slots) lines.AddRange(captains.Select(c => new KeyValuePair<string, string>(c, "")));
                side.Strength.text = slots ? Lang.T("lobby.ships_afloat_in_this_round", summary.Value<int>("alive")) : Lang.T("lobby.captains_title");
                string key = seats + "|" + string.Join("|", lines.Select(l => l.Key + "\t" + l.Value).ToArray()) + string.Join(",", bots.Select(b => b.ToString()).ToArray());
                if (key == side.Shown) continue;
                side.Shown = key; Clear(side.List); takes.RemoveAll(b => b == null);
                int rows = slots ? lines.Count : Math.Max(seats, lines.Count);
                RectTransform list = side.List;
                if (rows > Filling) { list = Scroll(side.List, "Scroll"); VBox(list, 4, 0); ScrollBar(list); }
                for (int i = 0; i < rows; i++)
                {
                    RectTransform line = Seat(list, i, i < lines.Count ? lines[i].Key : null, i < lines.Count ? lines[i].Value : "");
                    if (rows > Filling) UiKit.Height(line, 40);
                    if (i >= bots.Count || bots[i] < 0) continue;
                    int slot = bots[i];
                    Button button = ButtonAt(line, Lang.T("lobby.take_over"), delegate { take(slot); }, Blue, 28); UiKit.Width(button.transform, 190);
                    takes.Add(button);
                }
            }
        }

        internal static RectTransform Seat(Transform parent, int at, string name, string ship)
        {
            RectTransform row = Row(parent, "Seat " + at, 0); Flexible(row, 1, true); LayoutElement share = Element(row); share.minHeight = share.preferredHeight = 0;
            row.gameObject.AddComponent<Image>().color = name == null ? new Color(.065f, .095f, .13f, .55f) : CardColour * 1.5f;
            HorizontalLayoutGroup group = row.GetComponent<HorizontalLayoutGroup>(); group.padding = new RectOffset(14, 14, 2, 2); group.spacing = 12;
            Flexible(Label(row, name ?? Lang.T("lobby.open_seat"), 15, name == null ? Muted * .8f : Color.white, 0).transform, 1);
            if (ship.Length == 0) return row;
            Text aboard = Label(row, ship, 13, Muted, 0); aboard.alignment = TextAnchor.MiddleRight; Flexible(aboard.transform, 1.2f);
            return row;
        }

        // A picture from art/, null if it can't be read.
        internal static Sprite Picture(string name)
        {
            Sprite sprite; if (pictures.TryGetValue(name, out sprite) && sprite != null) return sprite;
            try
            {
                using (Stream stream = Assembly.GetExecutingAssembly().GetManifestResourceStream("art/" + name + ".jpg"))
                {
                    var bytes = new byte[stream.Length]; int read = 0; while (read < bytes.Length) read += stream.Read(bytes, read, bytes.Length - read);
                    var texture = new Texture2D(2, 2, TextureFormat.RGB24, false) { hideFlags = HideFlags.HideAndDontSave, wrapMode = TextureWrapMode.Clamp };
                    texture.LoadImage(bytes, true);
                    sprite = Sprite.Create(texture, new Rect(0, 0, texture.width, texture.height), new Vector2(.5f, .5f), 100, 0, SpriteMeshType.FullRect);
                }
            }
            catch (Exception exception) { Log.Error("the picture " + name, exception); sprite = null; }
            return pictures[name] = sprite;
        }
    }
}
