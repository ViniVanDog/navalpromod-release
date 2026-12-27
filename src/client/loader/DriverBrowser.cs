using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using Newtonsoft.Json.Linq;
using UnityEngine;

namespace Promod.Client
{
    // The server browser's side in the driver: what PromodBrowserView shows
    // and what its buttons do. Both pages are built while the login scene
    // loads (Prepare), one step a frame, so opening the Captain page is
    // instant: the flags, the books and perks and the port screens together
    // take the better part of a second.
    internal sealed partial class Driver
    {
        private const float ModelSeconds = .2f;
        private const int PrepareSteps = 3;

        private PromodBrowserView browser;
        private PromodLoadoutView loadoutView;
        private PromodLoadoutView.Model loadoutModel;   // null: to be made again
        private List<Flags.Entry> allFlags;
        private BrowserPage page;
        private bool favouritesOnly;
        private float nextModel;
        private int prepared;
        private string builtLanguage;
        private readonly List<string> prepareTimes = new List<string>();

        // From Update, after the item list is right. False while still building.
        private bool Prepare()
        {
            if (browser != null && builtLanguage != Lang.Current) TearDown();   // the game's language was changed
            string step;
            Stopwatch clock = Stopwatch.StartNew();
            switch (prepared)
            {
                case 0: step = "list"; BuildBrowser(); break;
                case 1: step = "flags"; LoadFlags(); break;
                case 2:
                    step = "loadouts";
                    BuildLoadouts();
                    Canvas.ForceUpdateCanvases();
                    if (loadoutView != null) loadoutView.Hide();
                    break;
                default: return true;
            }
            prepared++;
            prepareTimes.Add(step + " " + clock.ElapsedMilliseconds);
            if (prepared == PrepareSteps) { Log.Info("browser built, ms: " + string.Join(", ", prepareTimes.ToArray())); prepareTimes.Clear(); }
            return false;
        }

        private void TearDown()
        {
            Destroy(browser.gameObject); browser = null;
            if (loadoutView != null) Destroy(loadoutView.gameObject);
            loadoutView = null; loadoutModel = null; prepared = 0;
        }

        private void BuildBrowser()
        {
            builtLanguage = Lang.Current;
            browser = PromodBrowserView.Create(transform);
            browser.Refresh = Refresh;
            browser.Quit = GameMenu.Quit;
            browser.Settings = delegate { SettingsWindow.Open(null); };
            browser.Join = Join;
            browser.Star = ToggleFavourite;
            browser.CopyInvite = CopyInvite;
            browser.OpenRelease = delegate { dismissedRelease = null; Updater.Postponed = false; };
            browser.ToggleAuto = delegate { if (Updater.Auto) Updater.SetAuto(false); else confirmAuto = true; Changed(); };   // asked in a dialog first
            browser.ToggleFavouritesOnly = delegate { favouritesOnly = !favouritesOnly; Changed(); };
            browser.OpenPage = OpenPage;
            DemoButtons();
            if (!localLoaded) { localLoaded = true; LocalServer.Load(localChoices); }
            browser.Local = localChoices; browser.LocalArenas = LocalArenas;
            browser.PlayLocal = PlayLocal; browser.StopLocal = StopLocal;
            browser.CopyLocal = delegate { GUIUtility.systemCopyBuffer = local.Copied ?? ""; };   // for friends on the network
            browser.Nickname = delegate(string typed) { profile.Name = Profile.CleanName(typed); profile.Save(); Changed(); };
            browser.PickFlag = delegate(int code) { profile.Flag = code; profile.Save(); Changed(); };
        }

        private void LoadFlags()
        {
            allFlags = new List<Flags.Entry>();
            foreach (Flags.Nation nation in Flags.All()) allFlags.AddRange(nation.Flags);
            allFlags.Sort((a, b) => string.Compare(a.Title, b.Title, StringComparison.CurrentCultureIgnoreCase));
            Flags.Entry none = Flags.None(Lang.T("browser.no_flag"));
            if (none != null) allFlags.Insert(0, none);
            browser.SetFlags(allFlags);
        }

