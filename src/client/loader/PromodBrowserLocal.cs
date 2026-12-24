using System;
using System.Collections.Generic;
using System.Linq;
using Newtonsoft.Json.Linq;
using UnityEngine;
using UnityEngine.UI;
using static Promod.Client.UiKit;

namespace Promod.Client
{
    // The Offline / LAN page: a battle against bots on this computer alone,
    // or one that others on the same network (or a VPN) can join, with every
    // setting a host has (LocalRules), a part at a time, each short enough
    // to need no scrolling. An empty box shows in grey what it stands for.
    internal sealed partial class PromodBrowserView
    {
        internal sealed class LocalModel
        {
            public bool Installed, Starting, Running;
            public string Address, Error;   // Address: where friends on the network join; null with no network
            public LocalGame.Outcome Outcome;   // null: not asked yet, or being asked
        }

        private enum Part { Game, Rounds, Teams, Guns, Battle, Bots, Items, Server }

        internal Action PlayLocal, StopLocal, CopyLocal;
        internal LocalGame.Choices Local;
        internal Func<List<LocalGame.Arena>> LocalArenas;

        private static readonly string[] SetTexts = { "local.in_turn", "common.line", "common.frigates", "common.coastal" };
        private static readonly string[] PartTexts = { "local.part_game", "local.part_rounds", "local.part_teams", "local.part_guns", "local.part_battle", "local.part_bots", "local.part_items", "local.part_server" };
        private readonly List<Action> localMarks = new List<Action>();       // of the part shown
        private readonly List<Selectable> localControls = new List<Selectable>();
        private readonly List<Image> localTabs = new List<Image>();
        private RectTransform localBox, localList, localInto;   // localInto: where the next line goes, the list or a column of it
        private Button localPlay, localStop, localCopy, localReset, localShare, localTake;
        private Text localStatus;
        private Part localPart;
        private string localSet = "line", localWrong, localTold;   // localTold: good news, shown where localWrong is
        private int localItem, localKind;
        private JObject localBasis, localDraft;
        private bool localBuilt;

        private void BuildLocal(Transform page) { localBox = Box(page, "Local", 8); Stretch(localBox); }

        // When first opened: by then the driver has given the choices and the maps.
        private void FillLocal()
        {
            if (localBuilt) return;
            localBuilt = true;
            VerticalLayoutGroup group = localBox.GetComponent<VerticalLayoutGroup>();
            group.spacing = 6; group.padding = new RectOffset(24, 24, 10, 10);
            Small(Label(localBox, Lang.T("local.lan_hint"), 14, Muted, 20));
            Small(Label(localBox, Lang.T("local.frames_hint"), 14, Warning, 20));
            if (LocalServer.Installed)
            {
                try { localDraft = LocalServer.Draft(); localBasis = LocalServer.Ruleset(Local.Base); }
                catch (Exception exception) { Log.Error("the local server's rules", exception); }
            }
            RectTransform row = Row(localBox, "Parts", 34);
            for (int i = 0; i < PartTexts.Length; i++)
            {
                Part part = (Part)i;
                // Without the server's rules there is nothing to show but the first part.
                Button tab = ButtonAt(row, Lang.T(PartTexts[i]), delegate { localPart = part; Relist(); }, CardColour, 0);
                Flexible(tab.transform, 1); localTabs.Add(tab.GetComponent<Image>());
                tab.interactable = i == 0 || localBasis != null && localDraft != null;
            }
            localList = Scroll(localBox, "Settings"); VBox(localList, 5, 0);
            ScrollBar(localList).verticalScrollbarVisibility = ScrollRect.ScrollbarVisibility.AutoHide;
            row = Row(localBox, "Buttons", 44); row.GetComponent<HorizontalLayoutGroup>().spacing = 10;
            localPlay = ButtonAt(row, "", delegate { PlayLocal(); }, Blue, 0); UiKit.Width(localPlay.transform, 220);
            localStop = ButtonAt(row, Lang.T("local.stop"), delegate { StopLocal(); }, CardColour * 2, 0); UiKit.Width(localStop.transform, 170);
            localCopy = ButtonAt(row, Lang.T("local.copy"), delegate { CopyLocal(); }, CardColour * 2, 0); UiKit.Width(localCopy.transform, 180);
            localReset = ButtonAt(row, Lang.T("local.reset"), delegate { Local.Rules = new JObject(); Relist(); }, CardColour * 2, 0); UiKit.Width(localReset.transform, 180);
            localShare = ButtonAt(row, Lang.T("local.share"), delegate { GUIUtility.systemCopyBuffer = Local.Share(); Tell("local.shared"); }, CardColour * 2, 0); UiKit.Width(localShare.transform, 160);
            localTake = ButtonAt(row, Lang.T("local.take"), delegate { TakeLocal(); }, CardColour * 2, 0); UiKit.Width(localTake.transform, 160);
            foreach (Button each in new[] { localPlay, localStop, localCopy, localReset, localShare, localTake }) Small(each.GetComponentInChildren<Text>());
            localStatus = Label(row, "", 15, Color.white, 0); Flexible(localStatus.transform, 1); Small(localStatus);
            int dropped = DropUnknown();
            if (dropped > 0) localWrong = localTold = Lang.T("local.left_out", dropped);
            List();
        }

