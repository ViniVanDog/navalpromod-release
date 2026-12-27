using System;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using NavalAction.Client.Battle;
using NavalAction.Client.Battle.Manager;
using NavalAction.Client.Battle.Network;
using NavalAction.Common.Battle;
using NavalAction.Common.Battle.Message;
using NavalAction.Common.Battle.Message.Interface;
using Newtonsoft.Json.Linq;
using UnityEngine;

namespace Promod.Client
{
    // Plays a demo in the game's own battle, with no connection: the game's
    // RakNet client is never opened (DemoHooks.Connecting), so it sends
    // nothing, and the recorded messages go to its dispatcher at the times
    // they came.
    internal static class DemoPlayer
    {
        private static DemoReader reader;
        private static DemoFeed feed;     // its messages and orders, read a little ahead
        private static readonly System.Diagnostics.Stopwatch watch = System.Diagnostics.Stopwatch.StartNew();
        private static bool seen, ready;     // ready: the game asked for the ships
        private static double clock;      // ms of the demo
        private const double Ahead = 250;
        private const int MostViews = 100000;   // the recorder keeps at most 125 a second
        private static bool told;
        private struct Seen { internal uint Ms; internal DemoLook Look; }
        private static readonly Queue<Seen> views = new Queue<Seen>();
        private static Seen last;
        private static bool looking, running;
        private static bool aimed;
        private static DemoAim aim;
        internal static bool Eyeless { get; private set; }   // taken out of a server's demo: nobody's camera is in it
        private static string map;
        private static int faults;
        private static BattleDispatcher dispatcher;

        private static readonly FieldInfo Dispatcher = typeof(RakNetClientConnectionManager)
            .GetField(HiddenMembers.Name(HiddenMembers.Dispatcher), BindingFlags.Instance | BindingFlags.NonPublic);
        private static readonly FieldInfo WaterTime = typeof(ClientEnvironmentManager)
            .GetField(HiddenMembers.Name(HiddenMembers.WaterTime), BindingFlags.Instance | BindingFlags.NonPublic);

        internal static bool Active { get { return reader != null; } }
        internal static bool Ended { get { return reader != null && feed.Ended; } }
        internal static string Player { get; private set; }   // who recorded it
        internal static double Clock { get { return Math.Min(clock, LengthMs); } }
        internal static uint LengthMs { get; private set; }
        internal static bool Playing { get { return reader != null && looking; } }   // its picture is up

        // null, or why it can't be played.
        internal static string Begin(string path)
        {
            Stop();
            try
            {
                FileStream file = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite);
                DemoReader opened;
                try { opened = new DemoReader(file, Demos.Unpack); }
                catch (InvalidDataException) { file.Dispose(); return Lang.T("demos.damaged"); }
                reader = opened;
                string kind = opened.Header.Value<string>("kind");
                if (kind == "server") { Stop(); return Lang.T("demos.of_server"); }
                Eyeless = kind == "part";
                string build = opened.Header.Value<string>("gameBuild");
                if (build != GameFiles.Build) { Stop(); return Lang.T("demos.other_build_why", RichText.Plain(build, 40), GameFiles.Build); }
                string bad = DemoHeader.Refused(opened.Header);
                if (bad != null) { Log.Info("demo: " + path + ": " + bad); Stop(); return Lang.T("demos.damaged"); }
                opened.ReadSummary(); opened.Rewind();
                LengthMs = opened.LengthMs; faults = 0;
                Player = DemoEntry.Text(opened.Header, "player") ?? ""; map = DemoEntry.Text(opened.Header, "map") ?? "Promod";
                string sha = opened.Header.Value<string>("arenaPack");
                if (!string.IsNullOrEmpty(sha) && !Arenas.Use(opened.Arena(), sha)) { string why = Arenas.Failure; Stop(); return why ?? "arena"; }
                if (Arenas.WrongLand(opened.Header.Value<string>("mapId"))) { Stop(); return Lang.T("connection.arena_land_differs"); }
                ItemScales.Apply(opened.Header["itemScales"] as JObject);
                clock = 0; seen = ready = looking = running = aimed = told = false; dispatcher = null; DemoCamera.Reset();
                feed = new DemoFeed(opened, () => watch.Elapsed.TotalMilliseconds);
                if (PromodClient.EnterBattle(Ticket(opened.Header))) return null;
                Stop();
                return Lang.T("browser.the_game_is_not_ready");
            }
            catch (Exception exception) { Log.Error("demo: " + path, exception); Stop(); return exception.Message; }
        }

        private static BattleTicket Ticket(JObject header)
        {
            return new BattleTicket
            {
                Host = "127.0.0.1", Port = 1,   // never opened
                InstanceId = "demo", CampaignId = header.Value<string>("campaignId"), Generation = "demo",
                Scene = header.Value<string>("scene"), Name = header.Value<string>("player"),
                CentreX = header.Value<float?>("centreX") ?? 0f, CentreZ = header.Value<float?>("centreZ") ?? 0f,
            };
        }

