using System;
using System.Collections.Generic;
using System.Linq;
using UnityEngine;
using UnityEngine.UI;
using static Promod.Client.UiKit;

namespace Promod.Client
{
    // A ship's modules, books and officer perks as rows, and the list of what
    // fits a row's slot, which takes their place while one is chosen. Pointing
    // at an item shows on the ship's card what it would change. The Captain
    // tab (PromodLoadoutView) and the lobby (PromodPanelView) each have one.
    internal sealed class FittingSlots : MonoBehaviour
    {
        internal static readonly string[] Kinds = { "modules", "books", "perks" };   // as in a fitting

        // What is fitted and what could be.
        internal sealed class Model
        {
            public string Key;                 // of the ship: another one closes an open list
            public ShipTemplate Hull;
            public OfficialLoadouts.Wood Wood; // null: none known
            public int? PerkLevel;
            public bool Locked;
            public Dictionary<string, List<int>> Held = new Dictionary<string, List<int>>();               // by kind; by slot, 0 empty
            public Dictionary<string, List<List<int>>> Choices = new Dictionary<string, List<List<int>>>(); // by kind; by slot
            public Dictionary<int, string> Names = new Dictionary<int, string>();   // items the client knows as something else
            public Func<int, int, bool> Clash = OfficialLoadouts.Clash;
            public Func<string, List<int>, string> Refused;   // why a kind can't hold these, null if it can

            internal int Count(string kind) { return Choices[kind].Count; }
        }

        internal Action<string, List<int>> Changed;   // kind, items by slot

        private PromodShipCard card;
        private RectTransform slots, chooser, choices;
        private Text chooserTitle;
        private int slotAt = -1;       // the slot being chosen for, -1: none
        private string slotKind;
        private bool numbersFailed, busy;
        private Model model;
        // Pointing at a row: its numbers once the pointer rests (HoverPreview.cs).
        private readonly PreviewDelay<List<int>> preview = new PreviewDelay<List<int>>();
        private string previewKind;
        private readonly NumbersMemo<ShipNumbers> numbers = new NumbersMemo<ShipNumbers>();
        private readonly Dictionary<int, string> effectsOf = new Dictionary<int, string>();   // by item: the game's text, made once
        private int slowLogged, failedHull;
        private int scalesSeen = -1;   // ItemScales.Version the two caches above were made under

        // A server's item values change what the items do: what was worked out under others is dropped.
        private void Current()
        {
            if (scalesSeen == ItemScales.Version) return;
            scalesSeen = ItemScales.Version;
            numbers.Clear(); effectsOf.Clear();
        }

        internal static FittingSlots Create(RectTransform host, PromodShipCard shown)
        {
            FittingSlots view = host.gameObject.AddComponent<FittingSlots>(); view.card = shown;
            view.slots = Node(host, "Slots"); Stretch(view.slots); VBox(view.slots, 4, 8);
            view.chooser = Node(host, "Chooser"); Stretch(view.chooser); VBox(view.chooser, 4, 8);
            RectTransform bar = Row(view.chooser, "Bar", 30);
            view.chooserTitle = Label(bar, "", 16, Gold, 0); Flexible(view.chooserTitle.transform, 1);
            UiKit.Width(ButtonAt(bar, Lang.T("fitting.back"), view.Close, Blue, 0).transform, 120);
            view.choices = UiKit.Scroll(view.chooser, "Choices"); VBox(view.choices, 4, 0); UiKit.ScrollBar(view.choices);
            view.chooser.gameObject.SetActive(false);
            return view;
        }

        internal void Show(Model next)
        {
            if (model == null || next == null || model.Key != next.Key || next.Locked) { Close(); pointed = null; }
            preview.Cancel();
            model = next;
            if (model == null) { Clear(slots); slotRows.Clear(); slotHeadings.Clear(); slotsFor = null; card.Show(null, null); return; }
            card.Show(model.Hull, Numbers(null, null, model.Wood));
            Slots();
            if (slotAt >= 0) List();
            // A reply while the pointer rests on a choice: its preview comes back, with the new fitting.
            if (pointed != null && slotAt >= 0 && pointedKind == slotKind && pointedAt == slotAt) Preview(true, pointedKind, pointedAt, pointedId);
        }