        private void Relist() { localWrong = null; List(); ShowLocal(); }

        // The settings of the part shown, made again.
        private void List()
        {
            Clear(localList); localInto = localList; localMarks.Clear(); localControls.Clear();
            for (int i = 0; i < localTabs.Count; i++) localTabs[i].color = i == (int)localPart ? Blue : CardColour;
            ScrollRect scroll = localList.GetComponentInParent<ScrollRect>(); if (scroll != null) scroll.verticalNormalizedPosition = 1;
            switch (localPart)
            {
                case Part.Game: Game(); break;
                case Part.Rounds: Options(LocalRules.Options.Where(each => each.Section == LocalRules.Format)); break;
                case Part.Teams: Teams(); break;
                case Part.Guns: Guns(); break;
                case Part.Battle: Options(LocalRules.Options.Where(each => (each.Section == LocalRules.Battle || each.Section == LocalRules.Sailing) && !OfBots(each))); break;
                case Part.Bots: Options(LocalRules.Options.Where(OfBots)); break;
                case Part.Items: ItemValues(); break;
                case Part.Server: Options(LocalRules.Options.Where(each => each.Section == LocalRules.Server)); break;
            }
        }

        private static bool OfBots(LocalRules.Option option) { return option.Key.StartsWith("bot", StringComparison.Ordinal); }

        // -- the parts ----------------------------------------------------------------

        private void Game()
        {
            RectTransform row = LocalLine(Lang.T("local.set"));
            for (int i = 0; i < LocalGame.Sets.Length; i++)
            {
                string set = LocalGame.Sets[i];
                LocalPick(row, Lang.T(SetTexts[i]), () => Local.Set == set, delegate { Local.Set = set; });
            }
            row = LocalLine(Lang.T("local.map"));
            List<string> names = LocalGame.MapNames(LocalArenas());
            if (names.Count > 0 && !names.Contains(Local.Map)) Local.Map = LocalGame.AnyMap;   // a map of another version
            var texts = new List<string> { Lang.T("local.in_turn") }; texts.AddRange(names);
            Drop(row, texts, names.IndexOf(Local.Map) + 1, delegate(int chosen) { Local.Map = chosen == 0 ? LocalGame.AnyMap : names[chosen - 1]; ShowLocal(); });
            row = LocalLine(Lang.T("local.bots"));
            LocalPick(row, Lang.T("settings.on"), () => Local.Bots, delegate { Local.Bots = true; });
            LocalPick(row, Lang.T("settings.off"), () => !Local.Bots, delegate { Local.Bots = false; });
            row = LocalLine(Lang.T("local.password"));
            InputField secret = Field(row, Lang.T("local.password_hint"), LocalGame.PasswordLength, false, null);
            secret.text = Local.Password; Flexible(secret.transform, 1); localControls.Add(secret);
            secret.onValueChanged.AddListener(delegate(string typed) { Local.Password = typed; });
            row = LocalLine(Lang.T("local.base"));
            LocalPick(row, Lang.T("local.base_public"), () => Local.Base == "public", delegate { Rebase("public"); });
            LocalPick(row, Lang.T("local.base_match"), () => Local.Base == "match", delegate { Rebase("match"); });
            Label(localList, Lang.T("local.turn_hint"), 14, Muted, 40);
        }

