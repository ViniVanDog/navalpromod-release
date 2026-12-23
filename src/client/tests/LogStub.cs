using System;

namespace Promod.Client
{
    // Stands in for the loader's Log (which writes beside the game).
    internal static class Log
    {
        public static string Folder = System.IO.Path.GetTempPath();
        public static void Info(string message) { Console.WriteLine("log: " + message); }
        public static void Error(string where, Exception exception) { Console.WriteLine("log error: " + where + ": " + exception.Message); }
    }
}
