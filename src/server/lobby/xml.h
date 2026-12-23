// The small part of XML the game's design files use (DesignModel/*.xml):
// elements, attributes, text, the five named entities and numeric character
// references; comments, CDATA, <?...?> and <!DOCTYPE> are read and skipped.
// The accessors mirror xml.etree.ElementTree's, which the Python tools use.
#pragma once

#include "common.h"

#include <memory>
#include <utility>

namespace promod::xml {

struct Element {
    std::string tag;
    std::vector<std::pair<std::string, std::string>> attributes;
    std::string text;  // ElementTree's .text: the text before the first child
    std::vector<std::unique_ptr<Element>> children;

    // attrib.get(name, fallback)
    std::string get(const std::string& name, const std::string& fallback = "") const;
    bool has(const std::string& name) const;
    // find(path): the first match of a "a/b/c" child path.
    const Element* find(const std::string& path) const;
    // findall(path)
    std::vector<const Element*> findall(const std::string& path) const;
    // findtext(path): the match's text ("" when it has none); nullopt when no match.
    std::optional<std::string> findtext(const std::string& path) const;
    // iter(tag): this element and every descendant with that tag, in document order.
    std::vector<const Element*> iter(const std::string& tag) const;
};

// Throws PromodError on malformed XML.
std::unique_ptr<Element> parse(const std::string& text);
// Throws FileMissing when the file is absent, PromodError when malformed.
struct FileMissing : PromodError {
    using PromodError::PromodError;
};
std::unique_ptr<Element> parse_file(const fs::path& path);

}  // namespace promod::xml