        private void BuildLoadouts()
        {
            loadoutModel = LoadoutModel();
            if (loadoutModel == null) { Log.Info("the game's books and perks are not loaded: no loadouts in the Captain page"); return; }
            loadoutView = PromodLoadoutView.Create(transform);
            loadoutView.SelectSet = delegate(string set) { loadoutSet = set; loadoutModel = null; };
            loadoutView.SelectShip = delegate(int ship) { loadoutShip[loadoutSet] = ship; loadoutModel = null; };
            loadoutView.FitWood = delegate(string preset, string key) { FitLoadoutWood(preset, key); loadoutModel = null; };
            loadoutView.Fit = delegate(string preset, string kind, List<int> ids) { FitLoadout(preset, kind, ids); loadoutModel = null; };
            Canvas.ForceUpdateCanvases();   // the browser's room for it
            loadoutView.Show(browser.LoadoutArea, loadoutModel);
        }

        // The page is shown while nothing else is: no session, no battle.
        private void BrowserTick()
        {
            bool battle = PromodClient.InBattle();
            if (battle ? prepared < PrepareSteps : !Prepare()) return;
            bool visible = token == null && !battle;
            bool window = visible && DialogDue() != BrowserDialog.None;
            browser.SetShown(visible, window);
            if (!visible) { if (loadoutView != null) loadoutView.Hide(); return; }
            if (Time.unscaledTime >= nextModel)
            {
                nextModel = Time.unscaledTime + ModelSeconds;
                browser.Show(BrowserModel());
            }
            if (loadoutView == null) return;
            if (page != BrowserPage.Captain || window) { loadoutView.Hide(); return; }
            if (loadoutModel == null) loadoutModel = LoadoutModel();
            loadoutView.Show(browser.LoadoutArea, loadoutModel);
        }

        private void Changed() { nextModel = 0; }

        // The browser's Captain tab is on screen (FrameStats measures it).
        private bool CaptainShown { get { return browser != null && prepared >= PrepareSteps && token == null && page == BrowserPage.Captain && !PromodClient.InBattle(); } }

        private void OpenPage(BrowserPage next)
        {
            if (next != page) loadoutModel = null;   // a server's lobby may have saved other books
            if (next == BrowserPage.Demos && next != page) LookAtDemos();   // files may have come or gone
            page = next;
            Changed();
        }

        private void ToggleFavourite(string address)
        {
            if (profile.Favourites.Remove(address)) profile.Tls.Forget(Rules.ServerUrl(address, DefaultPort));   // a replaced key is learnt again
            else profile.Favourites.Add(address);
            profile.Save();
            Changed();
        }

        // -- what it shows ----------------------------------------------------------

        private PromodBrowserView.Model BrowserModel()
        {
            Release latest = Updater.Latest;
            bool news = latest != null && Updater.Offer != Offer.None;
            var model = new PromodBrowserView.Model
            {
                Page = page, Local = LocalPage(), FavouritesOnly = favouritesOnly, AutoUpdates = Updater.Auto, Busy = joining,
                Notice = Lines(kickMessage, browserError, GameFiles.Drift, Updater.LastFailure),
                Update = news ? Lang.T("browser.promod_is_out", latest.Version) : null,
                UpdateStatus = news && !string.IsNullOrEmpty(Updater.Status) ? Updater.Status
                    : UpdateChecks.Stale(latest, DateTime.UtcNow)
                        ? Lang.T("browser.the_newest_promod_release_the", UpdateChecks.StaleDays)
                    : null,
                Name = profile.Name, FlagCode = Flags.Shown(profile.Flag),
            };
            if (page == BrowserPage.Demos) DemoPage(model);
            if (page != BrowserPage.Servers) return model;
            foreach (ServerEntry entry in servers.Values)
                if (BrowserRules.Shows(entry.Address, entry.FromMaster || entry.FromLan, entry.Info != null, profile.Favourites, profile.History, favouritesOnly))
                    model.Servers.Add(Describe(entry));
            model.Servers.Sort((a, b) => string.Compare(a.Name, b.Name, StringComparison.OrdinalIgnoreCase));
            model.Empty = favouritesOnly ? Lang.T("browser.no_favourites_yet_click_a")
                : profile.Masters.Count == 0 ? Lang.T("browser.no_master_server_in_napromod")
                : Lang.T("browser.no_servers_yet");
            return model;
        }