        private void Tell(string text) { localWrong = localTold = Lang.T(text); ShowLocal(); }

        // Values of items this game doesn't have, which the server would refuse; how many there were.
        private int DropUnknown()
        {
            var listed = new HashSet<long>();
            for (int kind = 0; kind < KindTexts.Length; kind++)
            {
                List<ModuleTemplate> items = ItemsOf(kind);
                if (items.Count == 0) return 0;   // the game's items are not loaded: nothing to go by
                foreach (ModuleTemplate item in items) listed.Add(item.Id);
            }
            return LocalRules.DropUnknown(Local.Rules, EffectNames, listed.Contains);
        }

        private static ICollection<string> EffectNames(long id)
        {
            ModuleTemplate item = ItemTemplateDB.Instance.GetItemTemplate(id) as ModuleTemplate;
            if (item == null || item.Modifiers == null) return null;
            return item.Modifiers.Where(each => each != null && each.MappingIds != null).SelectMany(each => each.MappingIds)
                       .Where(each => each != null && !string.IsNullOrEmpty(each.Value)).Select(each => each.Value).ToList();
        }

        // A friend's settings, from the clipboard, in place of these.
        private void TakeLocal()
        {
            if (!Local.Take(GUIUtility.systemCopyBuffer)) { localWrong = Lang.T("local.not_shared"); localTold = null; ShowLocal(); return; }
            if (!LocalArenas().Exists(arena => arena.Name == Local.Map)) Local.Map = LocalGame.AnyMap;   // a map this copy doesn't have
            Rebase(Local.Base);
            int dropped = DropUnknown();
            List(); Tell("local.taken");
            if (dropped > 0) { localWrong = localTold = Lang.T("local.taken") + " " + Lang.T("local.left_out", dropped); ShowLocal(); }
        }

        private void Rebase(string name)
        {
            try { localBasis = LocalServer.Ruleset(name); Local.Base = name; }
            catch (Exception exception) { Log.Error("ruleset " + name, exception); }
        }

        // Two columns, read down the first and then the second.
        private void Options(IEnumerable<LocalRules.Option> options)
        {
            List<LocalRules.Option> all = options.ToList();
            RectTransform[] columns = Columns(1, 1);
            for (int i = 0; i < all.Count; i++) { localInto = columns[i < (all.Count + 1) / 2 ? 0 : 1]; Setting(all[i], null); }
            localInto = localList;
        }

        private RectTransform[] Columns(params float[] widths)
        {
            RectTransform row = Row(localList, "Columns", 0); row.GetComponent<HorizontalLayoutGroup>().spacing = 24;
            return widths.Select(width => { RectTransform column = Node(row, "Column"); Flexible(column, width); VBox(column, 5, 0); return column; }).ToArray();
        }

        private static void Small(Text text) { text.resizeTextMinSize = 10; }

        // Which battle set the values under it are of.
        private void SetRow(bool every)
        {
            RectTransform row = LocalLine(Lang.T("local.for_set"));
            if (every) LocalPick(row, Lang.T("local.every_set"), () => localSet.Length == 0, delegate { localSet = ""; List(); });
            for (int i = 0; i < LocalRules.SetIds.Length; i++)
            {
                string set = LocalRules.SetIds[i];
                LocalPick(row, Lang.T(SetTexts[i + 1]), () => localSet == set, delegate { localSet = set; List(); });
            }
        }

