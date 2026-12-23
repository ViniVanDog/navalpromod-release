#include "xml.h"

#include <cstring>

namespace promod::xml {

namespace {

[[noreturn]] void fail(const std::string& why, std::size_t at) {
    throw PromodError("XML: " + why + " at byte " + std::to_string(at));
}

void append_utf8(std::string& out, unsigned long code, std::size_t at) {
    if (code == 0 || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) fail("bad character reference", at);
    if (code < 0x80) {
        out += static_cast<char>(code);
    } else if (code < 0x800) {
        out += static_cast<char>(0xC0 | (code >> 6));
        out += static_cast<char>(0x80 | (code & 0x3F));
    } else if (code < 0x10000) {
        out += static_cast<char>(0xE0 | (code >> 12));
        out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (code & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (code >> 18));
        out += static_cast<char>(0x80 | ((code >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (code & 0x3F));
    }
}

// XML end-of-line handling: CRLF and lone CR become LF.
std::string normalize_newlines(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\r') {
            out += '\n';
            if (i + 1 < text.size() && text[i + 1] == '\n') ++i;
        } else {
            out += text[i];
        }
    }
    return out;
}

class Parser {
public:
    explicit Parser(const std::string& text) : s_(text) {}

    std::unique_ptr<Element> document() {
        if (s_.compare(0, 3, "\xEF\xBB\xBF") == 0) p_ = 3;
        misc();
        if (p_ >= s_.size() || s_[p_] != '<') fail("no root element", p_);
        auto root = element();
        misc();
        if (p_ != s_.size()) fail("junk after the root element", p_);
        return root;
    }

private:
    const std::string& s_;
    std::size_t p_ = 0;

    bool at(const char* token) const { return s_.compare(p_, std::strlen(token), token) == 0; }

    void skip_space() {
        while (p_ < s_.size() && (s_[p_] == ' ' || s_[p_] == '\t' || s_[p_] == '\n')) ++p_;
    }

    void skip_past(const char* token) {
        const std::size_t end = s_.find(token, p_);
        if (end == std::string::npos) fail(std::string("missing ") + token, p_);
        p_ = end + std::strlen(token);
    }

    // Whitespace, comments, processing instructions and a doctype.
    void misc() {
        for (;;) {
            skip_space();
            if (at("<?")) skip_past("?>");
            else if (at("<!--")) skip_past("-->");
            else if (at("<!DOCTYPE")) skip_past(">");
            else return;
        }
    }

    std::string name() {
        const std::size_t start = p_;
        while (p_ < s_.size()) {
            const unsigned char c = static_cast<unsigned char>(s_[p_]);
            if (c == ' ' || c == '\t' || c == '\n' || c == '/' || c == '>' || c == '=' || c == '<' || c == '"' ||
                c == '\'')
                break;
            ++p_;
        }
        if (p_ == start) fail("expected a name", p_);
        return s_.substr(start, p_ - start);
    }

    void entity(std::string& out) {
        const std::size_t start = p_;
        const std::size_t end = s_.find(';', p_);
        if (end == std::string::npos || end - p_ > 12) fail("bad entity", p_);
        const std::string ref = s_.substr(p_ + 1, end - p_ - 1);
        p_ = end + 1;
        if (ref == "lt") out += '<';
        else if (ref == "gt") out += '>';
        else if (ref == "amp") out += '&';
        else if (ref == "quot") out += '"';
        else if (ref == "apos") out += '\'';
        else if (ref.size() > 1 && ref[0] == '#') {
            const bool hex = ref[1] == 'x';
            const std::string digits = ref.substr(hex ? 2 : 1);
            if (digits.empty() || digits.find_first_not_of(hex ? "0123456789abcdefABCDEF" : "0123456789") !=
                                      std::string::npos)
                fail("bad character reference", start);
            append_utf8(out, std::stoul(digits, nullptr, hex ? 16 : 10), start);
        } else {
            fail("undefined entity &" + ref + ";", start);
        }
    }

