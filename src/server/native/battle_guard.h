// Small, data-free pieces of the battle server's input checks: the
// battle-chat link filter, text cleaning for chat, logs and the result/state
// files, captain name checks, token buckets, a per-peer log throttle, the wait
// for a join after a connection, and the reload rescale behind crew focus (how
// the guns turn: captain_guns.h). Header-only and free of game data so
// native/tests/guard_tests.cpp can test it without the game's files;
// local_battle.cpp is its only other user.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace naval::guard {

using Clock = std::chrono::steady_clock;

// --- the battle-chat link filter -------------------------------------------
//
// No links in battle chat. The same rules as
// server/control_plane/chat_filter.py; tests/test_chat_filter.py checks that
// both TLD lists match.
inline const char* const kLinkTlds[] = {
    "ac", "ai", "am", "app", "ar", "art", "at", "au", "be", "bet", "bio", "biz", "blog", "br",
    "by", "ca", "cam", "cc", "cf", "ch", "chat", "cl", "click", "club", "cn", "co", "com", "cx",
    "cz", "de", "dev", "digital", "download", "email", "es", "eu", "fi", "fm", "fr", "fun", "ga",
    "gd", "ge", "gg", "gl", "gq", "gs", "gy", "host", "icu", "id", "ie", "il", "im", "in", "info",
    "io", "ir", "is", "it", "jp", "kim", "kr", "la", "li", "link", "live", "lol", "lt",
    "lu", "lv", "ly", "ma", "me", "media", "mk", "ml", "mn", "mobi", "ms", "mx", "my", "name",
    "net", "network", "news", "nl", "no", "nu", "nz", "one", "onion", "online", "org", "ovh",
    "page", "ph", "pk", "pl", "pm", "pro", "pt", "pw", "re", "red", "ro", "rs", "ru", "sa", "sbs",
    "se", "sh", "shop", "si", "site", "sk", "so", "space", "st", "store", "stream", "su", "tech",
    "tk", "tl", "to", "today", "top", "tr", "tv", "tw", "ua", "uk", "us", "uy", "uz", "vc", "vip",
    "vn", "wiki", "win", "work", "ws", "xxx", "xyz", "za", "zip"
};

inline bool link_tld(const std::string& tld) {
    return std::any_of(std::begin(kLinkTlds), std::end(kLinkTlds),
                       [&](const char* known) { return tld == known; });
}

// Lower-case ASCII; full-width ASCII and lookalike dots become ASCII, zero-width
// characters vanish, and any other non-ASCII character becomes one space.
inline std::string link_normal_text(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t index = 0; index < text.size();) {
        const unsigned char lead = static_cast<unsigned char>(text[index]);
        std::size_t length = lead < 0x80 ? 1 : (lead >> 5) == 0x6 ? 2 : (lead >> 4) == 0xe ? 3
            : (lead >> 3) == 0x1e ? 4 : 1;
        if (index + length > text.size()) {
            length = 1;
        }
        std::uint32_t code = lead;
        if (length == 2) {
            code = ((lead & 0x1fu) << 6) | (static_cast<unsigned char>(text[index + 1]) & 0x3fu);
        } else if (length == 3) {
            code = ((lead & 0x0fu) << 12) | ((static_cast<unsigned char>(text[index + 1]) & 0x3fu) << 6) |
                (static_cast<unsigned char>(text[index + 2]) & 0x3fu);
        }
        index += length;
        if (code == 0xad || (code >= 0x200b && code <= 0x200d) || code == 0x2060 || code == 0xfeff) {
            continue;
        }
        if (code == 0x3002 || code == 0xff61 || code == 0x2024 || code == 0x2027) {
            code = '.';
        } else if (code >= 0xff01 && code <= 0xff5e) {
            code -= 0xfee0;
        } else if (length > 1) {
            code = ' ';
        }
        const char ascii = static_cast<char>(code);
        out.push_back(code >= 'A' && code <= 'Z' ? static_cast<char>(ascii - 'A' + 'a') : ascii);
    }
    return out;
}

