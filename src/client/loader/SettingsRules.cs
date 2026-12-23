using System;
using System.Collections.Generic;

namespace Promod.Client
{
    // What the settings window works out without the game (tested alone).
    internal static class SettingsRules
    {
        // The game's frame limits in battle, by its FPSLimitInstance (0: none).
        internal static readonly int[] FrameLimits = { 0, 60, 45, 30, 15 };

        // Each language Promod has, by its own name, in the order shown.
        internal static readonly KeyValuePair<string, string>[] Languages =
        {
            new KeyValuePair<string, string>("en", "English"), new KeyValuePair<string, string>("pt", "Português (Brasil)"),
            new KeyValuePair<string, string>("es", "Español"), new KeyValuePair<string, string>("fr", "Français"),
            new KeyValuePair<string, string>("de", "Deutsch"), new KeyValuePair<string, string>("ru", "Русский"),
            new KeyValuePair<string, string>("pl", "Polski"),
        };

        internal static int LanguageIndex(string code)
        {
            return Array.FindIndex(Languages, language => Same(language.Key, code));
        }

        // The game's own language for one of Promod's (-1: it has none, as
        // for Portuguese and Polish: Promod alone changes).
        internal static int GameLanguage(string code, IList<string> gameCodes)
        {
            for (int i = 0; i < gameCodes.Count; i++) if (Same(code, gameCodes[i])) return i;
            return -1;
        }

        // "pt" and "pt-BR" are one language here.
        private static bool Same(string first, string second)
        {
            return !string.IsNullOrEmpty(first) && !string.IsNullOrEmpty(second)
                && string.Equals(Base(first), Base(second), StringComparison.OrdinalIgnoreCase);
        }

        private static string Base(string code) { return code.Split('-', '_')[0]; }

        // A saved position in a list that may have changed since (another
        // monitor): the last one, as the game does without a saved one.
        internal static int Position(int saved, int count)
        {
            return saved >= 0 && saved < count ? saved : count - 1;
        }

        internal static string Percent(float volume)
        {
            return Math.Round(Math.Max(0, Math.Min(1, volume)) * 100) + "%";
        }
    }
}
