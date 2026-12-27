// The battle server as a judge of recorded battles, for tools/fair_play.py:
// --describe-ships says what a roster's ships may do under the rules it is
// started with, --check-shots where in their spread recorded balls left. Both
// ask the battle's own code and work nothing out by themselves, so a change to
// the battle is a change to them.
//
// A part of local_battle.cpp, which includes it once the battle is defined; it
// stands in a file of its own only to be read by itself.

// JSON as it is written, the commas kept count of.
class JsonWriter {
public:
    explicit JsonWriter(std::ostream& out) : out_(out) {}
    JsonWriter& open(char bracket) { return put(bracket), first_ = true, *this; }
    JsonWriter& close(char bracket) { return out_ << bracket, first_ = false, *this; }
    template <typename Key>
    JsonWriter& key(const Key& name) {
        next();
        out_ << '"' << name << "\": ";
        first_ = true;  // its value takes no comma
        return *this;
    }
    // Names of the game's own data, which hold nothing to escape.
    JsonWriter& text(const std::string& value) { return next(), out_ << '"' << value << '"', *this; }
    template <typename Number>
    JsonWriter& number(Number value) { return next(), out_ << value, *this; }
    JsonWriter& none() { return next(), out_ << "null", *this; }
    template <typename Numbers>
    JsonWriter& numbers(const Numbers& values) {
        open('[');
        for (const auto& value : values) number(value);
        return close(']');
    }
    JsonWriter& vector(const Vec3& value) { return numbers(std::array<float, 3>{value.x, value.y, value.z}); }

private:
    void put(char c) { next(), out_ << c; }
    void next() {
        if (!first_) out_ << ", ";
        first_ = false;
    }
    std::ostream& out_;
    bool first_ = true;
};

// What both need: the game's tables and the roster's ships, as a battle loads them.
struct JudgedShips {
    naval::CombatTables tables;
    naval::AttributeMap globals;
    std::vector<BattleShip> ships;

    bool load(const Config& config) {
        std::vector<RosterEntry> roster;
        std::string error;
        if (naval::load_combat_tables(config.combat_data, tables, error) && naval::load_global_variables(config.database, globals, error) &&
            read_roster(config.roster, roster, error, true, config.promod) && build_battle_ships(config, tables, globals, roster, ships, error)) {
            std::cout << std::setprecision(9);
            return true;
        }
        std::cerr << "Cannot judge the ships: " << error << "\n";
        return false;
    }
};

// The most a ship's sails give, the yards set best, as a share of its top speed:
// by sail level (25, 50, 75 and 100 %) and by the wind, every 10 degrees of
// ship_wind_angle.
using Drives = std::array<std::array<float, 36>, 4>;

Drives best_drives(const Config& config, const BattleShip& ship, const naval::NostalgiaSailingTuning& tuning, const naval::SailForceBonuses& bonuses) {
    Drives drives{};
    for (std::size_t level = 0; level < drives.size(); ++level) {
        const float percent = 25.0f * static_cast<float>(level + 1);
        if (!config.nostalgia_sailing) {
            drives[level].fill(percent / 100.0f);
            continue;
        }
        for (std::size_t point = 0; point < drives[level].size(); ++point) {
            const float wind = 10.0f * static_cast<float>(point);
            float& most = drives[level][point];
            naval::YardState yards = auto_trimmed_yards(ship.model, wind);
            const float own = naval::nostalgia_sail_forces(ship.model, wind, yards, 100.0f, false, nullptr, bonuses).forward;
            const auto take = [&] {
                const float forward = naval::nostalgia_sail_forces(ship.model, wind, yards, percent, false, nullptr, bonuses).forward;
                const float boost = std::fabs(own) > 1e-5f ? evaluate_curve_or(tuning.sails_area_to_speed_curve, forward / own, 0.0f) : 0.0f;
                most = std::max(most, forward * (1.0f + boost));
            };
            take();
            yards.front_manual = yards.rear_manual = true;
            for (int front = -90; front <= 90; front += 15) {
                for (int rear = -90; rear <= 90; rear += 15) {
                    yards.front = static_cast<float>(front);
                    yards.rear = static_cast<float>(rear);
                    take();
                }
            }
        }
    }
    return drives;
}

