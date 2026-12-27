// The battle server's own demo of a round ([demos] record = on): every battle
// message it sent, to whom, and every one it received, from whom. The file is
// a client's demo in form (src/client/loader/DemoFile.cs) with records of its
// own, so src/server/tools/demo_check.py can hold a player's demo against it
// and take a player's part out as a demo the game plays:
//
//   16 sent      u8 1 when reliable, u8 how many, u16 each connection, the message
//   17 received  u16 connection, the message
//   18 joined    u16 connection, JSON {"name", "ship", "watcher"}
//   19 left      u16 connection
//    5 the end   JSON (a file without it was cut short)
//    6 seals     JSON list: the seals the players' clients told the lobby
//
// Seals: a running fingerprint of the file. The first is the SHA-256 of all
// that comes before the blocks; each block's is the SHA-256 of the last seal
// and of the SHA-256 of the block as written (both as hex text). The lobby hands the latest one to
// the players, whose own demos keep it, so a file changed after the round no
// longer fits what the others hold. The players' own seals, which the lobby
// writes to <file>.seals, go into this file the same way.
//
// The battle's thread only copies bytes. One thread packs and writes; when the
// disk fails, is nearly full or cannot keep up, the recording ends and the
// battle goes on.
#pragma once

#include "common/sha256.h"
#include "common/wire.h"

#include <zlib.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace naval {

class BattleDemo {
public:
    using Bytes = std::vector<unsigned char>;
    using Clock = std::chrono::steady_clock;

    static constexpr std::size_t kBlock = 256 * 1024;         // unpacked; the reader takes up to 1 MB
    static constexpr std::size_t kMostWaiting = 64;           // blocks the disk may be behind
    static constexpr std::size_t kMostRecord = 65535;
    static constexpr std::uintmax_t kSpareBytes = 500ull * 1024 * 1024;
    static constexpr std::chrono::seconds kBlockEvery{5};

    struct Order {  // what the lobby asks for (lobby/demos.cpp)
        std::string generation, file, arena, header;
    };

    // Four lines: the battle's generation, the file to write, the arena pack
    // (may be empty) and the header's JSON. False: none, or not this battle's.
    static bool read_order(const std::string& path, const std::string& generation, Order& order) {
        std::ifstream input(std::filesystem::u8path(path), std::ios::binary);
        return std::getline(input, order.generation) && std::getline(input, order.file) &&
               std::getline(input, order.arena) && std::getline(input, order.header) && !generation.empty() &&
               order.generation == generation && !order.file.empty();
    }

    BattleDemo() = default;
    BattleDemo(const BattleDemo&) = delete;
    BattleDemo& operator=(const BattleDemo&) = delete;
    ~BattleDemo() { stop("{}"); }

    bool active() const { return active_; }

    void start(const Order& order, const std::string& seal_file) {
        stop("{}");
        order_ = order;
        seal_file_ = seal_file;
        seals_read_ = 0;
        failed_ = false;
        ending_ = false;
        error_.clear();
        waiting_.clear();
        block_.clear();
        began_ = cut_at_ = Clock::now();
        active_ = true;
        writer_ = std::thread([this] { write(); });
    }

