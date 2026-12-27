using System;
using Newtonsoft.Json.Linq;
using System.Diagnostics;
using System.Net;
using System.Net.Sockets;
using E = Promod.Client.Rules.EscapeTarget;
using L = Promod.Client.Rules.LeaveAction;

namespace Promod.Client
{
    internal static partial class Program
    {
        private static int failures, checks;

        private static void Check<T>(string what, T expected, T actual)
        {
            checks++;
            if (Equals(expected, actual)) return;
            failures++;
            Console.WriteLine("FAIL " + what + ": expected " + expected + ", got " + actual);
        }

        private static int Main(string[] args)
        {
            // --lobby http://127.0.0.1:PORT --admin http://127.0.0.1:ADMINPORT [--admin-token TOKEN]:
            // the client's lobby traffic against a running lobby (server/tools/client_session.py).
            if ((args.Length == 4 || (args.Length == 6 && args[4] == "--admin-token")) && args[0] == "--lobby" && args[2] == "--admin")
                return Live(args[1], args[3], args.Length == 6 ? args[5] : null);
            if (args.Length == 5 && args[0] == "--local-config") { PrintLocalConfig(args); return 0; }
            if (args.Length == 1 && args[0] == "--local-options") { PrintLocalOptions(); return 0; }
            if (args.Length == 3 && args[0] == "--local-random") { PrintLocalRandom(args); return 0; }
            if (args.Length == 4 && args[0] == "--local-rules") { PrintLocalRules(args); return 0; }
            Escape();
            Local();
            LocalSettings();
            LanGames();
            Leave();
            Countdown();
            ServerUrl();
            Ping();
            ArenaDecoding();
            ShippedArenas();
            PackWithoutHeightMap();
            VotePictures();
            ArenaCaching();
            LandFromGame();
            LandSending();
            LandOfTheRealGame();
            SessionRules();
            FitsKeptAndLeaving();
            CareersHeld();
            CardsAndSeats();
            ProfileKeeping();
            OfficialSet();
            GameBuildAndCopy();
            ServerInfoAndRules();
            BattleSizes();
            UpdateManifests();
            BrowserDecisions();
            Languages();
            InputChecks();
            TlsChecks();
            ItemChecks();
            ProtonLauncher();
            ServerLinks();
            DemoFiles();
            DemoFolder();
            DemoLooks();
            DemoSecrets();
            DemoDisk();
            DemoSeals();
            DemoSigned();
            DemoNotaries();
            DemoHeavy();
            DemoAims();
            LoadoutSpeed();
            HostileServer();
            Console.WriteLine(checks + " checks, " + failures + " failed");
            return failures == 0 ? 0 : 1;
        }

        // Esc: the game menu while the ship sails, the Promod panel after.
        private static void Escape()
        {
            Check("a connection closed in the draft: the round is over", true, Rules.RoundOver("draft-picks", false));
            JArray vote = JArray.Parse(@"[{""set"":""line"",""map"":""a"",""votes"":0},{""set"":""coastal"",""map"":""a"",""votes"":0}]");
            string before = Rules.VoteKey("map", vote); vote[0]["votes"] = 3;
            Check("a vote cast keeps the cards", before, Rules.VoteKey("map", vote));
            vote[0]["map"] = "b";
            Check("another choice makes new cards", false, before == Rules.VoteKey("map", vote));
            Check("the vote on the map after the one on the set makes new cards", false, Rules.VoteKey("set", vote) == Rules.VoteKey("map", vote));
            Check("no vote, no cards", "", Rules.VoteKey(null, vote));
            Check("on the scoreboard", true, Rules.RoundOver("intermission", false));
            Check("while the next battle loads", true, Rules.RoundOver("loading", false));
            Check("the next battle is offered", true, Rules.RoundOver("active", true));
            Check("in the running battle: really lost", false, Rules.RoundOver("active", false));
            Check("no word from the server yet", false, Rules.RoundOver(null, false));
            Check("not a Promod battle", E.GameMenu, Rules.Escape(false, "active", true, true));
            Check("sailing", E.GameMenu, Rules.Escape(true, "active", true, true));
            Check("server alive, game says sunk", E.PromodPanel, Rules.Escape(true, "active", true, false));
            Check("server says lost", E.PromodPanel, Rules.Escape(true, "active", false, true));
            Check("no slot (spectator)", E.PromodPanel, Rules.Escape(true, "active", null, true));
            Check("results screen", E.PromodPanel, Rules.Escape(true, "results", true, true));
            Check("no state yet", E.PromodPanel, Rules.Escape(true, null, null, false));
        }

