using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Runtime.CompilerServices;
using System.Text;
using BestHTTP;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // JSON over HTTP with the game's own BestHTTP. Replies are queued and
    // delivered from Driver.Update on the main thread, with the time taken
    // (not the browser's ping: BestHTTP answers once per frame; see Ping).
    internal static class Http
    {
        public delegate void Reply(JObject body, string error, int status, float milliseconds);

        private struct Done
        {
            public Reply Callback;
            public JObject Body;
            public string Error;
            public int Status;
            public float Milliseconds;
        }

        private static readonly object Gate = new object();
        private static readonly List<Done> Finished = new List<Done>();

        // The profile's TLS ports and key pins (Tls.cs); set by Driver.Awake.
        public static TlsBook Book;
        // The answers waited for: given up by Deliver when they take too long (AnswerClock).
        private sealed class Waiting { public AnswerClock Clock; public Action GiveUp; public Func<bool> Answered; }
        private static readonly List<Waiting> Out = new List<Waiting>();
        private const double WholeDownload = 900;   // seconds: an arena pack or an update on a slow line
        private static readonly Stopwatch Frames = new Stopwatch();

        private static readonly List<string> FellBack = new List<string>();   // logged once each

        public static void Get(string url, Reply callback)
        {
            Send(url, HTTPMethods.Get, null, null, callback);
        }

        public static void Post(string url, JObject body, string session, Reply callback)
        {
            Send(url, HTTPMethods.Post, body ?? new JObject(), session, callback);
        }

        private static void Send(string url, HTTPMethods method, JObject body, string session, Reply callback)
        {
            Stopwatch clock = Stopwatch.StartNew();
            // A join may wait on Steam's check (the server gives it 20 s).
            int timeout = url.EndsWith("/promod/join", StringComparison.Ordinal) ? 30 : 8;
            byte[] raw = body != null ? Encoding.UTF8.GetBytes(body.ToString(Newtonsoft.Json.Formatting.None)) : null;
            Fetch(url, method, raw, session, Limits.MaxJson, timeout, timeout + 12, delegate(int status, byte[] data, string failure, string location)
            {
                Done done = new Done { Callback = callback, Milliseconds = (float)clock.Elapsed.TotalMilliseconds, Status = status };
                if (failure != null) done.Error = failure;
                else LobbySession.Interpret(status, Encoding.UTF8.GetString(data), out done.Body, out done.Error);
                lock (Gate) Finished.Add(done);
            });
        }

        public delegate void Bytes(byte[] body, string error);

        // A binary download (the arena pack, an update) of at most maxBytes,
        // delivered like the JSON replies.
        // followRelease: the update's installer, whose master (or file host)
        // may answer with one redirect to an https:// file host
        // (UpdateChecks.DownloadRedirect). fileHost: url is the signed
        // release's own address for the file (a GitHub release), so any
        // certificate will do: the signed size and sha256 check the bytes.
        public static void GetBytes(string url, long maxBytes, Bytes callback, int timeoutSeconds = 60, bool followRelease = false,
                                    bool fileHost = false)
        {
            Fetch(url, HTTPMethods.Get, null, null, maxBytes, timeoutSeconds, WholeDownload, delegate(int status, byte[] data, string failure, string location)
            {
                Uri next = followRelease && failure == null ? UpdateChecks.DownloadRedirect(status, location) : null;
                if (next != null)
                {
                    // The release's own file host: the signed size and sha256 check the bytes.
                    Fetch(next.AbsoluteUri, HTTPMethods.Get, null, null, maxBytes, timeoutSeconds, WholeDownload, delegate(int status2, byte[] data2, string failure2, string location2)
                    {
                        string error2 = failure2 ?? (status2 != 200 ? "HTTP " + status2 : null);
                        byte[] body2 = error2 == null ? data2 : null;
                        Done done2 = new Done();
                        done2.Callback = delegate { callback(body2, error2); };
                        lock (Gate) Finished.Add(done2);
                    }, true);
                    return;
                }
                string error = failure ?? (status != 200 ? "HTTP " + status : null);
                byte[] body = error == null ? data : null;
                Done done = new Done();
                done.Callback = delegate { callback(body, error); };
                lock (Gate) Finished.Add(done);
            }, fileHost);
        }

        // One request whose answer is read as it streams in and refused past
        // maxBytes, and which follows no redirect itself (GetBytes may take
        // one, checked, for the installer).
        // finish(status, body, null, location) once, or finish(status, null, why, null).
        // An https:// URL is checked against the book's pins (anyCertificate:
        // a file whose bytes the signed release checks, so no pin is needed).
        // An https:// server URL that has never answered is tried once over
        // plain HTTP if TLS fails for any reason but a refused key.
        // whole: the most seconds for all of the answer (AnswerClock).
        private static void Fetch(string url, HTTPMethods method, byte[] raw, string session, long maxBytes, int timeoutSeconds, double whole,
                                  Action<int, byte[], string, string> finish, bool anyCertificate = false)
        {
            CertificateCheck check = null;
            if (url.StartsWith("https://", StringComparison.OrdinalIgnoreCase))
            {
                check = new CertificateCheck(url, anyCertificate);
                Action<int, byte[], string, string> secure = finish;
                finish = delegate(int status, byte[] body, string failure, string location)
                {
                    if (check.Refused != null) { secure(0, null, check.Refused, null); return; }
                    if (status > 0) { if (Book != null) Book.Answered(url); secure(status, body, failure, location); return; }
                    string plain = Book != null && !anyCertificate ? Book.Fallback(url) : null;
                    if (plain == null) { secure(status, body, failure, location); return; }
                    lock (Gate)
                        if (!FellBack.Contains(Tls.Authority(url)))
                        {
                            FellBack.Add(Tls.Authority(url));
                            Log.Info("TLS to " + Tls.Authority(url) + " failed (" + failure + "); using plain HTTP until it works");
                        }
                    Fetch(plain, method, raw, session, maxBytes, timeoutSeconds, whole, secure);
                };
            }
            BodyBuffer received = new BodyBuffer(maxBytes);
            bool delivered = false;
            HTTPRequest request = null;
            Waiting waiting = new Waiting { Clock = new AnswerClock(whole, Math.Min(whole, timeoutSeconds + 12)), Answered = () => delivered };
            waiting.GiveUp = delegate
            {
                if (delivered) return;
                delivered = true;
                try { if (request != null) request.Abort(); } catch (Exception) { }
                finish(0, null, Lang.T("connection.no_answer"), null);
            };
            try
            {
                request = new HTTPRequest(new Uri(url), method, true, true,
                    delegate(HTTPRequest sent, HTTPResponse response)
                    {
                        if (delivered) return;
                        waiting.Clock.Heard();
                        if (response == null)
                        {
                            delivered = true;
                            finish(0, null, sent.Exception != null ? sent.Exception.Message : Lang.T("connection.no_answer"), null);
                            return;
                        }
                        // A Content-Length already too long is refused before any of the body.
                        bool tooLong = BodyBuffer.DeclaredTooLong(response.GetFirstHeaderValue("content-length"), maxBytes);
                        List<byte[]> fragments = response.GetStreamedFragments();
                        if (fragments != null && !tooLong)
                            foreach (byte[] fragment in fragments)
                                if (!received.Add(fragment)) break;
                        if (tooLong || received.Over)
                        {
                            delivered = true;
                            try { sent.Abort(); } catch (Exception) { }
                            finish(response.StatusCode, null, Lang.T("connection.answer_too_large", maxBytes), null);
                            return;
                        }
                        if (response.IsStreamingFinished)
                        {
                            delivered = true;
                            finish(response.StatusCode, received.ToArray(), null, response.GetFirstHeaderValue("location"));
                        }
                        else if (sent.State != HTTPRequestStates.Processing)
                        {
                            delivered = true;
                            finish(response.StatusCode, null, sent.Exception != null ? sent.Exception.Message : Lang.T("connection.answer_broke_off"), null);
                        }
                    });
                request.UseStreaming = true;
                request.StreamFragmentSize = 64 * 1024;
                request.MaxRedirects = 0;
                request.Timeout = TimeSpan.FromSeconds(timeoutSeconds);
                request.ConnectTimeout = TimeSpan.FromSeconds(4);
                if (check != null)
                {
                    string why = check.Attach(request);
                    if (why != null)
                    {
                        delivered = true;
                        finish(0, null, why, null);
                        return;
                    }
                }
                if (session != null) request.AddHeader(LobbySession.SessionHeader, session);
                if (raw != null)
                {
                    request.AddHeader("Content-Type", "application/json");
                    request.RawData = raw;
                }
                lock (Gate) Out.Add(waiting);
                request.Send();
            }
            catch (Exception exception)
            {
                if (!delivered)
                {
                    delivered = true;
                    finish(0, null, exception.Message, null);
                }
            }
        }

        // Once a frame, on the main thread.
        private static void Watch()
        {
            double frame = Frames.Elapsed.TotalSeconds;
            Frames.Reset();
            Frames.Start();
            List<Waiting> late = null;
            lock (Gate)
                for (int i = Out.Count - 1; i >= 0; i--)
                {
                    bool answered = Out[i].Answered();
                    if (!answered && !Out[i].Clock.Over(frame)) continue;
                    if (!answered) (late ?? (late = new List<Waiting>())).Add(Out[i]);
                    Out.RemoveAt(i);
                }
            if (late != null) foreach (Waiting waiting in late) waiting.GiveUp();
        }

        public static void Deliver()
        {
            Watch();
            Done[] ready;
            lock (Gate)
            {
                if (Finished.Count == 0) return;
                ready = Finished.ToArray();
                Finished.Clear();
            }
            foreach (Done done in ready)
            {
                try { done.Callback(done.Body, done.Error, done.Status, done.Milliseconds); }
                catch (Exception exception) { Log.Error("HTTP reply", exception); }
            }
        }

        // "host", "host:port" or "http://host:port" -> "http://host:port"
        // (Rules.ServerUrl), or its TLS port as https:// once the server
        // advertised one (TlsBook.Dial).
        public static string ServerUrl(string address, int defaultPort)
        {
            string url = Rules.ServerUrl(address, defaultPort);
            return Book != null ? Book.Dial(url) : url;
        }

        // Each https:// request carries its own key check. It is attached by reflection, as the game's BestHTTP version
        // is not known when this is built: the check needs the request's
        // CustomCertificationValidator event, which BestHTTP calls from its
        // SslStream path, so its other TLS path (UseAlternateSSL, BouncyCastle,
        // which never calls it) is turned off for the request. Without either
        // the request is not sent: no https:// without a key check.
        private sealed class CertificateCheck
        {
            private readonly string url, authority;
            private readonly bool any;
            public volatile string Refused;   // why the key was refused, for the player

            private static bool logged;

            public CertificateCheck(string url, bool any)
            {
                this.url = url;
                this.any = any;
                authority = Tls.Authority(url);
            }

            // The game's BestHTTP (read from its Assembly-CSharp) connects
            // https in one of two ways. UseAlternateSSL (its default) uses its
            // own BouncyCastle TLS 1.2 client, checked through
            // CustomCertificateVerifyer. The other way is Mono's
            // SslStream, which in this game's old Mono speaks only TLS 1.0
            // without ECDHE, so it can't reach the lobby's P-256 certificate
            // or a current reverse proxy. So: BouncyCastle, with this check
            // as its verifier.
            public string Attach(HTTPRequest request)
            {
                try
                {
                    UseVerifier(request);
                }
                catch (Exception exception)   // a game build whose BestHTTP lacks these
                {
                    Log.Error("TLS check for " + authority, exception);
                    return Lang.T("connection.this_games_web_library_cannot");
                }
                if (!logged)
                {
                    logged = true;
                    Log.Info("TLS: BestHTTP " + request.GetType().Assembly.GetName().Version + ", BouncyCastle client with a pinned key check");
                }
                return null;
            }

            // Kept apart so a missing type fails here, inside Attach's catch.
            [MethodImpl(MethodImplOptions.NoInlining)]
            private void UseVerifier(HTTPRequest request)
            {
                request.UseAlternateSSL = true;
                request.CustomCertificateVerifyer = new PinVerifier(this);
            }

            private sealed class PinVerifier : Org.BouncyCastle.Crypto.Tls.ICertificateVerifyer
            {
                private readonly CertificateCheck check;
                public PinVerifier(CertificateCheck check) { this.check = check; }

                // The server's chain, its own certificate first: the one whose
                // key signs the handshake.
                public bool IsValid(Uri target, Org.BouncyCastle.Asn1.X509.X509CertificateStructure[] chain)
                {
                    byte[] der = null;
                    try { der = chain != null && chain.Length > 0 && chain[0] != null ? chain[0].GetEncoded() : null; }
                    catch (Exception) { }
                    if (check.authority == MasterAuthority && !check.any) return check.Public(target, chain, der);
                    return check.Validate(target, der);
                }
            }

            // The project's master: a public certificate, checked in full
            // (PublicCertificate), then known by its bytes until the game
            // closes: the signatures take the game's Mono a while.
            private static readonly string MasterAuthority = Tls.Authority(Profile.DefaultMaster);
            private static string goodCertificate;

            private bool Public(Uri target, Org.BouncyCastle.Asn1.X509.X509CertificateStructure[] chain, byte[] der)
            {
                string why;
                try
                {
                    if (der == null || target == null || Tls.Authority(target) != authority) why = "no certificate";
                    else
                    {
                        string seen = Convert.ToBase64String(der);
                        if (seen == goodCertificate) return true;
                        List<Org.BouncyCastle.X509.X509Certificate> certificates = new List<Org.BouncyCastle.X509.X509Certificate>();
                        foreach (Org.BouncyCastle.Asn1.X509.X509CertificateStructure each in chain) certificates.Add(new Org.BouncyCastle.X509.X509Certificate(each));
                        Stopwatch clock = Stopwatch.StartNew();
                        why = PublicCertificate.Refuse(target.Host, certificates, PublicCertificate.Roots(), DateTime.UtcNow);
                        if (why == null)
                        {
                            goodCertificate = seen;
                            Log.Info("TLS: " + authority + " proved itself by its public certificate (" + clock.ElapsedMilliseconds + " ms)");
                            return true;
                        }
                    }
                }
                catch (Exception exception) { why = exception.Message; }
                Log.Info("TLS: " + authority + " refused: " + why);
                Refused = Lang.T("connection.its_certificate_is_not_valid", why);
                return false;
            }

            // true lets the connection on (on BestHTTP's connection thread).
            public bool Validate(Uri target, byte[] certificate)
            {
                if (any) return true;
                string at = target != null ? Tls.Authority(target) : null;
                string pin = null;
                try { pin = certificate != null ? Tls.Pin(certificate) : null; }
                catch (Exception) { }
                TlsBook.Verdict verdict = Book != null && authority != null && at == authority ? Book.Check(authority, pin) : TlsBook.Verdict.Refuse;
                if (verdict == TlsBook.Verdict.Remembered) Log.Info("TLS: " + authority + " key pinned on first use: " + pin);
                if (verdict != TlsBook.Verdict.Refuse) return true;
                Log.Info("TLS: " + authority + " showed key " + (pin ?? "(unreadable)") + (at == authority ? "" : " at " + at) + ", not the one pinned; refused");
                Refused = Lang.T("connection.this_servers_encryption_key_is");
                return false;
            }
        }
    }
}
