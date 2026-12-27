using System;
using System.IO;
using System.Text;

namespace Promod.Client
{
    // The game's own Caribbean height map, read from this player's copy
    // (Client_Data/resources.assets). It is not ours to give away, so an arena
    // pack only names the pieces it uses and each client cuts them from here
    // (ArenaPack.cs). One byte a pixel: 0 deep, 1-3 shallows, 4 and up land.
    internal sealed class GameLand : IDisposable
    {
        public const string TextureName = "Caribbean-source-8k_image";
        public const int Side = 8192;
        private const int Texture2D = 28, MonoBehaviour = 114, Alpha8 = 1;

        private readonly FileStream stream;
        private readonly long pixels;

        public GameLand(string dataFolder)
        {
            FileStream assets = Open(Path.Combine(dataFolder, "resources.assets"));
            try
            {
                string elsewhere;
                pixels = Find(assets, out elsewhere);
                stream = elsewhere == null ? assets : Open(Path.Combine(dataFolder, Path.GetFileName(elsewhere)));
                if (stream != assets) assets.Close();
                if (pixels < 0 || pixels + (long)Side * Side > stream.Length) throw new InvalidDataException("the game's height map is cut short");
            }
            catch (Exception)
            {
                assets.Close();
                if (stream != null) stream.Close();
                throw;
            }
        }

        public void Dispose() { stream.Close(); }

        // Rows from the north, columns from the west.
        public byte[] Crop(int x, int y, int w, int h)
        {
            if (x < 0 || y < 0 || w <= 0 || h <= 0 || (long)x + w > Side || (long)y + h > Side)
                throw new InvalidDataException("a piece leaves the game's height map");
            byte[] crop = new byte[w * h];
            for (int row = h - 1; row >= 0; row--)   // Unity stores the south first: read forwards
            {
                stream.Position = pixels + (long)(Side - 1 - (y + row)) * Side + x;
                Fill(stream, crop, row * w, w);
            }
            return crop;
        }

        private static FileStream Open(string path)
        {
            return new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete, 16384);
        }

        // Where the height map's pixels start; elsewhere: the file they are in, when not this one.
        private static long Find(Stream file, out string elsewhere)
        {
            byte[] head = Read(file, 0, 20);
            long metadata = Big(head, 0), data = Big(head, 12);
            if (Big(head, 8) != 17 || head[16] != 0 || metadata > 256 << 20) throw new InvalidDataException("unknown game file format");
            byte[] table = Read(file, 20, (int)metadata);
            int at = 0;
            while (table[at] != 0) at++;                    // the Unity version
            at += 1 + 4;                                    // and the platform
            if (table[at] != 0) throw new InvalidDataException("unknown game file layout");
            int[] classes = new int[BitConverter.ToInt32(table, at + 1)];
            at += 5;
            for (int i = 0; i < classes.Length; i++)
            {
                classes[i] = BitConverter.ToInt32(table, at);
                at += 7 + (classes[i] == MonoBehaviour ? 32 : 16);
            }
            int total = BitConverter.ToInt32(table, at);
            at += 4;
            byte[] name = Encoding.ASCII.GetBytes(TextureName);
            for (int i = 0; i < total; i++)
            {
                at = (at + 3) / 4 * 4;                      // the table starts at byte 20: the same alignment
                long start = data + BitConverter.ToUInt32(table, at + 8);
                int kind = BitConverter.ToInt32(table, at + 16);
                at += 20;
                if (classes[kind] != Texture2D) continue;
                byte[] first = Read(file, start, 4 + name.Length);
                if (BitConverter.ToInt32(first, 0) != name.Length || Encoding.ASCII.GetString(first, 4, name.Length) != TextureName) continue;
                return Pixels(file, start + 4 + (name.Length + 3) / 4 * 4, out elsewhere);
            }
            throw new InvalidDataException("this game has no Caribbean height map");
        }

        private static long Pixels(Stream file, long at, out string elsewhere)
        {
            // width, height, bytes, format; mips, flags, images, dimension, 4 of settings, usage, colour space; bytes here
            byte[] about = Read(file, at, 60);
            if (BitConverter.ToInt32(about, 0) != Side || BitConverter.ToInt32(about, 4) != Side || BitConverter.ToInt32(about, 12) != Alpha8)
                throw new InvalidDataException("the game's height map has another size or format");
            elsewhere = null;
            if (BitConverter.ToInt32(about, 56) != 0) return at + 60;
            byte[] where = Read(file, at + 60, 12);
            int length = BitConverter.ToInt32(where, 8);
            if (length <= 0 || length > 200) throw new InvalidDataException("the game's height map is not here");
            elsewhere = Encoding.UTF8.GetString(Read(file, at + 72, length));
            return BitConverter.ToUInt32(where, 0);
        }

        private static long Big(byte[] data, int at)
        {
            return (long)data[at] << 24 | (long)data[at + 1] << 16 | (long)data[at + 2] << 8 | data[at + 3];
        }

        private static byte[] Read(Stream file, long at, int count)
        {
            byte[] data = new byte[count];
            file.Position = at;
            Fill(file, data, 0, count);
            return data;
        }

        private static void Fill(Stream file, byte[] data, int offset, int count)
        {
            while (count > 0)
            {
                int got = file.Read(data, offset, count);
                if (got <= 0) throw new InvalidDataException("the game file is cut short");
                offset += got;
                count -= got;
            }
        }
    }
}