        // The game menu's Leave leaves the server; other leaves keep it.
        private static void Leave()
        {
            Check("game menu Leave", L.LeaveServer, Rules.Leave(true, true));
            Check("round end / panel / lost connection", L.BackToLobby, Rules.Leave(true, false));
            Check("no session", L.MenuOnly, Rules.Leave(false, true));
            Check("no session, HUD", L.MenuOnly, Rules.Leave(false, false));
            // A rejoin: the server says in battle, the game shows the lobby, which must stay.
            Check("rejoined, not in the battle yet: the lobby stays", false, Rules.InBattle(true, false));
            Check("in the battle", true, Rules.InBattle(true, true));
            Check("the battle over on the server", false, Rules.InBattle(false, true));
            Check("no team yet: the team pick page", true, Rules.PicksTeam(false, false, "active"));
            Check("sunk, back without a seat: the round's page (take over a bot)", false, Rules.PicksTeam(false, true, "active"));
            Check("the round over, no seat: the team pick page", true, Rules.PicksTeam(false, true, "intermission"));
            Check("seated: never the team pick page", false, Rules.PicksTeam(true, false, "waiting"));
            Func<string, string, string, string> bots = (phase, own, first) => string.Join(",", Rules.BotsForNewcomer(JObject.Parse(
                "{phase:'" + phase + "',ownSlot:" + own + ",slots:[" + first + ",{slot:1,team:0,bot:true,alive:true},{slot:5,team:1,bot:true,alive:true},"
                + "{slot:6,team:1,bot:true,alive:false},{slot:7,team:1,bot:true,alive:true,commander:'Bea'}]}")).ConvertAll(s => s.ToString()).ToArray());
            const string player = "{slot:0,team:0,bot:false,alive:true}", bot = "{slot:0,team:0,bot:true,alive:true}";
            Check("a newcomer takes a living bot of the team with fewer players", "5", bots("active", "null", player));
            Check("no players yet: either team's", "0,1,5", bots("active", "null", bot));
            Check("no bot for a captain of the round", "", bots("active", "0", player));
            Check("none before the battle runs", "", bots("loading", "null", player));
        }

        private static void Countdown()
        {
            Check("counts down", 15.0, Rules.Countdown(20, 5));
            Check("stops at zero", 0.0, Rules.Countdown(3, 5));
            Check("clock skew ignored", 10.0, Rules.Countdown(10, -1));
            Check("clock 0", "00:00", Rules.Clock(0));
            Check("clock rounds down", "00:59", Rules.Clock(59.9));
            Check("clock minutes", "01:01", Rules.Clock(61));
            Check("clock loadout", "03:00", Rules.Clock(180));
            Check("clock negative", "00:00", Rules.Clock(-3));
        }

        private static void ServerUrl()
        {
            Check("bare host", "http://navalpromod.org:27960", Rules.ServerUrl("navalpromod.org", 27960));
            Check("host:port", "http://203.0.113.148:28000", Rules.ServerUrl(" 203.0.113.148:28000 ", 27960));
            Check("http:// and slash", "http://example.net:27960", Rules.ServerUrl("http://example.net:27960/", 27960));
            Check("empty", null, Rules.ServerUrl("  ", 27960));
            Check("null", null, Rules.ServerUrl(null, 27960));
            Check("port 0", null, Rules.ServerUrl("host:0", 27960));
            Check("port too big", null, Rules.ServerUrl("host:70000", 27960));
        }

        // The browser's ping is a TCP connect: a listening port answers,
        // a closed one gives no ping.
        private static void Ping()
        {
            TcpListener open = new TcpListener(IPAddress.Loopback, 0);
            open.Start();
            int openPort = ((IPEndPoint)open.LocalEndpoint).Port;
            TcpListener closed = new TcpListener(IPAddress.Loopback, 0);
            closed.Start();
            int closedPort = ((IPEndPoint)closed.LocalEndpoint).Port;
            closed.Stop();
            float up = float.NaN, down = float.NaN;
            Promod.Client.Ping.Measure("http://127.0.0.1:" + openPort, delegate(float ms) { up = ms; });
            Promod.Client.Ping.Measure("http://127.0.0.1:" + closedPort, delegate(float ms) { down = ms; });
            Stopwatch clock = Stopwatch.StartNew();
            while ((float.IsNaN(up) || float.IsNaN(down)) && clock.ElapsedMilliseconds < 10000)
            {
                Promod.Client.Ping.Deliver();
                System.Threading.Thread.Sleep(10);
            }
            open.Stop();
            Check("open port answers", true, up >= 0 && up < 1000);
            Check("closed port gives no ping", true, down < 0);
        }
    }
}