        private void Teams()
        {
            if (localSet.Length == 0) localSet = "line";
            string set = localSet;
            SetRow(false);
            RectTransform row = LocalLine(Lang.T("local.sizes"));
            Func<int> size = () => LocalRules.TeamSize(Local.Rules, localDraft, set);
            Stepper(row, "size", 90, () => size() + "v" + size(), by => LocalRules.SetSize(Local.Rules, localDraft, set, size() + by));
            foreach (int each in LocalRules.Sizes)
            {
                int wanted = each;
                LocalPick(row, each + "v" + each, () => size() == wanted, delegate { LocalRules.Resize(Local.Rules, localDraft, set, wanted); List(); }, 86);
            }
            bool free = LocalRules.Free(Local.Rules, set), any = LocalRules.AnyRate(Local.Rules, set);
            row = LocalLine(Lang.T("local.opt_pick_mode"));
            LocalPick(row, Lang.T("local.draft"), () => !free, delegate { LocalRules.SetFree(Local.Rules, localDraft, set, false); List(); });
            LocalPick(row, Lang.T("local.free"), () => free, delegate { LocalRules.SetFree(Local.Rules, localDraft, set, true); List(); });
            if (free)
            {
                row = LocalLine(Lang.T("local.rates"));
                LocalPick(row, Lang.T("local.any_rate"), () => any, delegate { LocalRules.SetAnyRate(Local.Rules, localDraft, set, true); List(); });
                LocalPick(row, Lang.T("local.each_rate"), () => !any, delegate { LocalRules.SetAnyRate(Local.Rules, localDraft, set, false); List(); });
            }
            if (!any) RateCards(set);
            RectTransform[] columns = Columns(1, 1);
            int place = 0;
            foreach (LocalRules.Option option in LocalRules.SetOptions)
            {
                // Without a draft nobody bans.
                if (option.Kind != LocalRules.Kind.Whole || free && option.Key == "bansPerTeam") continue;
                LocalRules.Option one = option;
                string own = LocalRules.Own(one, set, localBasis, localDraft);
                string[] path = LocalRules.Path(one, set);
                Func<int> now = () => { string held = LocalRules.Show(LocalRules.At(Local.Rules, path)); return int.Parse(held.Length > 0 ? held : own); };
                localInto = columns[place++ % 2];
                Stepper(LocalLine(Lang.T(one.Label)), one.Key, 60, () => now().ToString(), by =>
                {
                    int next = now() + by;
                    if (next < one.Low || next > one.High) return;
                    LocalRules.Put(Local.Rules, next.ToString() == own ? null : (JToken)next, path);
                });
            }
            localInto = localList;
            Label(localList, Lang.T("local.size_hint"), 14, Muted, 40);
            Text comes = Label(localList, "", 15, Color.white, 22), odd = Label(localList, "", 15, Warning, 22); Small(comes); Small(odd);
            localMarks.Add(delegate
            {
                LocalGame.Outcome.Set made = MadeOf(set);
                Put(comes, model.Local.Outcome != null && model.Local.Outcome.Wrong != null ? "" : made == null ? Lang.T("local.checking") : Lang.T("local.comes_to", (made.Floor > 0 ? Plain(made.Floor) + " - " : "") + Plain(made.Cap)) + (made.Grown != null ? "  ·  " + Lang.T("local.grows", made.Grown.TeamSize, Plain(made.Grown.Cap)) : ""));
                int asked = LocalRules.Bans(Local.Rules, localBasis, localDraft, set);
                Put(odd, made == null ? "" : ((made.Copies > 1 ? Lang.T("local.repeats", made.Copies) + " " : "")
                    + (made.Grown != null && made.Grown.Copies > made.Copies ? Lang.T("local.grows_repeats", made.Grown.TeamSize, made.Grown.Copies) + " " : "") + (!free && made.Bans < asked ? Lang.T("local.fewer_bans", made.Bans, asked) : "")).Trim());
            });
            Text weak = Label(localList, "", 14, Warning, 22); Small(weak);
            localMarks.Add(delegate { Put(weak, !free && Math.Max(size(), MadeOf(set) != null && MadeOf(set).Grown != null ? MadeOf(set).Grown.TeamSize : 0) > LocalRules.MostDrafted ? Lang.T("local.weak_draft", LocalRules.MostDrafted) : ""); });
        }

