#include "land.h"

#include "log.h"
#include "sys.h"

#include <algorithm>

namespace promod {

namespace {

constexpr const char* kSource = "promod_server.arenas";
constexpr const char* kMagic = "NALAND1\n";

void put32(std::string& out, std::uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) out += static_cast<char>((value >> shift) & 0xff);
}

int whole(const json& piece, const char* key) {
    const auto found = piece.find(key);
    if (found == piece.end() || !found->is_number_integer()) throw PromodError(std::string("arena land: a piece has no ") + key);
    const long long value = found->get<long long>();
    if (value < 0 || value > 1 << 20) throw PromodError(std::string("arena land: a piece has a bad ") + key);
    return static_cast<int>(value);
}

bool sha256_name(const std::string& text) {
    return text.size() == 64 && text.find_first_not_of("0123456789abcdef") == std::string::npos;
}

}  // namespace

Land::Land(const json& manifest, const fs::path& folder, const fs::path& kept) : kept_(kept) {
    const fs::path whole_map = folder / "height_terrain_navigation.png";
    if (!manifest.contains("land")) {
        file_ = whole_map;
        return;
    }
    // An update unpacks over the old server and removes nothing: this is the
    // last pack's map, with other coasts and another scale.
    if (fs::is_regular_file(whole_map)) log_info("arena land: " + whole_map.u8string() + " is an older pack's; not used", kSource);
    const json& land = manifest.at("land");
    canvas_ = whole(land, "canvas");
    if (canvas_ < 256 || canvas_ > 8192) throw PromodError("arena land: bad canvas");
    std::size_t pixels = 0;
    for (const json& one : land.at("pieces")) {
        Piece piece;
        piece.id = whole(one, "id");
        piece.x = whole(one, "x"), piece.y = whole(one, "y"), piece.w = whole(one, "w"), piece.h = whole(one, "h");
        piece.arena = one.at("arena").get<std::string>();
        piece.sha = one.at("sha256").get<std::string>();
        if (piece.w < 1 || piece.h < 1 || piece.w > kMaxPieceSide || piece.h > kMaxPieceSide ||
            piece.x + piece.w > canvas_ || piece.y + piece.h > canvas_ || !sha256_name(piece.sha))
            throw PromodError("arena land: piece " + std::to_string(piece.id) + " is not valid");
        pixels += static_cast<std::size_t>(piece.w) * piece.h;
        if (!pieces_.emplace(piece.id, piece).second) throw PromodError("arena land: two pieces share a number");
    }
    if (pieces_.empty() || pieces_.size() > kMaxPieces || pixels > kMaxLandPixels) throw PromodError("arena land: bad piece list");
    fs::create_directories(kept_);
    // What the pack ships itself, then what players sent before.
    for (auto& [id, piece] : pieces_) {
        for (const fs::path& path : {folder / "land" / (piece.sha + ".alpha"), kept_ / (piece.sha + ".alpha")}) {
            if (piece.here || !fs::is_regular_file(path)) continue;
            const std::string heights = read_file(path);
            if (heights.size() == static_cast<std::size_t>(piece.w) * piece.h && sha256_hex(heights) == piece.sha) {
                piece.heights = heights;
                piece.here = true;
            } else {
                log_warning("arena land: " + path.u8string() + " is damaged; a player will be asked for it again", kSource);
            }
        }
    }
    for (const auto& [id, piece] : pieces_)
        if (!piece.here && static_cast<std::size_t>(piece.w) * piece.h > kMaxSentPiece)
            throw PromodError("arena land: " + piece.arena + " is too large for a player to send");
    const std::string profile = manifest.at("profile").get<std::string>();
    if (profile.empty() || profile.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") != std::string::npos)
        throw PromodError("arena land: bad profile name");
    file_ = kept_ / (profile + ".land");
    changed_ = true;
    write();
    const std::size_t missing = wanted().size();
    log_info("arena land: " + std::to_string(pieces_.size() - missing) + " of " + std::to_string(pieces_.size()) +
                 " arenas here" + (missing ? "; players' games send the rest as they join" : ""),
             kSource);
}

bool Land::ready(const std::string& arena) {
    std::lock_guard<std::mutex> guard(lock_);
    const auto saved = [&](bool& waits) {
        for (const auto& [id, piece] : pieces_)
            if (piece.arena == arena && !piece.saved) {
                waits = piece.here;
                return false;
            }
        return true;
    };
    bool waits = false;  // sent, and only the file lacks it
    if (saved(waits)) return true;
    if (!waits) return false;
    write_when_due();
    return saved(waits);
}

std::vector<int> Land::wanted() const {
    std::lock_guard<std::mutex> guard(lock_);
    std::vector<int> out;
    for (const auto& [id, piece] : pieces_)
        if (!piece.here) out.push_back(id);
    return out;
}

bool Land::add(int id, const std::string& heights) {
    std::string sha;
    {
        std::lock_guard<std::mutex> guard(lock_);
        const auto found = pieces_.find(id);
        if (found == pieces_.end()) return false;
        if (found->second.here) return true;  // another player was first
        if (heights.size() != static_cast<std::size_t>(found->second.w) * found->second.h) return false;
        sha = found->second.sha;
    }
    if (sha256_hex(heights) != sha) return false;
    // Everyone who joins a new server sends the same pieces, often at once.
    std::lock_guard<std::mutex> keeping(keep_lock_);
    {
        std::lock_guard<std::mutex> guard(lock_);
        if (pieces_.at(id).here) return true;
    }
    try {
        write_file_atomic(kept_ / (sha + ".alpha"), heights);
    } catch (const std::exception& error) {
        // Good for this run; asked for again after a restart.
        log_warning(std::string("arena land: a piece could not be kept: ") + error.what(), kSource);
    }
    std::lock_guard<std::mutex> guard(lock_);
    Piece& piece = pieces_.at(id);
    piece.heights = heights;
    piece.here = changed_ = true;
    return true;
}

void Land::save() {
    std::lock_guard<std::mutex> guard(lock_);
    write_when_due();
}

void Land::write_when_due() {
    if (!changed_) return;
    const bool all = std::all_of(pieces_.begin(), pieces_.end(), [](const auto& entry) { return entry.second.here; });
    if (clock() < next_write_ && !(all && !failed_)) return;
    try {
        write();
        failed_ = false;
        next_write_ = clock() + kLandWriteSeconds;
    } catch (const std::exception& error) {
        // The pieces are here: no player is asked again, this is.
        if (!failed_) log_warning(std::string("arena land: not written, trying again: ") + error.what(), kSource);
        failed_ = true;
        next_write_ = clock() + kLandRetrySeconds;
    }
}

void Land::write() {
    std::string out = kMagic;
    std::uint32_t count = 0;
    for (const auto& [id, piece] : pieces_) count += piece.here;
    put32(out, static_cast<std::uint32_t>(canvas_));
    put32(out, count);
    for (const auto& [id, piece] : pieces_) {
        if (!piece.here) continue;
        for (const int value : {piece.x, piece.y, piece.w, piece.h}) put32(out, static_cast<std::uint32_t>(value));
        out += piece.heights;
    }
    write_file_atomic(file_, out);
    for (auto& [id, piece] : pieces_) piece.saved = piece.here;
    changed_ = false;
}

std::optional<std::string> base64_decode(const std::string& text) {
    if (text.size() % 4) return std::nullopt;
    std::string out;
    out.reserve(text.size() / 4 * 3);
    for (std::size_t at = 0; at < text.size(); at += 4) {
        std::uint32_t bits = 0;
        int padding = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = text[at + i];
            int value = 0;
            if (c >= 'A' && c <= 'Z') value = c - 'A';
            else if (c >= 'a' && c <= 'z') value = c - 'a' + 26;
            else if (c >= '0' && c <= '9') value = c - '0' + 52;
            else if (c == '+') value = 62;
            else if (c == '/') value = 63;
            else if (c == '=' && at + 4 == text.size() && i >= 2) ++padding;
            else return std::nullopt;
            if (padding && c != '=') return std::nullopt;
            bits = bits << 6 | static_cast<std::uint32_t>(value);
        }
        for (int i = 0; i < 3 - padding; ++i) out += static_cast<char>((bits >> (16 - 8 * i)) & 0xff);
    }
    return out;
}

}  // namespace promod
