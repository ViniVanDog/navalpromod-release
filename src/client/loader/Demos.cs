using System;
using System.IO;
using Ionic.Zlib;
using NavalAction.Common.Battle.Message;

namespace Promod.Client
{
    internal static class Demos
    {
        internal static string Folder { get { return Path.Combine(Log.Folder, "demos"); } }

        // One recording's packer. It keeps its tables from block to block: new
        // ones each time are half a megabyte the game would have to clean up.
        internal static DemoFile.Packer Packer()
        {
            ZlibCodec codec = null;
            byte[] room = new byte[0];
            return delegate(byte[] data, int count)
            {
                if (codec == null) { codec = new ZlibCodec(); codec.InitializeDeflate(CompressionLevel.BestSpeed, false); }
                else codec.ResetDeflate();
                if (room.Length < count + count / 100 + 1024) room = new byte[count + count / 100 + 1024];
                codec.InputBuffer = data; codec.NextIn = 0; codec.AvailableBytesIn = count;
                codec.OutputBuffer = room; codec.NextOut = 0; codec.AvailableBytesOut = room.Length;
                if (codec.Deflate(FlushType.Finish) != ZlibConstants.Z_STREAM_END) throw new InvalidDataException("a block could not be packed");
                byte[] packed = new byte[codec.NextOut];
                Buffer.BlockCopy(room, 0, packed, 0, packed.Length);
                return packed;
            };
        }

        internal static Stream Unpack(Stream packed) { return new DeflateStream(packed, CompressionMode.Decompress); }

        // Only what a battle server sends: the four parts of the game that listen in a battle.
        internal static bool Playable(byte[] message)
        {
            if (message.Length < 2) return false;
            switch ((MessageHandler)message[0])
            {
                case MessageHandler.BattleInformationManager:
                case MessageHandler.ShipsManager:
                case MessageHandler.EnvironmentManager:
                case MessageHandler.BattleChatManager: return true;
                default: return false;
            }
        }
    }
}
