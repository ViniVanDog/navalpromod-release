// The game-server port over TLS (server.cfg's tls_port): the same lobby as
// the plain port, for clients that know to use it. Players' clients pin the
// certificate's key (its SubjectPublicKeyInfo, as "sha256/<base64>") on
// first use, or take it from the signed release for official servers, so a
// self-signed certificate is enough and no certificate authority is needed.
// Keep the key across renewals: clients that joined before refuse a new one. Linux builds with OpenSSL only (build.sh).
#pragma once

#include "common.h"

#include <string>

namespace promod {

// True when this build can serve TLS.
bool tls_supported();

// The certificate and key files to serve: those given, or when neither is
// given, <state>/tls.crt and <state>/tls.key, made (self-signed, P-256,
// 20 years, the key owner-only) when missing. Throws PromodError when only
// one is given, a file is unreadable, or this build has no TLS.
std::pair<fs::path, fs::path> tls_files(const fs::path& state, const fs::path& cert, const fs::path& key);

// "sha256/<base64>" of the certificate's SubjectPublicKeyInfo, as
//   openssl x509 -in tls.crt -pubkey -noout | openssl pkey -pubin -outform der |
//   openssl dgst -sha256 -binary | base64
// prints after "sha256/". Throws PromodError when it cannot be read.
std::string tls_pin(const fs::path& cert);

}  // namespace promod
