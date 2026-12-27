using System;
using NavalAction.Common.Battle.Message.Interface;

namespace Promod.Client
{
    // The five places demos touch the game (client/patcher):
    //
    //   BattleDispatcher.Deliver(message)               -> Received(message)
    //   RakNetClientConnectionManager.SendData(message) -> Sent(message)
    //   RakNetClientConnectionManager.Connect(...)      -> Connecting(), true: no connection is made
    //   ClientShipInput.UpdateInput()                   -> Watching(input), true: the demo steers in its place
    //                              (its end: GunAim)    -> Looked(input), the frame's view is ready
    public static class DemoHooks
    {
        public static void Received(IBattleMessage message)
        {
            try { DemoRecorder.Received(message); }
            catch (Exception exception) { Log.Error("demo: a message received", exception); }
        }

        public static void Sent(IBattleMessage message)
        {
            try
            {
                DemoPlayer.Sent(message);
                DemoRecorder.Sent(message);
            }
            catch (Exception exception) { Log.Error("demo: a message sent", exception); }
        }

        public static bool Watching(ClientShipInput input)
        {
            try { return DemoPlayer.Look(input); }
            catch (Exception exception) { Log.Error("demo: the view", exception); return true; }
        }

        internal static void Looked(ClientShipInput input)
        {
            try { DemoRecorder.Look(input); }
            catch (Exception exception) { Log.Error("demo: a view", exception); }
        }

        public static bool Connecting() { return DemoPlayer.Active; }
    }
}
