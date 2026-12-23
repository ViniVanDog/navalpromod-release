using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Text;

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
        internal string Shared { get; private set; }     // this computer's network address:port for friends; null: no network
        internal string Password { get; private set; }
        internal bool Ready;       // it has answered

        private static string Home { get { return Path.Combine(Log.Folder, "server"); } }
        private static string Exe { get { return Path.Combine(Home, "promod-server.exe"); } }
        internal static bool Installed { get { return File.Exists(Exe); } }

        internal static List<LocalGame.Arena> Arenas()
        {
            return LocalGame.Arenas(File.ReadAllText(Path.Combine(Path.Combine(Home, "arenas"), "maps.json")));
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
            Stop();
            string folder = Path.Combine(Log.Folder, "local");
            Directory.CreateDirectory(folder);
            File.WriteAllText(Path.Combine(folder, "server.cfg"), LocalGame.Config(choices, player, port, arenas), new UTF8Encoding(false));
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
            string network = LocalGame.NetworkAddress();
            Shared = network != null ? network + ":" + port : null;
            Password = LocalGame.Value(choices.Password, LocalGame.PasswordLength);
            Log.Info("local server started: " + Address + (Shared != null ? ", on the network as " + Shared : ", no network") + ", process " + started.Id);
        }

        internal void Stop()
        {
            if (process == null) return;
            try { if (!process.HasExited) { process.Kill(); process.WaitForExit(3000); } }
            catch (Exception exception) { Log.Error("stopping the local server", exception); }
            process = null; Address = Shared = Password = null; Ready = false;
        }
    }
}
