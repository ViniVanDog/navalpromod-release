using System;
using System.Collections.Generic;
using System.Globalization;
using Newtonsoft.Json.Linq;
using UnityEngine;

namespace Promod.Client
{
    // Demos: each battle recorded as it is entered, the page that lists them,
    // and watching one.
    internal sealed partial class Driver
    {
        private readonly DemoStore demoStore = new DemoStore(Demos.Folder);
        private DemoShelf demoShelf;
        private DemoBar demoBar;
        private string watched, recorded;   // the file played; the battle being recorded
        private List<DemoEntry> demoEntries;
        private string demoLanguage;
        private List<PromodBrowserView.DemoRow> demoRows = new List<PromodBrowserView.DemoRow>();

        // What the demo says about itself. Never the server's address, the
        // session, the seat's join token, the password or any key: demos are shared.
        private void Record(BattleTicket ticket)
        {
            if (!profile.DemoRecord) return;
            try
            {
                ServerEntry entry;
                servers.TryGetValue(serverAddress ?? string.Empty, out entry);
                JObject header = DemoHeader.Make(Version.Text, Version.Protocol, GameFiles.Build, DateTime.UtcNow,
                    entry != null && entry.Info != null ? entry.Info.Value<string>("name") : null, ticket, session.ArenaSha, state);
                recorded = ticket.Generation;
                string path = demoStore.NewPath(DateTime.Now);
                TidyDemos(path);
                DemoRecorder.Begin(path, header, string.IsNullOrEmpty(session.ArenaSha) ? null : Arenas.Pack);
            }
            catch (Exception exception) { Log.Error("demo: not recording", exception); }
        }

        private void TidyDemos(string recording)
        {
            try
            {
                List<string> gone = demoStore.Clean(profile.DemoMost, profile.DemoMegabytes, recording, watched);
                if (gone.Count > 0) Log.Info("demo: room made, gone: " + string.Join(", ", gone.ToArray()));
            }
            catch (Exception exception) { Log.Error("demo: making room", exception); }
        }

        // The battle is left: the round's result goes into the file when it is known.
        private void EndRecording()
        {
            if (!DemoRecorder.Active) return;
            DemoRecorder.End();
            TidyDemos(null);
            if (demoShelf != null) demoShelf.Look();
        }

        // -- the page -----------------------------------------------------------

        private void DemoButtons()
        {
            browser.WatchDemo = Watch;
            browser.KeepDemo = delegate(string path) { Manage(delegate { demoStore.Keep(path, !demoStore.Kept(path)); }); };
            browser.DeleteDemo = delegate(string path) { Manage(delegate { demoStore.Delete(path); }); };
            browser.OpenDemos = delegate
            {
                Manage(delegate { System.IO.Directory.CreateDirectory(demoStore.KeptFolder); });
                Application.OpenURL("file:///" + demoStore.Folder.Replace('\\', '/').TrimStart('/').Replace(" ", "%20"));
            };
        }

        private void Manage(Action change)
        {
            browserError = string.Empty;
            try { change(); }
            catch (Exception exception) { Log.Error("demo: the folder", exception); browserError = exception.Message; }
            LookAtDemos();
        }

        private void LookAtDemos()
        {
            if (demoShelf == null) demoShelf = new DemoShelf(demoStore, Demos.Unpack);
            demoShelf.Look();
            Changed();
        }

        private void DemoPage(PromodBrowserView.Model model)
        {
            if (demoShelf == null) LookAtDemos();
            List<DemoEntry> entries = demoShelf.Entries;
            if (!ReferenceEquals(entries, demoEntries) || demoLanguage != Lang.Current)
            {
                demoEntries = entries; demoLanguage = Lang.Current;
                demoRows = entries.ConvertAll(DemoRow);
            }
            model.Demos = demoRows;
            long bytes = 0;
            foreach (DemoEntry entry in entries) bytes += entry.Bytes;
            model.DemoCount = Lang.T("demos.count", entries.Count, Megabytes(bytes));
            model.Empty = demoShelf.Reading ? "…" : Lang.T(profile.DemoRecord ? "demos.none" : "demos.none_off");
        }

