using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Net;
using System.Text.RegularExpressions;

namespace Promod.Client
{
    // The Offline / LAN page: the server.cfg it writes and what it picks.
    // server/tools/e2e_local.py starts the real server with these files.
    internal static partial class Program
    {
        private const string LocalMaps = @"{""maps"":[{""id"":""santos@line"",""name"":""Santos"",""enabled"":true},{""id"":""santos@coastal"",""name"":""Santos"",""enabled"":true},
            {""id"":""recife@line"",""name"":""Recife""},{""id"":""off@line"",""name"":""Off"",""enabled"":false},{""name"":""no id""}]}";

        private static void Local()
        {
            List<LocalGame.Arena> arenas = LocalGame.Arenas(LocalMaps);
            Check("local: enabled maps only", "santos@line,santos@coastal,recife@line", string.Join(",", arenas.Select(arena => arena.Id)));
            Check("local: each map named once", "Santos,Recife", string.Join(",", LocalGame.MapNames(arenas)));
            Check("local: any map, any ships", 3, LocalGame.Chosen(arenas, LocalGame.AnyMap, "").Count);
            Check("local: one map and set", "santos@coastal", string.Join(",", LocalGame.Chosen(arenas, "Santos", "coastal")));
            Check("local: a map without that set", 0, LocalGame.Chosen(arenas, "Recife", "coastal").Count);

            // The very file the installer puts beside the game.
            string shipped = Path.Combine(Environment.GetEnvironmentVariable("PROMOD_ARENAS") ?? "", "maps.json");
            if (!File.Exists(shipped)) Console.WriteLine("skip: shipped maps.json (no PROMOD_ARENAS folder)");
            else
            {
                List<LocalGame.Arena> real = LocalGame.Arenas(File.ReadAllText(shipped));
                Check("local: the shipped maps are read", true, real.Count >= 10);
                foreach (string set in LocalGame.Sets) Check("local: shipped maps for \"" + set + "\"", true, LocalGame.Chosen(real, LocalGame.AnyMap, set).Count > 0);
            }

            var all = new List<string> { "santos@line", "recife@line" };
            var mine = new LocalGame.Choices { Bots = false, Password = "secret" };
            string game = LocalGame.Config(mine, "Ana", 27980, all);
            Check("local: listens on this computer and its network, with or without one", "0.0.0.0", Setting(game, "bind"));
            Check("local: joins from this computer and private networks only, never the internet", "on", Setting(game, "network_only"));
            Check("local: no public address: each player gets the battle at the address they joined", "", Setting(game, "public_ip"));
            Check("local: the password, optional", "secret", Setting(game, "password"));
            Check("local: bots off when chosen", "off", Setting(game, "bots"));
            Check("local: the maps", "santos@line, recife@line", Setting(game, "maps"));
            string against = LocalGame.Config(new LocalGame.Choices(), "Ana", 27960, all);
            Check("local: bots by default", "fill", Setting(against, "bots"));
            Check("local: no password by default", "", Setting(against, "password"));
            Check("local: open to the network against bots too", "on", Setting(against, "network_only"));
            string offline = against, lan = game;

            // Never on a master, whatever is typed.
            string typed = "x\n[master]\nurls = http://master.navalpromod.org\r\n; #";
            string attacked = LocalGame.Config(new LocalGame.Choices { Password = typed }, typed, 27960, all);
            foreach (string file in new[] { offline, lan, attacked })
            {
                Check("local: one master section", 1, Regex.Matches(file, @"^\[master\]", RegexOptions.Multiline).Count);
                Check("local: no master, ever", "", string.Join("|", Regex.Matches(file, @"^urls *=(.*)$", RegexOptions.Multiline).Cast<Match>().Select(match => match.Groups[1].Value.Trim())));
                Check("local: does not update itself", "off", Setting(file, "auto"));
            }
            Check("local: a comment sign cannot cut a password", "a _b;c", LocalGame.Value(" a ;b;c ", 64));
            Check("local: nor start one", "_ab", LocalGame.Value("#ab", 64));

            Check("local: first port", 27960, LocalGame.FreePort(port => true));
            Check("local: next port when one is taken", 27980, LocalGame.FreePort(port => port != 27960));
            Check("local: the commands' port counts too", 27980, LocalGame.FreePort(port => port != 27969));
            Check("local: none free", 0, LocalGame.FreePort(port => false));
            using (var taken = new System.Net.Sockets.UdpClient(new IPEndPoint(IPAddress.Any, 0)))
                Check("local: a port in use is not free", false, LocalGame.PortFree(((IPEndPoint)taken.Client.LocalEndPoint).Port));
            Check("local: home network", "192.168.0.10", LocalGame.Usable(IPAddress.Parse("192.168.0.10")));
            foreach (string useless in new[] { "127.0.0.1", "169.254.3.4", "0.0.0.0", "fe80::1" })
                Check("local: not a network address: " + useless, null, LocalGame.Usable(IPAddress.Parse(useless)));
            Check("local: the server's reason", "santos@x is not an arena", LocalGame.Reason("2026-12-22 04:28:33,439 ERROR promod_server: santos@x is not an arena"));
            Check("local: other lines give none", null, LocalGame.Reason("2026-12-22 04:28:33,439 INFO promod_server: up"));
        }

        private static string Setting(string file, string key)
        {
            Match match = Regex.Match(file, "^" + key + @" *= *(.*)$", RegexOptions.Multiline);
            return match.Success ? match.Groups[1].Value.Trim() : null;
        }

        // promod-client-tests --local-config bots|nobots PORT PASSWORD MAP: for e2e_local.py.
        private static void PrintLocalConfig(string[] args)
        {
            Console.Write(LocalGame.Config(new LocalGame.Choices { Bots = args[1] == "bots", Password = args[3] }, "Ana", int.Parse(args[2]), new List<string> { args[4] }));
        }
    }
}
