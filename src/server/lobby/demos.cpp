#include "demos.h"

#include "../native/common/shot_luck.h"
#include "auth.h"
#include "log.h"
#include "sys.h"
#include "web.h"

#include <algorithm>
#include <ctime>
#include <fstream>
#include <sstream>

namespace promod {

namespace {
constexpr const char* kSource = "promod.demos";
constexpr long long kMostBlocks = 100000;
constexpr double kSameAnswer = 2;         // seconds: signing costs a millisecond or two
constexpr std::size_t kMostTold = 512;    // blocks in one call
constexpr std::size_t kMostMarks = 600;   // a file's; two hours of them
constexpr int kMostFiles = 16;  // a captain's in one round: one for each time they came back
constexpr std::size_t kMostText = 48000;  // a demo's record holds 65,535 bytes, with this inside a JSON string

bool lower_hex(const json& value, std::size_t length) {
    if (!value.is_string()) return false;
    const std::string& text = value.get_ref<const std::string&>();
    return text.size() == length && text.find_first_not_of("0123456789abcdef") == std::string::npos;
}

std::string utc(const char* format) {
    const std::time_t now = std::time(nullptr);
    std::tm parts{};
#ifdef _WIN32
    gmtime_s(&parts, &now);
#else
    gmtime_r(&now, &parts);
#endif
    char text[32] = {};
    std::strftime(text, sizeof(text), format, &parts);
    return text;
}

// 2026-12-26_053647_1a2b3c4d.napdemo
bool ours(const std::string& name) {
    static const std::string shape = "dddd-dd-dd_dddddd_xxxxxxxx.napdemo";
    if (name.size() != shape.size()) return false;
    for (std::size_t i = 0; i < shape.size(); ++i) {
        const bool digit = name[i] >= '0' && name[i] <= '9', hex = digit || (name[i] >= 'a' && name[i] <= 'f');
        if (i < 26 && shape[i] == 'd' ? !digit : i < 26 && shape[i] == 'x' ? !hex : name[i] != shape[i]) return false;
    }
    return true;
}
}  // namespace

Demos::Demos(DemoSettings settings, const fs::path& state)
    : settings_(std::move(settings)), folder_(state / "demos"), order_(state / "demo.order") {}

void Demos::begin(const std::string& generation, json header) {
    if (over_) before_ = {{"battle", generation_}, {"commit", naval::luck::commitment(generation_, secret_)}, {"secret", secret_}};
    generation_ = generation;
    secret_ = token_hex(32);
    map_ = header.value("mapId", "");
    rules_ = settings_.rules;
    if (rules_.is_object()) {
        rules_["set"] = header.value("mode", "");
        rules_["items"] = header.value("itemScales", json::object());
    }
    started_ = -1;
    over_ = false;
    seals_.clear();
    own_told_ = Seal{};
    file_.clear();
    if (!settings_.record) return;
    try {
        clean();
        file_ = fs::absolute(folder_ / (utc("%Y-%m-%d_%H%M%S") + "_" + generation.substr(0, 8) + ".napdemo"));
        header["kind"] = "server";
        header["battle"] = generation;
        header["promod"] = kVersion;
        header["protocol"] = kProtocol;
        header["gameBuild"] = settings_.game_build;
        header["server"] = settings_.server;
        header["arenaPack"] = settings_.arena_sha;
        header["date"] = utc("%Y-%m-%dT%H:%M:%SZ");
        write_file_atomic(order_, generation + "\n" + file_.u8string() + "\n" +
                                      (settings_.arena.empty() ? "" : fs::absolute(settings_.arena).u8string()) + "\n" +
                                      header.dump() + "\n");
    } catch (const std::exception& error) {
        file_.clear();
        log_warning(std::string("the round is not recorded: ") + error.what(), kSource);
    }
}

void Demos::over() {
    if (over_ || generation_.empty()) return;
    over_ = true;
    for (auto& [captain, seal] : seals_) seal.answered = -1;  // the next answer has the secret
    log_info("the shots of battle " + generation_ + " can be checked: its secret was " + secret_, kSource);
}

std::string Demos::luck(const std::string& generation) const {
    return generation == generation_ && !generation.empty() ? naval::luck::round_key(generation, secret_) : "";
}

void Demos::started() { started_ = settings_.clock ? settings_.clock() : monotonic(); }

long long Demos::now() const {
    if (started_ < 0) return 0;
    return std::max(0LL, static_cast<long long>(((settings_.clock ? settings_.clock() : monotonic()) - started_) * 1000));
}

void Demos::clean() {
    struct File {
        fs::path path;
        std::uintmax_t bytes;
    };
    std::vector<File> files;
    std::uintmax_t bytes = 0;
    std::error_code error;
    for (fs::directory_iterator each(folder_, error), end; !error && each != end; each.increment(error)) {
        std::error_code unread;
        if (!each->is_regular_file(unread) || !ours(each->path().filename().u8string())) continue;
        const std::uintmax_t size = each->file_size(unread);
        files.push_back({each->path(), unread ? 0 : size});
        bytes += files.back().bytes;
    }
    std::sort(files.begin(), files.end(), [](const File& a, const File& b) { return a.path.filename() < b.path.filename(); });
    std::size_t left = files.size();
    for (const File& file : files) {
        const bool many = settings_.most > 0 && left >= static_cast<std::size_t>(settings_.most);
        const bool large = settings_.megabytes > 0 && bytes > static_cast<std::uintmax_t>(settings_.megabytes) * 1024 * 1024;
        if (!many && !large) break;
        fs::remove(file.path, error);
        if (error) continue;  // open somewhere: next time
        fs::path beside = file.path;
        beside += ".seals";
        fs::remove(beside, error);
        --left;
        bytes -= file.bytes;
    }
}

std::optional<Demos::Seal> Demos::own() const {
    if (file_.empty()) return std::nullopt;
    fs::path path = order_;
    path += ".seal";
    std::ifstream input(path, std::ios::binary);
    std::string generation;
    Seal seal;
    if (!(input >> generation >> seal.id >> seal.n >> seal.seal) || generation != generation_ ||
        !lower_hex(seal.id, 16) || !lower_hex(seal.seal, 64))
        return std::nullopt;
    return seal;
}

// What a client tells of its file, when it can be that at all.
std::optional<Demos::Told> Demos::read(const json& given) const {
    if (!given.is_object() || generation_.empty()) return std::nullopt;
    const auto field = [&](const char* key) { return given.contains(key) ? given.at(key) : json(); };
    const json id = field("id"), n = field("n"), seal = field("seal"), from = field("from"), blocks = field("blocks"), start = field("start");
    if (field("generation") != generation_ || !lower_hex(id, 16) || !lower_hex(seal, 64) || !n.is_number_integer() || !from.is_number_integer() ||
        !blocks.is_array() || blocks.size() > kMostTold)
        return std::nullopt;
    Told told;
    told.id = id.get<std::string>(), told.seal = seal.get<std::string>();
    told.n = n.get<long long>(), told.from = from.get<long long>();
    told.last = field("last") == true;
    if (told.n < 1 || told.n > kMostBlocks || told.from < 0 || told.from > told.n || static_cast<long long>(blocks.size()) != told.n - told.from)
        return std::nullopt;
    for (const json& block : blocks) {
        if (!lower_hex(block, 64)) return std::nullopt;
        told.blocks.push_back(block.get<std::string>());
    }
    if (told.from == 0) {
        if (!lower_hex(start, 64) || start.get<std::string>().substr(0, 16) != told.id) return std::nullopt;
        told.start = start.get<std::string>();
    }
    return told;
}

// Whether it goes on from what was told of that file before.
bool Demos::continues(const Told& told, const Seal& known) const {
    if (std::count(known.before.begin(), known.before.end(), told.id)) return false;  // closed, take()
    const bool other = known.id != told.id;
    if (other && over_) return false;
    std::string so_far = told.start;
    if (told.from > 0) {
        for (const Seal::Mark& mark : known.marks)
            if (!other && mark.n == told.from) so_far = mark.seal;
        if (so_far.empty()) return false;
    }
    long long at = told.from;
    bool met = other || at == known.n || told.n <= known.n;
    for (const std::string& block : told.blocks) {
        so_far = sha256_hex(so_far + block);
        met = met || (++at == known.n && so_far == known.seal);
    }
    return met && so_far == told.seal;
}

// Said once, a seal stands: only a later one of the same file takes its place,
// or a new file (the captain came back). The old one is closed then.
void Demos::take(Seal& latest, const Told& told, const std::string& name) {
    const bool other = latest.id != told.id;
    if (other ? latest.before.size() + 1 < kMostFiles || latest.id.empty() : !latest.last && told.n > latest.n && latest.marks.size() < kMostMarks) {
        if (other) {
            if (!latest.id.empty()) latest.before.push_back(latest.id), latest.since = latest.at;
            latest.marks.clear();
            latest.last = false;
            latest.name = name;  // the file says who, and stays theirs when they go on under another name
        }
        latest.id = told.id, latest.seal = told.seal, latest.n = told.n, latest.at = now();
        latest.answered = -1;
        latest.marks.push_back({latest.n, latest.at, latest.seal});
        if (!file_.empty()) {
            fs::path beside = file_;
            beside += ".seals";
            std::ofstream(beside, std::ios::binary | std::ios::app)
                << json{{"at", utc("%Y-%m-%dT%H:%M:%SZ")}, {"name", name}, {"id", latest.id}, {"n", latest.n}, {"seal", latest.seal}}.dump() << "\n";
        }
    }
    if (told.last && latest.id == told.id && latest.n == told.n && !latest.last) latest.last = true, latest.answered = -1;
}

// Everyone's seals, the caller's own first, with what else is signed.
json Demos::answer(const std::string& captain, Seal& latest, const json& ship) {
    const double clock = settings_.clock ? settings_.clock() : monotonic();
    if (latest.answered >= 0 && clock - latest.answered < kSameAnswer) return latest.answer;
    ordered_json list = ordered_json::array();
    const auto add = [&](const Seal& held) {
        list.push_back({{"name", held.name}, {"who", held.who}, {"id", held.id}, {"n", held.n}, {"seal", held.seal}, {"at", held.at}, {"file", held.before.size() + 1}});
        if (!held.before.empty()) list.back()["since"] = held.since;
        if (held.last) list.back()["last"] = true;
    };
    add(latest);
    ordered_json& marks = list[0]["marks"] = ordered_json::array();
    for (const Seal::Mark& mark : latest.marks) marks.push_back({mark.n, mark.at});
    if (const auto server = own()) {
        if (server->id != own_told_.id || server->n != own_told_.n) own_told_ = *server, own_told_.at = now();
        list.push_back({{"server", true}, {"id", server->id}, {"n", server->n}, {"seal", server->seal}, {"at", own_told_.at}});
    }
    std::size_t length = 1500 + 20 * latest.marks.size() + rules_.dump().size() + ship.dump().size();
    for (const auto& [another, held] : seals_) {
        if (another == captain) continue;
        // More of them than a demo's record holds: the rest go without.
        if ((length += 2 * held.name.size() + 220) > kMostText) break;
        add(held);
    }
    ordered_json said{{"battle", generation_}, {"server", settings_.server}, {"map", map_},
                      {"date", utc("%Y-%m-%dT%H:%M:%SZ")}, {"at", now()}, {"seals", list}};
    ordered_json& luck = said["luck"] = {{"commit", naval::luck::commitment(generation_, secret_)}};
    if (over_) luck["secret"] = secret_;
    if (before_.is_object()) said["luckBefore"] = before_;
    if (rules_.is_object()) said["rules"] = rules_;
    if (ship.is_object()) said["ship"] = ship;
    const std::string text = said.dump(-1, ' ', true);
    const std::string signature = settings_.key ? settings_.key->sign(kSigned + text) : "";
    latest.answered = clock;
    return latest.answer = {{"text", text}, {"signature", signature}, {"key", settings_.key ? settings_.key->modulus() : ""}};
}

json Demos::seal(const std::string& captain, const std::string& name, const json& given, const json& ship) {
    const auto told = read(given);
    if (!told) return nullptr;
    const auto kept = seals_.find(captain);
    if (!continues(*told, kept == seals_.end() ? Seal{} : kept->second)) return nullptr;
    Seal& latest = seals_[captain];
    if (!latest.who) latest.who = seals_.size();
    take(latest, *told, name);
    return answer(captain, latest, ship);
}

}  // namespace promod
