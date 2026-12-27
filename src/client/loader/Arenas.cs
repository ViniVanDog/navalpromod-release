using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using Ionic.Zip;
using NavalAction.Client.Battle.Bootstrap;
using Newtonsoft.Json.Linq;
using UnityEngine;

namespace Promod.Client
{
    // The battle's land: the server's arena pack (server/tools/arena_pack.py),
    // an all-sea canvas with a few pieces of coast. It is fetched once per pack
    // from /promod/content/<sha256>, kept in NAPromod/cache/ and checked against
    // that hash (ArenaPack.cs), then drawn in place of the game's own height map
    // in every battle scene. The server grounds ships on the same canvas, so what the
    // client draws is where hulls touch.
    internal static class Arenas
    {
        private static readonly ArenaCache Cache = new ArenaCache(Path.Combine(Log.Folder, "cache"),
            delegate(string url, long maxBytes, ArenaCache.Fetched done) { Http.GetBytes(url, maxBytes, delegate(byte[] body, string error) { done(body, error); }); },
            Load, delegate { return Time.realtimeSinceStartup; });

        private static Texture2D height;
        private static float unitsPerPixel;
        private static ArenaCanvas loaded;   // its Alpha let go

        // The loaded pack's pieces from this game, for a server that lacks them (LandSender).
        internal static Dictionary<int, byte[]> GameLand { get { return loaded != null ? loaded.GameLand : null; } }

        internal static string PictureName(string arena) { return loaded != null ? loaded.PictureName(arena) : null; }

        // Whether this game's coast in an arena is not the server's: ships
        // would touch land the player can't see.
        internal static bool WrongLand(string arena) { return loaded != null && arena != null && loaded.Wrong.Contains(arena); }
        private static PlayerCenteredCoordinates installedOn;

        internal static string Failure { get { return Cache.Failure; } }

        // True once the pack with this hash is loaded; otherwise starts (or
        // continues) loading it from the cache or the server (ArenaCache).
        // maxBytes: the size the server's /promod/info advertised (0: unknown).
        internal static bool Ready(string serverUrl, string sha, long maxBytes) { return Cache.Ready(serverUrl, sha, maxBytes); }

        internal static bool Use(byte[] data, string sha) { return Cache.Use(data, sha); }

        // The loaded pack as the server sent it, for the demo of a battle on it.
        internal static byte[] Pack { get; private set; }

        private static string Load(byte[] data)
        {
            ArenaCanvas canvas;
            GameLand game = null;
            try
            {
                long total = 0;
                ArenaPack.Crop crop = ArenaPack.Once(delegate { game = new GameLand(Application.dataPath); return game.Crop; });
                using (ZipFile zip = ZipFile.Read(new MemoryStream(data)))
                    canvas = ArenaPack.Decode(delegate(string name) { return Entry(zip, name, ref total); }, crop);
            }
            catch (Exception exception)
            {
                Log.Error("arena pack", exception);
                return exception.Message;
            }
            finally { if (game != null) game.Dispose(); }
            Texture2D texture = new Texture2D(canvas.Size, canvas.Size, TextureFormat.Alpha8, false);
            texture.LoadRawTextureData(canvas.Alpha);
            texture.Apply(false, false);   // the game's collision reads the alpha on the CPU
            texture.name = "Promod_" + canvas.Profile;
            texture.wrapMode = TextureWrapMode.Clamp;
            if (height != null) UnityEngine.Object.Destroy(height);
            height = texture;
            unitsPerPixel = canvas.UnitsPerPixel;
            installedOn = null;
            canvas.Alpha = null;
            loaded = canvas;
            Pack = data;
            if (canvas.Wrong.Count > 0) Log.Info("arena pack: this game's land differs in " + canvas.Wrong.Count + " arenas");
            Log.Info("arena pack " + canvas.Profile + ": " + canvas.Pieces + " pieces on a "
                + canvas.Size + " canvas, " + canvas.UnitsPerPixel.ToString(CultureInfo.InvariantCulture) + " units/px");
            return null;
        }

        // Every frame: in a battle scene, our canvas is the terrain tile. The
        // game can replace its tile after the scene loads, so keep it ours.
        internal static void Update()
        {
            bool battle = InBattleScene();
            if (battle && !KeepStockPorts) StockPortsOff();
            else StockPortsBack();
            if (height == null || !battle) { installedOn = null; return; }
            PlayerCenteredCoordinates coordinates = PlayerCenteredCoordinates.Instance;
            if (coordinates == null || coordinates.CurrentTile == null) return;
            if (coordinates == installedOn && coordinates.CurrentTile.HeightMap == height) return;
            bool first = coordinates != installedOn;
            installedOn = coordinates;
            coordinates.WorldScale = 2f / unitsPerPixel;
            coordinates.CurrentTile.HeightMap = height;
            coordinates.ForceUpdate = true;
            coordinates.UpdateRoots(Vector3.zero);
            if (ForceTerrainDetail) KeepTerrainDetail(PlayerCenteredCoordinates_SceneRoot_Terrain.Instance);
            if (first) Log.Info("arena terrain installed at " + coordinates.Position + NearestStockPort(coordinates));
            else Log.Info("arena terrain restored after the game replaced its tile");
        }

