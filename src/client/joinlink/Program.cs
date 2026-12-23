using System;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using Promod.Client;

// promod-join "<navalpromod:// link>"
//
// Windows runs this for a navalpromod:// link (the installer registers it
// under HKEY_CURRENT_USER\Software\Classes\navalpromod). It lives in
// <copy>/NAPromod/ and works on that copy only:
//   1. the link must be exactly one argument and a server address alone
//      (JoinLink.Parse); anything else is refused with a message box;
//   2. the address alone goes to NAPromod/join-link.txt (JoinLink.PendingText);
//   3. the game is started (Client.exe, with no arguments) when it is not
//      already running, or brought to the front when it is.
// The game reads the file, checks it again and asks the player first.
namespace Promod.LinkHandler
{
    internal static class Program
    {
        [STAThread]
        private static int Main(string[] args)
        {
            string folder = AppDomain.CurrentDomain.BaseDirectory;
            string error;
            string address;
            Handler.Outcome outcome = Handler.Handle(args, folder, JoinLink.UnixNow(), out address, out error);
            switch (outcome)
            {
                case Handler.Outcome.Refused:
                    Message("This is not a Naval Action Promod server link.\n\nA server link looks like navalpromod://host:port and holds nothing else.");
                    return 2;
                case Handler.Outcome.NoCopy:
                    Message("The Promod copy of Naval Action was not found beside this program (" + folder + ").\n\nRun the Promod installer again.");
                    return 3;
                case Handler.Outcome.Failed:
                    Message("Could not pass the server to the game: " + error);
                    return 4;
            }
            string copy = Path.GetDirectoryName(folder.TrimEnd('\\', '/'));
            Process running = Running(Path.Combine(copy, "Client.exe"));
            if (running != null)
            {
                ToFront(running);
                running.Dispose();
                return 0;
            }
            try
            {
                using (Process.Start(new ProcessStartInfo(Path.Combine(copy, "Client.exe"))
                    { WorkingDirectory = copy, UseShellExecute = false })) { }
            }
            catch (Exception exception)
            {
                Message("The game could not start: " + exception.Message + "\n\nStart Naval Action Promod yourself; it will offer to join " + address + ".");
                return 5;
            }
            return 0;
        }

        // This copy's game, if it runs (another copy's Client.exe is not it).
        private static Process Running(string client)
        {
            Process found = null;
            foreach (Process process in Process.GetProcessesByName("Client"))
            {
                bool ours = false;
                try { ours = found == null && string.Equals(process.MainModule.FileName, client, StringComparison.OrdinalIgnoreCase); }
                catch (Exception) { }   // another user's, or one that just closed
                if (ours) found = process;
                else process.Dispose();
            }
            return found;
        }

        private static void ToFront(Process game)
        {
            try
            {
                IntPtr window = game.MainWindowHandle;
                if (window == IntPtr.Zero) return;
                if (IsIconic(window)) ShowWindow(window, 9);   // SW_RESTORE
                SetForegroundWindow(window);
            }
            catch (Exception) { }
        }

        private static void Message(string text)
        {
            try { MessageBoxW(IntPtr.Zero, text, "Naval Action Promod", 0x40 | 0x10000); }   // MB_ICONINFORMATION | MB_SETFOREGROUND
            catch (Exception) { }
        }

        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        private static extern int MessageBoxW(IntPtr owner, string text, string caption, uint type);

        [DllImport("user32.dll")]
        private static extern bool SetForegroundWindow(IntPtr window);

        [DllImport("user32.dll")]
        private static extern bool ShowWindow(IntPtr window, int command);

        [DllImport("user32.dll")]
        private static extern bool IsIconic(IntPtr window);
    }
}
