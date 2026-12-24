using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // The server of the Offline / LAN page: NAPromod/server (the installer
    // puts it there), run with its settings, careers and log in
    // NAPromod/local. It is told this game's process and stops with it, a
    // crash included; its battle server stops with it.
    internal sealed class LocalServer
    {
        private Process process;
        private readonly object gate = new object();
        private string reason;   // set by the process's reader threads

        internal string Address { get; private set; }    // 127.0.0.1:port, where this game joins; null: not started
        internal string Shared { get; private set; }     // where friends join, address:port, one or more; null: no network
        internal string Copied { get; private set; }     // the one to send a friend
        internal string Password { get; private set; }
        internal bool Ready;       // it has answered

        private static string Home { get { return Path.Combine(Log.Folder, "server"); } }
        private static string Exe { get { return Path.Combine(Home, "promod-server.exe"); } }
        internal static bool Installed { get { return File.Exists(Exe); } }

        internal static List<LocalGame.Arena> Arenas()
        {
            return LocalGame.Arenas(File.ReadAllText(Path.Combine(Path.Combine(Home, "arenas"), "maps.json")));
        }

        // The rules the server comes with: rulesets/<name>/ruleset.json and the draft's.
        internal static JObject Ruleset(string name) { return JObject.Parse(File.ReadAllText(Path.Combine(Path.Combine(Path.Combine(Home, "rulesets"), name), "ruleset.json"))); }
        internal static JObject Draft() { return JObject.Parse(File.ReadAllText(Path.Combine(Path.Combine(Home, "data"), "draft_rules.json"))); }

        private static string Choices { get { return Path.Combine(Path.Combine(Log.Folder, "local"), "choices.json"); } }

        internal static void Load(LocalGame.Choices into)
        {
            try { if (File.Exists(Choices)) into.Load(File.ReadAllText(Choices)); }
            catch (Exception exception) { Log.Error("the saved Offline / LAN settings", exception); }
        }

        internal static void Save(LocalGame.Choices from)
        {
            try { Directory.CreateDirectory(Path.GetDirectoryName(Choices)); File.WriteAllText(Choices, from.Save(), new UTF8Encoding(false)); }
            catch (Exception exception) { Log.Error("saving the Offline / LAN settings", exception); }
        }

        internal bool Running
        {
            get
            {
                if (process == null) return false;
                try { return !process.HasExited; }
                catch (InvalidOperationException) { return false; }
            }
        }

        // Why it ended, as it said itself.
        internal string Reason { get { lock (gate) return reason; } }

        internal void Start(LocalGame.Choices choices, string player, int port, List<string> arenas)
        {
            Stop(); EndCheck();
            string folder = Path.Combine(Log.Folder, "local");
            Write(folder, choices, player, port, arenas);
            LogFile log = new LogFile(Path.Combine(folder, "server.log"));
            lock (gate) reason = null;
            var start = new ProcessStartInfo(Exe, "-c server.cfg --parent " + Process.GetCurrentProcess().Id)
            {
                WorkingDirectory = folder, UseShellExecute = false, CreateNoWindow = true,
                RedirectStandardOutput = true, RedirectStandardError = true,
            };
            var started = new Process { StartInfo = start };
            DataReceivedEventHandler said = delegate(object sender, DataReceivedEventArgs line)
            {
                if (line.Data == null) return;
                lock (gate)
                {
                    reason = LocalGame.Reason(line.Data) ?? reason;
                    try { log.Write(LogFile.OneLine(line.Data)); } catch (IOException) { }
                }
            };
            started.OutputDataReceived += said; started.ErrorDataReceived += said;
            started.Start();
            started.BeginOutputReadLine(); started.BeginErrorReadLine();
            process = started; Ready = false;
            Address = "127.0.0.1:" + port;
            string vpn;
            List<string> addresses = LocalGame.Addresses(out vpn);
            Shared = addresses.Count > 0 ? string.Join(", ", addresses.Select(each => each + ":" + port).ToArray()) : null;
            Copied = addresses.Count > 0 ? (vpn ?? addresses[0]) + ":" + port : null;
            Password = LocalGame.Value(choices.Password, LocalGame.PasswordLength);
            Log.Info("local server started: " + Address + (Shared != null ? ", on the network as " + Shared : ", no network") + ", process " + started.Id);
        }

        // The files the server reads.
        private static void Write(string folder, LocalGame.Choices choices, string player, int port, List<string> arenas, bool check = false)
        {
            Directory.CreateDirectory(folder);
            File.WriteAllText(Path.Combine(folder, "server.cfg"), LocalGame.Config(choices, player, port, arenas, Draft(), check), new UTF8Encoding(false));
            if (!LocalGame.OwnRules(choices)) return;
            // Under the shipped ruleset's own name: the server then lists what differs from it.
            string rules = Path.Combine(Path.Combine(folder, "rulesets"), choices.Base);
            Directory.CreateDirectory(rules);
            File.WriteAllText(Path.Combine(rules, "ruleset.json"), LocalRules.Document(Ruleset(choices.Base), choices.Rules, Draft()).ToString(), new UTF8Encoding(false));
        }

        private Process checking;

        // Asks the server, without starting a game, what these settings come
        // to; the answer goes to `done` on another thread.
        internal void Check(LocalGame.Choices choices, Action<LocalGame.Outcome> done)
        {
            EndCheck();
            string folder = Path.Combine(Log.Folder, LocalGame.CheckFolder);
            Write(folder, choices, "check", LocalGame.FirstPort, Arenas().ConvertAll(arena => arena.Id), true);
            var asked = new Process { StartInfo = new ProcessStartInfo(Exe, "-c server.cfg --check --parent " + Process.GetCurrentProcess().Id)
            {
                WorkingDirectory = folder, UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true,
            } };
            var said = new List<string>();
            int open = 2;   // the two streams
            DataReceivedEventHandler heard = delegate(object sender, DataReceivedEventArgs line)
            {
                lock (said)
                {
                    if (line.Data != null) { said.Add(line.Data); return; }
                    if (--open > 0) return;
                }
                done(LocalGame.Outcome.Read(said));
            };
            asked.OutputDataReceived += heard; asked.ErrorDataReceived += heard;
            asked.Start(); asked.BeginOutputReadLine(); asked.BeginErrorReadLine();
            checking = asked;
        }

        internal void EndCheck()
        {
            if (checking == null) return;
            try { if (!checking.HasExited) checking.Kill(); }
            catch (Exception exception) { Log.Error("ending the settings check", exception); }
            checking = null;
        }

        internal void Stop()
        {
            if (process == null) return;
            try { if (!process.HasExited) { process.Kill(); process.WaitForExit(3000); } }
            catch (Exception exception) { Log.Error("stopping the local server", exception); }
            process = null; Address = Shared = Copied = Password = null; Ready = false;
        }
    }
}
