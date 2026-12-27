// The key a server signs demos' seals with (demos.h): RSA of 3072 bits,
// SHA-256, PKCS#1 v1.5, which the game and tools/demo_check.py can check with
// plain code. Each server makes its own in <state>/demo.key at its first
// start; nobody else has it, and it never leaves the host's folder.
// Linux builds sign with OpenSSL (build.sh), Windows ones with the system's own
// (CNG); a build with neither signs nothing, and seals go round unsigned.
#pragma once

#include "common.h"

#include <memory>
#include <string>

namespace promod {

class DemoKey {
public:
    // The key in this file, made (readable by its owner only) when there is no
    // file. Null, with a warning, when it cannot be read or made: a file that
    // is there is never replaced.
    static std::shared_ptr<const DemoKey> open(const fs::path& file);
    static bool supported();

    virtual ~DemoKey() = default;
    virtual std::string sign(const std::string& data) const = 0;  // base64; "" when it fails
    const std::string& modulus() const { return modulus_; }       // base64, big-endian; the exponent is 65537
    // What a host gives out for people to know the key by: "1a2b-3c4d-5e6f-7a8b".
    std::string fingerprint() const;

protected:
    std::string modulus_;
};

std::string base64_encode(const std::string& bytes);

}  // namespace promod
