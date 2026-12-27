#include "demo_key.h"

#include "land.h"
#include "log.h"
#include "sys.h"

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#elif defined(CPPHTTPLIB_OPENSSL_SUPPORT)
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>
#endif

#include <cstring>
#include <vector>

namespace promod {

namespace {

constexpr const char* kSource = "promod.demos";
constexpr int kBits = 3072;
constexpr std::size_t kLeastModulus = 2048 / 8;

#ifdef _WIN32

// demo.key holds the key as CNG exports it (BCRYPT_RSAFULLPRIVATE_BLOB), in base64.
class Key final : public DemoKey {
public:
    Key() {
        if (BCryptOpenAlgorithmProvider(&provider_, BCRYPT_RSA_ALGORITHM, nullptr, 0) != 0) provider_ = nullptr;
    }
    ~Key() override {
        if (key_) BCryptDestroyKey(key_);
        if (provider_) BCryptCloseAlgorithmProvider(provider_, 0);
    }
    bool make() {
        return provider_ && BCryptGenerateKeyPair(provider_, &key_, kBits, 0) == 0 && BCryptFinalizeKeyPair(key_, 0) == 0 && known();
    }
    bool read(const std::string& text) {
        const auto blob = base64_decode(trim(text));
        return provider_ && blob && !blob->empty() &&
               BCryptImportKeyPair(provider_, nullptr, BCRYPT_RSAFULLPRIVATE_BLOB, &key_,
                                   reinterpret_cast<PUCHAR>(const_cast<char*>(blob->data())), static_cast<ULONG>(blob->size()), 0) == 0 &&
               known();
    }
    std::string text() const { return base64_encode(exported(BCRYPT_RSAFULLPRIVATE_BLOB)) + "\n"; }
    std::string sign(const std::string& data) const override {
        const std::string hex = sha256_hex(data);
        UCHAR digest[32];
        for (int i = 0; i < 32; ++i) digest[i] = static_cast<UCHAR>(std::stoi(hex.substr(static_cast<std::size_t>(i) * 2, 2), nullptr, 16));
        BCRYPT_PKCS1_PADDING_INFO padding{BCRYPT_SHA256_ALGORITHM};
        ULONG size = 0;
        if (BCryptSignHash(key_, &padding, digest, sizeof digest, nullptr, 0, &size, BCRYPT_PAD_PKCS1) != 0) return "";
        std::string out(size, '\0');
        if (BCryptSignHash(key_, &padding, digest, sizeof digest, reinterpret_cast<PUCHAR>(&out[0]), size, &size, BCRYPT_PAD_PKCS1) != 0) return "";
        out.resize(size);
        return base64_encode(out);
    }

private:
    std::string exported(LPCWSTR kind) const {
        ULONG size = 0;
        if (BCryptExportKey(key_, nullptr, kind, nullptr, 0, &size, 0) != 0) return "";
        std::string out(size, '\0');
        if (BCryptExportKey(key_, nullptr, kind, reinterpret_cast<PUCHAR>(&out[0]), size, &size, 0) != 0) return "";
        out.resize(size);
        return out;
    }
    bool known() {
        const std::string blob = exported(BCRYPT_RSAPUBLIC_BLOB);
        BCRYPT_RSAKEY_BLOB head;
        if (blob.size() < sizeof head) return false;
        std::memcpy(&head, blob.data(), sizeof head);
        if (blob.size() != sizeof head + head.cbPublicExp + head.cbModulus || head.cbModulus < kLeastModulus ||
            blob.substr(sizeof head, head.cbPublicExp) != std::string("\x01\x00\x01", 3))
            return false;
        modulus_ = base64_encode(blob.substr(sizeof head + head.cbPublicExp));
        return true;
    }

