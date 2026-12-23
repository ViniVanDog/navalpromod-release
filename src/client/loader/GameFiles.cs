using System;
using System.Collections.Generic;
using System.IO;
using UnityEngine;

namespace Promod.Client
{
    // The game files this copy runs: its build, sent on join and compared with
    // each server's (/promod/info gameBuild), and whether Steam changed files
    // the copy shares with the Steam install (NAPromod-copy.json, written by
    // the installer). The checks themselves are in GameFileChecks.
    internal static class GameFiles
    {
        private static string build;
        private static string drift;
        private static bool checkedCopy;

        // SHA-256 of the copy's pristine Assembly-CSharp.dll, the same build id
        // the server's game data records; "" when it cannot be read.
        public static string Build
        {
            get
            {
                if (build != null) return build;
                try
                {
                    build = GameFileChecks.Sha256(Path.Combine(Path.Combine(Application.dataPath, "Managed"), "Assembly-CSharp.pristine.dll"));
                }
                catch (Exception error)
                {
                    Log.Info("game build unknown: " + error.Message);
                    build = string.Empty;
                }
                return build;
            }
        }

        // A warning when Steam changed shared game files since the copy was made, else null.
        public static string Drift
        {
            get
            {
                if (checkedCopy) return drift;
                checkedCopy = true;
                List<string> changed;
                try
                {
                    changed = GameFileChecks.ChangedSharedFiles(Path.GetDirectoryName(Application.dataPath));
                }
                catch (Exception error)
                {
                    Log.Info(GameFileChecks.CopyManifest + " unreadable: " + error.Message);
                    return null;
                }
                if (changed == null || changed.Count == 0) return null;
                Log.Info("Steam changed " + changed.Count + " game files this copy shares, e.g. " + changed[0]);
                drift = Lang.T("browser.steam_changed_game_files", changed.Count, changed[0] + (changed.Count > 1 ? ", …" : ""));
                return drift;
            }
        }
    }
}