        // While a request is out nothing can be changed.
        internal void Busy(bool pending) { busy = pending; }

        internal void PreviewWood(string key) { if (model != null) card.Preview(key != null ? Numbers(null, null, OfficialLoadouts.WoodOf(key)) : null); }

        private static ItemTemplate Template(int id) { return id == 0 || ItemTemplateDB.Instance == null ? null : ItemTemplateDB.Instance.GetItemTemplate(id); }
        private ItemTemplate Item(int id) { return model.Names.ContainsKey(id) ? null : Template(id); }

        // What is fitted, with "items" in place of one kind (null: as it is).
        private ShipNumbers Numbers(string kind, List<int> items, OfficialLoadouts.Wood wood)
        {
            if (model.Hull == null) return null;
            if (numbersFailed && failedHull == model.Hull.Id) return null;   // the game could not give them: not asked again on every row
            // An item that is something else to the client would add another item's effects.
            Func<string, List<int>> of = each => (each == kind ? items : model.Held[each]).Select(id => model.Names.ContainsKey(id) ? 0 : id).ToList();
            List<int> modules = of("modules"), books = of("books"), perks = of("perks");
            Current();
            string key = NumbersMemo<ShipNumbers>.Key(model.Hull.Id, modules, books, perks, wood != null ? wood.Frame : 0, wood != null ? wood.Planking : 0, Lang.Current);
            ShipNumbers known = numbers.Get(key);
            if (known != null) return known;
            try
            {
                System.Diagnostics.Stopwatch clock = System.Diagnostics.Stopwatch.StartNew();
                ShipNumbers made = ShipNumbers.Of(model.Hull, modules, books, perks, wood);
                // Log the initial preview costs and later slow calculations.
                long ms = clock.ElapsedMilliseconds;
                if (slowLogged < 3 || ms >= 20 && slowLogged < 10) { slowLogged++; Log.Info("ship numbers for " + model.Hull.Name + ": " + ms + " ms"); }
                numbers.Put(key, made);
                return made;
            }
            catch (Exception exception)
            {
                if (!numbersFailed) Log.Error("the numbers of " + model.Hull.Name, exception);
                numbersFailed = true; failedHull = model.Hull.Id;
                return null;
            }
        }

        // -- the slots ----------------------------------------------------------------

        // The rows by slot, with the item each shows, and what fixes their layout: shown again after a click,
        // only the rows whose item changed are made again (a click changes one or two), not the whole column.
        private readonly Dictionary<string, KeyValuePair<int, RectTransform>> slotRows = new Dictionary<string, KeyValuePair<int, RectTransform>>();
        private readonly Dictionary<string, Text> slotHeadings = new Dictionary<string, Text>();
        private string slotsFor;

        private void Slots()
        {
            int letters = Letters();
            string layout = model.Key + "|" + model.Locked + "|" + ItemScales.Version + "|" + letters + "|" + model.Names.Count + "|"
                            + string.Join(",", Kinds.Select(kind => model.Count(kind).ToString()).ToArray());
            if (layout != slotsFor)
            {
                Clear(slots); slotRows.Clear(); slotHeadings.Clear(); slotsFor = layout;
                foreach (string each in Kinds)
                {
                    string kind = each;
                    int count = model.Count(kind); if (count == 0) continue;
                    slotHeadings[kind] = Label(slots, SlotsHeading(kind), 15, Gold, 21);
                    for (int i = 0; i < count; i++) SlotRow(kind, i, letters);
                }
                return;
            }
            foreach (string kind in Kinds)
            {
                int count = model.Count(kind); if (count == 0) continue;
                Text heading = slotHeadings[kind]; string text = SlotsHeading(kind);
                if (heading.text != text) heading.text = text;
                List<int> held = model.Held[kind];
                for (int i = 0; i < count; i++)
                {
                    int id = i < held.Count ? held[i] : 0;
                    KeyValuePair<int, RectTransform> shown = slotRows[kind + " " + i];
                    if (shown.Key == id) continue;
                    int place = shown.Value.GetSiblingIndex();
                    shown.Value.gameObject.SetActive(false); Destroy(shown.Value.gameObject);
                    SlotRow(kind, i, letters).SetSiblingIndex(place);
                }
            }
        }

