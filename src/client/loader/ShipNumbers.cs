using System;
using System.Collections.Generic;
using Assets.Scripts.Common.Data.Model.Realm;
using Naval.Protocol;
using UnityEngine;

namespace Promod.Client
{
    // A ship's numbers with the wood, modules, books and perks on it, as plain
    // values: the game's own calculation (InventoryCurrentShip), read the way
    // BaseShipInfoUUI.BuildShipInfo reads it for the port's ship screen, which
    // writes them straight into its own labels. Unlike that screen, the
    // officer's perks count.
    internal sealed class ShipNumbers
    {
        internal sealed class Number
        {
            public string Key, Label;     // Key: BrowserRules.Better knows which way is good
            public float Value, Bonus;    // with everything fitted; of which the fitting's
            public bool Fine;             // two decimals, else whole
            public string Text { get { return BrowserRules.NumberText(Value, Fine); } }
        }

        // An effect with no number of its own above ("Reload time -5%").
        internal sealed class Effect
        {
            public string Key, Attribute, Label, Text;
            public float Amount;          // for comparing two fittings
        }

        internal int BattleRating, Guns, Decks;
        internal readonly List<Number> Sailing = new List<Number>(), HitPoints = new List<Number>(), Thickness = new List<Number>();
        internal readonly List<Effect> Effects = new List<Effect>();

        internal IEnumerable<Number> All
        {
            get
            {
                foreach (List<Number> group in new[] { Sailing, HitPoints, Thickness })
                    foreach (Number number in group) yield return number;
            }
        }

