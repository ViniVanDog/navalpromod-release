using System;
using System.Collections.Generic;
using UnityEngine;
using UnityEngine.UI;
using static Promod.Client.UiKit;

namespace Promod.Client
{
    // A ship with what is fitted on it, under whatever names it (a drop-down):
    // the game's picture of it, its numbers
    // (ShipNumbers) and the effects without a number. Preview shows what
    // another fitting would change, before it is chosen. Our own in place of
    // the port's ship screen, in the Captain tab and in the lobby.
    internal sealed class PromodShipCard
    {
        private const int TextSize = 13;
        private const float RowHeight = 18, HeadHeight = 20, Gap = 18;
        private static readonly Color Good = new Color(.45f, .85f, .5f), Bad = new Color(.95f, .5f, .35f), Plain = new Color(.75f, .85f, .95f);

        private sealed class Line
        {
            internal GameObject Host;
            internal Text Name, Value, Change;
        }

        private readonly Image picture;
        private readonly Text summary, effectsHead;
        private readonly Dictionary<string, Line> lines = new Dictionary<string, Line>();
        private readonly List<Line> effects = new List<Line>();
        private readonly RectTransform effectsList;
        private ShipNumbers now;

        internal PromodShipCard(RectTransform host)
        {
            VBox(host, 4, 10);
            summary = Label(host, "", 14, Muted, 20); summary.alignment = TextAnchor.MiddleCenter;
            RectTransform frame = Node(host, "Picture"); Flexible(frame, 1, true);
            picture = frame.gameObject.AddComponent<Image>(); picture.preserveAspect = true; picture.raycastTarget = false;

            RectTransform columns = Row(host, "Numbers", HeadHeight + 6 * RowHeight + 4); columns.GetComponent<HorizontalLayoutGroup>().spacing = Gap;
            RectTransform sailing = Column(columns, Lang.T("fitting.sailing"));
            foreach (string key in new[] { "Speed", "TurnRate", "TurnInertia", "PeakYard", "Crew", "MinCrew" }) lines["s/" + key] = NewLine(sailing, key);
            RectTransform points = Column(columns, Lang.T("fitting.hit_points"));
            foreach (string key in new[] { "Sides", "Bow", "Stern", "Hull", "Sails", "TotalMasts" }) lines["h/" + key] = NewLine(points, key);

            Label(host, Lang.T("fitting.armour_thickness"), TextSize, Gold, HeadHeight);
            RectTransform thick = Row(host, "Thickness", RowHeight); thick.GetComponent<HorizontalLayoutGroup>().spacing = Gap;
            foreach (string key in new[] { "Sides", "Bow", "Stern" })
            {
                Line line = lines["t/" + key] = NewLine(thick, key); Flexible(line.Host.transform, 1);
                UiKit.Width(line.Value.transform, 32); UiKit.Width(line.Change.transform, 50);
            }

            effectsHead = Label(host, "", TextSize, Gold, HeadHeight);
            effectsList = Node(host, "Effects"); UiKit.Height(effectsList, 4 * RowHeight * PromodPanelView.TextScale);
            Flexible(effectsList, 1);   // or its cells, sized for a wider card, would keep the card wide
            GridLayoutGroup grid = effectsList.gameObject.AddComponent<GridLayoutGroup>();
            grid.constraint = GridLayoutGroup.Constraint.FixedColumnCount; grid.constraintCount = 2; grid.spacing = new Vector2(Gap, 0);
            effectsList.gameObject.AddComponent<HalfWidthCells>().Height = RowHeight * PromodPanelView.TextScale;
        }

        // Two equal columns, whatever the card's width.
        private sealed class HalfWidthCells : MonoBehaviour
        {
            internal float Height;
            private void OnRectTransformDimensionsChange()
            {
                GridLayoutGroup grid = GetComponent<GridLayoutGroup>();
                float width = (((RectTransform)transform).rect.width - Gap) / 2;
                if (grid != null && width > 0) grid.cellSize = new Vector2(width, Height);
            }
        }

        private static RectTransform Column(Transform parent, string heading)
        {
            RectTransform column = Node(parent, heading); Flexible(column, 1); VBox(column, 0, 0);
            Label(column, heading, TextSize, Gold, HeadHeight);
            return column;
        }

