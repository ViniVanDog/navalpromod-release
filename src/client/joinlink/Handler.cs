using System;
using System.IO;
using Promod.Client;

namespace Promod.LinkHandler
{
    // What promod-join does with a link, without Windows: client/tests run it.
    internal static class Handler
    {
        internal enum Outcome { Refused, NoCopy, Written, Failed }

        // The checks and the file, without Windows (client/tests run this).
        // folder: <copy>/NAPromod/, where this program lives.
        internal static Outcome Handle(string[] args, string folder, long now, out string address, out string error)
        {
            address = null;
            error = null;
            if (args == null || args.Length != 1) return Outcome.Refused;
            address = JoinLink.Parse(args[0]);
            if (address == null) return Outcome.Refused;
            string copy = Path.GetDirectoryName(folder.TrimEnd('\\', '/'));
            if (copy == null || !File.Exists(Path.Combine(copy, "Client.exe")) || !Directory.Exists(folder)) return Outcome.NoCopy;
            string pending = Path.Combine(folder, JoinLink.PendingFile);
            string temporary = pending + ".new";
            try
            {
                File.WriteAllText(temporary, JoinLink.PendingText(address, now));
                if (File.Exists(pending)) File.Delete(pending);
                File.Move(temporary, pending);
                return Outcome.Written;
            }
            catch (Exception exception)
            {
                if (!(exception is IOException) && !(exception is UnauthorizedAccessException)) throw;
                error = exception.Message;
                try { if (File.Exists(temporary)) File.Delete(temporary); } catch (IOException) { } catch (UnauthorizedAccessException) { }
                return Outcome.Failed;
            }
        }
    }
}
