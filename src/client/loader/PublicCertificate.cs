using System;
using System.Collections;
using System.Collections.Generic;
using System.IO;
using Org.BouncyCastle.Asn1;
using Org.BouncyCastle.Asn1.X509;
using Org.BouncyCastle.X509;

namespace Promod.Client
{
    // The project's master has a public certificate (Let's Encrypt), renewed
    // every two months with a new key, so it can't be pinned as the game
    // servers' own certificates are (Tls.cs). It is checked as a web browser
    // would: issued for that name, in date, and signed, step by step, by one
    // of Let's Encrypt's two roots, which are built in (public_roots.pem,
    // valid to 2035 and 2040). The game's Mono has no root store to ask; the
    // signatures are checked by the BouncyCastle inside the game's BestHTTP.
    // Revocation is not checked.
    internal static class PublicCertificate
    {
        internal const string DataName = "public_roots.pem";
        private const int MaxChain = 8, KeyCertSign = 5, DnsName = 2;
        private const string ServerAuth = "1.3.6.1.5.5.7.3.1";
        // basicConstraints, keyUsage, extKeyUsage, subjectAltName: the
        // extensions understood here. A critical one besides them refuses.
        private static readonly string[] Understood = { "2.5.29.19", "2.5.29.15", "2.5.29.37", "2.5.29.17" };

        private static List<X509Certificate> builtIn;

        internal static List<X509Certificate> Roots()
        {
            if (builtIn != null) return builtIn;
            using (Stream data = typeof(PublicCertificate).Assembly.GetManifestResourceStream(DataName))
            {
                if (data == null) throw new InvalidDataException(DataName + " was not built in");
                using (StreamReader reader = new StreamReader(data)) return builtIn = Read(reader.ReadToEnd());
            }
        }

        // The certificates of a PEM text, in order.
        internal static List<X509Certificate> Read(string pem)
        {
            const string begin = "-----BEGIN CERTIFICATE-----", end = "-----END CERTIFICATE-----";
            List<X509Certificate> found = new List<X509Certificate>();
            for (int at = pem.IndexOf(begin, StringComparison.Ordinal); at >= 0; at = pem.IndexOf(begin, at + 1, StringComparison.Ordinal))
            {
                int from = at + begin.Length, to = pem.IndexOf(end, from, StringComparison.Ordinal);
                if (to < 0) throw new InvalidDataException("a certificate without its end");
                found.Add(new X509Certificate(X509CertificateStructure.GetInstance(Asn1Object.FromByteArray(Convert.FromBase64String(pem.Substring(from, to - from))))));
            }
            return found;
        }

        // null when the chain (the server's own certificate first) proves the
        // host; otherwise why not, for the log. Anything unreadable refuses.
        internal static string Refuse(string host, IList<X509Certificate> chain, IList<X509Certificate> roots, DateTime utc)
        {
            try
            {
                if (chain == null || chain.Count == 0) return "no certificate";
                if (chain.Count > MaxChain) return "a chain of " + chain.Count + " certificates";
                if (!Names(chain[0], host)) return "the certificate is not for " + host;
                IList uses = chain[0].GetExtendedKeyUsage();
                if (uses != null && !uses.Contains(ServerAuth)) return "the certificate is not a server's";
                for (int i = 0; i < chain.Count; i++)
                {
                    X509Certificate certificate = chain[i];
                    if (!certificate.IsValid(utc))
                        return "certificate " + i + " is valid from " + certificate.NotBefore.ToString("yyyy-MM-dd") + " to " + certificate.NotAfter.ToString("yyyy-MM-dd")
                               + "; this PC's clock says " + utc.ToString("yyyy-MM-dd");
                    ICollection critical = certificate.GetCriticalExtensionOids();
                    if (critical != null)
                        foreach (object oid in critical)
                            if (Array.IndexOf(Understood, oid.ToString()) < 0) return "certificate " + i + " has a critical extension not understood: " + oid;
                    if (i > 0)
                    {
                        // An issuer: a CA, allowed this many CAs below it, and to sign certificates.
                        if (certificate.GetBasicConstraints() < i - 1) return "certificate " + i + " may not issue certificate " + (i - 1);
                        bool[] usage = certificate.GetKeyUsage();
                        if (usage != null && !usage[KeyCertSign]) return "certificate " + i + " may not sign certificates";
                    }
                    foreach (X509Certificate root in roots)
                        if (Signed(certificate, root)) return root.IsValid(utc) ? null : "its root has expired";
                    if (i + 1 == chain.Count) return "not signed by a root known here: " + certificate.IssuerDN;
                    if (!Signed(certificate, chain[i + 1])) return "certificate " + i + " is not signed by the next one";
                }
                return "no certificate";
            }
            catch (Exception exception) { return "unreadable certificate: " + exception.Message; }
        }

        private static bool Signed(X509Certificate certificate, X509Certificate issuer)
        {
            if (!certificate.IssuerDN.Equivalent(issuer.SubjectDN)) return false;
            try { certificate.Verify(issuer.GetPublicKey()); return true; }
            catch (Exception) { return false; }
        }

        // The host among the certificate's DNS names; "*.example.org" stands
        // for one label. The old common name field does not count.
        private static bool Names(X509Certificate certificate, string host)
        {
            ICollection names = certificate.GetSubjectAlternativeNames();
            if (names == null || string.IsNullOrEmpty(host)) return false;
            foreach (IList entry in names)
            {
                if ((int)entry[0] != DnsName) continue;
                string name = (string)entry[1];
                if (string.Equals(name, host, StringComparison.OrdinalIgnoreCase)) return true;
                int dot = host.IndexOf('.');
                if (dot > 0 && name.StartsWith("*.", StringComparison.Ordinal) && name.IndexOf('.', 2) > 0
                    && string.Equals(name.Substring(1), host.Substring(dot), StringComparison.OrdinalIgnoreCase)) return true;
            }
            return false;
        }
    }
}
