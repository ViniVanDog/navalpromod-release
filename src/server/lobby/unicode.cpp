#include "unicode.h"

#include "unicode_tables.h"

#include <algorithm>
#include <cstdio>

namespace promod {

namespace {

template <typename Row>
const Row* lookup(const Row* first, const Row* last, char32_t code) {
    const Row* found = std::lower_bound(first, last, code, [](const Row& row, char32_t c) { return row.code < c; });
    return found != last && found->code == code ? found : nullptr;
}

void put(std::string& out, char32_t c) {
    if (c < 0x80) {
        out += static_cast<char>(c);
    } else if (c < 0x800) {
        out += static_cast<char>(0xC0 | (c >> 6));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += static_cast<char>(0xE0 | (c >> 12));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (c >> 18));
        out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    }
}

// One code point at text[i]; false (and one byte) when it is not UTF-8.
bool step(const std::string& text, std::size_t& i, char32_t& c) {
    const unsigned char lead = static_cast<unsigned char>(text[i]);
    const int extra = lead < 0x80 ? 0 : lead >= 0xF0 ? 3 : lead >= 0xE0 ? 2 : lead >= 0xC0 ? 1 : -1;
    bool ok = extra >= 0 && i + static_cast<std::size_t>(extra) < text.size();
    c = extra > 0 ? lead & (0x3F >> extra) : lead;
    for (int k = 1; ok && k <= extra; ++k) {
        const unsigned char next = static_cast<unsigned char>(text[i + static_cast<std::size_t>(k)]);
        ok = (next & 0xC0) == 0x80;
        c = (c << 6) | (next & 0x3F);
    }
    i += ok ? static_cast<std::size_t>(extra) + 1 : 1;
    return ok;
}

// Bytes that are not UTF-8 pass through unchanged.
std::string mapped(const std::string& text, const UnicodeText* first, const UnicodeText* last) {
    std::string out;
    for (std::size_t i = 0; i < text.size();) {
        const std::size_t at = i;
        char32_t c;
        if (!step(text, i, c)) out += text[at];
        else if (const UnicodeText* row = lookup(first, last, c)) out += row->utf8;
        else put(out, c);
    }
    return out;
}

constexpr char32_t kSBase = 0xAC00, kLBase = 0x1100, kVBase = 0x1161, kTBase = 0x11A7;
constexpr char32_t kLCount = 19, kVCount = 21, kTCount = 28, kNCount = kVCount * kTCount, kSCount = kLCount * kNCount;

unsigned combining(char32_t c) {
    const UnicodeClass* row = lookup(std::begin(kCombiningClasses), std::end(kCombiningClasses), c);
    return row ? row->value : 0;
}

char32_t compose(char32_t first, char32_t second) {
    if (first >= kLBase && first < kLBase + kLCount && second >= kVBase && second < kVBase + kVCount)
        return kSBase + ((first - kLBase) * kVCount + (second - kVBase)) * kTCount;
    if (first >= kSBase && first < kSBase + kSCount && (first - kSBase) % kTCount == 0 && second > kTBase &&
        second < kTBase + kTCount)
        return first + (second - kTBase);
    const auto* end = std::end(kCompositions);
    const auto* found = std::lower_bound(std::begin(kCompositions), end, std::make_pair(first, second),
                                         [](const UnicodePair& row, const std::pair<char32_t, char32_t>& key) {
                                             return row.first != key.first ? row.first < key.first : row.second < key.second;
                                         });
    return found != end && found->first == first && found->second == second ? found->composite : 0;
}

}  // namespace

std::u32string utf8_decode(const std::string& text) {
    std::u32string out;
    for (std::size_t i = 0; i < text.size();) {
        char32_t c;
        out += step(text, i, c) ? c : U'\uFFFD';
    }
    return out;
}

std::string utf8_encode(const std::u32string& text) {
    std::string out;
    for (char32_t c : text) put(out, c);
    return out;
}

std::string casefold(const std::string& text) { return mapped(text, std::begin(kCaseFolds), std::end(kCaseFolds)); }

std::string upper(const std::string& text) { return mapped(text, std::begin(kUppers), std::end(kUppers)); }

bool other_category(char32_t code) {
    const auto* end = std::end(kOtherCategories);
    const auto* found = std::upper_bound(std::begin(kOtherCategories), end, code,
                                         [](char32_t c, const UnicodeRange& row) { return c < row.first; });
    return found != std::begin(kOtherCategories) && code <= (found - 1)->last;
}

bool is_space(char32_t code) { return std::binary_search(std::begin(kSpaces), std::end(kSpaces), code); }

std::string nfc(const std::string& text) {
    // Canonical decomposition.
    std::u32string d;
    for (char32_t c : utf8_decode(text)) {
        if (c >= kSBase && c < kSBase + kSCount) {
            const char32_t index = c - kSBase;
            d += kLBase + index / kNCount;
            d += kVBase + (index % kNCount) / kTCount;
            if (index % kTCount) d += kTBase + index % kTCount;
        } else if (const UnicodeDecomposition* row =
                       lookup(std::begin(kDecompositions), std::end(kDecompositions), c)) {
            d += row->parts;
        } else {
            d += c;
        }
    }
    // Canonical ordering: each run of non-starters sorted by class, stably.
    for (std::size_t i = 0; i < d.size();) {
        if (!combining(d[i])) {
            ++i;
            continue;
        }
        std::size_t j = i;
        while (j < d.size() && combining(d[j])) ++j;
        std::stable_sort(d.begin() + static_cast<std::ptrdiff_t>(i), d.begin() + static_cast<std::ptrdiff_t>(j),
                         [](char32_t a, char32_t b) { return combining(a) < combining(b); });
        i = j;
    }
    // Canonical composition (the Unicode sample's algorithm).
    if (d.empty()) return {};
    std::size_t starter = 0, kept = 1;
    unsigned last = combining(d[0]);
    if (last) last = 256;  // a leading combining mark blocks every composition
    for (std::size_t i = 1; i < d.size(); ++i) {
        const char32_t c = d[i];
        const unsigned cls = combining(c);
        const char32_t composite = compose(d[starter], c);
        if (composite && (last < cls || last == 0)) {
            d[starter] = composite;
        } else {
            if (!cls) starter = kept;
            last = cls;
            d[kept++] = c;
        }
    }
    d.resize(kept);
    return utf8_encode(d);
}

bool printable(char32_t code) {
    // Not printable: categories C* and Z* except the ASCII space; Python's
    // spaces outside C* are exactly Zs, Zl and Zp.
    return code == U' ' || !(other_category(code) || is_space(code));
}

std::string py_repr(const std::string& text) {
    const bool single = text.find('\'') != std::string::npos && text.find('"') == std::string::npos;
    const char quote = single ? '"' : '\'';
    std::string out(1, quote);
    for (std::size_t i = 0; i < text.size();) {
        const std::size_t at = i;
        char32_t c;
        char hex[16];
        if (!step(text, i, c)) {
            std::snprintf(hex, sizeof hex, "\\x%02x", static_cast<unsigned char>(text[at]));
            out += hex;
        } else if (c == '\\') {
            out += "\\\\";
        } else if (c == static_cast<char32_t>(quote)) {
            out += std::string("\\") + quote;
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\t') {
            out += "\\t";
        } else if (!printable(c)) {
            std::snprintf(hex, sizeof hex, c < 0x100 ? "\\x%02x" : c < 0x10000 ? "\\u%04x" : "\\U%08x",
                          static_cast<unsigned>(c));
            out += hex;
        } else {
            out.append(text, at, i - at);
        }
    }
    return out + quote;
}

}  // namespace promod
