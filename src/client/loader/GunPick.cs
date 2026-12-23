using System;
using System.Collections.Generic;
using System.Linq;
using UnityEngine;
using UnityEngine.UI;
using static Promod.Client.UiKit;

namespace Promod.Client
{
    // A ship's guns, under its numbers, in the Captain tab and in the lobby:
    // the choice of battery, and the port's gun panel (ShipEquipmentUUI): a
    // square tile per deck filled by its gun, the lowest deck first, a lock
    // on the decks the ship has not. In one row instead of the port's two, so
    // it stays smaller than the ship. A battery is chosen whole, as the server
    // does it (Fittings::cannon_modes): a tile opens the same list.
    internal sealed class GunPick
    {
        internal static readonly string[] Modes = { "default", "upper-carronades", "carronades" };   // the server's names, in its order
        private const float LineHeight = 32, TileSize = 50, NameHeight = 16;
        // The port's eight places: four decks from the lowest, bow, stern, none, mortar.
        private static readonly string[] Places = { "Lower", "Middle", "Upper", "Top", "Bow", "Stern", null, "Mortar" };
        private readonly Dropdown pick;
        private readonly RectTransform tiles;
        private bool filling;

        internal GunPick(Transform parent, Action<int> chosen)
        {
            RectTransform row = Row(parent, "Which guns", 0); UiKit.Height(row, TileSize + NameHeight * PromodPanelView.TextScale); row.GetComponent<HorizontalLayoutGroup>().spacing = 10;
            RectTransform side = Node(row, "Battery"); Flexible(side, 1); VBox(side, 0, 0);
            Label(side, Lang.T("fitting.guns"), 14, Gold, NameHeight);
            pick = UiKit.Choice(side, "Cannons", "", delegate(int at) { if (!filling && at < Modes.Length) chosen(at); });
            UiKit.Height(pick.transform, TileSize); pick.captionText.fontSize = pick.itemText.fontSize; pick.targetGraphic.color = CardColour * 1.5f;
            RectTransform line = (RectTransform)pick.itemText.transform.parent;
            line.sizeDelta = new Vector2(0, LineHeight); ((RectTransform)line.parent).sizeDelta = new Vector2(0, LineHeight);
            pick.template.sizeDelta = new Vector2(0, Modes.Length * LineHeight);
            tiles = Row(row, "Guns", 0); HorizontalLayoutGroup group = tiles.GetComponent<HorizontalLayoutGroup>();
            group.spacing = 5; group.childAlignment = TextAnchor.MiddleRight;
        }

        internal Dropdown Pick { get { return pick; } }
        private string shownKey;

        // guns: template ids, deck by deck; null: not known yet. decks: the
        // place of each in Places. family: of the default battery, as the
        // server names it. names: guns this client knows as something else.
        internal void Show(IList<int> guns, IList<int> decks, string family, int mode, Dictionary<int, string> names)
        {
            // The same battery as drawn: a fit of a module or a book changes nothing here, so nothing is made again.
            string key = (guns == null ? "-" : string.Join(",", guns.Select(i => i.ToString()).ToArray())) + "|"
                         + (decks == null ? "-" : string.Join(",", decks.Select(i => i.ToString()).ToArray())) + "|" + family + "|" + mode + "|"
                         + (names == null ? "" : string.Join(",", names.Select(n => n.Key + "=" + n.Value).ToArray())) + "|" + Lang.Current;
            if (key == shownKey && pick.value == Math.Max(0, mode)) return;   // a refused change: the drop-down goes back
            shownKey = key;
            filling = true;
            pick.ClearOptions();
            pick.AddOptions(new List<string> { Lang.T("lobby.default") + (string.IsNullOrEmpty(family) ? "" : ": " + Lang.Guns(family)),
                                               Lang.T("lobby.upper_deck_carronades"), Lang.T("fitting.most_carronades") });
            pick.value = Math.Max(0, mode); pick.RefreshShownValue();
            filling = false;
            Clear(tiles);
            if (guns == null) return;
            for (int place = 0; place < Places.Length; place++)
            {
                int at = decks.IndexOf(place);
                if (Places[place] == null || place == 7 && at < 0) continue;   // few ships have a mortar
                if (place == 4) UiKit.Width(Node(tiles, "Gap"), 8);
                Tile(place, at, at >= 0 && at < guns.Count ? guns[at] : 0, names);
            }
        }