        // One card for each rate, side by side; the rates a team doesn't sail are dimmed.
        private void RateCards(string set)
        {
            RectTransform row = LocalLine(Lang.T("local.ships_per_rate")); UiKit.Height(row, 52 * PromodPanelView.TextScale + 10);
            for (int rate = 1; rate <= LocalRules.Rates; rate++)
            {
                int of = rate;
                Func<int> ships = () => LocalRules.Ships(Local.Rules, localDraft, set)[of - 1];
                RectTransform card = Node(row, "Rate " + rate); Flexible(card, 1);
                Image back = card.gameObject.AddComponent<Image>();
                VBox(card, 2, 4);
                Text name = Label(card, PromodLoadoutView.RateName(rate), 14, Muted, 18); name.alignment = TextAnchor.MiddleCenter; Small(name);
                Text number = Stepper(Row(card, "Ships", 34), "rate " + rate, 0, () => ships().ToString(), by => LocalRules.SetShips(Local.Rules, localDraft, set, of, ships() + by));
                Button[] steps = card.GetComponentsInChildren<Button>();
                localMarks.Add(delegate
                {
                    bool sails = ships() > 0;
                    foreach (Button each in steps) each.targetGraphic.color = sails ? RateStepColour : PromptColour;
                    back.color = sails ? RateColour : RowColour; name.color = sails ? Color.white : Muted; number.color = sails ? Color.white : Muted * .7f;
                });
            }
        }

        private LocalGame.Outcome.Set MadeOf(string set)
        {
            LocalGame.Outcome.Set made = null;
            if (model.Local.Outcome != null) model.Local.Outcome.Sets.TryGetValue(set, out made);
            return made;
        }

        // The sets about to be played whose teams bring a ship more than once.
        private string Repeats()
        {
            return string.Join(" ", LocalRules.SetIds.Where(set => (Local.Set.Length == 0 || Local.Set == set) && MadeOf(set) != null && MadeOf(set).Copies > 1)
                .Select(set => Lang.T("local.repeats_in", Lang.T("common." + set), MadeOf(set).Copies)).ToArray());
        }

        // A number between two buttons, as wide as given (0: all there is); one that would leave its limits changes nothing.
        private Text Stepper(RectTransform row, string name, float width, Func<string> shown, Action<int> step)
        {
            Text between = null;
            foreach (int by in new[] { -1, 1 })
            {
                int change = by;
                Button button = ButtonAt(row, by < 0 ? "-" : "+", delegate { localWrong = null; step(change); ShowLocal(); }, PromptColour, 0);
                button.name = "Step " + name + (by < 0 ? " less" : " more"); UiKit.Width(button.transform, 34); localControls.Add(button);
                if (by > 0) continue;
                Text number = Label(row, "", 16, Color.white, 0); number.alignment = TextAnchor.MiddleCenter; if (width > 0) UiKit.Width(number.transform, width); else Flexible(number.transform, 1);
                localMarks.Add(delegate { Put(number, shown()); }); between = number;
            }
            return between;
        }

        private void Guns()
        {
            if (localSet.Length == 0) localSet = "line";
            SetRow(false);
            Small(Label(localList, Lang.T("local.guns_hint"), 14, Muted, 40));
            foreach (int rate in LocalRules.RatesOf(Local.Rules, localDraft, localSet)) GunRow(rate.ToString(), Lang.T("local.guns_of", rate));
            GunRow(LocalRules.Fallback, Lang.T("local.guns_fallback"));
        }

        private void GunRow(string rate, string text)
        {
            string set = localSet;
            var names = new List<string> { Lang.T("local.default", Lang.Guns(LocalRules.OwnGuns(localDraft, set, rate))) };
            names.AddRange(LocalRules.Guns.Select(each => Lang.Guns(each)));
            string now = LocalRules.Show(LocalRules.At(Local.Rules, LocalRules.Sets, set, "guns", rate));
            Drop(LocalLine(text), names, Array.IndexOf(LocalRules.Guns, now) + 1, delegate(int chosen)
            {
                LocalRules.Put(Local.Rules, chosen == 0 ? null : (JToken)LocalRules.Guns[chosen - 1], LocalRules.Sets, set, "guns", rate);
                ShowLocal();
            });
        }

        private static readonly string[] KindTexts = { "local.kind_upgrades", "local.kind_books", "local.kind_perks" };

