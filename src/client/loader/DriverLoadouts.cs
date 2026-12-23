using System.Collections.Generic;
using UnityEngine;

namespace Promod.Client
{
    // The loadouts, in the Captain tab: each ship's wood, guns, modules, books
    // and officer perks, chosen at leisure before joining any server, as in the old games'
    // captain screens. Drawn by PromodLoadoutView; this side holds the data.
    //
    // A ship has one loadout, whichever battle set it sails in: the choices
    // differ by a module or two between sets, and the server leaves off what
    // its set does not allow. What is offered is the Promod set
    // (OfficialLoadouts, made from the rules). Every server has the same items
    // (a ruleset changes values, never items); one with other rules leaves
    // off what they forbid, and says so in its lobby.
    internal sealed partial class Driver
    {
        private string loadoutSet = Profile.OfficialSets[0];
        private readonly Dictionary<string, int> loadoutShip = new Dictionary<string, int>();   // by battle set, the one last looked at

        private static string SetName(string set)
        {
            if (set == "line") return Lang.T("common.line");
            if (set == "frigates") return Lang.T("common.frigates");
            if (set == "coastal") return Lang.T("common.coastal");
            OfficialLoadouts.Set official = OfficialLoadouts.Find(set);
            return official != null ? official.Label : set;
        }

        // Null without the game's items or the embedded set.
        private PromodLoadoutView.Model LoadoutModel()
        {
            OfficialLoadouts.Set official = OfficialLoadouts.Find(loadoutSet);
            if (official == null || ItemTemplateDB.Instance == null || DesignDB.Instance == null) return null;
            int last;
            int shown = BrowserRules.ShipOf(official.Ships, loadoutShip.TryGetValue(loadoutSet, out last) ? last : 0);
            OfficialLoadouts.Ship ship = official.Ships.Find(s => s.Id == shown);
            if (ship == null) return null;
            PromodLoadoutView.Model model = new PromodLoadoutView.Model { Set = loadoutSet, PerkLevel = official.PerkLevel, Ships = official.Ships, Ship = ship, Wood = profile.Wood(ship.Preset),
                                                                               Battery = OfficialLoadouts.BatteryOf(ship, profile.Fitted(ship.Preset, "cannons")) };
            foreach (string set in Profile.OfficialSets) model.Sets.Add(new KeyValuePair<string, string>(set, SetName(set)));
            foreach (string kind in PromodLoadoutView.Kinds) model.Held[kind] = OfficialLoadouts.StillOffered(ship.Preset, kind, profile.Fitted(ship.Preset, kind));
            return model;
        }

        private void FitLoadoutWood(string preset, string key)
        {
            profile.FitWood(preset, key);
            profile.SaveSoon(Time.unscaledTime);   // written once a moment later (Update), not on every click
        }

        private void FitLoadout(string preset, string kind, List<int> ids)
        {
            profile.Fit(preset, kind, ids);
            profile.SaveSoon(Time.unscaledTime);
        }
    }
}
