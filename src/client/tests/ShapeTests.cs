using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // A hostile or broken server's answers: what reaches the screens can be
    // read by them whatever came (LobbyShape), and nothing it sends holds or
    // fills the client.
    internal static partial class Program
    {
        private static void HostileServer()
        {
            string[] real = RealAnswers();
            RealAnswersUnchanged(real);
            ScreensReadOnlyWhatIsChecked();
            if (real.Length > 0) DamagedAnswers(real);
            DamagedInfo();
            if (real.Length > 0) DamagedSessions(real);
            HostileJoins();
            HostileCounts();
            SlowAnswers();
            HostilePacks();
            PortHopping();
        }

        // Answers a real lobby gave (its own tests' and random rounds'), one a line.
        private static string[] RealAnswers()
        {
            string file = Environment.GetEnvironmentVariable("PROMOD_LOBBY_ANSWERS");
            if (string.IsNullOrEmpty(file)) { Console.WriteLine("skip: a real lobby's answers (PROMOD_LOBBY_ANSWERS not set)"); return new string[0]; }
            return File.ReadAllLines(file);
        }

        private static JObject Fitted_(string answer) { return LobbyShape.Fit(LobbyState.CleanInPlace(Limits.ParseObject(answer))); }

        private static void RealAnswersUnchanged(string[] real)
        {
            int changed = 0, unread = 0;
            foreach (string answer in real)
            {
                JObject kept = Fitted_(answer);
                if (!JToken.DeepEquals(Limits.ParseObject(answer), kept)) changed++;
                if (Unreadable(kept) != null) unread++;
            }
            Check("a real lobby's answers pass unchanged", 0, changed);
            Check("and the screens read them", 0, unread);
        }

        // The names the screens read out of an answer are all in LobbyShape.
        private static void ScreensReadOnlyWhatIsChecked()
        {
            string sources = Environment.GetEnvironmentVariable("PROMOD_LOADER_SOURCES");
            if (string.IsNullOrEmpty(sources)) { Console.WriteLine("skip: what the screens read (PROMOD_LOADER_SOURCES not set)"); return; }
            HashSet<string> known = LobbyShape.Known();
            // Not the lobby's answer: the player's own actions, /promod/info (ServerInfo), a master's list (Rules),
            // the join, the panel's copy of a result, and what is checked where it is read (Profile, Lang).
            known.UnionWith(new[] { "action", "hull", "gameBuild", "protocol", "arenaPackBytes", "tlsPort", "verifiedSteam", "motd", "password",
                                    "servers", "address", "port", "official", "country", "saved", "phase" });
            var missed = new SortedSet<string>();
            foreach (string file in new[] { "PromodPanelView.cs", "PromodTeamPick.cs", "VotePanel.cs", "PromodPanel.cs", "Driver.cs", "DriverGui.cs", "Rules.cs" })
                foreach (Match match in Regex.Matches(File.ReadAllText(Path.Combine(sources, file)), "(?:Value<[a-z]+\\??>\\(|\\[)\"([A-Za-z]+)\"[)\\]]"))
                    if (!known.Contains(match.Groups[1].Value)) missed.Add(file + " " + match.Groups[1].Value);
            Check("every part of an answer the screens read is checked", "", string.Join(", ", missed));
        }

        // Real answers with one to six parts replaced, removed or repeated.
        private static void DamagedAnswers(string[] real)
        {
            int rounds = int.Parse(Environment.GetEnvironmentVariable("PROMOD_DAMAGED") ?? "4000"), seed = int.Parse(Environment.GetEnvironmentVariable("PROMOD_SEED") ?? "1");
            Random random = new Random(seed);
            string first = null;
            int bad = 0;
            for (int round = 0; round < rounds; round++)
            {
                JObject answer = Limits.ParseObject(real[random.Next(real.Length)]);
                for (int n = random.Next(6); n >= 0; n--) Damage(answer, random);
                string sent = answer.ToString(Newtonsoft.Json.Formatting.None), why;
                try
                {
                    JObject kept = Fitted_(sent);
                    why = Unreadable(kept);
                    if (why == null && !JToken.DeepEquals(kept.DeepClone(), LobbyShape.Fit(kept))) why = "changes when checked again";
                }
                catch (Exception exception) { why = exception.ToString(); }
                if (why == null) continue;
                bad++;
                if (first == null) first = why + "\n  from " + Limits.Cut(sent, 3000);
            }
            Check("damaged answers: every one can be read (" + rounds + ")" + (first != null ? "; the first: " + first : ""), 0, bad);
        }

        // /promod/info, which every server on the list answers and the browser reads each frame.
        private static void DamagedInfo()
        {
            string real = "{\"version\":\"0.1.3\",\"name\":\"x\",\"motd\":\"m\",\"protocol\":1,\"port\":27960,\"players\":1,\"maxPlayers\":50,\"seated\":[1,2],\"password\":false,"
                + "\"verifiedSteam\":true,\"minPerTeam\":1,\"teamSize\":5,\"roundMinutes\":10,\"tlsPort\":443,\"arenaPackBytes\":5,"
                + "\"ruleset\":{\"id\":\"line\",\"label\":\"l\",\"hash\":\"h\",\"modified\":false,\"changed\":[\"a\"]}}";
            Random random = new Random(2);
            string first = "";
            for (int round = 0; round < 3000 && first == ""; round++)
            {
                JObject body = JObject.Parse(real);
                for (int n = random.Next(4); n >= 0; n--) Damage(body, random);
                string sent = body.ToString(Newtonsoft.Json.Formatting.None);
                try
                {
                    JObject info = ServerInfo.Clean(Limits.ParseObject(sent));
                    ServerInfo.RulesLabel(info, true); ServerInfo.RulesDetail(info, false); Rules.WantsSteamTicket(info);
                    Read<int?>(info, "players", "maxPlayers", "protocol", "port", "minPerTeam", "teamSize"); Read<long?>(info, "arenaPackBytes");
                    Few(Rules.TeamSize(info), Rules.LargestTeam);
                    new TlsBook().Learn("http://203.0.113.9:27960", Limits.ParseObject(sent)["tlsPort"]);
                }
                catch (Exception exception) { first = exception.Message + " from " + sent; }
            }
            Check("damaged server info: the browser reads every one", "", first);
        }

        // A join and three polls, all damaged: each is answered in words or read, and the polling goes on.
        private static void DamagedSessions(string[] real)
        {
            string join = "{\"ok\":true,\"token\":\"abc\",\"name\":\"Ana\",\"arenaPack\":\"" + new string('a', 64) + "\",\"landWanted\":[1,2],\"error\":\"e\",\"errorId\":\"x\",\"errorArgs\":[1]}";
            Random random = new Random(3);
            string first = "";
            for (int round = 0; round < 500 && first == ""; round++)
            {
                double clock = 0;
                int said = 0;
                var server = new Scripted();
                var session = new LobbySession(server.Post, () => clock);
                JObject answer = JObject.Parse(join);
                for (int n = random.Next(3); n > 0; n--) Damage(answer, random);
                string sent = answer.ToString(Newtonsoft.Json.Formatting.None);
                try
                {
                    session.Join("http://lobby:1", "lobby:1", LobbySession.JoinBody("Ana", 0, "k", null, null, null, null), e => said++);
                    server.Answer(0, 200, sent);
                    if (said != 1) throw new InvalidDataException("the join was answered " + said + " times");
                    for (int poll = 0; poll < 3 && session.Token != null; poll++)
                    {
                        clock += 10;
                        int calls = server.Calls.Count;
                        session.Tick();
                        if (server.Calls.Count == calls) throw new InvalidDataException("the polling stopped");
                        answer = Limits.ParseObject(real[random.Next(real.Length)]);
                        for (int n = random.Next(4); n > 0; n--) Damage(answer, random);
                        sent = answer.ToString(Newtonsoft.Json.Formatting.None);
                        server.Answer(calls, 200, sent);
                        string why = session.State != null ? Unreadable(session.State) : null;
                        if (why != null) throw new InvalidDataException(why);
                        JObject battle = session.PendingBattle();
                        if (battle != null) session.Enter(battle);
                    }
                }
                catch (Exception exception) { first = exception.Message + " from " + Limits.Cut(sent, 2000); }
            }
            Check("damaged sessions go on", "", first);
        }

        private static void Damage(JObject answer, Random random)
        {
            List<JToken> all = answer.DescendantsAndSelf().Where(t => t.Parent != null && !(t is JProperty)).ToList();
            if (all.Count == 0) return;
            JToken at = all[random.Next(all.Count)];
            switch (random.Next(8))
            {
                case 0:
                    if (at.Parent is JProperty) at.Parent.Remove(); else at.Remove();
                    break;
                case 1: at.Replace(all[random.Next(all.Count)].DeepClone()); break;   // a part of the answer in another's place
                case 2:
                    JArray list = at as JArray ?? at.Parent as JArray;
                    if (list != null && list.Count > 0) { JToken one = list[random.Next(list.Count)]; for (int i = random.Next(80); i >= 0; i--) list.Add(one.DeepClone()); }
                    break;
                default: at.Replace(Nonsense(random, 0)); break;
            }
        }

        private static JToken Nonsense(Random random, int depth)
        {
            switch (random.Next(depth < 2 ? 17 : 14))
            {
                case 0: return new JValue((object)null);
                case 1: return true;
                case 2: return -1;
                case 3: return 2;
                case 4: return 2000000000;
                case 5: return long.MaxValue;
                case 6: return new JRaw("123456789012345678901234567890");
                case 7: return new JRaw("1e308");
                case 8: return new JRaw("NaN");
                case 9: return new JRaw("-Infinity");
                case 10: return "";
                case 11: return "2020-01-01T00:00:00Z";
                case 12: return new string('x', random.Next(2) == 0 ? 20 : 5000);
                case 13: return 0.5;
                case 14: return new JArray(Enumerable.Range(0, random.Next(4)).Select(i => Nonsense(random, depth + 1)));
                case 15: return new JObject { ["name"] = Nonsense(random, depth + 1), ["team"] = Nonsense(random, depth + 1), ["id"] = Nonsense(random, depth + 1) };
                default: return new JObject();
            }
        }

        // What PromodPanelView, PromodTeamPick, VotePanel and DriverGui read, as they read it, without the
        // drawing; null when all of it can be. A number that would make a million cards is as bad.
        private static string Unreadable(JObject reply)
        {
            try
            {
                if (reply["equipment"] != null) ReadEquipment(reply); else ReadState(reply);
                return null;
            }
            catch (Exception exception) { return exception.GetType().Name + ": " + exception.Message + " " + exception.StackTrace.Split('\n')[Math.Min(3, exception.StackTrace.Split('\n').Length - 1)].Trim(); }
        }

        private static void Sane(double number) { if (double.IsNaN(number) || Math.Abs(number) > 1e15) throw new InvalidDataException("a number of " + number); }
        private static void Few(int count, int most) { if (count < 0 || count > most) throw new InvalidDataException(count + " of them"); }
        private static void Read<T>(JToken from, params string[] names)
        {
            foreach (string name in names)
            {
                object value = from.Value<T>(name);
                if (value is double) Sane((double)value);
                if (value is float) Sane((float)value);
            }
        }

        private static void ReadState(JObject state)
        {
            Read<string>(state, "phase", "map", "mapId", "mode", "modeLabel", "name", "generation");
            Read<bool>(state, "inBattle", "watching", "equipmentLocked");
            Read<double>(state, "secondsLeft", "phaseSecondsLeft", "lastExtension", "extensionAge");
            Read<int?>(state, "minPerTeam", "seat", "ownSlot");
            Rules.Title(state); Rules.SitsOut(state);
            Few(Rules.TeamSize(state), Rules.LargestTeam);
            JToken engage = state["engageLeft"];
            if (engage != null && engage.Type != JTokenType.Null) Sane(engage.Value<double>());
            int? seat = state["seat"] == null || state["seat"].Type == JTokenType.Null ? (int?)null : state.Value<int>("seat");
            if (state["career"] != null) ReadCareer((JObject)state["career"]);
            JToken teams = state["teams"];
            foreach (JToken choice in state["shipChoices"])
            {
                Read<string>(choice, "name"); Read<int>(choice, "rate", "templateId"); Read<double>(choice, "br");
                new Dictionary<string, int>()[choice.Value<string>("preset")] = 1;
            }
            JToken own = null;
            foreach (JToken row in state["slots"])
            {
                Read<int>(row, "slot", "team"); Read<bool>(row, "alive"); Read<bool?>(row, "bot"); Read<double>(row, "br");
                Read<string>(row, "name", "preset", "wood", "controller", "commander");
                if (row["career"] != null) { ReadCareer((JObject)row["career"]); }
                Rules.CardKey(row);
                if (state["ownSlot"] != null && state["ownSlot"].Type != JTokenType.Null && row.Value<int>("slot") == state.Value<int>("ownSlot")) own = row;
            }
            Few(((JArray)state["slots"]).Count, LobbyState.MaxSlots);
            Rules.BotsForNewcomer(state);
            JObject kept = null;
            JObject draft = Rules.ShownDraft(state, ref kept);
            for (int team = 0; team < 2; team++)
            {
                JToken summary = teams[team];
                Read<int>(summary, "seated", "alive", "humans"); Read<bool>(summary, "canSeat"); Read<double>(summary, "br", "maxBR"); Read<double?>(summary, "minBR");
                if (summary.Value<int>("team") != team && ((JArray)teams).Count != 2) throw new InvalidDataException("teams");
                if (summary["captains"] != null) summary["captains"].Select(c => (string)c).ToList();
                string text = state["teams"][team]["captains"] == null ? "" : state["teams"][team]["captains"].ToString();
            }
            foreach (JToken team in teams) { int index = team.Value<int>("team"); if (index < 0 || index > 1) throw new InvalidDataException("team " + index); }
            foreach (JObject shown in new[] { draft, state["draft"] as JObject })
            {
                if (shown == null) continue;
                Read<bool>(shown, "youBan", "youPick", "youClaim", "choosing", "ready", "hiddenBans"); Read<string>(shown, "ownClaim", "phase", "pickMode");
                Read<int?>(shown, "banRound", "banRounds", "copiesPerShip"); Read<float?>(shown, "secondsLeft");
                Rules.WaitText(shown); Rules.PicksBefore(shown);
                int turn = shown["turn"] == null || shown["turn"].Type == JTokenType.Null ? -1 : shown.Value<int>("turn");
                if (turn >= 0) Rules.OnTurn(shown["teams"][turn]);
                new HashSet<string>(shown["bans"].Select(b => (string)b));
                foreach (string name in new[] { "legalPicks", "banOptions" })
                    if (shown[name] != null) foreach (JToken hull in shown[name]) new Dictionary<string, int>()[(string)hull] = 1;
                for (int team = 0; team < 2; team++)
                {
                    JToken side = shown["teams"][team];
                    Read<double>(side, "br", "remaining"); Read<string>(side, "banner", "nomination", "claimant"); Read<bool>(side, "banByAi", "nominated");
                    Rules.OnTurn(side); Rules.ShowsTurn(shown, side, state.Value<string>("phase")); Rules.HullFree(side, "x");
                    int index = 0;
                    foreach (JToken hull in side["picks"])
                    {
                        new Dictionary<string, int>()[(string)hull] = 1;
                        Rules.CaptainOf(side, index); Rules.WoodOf(side, index);
                        side["pickByAi"][index++].Value<bool>();
                    }
                }
                if (seat != null) shown["teams"][seat.Value]["picks"].Select(p => (string)p).ToList();
            }
            JObject ready = state["lobbyReady"] as JObject, concede = state["concede"] as JObject, vote = state["vote"] as JObject, result = state["roundResult"] as JObject;
            if (ready != null) { Read<bool>(ready, "ready", "teamsFull"); Read<int>(ready, "count", "needed"); }
            if (concede != null) { Read<bool>(concede, "available", "yours"); Read<int>(concede, "votes", "needed"); }
            if (vote != null)
            {
                string on = vote.Value<string>("on"); JArray choices = vote["choices"] as JArray;
                Rules.VoteKey(on, choices); Read<bool>(vote, "canVote"); Read<int>(vote, "voted", "voters");
                choices[0].Value<string>("setLabel"); Few(choices.Count, 20);
                foreach (JToken choice in choices)
                {
                    Read<int>(choice, "votes"); Read<bool>(choice, "yours"); Read<string>(choice, "set", "map", "name", "why", "setLabel");
                    if (choice["rates"] is JArray) foreach (JToken rate in choice["rates"]) rate.Value<int>();
                }
            }
            if (result != null)
            {
                Read<string>(result, "generation", "outcome"); Read<double>(result, "seconds"); Few(result.Value<int>("winner") + 1, 2);
                state["map"].DeepClone(); state["teamNations"].DeepClone();
                for (int team = 0; team < 2; team++) { Read<double>(result["teams"][team], "hullDamage"); Read<int>(result["teams"][team], "lost"); }
                foreach (JToken row in result["rows"])
                {
                    Read<int>(row, "team", "kills", "assists", "xp"); Read<int?>(row, "aimShots"); Read<string>(row, "status", "wood", "name", "ship");
                    Read<double>(row, "damageTaken", "crewKilled", "hullDamage", "aimGap");
                }
            }
            JObject battle = state["battle"] as JObject;
            if (battle != null) LobbySession.BadTicket(battle);
            JObject scales = state["itemScales"] as JObject;
            if (scales != null) foreach (JProperty item in scales.Properties()) BrowserRules.Factors(item.Value as JObject);
        }

        private static void ReadCareer(JObject career)
        {
            Read<string>(career, "id", "name", "title"); Read<long>(career, "xp", "nextRankXP", "xpToNext"); Read<bool>(career, "maxRank"); Read<float>(career, "progress");
            Read<long>(career["stats"], "rounds", "wins", "losses", "draws", "kills", "shipsLost"); Read<double>(career["stats"], "hullDamage");
            JObject reward = career["lastReward"] as JObject;
            if (reward != null) { Read<long>(reward, "xp"); Read<int>(reward, "rankAfter", "rankBefore"); Read<string>(reward, "generation"); }
        }

        private static void ReadEquipment(JObject reply)
        {
            Read<string>(reply, "equipmentPreset", "error"); Read<bool>(reply, "equipmentLocked");
            JObject equipment = (JObject)reply["equipment"].DeepClone();
            Read<string>(equipment, "wood", "gunFamilyLabel", "cannonMode"); Read<int>(equipment, "templateId");
            foreach (string kind in new[] { "modules", "books", "cannons" })
            {
                Few(equipment["values"][kind].Select(i => (int)i).ToList().Count, LobbyShape.MaxShips);
                BrowserRules.FitValues(equipment, kind, new[] { 1 });
                foreach (JToken slot in equipment["slots"].Where(s => s.Value<string>("kind") == kind).OrderBy(x => x.Value<int>("index")))
                {
                    Read<int>(slot, "nativeSlot"); Lang.SlotLabel(slot);
                    if (slot["choices"] != null) foreach (JToken choice in slot["choices"]) { Read<int>(choice, "id"); Read<string>(choice, "name"); }
                }
            }
            JObject perks = reply["perks"] as JObject;
            if (perks != null)
            {
                Read<int?>(perks, "level", "budget"); perks["selected"].Select(i => (int)i).ToList();
                Few(perks.Value<int>("maxPerks"), LobbyShape.MaxShips);   // a row for each
                foreach (JToken perk in perks["groups"])
                {
                    Read<bool>(perk, "levelBased");
                    foreach (JToken choice in perk["choices"]) { Read<int>(choice, "id"); Read<int?>(choice, "cost"); Read<string>(choice, "name"); }
                }
            }
            JObject loadout = reply["loadout"] as JObject;
            if (loadout == null) return;
            Read<bool?>(loadout, "perShip");
            if (loadout["leftOff"] is JArray) foreach (JToken item in loadout["leftOff"])
            {
                Read<string>(item, "kind", "name", "reason", "reasonId");
                Lang.Server(item.Value<string>("reasonId"), item["reasonArgs"] as JArray, item.Value<string>("reason"));
            }
        }

        // A join or an answer that is nonsense ends in a message, never in silence: the browser waits on it.
        private static void HostileJoins()
        {
            foreach (string ok in new[] { "\"maybe\"", "{}", "[1]", "7", "null", "1e999" })
            {
                JObject body; string error;
                LobbySession.Interpret(200, "{\"ok\":" + ok + "}", out body, out error);
                Check("an answer whose ok is " + ok + " is read", true, body != null || error != null);
            }
            Func<string, string> joined = delegate(string reply)
            {
                var server = new Scripted();
                var session = new LobbySession(server.Post, () => 0);
                string said = "nothing";
                session.Join("http://lobby:1", "lobby:1", LobbySession.JoinBody("Ana", 0, "k", null, null, null, null), e => said = e ?? "joined " + session.Name);
                server.Answer(0, 200, reply);
                return said == Lang.T("connection.unreadable_answer") && session.Token == null ? "refused" : said;
            };
            Check("a join with a real token", "joined Bea", joined("{\"ok\":true,\"token\":\"a-B_9\",\"name\":\"Bea\"}"));
            foreach (string token in new[] { "null", "[]", "{}", "5", "\"\"", "\"a b\"", "\"a\\r\\nX-Other: 1\"", "\"é\"", "\"" + new string('a', 5000) + "\"" })
                Check("a join with the token " + Limits.Cut(token, 20), "refused", joined("{\"ok\":true,\"token\":" + token + ",\"name\":\"Bea\"}"));
            foreach (string name in new[] { "null", "[]", "\"\"", "\"a\\u001fb\"", "\"" + new string('a', 5000) + "\"" })
                Check("a join with the name " + Limits.Cut(name, 20) + ": the player's own", "joined Ana", joined("{\"ok\":true,\"token\":\"t\",\"name\":" + name + ",\"landWanted\":[1,2]}"));
            Check("a name that looks like a date stays a name", "2020-01-01T00:00:00Z", Limits.ParseObject("{\"name\":\"2020-01-01T00:00:00Z\"}").Value<string>("name"));
            foreach (string part in new[] { "\"seq\":123456789012345678901234567890", "\"port\":123456789012345678901234567890", "\"name\":\"a\\u001fb\"", "\"name\":[]",
                                            "\"terrainCentre\":[1,123456789012345678901234567890]" })
            {
                JObject battle = JObject.Parse("{\"seq\":1,\"host\":\"203.0.113.5\",\"port\":27960,\"scene\":\"s\",\"name\":\"Ana\"}");
                foreach (JProperty changed in JObject.Parse("{" + part + "}").Properties()) battle[changed.Name] = changed.Value;
                var server = new Scripted();
                LobbySession session = Joined(server, () => 0, new List<JObject>(), new List<string>());
                server.Answer(server.Calls.Count - 1, 200, new JObject { ["phase"] = "active", ["battle"] = battle }.ToString());
                Check("a hand-off with " + part + " is not entered", null, session.PendingBattle());
            }
        }

        private static void HostileCounts()
        {
            JObject perks = Fitted_("{\"equipmentPreset\":\"a\",\"equipment\":{},\"perks\":{\"maxPerks\":2000000000}}");
            Check("two billion perks: none", 0, perks["perks"].Value<int>("maxPerks"));
            JObject team = Fitted_("{\"phase\":\"active\",\"slots\":[{\"slot\":1,\"team\":7,\"alive\":true}]}");
            Check("a slot in a team there is not", 0, Rules.BotsForNewcomer(team).Count);
            // New names on every poll under one key: what is held stays bounded.
            var held = new SlotCareers();
            for (int poll = 0; poll < 50; poll++)
                held.Fill(new JObject { ["careers"] = "same", ["slots"] = new JArray(Enumerable.Range(0, 64).Select(i => new JObject { ["name"] = poll + " " + i, ["career"] = new JObject() })) });
            var names = (System.Collections.ICollection)typeof(SlotCareers).GetField("held", System.Reflection.BindingFlags.Instance | System.Reflection.BindingFlags.NonPublic).GetValue(held);
            Check("careers held are bounded", true, names.Count <= SlotCareers.MostHeld);
        }

        private static void SlowAnswers()
        {
            Func<AnswerClock, double, int, int, int> frames = delegate(AnswerClock clock, double frame, int heardEvery, int most)
            {
                for (int i = 1; i <= most; i++)
                {
                    if (clock.Over(frame)) return i;
                    if (heardEvery > 0 && i % heardEvery == 0) clock.Heard();
                }
                return -1;
            };
            Check("no answer: given up", 200, frames(new AnswerClock(20, 20), .1, 0, 1000));
            Check("a byte now and then: given up all the same", 200, frames(new AnswerClock(20, 20), .1, 5, 1000));
            Check("a download that moves goes on", -1, frames(new AnswerClock(900, 72), .1, 50, 5000));
            Check("one that stops does not", 720, frames(new AnswerClock(900, 72), .1, 0, 5000));
            Check("a scene that loads for a minute is one short frame", false, new AnswerClock(20, 20).Over(60));
            string sources = Environment.GetEnvironmentVariable("PROMOD_LOADER_SOURCES");
            if (string.IsNullOrEmpty(sources)) return;
            string http = File.ReadAllText(Path.Combine(sources, "Http.cs"));
            Check("every request has its clock, and each frame looks at them", true,
                  http.Contains("lock (Gate) Out.Add(waiting);") && Regex.IsMatch(http, @"void Deliver\(\)\s*\{\s*Watch\(\);"));
            Check("a tip draws no tag from a name", true, File.ReadAllText(Path.Combine(sources, "HoverTip.cs")).Contains("label.supportRichText = false;"));
        }

        private static void HostilePacks()
        {
            JObject[] many = Enumerable.Range(0, ArenaPack.MaxPieces + 1).Select(i => Piece(1, i % 256, i / 256, 1, 1, new byte[1])).ToArray();
            Refused("a pack of too many pieces", Pack(256, many));
            Check("a list of pieces of 60 MB is refused", true, ArenaPack.EntryRefused(ArenaPack.Manifest, 60L * 1024 * 1024, 60L * 1024 * 1024, 0) != null);
            Check("a real one is not", null, ArenaPack.EntryRefused(ArenaPack.Manifest, 20000, 5000, 0));
            int opened = 0;
            ArenaPack.Crop crop = ArenaPack.Once(delegate { opened++; throw new FileNotFoundException("no game file"); });
            var files = Pack(256, Enumerable.Range(0, 12).Select(i => GamePiece(i, i * 20, 0)).ToArray(), format: ArenaPack.FormatFromGame);
            ArenaPack.Decode(Reader(files), crop);
            Check("a game file that can't be read is tried once, not for each piece", 1, opened);
            opened = 0;
            crop = ArenaPack.Once(delegate { opened++; return (x, y, w, h) => new byte[w * h]; });
            crop(0, 0, 1, 1); crop(0, 0, 1, 1);
            Check("one that can is opened once", 1, opened);

            string folder = Path.Combine(Path.GetTempPath(), "promod-arena-many-" + Guid.NewGuid().ToString("N"));
            try
            {
                var server = new FakeServer();
                double clock = 0;
                Directory.CreateDirectory(folder);
                File.WriteAllText(Path.Combine(folder, "the player's own.zip"), "x");
                var shas = new List<string>();
                for (int i = 0; i < ArenaCache.MostKept + 5; i++)
                {
                    byte[] pack = BitConverter.GetBytes(i);
                    string sha = ArenaPack.Sha256(pack);
                    server[sha] = pack;
                    shas.Add(sha);
                    new ArenaCache(folder, server.Fetch, data => null, () => clock).Ready("http://a:1", sha);
                    File.SetLastWriteTimeUtc(Path.Combine(folder, sha + ".zip"), new DateTime(2026, 1, 1).AddMinutes(i));
                }
                Check("a new pack at every join: the oldest go", ArenaCache.MostKept + 1, Directory.GetFiles(folder).Length);
                Check("the last one stays", true, File.Exists(Path.Combine(folder, shas[shas.Count - 1] + ".zip")));
                Check("another file is not touched", true, File.Exists(Path.Combine(folder, "the player's own.zip")));
                string oldest = shas.First(sha => File.Exists(Path.Combine(folder, sha + ".zip")));
                new ArenaCache(folder, server.Fetch, data => null, () => clock).Ready("http://a:1", oldest);   // used again
                byte[] last = { 1, 2, 3 };
                server[ArenaPack.Sha256(last)] = last;
                new ArenaCache(folder, server.Fetch, data => null, () => clock).Ready("http://a:1", ArenaPack.Sha256(last));
                Check("one used again is not the next to go", true, File.Exists(Path.Combine(folder, oldest + ".zip")));
            }
            finally { if (Directory.Exists(folder)) Directory.Delete(folder, true); }
        }

        // A server that names another TLS port in every answer.
        private static void PortHopping()
        {
            var book = new TlsBook();
            string pin = Tls.PinPrefix + Convert.ToBase64String(new byte[32]);
            for (int port = 2000; port < 2000 + 2 * TlsBook.MaxEntries; port++)
            {
                book.Learn("http://203.0.113.9:27960", port);
                book.Check("203.0.113.9:" + port, pin);
            }
            book.Learn("http://203.0.113.9:27960", JToken.Parse("123456789012345678901234567890"));
            Check("ports that change fill no book: another server's key is still kept", TlsBook.Verdict.Remembered, book.Check("198.51.100.4:443", pin));
            Check("the last port is dialled", "https://203.0.113.9:" + (1999 + 2 * TlsBook.MaxEntries), book.Dial("http://203.0.113.9:27960"));
            book.Learn("http://198.51.100.4:27960", 443);
            Check("and it can still fall back", "http://198.51.100.4:27960/x", book.Fallback("https://198.51.100.4:443/x"));
        }
    }
}
