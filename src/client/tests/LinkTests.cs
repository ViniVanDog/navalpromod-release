using System;
using System.Diagnostics;
using System.IO;
using Newtonsoft.Json.Linq;
using Promod.Installer;
using Promod.LinkHandler;

namespace Promod.Client
{
    internal static partial class Program
    {
        // navalpromod:// server links: what a link may hold, the file the
        // handler leaves for the game, the Windows handler's checks, the
        // Linux handler script, the Linux registration, the dialog's place
        // among the browser's dialogs, and the refused join's code.
        private static void ServerLinks()
        {
            // A server address and nothing else.
            Check("link: host and port", "203.0.113.7:27961", JoinLink.Parse("navalpromod://203.0.113.7:27961"));
            Check("link: final slash (browsers add one)", "203.0.113.7:27961", JoinLink.Parse("navalpromod://203.0.113.7:27961/"));
            Check("link: default port", "play.example.org:27960", JoinLink.Parse("navalpromod://play.example.org"));
            Check("link: scheme and host any case", "play.example.org:5000", JoinLink.Parse("NavalPromod://Play.Example.ORG:5000"));
            Check("link: IPv6", "[2001:db8::7]:27960", JoinLink.Parse("navalpromod://[2001:db8::7]:27960"));
            Check("link: IPv6, no port", "[2001:db8::7]:27960", JoinLink.Parse("navalpromod://[2001:DB8::7]"));
            string[] refused =
            {
                null, "", "navalpromod:", "navalpromod://", "navalpromod:///", "navalpromod:203.0.113.7",
                "http://203.0.113.7:27960", "cod4x://203.0.113.7:28960", "navalpromod2://203.0.113.7",
                "navalpromod://user:secret@203.0.113.7:27960",            // no credentials, ever
                "navalpromod://203.0.113.7:27960?password=secret",        // no query
                "navalpromod://203.0.113.7:27960#secret",                 // no fragment
                "navalpromod://203.0.113.7:27960/join",                   // no path
                "navalpromod://203.0.113.7:27960//",
                "navalpromod://203.0.113.7:27960 -logFile C:\\x.txt",    // no space: a launch flag
                "navalpromod://203.0.113.7\" -batchmode \"",              // no quote
                "navalpromod://203.0.113.7%22%20-batchmode",              // no percent-escape
                "navalpromod://203.0.113.7:27960\n203.0.113.8",           // no new line
                "navalpromod://203.0.113.7;calc.exe", "navalpromod://203.0.113.7&calc", "navalpromod://203.0.113.7|calc",
                "navalpromod://$(id)", "navalpromod://`id`", "navalpromod://..\\..\\Windows",
                "navalpromod://C:/Windows/system32/calc.exe", "navalpromod://203.0.113.7:0", "navalpromod://203.0.113.7:65536",
                "navalpromod://203.0.113.7:", "navalpromod://203.0.113.7:+80", "navalpromod://203.0.113.7:123456",
                "navalpromod://203.0.113.7:80:81", "navalpromod://2001:db8::7", "navalpromod://[2001:db8::7%eth0]",
                "navalpromod://[203.0.113.7]", "navalpromod://[]", "navalpromod://-bad.example.org", "navalpromod://bad-.example.org",
                "navalpromod://a..b", "navalpromod://.example.org", "navalpromod://2130706433", "navalpromod://010.1.1.1",
                "navalpromod://256.1.1.1", "navalpromod://ex_ample.org", "navalpromod://exámple.org",
                "navalpromod://" + new string('a', 64) + ".org", "navalpromod://" + new string('a', 300),
            };
            foreach (string link in refused) Check("link refused: " + JoinLink.Shown(link), null, JoinLink.Parse(link));
            Check("link for an address", "navalpromod://203.0.113.7:27960", JoinLink.LinkFor("203.0.113.7"));
            Check("invite for an address", "https://navalpromod.org/join/#play.example.org:27961", JoinLink.InviteFor("Play.example.org:27961"));
            Check("no invite for a URL", null, JoinLink.InviteFor("http://203.0.113.7:27960/"));
            Check("local: private IPv4", true, JoinLink.LocalNetwork("192.168.1.20:27960"));
            Check("local: loopback", true, JoinLink.LocalNetwork("127.0.0.1"));
            Check("local: localhost", true, JoinLink.LocalNetwork("localhost:27960"));
            Check("local: IPv6 unique local", true, JoinLink.LocalNetwork("[fd00::1]:27960"));
            Check("local: public", false, JoinLink.LocalNetwork("203.0.113.7:27960"));
            Check("local: IPv4-mapped loopback", true, JoinLink.LocalNetwork("[::ffff:127.0.0.1]:27960"));
            Check("local: IPv4-mapped private", true, JoinLink.LocalNetwork("[::ffff:192.168.1.20]:27960"));
            Check("local: IPv4-mapped public", false, JoinLink.LocalNetwork("[::ffff:203.0.113.7]:27960"));
            Check("local: name", false, JoinLink.LocalNetwork("play.example.org"));

            // The file the handler leaves, as the game reads it.
            const long now = 1_800_000_000;
            string text = JoinLink.PendingText("203.0.113.7:27961", now);
            Check("pending text", "navalpromod-join 1\n1800000000\n203.0.113.7:27961\n", text);
            Check("pending: read back", "203.0.113.7:27961", JoinLink.ReadPending(text, now + 5));
            Check("pending: CRLF", "203.0.113.7:27961", JoinLink.ReadPending(text.Replace("\n", "\r\n"), now));
            Check("pending: no port (Linux handler)", "play.example.org:27960", JoinLink.ReadPending("navalpromod-join 1\n" + now + "\nplay.example.org\n", now));
            Check("pending: stale", null, JoinLink.ReadPending(text, now + JoinLink.PendingSeconds + 1));
            Check("pending: just in time", "203.0.113.7:27961", JoinLink.ReadPending(text, now + JoinLink.PendingSeconds));
            Check("pending: from the future", null, JoinLink.ReadPending(text, now - 61));
            Check("pending: no header", null, JoinLink.ReadPending("1800000000\n203.0.113.7\n", now));
            Check("pending: extra line", null, JoinLink.ReadPending(text + "--logFile\n", now));
            Check("pending: a password line", null, JoinLink.ReadPending("navalpromod-join 1\n" + now + "\n203.0.113.7\nsecret\n", now));
            Check("pending: a URL", null, JoinLink.ReadPending("navalpromod-join 1\n" + now + "\nhttp://203.0.113.7/\n", now));
            Check("pending: bad time", null, JoinLink.ReadPending("navalpromod-join 1\n-5\n203.0.113.7\n", now));
            Check("pending: too big", null, JoinLink.ReadPending(text + new string(' ', JoinLink.MaxPendingBytes), now));
            Check("pending: nothing", null, JoinLink.ReadPending(null, now));
            Check("pending text: not an address", null, JoinLink.PendingText("203.0.113.7 -batchmode", now));

            // The Windows handler's checks (without Windows).
            string copy = Path.Combine(Path.GetTempPath(), "promod-link-" + Guid.NewGuid().ToString("N"));
            string folder = Path.Combine(copy, "NAPromod");
            Directory.CreateDirectory(folder);
            try
            {
                string address, error;
                Check("handler: no copy", Handler.Outcome.NoCopy, Handler.Handle(new[] { "navalpromod://203.0.113.7" }, folder + Path.DirectorySeparatorChar, now, out address, out error));
                File.WriteAllText(Path.Combine(copy, "Client.exe"), "MZ");
                Check("handler: two arguments", Handler.Outcome.Refused, Handler.Handle(new[] { "navalpromod://203.0.113.7", "-batchmode" }, folder, now, out address, out error));
                Check("handler: none", Handler.Outcome.Refused, Handler.Handle(new string[0], folder, now, out address, out error));
                Check("handler: not a link", Handler.Outcome.Refused, Handler.Handle(new[] { "navalpromod://203.0.113.7?x=1" }, folder, now, out address, out error));
                Check("handler: nothing written for a refused link", false, File.Exists(Path.Combine(folder, JoinLink.PendingFile)));
                Check("handler: a link", Handler.Outcome.Written, Handler.Handle(new[] { "navalpromod://203.0.113.7:27961/" }, folder + Path.DirectorySeparatorChar, now, out address, out error));
                Check("handler: the address", "203.0.113.7:27961", address);
                Check("handler: the file", text, File.ReadAllText(Path.Combine(folder, JoinLink.PendingFile)));
                Check("handler: a second link replaces it", Handler.Outcome.Written, Handler.Handle(new[] { "navalpromod://play.example.org" }, folder, now, out address, out error));
                Check("handler: the second file", "play.example.org:27960", JoinLink.ReadPending(File.ReadAllText(Path.Combine(folder, JoinLink.PendingFile)), now));
                Check("handler: no staging file left", false, File.Exists(Path.Combine(folder, JoinLink.PendingFile + ".new")));
                File.Delete(Path.Combine(folder, JoinLink.PendingFile));

                // The Linux handler script, run by sh.
                if (!OperatingSystem.IsWindows() && File.Exists("/bin/sh"))
                {
                    string script = Path.Combine(folder, ProtocolLink.HandlerScript);
                    File.WriteAllText(script, ProtocolLink.Script());
                    string written = Path.Combine(folder, JoinLink.PendingFile);
                    foreach (string link in new[] { "navalpromod://203.0.113.7:27961/", "NAVALPROMOD://Play.Example.org", "navalpromod://[2001:db8::7]:27960" })
                    {
                        File.Delete(written);
                        Check("script: accepts " + link, 0, Sh(script, link));
                        string read = File.Exists(written) ? JoinLink.ReadPending(File.ReadAllText(written), JoinLink.UnixNow()) : null;
                        Check("script: the game reads " + link, JoinLink.Parse(link), read);
                    }
                    foreach (string link in refused)
                    {
                        if (link == null) continue;
                        File.Delete(written);
                        int code = Sh(script, link);
                        string read = File.Exists(written) ? JoinLink.ReadPending(File.ReadAllText(written), JoinLink.UnixNow()) : null;
                        // The script's own check is looser than the game's in two ways (numbers
                        // as names, long labels); the game refuses those when it reads the file.
                        Check("script: nothing the game takes for " + JoinLink.Shown(link), null, read);
                        if (link.IndexOfAny(new[] { ' ', '"', '%', '\n', ';', '&', '|', '$', '`', '?', '#', '@', '\\' }) >= 0)
                            Check("script refuses " + JoinLink.Shown(link), true, code != 0 && !File.Exists(written));
                    }
                    Check("script: two arguments", 2, Sh(script, "navalpromod://203.0.113.7", "x"));
                }

                // The Linux registration, in a home of its own.
                if (OperatingSystem.IsLinux())
                {
                    string home = Path.Combine(copy, "home");
                    string data = Environment.GetEnvironmentVariable("XDG_DATA_HOME"), config = Environment.GetEnvironmentVariable("XDG_CONFIG_HOME");
                    Environment.SetEnvironmentVariable("XDG_DATA_HOME", Path.Combine(home, "data"));
                    Environment.SetEnvironmentVariable("XDG_CONFIG_HOME", Path.Combine(home, "config"));
                    try
                    {
                        string line = ProtocolLink.Install(copy);
                        string desktop = Path.Combine(home, "data", "applications", ProtocolLink.DesktopFile);
                        Check("linux: desktop entry", true, File.Exists(desktop));
                        Check("linux: script executable", true, (File.GetUnixFileMode(Path.Combine(folder, ProtocolLink.HandlerScript)) & UnixFileMode.UserExecute) != 0);
                        Check("linux: handles the scheme", true, File.ReadAllText(desktop).Contains("MimeType=x-scheme-handler/navalpromod;"));
                        Check("linux: refresh keeps it", true, ProtocolLink.Refresh(copy).StartsWith("Server links: navalpromod://"));
                        string mime = Path.Combine(home, "config", "mimeapps.list");
                        Check("linux: default handler", true, File.Exists(mime) && File.ReadAllText(mime).Contains("x-scheme-handler/navalpromod=" + ProtocolLink.DesktopFile));
                        Check("linux: removed", "Server links no longer go to this copy.", ProtocolLink.Remove(copy));
                        Check("linux: desktop entry gone", false, File.Exists(desktop));
                        if (line == null) Check("linux: install line", "a line", line);
                    }
                    finally
                    {
                        Environment.SetEnvironmentVariable("XDG_DATA_HOME", data);
                        Environment.SetEnvironmentVariable("XDG_CONFIG_HOME", config);
                    }
                }
            }
            finally { Directory.Delete(copy, true); }

            // Desktop entries quote paths; mimeapps.list keeps its other lines.
            Check("desktop quote", "\"/home/a b/\\$x/100%%/q\\\"/NAPromod/promod-join.sh\"", ProtocolLink.DesktopQuote("/home/a b/$x/100%/q\"/NAPromod/promod-join.sh"));
            Check("mimeapps: new file", "[Default Applications]\nx-scheme-handler/navalpromod=navalpromod-join.desktop\n", ProtocolLink.MimeApps(""));
            Check("mimeapps: kept and replaced",
                  "[Added Associations]\ntext/plain=a.desktop\n[Default Applications]\nx-scheme-handler/navalpromod=navalpromod-join.desktop\nx-scheme-handler/http=b.desktop\n",
                  ProtocolLink.MimeApps("[Added Associations]\ntext/plain=a.desktop\n[Default Applications]\nx-scheme-handler/http=b.desktop\nx-scheme-handler/navalpromod=old.desktop\n"));
            Check("windows command", "\"C:\\Games\\NavalPromod\\NAPromod\\promod-join.exe\" \"%1\"", ProtocolLink.Command("C:\\Games\\NavalPromod\\NAPromod\\promod-join.exe"));

            // The dialog: after turning automatic updates on, before a release.
            Check("dialog: a link before a release", BrowserDialog.JoinLink, BrowserRules.Due(false, true, "0.2.0", Offer.Notice, null, false));
            Check("dialog: confirm auto before a link", BrowserDialog.ConfirmAuto, BrowserRules.Due(true, true, "0.2.0", Offer.Notice, null, false));
            Check("dialog: a link alone", BrowserDialog.JoinLink, BrowserRules.Due(false, true, null, Offer.None, null, false));

            // A refused join keeps its code (the dialog asks for the password again).
            JObject answer = null;
            LobbySession session = new LobbySession(
                delegate(string url, JObject body, string token, LobbySession.Answer reply) { reply(answer, answer.Value<string>("error"), 403); },
                delegate { return 0f; });
            answer = new JObject { ["ok"] = false, ["code"] = "password", ["error"] = "wrong server password" };
            string refusal = null;
            session.Join("http://203.0.113.7:27960", "203.0.113.7:27960", new JObject(), delegate(string error) { refusal = error; });
            Check("join refused: error", "wrong server password", refusal);
            Check("join refused: code", "password", session.RefusalCode);
            answer = new JObject { ["ok"] = false, ["error"] = "the server is full" };
            session.Join("http://203.0.113.7:27960", "203.0.113.7:27960", new JObject(), delegate(string error) { refusal = error; });
            Check("join refused: no code", null, session.RefusalCode);
        }

        private static int Sh(string script, params string[] arguments)
        {
            ProcessStartInfo start = new ProcessStartInfo("/bin/sh") { UseShellExecute = false, RedirectStandardError = true, RedirectStandardOutput = true };
            start.ArgumentList.Add(script);
            foreach (string argument in arguments) start.ArgumentList.Add(argument);
            // No pop-ups on the desktop of whoever runs the tests: a notify-send that does nothing comes first.
            string quiet = Path.Combine(Path.GetDirectoryName(script), "quiet"), stub = Path.Combine(quiet, "notify-send");
            if (!File.Exists(stub))
            {
                Directory.CreateDirectory(quiet);
                File.WriteAllText(stub, "#!/bin/sh\nexit 0\n");
                File.SetUnixFileMode(stub, UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute);
            }
            start.Environment["PATH"] = quiet + ":/usr/bin:/bin";
            using (Process process = Process.Start(start))
            {
                process.StandardError.ReadToEnd();
                process.WaitForExit();
                return process.ExitCode;
            }
        }
    }
}