        // wood: null for a bare hull. Null when the game's data can't say (logged once per cause by the caller).
        internal static ShipNumbers Of(ShipTemplate template, IList<int> modules, IList<int> books, IList<int> perks, OfficialLoadouts.Wood wood)
        {
            // Id -1: not the player's own ship (PlayerInformation.CurrentShipItemId
            // is 0 before a world login), which would bring in its hold's weight.
            Items.Ship ship = new Items.Ship
            {
                Id = -1, TemplateId = template.Id, Stack = 1, Items = new long[template.TotalItemSlots()],
                PersistentSlots = modules.Count, PersistentModuleSlots = books.Count,
            };
            ship.Status.SetToFull();
            if (wood != null && template.HiddenModulesCount >= 2)
            {
                ship.Items[template.getFirstHiddenModuleSlot()] = wood.Frame;
                ship.Items[template.getFirstHiddenModuleSlot() + 1] = wood.Planking;
            }
            for (int i = 0; i < modules.Count; i++) ship.Items[template.getFirstPersistentModuleSlot() + i] = modules[i];
            for (int i = 0; i < books.Count && i < template.UpgradeModulesCount; i++) ship.Items[template.getFirstUpgradeModuleSlot() + i] = books[i];
            OfficersData officers = new OfficersData();
            OfficerData officer = new OfficerData { bIsFirst = true };
            foreach (int perk in perks) if (perk != 0) officer.PerksItemTemplates.Add(perk);
            officers.Officers.Add(officer);

            ShipInstance fitted = InventoryCurrentShip.CreateShipInstanceFromShip(ship, template, officers, true);
            fitted.RecalculateAttributes(true);
            ShipInstance bare = InventoryCurrentShip.CreateBaseShipInstanceFromShip(ship, template, officers);
            bare.RecalculateAttributes(true);

            ShipNumbers numbers = new ShipNumbers { BattleRating = (int)template.BattleRating, Guns = template.GetTotalGuns(), Decks = template.Decks };

            float bareSpeed = Value(bare, AttributeId.SHIP_MAX_SPEED) * Convertions.KnotsToUIKnots;
            float speed = InventoryCurrentShip.GetShipSpeed(fitted, template, 0, ship.Id), limit;
            fitted.TryGetAttributeLimit(AttributeId.SHIP_MAX_SPEED_LIMITER, out limit);
            limit *= Convertions.KnotsToUIKnots;
            if (limit != 0) speed = Mathf.Clamp(speed, 0, limit);
            numbers.Sailing.Add(Stat("Speed", speed, speed - bareSpeed, true));
            float turn = Value(fitted, AttributeId.SHIP_TURNING_SPEED);
            numbers.Sailing.Add(Stat("TurnRate", turn, turn - Value(bare, AttributeId.SHIP_TURNING_SPEED), true));
            float inertia = Value(fitted, AttributeId.SHIP_TURNING_ACCELERATION_TIME);
            numbers.Sailing.Add(Stat("TurnInertia", inertia, inertia - Value(bare, AttributeId.SHIP_TURNING_ACCELERATION_TIME), true));
            float yard = template.YardPowerTurnRate;
            ShipInstance.ShipAttributeModifier yards = fitted.GetShipSlotAttributeModifierData(SlotId.NONE, AttributeId.SHIP_TURNING_SPEED_RHEAS);
            if (yards != null) yard = fitted.ApplyAttributeModifier(yard, yards);
            numbers.Sailing.Add(Stat("PeakYard", yard, yard - template.YardPowerTurnRate, true));
            ModuleInstance crew = fitted.GetModuleInSlot(SlotId.CREW);
            numbers.Sailing.Add(Stat("Crew", (int)((double)crew.BaseHp + .5), (int)((double)crew.CurrentHp * ship.Status.Crew + .5) - ship.GetCrew(), false));
            numbers.Sailing.Add(Stat("MinCrew", template.MinCrewRequired, 0, false));

            Items.Ship.HealthStatus health = template.HealthInfo;
            numbers.HitPoints.Add(Hp("Sides", Mathf.Max(Hp(fitted, SlotId.ARMOR_LEFT), Hp(fitted, SlotId.ARMOR_RIGHT)), (float)health.LeftArmor));
            numbers.HitPoints.Add(Hp("Bow", Hp(fitted, SlotId.ARMOR_FRONT), (float)health.FrontArmor));
            numbers.HitPoints.Add(Hp("Stern", Hp(fitted, SlotId.ARMOR_BACK), (float)health.BackArmor));
            numbers.HitPoints.Add(Hp("Hull", Hp(fitted, SlotId.INTERNAL_STRUCTURE), (float)health.InternalStructure));
            numbers.HitPoints.Add(Hp("Sails", Hp(fitted, SlotId.SAIL), (float)health.Sails));
            float masts = Masts(fitted);
            numbers.HitPoints.Add(Stat("TotalMasts", (int)masts, Mathf.Round(masts - Masts(bare)), false));

            numbers.Thickness.Add(Thick("Sides", Value(fitted, SlotId.ARMOR_LEFT, AttributeId.ARMOR_THICKNESS), health.LeftThickness));
            numbers.Thickness.Add(Thick("Bow", Value(fitted, SlotId.ARMOR_FRONT, AttributeId.ARMOR_THICKNESS), health.FrontThickness));
            numbers.Thickness.Add(Thick("Stern", Value(fitted, SlotId.ARMOR_BACK, AttributeId.ARMOR_THICKNESS), health.BackThickness));

            foreach (DesignDB.ShipSlotAttributeModifierInfo shown in DesignDB.Instance.ShipsAttributeModifiersToShow)
            {
                ShipInstance.ShipAttributeModifier change = fitted.GetShipSlotAttributeModifierData(shown.Slot, shown.Attribute);
                if (change == null) continue;
                string key = shown.Slot != SlotId.NONE ? shown.Slot + "/" + shown.Attribute : shown.Attribute.ToString();
                bool absolute = Math.Abs(change.AbsoluteModifier) > 1E-05f;
                numbers.Effects.Add(new Effect
                {
                    Key = key, Attribute = shown.Attribute.ToString(), Label = LocalizationHelper.GetTranslation("Attribute/ShipTooltip/" + key),
                    Amount = absolute ? change.AbsoluteModifier : change.RelativeModifier,
                    Text = BrowserRules.EffectText(change.AbsoluteModifier, change.RelativeModifier),
                });
            }
            return numbers;
        }

        private static Number Stat(string key, float value, float bonus, bool fine)
        {
            return new Number { Key = key, Label = LocalizationHelper.GetTranslation("OW/ShipTooltip/Stat/" + key), Value = value,
                                Bonus = Mathf.Abs(bonus) >= .01f ? bonus : 0, Fine = fine };
        }
        private static Number Hp(string key, float hp, float bare) { return Stat(key, (int)hp, Mathf.Round((int)hp - bare), false); }
        private static Number Thick(string key, float thickness, float bare) { return Stat(key, Mathf.Round(thickness), Mathf.Round(thickness - bare), false); }
        private static float Hp(ShipInstance ship, SlotId slot) { return ship.GetModuleInSlot(slot).CurrentHp; }
        private static float Value(ShipInstance ship, AttributeId attribute) { float value; ship.TryGetAttributeValue(attribute, out value); return value; }
        private static float Value(ShipInstance ship, SlotId slot, AttributeId attribute) { float value; ship.TryGetAttributeValue(slot, attribute, out value); return value; }
        private static float Masts(ShipInstance ship)
        {
            return Value(ship, SlotId.MAST, AttributeId.MAST_TOP_SECTION_HP) + Value(ship, SlotId.MAST, AttributeId.MAST_MIDDLE_SECTION_HP)
                   + Value(ship, SlotId.MAST, AttributeId.MAST_BOTTOM_SECTION_HP);
        }
    }
}
