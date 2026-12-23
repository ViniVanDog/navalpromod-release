// The battle result file, written on a thread of its own.
//
// The tick thread wrote x.result itself every two seconds and on each
// battle event: a temporary file, then a rename over the old one, which on
// Windows is retried (2 ms apart, up to 50 times) while the lobby has the
// file open. A slow disk or a busy lobby stalled the step that long. Now
// the tick thread builds the text and posts it here; one writer thread
// writes it.
//
// The mailbox holds one text: a newer post replaces a text not yet
// written, so only the newest is written, and texts are written in the
// order they were posted (an older one never lands over a newer one).
// Each text carries the battle generation it was built for, and is
// written only while the roster still names that generation (still_current
// is asked on the writer thread, just before the write), so an old
// battle's snapshot never lands over a newly assigned roster.
//
// flush() waits until every text posted so far is written or refused; the
// destructor flushes and joins, so the last result reaches the disk before
// the process ends.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

namespace naval {

class ResultWriter {
public:
    using Write = std::function<void(const std::string& path, const std::string& text)>;
    using StillCurrent = std::function<bool(const std::string& generation)>;

    struct Counts {
        std::uint64_t posted = 0;
        std::uint64_t written = 0;
        std::uint64_t replaced = 0;  // posted, then dropped for a newer text
        std::uint64_t refused = 0;   // its generation was no longer the roster's
    };

    ResultWriter(Write write, StillCurrent still_current)
        : write_(std::move(write)), still_current_(std::move(still_current)), thread_([this] { serve(); }) {}

    ResultWriter(const ResultWriter&) = delete;
    ResultWriter& operator=(const ResultWriter&) = delete;

    ~ResultWriter() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_all();
        thread_.join();  // writes what is pending first
    }

    // Never waits for a write: it only swaps the text into the mailbox.
    void post(std::string path, std::string generation, std::string text) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (pending_) ++counts_.replaced;
            pending_ = Job{std::move(path), std::move(generation), std::move(text)};
            ++counts_.posted;
            ++posted_seq_;
        }
        wake_.notify_all();
    }

    // Waits until every text posted before the call is written or refused.
    void flush() {
        std::unique_lock<std::mutex> lock(mutex_);
        const std::uint64_t target = posted_seq_;
        done_.wait(lock, [&] { return settled_seq_ >= target; });
    }

    // True while a text waits or is being written.
    bool busy() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return settled_seq_ < posted_seq_;
    }

    Counts counts() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return counts_;
    }

private:
    struct Job {
        std::string path;
        std::string generation;
        std::string text;
    };

    void serve() {
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            wake_.wait(lock, [&] { return pending_ || stopping_; });
            if (!pending_) return;  // stopping, nothing left
            Job job = std::move(*pending_);
            pending_.reset();
            const std::uint64_t seq = posted_seq_;  // this job settles every post up to here
            lock.unlock();
            bool current = false;
            try {
                current = !still_current_ || still_current_(job.generation);
                if (current) write_(job.path, job.text);
            } catch (...) {
                // A failed write leaves the old file; the next post tries again.
            }
            lock.lock();
            ++(current ? counts_.written : counts_.refused);
            settled_seq_ = seq;
            done_.notify_all();
        }
    }

    Write write_;
    StillCurrent still_current_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable done_;
    std::optional<Job> pending_;
    std::uint64_t posted_seq_ = 0;
    std::uint64_t settled_seq_ = 0;
    bool stopping_ = false;
    Counts counts_;
    std::thread thread_;  // last: started once the rest is set up
};

}  // namespace naval
