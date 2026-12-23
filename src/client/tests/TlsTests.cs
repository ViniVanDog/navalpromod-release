using System;
using System.Collections.Generic;
using System.Security.Cryptography;
using System.Text;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    internal static partial class Program
    {
        // Two self-signed test certificates (openssl req -x509, P-256 and RSA
        // 2048) and their pins as `openssl x509 -pubkey | openssl pkey -pubin
        // -outform der | openssl dgst -sha256 -binary | base64` prints them.
        private const string EcCertificate = "MIIBizCCATGgAwIBAgIUVqkRpUtuVRG8EdEJ4cb8wS6GY0IwCgYIKoZIzj0EAwIwGzEZMBcGA1UEAwwQTkFQcm9tb2QgdGVzdCBFQzAeFw0yNjEyMTcyMzIwMzFaFw00NjEyMTIyMzIwMzFaMBsxGTAXBgNVBAMMEE5BUHJvbW9kIHRlc3QgRUMwWTATBgcqhkjOPQIBBggqhkjOPQMBBwNCAAQi21lZd8dEpmsVRbbSTmWPm6qBNccj/ZOvQIApvjfhuXk6plWCMvt0udJ/OWlGa+cxy7ihf7D7uods2DJdhtRXo1MwUTAdBgNVHQ4EFgQUFKFZfFEHoF4YHI4pSSGf6WqeDrQwHwYDVR0jBBgwFoAUFKFZfFEHoF4YHI4pSSGf6WqeDrQwDwYDVR0TAQH/BAUwAwEB/zAKBggqhkjOPQQDAgNIADBFAiEA0HvOHxbsIkp541T0l7uEm99cFDAnsbZLIRE7CzRidxUCIF68y0UcEM1t/QHA8bD/NoFEFJtfpotlCcLvB4BQQU/g";
        private const string EcPin = "sha256/HRGus4JaF9UiqbrBinVcz4Zk5chUp4s+HPbY5GnDSeY=";
        private const string RsaCertificate = "MIIDMjCCAhqgAwIBAgIUKsfsYJX58EB1xZvkaiSolhVevTYwDQYJKoZIhvcNAQELBQAwHDEaMBgGA1UEAwwRTkFQcm9tb2QgdGVzdCBSU0EwHhcNMjYxMjE3MjMyMDMxWhcNNDYxMjEyMjMyMDMxWjAcMRowGAYDVQQDDBFOQVByb21vZCB0ZXN0IFJTQTCCASIwDQYJKoZIhvcNAQEBBQADggEPADCCAQoCggEBALhC0AaJGnraJIPyF+5/s9roYsDNXAE5+w38aAKIzrVkz1UdbHsCPvFIc0jex6fBX51xRqNuxv1aMqSh+t5MCzWteXcUq5b43HeL6ebVmYGWdZy4c/KNptTXMrPJy3ao5IasI3ZYEA3n+VjT4ujl90zYOx6/2VCyB7388TW+0W3ppbDUbMjlsqnK9Jw4M3KxwBaQVAZ/YOVFK0GOhpuefU+qlJ59XHfevG+/HsJ1rU8zW6j4v64mKNVmlAgSX21Ip6FzUeQdrIGO/N4b2o/mSyS1xPsKGUcadyPue8fOpNEGySvtD86PR1yWrtIGwtnIxRrBm5y6JMJaz/OBFlclRqUCAwEAAaNsMGowHQYDVR0OBBYEFD2CWxVMWqnJzVo5FjYEi0+azK8jMB8GA1UdIwQYMBaAFD2CWxVMWqnJzVo5FjYEi0+azK8jMA8GA1UdEwEB/wQFMAMBAf8wFwYDVR0RBBAwDoIMZXhhbXBsZS50ZXN0MA0GCSqGSIb3DQEBCwUAA4IBAQB7z6aYVh7elqaTGXSKEHaP/qhmMmY+DUihAY6AMGyx9k5edXt9sjnFEHhkoGH5pN74ounf3tNFMhOKPkUdlg4/FLF2bu+XcEc3LGtSk7M4wSFzDro8EI3xmyCNm8pg5F47vu9OC1QdwvR5es+X2KukpO0uZlwhMT8dX1n4qjo4SBX7WA+i24DfoakqaIyTxG+Lcscz7ffMrn1V11pJtvuYd3jWk/FMBWF+RFLdF0Zh8IZlS2KxlsZQWAdK3WEiUMZ3HIn7jUKfqunzprQjpdj3eI2h5kq5TiT+Yd5cvKsS/S4cgoo7bnfYQORazGypJOdsQ3AANWAn4RHMS1nl9oVG";
        private const string RsaPin = "sha256/ABrAZ7o2y7AO4dHlvSUrA26lVsZ/BKqtXOOKcc6H0J4=";

        private static void TlsChecks()
        {
            byte[] ec = Convert.FromBase64String(EcCertificate), rsa = Convert.FromBase64String(RsaCertificate);
            Check("EC certificate pin, as openssl prints it", EcPin, Tls.Pin(ec));
            Check("RSA certificate pin, as openssl prints it", RsaPin, Tls.Pin(rsa));
            Check("not a certificate", null, Tls.Pin(Encoding.ASCII.GetBytes("hello")));
            Check("nothing", null, Tls.Pin(null));
            Check("empty", null, Tls.Pin(new byte[0]));
            byte[] cut = new byte[ec.Length - 10];
            Array.Copy(ec, cut, cut.Length);
            Check("a cut certificate", null, Tls.Pin(cut));
            byte[] longer = new byte[ec.Length + 1];
            Array.Copy(ec, longer, ec.Length);
            Check("bytes after the certificate", null, Tls.Pin(longer));
            byte[] huge = (byte[])ec.Clone();
            huge[1] = 0x84; // a 4-byte length where the certificate's was
            Check("a length past the end", null, Tls.Pin(huge));
            Check("a valid pin", true, Tls.ValidPin(EcPin));
            Check("no prefix", false, Tls.ValidPin(EcPin.Substring(7)));
            Check("short", false, Tls.ValidPin("sha256/AAAA"));
            Check("not base64", false, Tls.ValidPin("sha256/" + new string('%', 44)));
            Check("authority, IPv6", "[2001:db8::1]:27960", Tls.Authority("http://[2001:db8::1]:27960/promod/info"));
            Check("authority, case", "example.org:443", Tls.Authority("https://Example.ORG/"));

            // A server that offers TLS: plain until it says so, then TLS.
            TlsBook book = new TlsBook();
            string plain = "http://game.example.org:27960";
            Check("nothing known: plain", plain, book.Dial(plain));
            book.Learn(plain, new JValue("27961"));
            Check("a text port is ignored", plain, book.Dial(plain));
            book.Learn(plain, new JValue(70000));
            Check("a port out of range is ignored", plain, book.Dial(plain));
            book.Learn("https://game.example.org:27961", new JValue(27962));
            Check("only a plain answer teaches", plain, book.Dial(plain));
            book.Learn(plain, null);
            Check("no tlsPort: plain", plain, book.Dial(plain));
            Check("no change yet", false, book.TakeChanged());
            book.Learn(plain, new JValue(27961));
            Check("tlsPort learnt", "https://game.example.org:27961", book.Dial(plain));
            Check("a change to save", true, book.TakeChanged());
            Check("taken once", false, book.TakeChanged());
            Check("never answered: plain HTTP may be tried", plain + "/promod/info", book.Fallback("https://game.example.org:27961/promod/info"));
            book.Learn(plain, new JValue(27962));
            Check("an unconfirmed port moves", "https://game.example.org:27962", book.Dial(plain));
            Check("first key: remembered", TlsBook.Verdict.Remembered, book.Check("game.example.org:27962", EcPin));
            Check("same key: accepted", TlsBook.Verdict.Accept, book.Check("game.example.org:27962", EcPin));
            Check("another key: refused", TlsBook.Verdict.Refuse, book.Check("game.example.org:27962", RsaPin));
            Check("no key: refused", TlsBook.Verdict.Refuse, book.Check("game.example.org:27962", null));
            book.Answered("https://game.example.org:27962/promod/info");
            Check("answered once: no plain HTTP again", null, book.Fallback("https://game.example.org:27962/promod/info"));
            book.Learn(plain, new JValue(27963));
            Check("a confirmed port does not move", "https://game.example.org:27962", book.Dial(plain));
            book.Learn(plain, null);
            Check("nor go away", "https://game.example.org:27962", book.Dial(plain));
            // The game's own server on an address where one with TLS once ran.
            const string own = "http://127.0.0.1:27960";
            book.Learn(own, new JValue(27961)); book.Answered("https://127.0.0.1:27961/promod/info");
            Check("another server's port here", "https://127.0.0.1:27961", book.Dial(own));
            book.Plain(own);
            Check("our own server is asked plainly", own + "/promod/info", book.Dial(own + "/promod/info"));
            Check("the others keep theirs", "https://game.example.org:27962", book.Dial(plain));
            Check("an unknown https URL has no plain one", null, book.Fallback("https://other.example.org/x"));
            Check("a path stays", "https://game.example.org:27962/promod/join", book.Dial(plain + "/promod/join"));

            // Saved and read back.
            TlsBook again = TlsBook.Parse(JObject.Parse(book.ToJson().ToString()));
            Check("kept: port", "https://game.example.org:27962", again.Dial(plain));
            Check("kept: confirmed", null, again.Fallback("https://game.example.org:27962/"));
            Check("kept: pin", TlsBook.Verdict.Refuse, again.Check("game.example.org:27962", RsaPin));
            Check("kept: pin accepted", TlsBook.Verdict.Accept, again.Check("game.example.org:27962", EcPin));
            Check("damaged: empty", plain, TlsBook.Parse(new JValue(3)).Dial(plain));
            JObject odd = JObject.Parse("{\"ports\": {\"game.example.org:27960\": \"x\", \"bad host:1\": 5, \"[::1]:80\": 443},"
                + " \"pins\": {\"a.example:443\": [\"sha256/short\", 4]}, \"confirmed\": [\"nowhere:1\"], \"back\": {\"[::1]:443\": \"ftp://x\"}}");
            TlsBook oddBook = TlsBook.Parse(odd);
            Check("damaged entries left out", "{\"ports\":{\"[::1]:80\":443},\"back\":{},\"confirmed\":[],\"pins\":{},\"signed\":[]}",
                oddBook.ToJson().ToString(Newtonsoft.Json.Formatting.None));
            Check("an IPv6 server (443 left out)", "https://[::1]", oddBook.Dial("http://[::1]:80"));

            // Unfavourite forgets what was learnt.
            book.Forget(plain);
            Check("forgotten: plain", plain, book.Dial(plain));
            Check("forgotten: its key too", TlsBook.Verdict.Remembered, book.Check("game.example.org:27962", RsaPin));

            // Official servers: the signed release's port and pins win.
            TlsBook official = new TlsBook();
            official.Learn(plain, new JValue(27961));
            Check("first use pinned a key", TlsBook.Verdict.Remembered, official.Check("game.example.org:27961", RsaPin));
            official.Official(plain, 27961, new List<string> { EcPin, "junk" });
            Check("signed pin replaces the first-use one", TlsBook.Verdict.Refuse, official.Check("game.example.org:27961", RsaPin));
            Check("signed pin accepted", TlsBook.Verdict.Accept, official.Check("game.example.org:27961", EcPin));
            official.Forget(plain);
            Check("signed pins are not forgotten", "https://game.example.org:27961", official.Dial(plain));
            Check("signed, read back", TlsBook.Verdict.Refuse,
                TlsBook.Parse(JObject.Parse(official.ToJson().ToString())).Check("game.example.org:27961", RsaPin));
            official.Trust("game.example.org:27961", new List<string> { "junk" });
            Check("no valid pin changes nothing", TlsBook.Verdict.Accept, official.Check("game.example.org:27961", EcPin));

            // Bounded.
            TlsBook full = new TlsBook();
            for (int i = 0; i < TlsBook.MaxEntries + 10; i++) full.Learn("http://h" + i + ".example:1", new JValue(2));
            Check("at most MaxEntries ports", TlsBook.MaxEntries, ((JObject)full.ToJson()["ports"]).Count);

            TlsRelease();
        }

        // The signed release's "master" and "official"."tls".
        private static void TlsRelease()
        {
            using (RSA key = RSA.Create(3072))
            {
                RSAParameters pub = key.ExportParameters(false);
                string modulus = Convert.ToBase64String(pub.Modulus);
                int exponent = (pub.Exponent[0] << 16) | (pub.Exponent[1] << 8) | pub.Exponent[2];
                Func<JObject, Release> read = delegate(JObject extra)
                {
                    JObject document = new JObject { { "format", 1 }, { "version", "0.3.0" }, { "protocol", 3 }, { "files", new JObject() } };
                    foreach (JProperty field in extra.Properties()) document[field.Name] = field.Value;
                    string text = document.ToString() + "\n", error;
                    string signature = Convert.ToBase64String(key.SignData(Encoding.UTF8.GetBytes(text), HashAlgorithmName.SHA256, RSASignaturePadding.Pkcs1));
                    Release release = UpdateChecks.Read(text, signature, modulus, exponent, out error);
                    if (release == null) Console.WriteLine("release: " + error);
                    return release;
                };
                Release none = read(new JObject());
                Check("no master named", null, none.Master);
                List<string> masters = new List<string> { Profile.DefaultMaster, "http://mine.example:27950" };
                TlsBook book = new TlsBook();
                Check("nothing to apply", false, UpdateChecks.ApplyTls(none, book, masters));

                Release plainMaster = read(JObject.Parse("{\"master\": {\"url\": \"http://navalpromod.org:27950\", \"pins\": [\"" + EcPin + "\"]}}"));
                Check("a plain master is not taken", null, plainMaster.Master);
                Release noPins = read(JObject.Parse("{\"master\": {\"url\": \"https://navalpromod.org\", \"pins\": [\"sha256/x\"]}}"));
                Check("a master without valid pins is not taken", null, noPins.Master);
                Release pathMaster = read(JObject.Parse("{\"master\": {\"url\": \"https://navalpromod.org/x\", \"pins\": [\"" + EcPin + "\"]}}"));
                Check("a master URL with a path is not taken", null, pathMaster.Master);

                Release release = read(JObject.Parse("{\"master\": {\"url\": \"https://navalpromod.org\", \"pins\": [\"" + EcPin + "\", \"" + RsaPin + "\"]},"
                    + " \"official\": {\"servers\": [\"203.0.113.7:27960\"], \"tls\": {\"203.0.113.7:27960\": {\"port\": 27961, \"pins\": [\"" + EcPin + "\"]},"
                    + " \"203.0.113.8\": {\"port\": \"x\", \"pins\": [\"" + EcPin + "\"]}, \"203.0.113.9\": {\"port\": 443, \"pins\": []}}}}"));
                Check("signed master", "https://navalpromod.org", release.Master);
                Check("its pins", 2, release.MasterPins.Count);
                Check("official TLS servers with a port and pins only", "http://203.0.113.7:27960", string.Join("|", new List<string>(release.OfficialTls.Keys).ToArray()));
                Check("applied: default master moved", true, UpdateChecks.ApplyTls(release, book, masters));
                Check("masters", "https://navalpromod.org|http://mine.example:27950", string.Join("|", masters.ToArray()));
                Check("master pinned", TlsBook.Verdict.Accept, book.Check("navalpromod.org:443", RsaPin));
                Check("master's other keys refused", TlsBook.Verdict.Refuse, book.Check("navalpromod.org:443", Tls.Pin(Convert.FromBase64String(EcCertificate)).Replace('H', 'G')));
                Check("the old master until the new one answers", Profile.PlainMaster + "/v1/servers", book.Fallback("https://navalpromod.org/v1/servers"));
                book.Answered("https://navalpromod.org/v1/servers");
                Check("then never", null, book.Fallback("https://navalpromod.org/v1/servers"));
                Check("applied again: nothing to move", false, UpdateChecks.ApplyTls(release, book, masters));
                Check("official server over TLS", "https://203.0.113.7:27961", book.Dial("http://203.0.113.7:27960"));
                Check("official server pinned", TlsBook.Verdict.Refuse, book.Check("203.0.113.7:27961", RsaPin));
                List<string> both = new List<string> { "https://navalpromod.org", Profile.DefaultMaster };
                UpdateChecks.ApplyTls(release, book, both);
                Check("no master twice", "https://navalpromod.org", string.Join("|", both.ToArray()));
                Release same = read(JObject.Parse("{\"master\": {\"url\": \"" + Profile.DefaultMaster + "\", \"pins\": [\"" + EcPin + "\"]}}"));
                Check("a release naming the default master moves nothing", false, UpdateChecks.ApplyTls(same, new TlsBook(), new List<string> { Profile.DefaultMaster }));
                TlsBook unpinned = new TlsBook();
                UpdateChecks.ApplyTls(same, unpinned, new List<string> { Profile.DefaultMaster });
                Check("nor pins it: its key changes at every renewal", false, unpinned.Pinned(Tls.Authority(Profile.DefaultMaster)));
                List<string> own = new List<string> { "http://mine.example:27950" };
                Check("a player's own masters stay", false, UpdateChecks.ApplyTls(release, book, own));
            }
        }
    }
}
