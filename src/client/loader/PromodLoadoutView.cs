using System;
using System.Collections.Generic;
using System.Linq;
using UnityEngine;
using UnityEngine.UI;
using static Promod.Client.UiKit;

namespace Promod.Client
{
    // The Captain tab's loadouts: one ship's wood, guns, modules, books and
    // officer perks. Left the ship (picked by rate and name), its wood, its
    // numbers (PromodShipCard) and its guns, right the slots; a slot opens the list of what fits
    // there in their place (FittingSlots), and pointing at an item shows on the
    // ship what it would change. A change goes to the profile, not to a server.
    //
    // On its own canvas, placed in the space the browser's Captain page leaves
    // for it (PromodBrowserView.LoadoutArea), hidden otherwise.
    internal sealed class PromodLoadoutView : MonoBehaviour
    {
        internal static readonly string[] Kinds = FittingSlots.Kinds;

        // What the view shows; Driver builds it from the profile and the
        // Promod set each time something changes.
        internal sealed class Model
        {
            public List<KeyValuePair<string, string>> Sets = new List<KeyValuePair<string, string>>();
            public string Set;
            public int? PerkLevel;
            public List<OfficialLoadouts.Ship> Ships = new List<OfficialLoadouts.Ship>();
            public OfficialLoadouts.Ship Ship;
            public string Wood;                // the build's name; null: not chosen
            public int Battery;                // of Ship.Guns
            public Dictionary<string, List<int>> Held = new Dictionary<string, List<int>>();   // by kind; by slot, 0 empty

            internal int Slots(string kind) { return kind == "modules" ? Ship.Modules.Count : kind == "books" ? Ship.Books.Count : Ship.PerkSlots; }
            internal List<int> Choices(string kind, int slot) { return kind == "modules" ? Ship.Modules[slot] : kind == "books" ? Ship.Books[slot] : Ship.Perks; }
            internal string Key()
            {
                return Set + "|" + Ship.Id + "|" + Wood + "|" + Battery + "|" + string.Join("|", Kinds.Select(kind => string.Join(",", Held[kind].Select(i => i.ToString()).ToArray())).ToArray());
            }
        }

        internal const int Margin = 8;
        internal const float HeadHeight = 34, ShipShare = .54f;
        // Where the right column starts, from the left edge: this share of the width and this much more.
        internal const float ColumnOffset = 2 * Margin - 3 * Margin * ShipShare;

        internal Action<string> SelectSet;
        internal Action<int> SelectShip;
        internal Action<string, string, List<int>> Fit;    // ship preset, kind, items by slot

        internal Action<string, string> FitWood;          // ship preset, build

        private Canvas canvas;
        private RectTransform root, setRow;
        private PromodShipCard card;
        private FittingSlots slots;
        private Model model;
        private string shownKey;
        private Dropdown ratePick, shipPick;
        private WoodPick wood;
        private GunPick guns;
        private List<int> rates = new List<int>();
        private List<OfficialLoadouts.Ship> ofRate = new List<OfficialLoadouts.Ship>();
        private bool filling;
        private string shownTabs, shownShip;

        internal static PromodLoadoutView Create(Transform parent)
        {
            Canvas canvas = UiKit.Screen(parent, "Promod Loadouts", 29001);
            PromodLoadoutView view = canvas.gameObject.AddComponent<PromodLoadoutView>();
            view.canvas = canvas;
            view.Build((RectTransform)canvas.transform);
            return view;
        }

        // area: screen pixels, top-left origin (IMGUI's).
        internal void Show(Rect area, Model next)
        {
            UiKit.Show(canvas, true);
            UiKit.Fit(canvas);
            float scale = canvas.scaleFactor;
            Vector2 at = new Vector2(area.x / scale, (UnityEngine.Screen.height - area.yMax) / scale), size = new Vector2(area.width / scale, area.height / scale);
            if (root.anchoredPosition != at) root.anchoredPosition = at;
            if (root.sizeDelta != size) root.sizeDelta = size;
            // Driver hands over the same model every frame until something changes: its key is not built again.
            if (ReferenceEquals(next, model) && shownKey != null) return;
            model = next;
            string key = next.Key();
            if (key == shownKey) return;
            shownKey = key; Refresh();
        }

        internal void Hide()
        {
            if (!UiKit.Shown(canvas)) return;
            slots.Close();
            ratePick.Hide(); shipPick.Hide(); wood.Pick.Hide(); guns.Pick.Hide();
            UiKit.Show(canvas, false);
        }

