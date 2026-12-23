using System;
using System.Runtime.InteropServices;

namespace Promod.Client
{
    // Unity can hang in its own shutdown under Proton: the game's exit
    // handlers finish, then the process stays, holding the launch terminal
    // and its Proton prefix. By then the game has saved what it
    // saves; a process still there after the grace period is ended.
    //
    // By a Windows timer that calls TerminateProcess itself, with no managed
    // code in between: the shutdown stops Mono's threads first, so the thread
    // that waited here hung with the rest.
    internal static class QuitWatchdog
    {
        internal const uint GraceSeconds = 10;
        private const uint ExecuteInTimerThread = 0x20;
        private static bool armed;

        // A timer's callback is called with (its parameter, TRUE), which
        // TerminateProcess reads as (process, exit code): -1 is this process.
        internal static void Arm()
        {
            if (armed) return;
            armed = true;
            try
            {
                IntPtr terminate = GetProcAddress(GetModuleHandle("kernel32.dll"), "TerminateProcess"), timer;
                if (terminate == IntPtr.Zero || !CreateTimerQueueTimer(out timer, IntPtr.Zero, terminate, new IntPtr(-1), GraceSeconds * 1000, 0, ExecuteInTimerThread))
                    Log.Info("no quit watchdog: Windows gave no timer");
            }
            catch (Exception exception) { Log.Error("quit watchdog", exception); }
        }

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
        private static extern IntPtr GetModuleHandle(string name);
        [DllImport("kernel32.dll", CharSet = CharSet.Ansi, ExactSpelling = true)]
        private static extern IntPtr GetProcAddress(IntPtr module, string name);
        [DllImport("kernel32.dll")]
        private static extern bool CreateTimerQueueTimer(out IntPtr timer, IntPtr queue, IntPtr callback, IntPtr parameter, uint due, uint period, uint flags);
    }
}
