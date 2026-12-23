using System;
using System.IO;

namespace Promod.Client
{
    // The language picked in the installer (NAPromod/language.txt): Promod's
    // texts use it although the game has none of its own by that name
    // (Portuguese, Polish), and the game's setting is never touched. It holds
    // until the player changes the game's own language: the file's second line
    // is the game's language at the first start with the choice, and once the
    // game has another, the file goes and the game's language is followed again.
    internal sealed class LanguageChoice
    {
        private readonly string file;
        private string chosen, gameThen;

        internal LanguageChoice(string file)
        {
            this.file = file;
            try
            {
                if (!File.Exists(file)) return;
                string[] lines = File.ReadAllLines(file);
                if (lines.Length > 0 && lines[0].Trim().Length > 0) chosen = lines[0].Trim();
                if (lines.Length > 1 && lines[1].Trim().Length > 0) gameThen = lines[1].Trim();
            }
            catch (Exception exception) { Log.Error("language choice", exception); }
        }

        // Picked in Promod's settings window while the game's is `game`.
        internal void Choose(string code, string game)
        {
            bool same = code == game;   // the game's own: follow it, no choice to keep
            chosen = same ? null : code; gameThen = same || string.IsNullOrEmpty(game) ? null : game;
            try
            {
                if (same) File.Delete(file);
                else File.WriteAllText(file, code + "\n" + (gameThen != null ? gameThen + "\n" : ""));
            }
            catch (Exception exception) { Log.Error("language choice", exception); }
        }

        // The code to use while the game's is `game`. `settled`: the game has
        // applied its saved language (before that its code may still change).
        internal string Code(string game, bool settled)
        {
            if (chosen == null) return game;
            if (!settled || string.IsNullOrEmpty(game) || game == gameThen) return chosen;
            string picked = chosen;
            bool first = gameThen == null;
            if (first) gameThen = game; else chosen = null;
            try
            {
                if (first) File.WriteAllText(file, picked + "\n" + game + "\n");
                else File.Delete(file);
            }
            catch (Exception exception) { Log.Error("language choice", exception); }
            return first ? picked : game;
        }
    }
}