        // Which upgrades, books and perks players may fit, and how strong each
        // is: all of a kind on the left, the chosen one's effects on the right.
        private void ItemValues()
        {
            SetRow(true);
            RectTransform[] sides = Columns(2.3f, 1);
            RectTransform row = Row(sides[0], "Kinds", 32);
            for (int i = 0; i < KindTexts.Length; i++)
            {
                int kind = i;
                LocalPick(row, Lang.T(KindTexts[i]), () => localKind == kind, delegate { localKind = kind; List(); }, 150);
            }
            List<ModuleTemplate> items = ItemsOf(localKind);
            if (items.Count == 0) return;
            ModuleTemplate chosen = items.Find(each => each.Id == localItem) ?? items[0];
            localItem = (int)chosen.Id;
            const int across = 3;
            RectTransform grid = Row(sides[0], "Items", 0); grid.GetComponent<HorizontalLayoutGroup>().spacing = 8;
            RectTransform[] columns = Enumerable.Range(0, across).Select(i => { RectTransform column = Node(grid, "Column"); Flexible(column, 1); VBox(column, 3, 0); return column; }).ToArray();
            int down = (items.Count + across - 1) / across;
            for (int i = 0; i < items.Count; i++) ItemCell(columns[i / down], items[i]);

            localInto = sides[1];
            Small(Label(localInto, Lang.T("local.items_hint"), 13, Muted, 50));
            Text name = Label(localInto, chosen.Name, 16, Gold, 24); Small(name);
            Factor("*", Lang.T("local.all_effects"));
            foreach (KeyValuePair<string, string> effect in EffectsOf(chosen)) Factor(effect.Key, effect.Value);
            localInto = localList;
        }

        private void ItemCell(RectTransform column, ModuleTemplate item)
        {
            long id = item.Id;
            string set = localSet;
            RectTransform cell = Row(column, "Item " + id, 25);
            Button offered = ButtonAt(cell, "", delegate { localWrong = null; LocalRules.Offer(Local.Rules, set, id, !LocalRules.IsOffered(Local.Rules, set, id)); ShowLocal(); }, PromptColour, 0);
            offered.name = "Offered " + id; UiKit.Width(offered.transform, 58); localControls.Add(offered);
            Button name = ButtonAt(cell, "", delegate { localItem = (int)id; List(); ShowLocal(); }, id == localItem ? PromptColour : CardColour, 0); Flexible(name.transform, 1);
            Image image = offered.GetComponent<Image>();
            Text on = offered.GetComponentInChildren<Text>(), text = name.GetComponentInChildren<Text>();
            Small(on); Small(text); text.resizeTextMaxSize = 14; text.alignment = TextAnchor.MiddleLeft;
            localMarks.Add(delegate
            {
                bool may = LocalRules.IsOffered(Local.Rules, set, id);
                image.color = may ? Blue : PromptColour; Put(on, Lang.T(may ? "settings.on" : "settings.off"));
                text.color = may ? Color.white : Muted; Put(text, item.Name + (Changed(id) ? " *" : ""));
            });
        }

        // 0 upgrades, 1 books, 2 perks: those the public rules offer any ship, by name.
        internal static List<ModuleTemplate> ItemsOf(int kind)
        {
            var ids = new HashSet<int>();
            foreach (OfficialLoadouts.Ship ship in OfficialLoadouts.Sets.SelectMany(set => set.Ships))
                ids.UnionWith(kind == 2 ? ship.Perks : (kind == 0 ? ship.Modules : ship.Books).SelectMany(each => each));
            if (ItemTemplateDB.Instance == null) return new List<ModuleTemplate>();
            return ids.Select(id => ItemTemplateDB.Instance.GetItemTemplate(id) as ModuleTemplate).Where(item => item != null && item.Modifiers != null && item.Modifiers.Length > 0)
                      .OrderBy(item => item.Name, StringComparer.CurrentCulture).ToList();
        }