        internal static void Stop()
        {
            if (reader == null) return;
            reader.Dispose();
            reader = null; feed = null; dispatcher = null; looking = false;
            views.Clear();
            ItemScales.Restore();
            PromodPanel.BattleTitle(null);
            Log.Info("demo: playback over");
        }

        // The game asks for the ships: from here on the demo's clock runs.
        internal static void Sent(IBattleMessage message)
        {
            if (reader != null && message.messageHandler == MessageHandler.RequestManager) ready = true;
        }

        // Every frame.
        internal static void Tick()
        {
            if (reader == null) return;
            if (PromodClient.InBattle()) seen = true;
            else if (seen) { Stop(); return; }
            BattleClient battle = BattleClient.Instance;
            RakNetClientConnectionManager connection = battle == null ? null : battle.GetConnectionManager();
            if (connection == null) return;
            if (dispatcher == null)
            {
                dispatcher = Dispatcher.GetValue(connection) as BattleDispatcher;
                if (dispatcher == null) return;
            }
            // What came before the game was ready is what makes it ready.
            feed.Frame();
            while (reader != null && feed.More && !ready && feed.Next.Kind != DemoKind.Ready && !feed.Late) Deliver(connection, feed.Take());
            if (reader == null || !ready) return;
            if (!running) { running = true; if (feed.More) clock = feed.Next.Ms; }
            if (Eyeless) looking = true;
            // Read a little ahead: the view is drawn between two of its records.
            // More than a frame's worth at once: the demo's clock waits for it.
            double then = clock + Time.deltaTime * 1000.0;
            if (feed.Read(then + Ahead, Wanted)) clock = then;
            if (feed.TooMuch && !told) { told = true; Log.Info("demo: more at once than a battle has; it ends here"); }
            DemoRecord due;
            while (reader != null && !feed.Late && feed.Due(clock, out due))
            {
                DemoAim now;
                if (due.Kind == DemoKind.Received) Deliver(connection, due);
                else if (DemoAim.Take(due.Data, out now)) { aim = now; aimed = true; }
            }
            if (reader == null) return;
            while (views.Count > 0 && views.Peek().Ms <= clock) { last = views.Dequeue(); looking = true; }
            if (looking && !Eyeless) WaterTime.SetValue(battle.GetClientEnvironmentManager(), views.Count > 0 ? Now().Water : last.Look.Water + (uint)Math.Max(0, clock - last.Ms));
        }

        // Views have a queue of their own: they are drawn between, not delivered.
        private static bool Wanted(DemoRecord record)
        {
            if (record.Kind == DemoKind.View && views.Count < MostViews) { Seen view; view.Ms = record.Ms; if (DemoLook.Take(record.Data, out view.Look)) views.Enqueue(view); }
            return record.Kind == DemoKind.Received || Eyeless && record.Kind == DemoKind.Sent;
        }

        private static DemoLook Now()
        {
            if (views.Count == 0) return last.Look;
            Seen then = views.Peek();
            return DemoLook.Between(last.Look, then.Look, then.Ms <= last.Ms ? 0f : (float)((clock - last.Ms) / (then.Ms - last.Ms)));
        }

        // In place of the game's input step (DemoHooks.Watching).
        internal static bool Look(ClientShipInput input)
        {
            if (reader == null) return false;
            if (!looking) return false;
            PromodPanel.BattleTitle(map);
            if (Eyeless) DemoView.Bare(input, aimed, aim); else DemoView.Show(input, Now(), DemoCamera.Now == DemoCamera.View.Eyes);
            ScreenManager screen = ScreenManager.Instance;
            DemoCamera.Tick(screen != null && screen.CurrentState == ScreenManager.EState.INGAME_HUD && !screen.LockInput && !SettingsWindow.TakesKeys);
            return true;
        }

        private static void Deliver(RakNetClientConnectionManager connection, DemoRecord now)
        {
            if (now.Kind != DemoKind.Received || !Demos.Playable(now.Data)) return;
            UniversalMessage message = UniversalMessagePool.Instance.GetTypedItem();
            try
            {
                message.AllocateBytes(now.Data.Length);
                Buffer.BlockCopy(now.Data, 0, message.GetBytes(), 0, now.Data.Length);
                message.InitFromBytes();
                connection.GetStatistics().SetNewPhysPacket();
                connection.GetStatistics().SetOverrideDeliveryMethod(NetworkMessageStatistics.EDeliveryMethod.ReliableOrdered);
                dispatcher.Deliver(message);
            }
            catch (Exception exception) { if (faults++ < 20) Log.Error("demo: message " + now.Data[0] + "/" + now.Data[1] + " at " + now.Ms, exception); }
            finally
            {
                connection.GetStatistics().SetOverrideDeliveryMethod(NetworkMessageStatistics.EDeliveryMethod.None);
                UniversalMessagePool.Instance.ReturnItemToPool(message);
            }
        }
    }
}
