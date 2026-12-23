using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Net;
using System.Net.Sockets;
using System.Threading;

namespace Promod.Client
{
    // The server browser's ping: the time a TCP connect to the lobby takes,
    // which is one round trip (SYN, SYN-ACK), the best of three. Measured on
    // a worker thread, so the game's frame rate is not part of it; an HTTP
    // request through BestHTTP is answered only once per frame. Results are
    // delivered from Driver.Update on the main thread.
    internal static class Ping
    {
        public delegate void Result(float milliseconds);  // < 0: no answer

        private const int Tries = 3;
        private const int TimeoutMs = 2000;

        private static readonly object Gate = new object();
        private static readonly List<KeyValuePair<Result, float>> Finished = new List<KeyValuePair<Result, float>>();

        // publicOnly (a server a master listed): no connect to a name that
        // resolves to a loopback, private or link-local address, or to any
        // such address among others (Rules.ListedReachable).
        public static void Measure(string url, Result callback, bool publicOnly = false)
        {
            Uri uri;
            if (!Uri.TryCreate(url, UriKind.Absolute, out uri)) return;
            string host = uri.Host;
            int port = uri.Port;
            ThreadPool.QueueUserWorkItem(delegate
            {
                float best = -1;
                try
                {
                    IPAddress address = null;
                    IPAddress[] all = Dns.GetHostAddresses(host);
                    if (publicOnly && !Rules.ListedReachable(all)) all = new IPAddress[0];
                    foreach (IPAddress candidate in all)
                        if (address == null || candidate.AddressFamily == AddressFamily.InterNetwork && address.AddressFamily != AddressFamily.InterNetwork)
                            address = candidate;
                    for (int i = 0; address != null && i < Tries; i++)
                    {
                        using (Socket socket = new Socket(address.AddressFamily, SocketType.Stream, ProtocolType.Tcp))
                        {
                            Stopwatch clock = Stopwatch.StartNew();
                            IAsyncResult pending = socket.BeginConnect(address, port, null, null);
                            if (!pending.AsyncWaitHandle.WaitOne(TimeoutMs)) break;
                            socket.EndConnect(pending);
                            float ms = (float)clock.Elapsed.TotalMilliseconds;
                            if (best < 0 || ms < best) best = ms;
                        }
                    }
                }
                catch (Exception) { }
                lock (Gate) Finished.Add(new KeyValuePair<Result, float>(callback, best));
            });
        }

        // Calls back on the main thread with 1 when the URL's host resolves,
        // and only to public addresses (Rules.ListedReachable), else with -1.
        public static void CheckPublic(string url, Result callback)
        {
            Uri uri;
            if (!Uri.TryCreate(url, UriKind.Absolute, out uri)) { lock (Gate) Finished.Add(new KeyValuePair<Result, float>(callback, -1)); return; }
            string host = uri.Host;
            ThreadPool.QueueUserWorkItem(delegate
            {
                float verdict = -1;
                try { if (Rules.ListedReachable(Dns.GetHostAddresses(host))) verdict = 1; }
                catch (Exception) { }
                lock (Gate) Finished.Add(new KeyValuePair<Result, float>(callback, verdict));
            });
        }

        public static void Deliver()
        {
            List<KeyValuePair<Result, float>> ready;
            lock (Gate)
            {
                if (Finished.Count == 0) return;
                ready = new List<KeyValuePair<Result, float>>(Finished);
                Finished.Clear();
            }
            foreach (KeyValuePair<Result, float> done in ready)
            {
                try { done.Key(done.Value); }
                catch (Exception exception) { Log.Error("Ping", exception); }
            }
        }
    }
}
