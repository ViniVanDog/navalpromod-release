using System;
using System.IO;
using UnityEngine;

namespace Promod.Client
{
    // NAPromod/promod.log beside the game, plus the game's own log.
    internal static class Log
    {
        private static readonly object Gate = new object();
        private static LogFile file;

        public static string Folder
        {
            get
            {
                string folder = Path.Combine(Path.GetDirectoryName(Application.dataPath), "NAPromod");
                if (!Directory.Exists(folder)) Directory.CreateDirectory(folder);
                return folder;
            }
        }

        public static void Info(string message)
        {
            Debug.Log("[Promod] " + Limits.Cut(LogFile.OneLine(message), LogFile.MaxLine));
            Write(message);
        }

        public static void Error(string where, Exception exception)
        {
            Debug.LogWarning(Limits.Cut(LogFile.OneLine("[Promod] " + where + ": " + exception), LogFile.MaxLine));
            Write(where + ": " + exception);
        }

        private static void Write(string message)
        {
            try
            {
                lock (Gate)
                {
                    // Its size is checked at every line (LogFile): the log
                    // fills at most two files.
                    if (file == null) file = new LogFile(Path.Combine(Folder, "promod.log"));
                    file.Write(DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss ") + message);
                }
            }
            catch (Exception)
            {
                // The game log still has it.
            }
        }
    }
}