        private static Line NewLine(Transform parent, string name)
        {
            RectTransform row = Row(parent, name, RowHeight); row.GetComponent<HorizontalLayoutGroup>().spacing = 6;
            Line line = new Line { Host = row.gameObject, Name = Label(row, "", TextSize, Muted, 0), Value = Label(row, "", TextSize, Color.white, 0),
                                   Change = Label(row, "", TextSize, Plain, 0) };
            Flexible(line.Name.transform, 1);
            line.Value.alignment = TextAnchor.MiddleRight; UiKit.Width(line.Value.transform, 56);
            UiKit.Width(line.Change.transform, 72);
            // A preview rewrites these two on every line: at one size, not searched for (best fit lays a text out
            // several times), and never cut, as a number could be at the narrow end.
            foreach (Text number in new[] { line.Value, line.Change })
            {
                number.resizeTextForBestFit = false; number.horizontalOverflow = HorizontalWrapMode.Overflow;
            }
            return line;
        }

        // numbers: null when the game could not give them.
        internal void Show(ShipTemplate ship, ShipNumbers numbers)
        {
            now = numbers;
            picture.sprite = ship != null ? ship.LargeImage : null; picture.enabled = picture.sprite != null;
            summary.text = numbers == null ? "" : "BR " + numbers.BattleRating + "  ·  " + Lang.T("fitting.gun_count", numbers.Guns) + "  ·  "
                + (numbers.Decks == 1 ? Lang.T("fitting.deck_count", numbers.Decks) : Lang.T("fitting.decks_count", numbers.Decks));
            foreach (Line line in lines.Values) line.Host.SetActive(numbers != null);
            Preview(null);
        }

        // next: the numbers with another fitting; null: back to what is fitted.
        internal void Preview(ShipNumbers next)
        {
            if (now == null) { effectsHead.text = ""; foreach (Line line in effects) line.Host.SetActive(false); return; }
            Group("s/", now.Sailing, next == null ? null : next.Sailing);
            Group("h/", now.HitPoints, next == null ? null : next.HitPoints);
            Group("t/", now.Thickness, next == null ? null : next.Thickness);
            Effects(next);
        }

        private void Group(string prefix, List<ShipNumbers.Number> before, List<ShipNumbers.Number> after)
        {
            for (int i = 0; i < before.Count; i++)
            {
                ShipNumbers.Number number = before[i];
                Line line = lines[prefix + number.Key];
                line.Name.text = number.Label == "Peak Yard Power Turn" ? "Yard Power Turn" : number.Label;   // the game's English name is cut short
                line.Value.text = number.Text;
                if (after == null) Write(line.Change, BrowserRules.BonusText(number.Bonus, number.Fine), number.Bonus, number.Key);
                else Write(line.Change, after[i].Text == number.Text ? "" : "→ " + after[i].Text, after[i].Value - number.Value, number.Key);
            }
        }

        // What is there now, and in a preview also what would come or go.
        private void Effects(ShipNumbers next)
        {
            int used = 0;
            foreach (BrowserRules.EffectChange change in BrowserRules.Compare(Amounts(now), next == null ? null : Amounts(next)))
            {
                ShipNumbers.Effect was = now.Effects.Find(e => e.Key == change.Key), will = next == null ? null : next.Effects.Find(e => e.Key == change.Key);
                if (used == effects.Count) effects.Add(NewLine(effectsList, "Effect"));
                Line line = effects[used++];
                line.Host.SetActive(true);
                line.Name.text = (was ?? will).Label; line.Value.text = was != null ? was.Text : "–";
                if (next == null) { line.Change.text = ""; Paint(line.Value, was.Amount, was.Attribute); continue; }
                line.Value.color = Color.white;
                Write(line.Change, change.Changed ? "→ " + (will != null ? will.Text : "–") : "", change.Difference, (was ?? will).Attribute);
            }
            for (int i = used; i < effects.Count; i++) effects[i].Host.SetActive(false);
            effectsHead.text = used > 0 ? Lang.T("fitting.other_effects") : "";   // its place stays: a preview must not move the rest
        }

        private static List<KeyValuePair<string, float>> Amounts(ShipNumbers numbers)
        {
            return numbers.Effects.ConvertAll(e => new KeyValuePair<string, float>(e.Key, e.Amount));
        }

        private static void Write(Text text, string value, float difference, string attribute) { text.text = value; Paint(text, difference, attribute); }
        private static void Paint(Text text, float difference, string attribute)
        {
            int better = BrowserRules.Better(attribute) * Math.Sign(difference);
            text.color = better > 0 ? Good : better < 0 ? Bad : Plain;
        }
    }
}
