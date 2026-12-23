// Promod fittings validated against the client's own item design (fittings.py).
#pragma once

#include "rules.h"

#include <atomic>
#include <mutex>

namespace promod {

struct Deck {
    long long slot;
    std::string name;   // DECK_1, DECK_FRONT, DECK_2_FRONT, DECK_CENTRAL...
    std::string label;  // shown in the panel
    json limits;
    bool mortar;
};

struct Slot {
    std::string kind;  // cannons, modules, books
    long long index;
    std::string label;  // Portuguese, for older clients; newer ones name it from kind, index and deck
    std::vector<const Template*> choices;
    std::string deck;  // a cannon slot's Deck::name, empty for the others
};

class Fittings {
public:
    static constexpr long long kModuleSlots = 3;
    static constexpr long long kBookSlots = 5;
    static const char* const kCannonModes[3];  // default, upper-carronades, carronades

    explicit Fittings(std::shared_ptr<const Economy> economy, const std::optional<fs::path>& modules = std::nullopt);

    std::shared_ptr<const Economy> economy;
    json families;                                // gun_families.json "families"
    std::map<long long, std::string> family_of;   // gun id -> family
    std::set<long long> carronades;
    std::set<long long> battle_modules;           // "module" rows of modules.txt

    using Policy = const ClassPolicy*;
    // A hull's slots under a class rule, shared with the cache: hold the
    // pointer while you read them (the cache may let go of its copy).
    using SlotList = std::shared_ptr<const std::vector<Slot>>;
    std::vector<Deck> decks(const Template& ship) const;
    static long long deck_place(const Template& ship, const Deck& deck);  // its tile in the port's gun panel: 0 the lowest deck, 4 bow, 5 stern, 7 mortar
    std::vector<const Template*> cannons(const json& limits, bool mortar) const;
    std::vector<const Template*> modules(const Template& ship, long long kind, long long index, Policy policy = nullptr,
                                         bool cut = true) const;
    SlotList slots(const Template& ship, Policy policy = nullptr, bool cut = true) const;
    std::vector<std::pair<std::string, long long>> upgrade_counts(const Template& ship, Policy policy = nullptr) const;
    json default_value(const Template& ship, const std::vector<std::string>& families = {}, Policy policy = nullptr) const;
    json conform(const Template& ship, const json& value, Policy policy = nullptr) const;
    json cannon_modes(const Template& ship, const std::vector<std::string>& families = {}) const;
    json cannon_mode(const Template& ship, const json& cannons, const std::vector<std::string>& families = {}) const;
    const json& validate(const Template& ship, const json& value, Policy policy = nullptr) const;
    // The ship's fitting as the equipment panel shows it. Its "slots" is
    // null here: the slot list (choices sorted by name) is the same for
    // every reply on that hull and class rule and comes as one part, made
    // and serialized once.
    struct Described {
        json value;
        std::shared_ptr<const ReplyPart> slots;
        json whole() const;  // value with the slot list in it (a copy of it)
    };
    Described describe(const Template& ship, const json& value, const std::vector<std::string>& families = {},
                       Policy policy = nullptr) const;
    struct Battle {
        std::vector<long long> modules;
        std::vector<std::pair<std::string, std::string>> cannons;  // deck, gun design ('' empty)
    };
    Battle battle(const Template& ship, const json& value, Policy policy = nullptr) const;
    // How many times a slot's choices were looked for in the whole item list (tests).
    std::size_t scans() const { return scans_; }

private:
    std::string slots_key(const Template& ship, Policy policy, bool cut) const;
    mutable std::map<std::pair<long long, std::vector<std::string>>, json> cannon_modes_;
    // slots() per hull, class rule and cut: the choices scan the whole item
    // list, and a lobby asks for the same few hulls again and again.
    mutable std::mutex slots_lock_;
    mutable std::map<std::string, SlotList> slots_;
    // describe()'s slot list (choices sorted by name) per hull and class rule.
    mutable std::map<std::string, std::shared_ptr<const ReplyPart>> described_;
    mutable std::atomic<std::size_t> scans_{0};
};

}  // namespace promod