    // The end, waiting for the file. `summary`: JSON.
    void stop(const std::string& summary) {
        if (!writer_.joinable()) return;
        if (active_) {
            add(5, {}, reinterpret_cast<const unsigned char*>(summary.data()), summary.size());
            hand();
        }
        active_ = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ending_ = true;
        }
        wake_.notify_all();
        writer_.join();
    }

    void sent(const std::vector<std::uint16_t>& to, bool reliable, const Bytes& message) {
        if (!active_ || to.empty() || to.size() > 255) return;
        Bytes head{static_cast<unsigned char>(reliable ? 1 : 0), static_cast<unsigned char>(to.size())};
        for (const std::uint16_t id : to) wire::append_u16(head, id);
        add(16, head, message.data(), message.size());
    }

    void received(std::uint16_t from, const unsigned char* message, std::size_t size) {
        if (!active_) return;
        Bytes head;
        wire::append_u16(head, from);
        add(17, head, message, size);
    }

    void joined(std::uint16_t id, const std::string& who) {
        if (!active_) return;
        Bytes head;
        wire::append_u16(head, id);
        add(18, head, reinterpret_cast<const unsigned char*>(who.data()), who.size());
    }

    void left(std::uint16_t id) {
        if (!active_) return;
        Bytes head;
        wire::append_u16(head, id);
        add(19, head, nullptr, 0);
    }

    // Every pass of the battle's loop. False once, when the recording broke
    // off (`why`).
    bool tick(std::string& why) {
        if (!active_) return true;
        if (!block_.empty() && Clock::now() - cut_at_ >= kBlockEvery) hand();
        std::lock_guard<std::mutex> lock(mutex_);
        if (!failed_) return true;
        active_ = false;
        why = error_;
        return false;
    }

    // Text for a JSON string: player names hold no control characters, but a
    // broken file is not worth the assumption.
    static std::string quoted(const std::string& text) {
        std::string out = "\"";
        for (const char c : text) {
            if (static_cast<unsigned char>(c) < 0x20) continue;
            if (c == '"' || c == '\\') out += '\\';
            out += c;
        }
        return out + "\"";
    }

