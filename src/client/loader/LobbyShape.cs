using System;
using System.Collections.Generic;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // The kind each part of a lobby's answer must be, checked once as it
    // arrives (after LobbyState's size cuts). The screens read the answer every
    // frame and take a number for a number and a list for a list, so one word
    // in the wrong place from a broken or hostile server would stop them, and a
    // count of two billion would fill the memory. A part that is not what it
    // must be is dropped, which reads as "the server didn't say"; the lists the
    // screens walk without asking are put there empty. A real server's answer
    // passes unchanged. What the client reads and is not named here fails
    // client/tests (ShapeTests).
    internal static class LobbyShape
    {
        // The value kept (the one given, or what takes its place); null: dropped.
        internal delegate JToken Rule(JToken given);

        internal sealed class Field
        {
            public Rule Rule;
            public Func<JToken> Missing;   // null: may be left out
        }

        internal sealed class Shape
        {
            public readonly Dictionary<string, Field> Fields = new Dictionary<string, Field>();
            public Action<JObject> Then;   // what holds between the fields

            public Shape May(Rule rule, params string[] names)
            {
                foreach (string name in names) Fields[name] = new Field { Rule = rule };
                return this;
            }

            public Shape Must(Rule rule, Func<JToken> missing, params string[] names)
            {
                foreach (string name in names) Fields[name] = new Field { Rule = rule, Missing = missing };
                return this;
            }

            // Unknown fields stay: nothing reads them.
            public JToken Fit(JToken given)
            {
                JObject obj = given as JObject;
                if (obj == null) return null;
                foreach (KeyValuePair<string, Field> each in Fields)
                {
                    JToken now = obj[each.Key], kept = now == null ? null : each.Value.Rule(now);
                    if (kept == null && each.Value.Missing != null) kept = each.Value.Missing();
                    if (ReferenceEquals(kept, now)) continue;
                    if (kept == null) obj.Remove(each.Key);
                    else obj[each.Key] = kept;
                }
                if (Then != null) Then(obj);
                return obj;
            }
        }

        public const int MaxShips = 64;     // of a ship's slots, of its perks
        public const int MaxCount = 1000;   // of captains, votes, rounds of bans, kills
        public const double MaxNumber = 1e9;
        public const long MaxTotal = 1000000000000000;   // a career's points
        private const int Teams = LobbyState.MaxTeams, MaxVote = 16;

        // -- the kinds -----------------------------------------------------------

        private static JToken Text(JToken given)
        {
            return given.Type == JTokenType.String || given.Type == JTokenType.Null ? given : null;
        }

        private static JToken Name(JToken given)
        {
            return given.Type == JTokenType.String && ((string)given).Length > 0 ? given : null;
        }

        private static JToken Flag(JToken given) { return given.Type == JTokenType.Boolean ? given : null; }

        private static JToken Number(JToken given)
        {
            JValue value = given as JValue;
            double number;
            if (value == null) return null;
            if (Limits.IsWhole(given)) number = (long)given;
            else if (value.Value is double) number = (double)value.Value;
            else return null;   // too long for either, or no number
            return number >= -MaxNumber && number <= MaxNumber ? given : null;   // false for NaN
        }

        private static Rule Whole(long least, long most)
        {
            return delegate(JToken given)
            {
                return Limits.IsWhole(given) && (long)given >= least && (long)given <= most ? given : null;
            };
        }

        // null says something of its own there: no seat, no turn.
        private static Rule OrNull(Rule rule)
        {
            return delegate(JToken given) { return given.Type == JTokenType.Null ? given : rule(given); };
        }

        // An item that does not fit goes, or gives its place to "instead"
        // (a list read by place, beside another).
        private static Rule List(Rule rule, int most, Func<JToken> instead = null)
        {
            return delegate(JToken given)
            {
                JArray list = given as JArray;
                if (list == null) return null;
                while (list.Count > most) list.RemoveAt(list.Count - 1);
                for (int i = list.Count - 1; i >= 0; i--)
                {
                    JToken now = list[i], kept = rule(now) ?? (instead != null ? instead() : null);
                    if (kept == null) list.RemoveAt(i);
                    else if (!ReferenceEquals(kept, now)) list[i] = kept;
                }
                return list;
            };
        }

        // An object whose names are the server's own (hulls, items).
        private static Rule ByName(Rule rule)
        {
            return delegate(JToken given)
            {
                JObject obj = given as JObject;
                if (obj == null) return null;
                foreach (JProperty each in new List<JProperty>(obj.Properties()))
                {
                    JToken now = each.Value, kept = rule(now);
                    if (kept == null) each.Remove();
                    else if (!ReferenceEquals(kept, now)) each.Value = kept;
                }
                return obj;
            };
        }

        // Exactly one for each team, whatever came.
        private static Rule TeamsOf(Shape team)
        {
            return delegate(JToken given)
            {
                JArray list = given as JArray ?? new JArray();
                while (list.Count > Teams) list.RemoveAt(list.Count - 1);
                for (int i = 0; i < Teams; i++)
                {
                    if (i == list.Count) list.Add(new JObject());
                    JToken now = list[i], kept = team.Fit(now) ?? team.Fit(new JObject());
                    if (!ReferenceEquals(kept, now)) list[i] = kept;
                }
                return list;
            };
        }

        private static JToken EmptyList() { return new JArray(); }
        private static JToken Nothing() { return new JValue((object)null); }
        private static Func<JToken> Empty(Shape shape) { return delegate { return shape.Fit(new JObject()); }; }

        // -- the lobby state -----------------------------------------------------

        private static readonly Rule Count = Whole(0, MaxCount), Total = Whole(0, MaxTotal), Team = Whole(0, Teams - 1),
            Slot = Whole(0, 255), Rate = Whole(0, 20), Id = Whole(0, int.MaxValue), Names = List(Name, LobbyState.MaxList);

        private static readonly Shape Stats = new Shape()
            .May(Total, "rounds", "wins", "losses", "draws", "kills", "shipsLost").May(Number, "hullDamage");

        private static readonly Shape Reward = new Shape().May(Text, "generation").May(Count, "rankBefore", "rankAfter").May(Total, "xp");

        private static readonly Shape Career = new Shape()
            .May(Text, "id", "name", "title").May(Total, "xp", "nextRankXP", "xpToNext").May(Flag, "maxRank").May(Number, "progress")
            .Must(Stats.Fit, Empty(Stats), "stats").May(OrNull(Reward.Fit), "lastReward");

        private static readonly Shape Side = new Shape()
            .May(Team, "team").May(Count, "seated", "alive", "humans").May(Number, "br", "maxBR", "minBR").May(Flag, "canSeat")
            .May(List(Text, LobbyState.MaxSlots, Nothing), "captains");

        private static readonly Shape Row = new Shape()
            .May(Slot, "slot").May(Team, "team").May(Flag, "alive", "bot").May(Text, "name", "preset", "wood", "controller", "commander")
            .May(Number, "br").May(Career.Fit, "career");

        private static readonly Shape Choice = new Shape().May(Text, "name").May(Name, "preset").May(Rate, "rate").May(Number, "br").May(Id, "templateId");

        private static readonly Shape DraftSide = new Shape
        {
            // Read by place beside the picks.
            Then = delegate(JObject side)
            {
                JArray picks = (JArray)side["picks"], ai = (JArray)side["pickByAi"];
                while (ai.Count < picks.Count) ai.Add(new JValue(false));
            },
        }
            .Must(List(Name, LobbyState.MaxSlots), EmptyList, "picks").Must(List(Flag, LobbyState.MaxSlots, delegate { return new JValue(false); }), EmptyList, "pickByAi")
            .May(List(Text, LobbyState.MaxSlots, Nothing), "captains", "pickWoods").May(ByName(Text), "claims", "woods")
            .May(List(Name, LobbyState.MaxSlots), "pickers").May(Text, "claimant", "picker", "banner", "nomination")
            .May(Flag, "nominated", "banByAi").May(Number, "br", "remaining");

        private static readonly Shape Draft = new Shape()
            .May(Text, "phase", "pickMode", "ownClaim").May(OrNull(Team), "turn").May(Count, "banRound", "banRounds", "copiesPerShip")
            .May(OrNull(Count), "picksBefore").May(OrNull(Number), "pickWait").May(Number, "secondsLeft")
            .May(Flag, "youBan", "youPick", "youClaim", "choosing", "ready", "hiddenBans")
            .Must(Names, EmptyList, "bans").May(Names, "legalPicks", "banOptions").Must(TeamsOf(DraftSide), delegate { return TeamsOf(DraftSide)(new JArray()); }, "teams");

        private static readonly Shape Ready = new Shape().May(Count, "count", "needed").May(Flag, "ready", "teamsFull");
        private static readonly Shape Concede = new Shape().May(Count, "votes", "needed").May(Flag, "available", "yours");

        private static readonly Shape Card = new Shape()
            .May(Text, "set", "map", "name", "setLabel", "why").May(Count, "votes").May(Flag, "yours").May(List(Rate, 20), "rates");

        private static readonly Shape Vote = new Shape()
            .May(Name, "on").May(Flag, "canVote").May(Count, "voted", "voters").Must(List(Card.Fit, MaxVote), EmptyList, "choices");

        private static readonly Shape ResultSide = new Shape().May(Number, "hullDamage").May(Count, "lost", "kills");

        private static readonly Shape ResultRow = new Shape()
            .May(Team, "team").May(Text, "name", "ship", "wood", "status").May(Number, "hullDamage", "damageTaken", "crewKilled", "aimGap")
            .May(Count, "kills", "assists").May(Id, "xp", "aimShots");

        private static readonly Shape Result = new Shape()
            .May(Text, "generation", "outcome").May(Whole(-1, Teams - 1), "winner").May(Number, "seconds")
            .Must(TeamsOf(ResultSide), delegate { return TeamsOf(ResultSide)(new JArray()); }, "teams").Must(List(ResultRow.Fit, LobbyState.MaxSlots), EmptyList, "rows");

        // The rest of a hand-off is BadTicket's.
        private static readonly Shape Battle = new Shape().May(Id, "seq");

        private static readonly Shape Lobby = new Shape
        {
            Then = delegate(JObject state)
            {
                JArray teams = (JArray)state["teams"];
                for (int i = 0; i < teams.Count; i++) if (teams[i]["team"] == null) teams[i]["team"] = i;
                JObject vote = state["vote"] as JObject;   // a vote on something, among something
                if (vote != null && ((JArray)vote["choices"]).Count == 0) state.Remove("vote");
            },
        }
            .Must(Text, delegate { return new JValue(string.Empty); }, "map")
            .May(Text, "phase", "mapId", "mode", "modeLabel", "name", "generation", "error", "errorId", "careers")
            .May(OrNull(Team), "seat").May(OrNull(Slot), "ownSlot").May(Flag, "watching", "inBattle", "equipmentLocked", "sitsOut")
            .May(Count, "minPerTeam", "teamSize").May(Number, "phaseSecondsLeft", "secondsLeft", "lastExtension", "extensionAge").May(OrNull(Number), "engageLeft")
            .May(List(Rate, 20), "rates").Must(List(Number, Teams), EmptyList, "teamNations")
            .Must(TeamsOf(Side), delegate { return TeamsOf(Side)(new JArray()); }, "teams").Must(List(Row.Fit, LobbyState.MaxSlots), EmptyList, "slots")
            .Must(List(NamedChoice, LobbyState.MaxList), EmptyList, "shipChoices")
            .May(Career.Fit, "career").May(OrNull(Draft.Fit), "draft").May(OrNull(Ready.Fit), "lobbyReady").May(OrNull(Concede.Fit), "concede")
            .May(OrNull(OnSetOrMap), "vote").May(OrNull(Result.Fit), "roundResult").May(OrNull(Battle.Fit), "battle")
            .May(OrNull(ByName(ByName(Number))), "itemScales").May(List(Any, 16), "errorArgs")
            .May(DemoProof.Fit, "demoSeals");

        private static JToken Any(JToken given) { return given; }

        // A ship is known by its preset: one without is none.
        private static JToken NamedChoice(JToken given)
        {
            JToken choice = Choice.Fit(given);
            return choice != null && choice["preset"] != null ? choice : null;
        }

        private static JToken OnSetOrMap(JToken given)
        {
            JToken vote = Vote.Fit(given);
            string on = vote == null ? null : (string)vote["on"];
            return on == "set" || on == "map" ? vote : null;
        }

        // -- a ship's equipment -----------------------------------------------------

        private static readonly Shape Item = new Shape().May(Id, "id").May(Text, "name").May(Count, "cost");

        private static readonly Shape Place = new Shape()
            .May(Text, "kind", "label", "deck").May(Whole(0, MaxShips), "index", "nativeSlot").May(List(Item.Fit, LobbyState.MaxList), "choices");

        private static readonly Rule Ids = List(Id, MaxShips, delegate { return new JValue(0L); });

        private static readonly Shape Values = new Shape().Must(Ids, EmptyList, "cannons", "modules", "books");

        private static readonly Shape Fitting = new Shape()
            .May(Id, "templateId").May(Text, "cannonMode", "gunFamilyLabel", "wood")
            .Must(Values.Fit, Empty(Values), "values").Must(List(Place.Fit, LobbyState.MaxSlots), EmptyList, "slots");

        private static readonly Shape PerkGroup = new Shape().May(Flag, "levelBased").Must(List(Item.Fit, MaxShips), EmptyList, "choices");

        private static readonly Shape Perks = new Shape()
            .May(OrNull(Count), "level").May(Whole(0, MaxShips), "maxPerks").May(Count, "budget")
            .Must(Ids, EmptyList, "selected").Must(List(PerkGroup.Fit, MaxShips), EmptyList, "groups");

        private static readonly Shape LeftOff = new Shape().May(Text, "kind", "name", "reason", "reasonId").May(List(Any, 16), "reasonArgs");
        private static readonly Shape Loadout = new Shape().May(Text, "set", "setLabel").May(Flag, "perShip").May(List(LeftOff.Fit, MaxShips), "leftOff");

        private static readonly Shape Equipment = new Shape()
            .May(Text, "equipmentPreset", "error", "errorId").May(Flag, "equipmentLocked").Must(Fitting.Fit, Empty(Fitting), "equipment")
            .May(OrNull(Perks.Fit), "perks").May(OrNull(Loadout.Fit), "loadout");

        // A reply as the screens may read it, changed in place: a ship's
        // equipment when it has one, else the lobby state.
        public static JObject Fit(JObject reply)
        {
            if (reply == null) return null;
            JToken equipment = reply["equipment"];
            if (equipment != null && equipment.Type == JTokenType.Null) { reply.Remove("equipment"); equipment = null; }
            return (JObject)(equipment != null ? Equipment : Lobby).Fit(reply);
        }

        // Every name the shapes know, for the tests: what the client reads must be here.
        internal static HashSet<string> Known()
        {
            HashSet<string> known = new HashSet<string>();
            foreach (Shape shape in new[] { Stats, Reward, Career, Side, Row, Choice, DraftSide, Draft, Ready, Concede, Card, Vote, ResultSide, ResultRow, Result, Battle,
                                            Lobby, Item, Place, Values, Fitting, PerkGroup, Perks, LeftOff, Loadout, Equipment })
                known.UnionWith(shape.Fields.Keys);
            return known;
        }
    }
}
