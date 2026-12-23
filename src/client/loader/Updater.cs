using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Text;
using Newtonsoft.Json.Linq;
using UnityEngine;

namespace Promod.Client
{
    // Promod releases, from the master servers (GET /v1/release): checked at
    // start and every 6 hours outside battle. Every player sees "Promod X is
    // out" in the browser. With automatic updates on (NAPromod/update.json,
    // asked once by the installer; the browser's toggle changes it) the
    // release's installer is downloaded in the background and checked
    // against the signed manifest; the browser then asks "Install now?". It
    // never installs without that answer, and never during a battle.
    internal static class Updater
    {
        private const float CheckSeconds = 6 * 3600;
        private const int DownloadSeconds = 900;

        public static Release Latest { get; private set; }
        public static Offer Offer { get; private set; }
        public static string Status { get; private set; }    // what the browser shows under the notice
        public static bool Ready { get { return installer != null; } }
        public static bool Auto { get { return settings != null && settings.Auto; } }
        public static bool Postponed;                         // "Later": asked again at the next start
        // The last update did not install (the installer started the game again): shown on the server list.
        public static string LastFailure { get; private set; }
        private static bool failureRead;

        private static UpdateSettings settings;
        private static string installer;                      // the downloaded, checked installer
        private static string latestMaster;
        private static float nextCheck;
        private static bool downloading;
        private static int pending;
        private static Release bestThisCheck;
        private static string bestMaster;
        private static List<string> tickMasters;
        // The signed release moved the project's master to https:// (profile to be saved).
        public static bool MastersChanged;

        private static string SettingsPath { get { return Path.Combine(Log.Folder, "update.json"); } }
        private static string Copy { get { return Path.GetDirectoryName(Application.dataPath); } }

        // From Driver.Update: a check when one is due and the player is not in a battle.
        public static void Tick(List<string> masters)
        {
            tickMasters = masters;
            if (settings == null) settings = UpdateSettings.Parse(Read(SettingsPath));
            if (!failureRead)
            {
                failureRead = true;
                string why = UpdateChecks.TakeFailedNote(Path.Combine(Log.Folder, "update"));
                if (why != null)
                {
                    LastFailure = Lang.T("update.the_last_update_did_not", why);
                    Log.Info("the last update did not install: " + why);
                }
            }
            if (Time.unscaledTime < nextCheck || pending > 0 || PromodClient.InBattle()) return;
            nextCheck = Time.unscaledTime + CheckSeconds;
            bestThisCheck = null;
            foreach (string master in masters)
            {
                string url = Rules.MasterUrl(master);
                if (url == null) continue;
                pending++;
                Http.Get(url + "/v1/release", delegate(JObject body, string error, int status, float ms)
                {
                    pending--;
                    if (body != null && error == null) Consider(body, url);
                    if (pending == 0) Settle();
                });
            }
        }

        private static void Consider(JObject body, string master)
        {
            string why;
            Release release = UpdateChecks.Read(body.Value<string>("manifest"), body.Value<string>("signature"),
                                                ReleaseKey.Modulus, ReleaseKey.Exponent, out why);
            if (release == null)
            {
                Log.Info("update check " + master + ": " + why);
                return;
            }
            if (UpdateChecks.OlderThan(release, Version.Text))
            {
                Log.Info("update check " + master + ": release " + release.Version + " is older than this client (" + Version.Text + "); not used");
                return;
            }
            if (bestThisCheck == null || UpdateChecks.IsNewer(release.Version, bestThisCheck.Version))
            {
                bestThisCheck = release;
                bestMaster = master;
            }
        }

        private static void Settle()
        {
            if (bestThisCheck == null) return;
            // An older signed release than one already seen this run (a master replaying it)
            // takes back neither the official list nor the key pins.
            if (!UpdateChecks.Replaces(Latest, bestThisCheck))
            {
                Log.Info("update check: release " + bestThisCheck.Version + " is older than " + Latest.Version + "; kept " + Latest.Version);
                return;
            }
            bool changed = Latest == null || bestThisCheck.Version != Latest.Version;
            Latest = bestThisCheck;
            latestMaster = bestMaster;
            if (UpdateChecks.ApplyTls(Latest, Http.Book, tickMasters))
            {
                MastersChanged = true;
                Log.Info("master server moved to " + Latest.Master + " (the signed release names it)");
            }
            Decide();
            if (changed && Offer != Offer.None)
                Log.Info("Promod " + Latest.Version + " is out (this client: " + Version.Text + "), offer " + Offer);
        }

        private static void Decide()
        {
            Offer = UpdateChecks.Decide(Latest, Version.Text, GameFiles.Build, Auto);
            switch (Offer)
            {
                case Offer.Notice:
                    Status = Auto ? Lang.T("update.download_it_from_the_project") : null;
                    break;
                case Offer.Reinstall:
                    Status = Lang.T("update.it_needs_a_new_copy");
                    break;
                case Offer.Install:
                    Download();
                    break;
                default:
                    Status = null;
                    break;
            }
        }

