// gamedata.pak: promod_server/datapack.py (decoding only; packs are made by
// the Python tool, python3 -m promod_server.datapack).
#pragma once

#include "common.h"

#include <functional>

namespace promod::datapack {

struct Header {
    json value;        // format, gameBuild, files, bytes, crc32
    std::string raw;   // the header's JSON as stored (the stamp)
    std::size_t payload_offset = 0;
};

Header read_header(const fs::path& pack);
// Calls each(path, bytes) for every file, after checking the pack.
void entries(const fs::path& pack, const std::function<void(const std::string&, const std::string&)>& each);
// Decodes pack into dest unless dest already holds it; returns dest.
fs::path ensure(const fs::path& pack, const fs::path& dest);

}  // namespace promod::datapack