        // Asked five times a second for every server: described again only when what it shows changed
        // (a new answer replaces Info; ping, error, country, the star, the language or the release).
        private PromodBrowserView.Server Describe(ServerEntry entry)
        {
            bool favourite = profile.Favourites.Contains(entry.Address);
            string language = Lang.Current; object release = Updater.Latest;
            if (entry.Shown != null && ReferenceEquals(entry.ShownInfo, entry.Info) && entry.ShownPing == entry.Ping && entry.ShownError == entry.Error
                && entry.ShownCountry == entry.Country && entry.ShownFavourite == favourite && entry.ShownLanguage == language
                && ReferenceEquals(entry.ShownRelease, release) && entry.ShownLan == entry.FromLan) return entry.Shown;
            entry.Shown = Described(entry);
            entry.ShownInfo = entry.Info; entry.ShownPing = entry.Ping; entry.ShownError = entry.Error; entry.ShownCountry = entry.Country;
            entry.ShownFavourite = favourite; entry.ShownLanguage = language; entry.ShownRelease = release; entry.ShownLan = entry.FromLan;
            return entry.Shown;
        }

        private PromodBrowserView.Server Described(ServerEntry entry)
        {
            JObject info = entry.Info;
            string why = info != null ? Version.Incompatible(info, GameFiles.Build) : null;
            string motd = info != null ? info.Value<string>("motd") : null;
            bool official = Official(entry);
            return new PromodBrowserView.Server
            {
                Address = entry.Address,
                Name = OneLine(info != null ? info.Value<string>("name") ?? entry.Address : entry.Address),
                NameTip = OneLine(motd),
                Country = entry.Country, Flag = Flags.OfCountry(entry.Country),
                Map = info == null ? OneLine(entry.Error) ?? "…" : why ?? OneLine(info.Value<string>("map")),
                State = info == null ? null : Joined(OneLine(Lang.Mode(info.Value<string>("mode"), info.Value<string>("modeLabel"))), OneLine(Lang.Phase(info.Value<string>("phase"))),
                    info.Value<string>("updateAvailable") != null ? Lang.T("browser.outdated") : null),
                Problem = info == null ? entry.Error != null : why != null,
                Players = info == null ? "" : info.Value<int>("players") + "/" + info.Value<int>("maxPlayers"),
                Ping = entry.Ping < 0 ? "" : Mathf.RoundToInt(entry.Ping).ToString(CultureInfo.InvariantCulture) + " ms",
                PingBand = BrowserRules.PingBand(entry.Ping),
                Rules = Joined(entry.FromLan ? Lang.T("browser.on_your_network") : null,
                               info != null && info.Value<bool>("password") ? Lang.T("browser.has_password") : null, OneLine(ServerInfo.RulesLabel(info, official))),
                RulesTip = ServerInfo.RulesDetail(info, official),
                Favourite = profile.Favourites.Contains(entry.Address), Locked = info != null && info.Value<bool>("password"), Joinable = why == null,
            };
        }

        // Text from a server, on one line.
        private static string OneLine(string text)
        {
            return text == null ? null : RichText.Plain(text).Replace('\n', ' ').Trim();
        }

        private static string Joined(params string[] parts)
        {
            return string.Join(" · ", Array.FindAll(parts, part => !string.IsNullOrEmpty(part)));
        }

        private static string Lines(params string[] parts)
        {
            return string.Join("   ", Array.ConvertAll(Array.FindAll(parts, part => !string.IsNullOrEmpty(part)), OneLine));
        }
    }
}
