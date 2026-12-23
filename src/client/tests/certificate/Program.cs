using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Net.Sockets;
using System.Reflection;
using System.Security.Cryptography;
using System.Security.Cryptography.X509Certificates;
using System.Text;
using Org.BouncyCastle.Crypto.Tls;
using Org.BouncyCastle.Security;
using GameCertificate = Org.BouncyCastle.X509.X509Certificate;
using CertificateRequest = System.Security.Cryptography.X509Certificates.CertificateRequest;

// promod-client-certificate <Managed folder> <saved chain.pem> [--live]
//
// PublicCertificate on the game's own BouncyCastle: the master's saved chain,
// then chains made here that are wrong in one way each. --live also asks the
// real master for its list through the game's own TLS client.
namespace Promod.Client
{
    internal static class Program
    {
        private const string Host = "master.navalpromod.org";
        private static int failed, passed;

        private static int Main(string[] args)
        {
            AppDomain.CurrentDomain.AssemblyResolve += (_, wanted) =>
            {
                string file = Path.Combine(args[0], new AssemblyName(wanted.Name).Name + ".dll");
                return File.Exists(file) ? Assembly.LoadFrom(file) : null;
            };
            Run(args);
            System.Console.WriteLine($"{passed} checks passed, {failed} failed");
            return failed == 0 ? 0 : 1;
        }

        private static void Check(string what, string wanted, string got)
        {
            bool ok = wanted == null ? got == null : got != null && got.Contains(wanted);
            if (ok) passed++; else failed++;
            System.Console.WriteLine((ok ? "ok    " : "FAIL  ") + what + (got == null ? "" : ": " + got));
        }

        private static void Run(string[] args)
        {
            // The master's chain as served in December 2026.
            List<GameCertificate> saved = PublicCertificate.Read(File.ReadAllText(args[1]));
            List<GameCertificate> roots = PublicCertificate.Roots();
            DateTime then = new DateTime(2027, 1, 10, 0, 0, 0, DateTimeKind.Utc);
            Check("two roots built in", "2", roots.Count.ToString());
            Check("the master's own chain", null, PublicCertificate.Refuse(Host, saved, roots, then));
            Check("without the extra root at its end", null, PublicCertificate.Refuse(Host, saved.Take(3).ToList(), roots, then));
            Check("another host", "not for evil.example", PublicCertificate.Refuse("evil.example", saved, roots, then));
            Check("after it runs out", "valid from", PublicCertificate.Refuse(Host, saved, roots, then.AddYears(1)));
            Check("before it starts", "valid from", PublicCertificate.Refuse(Host, saved, roots, then.AddYears(-1)));
            Check("its issuer left out", "not signed by", PublicCertificate.Refuse(Host, new[] { saved[0], saved[2] }, roots, then));
            Check("alone", "not signed by a root", PublicCertificate.Refuse(Host, new[] { saved[0] }, roots, then));
            Check("no certificate", "no certificate", PublicCertificate.Refuse(Host, new GameCertificate[0], roots, then));

            // Chains of our own, wrong in one way each.
            DateTime now = DateTime.UtcNow;
            var root = Made.Authority("CN=Test Root", null, null);
            var middle = Made.Authority("CN=Test Middle", root, 0);
            var trusted = new List<GameCertificate> { root.Game };
            string Try(string host, params Made[] chain) => PublicCertificate.Refuse(host, chain.Select(c => c.Game).ToList(), trusted, now);
            Check("a good chain", null, Try("a.example.org", Made.Server("a.example.org", middle), middle));
            Check("a good chain, RSA", null, Try("a.example.org", Made.Server("a.example.org", middle, rsa: true), middle));
            Check("a wildcard, one label", null, Try("a.example.org", Made.Server("*.example.org", middle), middle));
            Check("a wildcard, two labels", "not for", Try("a.b.example.org", Made.Server("*.example.org", middle), middle));
            Check("a wildcard over a top-level domain", "not for", Try("example.org", Made.Server("*.org", middle), middle));
            Check("a longer name that ends the same", "not for", Try("evilexample.org", Made.Server("example.org", middle), middle));
            Check("only the old common name", "not for", Try("a.example.org", Made.Server(null, middle, commonName: "a.example.org"), middle));
            Check("a server's certificate used as an issuer", "may not issue", Try("a.example.org",
                Made.Server("a.example.org", Made.Server("other.example.org", middle, out Made other)), other, middle));
            var deeper = Made.Authority("CN=Too Deep", middle, null);
            Check("one issuer more than allowed", "may not issue", Try("a.example.org", Made.Server("a.example.org", deeper), deeper, middle));
            Check("an issuer that may not sign", "may not sign", Try("a.example.org",
                Made.Server("a.example.org", Made.Authority("CN=No Sign", root, 0, out Made mute, X509KeyUsageFlags.CrlSign)), mute));
            var fakeRoot = Made.Authority("CN=Test Root", null, null);
            var fakeMiddle = Made.Authority("CN=Test Middle", fakeRoot, 0);
            Check("a root with our root's name but another key", "not signed by", Try("a.example.org", Made.Server("a.example.org", fakeMiddle), fakeMiddle, fakeRoot));
            Check("issuer's name right, signature wrong", "is not signed by the next", Try("a.example.org", Made.Server("a.example.org", fakeMiddle), middle));
            Check("itself its own root", "not signed by a root", Try("a.example.org", Made.Authority("CN=a.example.org", null, null, name: "a.example.org")));
            Check("not a server's", "not a server's", Try("a.example.org", Made.Server("a.example.org", middle, use: "1.3.6.1.5.5.7.3.2"), middle));
            Check("expired", "valid from", Try("a.example.org", Made.Server("a.example.org", middle, days: -1), middle));
            Check("a critical extension not understood", "critical extension", Try("a.example.org", Made.Server("a.example.org", middle, odd: true), middle));
            Check("for the wrong root list", "not signed by", PublicCertificate.Refuse("a.example.org", new[] { Made.Server("a.example.org", middle).Game, middle.Game }, roots, now));

            if (args.Contains("--live")) Live(roots);
        }

