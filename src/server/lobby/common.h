// Shared helpers of the C++ lobby (promod-server).
#pragma once

#include "json.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace promod {

namespace fs = std::filesystem;
using json = nlohmann::json;
using ordered_json = nlohmann::ordered_json;  // keeps a request body's key order

// One piece of a reply as both a value and its bytes (json's
// dump(-1, ' ', true), as the web layer sends it), made once and then only
// read: a reply holds it by pointer, also once the lock is let go
// (defined in service.cpp, which counts each serialization).
struct ReplyPart {
    json value;
    std::string text;
    explicit ReplyPart(json value_);
};

// A text the client shows in the player's language: "server." + id in its
// lang files (src/client/loader/lang/), with {0}, {1}… from args. Sent as
// errorId/errorArgs (or reasonId/reasonArgs) beside the English, which an
// older client, or one without that id, shows instead. The client's tests
// check that each client_text id here has its text.
struct ClientText {
    std::string id;
    std::vector<std::string> args;
};

inline ClientText client_text(std::string id, std::vector<std::string> args = {}) {
    return ClientText{std::move(id), std::move(args)};
}

// A refusal or bad input: the message goes to the player, the host or the log;
// one a player can meet carries its client text.
struct PromodError : std::runtime_error {
    using std::runtime_error::runtime_error;
    PromodError(const std::string& message, ClientText text) : std::runtime_error(message), text(std::move(text)) {}
    ClientText text;
};

std::string read_file(const fs::path& path);
json read_json(const fs::path& path);
// Writes path through a temporary file in the same folder, then replaces it,
// so a reader sees the old file or the new one, never half of one.
void write_file_atomic(const fs::path& path, const std::string& data);
// The same, for a secret: readable by its owner only (on Windows as the folder is).
void write_file_private(const fs::path& path, const std::string& data);
// Moves temporary over path in one step, on Windows too. Throws PromodError.
void replace_file(const fs::path& temporary, const fs::path& path);

std::string trim(const std::string& text);
std::string lower(std::string text);
// Python's str.casefold() (unicode.cpp).
std::string casefold(const std::string& text);
bool starts_with(const std::string& text, const std::string& prefix);
// Python's str.split() after replacing commas by spaces: the cfg's lists.
std::vector<std::string> split_list(const std::string& text);
// Python's int() / float() on a cfg value (surrounding blanks allowed);
// throws PromodError naming key on anything else.
long long parse_int(const std::string& text, const std::string& key);
double parse_double(const std::string& text, const std::string& key);
// Python's len() of a str: code points of UTF-8 text.
std::size_t utf8_length(const std::string& text);
// The first n code points of UTF-8 text.
std::string utf8_prefix(const std::string& text, std::size_t n);

// Python's int(), float() and bool() on a JSON value: the game data mixes
// numbers, numeric strings and booleans. Throws PromodError where Python
// raises (null, an object, a non-numeric string).
long long py_int(const json& value);
double py_float(const json& value);
bool truthy(const json& value);
// object.get(key, fallback) for a JSON object (fallback when not an object).
const json& get(const json& object, std::string_view key, const json& fallback);
// get(...) or fallback, Python's "object.get(key) or fallback".
const json& get_or(const json& object, std::string_view key, const json& fallback);
// With a temporary fallback both return a copy, so a reference to the result
// cannot outlive the fallback.
json get(const json& object, std::string_view key, json&& fallback);
json get_or(const json& object, std::string_view key, json&& fallback);

// A regular file whose name matches exactly, case included, on every OS:
// a Windows host offers the same hulls as a Linux one (some presets name
// design files in another case, which only Windows would find).
bool exact_file(const fs::path& path);

// The game data folder (paths.py): server/gamedata/ unless PROMOD_GAMEDATA
// or server.cfg names another one.
void set_game_dir(const fs::path& path);
fs::path game_dir();
fs::path game(const std::string& name);

// The server folder: the one holding data/ (rules, map catalogue). The
// binary sits in it in a release, deeper in a developer build.
fs::path server_root();
fs::path data_dir();

}  // namespace promod
