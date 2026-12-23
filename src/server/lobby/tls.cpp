#include "tls.h"

#ifdef CPPHTTPLIB_OPENSSL_SUPPORT
#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <openssl/x509.h>
#endif

#include <cstdio>
#include <memory>

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

namespace promod {

#ifdef CPPHTTPLIB_OPENSSL_SUPPORT

namespace {

struct Freer {
    void operator()(EVP_PKEY* p) const { EVP_PKEY_free(p); }
    void operator()(EVP_PKEY_CTX* p) const { EVP_PKEY_CTX_free(p); }
    void operator()(X509* p) const { X509_free(p); }
    void operator()(BIO* p) const { BIO_free(p); }
};
template <class T> using Owned = std::unique_ptr<T, Freer>;

std::string pem(int (*write)(BIO*, void*), void* object) {
    Owned<BIO> bio(BIO_new(BIO_s_mem()));
    if (!bio || !write(bio.get(), object)) throw PromodError("TLS: cannot write PEM");
    char* data = nullptr;
    const long size = BIO_get_mem_data(bio.get(), &data);
    return std::string(data, static_cast<size_t>(size));
}

// Written whole or not at all; the key readable by the owner only.
void write_private(const fs::path& path, const std::string& text) {
#ifdef _WIN32
    write_file_atomic(path, text);
#else
    const fs::path temporary = path.u8string() + ".tmp";
    fs::remove(temporary);
    const int fd = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) throw PromodError("cannot write " + temporary.u8string());
    const bool written = ::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
    ::close(fd);
    if (!written) throw PromodError("cannot write " + temporary.u8string());
    fs::rename(temporary, path);
#endif
}

void make_self_signed(const fs::path& cert, const fs::path& key) {
    Owned<EVP_PKEY_CTX> context(EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr));
    EVP_PKEY* made = nullptr;
    if (!context || EVP_PKEY_keygen_init(context.get()) <= 0 ||
        EVP_PKEY_CTX_set_ec_paramgen_curve_nid(context.get(), NID_X9_62_prime256v1) <= 0 ||
        EVP_PKEY_keygen(context.get(), &made) <= 0)
        throw PromodError("TLS: cannot make a key");
    Owned<EVP_PKEY> pkey(made);
    Owned<X509> x509(X509_new());
    unsigned char serial[8];
    if (!x509 || RAND_bytes(serial, sizeof serial) != 1) throw PromodError("TLS: cannot make a certificate");
    serial[0] &= 0x7f;
    BIGNUM* number = BN_bin2bn(serial, sizeof serial, nullptr);
    const bool ok = number && BN_to_ASN1_INTEGER(number, X509_get_serialNumber(x509.get())) &&
                    X509_set_version(x509.get(), 2) && X509_gmtime_adj(X509_getm_notBefore(x509.get()), -86400) &&
                    X509_gmtime_adj(X509_getm_notAfter(x509.get()), 20L * 365 * 86400) &&
                    X509_set_pubkey(x509.get(), pkey.get()) &&
                    X509_NAME_add_entry_by_txt(X509_get_subject_name(x509.get()), "CN", MBSTRING_UTF8,
                                               reinterpret_cast<const unsigned char*>("NAPromod lobby"), -1, -1, 0) &&
                    X509_set_issuer_name(x509.get(), X509_get_subject_name(x509.get())) &&
                    X509_sign(x509.get(), pkey.get(), EVP_sha256()) > 0;
    BN_free(number);
    if (!ok) throw PromodError("TLS: cannot make a certificate");
    const std::string key_pem = pem(
        [](BIO* bio, void* p) {
            return PEM_write_bio_PrivateKey(bio, static_cast<EVP_PKEY*>(p), nullptr, nullptr, 0, nullptr, nullptr);
        },
        pkey.get());
    const std::string cert_pem = pem([](BIO* bio, void* p) { return PEM_write_bio_X509(bio, static_cast<X509*>(p)); },
                                     x509.get());
    fs::create_directories(cert.parent_path());
    write_private(key, key_pem);
    write_file_atomic(cert, cert_pem);
}

}  // namespace

bool tls_supported() { return true; }

std::pair<fs::path, fs::path> tls_files(const fs::path& state, const fs::path& cert, const fs::path& key) {
    if (cert.empty() != key.empty()) throw PromodError("tls_cert and tls_key go together: give both, or neither");
    if (!cert.empty()) {
        if (!fs::is_regular_file(cert) || !fs::is_regular_file(key))
            throw PromodError("tls_cert or tls_key: no such file");
        return {cert, key};
    }
    const fs::path made_cert = state / "tls.crt", made_key = state / "tls.key";
    if (!fs::is_regular_file(made_cert) || !fs::is_regular_file(made_key)) make_self_signed(made_cert, made_key);
    return {made_cert, made_key};
}

std::string tls_pin(const fs::path& cert) {
    const std::string text = read_file(cert);
    Owned<BIO> bio(BIO_new_mem_buf(text.data(), static_cast<int>(text.size())));
    Owned<X509> x509(bio ? PEM_read_bio_X509(bio.get(), nullptr, nullptr, nullptr) : nullptr);
    if (!x509) throw PromodError(cert.u8string() + ": not a PEM certificate");
    unsigned char* der = nullptr;
    const int size = i2d_X509_PUBKEY(X509_get_X509_PUBKEY(x509.get()), &der);
    if (size <= 0) throw PromodError(cert.u8string() + ": no public key");
    unsigned char digest[SHA256_DIGEST_LENGTH];
    SHA256(der, static_cast<size_t>(size), digest);
    OPENSSL_free(der);
    unsigned char encoded[64];
    const int length = EVP_EncodeBlock(encoded, digest, sizeof digest);
    return "sha256/" + std::string(reinterpret_cast<char*>(encoded), static_cast<size_t>(length));
}

#else

bool tls_supported() { return false; }

std::pair<fs::path, fs::path> tls_files(const fs::path&, const fs::path&, const fs::path&) {
    throw PromodError("tls_port: this build has no TLS (build on Linux with OpenSSL; see build.sh)");
}

std::string tls_pin(const fs::path&) { throw PromodError("this build has no TLS"); }

#endif

}  // namespace promod