    BCRYPT_ALG_HANDLE provider_ = nullptr;
    BCRYPT_KEY_HANDLE key_ = nullptr;
};

#elif defined(CPPHTTPLIB_OPENSSL_SUPPORT)

struct Freer {
    void operator()(EVP_PKEY* p) const { EVP_PKEY_free(p); }
    void operator()(EVP_PKEY_CTX* p) const { EVP_PKEY_CTX_free(p); }
    void operator()(EVP_MD_CTX* p) const { EVP_MD_CTX_free(p); }
    void operator()(BIO* p) const { BIO_free(p); }
};
template <class T> using Owned = std::unique_ptr<T, Freer>;

// demo.key is a PEM private key, as `openssl genrsa` writes.
class Key final : public DemoKey {
public:
    bool make() {
        Owned<EVP_PKEY_CTX> context(EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr));
        EVP_PKEY* made = nullptr;
        if (!context || EVP_PKEY_keygen_init(context.get()) <= 0 || EVP_PKEY_CTX_set_rsa_keygen_bits(context.get(), kBits) <= 0 ||
            EVP_PKEY_keygen(context.get(), &made) <= 0)
            return false;
        key_.reset(made);
        return known();
    }
    bool read(const std::string& text) {
        Owned<BIO> bio(BIO_new_mem_buf(text.data(), static_cast<int>(text.size())));
        // An encrypted key is refused, not asked about on the host's terminal.
        key_.reset(bio ? PEM_read_bio_PrivateKey(bio.get(), nullptr, [](char*, int, int, void*) { return -1; }, nullptr) : nullptr);
        return key_ && EVP_PKEY_base_id(key_.get()) == EVP_PKEY_RSA && known();
    }
    std::string text() const {
        Owned<BIO> bio(BIO_new(BIO_s_mem()));
        if (!bio || !PEM_write_bio_PrivateKey(bio.get(), key_.get(), nullptr, nullptr, 0, nullptr, nullptr)) return "";
        char* data = nullptr;
        const long size = BIO_get_mem_data(bio.get(), &data);
        return std::string(data, static_cast<std::size_t>(size));
    }
    std::string sign(const std::string& data) const override {
        Owned<EVP_MD_CTX> context(EVP_MD_CTX_new());
        std::size_t size = 0;
        const auto* bytes = reinterpret_cast<const unsigned char*>(data.data());
        if (!context || EVP_DigestSignInit(context.get(), nullptr, EVP_sha256(), nullptr, key_.get()) <= 0 ||
            EVP_DigestSign(context.get(), nullptr, &size, bytes, data.size()) <= 0)
            return "";
        std::string out(size, '\0');
        if (EVP_DigestSign(context.get(), reinterpret_cast<unsigned char*>(&out[0]), &size, bytes, data.size()) <= 0) return "";
        out.resize(size);
        return base64_encode(out);
    }

private:
    // The public key as DER, SEQUENCE { INTEGER modulus, INTEGER exponent }: the
    // same call in every OpenSSL.
    bool known() {
        unsigned char* der = nullptr;
        const int size = i2d_PublicKey(key_.get(), &der);
        if (size <= 0) return false;
        const std::string bytes(reinterpret_cast<char*>(der), static_cast<std::size_t>(size));
        OPENSSL_free(der);
        std::size_t at = 0;
        const auto part = [&](char tag, std::size_t& length) {
            if (at + 2 > bytes.size() || bytes[at] != tag) return false;
            length = static_cast<unsigned char>(bytes[at + 1]);
            at += 2;
            if (length >= 0x80) {
                std::size_t more = length & 0x7f;
                for (length = 0; more > 0 && at < bytes.size(); --more) length = length << 8 | static_cast<unsigned char>(bytes[at++]);
            }
            return at + length <= bytes.size();
        };
        std::size_t length = 0;
        if (!part(0x30, length) || !part(0x02, length)) return false;
        std::string modulus = bytes.substr(at, length);
        at += length;
        if (!part(0x02, length) || bytes.substr(at, length) != std::string("\x01\x00\x01", 3)) return false;
        if (!modulus.empty() && modulus[0] == '\0') modulus.erase(0, 1);
        if (modulus.size() < kLeastModulus) return false;
        modulus_ = base64_encode(modulus);
        return true;
    }

    Owned<EVP_PKEY> key_;
};

#endif

}  // namespace

std::string base64_encode(const std::string& bytes) {
    static const char* const letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const auto byte = [&](std::size_t at) { return at < bytes.size() ? static_cast<unsigned char>(bytes[at]) : 0u; };
        const unsigned value = byte(i) << 16 | byte(i + 1) << 8 | byte(i + 2);
        for (std::size_t k = 0; k < 4; ++k) out += i + k > bytes.size() ? '=' : letters[value >> (18 - 6 * k) & 63];
    }
    return out;
}

std::string DemoKey::fingerprint() const {
    const std::string hex = sha256_hex(base64_decode(modulus_).value_or(""));
    return hex.substr(0, 4) + "-" + hex.substr(4, 4) + "-" + hex.substr(8, 4) + "-" + hex.substr(12, 4);
}

#if defined(_WIN32) || defined(CPPHTTPLIB_OPENSSL_SUPPORT)

bool DemoKey::supported() { return true; }

std::shared_ptr<const DemoKey> DemoKey::open(const fs::path& file) {
    const auto key = std::make_shared<Key>();
    try {
        if (fs::exists(file)) {
            if (key->read(read_file(file))) return key;
            log_warning(file.u8string() + " is not a key this server can use (an RSA key made by a server on the same kind of system):"
                        " demos are not signed. Move it away and restart for a new one", kSource);
            return nullptr;
        }
        const std::string text = key->make() ? key->text() : "";
        if (text.size() < 2) throw PromodError("cannot make a key");
        fs::create_directories(file.parent_path());
        write_file_private(file, text);
        return key;
    } catch (const std::exception& error) {
        log_warning(std::string("demos are not signed: ") + error.what(), kSource);
        return nullptr;
    }
}

#else

bool DemoKey::supported() { return false; }

std::shared_ptr<const DemoKey> DemoKey::open(const fs::path&) {
    log_warning("this build cannot sign demos (build on Linux with OpenSSL; see build.sh)", kSource);
    return nullptr;
}

#endif

}  // namespace promod