        // The whole way: the game's TLS client, this check, the server list.
        private static void Live(List<GameCertificate> roots)
        {
            using var tcp = new TcpClient(Host, 443);
            var tls = new TlsClientProtocol(tcp.GetStream(), new SecureRandom());
            var verifier = new Verifier(roots);
            tls.Connect(new LegacyTlsClient(new Uri("https://" + Host), verifier, null, new List<string> { Host }));
            Check("live: the certificate", null, verifier.Why);
            byte[] request = Encoding.ASCII.GetBytes("GET /v1/servers HTTP/1.1\r\nHost: " + Host + "\r\nConnection: close\r\n\r\n");
            tls.Stream.Write(request, 0, request.Length);
            var answer = new StringBuilder();
            var buffer = new byte[8192];
            try { for (int n; (n = tls.Stream.Read(buffer, 0, buffer.Length)) > 0;) answer.Append(Encoding.UTF8.GetString(buffer, 0, n)); }
            catch (IOException) when (answer.Length > 0) { }
            Check("live: the server list", "HTTP/1.1 200", answer.ToString().Split('\r')[0]);
            Check("live: countries in it", "\"country\":", answer.ToString().Contains("\"country\":") ? "\"country\":" : "none");
        }

        private sealed class Verifier : ICertificateVerifyer
        {
            private readonly List<GameCertificate> roots;
            public string Why = "never asked";
            public Verifier(List<GameCertificate> roots) { this.roots = roots; }
            public bool IsValid(Uri target, Org.BouncyCastle.Asn1.X509.X509CertificateStructure[] chain)
            {
                Why = PublicCertificate.Refuse(target.Host, chain.Select(c => new GameCertificate(c)).ToList(), roots, DateTime.UtcNow);
                return Why == null;
            }
        }
    }

    // A certificate made here, with its key.
    internal sealed class Made
    {
        public GameCertificate Game;
        private X509Certificate2 own;

        public static Made Authority(string subject, Made issuer, int? below, out Made same, X509KeyUsageFlags usage = X509KeyUsageFlags.KeyCertSign)
            => same = Authority(subject, issuer, below, usage);

        public static Made Authority(string subject, Made issuer, int? below, X509KeyUsageFlags usage = X509KeyUsageFlags.KeyCertSign, string name = null)
        {
            var key = ECDsa.Create(ECCurve.NamedCurves.nistP384);
            var request = new CertificateRequest(subject, key, HashAlgorithmName.SHA384);
            request.CertificateExtensions.Add(new X509BasicConstraintsExtension(true, below.HasValue, below ?? 0, true));
            request.CertificateExtensions.Add(new X509KeyUsageExtension(usage, true));
            if (name != null) Name(request, name);
            return Sign(request, issuer, 100, key);
        }

        public static Made Server(string name, Made issuer, out Made same) => same = Server(name, issuer);

        public static Made Server(string name, Made issuer, bool rsa = false, string commonName = "server", string use = "1.3.6.1.5.5.7.3.1", int days = 30, bool odd = false)
        {
            using var rsaKey = RSA.Create(2048);
            var key = ECDsa.Create(ECCurve.NamedCurves.nistP256);
            var request = rsa ? new CertificateRequest("CN=" + commonName, rsaKey, HashAlgorithmName.SHA256, RSASignaturePadding.Pkcs1)
                              : new CertificateRequest("CN=" + commonName, key, HashAlgorithmName.SHA256);
            request.CertificateExtensions.Add(new X509EnhancedKeyUsageExtension(new OidCollection { new Oid(use) }, false));
            if (name != null) Name(request, name);
            if (odd) request.CertificateExtensions.Add(new X509Extension("1.2.3.4.5", new byte[] { 5, 0 }, true));
            return Sign(request, issuer, days, rsa ? null : key);
        }

        private static void Name(CertificateRequest request, string name)
        {
            var names = new SubjectAlternativeNameBuilder(); names.AddDnsName(name);
            request.CertificateExtensions.Add(names.Build());
        }

        private static Made Sign(CertificateRequest request, Made issuer, int days, ECDsa key)
        {
            DateTimeOffset from = DateTimeOffset.UtcNow.AddDays(-90), to = DateTimeOffset.UtcNow.AddDays(days);
            X509Certificate2 made;
            if (issuer == null) made = request.CreateSelfSigned(from, to);
            else
            {
                var signer = X509SignatureGenerator.CreateForECDsa(issuer.own.GetECDsaPrivateKey());
                made = request.Create(issuer.own.SubjectName, signer, from, to, RandomNumberGenerator.GetBytes(8));
                if (key != null) made = made.CopyWithPrivateKey(key);
            }
            return new Made { own = made, Game = PublicCertificate.Read(made.ExportCertificatePem())[0] };
        }
    }
}