        private static void Download()
        {
            ReleaseFile file = Latest.Files[UpdateChecks.InstallerName];
            string folder = Path.Combine(Log.Folder, "update");
            string path = Path.Combine(folder, "promod-install-" + Latest.Version + ".exe");
            if (installer == path) return;
            if (File.Exists(path) && UpdateChecks.Matches(file, File.ReadAllBytes(path)))
            {
                installer = path;
                Status = null;
                return;
            }
            if (downloading) return;
            List<string> sources = UpdateChecks.Sources(Latest, UpdateChecks.InstallerName, latestMaster);
            if (sources.Count == 0) return;
            downloading = true;
            Status = Lang.T("update.downloading_the_update");
            Fetch(Latest.Version, file, sources, 0, folder, path);
        }

        // One source after another: the signed release's own address for the
        // installer (a GitHub release), then the master. Any failure, or bytes
        // that do not match the signed size and sha256, moves to the next.
        private static void Fetch(string version, ReleaseFile file, List<string> sources, int at, string folder, string path)
        {
            string source = sources[at];
            // The master's own address is checked as the master; the release's
            // file host by the bytes alone.
            bool published = latestMaster == null || source != latestMaster + "/v1/download/" + UpdateChecks.InstallerName;
            // Held to the signed size.
            Http.GetBytes(source, file.Size, delegate(byte[] data, string error)
            {
                if (Latest == null || Latest.Version != version) { downloading = false; return; }
                if (error != null || !UpdateChecks.Matches(file, data))
                {
                    string why = error ?? Lang.T("update.it_does_not_match_the");
                    if (at + 1 < sources.Count)
                    {
                        Log.Info("update download from " + source + ": " + why + "; trying " + sources[at + 1]);
                        Fetch(version, file, sources, at + 1, folder, path);
                        return;
                    }
                    downloading = false;
                    Status = Lang.T("update.the_download_failed_trying_again", why);
                    Log.Info("update download: " + Status);
                    return;
                }
                downloading = false;
                try
                {
                    Directory.CreateDirectory(folder);
                    foreach (string old in Directory.GetFiles(folder, "promod-install-*.exe")) File.Delete(old);
                    File.WriteAllBytes(path, data);
                    installer = path;
                    Status = null;
                    Log.Info("update " + version + " downloaded from " + source + " and checked: " + path);
                }
                catch (Exception exception)
                {
                    Status = Lang.T("update.the_update_could_not_be", exception.Message);
                    Log.Error("update save", exception);
                }
            }, DownloadSeconds, true, published);
        }

        // The browser's toggle.
        public static void SetAuto(bool on)
        {
            if (settings == null) settings = UpdateSettings.Parse(Read(SettingsPath));
            if (settings.Auto == on && settings.Asked) return;
            settings.Auto = on;
            settings.Asked = true;
            try { File.WriteAllText(SettingsPath, settings.ToJson(), new UTF8Encoding(false)); }
            catch (Exception exception) { Log.Error("update.json", exception); }
            Log.Info("automatic updates " + (on ? "on" : "off"));
            if (Latest != null) Decide();
        }

        // "Install now": the installer patches this copy once the game has closed, then starts it again.
        public static void InstallNow()
        {
            if (installer == null || PromodClient.InBattle()) return;
            ReleaseFile signed;
            if (Latest == null || !Latest.Files.TryGetValue(UpdateChecks.InstallerName, out signed)) return;
            // Checked again now, and held open (others may read it, no one
            // may change or replace it) until it has started: the file was
            // checked when it was downloaded, maybe hours ago.
            FileStream held = UpdateChecks.OpenChecked(signed, installer);
            if (held == null)
            {
                Status = Lang.T("update.the_downloaded_update_changed_since");
                Log.Info("update " + installer + " no longer matches the signed release; not started");
                installer = null;
                return;
            }
            try
            {
                // Its own window, started by the shell and not as a plain
                // child of the game: started that way under Proton it never
                // updated the copy and left no trace. It logs to
                // NAPromod/update/install.log.
                // --wait-pid: the installer waits for this game to exit;
                // under Wine its files can't be written until it has.
                string arguments = BrowserRules.InstallArguments(Copy, Process.GetCurrentProcess().Id);
                ProcessStartInfo start = new ProcessStartInfo(installer, arguments)
                    { UseShellExecute = true, WorkingDirectory = Path.GetDirectoryName(installer) };
                Process process = Process.Start(start);
                string id = "unknown";
                try { if (process != null) id = process.Id.ToString(); }
                catch (Exception) { }  // the shell may not hand the process back
                Log.Info("installing update " + Latest.Version + " (" + installer + " " + arguments + ", process " + id + "); the game closes");
                // The game's own exit (its window is told to close):
                // Application.Quit hangs under Proton once shutdown starts.
                GameMenu.Quit();
            }
            catch (Exception exception)
            {
                Status = Lang.T("update.the_installer_could_not_start", exception.Message);
                Log.Error("update start", exception);
            }
            finally { held.Close(); }
        }

        private static string Read(string path)
        {
            try { return File.Exists(path) ? File.ReadAllText(path, Encoding.UTF8) : null; }
            catch (Exception) { return null; }
        }
    }
}
