using System;
using System.Globalization;
using UnityEngine;

namespace Promod.Client
{
    // Frame times in Promod battles and on the Captain tab, one line per 10 s in promod.log:
    //   frames 10 s: p50 49.8 ms p95 57.0 ms (20 fps) arena santos@coastal ...
    //   frames 10 s: p50 16.7 ms p95 18.0 ms (60 fps) captain tab ...
    // So an FPS report comes with numbers, and A/B runs can be compared.
    // A fixed buffer (FrameWindow); nothing allocated per frame.
    internal static class FrameStats
    {
        private static readonly FrameWindow window = new FrameWindow(4096);

        // A frame in a battle on "arena" (its map id).
        internal static void Tick(string arena)
        {
            if (arena != lastArena || arenaPlace == null) { lastArena = arena; arenaPlace = "arena " + (arena ?? "?"); }
            Measure(arenaPlace);
        }
        private static string lastArena, arenaPlace;   // the label made once per arena, not every frame

        // A frame on the Captain tab of the browser, where the loadouts are: the same line, marked "captain tab".
        internal static void TickCaptain() { Measure(CaptainTab); }
        private const string CaptainTab = "captain tab";

        private static void Measure(string place)
        {
            if (window.Add(place, Time.unscaledTime, Time.unscaledDeltaTime * 1000f)) Log.Info(Line());
        }

        // Out of battle and off the Captain tab: the next one starts a fresh window.
        internal static void Reset() { window.Reset(); }

        private static string Line()
        {
            int quality = QualitySettings.GetQualityLevel();
            string[] names = QualitySettings.names;
            CultureInfo c = CultureInfo.InvariantCulture;
            return "frames " + FrameWindow.Seconds.ToString(c) + " s: p50 " + window.P50.ToString("0.0", c) + " ms p95 " + window.P95.ToString("0.0", c)
                + " ms (" + Math.Round(1000f / window.P50).ToString(c) + " fps) " + window.Place
                + " ports=" + (Arenas.KeepStockPorts ? "stock" : "off")
                + " detail=" + (Arenas.ForceTerrainDetail ? "forced" : "preset")
                + " quality=" + (quality >= 0 && quality < names.Length ? names[quality] : quality.ToString(c))
                + " procs=" + SystemInfo.processorCount.ToString(c)
                + " " + Screen.width.ToString(c) + "x" + Screen.height.ToString(c);
        }
    }
}