        // The stock towns come from the world server's port list, which a
        // Promod session never loads: DesignDB.GetPorts() is null and
        // OpenWorldPorts.Update threw every frame once the arena lay more
        // than 16,384 units from world zero (its RequestPorts never
        // completes, so it retries). No arena wants a Caribbean town: the
        // component sleeps through Promod battles.
        private static OpenWorldPorts portsOff;

        // Dev switches for FPS A/B runs (read once, logged by FrameStats):
        // PROMOD_KEEP_STOCK_PORTS=1 leaves the stock town builder running,
        // PROMOD_TERRAIN_DETAIL=0 keeps the player's preset terrain LOD.
        internal static readonly bool KeepStockPorts = Environment.GetEnvironmentVariable("PROMOD_KEEP_STOCK_PORTS") == "1";
        internal static readonly bool ForceTerrainDetail = Environment.GetEnvironmentVariable("PROMOD_TERRAIN_DETAIL") != "0";

        private static void StockPortsOff()
        {
            OpenWorldPorts ports = OpenWorldPorts.Instance;
            if (ports == null || !ports.enabled) return;
            ports.enabled = false;
            portsOff = ports;
            Log.Info("stock ports off for this battle");
        }

        // Out of the battle the component is the game's again.
        private static void StockPortsBack()
        {
            if (portsOff == null) return;
            portsOff.enabled = true;
            portsOff = null;
        }

        // A battle whose scene carries the open-world instance (the _OWI_
        // scenes), which is where the game draws a height-map terrain.
        private static bool InBattleScene()
        {
            if (!ClientApplicationStateManager.HasInstance) return false;
            ClientApplicationStateManager.BattleStateDynamicData battle =
                ClientApplicationStateManager.Instance.CurrentStateDynamicData as ClientApplicationStateManager.BattleStateDynamicData;
            return battle != null && battle.OpenWorldInstance_LoaderRef != null;
        }

        // Low graphics presets drop the terrain's displacement pass and cull the
        // detailed mesh, and every coast becomes flat sea.
        private static void KeepTerrainDetail(PlayerCenteredCoordinates_SceneRoot_Terrain terrain)
        {
            if (terrain == null) return;
            QualitySettings.maximumLODLevel = 0;
            if (QualitySettings.lodBias < 1.5f) QualitySettings.lodBias = 1.5f;
            foreach (Material material in new[] { terrain.BaseMaterial, terrain.LodMaterial })
            {
                if (material != null && material.shader != null && material.shader.maximumLOD < 1000)
                    material.shader.maximumLOD = 1000;
            }
        }

        // The game's own (Caribbean) port catalogue stays loaded; a town of it
        // inside an arena would stand on our sea. Logged, to see if it happens.
        private static string NearestStockPort(PlayerCenteredCoordinates coordinates)
        {
            try
            {
                OpenWorldPorts ports = OpenWorldPorts.Instance;
                if (ports == null || ports.Ports == null) return string.Empty;
                double best = double.MaxValue;
                string name = null;
                foreach (OpenWorldPorts.Port port in ports.Ports)
                {
                    if (port == null) continue;
                    double distance = (port.Position - coordinates.Position).magnitude;
                    if (distance < best) { best = distance; name = port.Name; }
                }
                return name == null ? string.Empty
                    : "; nearest stock port " + name + " " + Math.Round(best).ToString(CultureInfo.InvariantCulture) + " units away";
            }
            catch (Exception exception) { return "; stock ports unreadable: " + exception.Message; }
        }

        // One file of the pack, its declared sizes checked before it is
        // inflated (ArenaPack.EntryRefused) and the inflating held to them.
        private static byte[] Entry(ZipFile zip, string name, ref long total)
        {
            ZipEntry entry = zip[name];
            if (entry == null) throw new InvalidDataException(name + " missing");
            string refused = ArenaPack.EntryRefused(name, entry.UncompressedSize, entry.CompressedSize, total);
            if (refused != null) throw new InvalidDataException(refused);
            total += entry.UncompressedSize;
            using (CappedBuffer stream = new CappedBuffer(entry.UncompressedSize)) { entry.Extract(stream); return stream.ToArray(); }
        }
    }
}