// One kind of shot from one deck's guns; penetration and what is left of its
// damage ("fade") by range, every 50 m.
void describe_shot(JsonWriter& json, const naval::CombatTables& tables, const BattleShip& ship, std::size_t deck, const naval::ModuleSlot& module,
                   const naval::ProjectileType& shot) {
    const CannonProfile profile = deck_cannon_profile(ship, deck, &shot);
    json.open('{');
    json.key("reload").number(profile.reload_seconds);
    json.key("damage").number(profile.basic_damage * shot.damage);
    json.key("hole").number(shot.sail_visual);
    json.key("speed").number(profile.speed);
    json.key("boost").number(profile.forward_speed_boost);
    json.key("fly").number(profile.forward_fly_time);
    json.key("gravity").number(profile.gravity_multiplier);
    naval::Shot at;
    at.cannon = &module;
    at.cannon_ship = &ship.loadout;
    at.cannon_modifiers = &ship.modifiers;
    at.projectile = &shot;
    std::array<float, 31> penetration, fade;
    for (std::size_t i = 0; i < fade.size(); ++i) {
        at.distance_m = 50.0f * static_cast<float>(i);
        fade[i] = evaluate_curve_or(shot.degradation, at.distance_m, 1.0f);
        penetration[i] = naval::shot_penetration(tables, at) * fade[i];
    }
    json.key("penetration").numbers(penetration);
    json.key("fade").numbers(fade);
    json.close('}');
}

void describe_deck(JsonWriter& json, const naval::CombatTables& tables, const BattleShip& ship, std::size_t deck, const naval::ModuleSlot& module) {
    const auto value = [&](const char* name, float fallback) {
        return naval::slot_attribute_or(ship.loadout, ship.modifiers, module.slot_id, name, fallback);
    };
    json.open('{');
    json.key("deck").number(deck);
    json.key("side").number(static_cast<int>(ship.model.decks[deck].side));
    json.key("slot").number(module.slot_id);
    json.key("gun").text(module.template_name);
    json.key("guns").open('[');
    for (const auto& cannon : ship.model.decks[deck].cannons) json.number(cannon.side_index);
    json.close(']');
    json.key("balls").number(std::max(1, module.cannon_bullets_per_shot));
    json.key("structure").number(value("CANNON_STRUCTURE_DAMAGE_MODIFIER", 1.0f));
    json.key("armor").number(value("CANNON_ARMOR_DAMAGE_MODIFIER", 1.0f));
    json.key("mast").number(value("CANNON_MAST_DAMAGE_MODIFIER", 1.0f));
    json.key("sail").number(value("CANNON_SAILS_DAMAGE_MODIFIER", 1.0f));
    json.key("spread").number(value("CANNON_DISPERSION_PER100M", 0.0f));
    // The share of its damage a ball that goes through does, by the class of the
    // armour, as in naval::resolve_hit.
    json.key("colors").open('[');
    const auto& colors = tables.settings.damage_from_color;
    for (int row = 0; !colors.empty() && row < std::max(tables.settings.height, 1); ++row) {
        const int index = row * tables.settings.width + static_cast<int>(value("CANNON_CLASS", 1.0f)) - 1;
        json.number(colors[static_cast<std::size_t>(std::clamp(index, 0, static_cast<int>(colors.size()) - 1))]);
    }
    json.close(']');
    json.key("shots").open('{');
    for (const int bullet : module.bullet_types) {
        if (bullet < 0 || static_cast<std::size_t>(bullet) >= tables.projectiles.size()) continue;
        json.key(bullet);
        describe_shot(json, tables, ship, deck, module, tables.projectiles[static_cast<std::size_t>(bullet)]);
    }
    json.close('}');
    json.close('}');
}