        private static string Megabytes(long bytes) { return (bytes / 1048576.0).ToString("0.0", CultureInfo.CurrentCulture) + " MB"; }

        private static PromodBrowserView.DemoRow DemoRow(DemoEntry entry)
        {
            bool build = entry.Build == GameFiles.Build;
            DemoProof.Verdict word = entry.Proof == null ? DemoProof.Verdict.Unknown : entry.Proof.Is;
            return new PromodBrowserView.DemoRow
            {
                Path = entry.Path, Kept = entry.Kept, Watchable = !entry.Damaged && build && entry.LengthMs > 0,
                Date = entry.Date == null ? "" : entry.Date.Value.ToLocalTime().ToString("yyyy-MM-dd HH:mm", CultureInfo.InvariantCulture),
                Server = entry.Server ?? System.IO.Path.GetFileName(entry.Path), Map = entry.Map ?? "",
                Battle = Joined(entry.TeamSize > 0 ? entry.TeamSize + "v" + entry.TeamSize : null, Lang.Mode(entry.Mode, entry.ModeLabel)),
                Result = entry.Damaged ? Lang.T("demos.damaged") : word == DemoProof.Verdict.Changed ? Lang.T("demos.changed") : !build ? Lang.T("demos.other_build")
                    : entry.Outcome == "victory" ? Lang.T("lobby.victory") : entry.Outcome == "defeat" ? Lang.T("lobby.defeat")
                    : entry.Outcome == "draw" ? Lang.T("lobby.draw_title") : entry.Outcome != null ? "–" : entry.Cut ? Lang.T("demos.cut") : Lang.T("demos.left_early"),
                Won = entry.Outcome == "victory" && word != DemoProof.Verdict.Changed, Lost = entry.Outcome == "defeat" || word == DemoProof.Verdict.Changed,
                Length = DemoBar.Clock(entry.LengthMs), Size = Megabytes(entry.Bytes),
                Tip = Joined(entry.Player == null ? null : Lang.T("demos.recorded_by", entry.Player), System.IO.Path.GetFileName(entry.Path),
                    entry.Promod != null && entry.Promod != Version.Text ? Lang.T("demos.other_promod", entry.Promod) : null,
                    word == DemoProof.Verdict.Sealed ? entry.Met != null ? Lang.T("demos.sealed", entry.Met, entry.Proof.Key) : Lang.T("demos.sealed_unknown", entry.Proof.Key) : word == DemoProof.Verdict.Unsealed ? Lang.T("demos.unsealed") : null),
            };
        }

        // -- watching -----------------------------------------------------------

        private void Watch(string path)
        {
            if (token != null || joining || PromodClient.InBattle()) return;
            browserError = DemoPlayer.Begin(path) ?? string.Empty;
            watched = DemoPlayer.Active ? path : null;
            if (watched == null) { Changed(); return; }
            if (demoBar != null && demoLanguageOfBar != Lang.Current) { Destroy(demoBar.gameObject); demoBar = null; }
            if (demoBar == null)
            {
                demoBar = DemoBar.Create(transform); demoLanguageOfBar = Lang.Current;
                demoBar.Back = delegate { LeaveBattle(null); };
                demoBar.Again = delegate { watchAgain = watched; LeaveBattle(null); };
            }
        }

        private string demoLanguageOfBar, watchAgain;
        private JObject lookedAt;

        // Watch again: once the old battle is gone, as a new one.
        private void DemoTick()
        {
            // The result comes before the battle is left, and the lobby's state may be gone by then.
            if (DemoRecorder.Active && DemoRecorder.Result == null && state != null && !ReferenceEquals(state, lookedAt))
            {
                lookedAt = state;
                DemoRecorder.Result = DemoHeader.Result(state, recorded);
            }
            if (watchAgain == null || PromodClient.InBattle() || LoadingScreen.IsActive || prepared < PrepareSteps || BattleOpen()) return;
            string path = watchAgain;
            watchAgain = null;
            Watch(path);
        }

        private static bool BattleOpen() { return NavalAction.Client.Battle.BattleClient.Instance != null; }
    }
}
