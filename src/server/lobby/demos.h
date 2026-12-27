// The server's side of demos (docs/hosts/Demos as evidence.md).
//
// [demos] record = on: the battle server records each round (native/
// battle_demo.h) into <state>/demos/; this keeps that folder within its
// limits. Always, whether it records or not: each player's client tells the
// lobby the seal of the demo it is making, and gets back everyone's latest,
// the server's own included, with the time each was told, signed with the
// server's key (demo_key.h). It writes that into its demo, and the one for its
// last seal, told as the battle is left, at the end of the file. A demo changed
// after the round no longer fits the seals the server signed, in it and in the
// other players' demos.
#pragma once

#include "common.h"
#include "demo_key.h"

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace promod {

struct DemoSettings {
    bool record = false;
    long long most = 100;         // battles kept; 0: no limit
    long long megabytes = 2048;   // 0: no limit
    std::string game_build, server;  // the header's
    json rules;                   // {"id", "label", "hash", "values"}: the ruleset, as the seals' answers name it
    fs::path arena;               // the pack the clients get, and its sha256
    std::string arena_sha;
    std::shared_ptr<const DemoKey> key;  // none: the seals go round unsigned
    std::function<double()> clock;       // seconds; none: monotonic() (tests set it)
};

class Demos {
public:
    Demos(DemoSettings settings, const fs::path& state);

    // The battle server's order for this round ("--demo-order"), with the
    // demo's header; forgets the last round's seals.
    void begin(const std::string& generation, json header);
    // The battle runs: the times in what is signed count from here. Once it is
    // over, a demo told of before may still get its last seal, but no new one is
    // taken.
    void started();
    // From then on the round's secret is shown too (luck(), below).
    void over();
    const fs::path& order() const { return order_; }
    bool recording() const { return settings_.record; }

    // A client's seal, {"generation", "id", "from", "n", "seal", "blocks", "start"}:
    // the file's seal after n blocks, with the hash of each block since "from",
    // which it told before (from 0: "start", the seal before any block). It is
    // taken only when it continues what was told of that file. "last": true with
    // the seal of the whole file, which closes it. What goes back is
    // {"text", "signature", "key"}: text is JSON, every seal of this round so
    // far, the caller's first and with the times of all it told ("marks", each
    // [n, ms of the battle]); the signature (RSA, SHA-256, base64) is of
    // kSigned + text. Null when the seal is not one of this round.
    // captain: the caller's account, which goes no further: the text says "who":
    // 1, 2, 3 in the order they came. ship: {"slot", "line"}, the caller's own as
    // the battle server got it (the roster's line), or null; signed with the
    // rest, as the rules are (tools/fair_play.py).
    json seal(const std::string& captain, const std::string& name, const json& given, const json& ship = nullptr);
    static constexpr const char* kSigned = "NAPromod demo seals 1\n";

    // The round's shot luck, for the roster: where each ball falls is drawn from
    // a secret begin() makes (native/common/shot_luck.h). What is signed has its
    // commitment from the first answer on, {"luck": {"commit"}}, and once the
    // round is over the secret itself: a player can see then that the server
    // settled each ball's luck before the shot. "luckBefore" is the last
    // round's, {"battle", "commit", "secret"}, for those who had left it early.
    // "": not this round.
    std::string luck(const std::string& generation) const;

    // What /promod/info says of the key; "" without one.
    std::string fingerprint() const { return settings_.key ? settings_.key->fingerprint() : ""; }

    // The oldest demos go until the folder is within its limits, with room
    // for one more. Only files named as this names them; never kept/.
    void clean();

private:
    struct Seal {
        std::string id, seal, name;
        long long n = 0, at = 0;     // at: ms of the battle, when it was told
        long long since = 0;         // and when the file before this one was, for the last time
        std::size_t who = 0;
        bool last = false;           // the file is whole
        double answered = -1;        // when, by the clock
        json answer;                 // and what
        struct Mark {
            long long n, at;
            std::string seal;
        };
        std::vector<Mark> marks;  // all that was told of this file
        std::vector<std::string> before;  // the captain's earlier files this round: they are closed
    };
    struct Told {  // a client's word, read
        std::string id, seal, start;
        long long n = 0, from = 0;
        std::vector<std::string> blocks;
        bool last = false;
    };
    std::optional<Told> read(const json& given) const;
    bool continues(const Told& told, const Seal& known) const;
    void take(Seal& latest, const Told& told, const std::string& name);
    json answer(const std::string& captain, Seal& latest, const json& ship);
    long long now() const;  // ms since the battle began
    std::optional<Seal> own() const;  // the battle server's, from the file it writes after each block

    DemoSettings settings_;
    fs::path folder_, order_;
    std::string generation_, map_;
    json rules_;  // this round's
    std::string secret_;  // its shot luck's: never told, logged or written down before over()
    json before_;         // the last round's, shown
    double started_ = -1;
    bool over_ = false;
    fs::path file_;  // this round's; empty: none
    std::map<std::string, Seal> seals_;  // captain -> latest
    Seal own_told_;                      // the battle server's, with the time it was first seen
};

}  // namespace promod
