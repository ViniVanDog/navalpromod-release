using System;
using System.Collections.Generic;
using System.IO;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // The Captain tab's loadouts kept quick (HoverPreview.cs, Profile.SaveSoon): a preview
    // waits for the pointer to rest, numbers are worked out once per fitting, and loadout
    // clicks are written to profile.json once, a moment later.
    internal static partial class Program
    {
        private static void LoadoutSpeed()
        {
            PreviewWaits();
            NumbersKept();
            ProfileSavedLater();
            FramesMeasured();
            FitShownAhead();
        }

        // A fit shown in the lobby before the server answers (PromodPanelView.Fit) is made from a copy:
        // the equipment the player's loadouts learn from stays as the server sent it, so the fit is learnt.
        private static void FitShownAhead()
        {
            JObject before = JObject.Parse("{\"equipmentPreset\":\"Surprise\",\"loadout\":{\"set\":\"frigates\"},"
                + "\"equipment\":{\"values\":{\"cannons\":[9],\"modules\":[0,2,0],\"books\":[0,3,0]}},\"perks\":{\"selected\":[7]}}");
            JObject panel = (JObject)before["equipment"].DeepClone();   // the panel's own copy (Equipment)
            JObject values = BrowserRules.FitValues(panel, "modules", new List<int> { 5, 2 });
            Check("the fit's values", "[5,2,0]", values["modules"].ToString(Newtonsoft.Json.Formatting.None));
            Check("the panel's equipment is not changed by making them", "[0,2,0]", panel["values"]["modules"].ToString(Newtonsoft.Json.Formatting.None));
            panel["values"] = values;   // shown ahead
            Check("the reply the loadouts learn from is left as the server sent it", "[0,2,0]", before["equipment"]["values"]["modules"].ToString(Newtonsoft.Json.Formatting.None));
            JObject after = (JObject)before.DeepClone();
            after["equipment"]["values"]["modules"] = new JArray(5, 2, 0);
            after["saved"] = true;
            string folder = Path.Combine(Path.GetTempPath(), "promod-ahead-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(folder);
            string was = Log.Folder; Log.Folder = folder;
            try
            {
                Profile profile = Profile.Load();
                Check("the fit is learnt", true, profile.Learn(before, after, new JObject { ["preset"] = "Surprise", ["values"] = values }));
                Check("into the slot that changed", "5", string.Join(",", profile.Fitted("Surprise", "modules").ConvertAll(i => i.ToString()).ToArray()));
                Check("learning leaves the saving to the caller (SaveSoon)", false, profile.SavePending);
            }
            finally { Log.Folder = was; try { Directory.Delete(folder, true); } catch (Exception) { } }
            Check("a kind the values lack is left alone", "[9]", BrowserRules.FitValues(panel, "nothing", new List<int> { 1 })["cannons"].ToString(Newtonsoft.Json.Formatting.None));
        }

        // FrameStats' window: the Captain tab is measured like a battle, and a change of place starts afresh.
        private static void FramesMeasured()
        {
            var window = new FrameWindow(4096);
            Check("the first frame only starts a window", false, window.Add("captain tab", 0f, 16f));
            bool done = false;
            float now = 0f;
            for (int frame = 1; frame <= 700 && !done; frame++)
            {
                now = frame * (1f / 60f);
                done = window.Add("captain tab", now, frame % 10 == 0 ? 50f : 16f);   // a 50 ms hitch every tenth frame
            }
            Check("a window ends after its seconds", true, done);
            Check("it ends near FrameWindow.Seconds", true, Math.Abs(now - FrameWindow.Seconds) < .05f);
            Check("its place", "captain tab", window.Place);
            Check("p50 is the usual frame", 16f, window.P50);
            Check("p95 shows the hitches", 50f, window.P95);
            Check("a new window starts empty", false, window.Add("captain tab", now + .016f, 16f));

            // Moving from the Captain tab into a battle starts a new window rather than mixing the two.
            window.Add("captain tab", 20f, 16f);
            Check("a new place starts afresh", false, window.Add("arena santos@coastal", 25f, 33f));
            Check("not complete before its own seconds", false, window.Add("arena santos@coastal", 25f + FrameWindow.Seconds / 2, 33f));
            Check("complete after them", true, window.Add("arena santos@coastal", 25f + FrameWindow.Seconds, 33f));
            Check("only the battle's frames", 33f, window.P50);

            // Reset: the next frame starts a window, wherever it is.
            window.Reset();
            Check("after a reset the first frame only starts", false, window.Add("arena santos@coastal", 100f + FrameWindow.Seconds * 3, 33f));

            // A window holds at most its buffer; frames past it are not kept (and nothing grows).
            var small = new FrameWindow(8);
            small.Add("captain tab", 0f, 1f);
            for (int i = 1; i <= 20; i++) small.Add("captain tab", i * .1f, i);
            Check("a full buffer keeps its first frames", true, small.Add("captain tab", FrameWindow.Seconds, 99f) && small.Frames == 8);
        }

        private static void PreviewWaits()
        {
            var delay = new PreviewDelay<string>();
            string key, value;
            Check("nothing wanted: nothing due", false, delay.Due(0, out key, out value));
            delay.Want("modules 0 101", "a", 10.0);
            Check("a row just entered waits", false, delay.Due(10.0 + PreviewDelay<string>.Seconds / 2, out key, out value));
            Check("rested on: due", true, delay.Due(10.0 + PreviewDelay<string>.Seconds + .001, out key, out value));
            Check("rested on: its key", "modules 0 101", key);
            Check("rested on: its payload", "a", value);
            Check("due once", false, delay.Due(11.0, out key, out value));

            // A pointer crossing ten rows in one frame each asks for one preview: the last row's.
            int worked = 0;
            for (int row = 0; row < 10; row++)
            {
                double now = 20.0 + row * .016;
                delay.Want("modules 0 " + row, "row " + row, now);
                if (delay.Due(now, out key, out value)) worked++;
            }
            Check("crossing rows: nothing worked out on the way", 0, worked);
            Check("crossing rows: the last row, once it rests", true, delay.Due(20.2 + PreviewDelay<string>.Seconds, out key, out value));
            Check("crossing rows: the last row's payload", "row 9", value);

            // Staying on the same row does not restart the wait.
            delay.Want("books 1 7", "b", 30.0);
            delay.Want("books 1 7", "b", 30.05);
            Check("the same row again keeps its wait", true, delay.Due(30.05 + PreviewDelay<string>.Seconds - .01, out key, out value));

            // Leaving (null) is a request too: back to what is fitted, once rested.
            delay.Want(null, null, 40.0);
            Check("left: due", true, delay.Due(40.0 + PreviewDelay<string>.Seconds + .001, out key, out value));
            Check("left: back to what is fitted", null, key);

            delay.Want("perks 0 3", "c", 50.0);
            delay.Cancel();
            Check("cancelled (list closed): nothing due", false, delay.Due(60.0, out key, out value));
            Check("cancelled: nothing pending", false, delay.Pending);
        }

        private static void NumbersKept()
        {
            var memo = new NumbersMemo<object>();
            var modules = new List<int> { 101, 0, 102 };
            var books = new List<int> { 5 };
            var perks = new List<int>();
            string key = NumbersMemo<object>.Key(900, modules, books, perks, 11, 12, "en");
            Check("the key names everything the numbers depend on", "900|101,0,102|5||11,12|en", key);
            Check("another slot order: another key", false,
                  key == NumbersMemo<object>.Key(900, new List<int> { 102, 0, 101 }, books, perks, 11, 12, "en"));
            Check("books and modules are kept apart", false,
                  NumbersMemo<object>.Key(900, new List<int> { 1 }, new List<int>(), perks, 0, 0, "en")
                  == NumbersMemo<object>.Key(900, new List<int>(), new List<int> { 1 }, perks, 0, 0, "en"));
            Check("another wood: another key", false, key == NumbersMemo<object>.Key(900, modules, books, perks, 11, 13, "en"));
            Check("another language: another key (the labels are translated)", false, key == NumbersMemo<object>.Key(900, modules, books, perks, 11, 12, "pt"));
            Check("not yet worked out", null, memo.Get(key));
            object numbers = new object();
            memo.Put(key, numbers);
            Check("worked out once, kept", true, ReferenceEquals(numbers, memo.Get(key)));
            Check("a null key finds nothing", null, memo.Get(null));
            for (int i = 0; i < NumbersMemo<object>.Capacity + 10; i++) memo.Put("k" + i, new object());
            Check("bounded", true, memo.Count <= NumbersMemo<object>.Capacity);
            memo.Clear();
            Check("cleared", 0, memo.Count);
        }

        private static void ProfileSavedLater()
        {
            string folder = Path.Combine(Path.GetTempPath(), "promod-save-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(folder);
            string before = Log.Folder;
            Log.Folder = folder;
            string file = Path.Combine(folder, "profile.json");
            try
            {
                Profile profile = Profile.Load();   // a new profile: its key is saved at once
                DateTime first = File.GetLastWriteTimeUtc(file);
                Check("nothing waiting after a load", false, profile.SavePending);

                // Ten loadout clicks in a second: nothing written until the delay passes, then once.
                for (int click = 0; click < 10; click++)
                {
                    profile.Fit("Surprise", "modules", new List<int> { click });
                    profile.SaveSoon(100.0 + click * .05);
                    Check("a click is not written at once", false, profile.SaveIfDue(100.0 + click * .05));
                }
                Check("waiting to be written", true, profile.SavePending);
                Check("the delay counts from the first click", true, profile.SaveIfDue(100.0 + Profile.SaveDelay));
                Check("written: nothing waiting", false, profile.SavePending);
                Check("written once: not again", false, profile.SaveIfDue(200.0));
                Check("the last click is what was written", 9, JObject.Parse(File.ReadAllText(file))["fittings"]["Surprise"]["modules"][0].Value<int>());

                // Quitting writes what is waiting.
                profile.Fit("Surprise", "books", new List<int> { 4 });
                profile.SaveSoon(300.0);
                profile.Flush();
                Check("flushed on the way out", 4, JObject.Parse(File.ReadAllText(file))["fittings"]["Surprise"]["books"][0].Value<int>());
                Check("flushed: nothing waiting", false, profile.SavePending);
                profile.Flush();   // nothing waiting: no write
                Check("a Save covers what was waiting", false, profile.SavePending);

                // A save leaves the profile's loadouts its own (not inside the written JSON, which would copy them each time).
                profile.Save();
                Check("fittings are not left inside the saved JSON", true, profile.Fittings.Parent == null);
                Check("sets are not left inside the saved JSON", true, profile.Sets.Parent == null);
                profile.Fit("Cerberus", "modules", new List<int> { 8 });
                Check("a fit after a save changes the profile's own fittings", 8, profile.Fitted("Cerberus", "modules")[0]);

                // The join's loadouts are a copy: an edit while it is sent does not change it.
                JObject sent = profile.Loadouts();
                profile.Fit("Cerberus", "modules", new List<int> { 9 });
                Check("the join's loadouts are a copy", 8, sent["fittings"]["Cerberus"]["modules"][0].Value<int>());
                Check("taking the join's loadouts leaves the fittings the profile's own", true, profile.Fittings.Parent == null);
                profile.Save();
                Check("reloading reads what was saved", 9, Profile.Load().Fitted("Cerberus", "modules")[0]);
                Check("first save happened at load", true, first <= File.GetLastWriteTimeUtc(file));
            }
            finally
            {
                Log.Folder = before;
                try { Directory.Delete(folder, true); } catch (Exception) { }
            }
        }
    }
}
