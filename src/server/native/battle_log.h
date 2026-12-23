// The battle server's log: each line is built in its own buffer and handed
// to standard output in one write, then flushed only when it matters.
//
// main() used to set std::unitbuf, which made every << on std::cout a
// flush, so one system call per piece of a line, on the simulation thread
// (a broadside's per-hit lines were some 800 writes in one step). Now a
// line goes out whole (LogLine's destructor), lines that mark the battle's
// course (start, end, joins, disconnects, the status line) flush at once,
// and the rest at most once a second (flush_if_due, from the server loop).
// Lines written to std::cerr flush std::cout first (cerr is tied to it), so
// the two stay in order in a shared log file.
#pragma once

#include <chrono>
#include <iostream>
#include <sstream>
#include <string>

namespace naval::log {

// Where finished lines go. Tests put their own in (set_sink).
class Sink {
public:
    virtual ~Sink() = default;
    virtual void write(const std::string& text) = 0;  // one whole line (or a few)
    virtual void flush() = 0;
};

class StdoutSink : public Sink {
public:
    void write(const std::string& text) override { std::cout.write(text.data(), static_cast<std::streamsize>(text.size())); }
    void flush() override { std::cout.flush(); }
};

struct State {
    Sink* sink = nullptr;
    bool dirty = false;  // written since the last flush
    std::chrono::steady_clock::time_point flushed_at{};
};

inline State& state() {
    static StdoutSink out;
    static State current{&out};
    return current;
}

// Swaps the sink (tests); returns the one it replaces.
inline Sink* set_sink(Sink* sink) {
    Sink* previous = state().sink;
    state().sink = sink;
    return previous;
}

inline void flush() {
    State& current = state();
    current.sink->flush();
    current.dirty = false;
    current.flushed_at = std::chrono::steady_clock::now();
}

// The server loop calls this each pass: buffered lines reach the log file
// within `every`, at the cost of one flush per `every`, not one per line.
inline void flush_if_due(std::chrono::steady_clock::time_point now,
                         std::chrono::milliseconds every = std::chrono::milliseconds(1000)) {
    State& current = state();
    if (current.dirty && now - current.flushed_at >= every) flush();
}

enum class Flush { kLater, kNow };

// One log line: LogLine() << "Join: " << name << "\n"; written whole when
// the temporary ends. A named LogLine can be built up over a loop.
// std::endl ends the line and flushes, as on std::cout.
class Line {
public:
    explicit Line(Flush flush = Flush::kLater) : flush_(flush == Flush::kNow) {}
    Line(const Line&) = delete;
    Line& operator=(const Line&) = delete;
    ~Line() {
        const std::string text = text_.str();
        State& current = state();
        if (!text.empty()) {
            current.sink->write(text);
            current.dirty = true;
        }
        if (flush_ && current.dirty) flush();
    }

    template <typename T>
    Line& operator<<(const T& value) {
        text_ << value;
        return *this;
    }
    Line& operator<<(std::ostream& (*manipulator)(std::ostream&)) {
        if (manipulator == static_cast<std::ostream& (*)(std::ostream&)>(std::endl)) {
            text_ << '\n';
            flush_ = true;
        } else {
            manipulator(text_);
        }
        return *this;
    }
    Line& operator<<(std::ios_base& (*manipulator)(std::ios_base&)) {
        manipulator(text_);
        return *this;
    }

private:
    std::ostringstream text_;
    bool flush_;
};

}  // namespace naval::log