        private string SlotsHeading(string kind)
        {
            return Heading(kind) + "   " + model.Held[kind].Count(id => id != 0) + "/" + model.Count(kind);
        }

        private RectTransform SlotRow(string kind, int at, int letters)
        {
            List<int> held = model.Held[kind];
            int id = at < held.Count ? held[at] : 0;
            RectTransform row = ItemRow(slots, kind + " " + at, id, model.Locked ? Lang.T("fitting.empty") : Empty(kind), "", CardColour * 1.5f,
                                        model.Locked ? (Action)null : delegate { Open(kind, at); }, null);
            slotRows[kind + " " + at] = new KeyValuePair<int, RectTransform>(id, row);
            // An equal share each, whatever is in it.
            Flexible(row, 1, true); LayoutElement share = Element(row); share.minHeight = share.preferredHeight = 0;
            if (id == 0) return row;
            // One line of effects, drawn whatever the row's height; the rest when pointed at.
            string effects = Effects(id), first = BrowserRules.FirstEffects(effects, letters - 4);
            Text line = row.Find("Texts").GetChild(1).GetComponent<Text>();
            line.text = first; line.verticalOverflow = VerticalWrapMode.Overflow; line.horizontalOverflow = HorizontalWrapMode.Overflow;
            if (first != effects) HoverTip.Attach(row.gameObject, effects.Replace(BrowserRules.EffectSeparator, "\n"), Ui.PanelFont());
            if (model.Locked) return row;
            Button remove = ButtonAt(row, "×", delegate { Change(kind, at, 0); }, new Color(.25f, .16f, .16f, 1), 0);
            UiKit.Width(remove.transform, 34);
            remove.gameObject.AddComponent<Pointer>().Over = delegate(bool over) { Preview(over, kind, at, 0); };
            return row;
        }

        private static string Heading(string kind)
        {
            return kind == "modules" ? Lang.T("fitting.modules") : kind == "books" ? Lang.T("fitting.books") : Lang.T("common.officer_perks");
        }
        private static string Empty(string kind)
        {
            return kind == "modules" ? Lang.T("fitting.choose_a_module") : kind == "books" ? Lang.T("fitting.choose_a_book") : Lang.T("fitting.choose_a_perk");
        }
        private static string SlotName(string kind, int at)
        {
            return kind == "modules" ? Lang.T("slot.module", at + 1) : kind == "books" ? Lang.T("slot.book", at + 1) : Lang.T("slot.officer_perk", at + 1);
        }
        private string NameOf(int id)
        {
            string named; if (model.Names.TryGetValue(id, out named)) return named;
            ItemTemplate item = Item(id);
            return item != null ? PerkName(item.Name, model.PerkLevel) : id.ToString();
        }

        // Where the officer's level is fixed, "Gunner 5" says nothing the level does not.
        internal static string PerkName(string name, int? level)
        {
            string ending = " " + level;
            return level.HasValue && name != null && name.EndsWith(ending, StringComparison.Ordinal) ? name.Substring(0, name.Length - ending.Length) : name;
        }