        private void Build(RectTransform host)
        {
            root = Node(host, "Loadouts");
            root.anchorMin = root.anchorMax = root.pivot = Vector2.zero;
            // No background of its own: the browser's shows, and its nickname
            // box, in the header beside the sets (PromodBrowserView).
            VBox(root, 4, Margin);
            RectTransform head = Row(root, "Cabeçalho", HeadHeight);
            Text title = Label(head, "LOADOUTS", 22, Gold, 0); Width(title.transform, 160);
            setRow = Row(head, "Conjuntos", 0); Flexible(setRow, 1);
            RectTransform body = Row(root, "Body", 0); Flexible(body, 1, true); body.GetComponent<HorizontalLayoutGroup>().spacing = Margin;
            RectTransform left = Node(body, "Ship side"); Flexible(left, ShipShare); left.gameObject.AddComponent<Image>().color = CardColour;
            VBox(left, 0, 8);
            RectTransform which = Row(left, "Which ship", 32); which.GetComponent<HorizontalLayoutGroup>().spacing = 6;
            ratePick = Choice(which, "Rate", "", delegate(int at) { if (!filling && at < rates.Count) SelectShip(model.Ships.First(s => s.Rate == rates[at]).Id); });
            Width(ratePick.transform, 190);
            shipPick = Choice(which, "Ship", "", delegate(int at) { if (!filling && at < ofRate.Count) SelectShip(ofRate[at].Id); });
            Flexible(shipPick.transform, 1);
            RectTransform hull = Row(left, "Which wood", 32); hull.GetComponent<HorizontalLayoutGroup>().spacing = 6;
            Text woodLabel = Label(hull, Lang.T("loadout.hull"), 14, Gold, 0); Width(woodLabel.transform, 84);
            wood = new WoodPick(hull, delegate(string key) { FitWood(model.Ship.Preset, key); },
                                delegate(string key) { slots.PreviewWood(key); });
            Flexible(wood.Pick.transform, 1);
            ratePick.targetGraphic.color = shipPick.targetGraphic.color = wood.Pick.targetGraphic.color = CardColour * 1.5f;
            RectTransform sheet = Node(left, "Ship card"); Flexible(sheet, 1, true);
            card = new PromodShipCard(sheet);
            guns = new GunPick(left, delegate(int battery) { if (battery < model.Ship.Guns.Count) Fit(model.Ship.Preset, "cannons", model.Ship.Guns[battery]); });
            RectTransform right = Node(body, "Fitting"); Flexible(right, 1 - ShipShare); right.gameObject.AddComponent<Image>().color = CardColour;
            slots = FittingSlots.Create(right, card);
            slots.Changed = delegate(string kind, List<int> items) { Fit(model.Ship.Preset, kind, items); };
        }

        private void Refresh()
        {
            if (model == null) return;
            // The set tabs and the ship drop-downs are made again only when the set or the ship changes:
            // a fit leaves them as they are.
            string tabs = model.Set + "|" + string.Join("|", model.Sets.Select(set => set.Key + "=" + set.Value).ToArray());
            if (tabs != shownTabs)
            {
                shownTabs = tabs;
                Clear(setRow);
                foreach (KeyValuePair<string, string> set in model.Sets)
                {
                    string id = set.Key;
                    Button tab = ButtonAt(setRow, set.Value, delegate { if (SelectSet != null) SelectSet(id); },
                                          id == model.Set ? Blue : CardColour, 0);
                    Width(tab.transform, 150);
                }
            }
            string ship = model.Set + "|" + model.Ship.Id;
            if (ship != shownShip) { shownShip = ship; Ships(); }
            wood.Show(model.Wood);
            guns.Show(model.Battery < model.Ship.Guns.Count ? model.Ship.Guns[model.Battery] : null, model.Ship.Decks, model.Ship.GunFamily, model.Battery, null);
            slots.Show(new FittingSlots.Model
            {
                Key = model.Set + "|" + model.Ship.Id, Hull = Hull(), Wood = OfficialLoadouts.WoodOf(model.Wood), PerkLevel = model.PerkLevel, Held = model.Held,
                Choices = Kinds.ToDictionary(kind => kind, kind => Enumerable.Range(0, model.Slots(kind)).Select(at => model.Choices(kind, at)).ToList()),
            });
        }

        private ShipTemplate Hull() { return ItemTemplateDB.Instance == null ? null : ItemTemplateDB.Instance.GetItemTemplate(model.Ship.Id) as ShipTemplate; }

        // The rates the set allows, and the ships of the chosen one.
        private void Ships()
        {
            filling = true;
            rates = model.Ships.Select(s => s.Rate).Distinct().ToList();
            ofRate = model.Ships.Where(s => s.Rate == model.Ship.Rate).ToList();
            Fill(ratePick, rates.Select(RateName), rates.IndexOf(model.Ship.Rate));
            Fill(shipPick, ofRate.Select(s => ShipName(s.Id)), ofRate.IndexOf(model.Ship));
            filling = false;
        }

        private static void Fill(Dropdown pick, IEnumerable<string> names, int chosen)
        {
            pick.ClearOptions(); pick.AddOptions(names.ToList());
            pick.value = Math.Max(0, chosen); pick.RefreshShownValue();
        }

        internal static string RateName(int rate)
        {
            return rate == 1 ? Lang.T("loadout.rate_1st", rate) : rate == 2 ? Lang.T("loadout.rate_2nd", rate)
                : rate == 3 ? Lang.T("loadout.rate_3rd", rate) : Lang.T("loadout.rate_nth", rate);
        }

        private static string ShipName(int id)
        {
            ItemTemplate hull = ItemTemplateDB.Instance == null ? null : ItemTemplateDB.Instance.GetItemTemplate(id);
            return hull != null ? hull.Name : id.ToString();
        }
    }
}
