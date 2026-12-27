using System;
using System.IO;
using System.Text;
using NavalAction.Common.Battle.Message;
using NavalAction.Common.Battle.Message.Interface;
using Newtonsoft.Json;
using Newtonsoft.Json.Linq;
using UnityEngine;

namespace Promod.Client
{
    // Writes the battle being played to a demo (DemoFile). The game's thread
    // only copies bytes into a block; a thread of its own packs and writes
    // them. Any fault ends the recording and never the battle.
    internal static class DemoRecorder
    {
        private const float ViewEvery = 0.008f, BlockEvery = 5f;

        private static DemoBlock block;
        private static DemoTape tape;
        private static float began, viewed, blocked;
        private static bool ready, seen;

        internal static bool Active { get { return block != null; } }
        internal static double Clock { get { return (Time.time - began) * 1000.0; } }
        internal static string Path { get; private set; }
        internal static JObject Result;   // how the round ended, once known: the file's last words

        private static readonly DemoNotary notary = new DemoNotary { Signed = delegate(string key, string server) { new DemoStore(Demos.Folder).Met(key, server); } };

        // The seal the lobby should have (with the next call), or null.
        internal static JObject Seal() { return notary.Next(Time.unscaledTime); }

        // The lobby's answer to it, everyone's seals, signed: kept in this demo.
        internal static void Seals(JObject answer)
        {
            if (answer == null) return;
            notary.Answer(answer);
            if (block == null) return;
            byte[] text = Encoding.UTF8.GetBytes(answer.ToString(Formatting.None));
            if (text.Length <= DemoFile.MaxRecord) Add(DemoKind.Seals, text, text.Length);
        }

        internal static void Begin(string path, JObject header, byte[] arena)
        {
            End();
            try
            {
                Directory.CreateDirectory(System.IO.Path.GetDirectoryName(path));
                Path = path; Result = null;
                ready = seen = false;
                began = viewed = blocked = Time.time;
                tape = new DemoTape(() => DemoStore.Create(path), () => DemoTape.Free(path), header, arena, Demos.Packer());
                block = tape.Fresh();
                notary.Begin(header.Value<string>("battle"), tape, path);
                Log.Info("demo: recording " + System.IO.Path.GetFileName(path));
            }
            catch (Exception exception) { block = null; Log.Error("demo: not recording", exception); }
        }

        internal static void Received(IBattleMessage message)
        {
            if (block != null) Add(DemoKind.Received, message);
        }

        internal static void Sent(IBattleMessage message)
        {
            if (block == null) return;
            message.UpdateBytes();   // the game does it again right after
            Add(DemoKind.Sent, message);
            // BattleClient.SendInitRequest: the scene is ready for the ships.
            if (ready || message.messageHandler != MessageHandler.RequestManager) return;
            ready = true;
            Add(DemoKind.Ready, null, 0);
        }

        private static void Add(DemoKind kind, IBattleMessage message) { Add(kind, message.GetBytes(), message.GetBytesCount()); }

        private static void Add(DemoKind kind, byte[] bytes, int count)
        {
            if (tape.Failed || !block.Add(kind, (uint)((Time.time - began) * 1000f), bytes, count)) { Drop(); return; }
            if (block.Full) Hand();
        }

        // Every frame.
        internal static void Tick()
        {
            if (block == null) return;
            if (PromodClient.InBattle()) seen = true;
            else if (seen) { End(); return; }
            if (block != null && block.Count > 0 && Time.time - blocked >= BlockEvery) Hand();
        }

        // Every frame, at the end of the game's input step: the view it is about
        // to draw. A game past 125 frames a second keeps every other one.
        internal static void Look(ClientShipInput input)
        {
            if (block == null || !ready || Time.time - viewed < ViewEvery) return;
            DemoLook look;
            if (!DemoView.Now(input, out look)) return;
            viewed = Time.time;
            Add(DemoKind.View, look.Pack(), DemoLook.Size);
        }

        private static void Hand()
        {
            blocked = Time.time;
            DemoBlock full = block;
            block = tape.Fresh();
            tape.Put(full);
        }

        private static void Drop()
        {
            Log.Info("demo: recording stopped");
            block = null;
            tape.Finish(0);
            notary.Over();
        }

        // The battle is over for this player. Waits for the file: at most a
        // block or two are left to write.
        internal static void End()
        {
            if (block == null) return;
            byte[] text = Encoding.UTF8.GetBytes((Result ?? new JObject()).ToString(Formatting.None));
            block.Add(DemoKind.End, (uint)((Time.time - began) * 1000f), text, text.Length);
            tape.Put(block);
            block = null;
            notary.Over();
            if (!tape.Finish(3000)) Log.Info("demo: still writing");
            else if (!tape.Failed) Log.Info("demo: recorded " + System.IO.Path.GetFileName(Path) + ", " + new FileInfo(Path).Length / 1024 + " KB");
        }
    }
}