        // The item's icon, name (with a note) and effects; an empty slot has "empty" alone. No click: shown only.
        private RectTransform ItemRow(Transform parent, string name, int id, string empty, string note, Color colour, Action click, Action<bool> over)
        {
            RectTransform row = Row(parent, name, 0);
            Image back = row.gameObject.AddComponent<Image>(); back.color = colour;
            HorizontalLayoutGroup group = row.GetComponent<HorizontalLayoutGroup>();
            group.padding = new RectOffset(6, 6, 3, 3); group.spacing = 10;
            if (click != null) row.gameObject.AddComponent<Hover>();
            Pointer pointer = row.gameObject.AddComponent<Pointer>();
            pointer.Clicked = click; pointer.Over = over;
            ItemTemplate item = Item(id);
            RectTransform icon = Node(row, "Icon"); UiKit.Width(icon, 44);
            if (id == 0)
            {
                Text plus = Label(icon, click != null ? "+" : "", 22, Muted, 0); Stretch(plus.rectTransform); plus.alignment = TextAnchor.MiddleCenter;
                Flexible(Label(row, empty, 14, Muted, 0).transform, 1);
                return row;
            }
            Image image = icon.gameObject.AddComponent<Image>(); image.preserveAspect = true; image.raycastTarget = false;
            image.sprite = item != null ? item.SmallImage : null; image.enabled = image.sprite != null;
            RectTransform texts = Node(row, "Texts"); Flexible(texts, 1); VBox(texts, 0, 0);
            Label(texts, NameOf(id) + note, 14, Color.white, NameHeight);
            // No height of its own asked for: a long list would push the name out.
            Text effects = Label(texts, Effects(id), 11, Muted, 0); LayoutElement fill = Element(effects.transform);
            fill.minHeight = fill.preferredHeight = 0; fill.flexibleHeight = 1;
            // Its height is given (List, Slots), so no size is searched for: best fit lays a text out several times.
            effects.resizeTextForBestFit = false;
            return row;
        }

        private const float NameHeight = 19;
        // About as many letters of effects as a line holds at the column's width.
        private int Letters()
        {
            float width = ((RectTransform)transform).rect.width;
            return width > 0 ? Mathf.Clamp((int)(width / 9), 36, 100) : 76;
        }

        // An item's effects, worked out once per item (the game's text for them is made anew on every call).
        private string Effects(int id)
        {
            if (id == 0 || model.Names.ContainsKey(id)) return "";
            Current();
            string effects;
            if (!effectsOf.TryGetValue(id, out effects)) effectsOf[id] = effects = EffectsOf(Template(id));
            return effects;
        }

        private static string EffectsOf(ItemTemplate item)
        {
            ModuleTemplate module = item as ModuleTemplate;
            string effects = module == null ? "" : BrowserRules.OneLineEffects(
                ItemToTooltipConverters.ModuleConverter.GetModuleAttributeModifiersInformation(module.Modifiers));
            return effects.Length > 0 || item == null ? effects : (item.Description ?? "").Replace('\n', ' ');
        }

        // -- choosing -------------------------------------------------------------------

        private void Open(string kind, int at)
        {
            if (busy) return;
            slotKind = kind; slotAt = at;
            slots.gameObject.SetActive(false); chooser.gameObject.SetActive(true);
            List();
            choices.GetComponentInParent<ScrollRect>().verticalNormalizedPosition = 1;
        }

        internal void Close()
        {
            preview.Cancel(); pointed = null;
            if (slotAt < 0) return;
            slotAt = -1;
            chooser.gameObject.SetActive(false); slots.gameObject.SetActive(true);
            card.Preview(null);
        }

        // The rows the open list was built with, by item: shown again for the same slot (a lobby reply
        // while it is open, the same slot opened again), they are repainted, not made again.
        private sealed class ChoiceRow { public Image Back; public Text Name; public Pointer Pointer; public GameObject Host; }
        private readonly Dictionary<int, ChoiceRow> choiceRows = new Dictionary<int, ChoiceRow>();
        private string choicesFor;