        // Each effect of an item, by the ruleset's name for it, and its words.
        internal static List<KeyValuePair<string, string>> EffectsOf(ModuleTemplate item)
        {
            var effects = new List<KeyValuePair<string, string>>();
            foreach (ModuleTemplate.ModuleAttributeModifier modifier in item.Modifiers)
            {
                if (modifier == null || modifier.MappingIds == null) continue;
                foreach (StringEnum effect in modifier.MappingIds)
                {
                    if (effect == null || string.IsNullOrEmpty(effect.Value) || effects.Exists(each => each.Key == effect.Value)) continue;
                    var alone = (ModuleTemplate.ModuleAttributeModifier)modifier.Clone(); alone.MappingIds = new[] { effect };
                    string text = BrowserRules.OneLineEffects(ItemToTooltipConverters.ModuleConverter.GetModuleAttributeModifiersInformation(new[] { alone }));
                    effects.Add(new KeyValuePair<string, string>(effect.Value, text.Length > 0 ? text : effect.Value));
                }
            }
            return effects;
        }

        private string[] ItemPath(params string[] rest)
        {
            return (localSet.Length == 0 ? new[] { LocalRules.Items } : new[] { LocalRules.Sets, localSet, LocalRules.Items }).Concat(rest).ToArray();
        }

        // Its strength, that is: whether it is offered shows by itself.
        private bool Changed(long id)
        {
            JObject own = LocalRules.At(Local.Rules, ItemPath(id.ToString())) as JObject;
            return own != null && own.Properties().Any(each => each.Name != LocalRules.Offered);
        }

        private void Factor(string effect, string text)
        {
            RectTransform row = Row(localInto, text, 30); row.GetComponent<HorizontalLayoutGroup>().spacing = 8;
            Text label = Label(row, text, 14, Muted, 0); Flexible(label.transform, 1); Small(label);
            Number(row, new LocalRules.Option { Kind = LocalRules.Kind.Number, High = LocalRules.MostFactor }, text, "1", ItemPath(localItem.ToString(), effect), false);
        }

        // -- one setting --------------------------------------------------------------

        private void Setting(LocalRules.Option option, string set)
        {
            string text = Lang.T(option.Label), own = LocalRules.Own(option, set, localBasis, localDraft);
            string[] path = LocalRules.Path(option, set);
            RectTransform row = LocalLine(text);
            string now = LocalRules.Show(LocalRules.At(Local.Rules, path));
            if (option.Kind != LocalRules.Kind.Switch && option.Kind != LocalRules.Kind.Pick) { Number(row, option, text, own, path, true); return; }
            string[] values = option.Values ?? new[] { "true", "false" }, texts = option.Texts ?? new[] { "settings.on", "settings.off" };
            for (int i = 0; i < values.Length; i++)
            {
                string value = values[i];
                LocalPick(row, Lang.T(texts[i]), delegate { string held = LocalRules.Show(LocalRules.At(Local.Rules, path)); return (held.Length > 0 ? held : own) == value; }, delegate
                {
                    JToken read;
                    if (value == own) read = null; else LocalRules.Read(option, value, out read);
                    LocalRules.Put(Local.Rules, read, path);
                }, 0);
            }
        }

        // A box to type in: empty is the value in grey.
        private void Number(RectTransform row, LocalRules.Option option, string text, string own, string[] path, bool range)
        {
            bool words = option.Kind == LocalRules.Kind.Text;
            InputField field = Field(row, own.Length > 0 || option.Blank == null ? own : Lang.T(option.Blank), words ? (int)option.High : 8, false, null); localControls.Add(field);
            if (words) Flexible(field.transform, 1);
            else
            {
                UiKit.Width(field.transform, !range ? 64 : option.Blank != null ? 140 : 110);
                Text limits = range ? Label(row, Lang.T("local.range", Plain(option.Low), Plain(option.High)), 13, Muted, 0) : null;
                if (range) { Flexible(limits.transform, 1); Small(limits); }
            }
            field.text = LocalRules.Show(LocalRules.At(Local.Rules, path));
            field.onEndEdit.AddListener(delegate(string typed)
            {
                JToken value = null;
                if (typed.Trim().Length > 0 && !LocalRules.Read(option, typed, out value))
                {
                    if (words) { localWrong = Lang.T("local.wrong_networks"); ShowLocal(); } else Wrong(text, Plain(option.Low), Plain(option.High));
                    field.text = LocalRules.Show(LocalRules.At(Local.Rules, path));
                    return;
                }
                string shown = LocalRules.Show(value);
                if (shown.Length == 0 || shown == own) value = null;
                if (value != null && !range && LocalRules.At(Local.Rules, path) == null && LocalRules.Factors(Local.Rules) >= LocalRules.MostFactors)
                {
                    localWrong = Lang.T("local.too_many", LocalRules.MostFactors); ShowLocal(); field.text = "";
                    return;
                }
                LocalRules.Put(Local.Rules, value, path);
                field.text = LocalRules.Show(value); localWrong = null;
                ShowLocal();
            });
        }

