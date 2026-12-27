using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Net.Http;
using System.Text;
using System.Threading;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // The client's lobby traffic (LobbySession), first against a scripted
    // server, then (--lobby) against a real lobby.
    internal static partial class Program
    {
        // A server whose answers the test writes; answers arrive when released,
        // as the game delivers them on a later frame.
        private sealed class Scripted
        {
            public readonly List<(string Url, JObject Body, string Session, LobbySession.Answer Answer)> Calls =
                new List<(string, JObject, string, LobbySession.Answer)>();

            public void Post(string url, JObject body, string session, LobbySession.Answer answer)
            {
                Calls.Add((url, body, session, answer));
            }

            public (string Url, JObject Body, string Session, LobbySession.Answer Answer) Last { get { return Calls[Calls.Count - 1]; } }

            public void Answer(int index, int status, string text)
            {
                JObject body;
                string error;
                if (status == 0) { body = null; error = "Connection refused"; }
                else LobbySession.Interpret(status, text, out body, out error);
                Calls[index].Answer(body, error, status);
            }
        }

        // A joined session for the tests below: the join answered, the first poll out.
        private static LobbySession Joined(Scripted server, Func<double> clock, List<JObject> equipment, List<string> failed)
        {
            var session = new LobbySession(server.Post, clock);
            session.EquipmentReplied = (reply, asked) => equipment.Add(reply);
            session.Failed = failed.Add;
            session.Join("http://lobby:1", "lobby:1", LobbySession.JoinBody("Ana", 0, "k", null, null, null, null), e => { });
            server.Answer(server.Calls.Count - 1, 200, "{\"ok\":true,\"token\":\"t1\",\"name\":\"Ana\"}");
            session.Tick();   // the first poll, out
            return session;
        }

        // The slots' careers come once: each call names those held, and the answer without them is filled in.
        private static void CareersHeld()
        {
            double clock = 0;
            var server = new Scripted();
            LobbySession session = Joined(server, () => clock, new List<JObject>(), new List<string>());
            Func<string, string> next = delegate(string answer)   // the answer to the call out, then the next call's "careers"
            {
                server.Answer(server.Calls.Count - 1, 200, answer);
                clock += 10;
                session.Tick();
                return server.Last.Body.Value<string>("careers");
            };
            Func<string> shown = () => string.Join(" ", ((JArray)session.State["slots"]).Select(row => row["career"] == null ? "-" : row["career"].Value<string>("title")));
            Check("careers: none held at first", "", server.Last.Body.Value<string>("careers"));
            Check("careers: held once sent", "g:1", next("{\"phase\":\"active\",\"careers\":\"g:1\",\"slots\":[{\"name\":\"Ana\",\"career\":{\"title\":\"Ensign\"}},{\"name\":\"[BOT] A\",\"career\":{\"title\":\"Cadet\"}}]}"));
            Check("careers: shown as sent", "Ensign Cadet", shown());
            for (int i = 0; i < 2; i++)
            {
                Check("careers: still held", "g:1", next("{\"phase\":\"active\",\"careers\":\"g:1\",\"slots\":[{\"name\":\"Ana\",\"alive\":false},{\"name\":\"[BOT] A\"}]}"));
                Check("careers: put back where left out", "Ensign Cadet", shown());
            }
            Check("careers: new ones", "g:2", next("{\"phase\":\"active\",\"careers\":\"g:2\",\"slots\":[{\"name\":\"Ana\",\"career\":{\"title\":\"Captain\"}}]}"));
            Check("careers: the new ones shown", "Captain", shown());
            Check("careers: one missing, all asked for again", "", next("{\"phase\":\"active\",\"careers\":\"g:2\",\"slots\":[{\"name\":\"Ana\"},{\"name\":\"Bea\"}]}"));
            Check("careers: a server from before sends them each time", "", next("{\"phase\":\"active\",\"slots\":[{\"name\":\"Ana\",\"career\":{\"title\":\"Ensign\"}}]}"));
            Check("careers: and they are shown", "Ensign", shown());
            next("{\"phase\":\"active\",\"careers\":[1],\"slots\":[7,{\"name\":{}},{\"career\":1}]}");
            Check("careers: nonsense holds nothing", "", server.Last.Body.Value<string>("careers"));
        }

        // When a slot's card is made again, and who sits a round out.
        private static void CardsAndSeats()
        {
            JObject row = JObject.Parse("{\"slot\":3,\"name\":\"Ana\",\"alive\":true,\"engageLeft\":30.5,\"career\":{\"xp\":5}}");
            string before = Rules.CardKey(row);
            row["engageLeft"] = 28.5;
            Check("cards: the idle countdown makes no new card", before, Rules.CardKey(row));
            JToken career = row["career"]; row.Remove("career"); row["career"] = career;
            Check("cards: nor a career put back last", before, Rules.CardKey(row));
            row["alive"] = false;
            Check("cards: a sinking does", false, before == Rules.CardKey(row));
            Check("cards: no row", "", Rules.CardKey(null));
            Check("sits out", "True False False False", string.Join(" ", new[] { "{\"sitsOut\":true}", "{\"sitsOut\":false}", "{}", "{\"sitsOut\":\"yes\"}" }
                .Select(text => Rules.SitsOut(JObject.Parse(text)).ToString()).ToArray()));
            // Eight a side seated for a 5v5, a 25v25 with nobody seated yet, and a server from before 0.1.2.
            Check("title: the battle's size, not who is seated", "PROMOD 5v5, PROMOD 25v25, PROMOD 5v5", string.Join(", ",
                new[] { "{\"teamSize\":5,\"teams\":[{\"seated\":8},{\"seated\":8}]}", "{\"teamSize\":25,\"teams\":[{\"seated\":0},{\"seated\":0}]}", "{\"teams\":[{\"seated\":2},{\"seated\":3}]}" }
                .Select(text => Rules.Title(JObject.Parse(text))).ToArray()));
            // The scoreboard closes at whichever of the next round's phases the client hears of first.
            Check("scoreboard: closes for the next round", "draft-bans draft-picks loadout loading active", string.Join(" ",
                new[] { null, "", "intermission", "waiting", "draft-bans", "draft-picks", "loadout", "loading", "active" }.Where(Rules.NextRoundBegun).ToArray()));
            string sources = Environment.GetEnvironmentVariable("PROMOD_LOADER_SOURCES");
            if (!string.IsNullOrEmpty(sources))
                Check("scoreboard: the panel goes by it", true, System.IO.File.ReadAllText(System.IO.Path.Combine(sources, "PromodPanelView.cs"))
                    .Contains("if (Phase != lastPhase && Rules.NextRoundBegun(Phase)) resultsWindow.SetActive(false);"));
            if (!string.IsNullOrEmpty(sources))
                Check("title: the panel shows it", true, System.IO.File.ReadAllText(System.IO.Path.Combine(sources, "PromodPanelView.cs")).Contains("title.text = Rules.Title(value) + "));
        }

        private const string Fitted = "{\"ok\":true,\"equipmentPreset\":\"Surprise\",\"equipment\":{\"values\":{}},\"saved\":{}}";

        // A wood or gun pick and a module or book click of the same ship while a call
        // is out: both reach the lobby. A fit made just before leaving is learnt from
        // its own answer, and the leave waits for it; leaving itself waits on nothing.
        private static void FitsKeptAndLeaving()
        {
            double clock = 0;
            var server = new Scripted();
            var equipment = new List<JObject>();
            var failed = new List<string>();
            LobbySession session = Joined(server, () => clock, equipment, failed);
            int poll = server.Calls.Count - 1;
            session.Act("fit", new JObject { ["preset"] = "Surprise", ["wood"] = "oak" });
            session.Act("fit", new JObject { ["preset"] = "Surprise", ["cannonMode"] = "long" });
            session.Act("fit", new JObject { ["preset"] = "Surprise", ["values"] = new JObject { ["modules"] = new JArray(5) } });
            session.Act("fit", new JObject { ["preset"] = "Cerberus", ["wood"] = "teak" });
            server.Answer(poll, 200, "{\"phase\":\"loadout\"}");
            clock += 10;
            session.Tick();
            JObject sent = server.Last.Body;
            Check("one fit of the ship carries the wood, the guns and the module", "Surprise oak long 5",
                  sent.Value<string>("preset") + " " + sent.Value<string>("wood") + " " + sent.Value<string>("cannonMode") + " " + sent["values"]["modules"][0]);
            server.Answer(server.Calls.Count - 1, 200, Fitted);
            clock += 10;
            session.Tick();
            Check("another ship's fit is its own", "Cerberus teak",
                  server.Last.Body.Value<string>("preset") + " " + server.Last.Body.Value<string>("wood"));
            server.Answer(server.Calls.Count - 1, 200, Fitted);

            // A fit lost (no answer) with a newer one of the ship waiting: it goes with that one, not shown failed.
            clock += 10;
            session.Act("fit", new JObject { ["preset"] = "Surprise", ["wood"] = "fir" });
            session.Act("fit", new JObject { ["preset"] = "Surprise", ["values"] = new JObject { ["books"] = new JArray(7) } });
            server.Answer(server.Calls.Count - 1, 0, null);
            Check("the lost fit is not shown failed", 0, failed.Count);
            clock += 10;
            session.Tick();
            Check("the lost wood goes with the newer book", "fir 7",
                  server.Last.Body.Value<string>("wood") + " " + server.Last.Body["values"]["books"][0]);
            server.Answer(server.Calls.Count - 1, 200, Fitted);

            // Leaving with a fit out and one waiting: the session ends at once, both fits
            // go in order with the old token, each answer is learnt, then the leave.
            var late = new List<JObject>();
            JObject lastAsked = null;
            Action<JObject, JObject> learnt = (reply, asked) => { late.Add(reply); lastAsked = asked; };
            clock += 10;
            session.Act("fit", new JObject { ["preset"] = "Surprise", ["wood"] = "oak" });
            int fitOut = server.Calls.Count - 1;
            session.Act("fit", new JObject { ["preset"] = "Cerberus", ["wood"] = "fir" });
            int before = server.Calls.Count;
            session.End(learnt);
            Check("left at once", null, session.Token);
            Check("nothing sent until the fit out answers", before, server.Calls.Count);
            server.Answer(fitOut, 200, Fitted);
            Check("the fit out is learnt after leaving", 1, late.Count);
            Check("with the call it answers", "Surprise oak", lastAsked.Value<string>("preset") + " " + lastAsked.Value<string>("wood"));
            Check("the waiting fit goes next, with the old token", "fit Cerberus t1",
                  server.Last.Body.Value<string>("action") + " " + server.Last.Body.Value<string>("preset") + " " + server.Last.Session);
            server.Answer(server.Calls.Count - 1, 403, "{\"ok\":false,\"error\":\"equipment is locked\"}");
            Check("a refused fit is not learnt", 1, late.Count);
            Check("then the leave", "http://lobby:1/promod/leave t1", server.Last.Url + " " + server.Last.Session);
            Check("no equipment reply reaches the panel after leaving", 3, equipment.Count);

            // Perks picked just before leaving go too.
            session = Joined(server, () => clock, equipment, failed);
            session.Act("perks", new JObject { ["preset"] = "Surprise", ["perks"] = new JArray(3) });
            int perksPoll = server.Calls.Count - 1;
            session.End(learnt);
            server.Answer(perksPoll, 200, "{\"phase\":\"loadout\"}");
            Check("perks waiting at leave: sent with the old token", "perks t1", server.Last.Body.Value<string>("action") + " " + server.Last.Session);
            server.Answer(server.Calls.Count - 1, 200, Fitted);
            Check("then the leave", "http://lobby:1/promod/leave t1", server.Last.Url + " " + server.Last.Session);

            // Leaving with only a poll out and no fit: the leave goes at once, as before.
            session = Joined(server, () => clock, equipment, failed);
            session.End(learnt);
            Check("no fit: the leave goes at once", "http://lobby:1/promod/leave t1", server.Last.Url + " " + server.Last.Session);

            // Leaving again while the last session's fit is still out: that fit is still
            // learnt, its own leave follows it, and the second session's leave goes at once.
            session = Joined(server, () => clock, equipment, failed);
            int pollOut = server.Calls.Count - 1;
            session.Act("fit", new JObject { ["preset"] = "Surprise", ["wood"] = "oak" });
            server.Answer(pollOut, 200, "{\"phase\":\"loadout\"}");
            clock += 10;
            session.Tick();
            int firstFit = server.Calls.Count - 1;
            session.End(learnt);
            session.Join("http://lobby:2", "lobby:2", LobbySession.JoinBody("Ana", 0, "k", null, null, null, null), e => { });
            server.Answer(server.Calls.Count - 1, 200, "{\"ok\":true,\"token\":\"t2\",\"name\":\"Ana\"}");
            session.End(learnt);
            Check("the second session's leave goes at once", "http://lobby:2/promod/leave t2", server.Last.Url + " " + server.Last.Session);
            int count = late.Count;
            server.Answer(firstFit, 200, Fitted);
            Check("the first session's fit is still learnt", count + 1, late.Count);
            Check("then the first session's leave", "http://lobby:1/promod/leave t1", server.Last.Url + " " + server.Last.Session);

            // A later click of a ship waits while a call is out: its values are what the panel keeps showing.
            session = Joined(server, () => clock, equipment, failed);
            session.Act("fit", new JObject { ["preset"] = "Surprise", ["values"] = new JObject { ["modules"] = new JArray(9) } });
            Check("the waiting fit's values", 9, session.WaitingFit("Surprise") != null ? session.WaitingFit("Surprise")["modules"][0].Value<int>() : -1);
            Check("no waiting fit for another ship", null, session.WaitingFit("Cerberus"));
            session.End();

            // The server ended the session (401) with a fit waiting: nothing more goes but the leave.
            session = Joined(server, () => clock, equipment, failed);
            pollOut = server.Calls.Count - 1;
            session.Act("fit", new JObject { ["preset"] = "Surprise", ["wood"] = "oak" });
            server.Answer(pollOut, 401, "{\"ok\":false,\"error\":\"no session\"}");
            session.End(learnt);
            Check("a session the server ended: the leave, no fit", "http://lobby:1/promod/leave t1", server.Last.Url + " " + server.Last.Session);
        }

        private static void SessionRules()
        {
            JObject plain = LobbySession.JoinBody("Ana", 3, "client-key-0123456789", new JObject { ["x"] = 1 }, null, null, null);
            Check("join body: protocol", Version.Protocol, plain.Value<int>("protocol"));
            Check("join body: name, flag, key", "Ana 3 client-key-0123456789",
                  plain.Value<string>("name") + " " + plain.Value<int>("flag") + " " + plain.Value<string>("key"));
            Check("join body: loadouts from the profile", 1, ((JObject)plain["profile"]).Value<int>("x"));
            Check("join body: no password, no Steam unless given", false,
                  plain["password"] != null || plain["steamId"] != null || plain["steamTicket"] != null);
            Check("join body: no game build unless known", false, plain["gameBuild"] != null);
            Check("join body: the game build", "ff", LobbySession.JoinBody("Ana", 0, "k", null, null, null, null, "ff").Value<string>("gameBuild"));
            JObject full = LobbySession.JoinBody("Ana", 0, "k", new JObject(), "secret", "76561198000000001", "ab12");
            Check("join body: password and Steam ticket", "secret 76561198000000001 ab12",
                  full.Value<string>("password") + " " + full.Value<string>("steamId") + " " + full.Value<string>("steamTicket"));

            JObject body;
            string error;
            LobbySession.Interpret(403, "{\"ok\":false,\"code\":\"address\",\"error\":\"one per address\"}", out body, out error);
            Check("answer ok:false: its error", "one per address", error);
            LobbySession.Interpret(502, "<html>bad gateway</html>", out body, out error);
            Check("answer not JSON: HTTP status", "HTTP 502", error);
            LobbySession.Interpret(200, "{\"phase\":\"waiting\"}", out body, out error);
            Check("answer JSON without ok: no error", null, error);

            double clock = 0;
            var server = new Scripted();
            var session = new LobbySession(server.Post, () => clock);
            var states = new List<JObject>();
            var equipment = new List<JObject>();
            var failed = new List<string>();
            var ended = new List<string>();
            session.StateReplied = states.Add;
            session.EquipmentReplied = (reply, asked) => equipment.Add(reply);
            session.Failed = failed.Add;
            session.Ended = ended.Add;
            string joinError = "not answered";
            session.Join("http://lobby:1", "lobby:1", plain, e => joinError = e);
            Check("join goes to /promod/join without a session", "http://lobby:1/promod/join -", server.Last.Url + " " + (server.Last.Session ?? "-"));
            string packSha = new string('a', 32) + new string('0', 32);
            server.Answer(0, 200, "{\"ok\":true,\"token\":\"t1\",\"name\":\"Ana#2\",\"arenaPack\":\"" + packSha + "\"}");
            Check("joined", null, joinError);
            Check("session from the join", "t1 Ana#2 " + packSha, session.Token + " " + session.Name + " " + session.ArenaSha);

            session.Tick();
            Check("first poll at once, a state call", "http://lobby:1/promod/call t1 -",
                  server.Last.Url + " " + server.Last.Session + " " + (server.Last.Body.Value<string>("action") ?? "-"));
            session.Tick();
            Check("one call at a time", 2, server.Calls.Count);
            int sending = 0;
            session.Sending = () => sending++;
            session.Act("ban", new JObject { ["hull"] = "Surprise" });
            session.Act("pick", new JObject { ["hull"] = "Cerberus" });
            Check("the panel is told of each action sent", 2, sending);
            Check("actions wait for the call out", 2, server.Calls.Count);
            server.Answer(1, 200, "{\"phase\":\"draft-bans\"}");
            Check("state delivered", "draft-bans", states[0].Value<string>("phase"));
            Check("the lobby state kept", "draft-bans", session.State.Value<string>("phase"));
            clock += 0.5;
            session.Tick();
            Check("a queued action waits for the poll time", 2, server.Calls.Count);
            clock += 0.5;
            session.Tick();
            Check("queued actions go in order, instead of the next poll", "ban Surprise",
                  server.Last.Body.Value<string>("action") + " " + server.Last.Body.Value<string>("hull"));
            server.Answer(2, 200, "{\"phase\":\"draft-picks\"}");
            clock += 1;
            session.Tick();
            Check("then the next one", "pick Cerberus",
                  server.Last.Body.Value<string>("action") + " " + server.Last.Body.Value<string>("hull"));
            Check("both sent, none dropped", 4, server.Calls.Count);

            // No answer at all: the action goes once more, then the error shows.
            server.Answer(3, 0, null);
            Check("a lost action is not shown yet", 0, failed.Count);
            clock += 1;
            session.Tick();
            Check("the lost action sent again", "pick", server.Last.Body.Value<string>("action"));
            server.Answer(4, 0, null);
            Check("lost twice: shown", "Connection refused", failed.Count == 1 ? failed[0] : "count " + failed.Count);
            Check("lost twice: in the lobby error", "Connection refused", session.Error);
            Check("the failed call's action is named (a fit shown ahead is put back only for a fit)", "pick", session.FailedAction);
            clock += 1;
            session.Tick();
            Check("lost twice: not sent a third time", null, server.Last.Body.Value<string>("action"));
            server.Answer(5, 403, "{\"ok\":false,\"error\":\"not your turn\"}");
            Check("a refused poll shows the server's error", "not your turn", session.Error);
            Check("a failed poll names no action", null, session.FailedAction);

            // What the server says is wrong is shown for as long as it says so.
            Action<string> poll = answer => { clock += 10; session.Tick(); server.Answer(server.Calls.Count - 1, 200, answer); };
            poll("{\"phase\":\"waiting\",\"error\":\"\"}");
            Check("a state without an error leaves the last refusal", "not your turn", session.Error);
            poll("{\"phase\":\"waiting\",\"error\":\"waiting for land\"}");
            Check("the server's notice is shown", "waiting for land", session.Error);
            poll("{\"phase\":\"waiting\",\"error\":\"waiting for land\"}");
            Check("and stays while it says so", "waiting for land", session.Error);
            string drawn = null;
            session.StateReplied = reply => { states.Add(reply); drawn = session.Error; };
            poll("{\"phase\":\"waiting\",\"error\":\"\"}");
            Check("and goes when it is over", "", session.Error);
            Check("before the panel is drawn", "", drawn);
            session.StateReplied = states.Add;

            // A fit and Ready pressed right after it: both go, the fit first; a
            // second fit of the same ship replaces the first while it waits.
            clock += 10;
            session.Tick();
            session.Act("fit", new JObject { ["preset"] = "Surprise", ["n"] = 1 });
            session.Act("fit", new JObject { ["preset"] = "Surprise", ["n"] = 2 });
            session.Act("ready");
            server.Answer(server.Calls.Count - 1, 200, "{\"phase\":\"loadout\"}");
            clock += 10;
            session.Tick();
            Check("the latest fit of the ship goes first", "fit 2",
                  server.Last.Body.Value<string>("action") + " " + server.Last.Body.Value<int>("n"));
            server.Answer(server.Calls.Count - 1, 200, "{\"phase\":\"loadout\"}");
            clock += 10;
            session.Tick();
            Check("then Ready", "ready", server.Last.Body.Value<string>("action"));
            server.Answer(server.Calls.Count - 1, 200, "{\"phase\":\"loadout\"}");

            // An action lost once and refused when sent again may have gone
            // through: the player is told to check, not shown the refusal.
            clock += 10;
            session.Tick();
            session.Act("ban", new JObject { ["hull"] = "Surprise" });
            server.Answer(server.Calls.Count - 1, 200, "{\"phase\":\"draft-bans\"}");
            clock += 10;
            session.Tick();
            server.Answer(server.Calls.Count - 1, 0, null);
            clock += 10;
            session.Tick();
            Check("the lost ban sent again", "ban", server.Last.Body.Value<string>("action"));
            server.Answer(server.Calls.Count - 1, 403, "{\"ok\":false,\"error\":\"this team already chose its ban\"}");
            Check("a refused resend is not shown as the refusal", true, session.Error.StartsWith("The connection dropped"));

            // Poll cadence by phase.
            Func<string, double> interval = phase =>
            {
                clock += 10;
                session.Tick();  // a call made knowing the old phase
                server.Answer(server.Calls.Count - 1, 200, "{\"phase\":\"" + phase + "\"}");
                clock += 10;
                session.Tick();  // made knowing this phase: it sets the next poll
                double start = clock;
                server.Answer(server.Calls.Count - 1, 200, "{\"phase\":\"" + phase + "\"}");
                int calls = server.Calls.Count;
                session.Tick();
                for (int step = 0; step < 5000 && server.Calls.Count == calls; step++)
                {
                    clock += 0.001;
                    session.Tick();
                }
                server.Answer(server.Calls.Count - 1, 200, "{\"phase\":\"" + phase + "\"}");
                return Math.Round(clock - start, 2);
            };
            interval("waiting");
            Check("polls every 0.75 s in the draft", 0.75, interval("draft-picks"));
            Check("polls every 0.75 s in the loadout", 0.75, interval("loadout"));
            Check("polls every 2 s in battle", 2.0, interval("active"));
            Check("polls every 1 s otherwise", 1.0, interval("intermission"));

            session.Act("equipment", new JObject { ["preset"] = "Surprise" });
            server.Answer(server.Calls.Count - 1, 200, "{\"equipment\":{},\"equipmentPreset\":\"Surprise\"}");
            Check("equipment replies go to the panel", 1, equipment.Count);
            Check("equipment replies leave the lobby state", "intermission", session.State.Value<string>("phase"));

            // Battle hand-offs: each seq once.
            clock += 10;
            session.Tick();
            server.Answer(server.Calls.Count - 1, 200,
                "{\"phase\":\"active\",\"battle\":{\"seq\":4,\"host\":\"203.0.113.9\",\"port\":27960,\"instanceId\":\"i\",\"campaignId\":\"c\"," +
                "\"scene\":\"s\",\"name\":\"Ana#2\",\"generation\":\"g\",\"terrainCentre\":[1.5,-2]}}");
            JObject battle = session.PendingBattle();
            Check("battle offered", 4, battle != null ? battle.Value<int>("seq") : -1);
            BattleTicket ticket = session.Enter(battle);
            Check("battle ticket", "203.0.113.9:27960 i c s Ana#2 g 1.5,-2 4",
                  ticket.Host + ":" + ticket.Port + " " + ticket.InstanceId + " " + ticket.CampaignId + " " + ticket.Scene + " "
                  + ticket.Name + " " + ticket.Generation + " " + ticket.CentreX + "," + ticket.CentreZ + " " + ticket.Seq);
            Check("the same battle is not offered again", null, session.PendingBattle());
            session.Left();
            JObject leaves = server.Last.Body;
            Check("leaving says which battle", "left 4", leaves.Value<string>("action") + " " + leaves.Value<int>("seq"));
            server.Answer(server.Calls.Count - 1, 200, "{\"phase\":\"active\",\"battle\":null}");

            // An answer for an older session is dropped; the server ending the session is reported.
            clock += 10;
            session.Tick();
            int stale = server.Calls.Count - 1;
            session.End();
            Check("leave sent with the token", "http://lobby:1/promod/leave t1", server.Last.Url + " " + server.Last.Session);
            Check("session over", null, session.Token);
            server.Answer(stale, 200, "{\"phase\":\"waiting\"}");
            Check("an older session's answer is dropped", null, session.State);
            session.Join("http://lobby:1", "lobby:1", plain, e => joinError = e);
            server.Answer(server.Calls.Count - 1, 200, "{\"ok\":true,\"token\":\"t2\",\"name\":\"Ana\"}");
            clock += 10;
            session.Tick();
            server.Answer(server.Calls.Count - 1, 401, "{\"ok\":false,\"code\":\"session\",\"error\":\"join the server first\"}");
            Check("the server ending the session is reported", "The server ended the session (join the server first).",
                  ended.Count == 1 ? ended[0] : "count " + ended.Count);
        }

        // -- against a real lobby (--lobby URL --admin URL) -------------------------

        private sealed class Wire
        {
            private static readonly HttpClient Client = new HttpClient { Timeout = TimeSpan.FromSeconds(8) };
            private readonly Queue<Action> done = new Queue<Action>();
            public int Out;

            public void Post(string url, JObject body, string session, LobbySession.Answer answer)
            {
                Interlocked.Increment(ref Out);
                var request = new HttpRequestMessage(HttpMethod.Post, url)
                {
                    Content = new StringContent(body.ToString(Newtonsoft.Json.Formatting.None), Encoding.UTF8, "application/json"),
                };
                if (session != null) request.Headers.Add(LobbySession.SessionHeader, session);
                Client.SendAsync(request).ContinueWith(task =>
                {
                    int status = 0;
                    JObject reply = null;
                    string error;
                    if (task.IsFaulted || task.IsCanceled) error = task.Exception != null ? task.Exception.GetBaseException().Message : "timeout";
                    else
                    {
                        status = (int)task.Result.StatusCode;
                        LobbySession.Interpret(status, task.Result.Content.ReadAsStringAsync().Result, out reply, out error);
                    }
                    lock (done) done.Enqueue(() => answer(reply, error, status));
                    Interlocked.Decrement(ref Out);
                });
            }

            // One frame's deliveries, on this thread, as Http.Deliver does.
            public void Deliver()
            {
                Action[] ready;
                lock (done) { ready = done.ToArray(); done.Clear(); }
                foreach (Action answer in ready) answer();
            }

            public static byte[] Get(string url)
            {
                using (HttpResponseMessage response = Client.GetAsync(url).Result)
                {
                    if ((int)response.StatusCode != 200) return null;
                    return response.Content.ReadAsByteArrayAsync().Result;
                }
            }

            public static JObject Admin(string url, string token, JObject command)
            {
                using (var request = new HttpRequestMessage(HttpMethod.Post, url) { Content = new StringContent(command.ToString(), Encoding.UTF8, "application/json") })
                {
                    // The admin port takes only requests carrying the host's state/admin.token.
                    if (token != null) request.Headers.Add("X-Promod-Admin", token);
                    using (HttpResponseMessage response = Client.SendAsync(request).Result)
                        return JObject.Parse(response.Content.ReadAsStringAsync().Result);
                }
            }
        }

        private sealed class Player
        {
            public string Label;
            public int Team;
            public LobbySession Session;
            public BattleTicket Ticket;
            public JObject Equipment;
            public string EndedWhy;
            public string Acted;
        }

        private static int Live(string lobby, string admin, string adminToken)
        {
            var wire = new Wire();
            var clock = Clock();
            var players = new List<Player>();
            foreach (var (label, team) in new[] { ("Ana", 0), ("Bea", 1) })
            {
                var player = new Player { Label = label, Team = team };
                player.Session = new LobbySession(wire.Post, clock);
                player.Session.EquipmentReplied = (reply, asked) => player.Equipment = reply;
                player.Session.Ended = why => player.EndedWhy = why;
                player.Session.StateReplied = reply => Play(player, reply);
                string joinError = "no answer";
                bool answered = false;
                player.Session.Join(lobby, lobby, LobbySession.JoinBody(label, 0, "client-test-" + label + "-key-0000", new JObject(), null, null, null),
                                    e => { joinError = e; answered = true; });
                Pump(wire, () => answered, 10);
                Check(label + " joins through the client's code", null, joinError);
                Check(label + "'s name", label, player.Session.Name);
                player.Session.Act("seat", new JObject { ["team"] = team });
                players.Add(player);
            }
            string phases = string.Empty;
            bool handedOff = Pump(wire, () =>
            {
                foreach (Player player in players)
                {
                    player.Session.Tick();
                    string phase = player.Session.State != null ? player.Session.State.Value<string>("phase") : null;
                    if (player.Label == "Ana" && phase != null && !phases.EndsWith(" " + phase)) phases += " " + phase;
                    JObject battle = player.Session.PendingBattle();
                    if (battle != null && player.Ticket == null) player.Ticket = player.Session.Enter(battle);
                }
                return players.TrueForAll(p => p.Ticket != null);
            }, 240);
            Console.WriteLine("phases seen:" + phases);
            Check("both captains handed a battle", true, handedOff);
            foreach (Player player in players)
            {
                BattleTicket t = player.Ticket;
                if (t == null) continue;
                Check(player.Label + ": battle host and port", true, !string.IsNullOrEmpty(t.Host) && t.Port > 0);
                Check(player.Label + ": battle password parts", true, !string.IsNullOrEmpty(t.InstanceId) && !string.IsNullOrEmpty(t.CampaignId));
                Check(player.Label + ": named in the battle as in the lobby", player.Session.Name, t.Name);
                Check(player.Label + ": the hand-off is not offered again", null, player.Session.PendingBattle());
                Check(player.Label + ": equipment reply reached the panel", true, player.Equipment != null && player.Equipment["equipment"] != null);
            }
            Check("both captains in the same battle", true, players[0].Ticket != null && players[1].Ticket != null
                  && players[0].Ticket.Port == players[1].Ticket.Port && players[0].Ticket.Generation == players[1].Ticket.Generation);

            // The arena pack, fetched as the client does, from the server joined.
            string sha = players[0].Session.ArenaSha;
            Check("the joined server names its arena pack", true, !string.IsNullOrEmpty(sha));
            if (!string.IsNullOrEmpty(sha))
            {
                string folder = Path.Combine(Path.GetTempPath(), "promod-live-cache-" + Guid.NewGuid().ToString("N"));
                try
                {
                    int downloads = 0;
                    string loadError = "not loaded";
                    var cache = new ArenaCache(folder, (url, max, done) => { downloads++; byte[] data = Wire.Get(url); done(data, data == null ? "HTTP error" : null); },
                        data =>
                        {
                            using (var archive = new ZipArchive(new MemoryStream(data)))
                                ArenaPack.Decode(name =>
                                {
                                    ZipArchiveEntry entry = archive.GetEntry(name);
                                    if (entry == null) throw new InvalidDataException(name + " missing");
                                    using (Stream s = entry.Open()) using (var copy = new MemoryStream()) { s.CopyTo(copy); return copy.ToArray(); }
                                });
                            loadError = null;
                            return null;
                        }, () => 0);
                    Check("the joined server's arena pack downloads and decodes", true, cache.Ready(players[0].Session.Url, sha));
                    Check("arena pack loaded", null, loadError);
                    Check("second captain's client: from the cache", true, new ArenaCache(folder, (u, m, d) => { downloads++; d(null, "no"); }, d => null, () => 0).Ready(players[1].Session.Url, sha));
                    Check("one download for both", 1, downloads);
                }
                finally { if (Directory.Exists(folder)) Directory.Delete(folder, true); }
            }

            // A kick: the server ends Ana's session, and her client says so.
            JObject kicked = Wire.Admin(admin, adminToken, new JObject { ["action"] = "kick", ["who"] = "Ana" });
            Check("admin kick", true, kicked.Value<bool>("ok"));
            Pump(wire, () => { players[0].Session.Tick(); return players[0].EndedWhy != null; }, 10);
            Check("a kicked client is told", true, players[0].EndedWhy != null && players[0].EndedWhy.StartsWith("The server ended the session"));

            // Leaving: the server forgets Bea's session.
            string token = players[1].Session.Token, url = players[1].Session.Url;
            players[1].Session.End();
            Pump(wire, () => wire.Out == 0, 10);
            int status = -1;
            wire.Post(url + "/promod/call", new JObject(), token, (b, e, s) => status = s);
            Pump(wire, () => status != -1, 10);
            Check("after leaving, the old session is refused", 401, status);
            Console.WriteLine(checks + " checks, " + failures + " failed");
            return failures == 0 ? 0 : 1;
        }

        // What the panel's buttons would send: the first offered ban, pick or
        // claim, the equipment of a drafted hull, then ready.
        private static void Play(Player player, JObject state)
        {
            JObject draft = state["draft"] as JObject;
            if (draft == null) return;
            // An action's answer is the state after it, so acting on every
            // state that shows our turn sends each turn once.
            string turn = draft.Value<bool>("youBan") ? "ban" : draft.Value<bool>("youPick") ? "pick" : draft.Value<bool>("youClaim") ? "claim" : null;
            if (turn != null)
            {
                string hull = null;
                if (turn == "ban") hull = (string)draft["banOptions"][0];
                else if (turn == "pick") hull = (string)draft["legalPicks"][0];
                else
                {
                    JObject mine = (JObject)draft["teams"][player.Team];
                    JObject claims = mine["claims"] as JObject ?? new JObject();
                    foreach (JToken pick in (JArray)mine["picks"])
                        if (claims[(string)pick] == null) { hull = (string)pick; break; }
                }
                player.Session.Act(turn, new JObject { ["hull"] = hull });
            }
            if (state.Value<string>("phase") == "loadout" && !draft.Value<bool>("choosing"))
            {
                JArray picks = draft["teams"] != null ? draft["teams"][player.Team]["picks"] as JArray : null;
                if (player.Equipment == null && picks != null && picks.Count > 0 && player.Acted != "equipment")
                {
                    player.Acted = "equipment";
                    player.Session.Act("equipment", new JObject { ["preset"] = picks[0] });
                }
                else if (player.Equipment != null && !draft.Value<bool>("ready") && player.Acted != "ready")
                {
                    player.Acted = "ready";
                    player.Session.Act("ready");
                }
            }
        }

        private static Func<double> Clock()
        {
            var watch = System.Diagnostics.Stopwatch.StartNew();
            return () => watch.Elapsed.TotalSeconds;
        }

        // Frames of 50 ms until done() or the time is up.
        private static bool Pump(Wire wire, Func<bool> done, double seconds)
        {
            var watch = System.Diagnostics.Stopwatch.StartNew();
            while (watch.Elapsed.TotalSeconds < seconds)
            {
                wire.Deliver();
                if (done()) return true;
                Thread.Sleep(50);
            }
            return false;
        }
    }
}