void describe_ship(JsonWriter& json, const naval::CombatTables& tables, const BattleShip& ship, const Drives& drives, float top_speed) {
    json.open('{');
    json.key("scene").number(ship.scene_id);
    json.key("preset").text(ship.loadout.preset_name);
    json.key("template").text(ship.loadout.ship_template);
    json.key("speeds").open('[');
    for (const auto& level : drives) {
        for (const float share : level) json.number(top_speed * share);
    }
    json.close(']');
    json.key("slots").open('{');
    for (const naval::ModuleSlot& module : ship.loadout.modules) {
        if (module.base_hp <= 0.0f) continue;
        json.key(module.slot_id).open('[').text(module.slot_name).number(module.base_hp);
        json.number(module.plain_base_hp > 0.0f ? module.plain_base_hp : module.base_hp).close(']');
    }
    json.close('}');
    json.key("takes").open('{');  // what each side makes of a ball's damage
    for (const naval::ModuleSlot& module : ship.loadout.modules) {
        if (module.slot_name.rfind("ARMOR_", 0) != 0) continue;
        float takes = 1.0f;
        if (module.attributes) {
            const auto found = module.attributes->find("DAMAGE_MULTIPLIER");
            if (found != module.attributes->end() && !found->second.is_curve) takes = found->second.value;
        }
        json.key(module.slot_id).number(takes);
    }
    json.close('}');
    json.key("decks").open('[');
    for (std::size_t deck = 0; deck < ship.model.decks.size(); ++deck) {
        if (const naval::ModuleSlot* module = armed_deck_module(ship, ship.model.decks[deck])) describe_deck(json, tables, ship, deck, *module);
    }
    json.close(']');
    json.close('}');
}

// --describe-ships: one JSON object a line for each of the roster's ships.
int describe_ships(const Config& config) {
    JudgedShips judged;
    if (!judged.load(config)) return 1;
    const naval::NostalgiaSailingTuning tuning =
        nostalgia_sailing_tuning(config.nostalgia_sailing && config.nostalgia ? config.nostalgia->globals : judged.globals);
    naval::ShipStats stats;
    std::map<std::tuple<std::string, float, float, float>, Drives> known;  // a sweep is slow
    for (const BattleShip& ship : judged.ships) {
        effective_motion(ship, stats);
        const naval::SailForceBonuses bonuses = sail_force_bonuses(ship);
        const auto rig = std::make_tuple(ship.loadout.preset_name, bonuses.main, bonuses.spanker, bonuses.jib);
        auto drives = known.find(rig);
        if (drives == known.end()) drives = known.emplace(rig, best_drives(config, ship, tuning, bonuses)).first;
        JsonWriter json(std::cout);
        describe_ship(json, judged.tables, ship, drives->second, stats.max_speed_mps);
        std::cout << "\n";
    }
    return std::cout ? 0 : 1;
}

// A ball as a demo has it: its FIRE_BULLET, how long it flew (0: not known) and
// where its ship was around the time it left.
struct RecordedBall {
    static constexpr std::size_t kContextBytes = 53;
    std::size_t deck = 0, cannon = 0;
    Vec3 muzzle, velocity;
    float age = 0.0f;
    std::vector<naval::ShipMotion> places;

    bool read(std::istringstream& fields, const BattleShip& ship) {
        std::string hex;
        fields >> hex >> age;
        for (naval::ShipMotion at; fields >> at.x >> at.y >> at.z >> at.pitch_deg >> at.heading_deg >> at.roll_deg >> at.speed_mps;) places.push_back(at);
        const std::vector<unsigned char> context = from_hex(hex);
        if (places.empty() || !fields.eof() || context.size() != kContextBytes) return false;
        deck = context[4];
        cannon = context[5];
        muzzle = {read_f32(context.data() + 6), read_f32(context.data() + 10), read_f32(context.data() + 14)};
        velocity = {read_f32(context.data() + 18), read_f32(context.data() + 22), read_f32(context.data() + 26)};
        return deck < ship.model.decks.size() && cannon < ship.model.decks[deck].cannons.size() &&
            armed_deck_module(ship, ship.model.decks[deck]) != nullptr;
    }

    static std::vector<unsigned char> from_hex(const std::string& hex) {
        std::vector<unsigned char> out;
        for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
            out.push_back(static_cast<unsigned char>(std::strtoul(hex.substr(i, 2).c_str(), nullptr, 16)));
        }
        return out;
    }
};

