#include "datapack.h"

#include "log.h"
#include "rng.h"

#include <zlib.h>

#include <cstring>
#include <fstream>

namespace promod::datapack {

namespace {

constexpr char kMagic[] = "NAPMPAK";
constexpr int kFormat = 1;
constexpr std::uint64_t kSeed = 0x6E617661'6C70726FULL;  // 'navalpro'
constexpr const char* kStamp = ".pack";

std::uint32_t le32(const unsigned char* p) {
    return static_cast<std::uint32_t>(p[0]) | static_cast<std::uint32_t>(p[1]) << 8 |
           static_cast<std::uint32_t>(p[2]) << 16 | static_cast<std::uint32_t>(p[3]) << 24;
}

// SplitMix64 keystream, 8 little-endian bytes per step (datapack.keystream).
void unxor(std::string& data, std::uint64_t seed) {
    Rng stream(seed);
    for (std::size_t i = 0; i < data.size(); i += 8) {
        std::uint64_t word = stream.next();
        for (std::size_t k = 0; k < 8 && i + k < data.size(); ++k, word >>= 8)
            data[i + k] = static_cast<char>(static_cast<unsigned char>(data[i + k]) ^ (word & 0xFF));
    }
}

// zlib stream -> exactly out.size() bytes (the vendored zlib has inflate only).
bool inflate_all(const std::string& in, std::string& out) {
    z_stream stream{};
    if (inflateInit(&stream) != Z_OK) return false;
    stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(in.data()));
    stream.avail_in = static_cast<uInt>(in.size());
    stream.next_out = reinterpret_cast<Bytef*>(out.data());
    stream.avail_out = static_cast<uInt>(out.size());
    const int status = inflate(&stream, Z_FINISH);
    const bool ok = status == Z_STREAM_END && stream.total_out == out.size();
    inflateEnd(&stream);
    return ok;
}

bool safe_path(const std::string& name) {
    if (name.empty() || name[0] == '/' || name.find('\\') != std::string::npos ||
        name.find(':') != std::string::npos)
        return false;
    std::size_t start = 0;
    while (start <= name.size()) {
        const std::size_t slash = name.find('/', start);
        const std::string part = name.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (part == "..") return false;
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return true;
}

}  // namespace

Header read_header(const fs::path& pack) {
    std::ifstream in(pack, std::ios::binary);
    unsigned char start[12] = {};
    if (!in || !in.read(reinterpret_cast<char*>(start), 12) || std::memcmp(start, kMagic, 7) != 0)
        throw PromodError(pack.string() + " is not a game data pack");
    if (start[7] != kFormat)
        throw PromodError(pack.string() + ": pack format " + std::to_string(start[7]) + ", this server reads " +
                          std::to_string(kFormat));
    const std::uint32_t length = le32(start + 8);
    Header header;
    header.raw.resize(length);
    if (length > (1u << 20) || !in.read(header.raw.data(), length))
        throw PromodError(pack.string() + " is damaged");
    try {
        header.value = json::parse(header.raw);
    } catch (const json::exception&) {
        throw PromodError(pack.string() + " is damaged");
    }
    header.payload_offset = 12 + length;
    return header;
}

void entries(const fs::path& pack, const std::function<void(const std::string&, const std::string&)>& each) {
    const Header header = read_header(pack);
    const json& value = header.value;
    if (!value.contains("crc32") || !value["crc32"].is_number_unsigned() || !value.contains("bytes") ||
        !value["bytes"].is_number_unsigned())
        throw PromodError(pack.string() + " is damaged");
    const std::uint64_t crc = value["crc32"].get<std::uint64_t>();
    const std::uint64_t size = value["bytes"].get<std::uint64_t>();
    std::string payload = read_file(pack).substr(header.payload_offset);
    unxor(payload, kSeed ^ crc);
    if (size > (1ULL << 31) || payload.size() > (1ULL << 31)) throw PromodError(pack.string() + " is damaged");
    std::string archive(static_cast<std::size_t>(size), '\0');
    if (!inflate_all(payload, archive) ||
        crc32(0L, reinterpret_cast<const Bytef*>(archive.data()), static_cast<uInt>(archive.size())) != crc)
        throw PromodError(pack.string() + " is damaged");
    std::size_t position = 0;
    const auto* bytes = reinterpret_cast<const unsigned char*>(archive.data());
    while (position < archive.size()) {
        if (position + 2 > archive.size()) throw PromodError(pack.string() + " is damaged");
        const std::size_t length = bytes[position] | bytes[position + 1] << 8;
        if (position + 2 + length + 4 > archive.size()) throw PromodError(pack.string() + " is damaged");
        const std::string name = archive.substr(position + 2, length);
        const std::size_t file_size = le32(bytes + position + 2 + length);
        position += 6 + length;
        if (position + file_size > archive.size()) throw PromodError(pack.string() + " is damaged");
        if (!safe_path(name)) throw PromodError(pack.string() + ": bad path '" + name + "'");
        each(name, archive.substr(position, file_size));
        position += file_size;
    }
}

fs::path ensure(const fs::path& pack, const fs::path& dest) {
    const Header header = read_header(pack);
    std::error_code ignored;
    try {
        if (read_file(dest / kStamp) == header.raw) return dest;
    } catch (const PromodError&) {
    }
    log_info("game data: decoding " + pack.filename().string() + " (game build " +
             header.value.value("gameBuild", std::string("?")).substr(0, 16) + ") into " + dest.string());
    fs::path temporary = dest;
    temporary += ".tmp";
    fs::remove_all(temporary, ignored);
    try {
        entries(pack, [&](const std::string& name, const std::string& data) {
            const fs::path path = temporary / fs::u8path(name);
            fs::create_directories(path.parent_path());
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            out << data;
            if (!out) throw PromodError("cannot write " + path.string());
        });
        std::ofstream(temporary / kStamp, std::ios::binary | std::ios::trunc) << header.raw;
    } catch (...) {
        fs::remove_all(temporary, ignored);
        throw;
    }
    fs::remove_all(dest, ignored);
    fs::rename(temporary, dest);
    return dest;
}

}  // namespace promod::datapack