namespace detail {
// The classes std::regex used (C locale): \s, \w, \d, [a-z].
inline bool space(unsigned char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
inline bool digit(unsigned char c) { return c >= '0' && c <= '9'; }
inline bool lower(unsigned char c) { return c >= 'a' && c <= 'z'; }
inline bool word(unsigned char c) { return lower(c) || digit(c) || (c >= 'A' && c <= 'Z') || c == '_'; }
inline bool alnum(unsigned char c) { return lower(c) || digit(c); }  // [a-z0-9]
inline bool hchar(unsigned char c) { return alnum(c) || c == '-'; }  // [a-z0-9-]
inline bool at(const std::string& s, std::size_t i, const char* literal) {
    for (std::size_t k = 0; literal[k] != 0; ++k) {
        if (i + k >= s.size() || s[i + k] != literal[k]) return false;
    }
    return true;
}
inline unsigned char ch(const std::string& s, std::size_t i) {
    return i < s.size() ? static_cast<unsigned char>(s[i]) : 0;
}
// \b before s[i] when s[i] is a word character.
inline bool word_start(const std::string& s, std::size_t i) { return i == 0 || !word(ch(s, i - 1)); }
// Every run of whitespace becomes one space. Each pattern below takes
// whitespace only as \s* or \s+, so this changes no match, and it bounds
// every whitespace step to one character.
inline std::string collapse_spaces(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (space(static_cast<unsigned char>(s[i]))) {
            if (out.empty() || out.back() != ' ') out.push_back(' ');
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}
inline std::size_t skip_space(const std::string& s, std::size_t i) { return ch(s, i) == ' ' ? i + 1 : i; }
}  // namespace detail

// One linear pass per rule over the normalised, whitespace-collapsed text.
// It finds exactly what the former std::regex rules found (kept as
// comments; guard_tests.cpp checks them), with
// no backtracking and no recursion, so a 65 KB line costs microseconds.
inline bool contains_link(const std::string& raw) {
    using namespace detail;
    // TLDs that are also everyday words: "um ponto com certeza" is a sentence.
    static const std::set<std::string> word_tlds{
        "am", "art", "at", "be", "bet", "chat", "club", "com", "do", "fun", "in", "is", "it", "live",
        "me", "name", "news", "no", "one", "page", "red", "se", "so", "to", "today", "top", "win", "work"};
    std::string text = collapse_spaces(link_normal_text(raw));

    // \s*[\[({<]\s*(?:\.|dot|ponto)\s*[\])}>]\s*  ->  "."
    {
        std::string out;
        out.reserve(text.size());
        const auto open = [](unsigned char c) { return c == '[' || c == '(' || c == '{' || c == '<'; };
        const auto close = [](unsigned char c) { return c == ']' || c == ')' || c == '}' || c == '>'; };
        for (std::size_t i = 0; i < text.size();) {
            std::size_t j = skip_space(text, i);
            bool matched = false;
            if (open(ch(text, j))) {
                j = skip_space(text, j + 1);
                std::size_t word_length = at(text, j, ".") ? 1 : at(text, j, "dot") ? 3 : at(text, j, "ponto") ? 5 : 0;
                if (word_length > 0) {
                    j = skip_space(text, j + word_length);
                    if (close(ch(text, j))) {
                        j = skip_space(text, j + 1);
                        matched = true;
                    }
                }
            }
            if (matched) {
                out.push_back('.');
                i = j;
            } else {
                out.push_back(text[i]);
                ++i;
            }
        }
        text.swap(out);
    }

    // \s+(dot|ponto)\s+([a-z]{2,24})\b  ->  ".tld" for a known TLD (a word
    // TLD only after "dot"), otherwise unchanged.
    {
        std::string joined;
        joined.reserve(text.size());
        std::size_t last = 0;
        for (std::size_t i = 0; i < text.size();) {
            if (text[i] == ' ') {
                std::size_t j = i + 1;
                const bool dot = at(text, j, "dot");
                const bool ponto = !dot && at(text, j, "ponto");
                if (dot || ponto) {
                    j += dot ? 3 : 5;
                    if (ch(text, j) == ' ') {
                        const std::size_t begin = j + 1;
                        std::size_t end = begin;
                        while (lower(ch(text, end))) ++end;
                        const std::size_t length = end - begin;
                        if (length >= 2 && length <= 24 && !word(ch(text, end))) {
                            const std::string tld = text.substr(begin, length);
                            joined.append(text, last, i - last);
                            if (link_tld(tld) && (dot || !word_tlds.count(tld))) {
                                joined += "." + tld;
                            } else {
                                joined.append(text, i, end - i);
                            }
                            last = i = end;
                            continue;
                        }
                    }
                }
            }
            ++i;
        }
        joined.append(text, last, std::string::npos);
        text.swap(joined);
    }
    const std::size_t n = text.size();

    // \b(?:https?|ftps?|wss?|steam|file|mailto|discord|ts3server|irc)\s*:|://
    // \bwww\s*\.
    // \b\d{1,3}(?:\s*\.\s*\d{1,3}){3}\b
    static const char* const schemes[] = {"https", "http", "ftps", "ftp", "wss", "ws", "steam", "file",
                                          "mailto", "discord", "ts3server", "irc"};
    const auto digits = [&](std::size_t i, std::size_t& end) {
        end = i;
        while (digit(ch(text, end))) ++end;
        return end > i && end - i <= 3;
    };
    for (std::size_t i = 0; i < n; ++i) {
        if (at(text, i, "://")) return true;
        const unsigned char c = ch(text, i);
        if (!word(c) || !word_start(text, i)) continue;
        for (const char* scheme : schemes) {
            if (at(text, i, scheme)) {
                const std::size_t after = i + std::char_traits<char>::length(scheme);
                if (ch(text, skip_space(text, after)) == ':') return true;
            }
        }
        if (at(text, i, "www") && ch(text, skip_space(text, i + 3)) == '.') return true;
        std::size_t end = 0;
        if (digits(i, end)) {
            bool ok = true;
            for (int group = 0; group < 3 && ok; ++group) {
                std::size_t j = skip_space(text, end);
                ok = ch(text, j) == '.' && digits(skip_space(text, j + 1), end);
            }
            if (ok && !word(ch(text, end))) return true;
        }
    }

    // H runs ([a-z0-9-]+) and letter runs, each from its first character.
    std::vector<std::size_t> run_end(n + 1, n), letters_end(n + 1, n);
    for (std::size_t i = n; i-- > 0;) {
        const unsigned char c = ch(text, i);
        run_end[i] = hchar(c) ? run_end[i + 1] : i;
        letters_end[i] = lower(c) ? letters_end[i + 1] : i;
    }
    run_end[n] = letters_end[n] = n;
    // \.([a-z]{2,24})\b at a dot: the end of the TLD, or 0 when it fails.
    const auto tld_end = [&](std::size_t dot) -> std::size_t {
        const std::size_t end = letters_end[dot + 1];
        const std::size_t length = end - (dot + 1);
        return length >= 2 && length <= 24 && !word(ch(text, end)) ? end : 0;
    };

    // \b[a-z0-9](?:[a-z0-9-]*[a-z0-9])?(?:\.[a-z0-9-]+)*\.([a-z]{2,24})\b
    // Backtracking took the deepest dot of the label chain whose TLD fits:
    // deepest[d] is that dot for the chain from dot d on (npos: none).
    {
        const std::size_t none = std::string::npos;
        std::vector<std::size_t> deepest(n + 1, none);
        for (std::size_t d = n; d-- > 0;) {
            if (text[d] != '.' || !hchar(ch(text, d + 1))) continue;
            const std::size_t segment_end = run_end[d + 1];
            const std::size_t next = ch(text, segment_end) == '.' ? deepest[segment_end] : none;
            deepest[d] = next != none ? next : tld_end(d) != 0 ? d : none;
        }
        for (std::size_t s = 0; s < n;) {
            if (alnum(ch(text, s)) && word_start(text, s)) {
                const std::size_t label_end = run_end[s];
                if (alnum(ch(text, label_end - 1)) && ch(text, label_end) == '.' && deepest[label_end] != none) {
                    const std::size_t dot = deepest[label_end];
                    const std::size_t end = tld_end(dot);
                    if (link_tld(text.substr(dot + 1, end - dot - 1))) return true;
                    s = end;
                    continue;
                }
            }
            ++s;
        }
    }

    // \b[a-z0-9-]+\s*\.\s*([a-z]{2,24})\s*/\s*[a-z0-9]
    for (std::size_t s = 0; s < n;) {
        const unsigned char c = ch(text, s);
        const bool boundary = s == 0 ? word(c) : word(ch(text, s - 1)) != word(c);
        if (hchar(c) && boundary) {
            std::size_t j = skip_space(text, run_end[s]);
            if (ch(text, j) == '.') {
                const std::size_t begin = skip_space(text, j + 1);
                const std::size_t end = letters_end[begin < n ? begin : n];
                const std::size_t length = end - begin;
                j = skip_space(text, end);
                if (length >= 2 && length <= 24 && ch(text, j) == '/' && alnum(ch(text, skip_space(text, j + 1)))) {
                    if (link_tld(text.substr(begin, length))) return true;
                    s = skip_space(text, j + 1) + 1;
                    continue;
                }
            }
        }
        ++s;
    }
    return false;
}

// --- text bound for clients, logs and files ---------------------------------

// A UTF-8 character at s[i]: its length and code point (a stray byte is one
// character, its own value).
inline std::size_t utf8_at(const std::string& s, std::size_t i, std::uint32_t& code) {
    const unsigned char lead = static_cast<unsigned char>(s[i]);
    std::size_t length = lead < 0x80 ? 1 : (lead >> 5) == 0x6 ? 2 : (lead >> 4) == 0xe ? 3 : (lead >> 3) == 0x1e ? 4 : 1;
    if (i + length > s.size()) length = 1;
    for (std::size_t k = 1; k < length; ++k) {
        if ((static_cast<unsigned char>(s[i + k]) & 0xc0) != 0x80) length = 1;
    }
    code = lead;
    if (length == 2) code = ((lead & 0x1fu) << 6) | (s[i + 1] & 0x3fu);
    if (length == 3) code = ((lead & 0x0fu) << 12) | ((s[i + 1] & 0x3fu) << 6) | (s[i + 2] & 0x3fu);
    if (length == 4) {
        code = ((lead & 0x07u) << 18) | ((s[i + 1] & 0x3fu) << 12) | ((s[i + 2] & 0x3fu) << 6) | (s[i + 3] & 0x3fu);
    }
    return length;
}

// Characters that change how text around them is laid out or read: C0/C1
// controls, DEL, bidirectional overrides and isolates, line separators.
inline bool layout_control(std::uint32_t code) {
    return code < 0x20 || (code >= 0x7f && code <= 0x9f) || code == 0x200e || code == 0x200f ||
           (code >= 0x2028 && code <= 0x202e) || (code >= 0x2066 && code <= 0x2069);
}

// Relayed chat (and the names on it): one line, no control characters, and
// no Unity rich-text tags: "<" and ">" become the look-alike "«" and "»"
// (Latin-1, in the game's fonts), so "<color=red>" shows as typed. Runs of
// spaces collapse; leading and trailing spaces go.
inline std::string chat_display_text(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size();) {
        std::uint32_t code = 0;
        const std::size_t length = utf8_at(text, i, code);
        if (code == '\t' || code == '\n' || code == '\r' || code == 0x2028 || code == 0x2029) {
            if (!out.empty() && out.back() != ' ') out.push_back(' ');
        } else if (code == ' ') {
            if (!out.empty() && out.back() != ' ') out.push_back(' ');
        } else if (layout_control(code)) {
            // dropped
        } else if (code == '<') {
            out += "\xc2\xab";
        } else if (code == '>') {
            out += "\xc2\xbb";
        } else {
            out.append(text, i, length);
        }
        i += length;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

// A tab-separated field of the .result/.state files the lobby parses (and of
// a log line): a tab, a line break or any other control character would add a
// field or a line, so each becomes a space.
inline std::string field_text(const std::string& text) {
    std::string out(text);
    for (char& c : out) {
        const unsigned char value = static_cast<unsigned char>(c);
        if (value < 0x20 || value == 0x7f) c = ' ';
    }
    return out;
}

// --- captain names ------------------------------------------------------------

// The roster's names are compared case-insensitively (ASCII), never with a
// wildcard: "*" names a captain called "*", nobody else.
inline bool names_equal(const std::string& a, const std::string& b) {
    const auto fold = [](unsigned char c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c; };
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(), [&](unsigned char x, unsigned char y) { return fold(x) == fold(y); });
}

constexpr std::size_t kMaxJoinedNameBytes = 64;  // the roster's own limit

// A name from a client's join (InstanceJoinInfo): 1..64 bytes, no control
// characters, no "*" (the open world's development wildcard).
inline bool valid_joined_name(const std::string& name) {
    if (name.empty() || name.size() > kMaxJoinedNameBytes || name == "*") return false;
    return std::none_of(name.begin(), name.end(), [](unsigned char c) { return c < 0x20 || c == 0x7f; });
}

// An optional per-captain join token: "<name>\x1f<token>". The stock client
// sends the bare name; a loader that has one appends it.
inline void split_join_token(const std::string& joined, std::string& name, std::string& token) {
    const std::size_t separator = joined.find('\x1f');
    name = joined.substr(0, separator);
    token = separator == std::string::npos ? std::string() : joined.substr(separator + 1);
}

// --- rates ----------------------------------------------------------------

// rate tokens a second, up to burst. A fresh bucket is full.
struct TokenBucket {
    double rate = 1.0;
    double burst = 1.0;
    double tokens = -1.0;  // < 0: not started, full
    Clock::time_point last{};

    TokenBucket() = default;
    TokenBucket(double per_second, double most) : rate(per_second), burst(most) {}

    bool take(Clock::time_point now, double cost = 1.0) {
        if (tokens < 0.0) {
            tokens = burst;
        } else {
            const double seconds = std::chrono::duration<double>(now - last).count();
            if (seconds > 0.0) tokens = std::min(burst, tokens + seconds * rate);
        }
        last = now;
        if (tokens >= cost) {
            tokens -= cost;
            return true;
        }
        return false;
    }
};

// Per-peer packet budget: a token bucket per peer, and a peer whose packets
// keep being refused (more than `abuse_drops` in `window`) is to be closed.
class PeerBudget {
public:
    PeerBudget(double per_second, double burst, std::uint64_t abuse_drops, std::chrono::milliseconds window)
        : rate_(per_second), burst_(burst), abuse_drops_(abuse_drops), window_(window) {}

    // True: process the packet. False: drop it; *abusive is set when the peer
    // has gone over its budget for long enough to be disconnected.
    bool admit(std::uint64_t peer, Clock::time_point now, bool* abusive = nullptr) {
        Entry& entry = peers_.try_emplace(peer, Entry{TokenBucket(rate_, burst_), 0, now}).first->second;
        if (now - entry.window_start > window_) {
            entry.window_start = now;
            entry.dropped = 0;
        }
        if (entry.bucket.take(now)) return true;
        ++entry.dropped;
        ++total_dropped_;
        if (abusive != nullptr) *abusive = entry.dropped > abuse_drops_;
        return false;
    }
    void forget(std::uint64_t peer) { peers_.erase(peer); }
    std::uint64_t total_dropped() const { return total_dropped_; }
    std::size_t tracked() const { return peers_.size(); }

private:
    struct Entry {
        TokenBucket bucket;
        std::uint64_t dropped;
        Clock::time_point window_start;
    };
    double rate_, burst_;
    std::uint64_t abuse_drops_;
    std::chrono::milliseconds window_;
    std::map<std::uint64_t, Entry> peers_;
    std::uint64_t total_dropped_ = 0;
};

// A log line per peer and kind: the first `per_window` in each window are
// printed; the rest are counted and reported once when the next window opens.
class LogThrottle {
public:
    LogThrottle(unsigned per_window, std::chrono::milliseconds window) : per_window_(per_window), window_(window) {}

    // True: print the line. *suppressed: lines held back in the window just
    // closed (report them with this one), 0 otherwise.
    bool allow(std::uint64_t peer, Clock::time_point now, std::uint64_t* suppressed) {
        if (suppressed != nullptr) *suppressed = 0;
        if (entries_.size() > 4096) entries_.clear();  // bounded whatever peers do
        Entry& entry = entries_.try_emplace(peer, Entry{0, 0, now}).first->second;
        if (now - entry.window_start > window_) {
            if (suppressed != nullptr) *suppressed = entry.suppressed;
            entry = Entry{0, 0, now};
        }
        if (entry.shown < per_window_) {
            ++entry.shown;
            return true;
        }
        ++entry.suppressed;
        return false;
    }
    void forget(std::uint64_t peer) { entries_.erase(peer); }

private:
    struct Entry {
        unsigned shown;
        std::uint64_t suppressed;
        Clock::time_point window_start;
    };
    unsigned per_window_;
    std::chrono::milliseconds window_;
    std::map<std::uint64_t, Entry> entries_;
};

// Connections that have not joined yet: each must send a valid join within
// the timeout or be closed.
class JoinDeadline {
public:
    // What a connection did before its join: when it connected, how many
    // instance pings (157) it sent and when the first came. The real client
    // sends its join from Unity's main thread, after the battle scene loads;
    // the measurement says how long that takes and whether the client's ping
    // timer (its own thread, every 2 s) reaches the server meanwhile.
    struct Timing {
        std::chrono::milliseconds to_join{0};
        std::chrono::milliseconds to_first_ping{-1};  // -1: no ping before the join
        unsigned pings = 0;
    };

    explicit JoinDeadline(std::chrono::milliseconds timeout) : timeout_(timeout) {}
    void connected(std::uint64_t peer, Clock::time_point now) { pending_[peer] = Pending{now}; }
    // An instance ping from a connection that has not joined yet.
    void pinged(std::uint64_t peer, Clock::time_point now) {
        const auto it = pending_.find(peer);
        if (it == pending_.end()) return;
        if (it->second.pings++ == 0) it->second.first_ping = now;
    }
    // The connection joined; returns how it got there, or nothing when it
    // was not waiting (a second join, or one never seen connecting).
    bool joined(std::uint64_t peer, Clock::time_point now, Timing* timing) {
        const auto it = pending_.find(peer);
        if (it == pending_.end()) return false;
        if (timing != nullptr) {
            using std::chrono::duration_cast;
            using std::chrono::milliseconds;
            timing->to_join = duration_cast<milliseconds>(now - it->second.since);
            timing->pings = it->second.pings;
            timing->to_first_ping = it->second.pings == 0
                                        ? milliseconds(-1)
                                        : duration_cast<milliseconds>(it->second.first_ping - it->second.since);
        }
        pending_.erase(it);
        return true;
    }
    void joined(std::uint64_t peer) { pending_.erase(peer); }
    void gone(std::uint64_t peer) { pending_.erase(peer); }
    bool pending(std::uint64_t peer) const { return pending_.count(peer) != 0; }
    // The peers whose time ran out; they are forgotten here.
    std::vector<std::uint64_t> expired(Clock::time_point now) {
        std::vector<std::uint64_t> out;
        for (auto it = pending_.begin(); it != pending_.end();) {
            if (now - it->second.since >= timeout_) {
                out.push_back(it->first);
                it = pending_.erase(it);
            } else {
                ++it;
            }
        }
        return out;
    }

private:
    struct Pending {
        Clock::time_point since;
        Clock::time_point first_ping{};
        unsigned pings = 0;
    };
    std::chrono::milliseconds timeout_;
    std::map<std::uint64_t, Pending> pending_;
};

// --- crew focus and reloads -------------------------------------------------

// Guns reload at the rate of their crew share. When that share changes (crew
// focus, a broadside stood down), the time left on every running reload is
// scaled by old share / new share, so a reload costs the same crew-seconds
// whenever the focus is switched. factor = old share / new share.
inline void rescale_remaining(std::vector<float>& reload_until, float clock, float factor) {
    if (!(factor > 0.0f) || factor == 1.0f) return;
    for (float& until : reload_until) {
        if (until > clock) until = clock + (until - clock) * factor;
    }
}

// --- the crew focus wait ------------------------------------------------------
//
// A ship's crew focus changes at most once per wait: with
// no wait, a key macro could hold Gunnery while the guns reload and flip to
// Sailing for every turn, which is close to having both at once. The wait is
// the ship's CREW_SKILL_COOLDOWN when the data gives a sensible one, else the
// stock client's 10 s. last_change < 0: never changed.
constexpr float kCrewFocusWaitSeconds = 10.0f;
constexpr float kCrewFocusWaitMaxSeconds = 60.0f;

inline float crew_focus_wait(float data_cooldown) {
    return data_cooldown > 0.0f && data_cooldown <= kCrewFocusWaitMaxSeconds ? data_cooldown
                                                                           : kCrewFocusWaitSeconds;
}

inline bool crew_focus_change_allowed(float last_change, float now, float wait) {
    return last_change < 0.0f || now - last_change >= wait;
}

// --- the single-shot cooldown ---------------------------------------------------
//
// The stock client waits SHIP_SINGLE_SHOT_COOLDOWN (1 s on every hull) between
// single shots; a modified one need not. Shots held up on the way arrive
// together, so what is limited is their rate over time: `next` is when the
// next shot is due, and a shot may come up to kSingleShotEarlySeconds before
// it. An honest captain is never refused unless the line stalled for longer.
// The client counts its cooldown down in steps of 0.1 s, so it can end 0.1 s
// early.
constexpr float kSingleShotEarlySeconds = 2.0f;
constexpr float kSingleShotClientStep = 0.1f;

inline bool single_shot_allowed(float next, float now) {
    return now >= next - kSingleShotEarlySeconds;
}

// `next` once a single shot was fired at `now`.
inline float after_single_shot(float next, float now, float cooldown) {
    return std::max(next, now) + std::max(cooldown - kSingleShotClientStep, 0.0f);
}

}  // namespace naval::guard