// Where on its way the ship was when the ball left: messages overtake one another
// and some are lost, so the place, between two it is known to have been at, that
// brings the gun's mouth nearest to where the ball began. `apart`: how near.
naval::ShipMotion place_at_shot(const RecordedBall& ball, Vec3 gun, float& apart) {
    naval::ShipMotion found = ball.places.front();
    apart = std::numeric_limits<float>::max();
    for (std::size_t i = 0; i < ball.places.size(); ++i) {
        const naval::ShipMotion &from = ball.places[i], &to = ball.places[std::min(i + 1, ball.places.size() - 1)];
        const Vec3 here = ship_point_to_world(from, gun);
        const Vec3 way = ship_point_to_world(to, gun) - here;
        const float share = std::clamp(dot(ball.muzzle - here, way) / std::max(dot(way, way), 1e-6f), 0.0f, 1.0f);
        const auto between = [&](float a, float b) { return a + (b - a) * share; };
        const auto turned = [&](float a, float b) { return a + std::remainder(b - a, 360.0f) * share; };
        naval::ShipMotion place = from;
        place.x = between(from.x, to.x);
        place.y = between(from.y, to.y);
        place.z = between(from.z, to.z);
        place.pitch_deg = turned(from.pitch_deg, to.pitch_deg);
        place.heading_deg = turned(from.heading_deg, to.heading_deg);
        place.roll_deg = turned(from.roll_deg, to.roll_deg);
        place.speed_mps = between(from.speed_mps, to.speed_mps);
        const Vec3 off = ship_point_to_world(place, gun) - ball.muzzle;
        if (const float distance = std::sqrt(dot(off, off)); distance < apart) {
            apart = distance;
            found = place;
        }
    }
    return found;
}

// The last of the battle's steps a ball flew before `ball.age`: it struck something in it.
std::pair<Vec3, Vec3> last_step(const RecordedBall& ball, const CannonProfile& profile) {
    BattleProjectile shell;
    shell.position = ball.muzzle;
    shell.speed = ball.velocity;
    shell.forward_fly_time = profile.forward_fly_time;
    shell.forward_speed_boost = profile.forward_speed_boost;
    shell.gravity_multiplier = profile.gravity_multiplier;
    const float step = std::chrono::duration<float>(kSimulationStep).count();
    Vec3 from = ball.muzzle;
    for (float left = ball.age; left > 1e-3f; left -= step) {
        from = shell.position;
        advance_shell(shell, std::min(left, step));
    }
    return {from, shell.position};
}

void check_ball(JsonWriter& json, const BattleShip& ship, const RecordedBall& ball, const PlannedBullet& plan) {
    const auto& locator = ship.model.decks[ball.deck].cannons[ball.cannon];
    float apart = 0.0f;
    const naval::ShipMotion at = place_at_shot(ball, {locator.x, locator.y, locator.z}, apart);
    const Vec3 own = ball.velocity - side_direction(at.heading_deg, 0, 0.0f) * at.speed_mps;  // less the ship's
    const CannonProfile profile = deck_cannon_profile(ship, ball.deck);
    const float highest = gun_max_elevation(ship, ball.deck);
    const Vec3 way = normalized_xz(own);
    // How far it was meant to go: the range whose shot rises as this one does.
    const auto rise = [&](float range) { return calculate_ballistic_velocity(way, range, ball.muzzle.y, at.y, profile, highest).y; };
    float near = 1.0f, far = kMaxZoneDistance;
    for (int i = 0; i < 40; ++i) {
        const float middle = (near + far) * 0.5f;
        (rise(middle) < own.y ? near : far) = middle;
    }
    // Up close, within its first straight flight, and at the guns' highest, its rise
    // is the same however far that is. If any ball of this shot could be like that,
    // it is not told for this one either: with only the others left, honest luck
    // would lean.
    const Vec3 mouth = rotate_y(ball.muzzle - Vec3{at.x, at.y, at.z}, -at.heading_deg);
    const std::array<float, 2> spread{std::sqrt(dot(plan.across, plan.across)), std::sqrt(dot(plan.along, plan.along))};
    const float distance = length_xz(plan.aim - mouth);
    const float straight = profile.speed * (profile.forward_speed_boost + 1.0f) * 0.5f * profile.forward_fly_time;
    const float longest = distance + 0.5f * spread[1] + 10.0f;
    const bool told = distance - 0.5f * spread[1] - 10.0f > straight && rise(longest + 50.0f) > rise(longest) + 1e-3f;
    const Vec3 gone = rotate_y(way, -at.heading_deg);
    if (!told) near = dot(plan.aim - mouth, gone);  // as far as the aim, then
    const Vec3 fell = mouth + gone * near;
    const Vec3 off{fell.x - plan.aim.x, 0.0f, fell.z - plan.aim.z};
    const auto share = [&](const Vec3& axis) { return dot(off, axis) / std::max(dot(axis, axis), 1e-6f); };

    json.open('{');
    json.key("apart").number(apart);
    json.key("across").number(share(plan.across));
    json.key("along");
    if (told) json.number(share(plan.along));
    else json.none();
    json.key("spread").numbers(spread);
    json.key("speed").numbers(std::array<float, 2>{std::sqrt(dot(own, own)), profile.speed});
    if (ball.age > 0.0f && ball.age < 60.0f) {
        const auto step = last_step(ball, profile);
        json.key("last").open('[').vector(step.first).vector(step.second).close(']');
    }
    json.close('}');
}

