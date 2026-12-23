#include "fittings.h"
#include "ruleset.h"

#include "numbers.h"

#include <algorithm>
#include <sstream>

namespace promod {

const char* const Fittings::kCannonModes[3] = {"default", "upper-carronades", "carronades"};

namespace {

const json kEmptyObject = json::object();

double caliber(const Template* item) { return py_float(get(item->raw, "Caliber", json(0))); }

// max(items, key=(Caliber, -id)): the largest calibre, then the lowest id.
const Template* largest(const std::vector<const Template*>& items) {
    const Template* best = nullptr;
    for (const Template* item : items)
        if (!best || caliber(item) > caliber(best) || (caliber(item) == caliber(best) && item->id < best->id)) best = item;
    return best;
}

bool is_int(const json& value) { return value.is_number_integer(); }

}  // namespace

Fittings::Fittings(std::shared_ptr<const Economy> economy_, const std::optional<fs::path>& modules) : economy(std::move(economy_)) {
    families = read_json(rule_file("gun_families.json")).at("families");
    for (const auto& [family, spec] : families.items())
        for (const json& id : spec.at("templateIds")) family_of[py_int(id)] = family;
    for (const json& id : families.at("carronade").at("templateIds")) carronades.insert(py_int(id));
    std::istringstream lines(read_file(modules ? *modules : game("extracted/items/modules.txt")));
    for (std::string line; std::getline(lines, line);) {
        if (!starts_with(line, "module ")) continue;
        std::istringstream fields(line);
        std::string word, id;
        fields >> word >> id;
        battle_modules.insert(parse_int(id, "modules.txt"));
    }
}

std::vector<Deck> Fittings::decks(const Template& ship) const {
    std::vector<Deck> out;
    long long slot = ship.first_deck_slot();
    struct Group {
        const char* count;
        const char* group;
        const char* label;
    };
    const Group groups[] = {{"Decks", "DECK_{}", "Convés {}"},
                            {"FrontDecks", "DECK_FRONT", "Caça de proa"},
                            {"BackDecks", "DECK_BACK", "Caça de popa"},
                            {"MortarDecks", "DECK_CENTRAL", "Morteiro"}};
    const auto format = [](std::string text, long long n) {
        const std::size_t at = text.find("{}");
        if (at != std::string::npos) text.replace(at, 2, std::to_string(n));
        return text;
    };
    for (const Group& g : groups) {
        const long long count = ship.field(g.count);
        for (long long index = 0; index < count; ++index) {
            const auto mount = ship.cannon_slot(slot);
            if (mount && mount->guns) {
                const std::string group = g.group;
                std::string name = format(group, index + 1);
                if (index && (group == "DECK_FRONT" || group == "DECK_BACK"))
                    name = "DECK_" + std::to_string(index + 1) + "_" + group.substr(5);
                out.push_back({slot, name, format(g.label, index + 1), mount->limits, mount->mortar});
            }
            ++slot;
        }
    }
    return out;
}

std::vector<const Template*> Fittings::cannons(const json& limits, bool mortar) const {
    std::vector<const Template*> out;
    for (const Template& item : economy->templates()) {
        if (item.template_class != "CannonTemplate" || economy->elite_cannon_aliases.count(item.id)) continue;
        const long long type = item.field("Type", -1);
        if (mortar ? type != 2 : (type != 0 && type != 1)) continue;
        if (!truthy(get(get(item.raw, "Template", kEmptyObject), "Template", json()))) continue;
        bool fits = true;
        for (int i = 1; i <= 3 && fits; ++i) {
            const std::string key = "Limitation" + std::to_string(i);
            const long long value = item.field((key + "_Value").c_str());
            if (!value) continue;
            const json& bounds = get_or(limits, key, kEmptyObject);
            fits = py_int(get(bounds, "Min", json(0))) <= value && value <= py_int(get(bounds, "Max", json(0)));
        }
        if (fits) out.push_back(&item);
    }
    return out;
}

std::vector<const Template*> Fittings::modules(const Template& ship, long long kind, long long index, Policy policy,
                                               bool cut) const {
    const std::string name = kind == 1 ? "modules" : "books";
    const bool any_size = policy && truthy(get(policy->rule.at(name), "anySize", json(false)));
    ++scans_;
    std::vector<const Template*> items = upgrade_choices(*economy, battle_modules, ship, kind, index, any_size);
    if (!policy) return items;
    if (cut) return policy->narrow(name, items);
    std::vector<const Template*> out;
    for (const Template* item : items)
        if (policy->allows(name, item->id)) out.push_back(item);
    return out;
}

std::vector<std::pair<std::string, long long>> Fittings::upgrade_counts(const Template& ship, Policy policy) const {
    std::pair<long long, long long> caps{kModuleSlots, kBookSlots};
    if (policy) {
        const auto limits = policy->caps();
        caps = {std::min(caps.first, limits.first), std::min(caps.second, limits.second)};
    }
    return promod::upgrade_counts(ship, caps);
}

std::string Fittings::slots_key(const Template& ship, Policy policy, bool cut) const {
    return std::to_string(ship.id) + (cut ? "\tcut\t" : "\tall\t") +
           (!policy ? std::string("-") : !policy->key.empty() ? policy->key : policy->name + "\t" + policy->rule.dump());
}

Fittings::SlotList Fittings::slots(const Template& ship, Policy policy, bool cut) const {
    const std::string key = slots_key(ship, policy, cut);
    {
        std::lock_guard<std::mutex> guard(slots_lock_);
        const auto cached = slots_.find(key);
        if (cached != slots_.end()) return cached->second;
    }
    auto out = std::make_shared<std::vector<Slot>>();
    long long index = 0;
    for (const Deck& deck : decks(ship)) out->push_back({"cannons", index++, deck.label, cannons(deck.limits, deck.mortar), deck.name});
    const auto counts = upgrade_counts(ship, policy);
    const char* labels[] = {"Módulo", "Livro"};
    const long long types[] = {1, 0};
    for (int k = 0; k < 2; ++k)
        for (long long i = 0; i < counts[static_cast<std::size_t>(k)].second; ++i)
            out->push_back({counts[static_cast<std::size_t>(k)].first, i, std::string(labels[k]) + " " + std::to_string(i + 1),
                            modules(ship, types[k], i, policy, cut), std::string()});
    std::lock_guard<std::mutex> guard(slots_lock_);
    if (slots_.size() > 4096) {  // bounded: hulls x classes x rules
        slots_.clear();
        described_.clear();
    }
    return slots_.emplace(key, std::move(out)).first->second;
}

json Fittings::default_value(const Template& ship, const std::vector<std::string>& families_, Policy policy) const {
    json value = {{"cannons", cannon_modes(ship, families_).at("default")}, {"modules", json::array()}, {"books", json::array()}};
    for (const auto& [kind, count] : upgrade_counts(ship, policy)) value[kind] = std::vector<long long>(static_cast<std::size_t>(count), 0);
    return value;
}

json Fittings::conform(const Template& ship, const json& input, Policy policy) const {
    // Only the three keys a fitting has: anything else a client saved would
    // make validate() refuse the fitting when the round is written.
    json value = json::object();
    if (input.is_object() && input.contains("cannons")) value["cannons"] = input.at("cannons");
    SlotList list;
    for (const auto& [kind, count] : upgrade_counts(ship, policy)) {
        const json& stored = get_or(input, kind, json::array());
        // Python's list(value or []): a number or true is not a list of slots.
        if (stored.is_number() || stored.is_boolean()) throw PromodError("invalid saved " + kind);
        json saved = json::array();
        if (stored.is_array())
            for (std::size_t i = 0; i < stored.size() && static_cast<long long>(saved.size()) < count; ++i) saved.push_back(stored[i]);
        while (static_cast<long long>(saved.size()) < count) saved.push_back(0);
        if (policy) {
            for (long long i = 0; i < count; ++i) {
                json& item = saved[static_cast<std::size_t>(i)];
                bool keep = is_int(item);
                if (keep && item.get<long long>()) {
                    // The slot's choices, as validate() checks them (cut).
                    if (!list) list = slots(ship, policy);
                    keep = false;
                    for (const Slot& slot : *list)
                        if (slot.kind == kind && slot.index == i)
                            for (const Template* choice : slot.choices) keep = keep || choice->id == item.get<long long>();
                }
                if (!keep) item = 0;
            }
        }
        for (json& item : saved)
            if (!is_int(item)) item = 0;
        value[kind] = std::move(saved);
    }
    return value;
}

json Fittings::cannon_modes(const Template& ship, const std::vector<std::string>& families_) const {
    const auto key = std::make_pair(ship.id, families_);
    auto cached = cannon_modes_.find(key);
    if (cached == cannon_modes_.end()) {
        std::vector<long long> standard, upper, full;
        for (const Deck& deck : decks(ship)) {
            const auto choices = cannons(deck.limits, deck.mortar);
            std::vector<const Template*> fitting;
            for (const std::string& family : families_) {
                for (const Template* item : choices) {
                    const auto found = family_of.find(item->id);
                    if (found != family_of.end() && found->second == family) fitting.push_back(item);
                }
                if (!fitting.empty()) break;
            }
            long long gun = 0;
            if (!fitting.empty()) {
                gun = largest(fitting)->id;
            } else if (!choices.empty()) {
                // max(key=(Type == 0, Caliber, -id))
                const Template* best = nullptr;
                for (const Template* item : choices) {
                    if (!best) { best = item; continue; }
                    const bool a = item->field("Type", -1) == 0, b = best->field("Type", -1) == 0;
                    if (a != b ? a > b : caliber(item) != caliber(best) ? caliber(item) > caliber(best) : item->id < best->id)
                        best = item;
                }
                gun = best->id;
            }
            std::vector<const Template*> short_guns;
            for (const Template* item : choices)
                if (carronades.count(item->id)) short_guns.push_back(item);
            const long long carronade = short_guns.empty() ? gun : largest(short_guns)->id;
            standard.push_back(gun);
            upper.push_back(deck.name == "DECK_1" ? carronade : gun);
            full.push_back(carronade);
        }
        cached = cannon_modes_.emplace(key, json{{kCannonModes[0], standard}, {kCannonModes[1], upper}, {kCannonModes[2], full}}).first;
    }
    return cached->second;
}

json Fittings::cannon_mode(const Template& ship, const json& cannons_, const std::vector<std::string>& families_) const {
    const json modes = cannon_modes(ship, families_);
    for (const char* mode : kCannonModes)
        if (modes.at(mode) == cannons_) return mode;
    return nullptr;
}

const json& Fittings::validate(const Template& ship, const json& value, Policy policy) const {
    if (!value.is_object() || value.size() != 3 || !value.contains("cannons") || !value.contains("modules") ||
        !value.contains("books"))
        throw PromodError("invalid ship fittings");
    std::map<std::string, long long> expected{{"cannons", 0}, {"modules", 0}, {"books", 0}};
    const SlotList list = slots(ship, policy);
    for (const Slot& slot : *list) {
        ++expected[slot.kind];
        const json& entries = value.at(slot.kind);
        if (!entries.is_array() || slot.index >= static_cast<long long>(entries.size()))
            throw PromodError("wrong number of fitting slots");
        const json& item = entries[static_cast<std::size_t>(slot.index)];
        if (policy && slot.kind != "cannons" && is_int(item) && item.get<long long>()) {
            const std::string reason = policy->rejection(slot.kind, item.get<long long>());
            if (!reason.empty()) {
                const long long id = item.get<long long>();
                throw PromodError((economy->has(id) ? economy->at(id).name : std::to_string(id)) + ": " + reason);
            }
        }
        bool ok = is_int(item);
        if (ok && item.get<long long>()) {
            ok = false;
            for (const Template* choice : slot.choices) ok = ok || choice->id == item.get<long long>();
        }
        if (!ok) throw PromodError("equipment is incompatible with this slot", client_text("equipment_incompatible"));
    }
    for (const auto& [kind, count] : expected)
        if (!value.at(kind).is_array() || static_cast<long long>(value.at(kind).size()) != count)
            throw PromodError("wrong number of fitting slots");
    for (const char* kind : {"modules", "books"}) {
        std::vector<long long> ids;
        for (const json& id : value.at(kind)) ids.push_back(id.get<long long>());
        if (const auto conflict = upgrade_conflict(*economy, kind, ids)) throw PromodError(*conflict);
    }
    return value;
}

long long Fittings::deck_place(const Template& ship, const Deck& deck) {
    if (deck.name == "DECK_FRONT") return 4;
    if (deck.name == "DECK_BACK") return 5;
    if (deck.name == "DECK_CENTRAL") return 7;
    // ShipHelpers.GetDeckItems reverses the regular batteries.
    return py_int(ship.raw.at("Decks")) - parse_int(deck.name.substr(5), "deck");
}

json Fittings::Described::whole() const {
    json out = value;
    out["slots"] = slots->value;
    return out;
}

Fittings::Described Fittings::describe(const Template& ship, const json& value, const std::vector<std::string>& families_,
                                       Policy policy) const {
    validate(ship, value, policy);
    const std::string key = slots_key(ship, policy, true);
    std::shared_ptr<const ReplyPart> slot_list;
    {
        std::lock_guard<std::mutex> guard(slots_lock_);
        const auto cached = described_.find(key);
        if (cached != described_.end()) slot_list = cached->second;
    }
    if (!slot_list) {
        const auto deck_list = decks(ship);
        const auto native_slot = [&](const std::string& kind, long long index) -> long long {
            return kind == "cannons" ? deck_place(ship, deck_list[static_cast<std::size_t>(index)]) : index;
        };
        json made = json::array();
        const SlotList list = slots(ship, policy);
        for (const Slot& slot : *list) {
            std::vector<const Template*> sorted = slot.choices;
            std::stable_sort(sorted.begin(), sorted.end(), [](const Template* a, const Template* b) { return a->name < b->name; });
            json choices = json::array();
            for (const Template* item : sorted) choices.push_back({{"id", item->id}, {"name", item->name}});
            json entry = {{"kind", slot.kind}, {"index", slot.index}, {"label", slot.label},
                          {"nativeSlot", native_slot(slot.kind, slot.index)}, {"choices", choices}};
            if (!slot.deck.empty()) entry["deck"] = slot.deck;  // the client names the slot from it
            made.push_back(entry);
        }
        auto part = std::make_shared<const ReplyPart>(std::move(made));
        std::lock_guard<std::mutex> guard(slots_lock_);
        slot_list = described_.emplace(key, std::move(part)).first->second;
    }
    const json family = families_.empty() ? json(nullptr) : json(families_[0]);
    return {json{{"templateId", ship.id},
                 {"values", value},
                 {"cannonModes", cannon_modes(ship, families_)},
                 {"cannonMode", cannon_mode(ship, value.at("cannons"), families_)},
                 {"gunFamily", family},
                 {"gunFamilyLabel", family.is_null() ? json(nullptr) : families.at(families_[0]).at("label")},
                 {"shipClass", policy ? json(policy->name) : json(nullptr)},
                 {"slots", nullptr}},
            std::move(slot_list)};
}

Fittings::Battle Fittings::battle(const Template& ship, const json& value, Policy policy) const {
    validate(ship, value, policy);
    Battle out;
    const auto deck_list = decks(ship);
    const json& guns = value.at("cannons");
    for (std::size_t i = 0; i < deck_list.size() && i < guns.size(); ++i) {
        const long long id = guns[i].get<long long>();
        out.cannons.emplace_back(deck_list[i].name,
                                 id ? economy->at(id).raw.at("Template").at("Template").get<std::string>() : std::string());
    }
    for (const char* kind : {"modules", "books"})
        for (const json& id : value.at(kind))
            if (id.get<long long>()) out.modules.push_back(id.get<long long>());
    return out;
}

}  // namespace promod