        private void List()
        {
            string kind = slotKind; int at = slotAt;
            List<int> held = model.Held[kind];
            int here = at < held.Count ? held[at] : 0;
            chooserTitle.text = SlotName(kind, at);
            int letters = Letters();
            List<int> order = model.Choices[kind][at].OrderBy(i => NameOf(i), StringComparer.Ordinal).ToList();
            // What fixes the rows themselves: the ship, the slot, the items and their order, the "leave empty" row and the width.
            string built = model.Key + "|" + kind + "|" + at + "|" + (here != 0) + "|" + letters + "|" + ItemScales.Version + "|" + string.Join(",", order.Select(i => i.ToString()).ToArray());
            bool again = built == choicesFor;
            if (!again)
            {
                Clear(choices); choiceRows.Clear(); choicesFor = built;
                if (here != 0)
                    UiKit.Height(ItemRow(choices, "Choice 0", 0, Lang.T("equipment.leave_empty"), "", CardColour * 1.5f, delegate { Change(kind, at, 0); },
                                  delegate(bool over) { Preview(over, kind, at, 0); }), 40);
            }
            foreach (int each in order)
            {
                int id = each;
                string refused = model.Refused == null ? null : model.Refused(kind, With(kind, at, id));
                Color colour = id == here ? Blue * .8f : held.Contains(id) ? new Color(.12f, .2f, .28f, 1) : refused != null ? CardColour : CardColour * 1.5f;
                string[] gone = BrowserRules.Replaced(held, at, id, model.Clash).Select(i => NameOf(i)).ToArray();
                string note = refused != null ? "   (" + refused + ")" : gone.Length == 0 ? "" : "   " + Lang.T("fitting.takes_off", string.Join(", ", gone));
                Action click = refused != null ? (Action)null : delegate { Change(kind, at, id); };
                ChoiceRow known;
                if (again && choiceRows.TryGetValue(id, out known))
                {
                    if (known.Back.color != colour) known.Back.color = colour;
                    string name = NameOf(id) + note;
                    if (known.Name.text != name) known.Name.text = name;
                    known.Pointer.Clicked = click;
                    Hover lit = known.Host.GetComponent<Hover>();
                    if (click != null && lit == null) known.Host.AddComponent<Hover>();
                    else if (lit != null && lit.enabled != (click != null)) lit.enabled = click != null;
                    continue;
                }
                RectTransform row = ItemRow(choices, "Choice " + id, id, "", note, colour, click, delegate(bool over) { Preview(over, kind, at, id); });
                UiKit.Height(row, (NameHeight + (1 + Effects(id).Length / letters) * 14) * PromodPanelView.TextScale + 12);
                choiceRows[id] = new ChoiceRow { Back = row.GetComponent<Image>(), Name = row.Find("Texts").GetChild(0).GetComponent<Text>(),
                                                 Pointer = row.GetComponent<Pointer>(), Host = row.gameObject };
            }
        }

        private List<int> With(string kind, int at, int id)
        {
            return BrowserRules.Put(model.Held[kind], at, id, model.Count(kind), kind == "perks", model.Clash);
        }

        // Shown once the pointer rests (Update): a pointer crossing rows asks for nothing.
        private string pointed, pointedKind; private int pointedAt, pointedId;   // the row the pointer is on, if any
        private void Preview(bool over, string kind, int at, int id)
        {
            if (model == null) return;
            if (!over) { pointed = null; preview.Want(null, null, Time.unscaledTime); return; }
            pointed = kind + " " + at + " " + id; pointedKind = kind; pointedAt = at; pointedId = id;
            previewKind = kind;
            preview.Want(kind + " " + at + " " + id, With(kind, at, id), Time.unscaledTime);
        }

        private void Change(string kind, int at, int id)
        {
            if (busy) return;
            List<int> next = With(kind, at, id);
            Close();
            Changed(kind, next);
        }

        private void Update()
        {
            if (slotAt >= 0 && Input.GetKeyDown(KeyCode.Escape)) Close();
            string key; List<int> items;
            if (preview.Pending && preview.Due(Time.unscaledTime, out key, out items) && model != null)
                card.Preview(key != null ? Numbers(previewKind, items, model.Wood) : null);
        }
    }
}