        private void Tile(int place, int at, int id, Dictionary<int, string> names)
        {
            string named = null; if (names != null) names.TryGetValue(id, out named);
            CannonTemplate gun = named != null || id == 0 || ItemTemplateDB.Instance == null ? null : ItemTemplateDB.Instance.GetItemTemplate(id) as CannonTemplate;
            string deck = LocalizationHelper.GetTranslation("Port/ShipEquipment/Deck" + Places[place]);
            if (string.IsNullOrEmpty(deck)) deck = Places[place];
            RectTransform column = Node(tiles, at < 0 ? "No deck " + place : "Gun " + at); UiKit.Width(column, TileSize); VBox(column, 0, 0);
            Text over = Label(column, deck, 11, at < 0 ? Muted * .6f : Muted, NameHeight); over.alignment = TextAnchor.MiddleCenter;
            RectTransform tile = Node(column, "Tile"); UiKit.Height(tile, TileSize);
            Image back = tile.gameObject.AddComponent<Image>(); back.sprite = Square(at < 0); back.color = new Color(1, 1, 1, at < 0 ? .5f : 1);
            if (at < 0) return;
            tile.gameObject.AddComponent<Hover>();
            tile.gameObject.AddComponent<Pointer>().Clicked = delegate { if (pick.interactable) pick.Show(); };
            RectTransform icon = Node(tile, "Icon"); Stretch(icon);
            Image image = icon.gameObject.AddComponent<Image>(); image.preserveAspect = true; image.raycastTarget = false;
            image.sprite = gun == null ? null : gun.SmallImage; image.enabled = image.sprite != null;
            Text calibre = Label(tile, gun != null ? gun.Caliber + "pd" + (gun.Type == CannonTemplate.EType.Carronade ? " C" : "") : id == 0 ? "" : named ?? id.ToString(), 13, Color.white, 0);
            // One line along the bottom: a second one would cover the gun.
            calibre.resizeTextForBestFit = false; calibre.horizontalOverflow = HorizontalWrapMode.Overflow; calibre.fontSize = PromodPanelView.Scaled(calibre.text.Length > 4 ? 10 : 13);
            calibre.name = "Calibre"; Stretch(calibre.rectTransform); calibre.alignment = TextAnchor.LowerCenter;
            calibre.gameObject.AddComponent<Outline>().effectColor = Color.black;
            string full = gun != null ? gun.Name : named; if (!string.IsNullOrEmpty(full)) HoverTip.Attach(tile.gameObject, deck + "\n" + full, Ui.PanelFont());
        }

        // The port's slot, drawn here as no game art ships with Promod: a
        // see-through square with round corners, and the lock of a closed one.
        private static readonly Sprite[] squares = new Sprite[2];
        private static Sprite Square(bool closed)
        {
            int which = closed ? 1 : 0; if (squares[which] != null) return squares[which];
            const int size = 66, round = 4;
            var texture = new Texture2D(size, size, TextureFormat.ARGB32, false) { hideFlags = HideFlags.HideAndDontSave, wrapMode = TextureWrapMode.Clamp };
            for (int y = 0; y < size; y++)
                for (int x = 0; x < size; x++)
                {
                    float dx = Math.Max(0, Math.Max(round - x - .5f, x + .5f - (size - round))), dy = Math.Max(0, Math.Max(round - y - .5f, y + .5f - (size - round)));
                    float inside = Mathf.Clamp01(round - Mathf.Sqrt(dx * dx + dy * dy) + .5f);
                    bool edge = x == 0 || y == 0 || x == size - 1 || y == size - 1;
                    float alpha = edge ? .26f : .17f;
                    if (closed)
                    {
                        float fromArch = Mathf.Sqrt((x - 32.5f) * (x - 32.5f) + (y - 36) * (y - 36));
                        if (x >= 26 && x <= 39 && y >= 24 && y <= 34 || y > 34 && fromArch > 3.2f && fromArch < 5.8f) alpha = .6f;
                    }
                    texture.SetPixel(x, y, new Color(1, 1, 1, alpha * inside));
                }
            texture.Apply(false, true);
            return squares[which] = Sprite.Create(texture, new Rect(0, 0, size, size), new Vector2(.5f, .5f), 100, 0, SpriteMeshType.FullRect);
        }
    }
}
