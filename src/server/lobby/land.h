// The land of an arena pack. A pack may hold all of it (one height map), or
// name pieces cut from the game's own terrain, which is not ours to give
// away: the pack then has each piece's box and sha256, and the first players
// to join send the pieces from their own game (POST /promod/land). A piece is
// taken only when its hash is the pack's, so nobody can change a coast.
//
// The battle server reads one file at each battle's start: the pack's height
// map, or the "NALAND1" file written here (native/common/height_map.h).
#pragma once

#include "common.h"
#include "sys.h"

#include <functional>
#include <mutex>
#include <set>

namespace promod {

// A piece's side in pixels, and how many pieces and pixels a pack may name.
constexpr int kMaxPieceSide = 1024;
constexpr std::size_t kMaxSentPiece = 40000;  // what one request holds (64 KB of base64 and JSON)
constexpr std::size_t kMaxPieces = 1024, kMaxLandPixels = 16 * 1024 * 1024;
// The battle server's file holds all the land and is written whole: at most
// this often while pieces come in, and this long after a write that failed.
constexpr double kLandWriteSeconds = 2, kLandRetrySeconds = 5;

class Land {
public:
    // manifest: the pack's server/manifest.json. folder: the pack's server/
    // folder. kept: where received pieces are saved.
    Land(const json& manifest, const fs::path& folder, const fs::path& kept);

    const fs::path& file() const { return file_; }  // for the battle server
    // Its land is in the battle server's file (an unknown arena's is). Writes
    // the file first when it is due, so land that came is soon used.
    bool ready(const std::string& arena);
    std::vector<int> wanted() const;                // the pieces no one has sent yet
    // Takes a piece: true when it is here now, false when it is not the
    // pack's (its hash or its number). Call save() after the last one.
    bool add(int id, const std::string& heights);
    void save();  // writes the battle server's file when pieces came, if it is due

    std::function<double()> clock = monotonic;

private:
    struct Piece {
        int id = 0, x = 0, y = 0, w = 0, h = 0;
        std::string arena, sha, heights;
        bool here = false, saved = false;  // saved: in the battle server's file
    };
    void write_when_due();  // lock_ held; never throws
    void write();           // lock_ held
    mutable std::mutex lock_;
    std::mutex keep_lock_;  // one piece is kept at a time; taken before lock_
    fs::path file_, kept_;
    int canvas_ = 0;
    std::map<int, Piece> pieces_;
    bool changed_ = false, failed_ = false;  // pieces the file lacks; the last write failed
    double next_write_ = 0;
};

// Standard base64 with padding; nothing for anything else.
std::optional<std::string> base64_decode(const std::string& text);

}  // namespace promod
