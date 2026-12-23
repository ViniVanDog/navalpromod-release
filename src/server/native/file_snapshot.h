// A small file the lobby rewrites while a battle runs (the roster, its
// .command file), read again only when it changes.
//
// The battle server looked at the roster three times and at .command once
// every 100 ms, each an open and a read (a roster is a few kilobytes). A
// snapshot asks for the file's time stamp and size, and reads it only
// when either differs from the last read, or when it was written in the
// last kRecentSeconds: a file system stamps files from a coarse clock (a
// few milliseconds on Linux, more on some), so a second write of the same
// size within one tick would otherwise look unchanged. When the file
// cannot be read (gone for a moment while the lobby replaces it), the last
// text read is kept.
#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>

namespace naval {

class FileSnapshot {
public:
    static constexpr int kRecentSeconds = 2;

    // Reads the file if it changed. True when the text read differs from
    // the text kept before (or is the first text read).
    bool refresh(const std::string& path) {
        std::error_code error;
        const auto written = std::filesystem::last_write_time(path, error);
        const auto size = error ? 0 : std::filesystem::file_size(path, error);
        if (error) {
            readable_ = false;
            known_ = false;
            return false;
        }
        const bool recent = std::filesystem::file_time_type::clock::now() - written <
                            std::chrono::seconds(kRecentSeconds);
        if (known_ && !recent && written == written_ && size == size_) {
            readable_ = true;
            return false;
        }
        std::ifstream input(path, std::ios::binary);
        if (!input) {
            readable_ = false;
            known_ = false;
            return false;
        }
        std::ostringstream text;
        text << input.rdbuf();
        ++reads_;
        readable_ = true;
        known_ = true;
        written_ = written;
        size_ = size;
        const bool changed = !read_once_ || text.str() != text_;
        read_once_ = true;
        if (changed) text_ = text.str();
        return changed;
    }

    // Whether the last refresh found the file and read it (or knew it).
    bool readable() const { return readable_; }
    // Whether any refresh has read it; text() is the last text read.
    bool read_once() const { return read_once_; }
    const std::string& text() const { return text_; }
    // Times the file was opened and read (tests).
    std::uint64_t reads() const { return reads_; }

private:
    bool readable_ = false;
    bool known_ = false;
    bool read_once_ = false;
    std::filesystem::file_time_type written_{};
    std::uintmax_t size_ = 0;
    std::string text_;
    std::uint64_t reads_ = 0;
};

// The whole file as it is now ("" when it can't be read).
inline std::string file_text(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return {};
    std::ostringstream text;
    text << input.rdbuf();
    return text.str();
}

// Runs read(), which opens the file several times (a new round reads the
// roster for its ships, terrain, hold, bots, generation, password and
// addresses), again while the file changed under it: so the round never
// mixes two rosters the lobby wrote a moment apart. At most `attempts`
// runs; read()'s result from the last one. `again` hears of each rerun.
template <typename Read, typename Again>
bool read_steady(const std::string& path, Read read, Again again, int attempts = 3) {
    std::string before = file_text(path);
    for (int attempt = 1;; ++attempt) {
        const bool ok = read();
        std::string after = file_text(path);
        if (after == before || attempt >= attempts) return ok;
        again();
        before = std::move(after);
    }
}

}  // namespace naval