// --check-shots FILE: recorded broadsides aimed again by the battle's own
// planner, and each of their balls held against it. FILE has a line
//     fire SCENE SPEED PROJECTILE FIRE-CONTEXT(hex)
// and under it one for each ball (RecordedBall),
//     ball CONTEXT(hex) AGE X Y Z PITCH HEADING ROLL SPEED [X Y Z ...]
// with the ship's places in their order. Answers one JSON object a ball:
// "across" and "along", its place in the spread it was drawn from (each -0.5 to
// 0.5, evenly; "along" null: not to be told), "apart", how far from its gun's
// mouth it left, "spread" in metres, its "speed" and the gun's, and "last", its
// last step before AGE.
int check_shots(const Config& config) {
    std::ifstream input(config.check_shots);
    JudgedShips judged;
    if (!judged.load(config)) return 1;
    const auto bad = [](const std::string& line) {
        std::cerr << "Cannot check the shots: bad line: " << line << "\n";
        return 1;
    };
    if (!input) return bad("no file");
    std::mt19937 random(1);
    BattleShip* ship = nullptr;
    std::vector<unsigned char> fire;
    for (std::string line; std::getline(input, line);) {
        std::istringstream fields(line);
        std::string kind;
        fields >> kind;
        if (kind == "fire") {
            int scene = 0, projectile = 0;
            float speed = 0.0f;
            std::string hex;
            fields >> scene >> speed >> projectile >> hex;
            fire = RecordedBall::from_hex(hex);
            const auto found = std::find_if(judged.ships.begin(), judged.ships.end(), [&](const BattleShip& each) { return each.scene_id == scene; });
            if (!fields || found == judged.ships.end() || fire.size() < kShipFireMaskOffset || fire[kShipFireSideOffset] > 4 || projectile < 0 ||
                static_cast<std::size_t>(projectile) >= judged.tables.projectiles.size())
                return bad(line);
            ship = &*found;
            ship->motion.speed_mps = speed;
            std::fill(ship->deck_ammo.begin(), ship->deck_ammo.end(), &judged.tables.projectiles[static_cast<std::size_t>(projectile)]);
            continue;
        }
        RecordedBall ball;
        if (kind != "ball" || ship == nullptr || !ball.read(fields, *ship)) return bad(line);
        std::uint16_t audio = 0;
        const FiredCannon gun{static_cast<std::uint8_t>(ball.deck), static_cast<std::uint8_t>(ball.cannon), ship->model.decks[ball.deck].cannons[ball.cannon].side_index};
        const std::vector<PlannedBullet> planned = plan_fired_bullets(*ship, fire, {gun}, 0.0f, random, audio);
        JsonWriter json(std::cout);
        if (planned.empty()) json.open('{').key("across").none().key("along").none().key("apart").number(0).close('}');
        else check_ball(json, *ship, ball, planned.front());
        std::cout << "\n";
    }
    return std::cout ? 0 : 1;
}