    std::unique_ptr<Element> element() {
        ++p_;  // '<'
        auto node = std::make_unique<Element>();
        node->tag = name();
        for (;;) {
            skip_space();
            if (p_ >= s_.size()) fail("unclosed tag", p_);
            if (at("/>")) {
                p_ += 2;
                return node;
            }
            if (s_[p_] == '>') {
                ++p_;
                break;
            }
            std::string key = name();
            skip_space();
            if (p_ >= s_.size() || s_[p_] != '=') fail("expected '='", p_);
            ++p_;
            skip_space();
            if (p_ >= s_.size() || (s_[p_] != '"' && s_[p_] != '\'')) fail("expected a quoted value", p_);
            const char quote = s_[p_++];
            std::string value;
            while (p_ < s_.size() && s_[p_] != quote) {
                if (s_[p_] == '&') entity(value);
                else if (s_[p_] == '<') fail("'<' in an attribute", p_);
                else {
                    // Attribute value normalization: whitespace characters become spaces.
                    const char c = s_[p_++];
                    value += (c == '\t' || c == '\n') ? ' ' : c;
                }
            }
            if (p_ >= s_.size()) fail("unclosed attribute", p_);
            ++p_;
            for (const auto& [existing, ignored] : node->attributes)
                if (existing == key) fail("duplicate attribute " + key, p_);
            node->attributes.emplace_back(std::move(key), std::move(value));
        }
        // Content: text (kept until the first child), children, comments, CDATA.
        bool text_open = true;
        for (;;) {
            if (p_ >= s_.size()) fail("unclosed element <" + node->tag + ">", p_);
            if (at("</")) {
                p_ += 2;
                if (name() != node->tag) fail("mismatched end tag for <" + node->tag + ">", p_);
                skip_space();
                if (p_ >= s_.size() || s_[p_] != '>') fail("bad end tag", p_);
                ++p_;
                return node;
            }
            if (at("<!--")) {
                skip_past("-->");
            } else if (at("<![CDATA[")) {
                p_ += 9;
                const std::size_t end = s_.find("]]>", p_);
                if (end == std::string::npos) fail("unclosed CDATA", p_);
                if (text_open) node->text += s_.substr(p_, end - p_);
                p_ = end + 3;
            } else if (at("<?")) {
                skip_past("?>");
            } else if (s_[p_] == '<') {
                node->children.push_back(element());
                text_open = false;
            } else if (s_[p_] == '&') {
                std::string decoded;
                entity(decoded);
                if (text_open) node->text += decoded;
            } else {
                if (text_open) node->text += s_[p_];
                ++p_;
            }
        }
    }
};

std::vector<std::string> split_path(const std::string& path) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t slash = path.find('/', start);
        parts.push_back(path.substr(start, slash == std::string::npos ? std::string::npos : slash - start));
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return parts;
}

void collect(const Element& node, const std::string& tag, std::vector<const Element*>& out) {
    if (node.tag == tag) out.push_back(&node);
    for (const auto& child : node.children) collect(*child, tag, out);
}

}  // namespace

std::string Element::get(const std::string& name, const std::string& fallback) const {
    for (const auto& [key, value] : attributes)
        if (key == name) return value;
    return fallback;
}

bool Element::has(const std::string& name) const {
    for (const auto& attribute : attributes)
        if (attribute.first == name) return true;
    return false;
}

std::vector<const Element*> Element::findall(const std::string& path) const {
    std::vector<const Element*> level{this};
    for (const std::string& part : split_path(path)) {
        std::vector<const Element*> next;
        for (const Element* node : level)
            for (const auto& child : node->children)
                if (child->tag == part) next.push_back(child.get());
        level = std::move(next);
    }
    return level;
}

const Element* Element::find(const std::string& path) const {
    const auto found = findall(path);
    return found.empty() ? nullptr : found.front();
}

std::optional<std::string> Element::findtext(const std::string& path) const {
    const Element* found = find(path);
    if (!found) return std::nullopt;
    return found->text;
}

std::vector<const Element*> Element::iter(const std::string& tag) const {
    std::vector<const Element*> out;
    collect(*this, tag, out);
    return out;
}

std::unique_ptr<Element> parse(const std::string& text) {
    const std::string normalized = normalize_newlines(text);
    return Parser(normalized).document();
}

std::unique_ptr<Element> parse_file(const fs::path& path) {
    if (!exact_file(path)) throw FileMissing("no such file: " + path.string());
    return parse(read_file(path));
}

}  // namespace promod::xml