private:
    void add(unsigned char kind, const Bytes& head, const unsigned char* bytes, std::size_t size) {
        const std::size_t length = head.size() + size;
        if (length > kMostRecord) return;
        last_ms_ = static_cast<std::uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - began_).count());
        block_.push_back(kind);
        wire::append_u32(block_, last_ms_);
        wire::append_u16(block_, static_cast<std::uint16_t>(length));
        block_.insert(block_.end(), head.begin(), head.end());
        if (size > 0) block_.insert(block_.end(), bytes, bytes + size);
        if (block_.size() >= kBlock) hand();
    }

    void hand() {
        cut_at_ = Clock::now();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (waiting_.size() >= kMostWaiting && !failed_) {
                failed_ = true;
                error_ = "the disk is too slow";
            }
            if (!failed_) waiting_.emplace_back(std::move(block_), last_ms_);
        }
        block_ = Bytes();
        block_.reserve(kBlock + 4096);
        wake_.notify_all();
    }

    static std::string part(const std::string& data) {
        Bytes head;
        wire::append_u32(head, static_cast<std::uint32_t>(data.size()));
        wire::append_u32(head, static_cast<std::uint32_t>(
                                   crc32(0, reinterpret_cast<const Bytef*>(data.data()), static_cast<uInt>(data.size()))));
        return std::string(head.begin(), head.end()) + data;
    }

    static std::string packed(const Bytes& block, std::uint32_t last_ms) {
        z_stream stream{};
        if (deflateInit2(&stream, 6, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK)
            throw std::runtime_error("cannot pack");
        std::string out(deflateBound(&stream, static_cast<uLong>(block.size())), '\0');
        stream.next_in = const_cast<Bytef*>(block.data());
        stream.avail_in = static_cast<uInt>(block.size());
        stream.next_out = reinterpret_cast<Bytef*>(&out[0]);
        stream.avail_out = static_cast<uInt>(out.size());
        const int done = deflate(&stream, Z_FINISH);
        out.resize(stream.total_out);
        deflateEnd(&stream);
        if (done != Z_STREAM_END) throw std::runtime_error("cannot pack");
        Bytes head;
        wire::append_u32(head, static_cast<std::uint32_t>(out.size()));
        wire::append_u32(head, static_cast<std::uint32_t>(block.size()));
        wire::append_u32(head, static_cast<std::uint32_t>(
                                   crc32(0, reinterpret_cast<const Bytef*>(out.data()), static_cast<uInt>(out.size()))));
        wire::append_u32(head, last_ms);
        return std::string(head.begin(), head.end()) + out;
    }

    void write() {
        try {
            const std::filesystem::path path = std::filesystem::u8path(order_.file);
            std::filesystem::create_directories(path.parent_path());
            std::string arena;
            if (!order_.arena.empty()) {
                std::ifstream input(std::filesystem::u8path(order_.arena), std::ios::binary);
                arena.assign(std::istreambuf_iterator<char>(input), {});
            }
            std::ofstream file(path, std::ios::binary | std::ios::trunc);
            const auto put = [&](const std::string& bytes) {
                std::error_code error;
                const auto room = std::filesystem::space(path.parent_path(), error);
                if (!error && room.available < kSpareBytes) throw std::runtime_error("the disk is nearly full");
                file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
                file.flush();
                if (!file) throw std::runtime_error("cannot write " + order_.file);
            };
            const std::string start = "NAPDEMO1" + part(order_.header) + part(arena);
            put(start);
            std::string seal = sha256_hex(start);
            const std::string id = seal.substr(0, 16);
            for (std::uint32_t number = 1;; ++number) {
                std::pair<Bytes, std::uint32_t> next;
                {
                    std::unique_lock<std::mutex> lock(mutex_);
                    wake_.wait(lock, [&] { return !waiting_.empty() || ending_; });
                    if (waiting_.empty()) return;
                    next = std::move(waiting_.front());
                    waiting_.pop_front();
                }
                take_seals(next.first, next.second);
                const std::string block = packed(next.first, next.second);
                put(block);
                seal = sha256_hex(seal + sha256_hex(block));
                show_seal(id, number, seal);
            }
        } catch (const std::exception& error) {
            std::lock_guard<std::mutex> lock(mutex_);
            failed_ = true;
            error_ = error.what();
        }
    }

    // The lines added to <file>.seals since the last block, as one record at
    // the block's start, so the end stays the last record of all.
    void take_seals(Bytes& block, std::uint32_t last_ms) {
        std::ifstream input(std::filesystem::u8path(order_.file + ".seals"), std::ios::binary);
        std::string line, list;
        input.seekg(seals_read_);
        while (std::getline(input, line) && !input.eof() && list.size() + line.size() < 60000) {
            seals_read_ += static_cast<std::streamoff>(line.size()) + 1;
            list += (list.empty() ? "[" : ",") + line;
        }
        if (list.empty()) return;
        list += "]";
        std::uint32_t first_ms = last_ms;  // times never go back: the block's first record's
        if (block.size() >= 5) first_ms = block[1] | block[2] << 8 | block[3] << 16 | static_cast<std::uint32_t>(block[4]) << 24;
        Bytes record{6};
        wire::append_u32(record, first_ms);
        wire::append_u16(record, static_cast<std::uint16_t>(list.size()));
        record.insert(record.end(), list.begin(), list.end());
        block.insert(block.begin(), record.begin(), record.end());
    }

    // For the lobby: "<generation> <file's id> <blocks> <seal>". Missed when the
    // lobby has it open on Windows; the next block's replaces it anyway.
    void show_seal(const std::string& id, std::uint32_t number, const std::string& seal) {
        const std::filesystem::path path = std::filesystem::u8path(seal_file_), fresh = std::filesystem::u8path(seal_file_ + ".new");
        std::ofstream(fresh, std::ios::binary | std::ios::trunc) << order_.generation << ' ' << id << ' ' << number << ' ' << seal << '\n';
        std::error_code error;
        std::filesystem::rename(fresh, path, error);
    }

    // The battle's thread.
    bool active_ = false;
    Bytes block_;
    std::uint32_t last_ms_ = 0;
    Clock::time_point began_, cut_at_;
    // Set before the writer starts.
    Order order_;
    std::string seal_file_;
    std::streamoff seals_read_ = 0;  // the writer's
    // Both.
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<std::pair<Bytes, std::uint32_t>> waiting_;
    bool failed_ = false, ending_ = false;
    std::string error_;
    std::thread writer_;
};

}  // namespace naval
