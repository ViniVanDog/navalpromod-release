using System;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using Newtonsoft.Json;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // A demo: what one player's game received in a battle, and the orders it
    // sent, with the times. No Unity here; checked by client/tests.
    //
    //   "NAPDEMO1"
    //   header   u32 length, u32 crc, JSON
    //   arena    u32 length, u32 crc, the server's arena pack (may be empty)
    //   blocks   u32 packed length, u32 length, u32 crc of the packed bytes, u32 last ms, deflated records
    //   record   u8 kind, u32 ms since the start, u16 length, bytes
    //   the end  the server's signed word on all of it (DemoProof); may be missing
    //
    // The last record is the summary (End). A game that crashed leaves a file
    // without it, which plays up to its last whole block.
    //
    // Seals: a running fingerprint of the file, so that it can't be changed after
    // the battle unnoticed. The first is the SHA-256 of all that comes before the
    // blocks, each block's the SHA-256 of the last seal and of the SHA-256 of the
    // block as written (both as hex text). So whoever has the blocks' own hashes,
    // but not the blocks, can see that a seal continues an earlier one: the lobby. The lobby passes them round, signed, and every player's
    // demo keeps its answers (Seals records). The battle server's own demos are such
    // files too (server/native/battle_demo.h). tools/demo_check.py compares them.
    //
    // Files come from
    // other players too: every length is checked before anything is read.
    internal enum DemoKind : byte { Received = 1, Sent = 2, Ready = 3, View = 4, End = 5, Seals = 6 }

    internal struct DemoRecord
    {
        public DemoKind Kind;
        public uint Ms;
        public byte[] Data;
    }

    internal static class DemoFile
    {
        public static readonly byte[] Magic = Encoding.ASCII.GetBytes("NAPDEMO1");
        public const int MaxHeader = 1024 * 1024;       // the server's item values are most of it
        public const int MaxBlock = 1024 * 1024;        // unpacked; the recorder's are about BlockSize
        public const int BlockSize = 64 * 1024;
        public const int MaxRecord = ushort.MaxValue;
        public const int RecordHead = 7;
        public const int BlockHead = 16;

        // Deflate: Ionic's in the game (Demos), the system's in the tests.
        public delegate byte[] Packer(byte[] data, int count);
        public delegate Stream Unpacker(Stream packed);

        public static uint Crc(byte[] data, int count)
        {
            uint crc = 0xffffffff;
            for (int i = 0; i < count; i++) crc = Table[(crc ^ data[i]) & 0xff] ^ (crc >> 8);
            return ~crc;
        }

        private static readonly uint[] Table = MakeTable();
        private static uint[] MakeTable()
        {
            uint[] table = new uint[256];
            for (uint i = 0; i < 256; i++)
            {
                uint value = i;
                for (int bit = 0; bit < 8; bit++) value = (value & 1) != 0 ? 0xedb88320 ^ (value >> 1) : value >> 1;
                table[i] = value;
            }
            return table;
        }

        public static void Put(byte[] at, int offset, uint value)
        {
            at[offset] = (byte)value; at[offset + 1] = (byte)(value >> 8);
            at[offset + 2] = (byte)(value >> 16); at[offset + 3] = (byte)(value >> 24);
        }

        public static uint Take(byte[] at, int offset)
        {
            return (uint)(at[offset] | at[offset + 1] << 8 | at[offset + 2] << 16 | at[offset + 3] << 24);
        }
    }

    // Records gathered until a block is full (the game's thread).
    internal sealed class DemoBlock
    {
        public byte[] Data = new byte[DemoFile.BlockSize + 1024];
        public int Count;
        public uint LastMs;

        public bool Full { get { return Count >= DemoFile.BlockSize; } }

        public bool Add(DemoKind kind, uint ms, byte[] bytes, int count)
        {
            if (count > DemoFile.MaxRecord) return false;
            int need = Count + DemoFile.RecordHead + count;
            if (need > DemoFile.MaxBlock) return false;
            if (need > Data.Length) Array.Resize(ref Data, Math.Max(need, Data.Length * 2));
            Data[Count] = (byte)kind;
            DemoFile.Put(Data, Count + 1, ms);
            Data[Count + 5] = (byte)count; Data[Count + 6] = (byte)(count >> 8);
            if (count > 0) Buffer.BlockCopy(bytes, 0, Data, Count + DemoFile.RecordHead, count);
            Count = need;
            LastMs = ms;
            return true;
        }
    }

    // The file being written (the recorder's own thread).
    internal sealed class DemoWriter : IDisposable
    {
        private readonly Stream stream;
        private readonly DemoFile.Packer pack;
        private readonly SHA256 sha = new SHA256Managed();
        private readonly MemoryStream sealing = new MemoryStream();   // what the next seal covers

        public string Id { get; private set; }     // which file: the start of its first seal
        public string Seal { get; private set; }   // up to the last block written
        public string Start { get; private set; }  // before any block
        public string Hash { get; private set; }   // the last block's own
        public int Blocks { get; private set; }
        public long Length { get; private set; }   // the file's

        public DemoWriter(Stream stream, JObject header, byte[] arena, DemoFile.Packer pack)
        {
            this.stream = stream;
            this.pack = pack;
            Write(DemoFile.Magic);
            Part(Encoding.UTF8.GetBytes(header.ToString(Formatting.None)), DemoFile.MaxHeader);
            Part(arena ?? new byte[0], (int)Limits.MaxArenaPack);
            stream.Flush();
            Close();
            Start = Seal;
            Id = Seal.Substring(0, 16);
        }

        private void Write(byte[] data)
        {
            stream.Write(data, 0, data.Length);
            Length += data.Length;
            sealing.Write(data, 0, data.Length);
        }

        private void Close()
        {
            byte[] hash = sha.ComputeHash(sealing.GetBuffer(), 0, (int)sealing.Length);
            StringBuilder hex = new StringBuilder(64);
            foreach (byte b in hash) hex.Append(b.ToString("x2"));
            Seal = hex.ToString();
            sealing.SetLength(0);
        }

        private void Part(byte[] data, int most)
        {
            if (data.Length > most) throw new InvalidDataException("too large for a demo: " + data.Length);
            byte[] head = new byte[8];
            DemoFile.Put(head, 0, (uint)data.Length);
            DemoFile.Put(head, 4, DemoFile.Crc(data, data.Length));
            Write(head);
            Write(data);
        }

        public void Write(DemoBlock block)
        {
            byte[] packed = pack(block.Data, block.Count);
            byte[] head = new byte[DemoFile.BlockHead];
            DemoFile.Put(head, 0, (uint)packed.Length);
            DemoFile.Put(head, 4, (uint)block.Count);
            DemoFile.Put(head, 8, DemoFile.Crc(packed, packed.Length));
            DemoFile.Put(head, 12, block.LastMs);
            string before = Seal;
            Write(head);
            Write(packed);
            stream.Flush();   // a crash costs one block at most
            Close();
            Hash = Seal;
            byte[] both = Encoding.ASCII.GetBytes(before + Hash);
            sealing.Write(both, 0, both.Length);
            Close();
            Blocks++;
        }

        public void Dispose() { stream.Dispose(); }
    }

    // A demo read block by block. Throws InvalidDataException when the start
    // of the file is not a demo's; past that, a bad or cut block ends it.
    internal sealed class DemoReader : IDisposable
    {
        private readonly Stream stream;
        private readonly DemoFile.Unpacker unpack;
        private readonly long arenaAt, blocksAt;
        private byte[] block;
        private int at;
        private uint lastMs;

        public JObject Header { get; private set; }
        public JObject Summary { get; private set; }   // once Next has come to it, or after ReadSummary
        public uint LengthMs { get; private set; }     // after ReadSummary
        public bool Cut { get; private set; }          // it ended without a summary

        public DemoReader(Stream stream, DemoFile.Unpacker unpack)
        {
            this.stream = stream;
            this.unpack = unpack;
            byte[] magic = Exactly(DemoFile.Magic.Length);
            for (int i = 0; magic != null && i < magic.Length; i++) if (magic[i] != DemoFile.Magic[i]) magic = null;
            if (magic == null) throw new InvalidDataException("not a demo");
            byte[] header = Part(DemoFile.MaxHeader);
            if (header == null) throw new InvalidDataException("the demo's header is damaged");
            try { Header = Limits.ParseObject(Encoding.UTF8.GetString(header)); }
            catch (JsonException) { throw new InvalidDataException("the demo's header is damaged"); }
            arenaAt = stream.Position;
            byte[] head = Exactly(8);
            long arena = head == null ? -1L : (long)DemoFile.Take(head, 0);
            if (arena < 0 || arena > Limits.MaxArenaPack || arena > stream.Length - stream.Position)
                throw new InvalidDataException("the demo's arena is damaged");
            blocksAt = stream.Position + arena;
            stream.Position = blocksAt;
        }

        // The arena pack as the server sent it; its hash is checked by who loads it.
        public byte[] Arena()
        {
            long back = stream.Position;
            stream.Position = arenaAt;
            byte[] data = Part((int)Limits.MaxArenaPack);
            stream.Position = back;
            if (data == null) throw new InvalidDataException("the demo's arena is damaged");
            return data;
        }

        // The next record; false at the end. Times never go backwards.
        public bool Next(out DemoRecord record)
        {
            record = new DemoRecord();
            while (block == null || at >= block.Length)
            {
                if (Summary != null || Cut) return false;
                block = Block();
                at = 0;
                if (block == null) { Cut = true; return false; }
            }
            if (block.Length - at < DemoFile.RecordHead) { Cut = true; block = null; return false; }
            int count = block[at + 5] | block[at + 6] << 8;
            if (count > block.Length - at - DemoFile.RecordHead) { Cut = true; block = null; return false; }
            record.Kind = (DemoKind)block[at];
            record.Ms = Math.Max(lastMs, DemoFile.Take(block, at + 1));
            record.Data = new byte[count];
            Buffer.BlockCopy(block, at + DemoFile.RecordHead, record.Data, 0, count);
            at += DemoFile.RecordHead + count;
            lastMs = record.Ms;
            if (record.Kind == DemoKind.End) { Summary = Parsed(record.Data); block = null; return false; }
            return true;
        }

        // The length and the summary without playing it: from block to block,
        // unpacking only the last. Rewind before playing it.
        public void ReadSummary()
        {
            stream.Position = blocksAt;
            long last = -1;
            byte[] head;
            while ((head = Exactly(DemoFile.BlockHead)) != null)
            {
                long packed = DemoFile.Take(head, 0);
                if (DemoProof.IsEnd(head) || packed > stream.Length - stream.Position) break;
                LengthMs = Math.Max(LengthMs, DemoFile.Take(head, 12));
                last = stream.Position - DemoFile.BlockHead;
                stream.Position += packed;
            }
            if (last >= 0)
            {
                stream.Position = last;
                block = Block();
                at = 0;
                DemoRecord record;
                while (block != null && Next(out record)) { }
            }
            Cut = Summary == null;
            stream.Position = blocksAt;
            block = null; at = 0; lastMs = 0;
        }

        // Back to the first record.
        public void Rewind()
        {
            stream.Position = blocksAt;
            block = null; at = 0; lastMs = 0;
            Summary = null; Cut = false;
        }

        private static JObject Parsed(byte[] data)
        {
            try { return Limits.ParseObject(Encoding.UTF8.GetString(data)); }
            catch (JsonException) { return new JObject(); }
        }

        private byte[] Block()
        {
            byte[] head = Exactly(DemoFile.BlockHead);
            if (head == null) return null;
            uint packed = DemoFile.Take(head, 0), length = DemoFile.Take(head, 4);
            if (packed == 0 || length == 0 || packed > DemoFile.MaxBlock * 2 || length > DemoFile.MaxBlock) return null;
            byte[] data = Exactly((int)packed);
            if (data == null || DemoFile.Crc(data, data.Length) != DemoFile.Take(head, 8)) return null;
            try
            {
                byte[] result = new byte[length];
                using (Stream open = unpack(new MemoryStream(data)))
                {
                    if (Fill(open, result) != result.Length || open.ReadByte() >= 0) return null;   // not the length it said
                }
                return result;
            }
            catch (Exception) { return null; }   // each unpacker has its own exceptions for bad data
        }

        private byte[] Part(int most)
        {
            byte[] head = Exactly(8);
            if (head == null) return null;
            uint length = DemoFile.Take(head, 0);
            if (length > most) return null;
            byte[] data = Exactly((int)length);
            return data != null && DemoFile.Crc(data, data.Length) == DemoFile.Take(head, 4) ? data : null;
        }

        private byte[] Exactly(int count)
        {
            if (count > stream.Length - stream.Position) return null;
            byte[] data = new byte[count];
            return Fill(stream, data) == count ? data : null;
        }

        private static int Fill(Stream from, byte[] into)
        {
            int got = 0, more;
            while (got < into.Length && (more = from.Read(into, got, into.Length - got)) > 0) got += more;
            return got;
        }

        public void Dispose() { stream.Dispose(); }
    }
}