        private static string Plain(double number) { return LocalRules.Show(number); }
        private void Wrong(string text, string low, string high) { localWrong = Lang.T("local.wrong", text, low, high); ShowLocal(); }

        private RectTransform LocalLine(string text)
        {
            RectTransform row = Row(localInto, text, 34); row.GetComponent<HorizontalLayoutGroup>().spacing = 10;
            Text label = Label(row, text, 15, Muted, 0); UiKit.Width(label.transform, 290); Small(label);
            return row;
        }

        private void Drop(RectTransform row, List<string> texts, int now, Action<int> choose)
        {
            Dropdown list = Choice(row, "List", "", delegate(int chosen) { choose(chosen); });
            Flexible(list.transform, 1); localControls.Add(list);
            Fill(list, texts, now);
        }

        private void LocalPick(Transform row, string text, Func<bool> chosen, Action choose, float width = 170)
        {
            Button button = ButtonAt(row, text, delegate { localWrong = null; choose(); ShowLocal(); }, PromptColour, 0); Small(button.GetComponentInChildren<Text>());
            if (width > 0) UiKit.Width(button.transform, width); else Flexible(button.transform, 1);
            Image image = button.GetComponent<Image>(); localControls.Add(button);
            localMarks.Add(delegate { image.color = chosen() ? Blue : PromptColour; });
        }

        // Set after each change to the settings, until the driver has looked at them (CheckTick).
        internal bool LocalTouched = true;

        private void ShowLocal() { LocalTouched = true; MarkLocal(); }

        // The page as the settings and the server are now; also each time the browser refreshes.
        private void MarkLocal()
        {
            FillLocal();
            LocalModel now = model.Local;
            bool up = now.Running || now.Starting, any = LocalGame.Chosen(LocalArenas(), Local.Map, Local.Set).Count > 0;
            foreach (Action mark in localMarks) mark();
            // A started server keeps its settings: they are changed after Stop.
            foreach (Selectable control in localControls) if (control.interactable == up) control.interactable = !up;
            int changes = LocalRules.Count(Local.Rules);
            On(localStop.transform, up); On(localCopy.transform, now.Running && now.Address != null); On(localReset.transform, !up && changes > 0); On(localTake.transform, !up); On(localShare.transform, now.Installed);
            Caption(localPlay, Lang.T(now.Starting ? "local.starting" : now.Running ? "browser.join" : "local.play"));
            // Settings the server itself refuses are not started.
            string refused = !up && now.Outcome != null ? now.Outcome.Wrong : null, repeats = up ? "" : Repeats();
            localPlay.interactable = now.Installed && any && !now.Starting && !model.Busy && refused == null;
            localStatus.color = localWrong != null && localWrong != localTold || localWrong == null && now.Error != null || !now.Installed || !any || refused != null || localWrong == null && repeats.Length > 0 ? Warning : Color.white;
            Put(localStatus, !now.Installed ? Lang.T("local.not_installed") : localWrong ?? (now.Error != null ? RichText.Plain(now.Error, 300)
                : now.Starting ? Lang.T("local.starting_hint")
                : now.Running ? now.Address != null ? Lang.T("local.running_lan", now.Address) : Lang.T("local.running") + " " + Lang.T("local.no_network")
                : !any ? Lang.T("local.no_map") : refused != null ? Lang.T("local.refused", RichText.Plain(refused, 300))
                : repeats.Length > 0 ? repeats : changes > 0 ? Lang.T("local.changed", changes) : ""));
        }

        private static void On(Transform part, bool shown) { if (part.gameObject.activeSelf != shown) part.gameObject.SetActive(shown); }
        private static void Put(Text label, string text) { if (label.text != text) label.text = text; }
    }
}
