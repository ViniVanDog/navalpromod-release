// Promod battle-instance server. RakNet handles UDP transport; this file
// runs rounds, ship motion, combat, damage and results using game data and
// client-compatible messages.

#include "nostalgia_table.h"
#include "MessageIdentifiers.h"
#include "RakNetTypes.h"
#include "RakPeerInterface.h"
#include "common/wind_schedule.h"
#include "common/world_clock.h"
#include "common/wire.h"
#include "damage.h"
#include "fire.h"
#include "flooding.h"
#include "repair.h"
#include "design_data.h"
#include "sailing.h"
#include "ship_motion.h"
#include "battle_terrain.h"
#include "water_sim.h"
#include "battle_water.h"
#include "battle_wind.h"
#include "promod_clock.h"
#include "promod_engagement.h"
#include "battle_guard.h"
#include "captain_guns.h"
#include "battle_log.h"
#include "file_snapshot.h"
#include "keep_in_order.h"
#include "battle_demo.h"
#include "common/shot_luck.h"
#include "result_writer.h"
#include "instance_message.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <future>
#include <memory>
#include <thread>
#ifndef _WIN32
#include <unistd.h>
#endif
#include <tuple>
#include <utility>
#include <vector>

// One log line, written whole (battle_log.h).
using LogLine = naval::log::Line;
constexpr auto kLogNow = naval::log::Flush::kNow;

namespace {

constexpr unsigned char kInstancePing = 157;
constexpr unsigned char kInstancePong = 158;
constexpr unsigned char kInstanceJoinInfo = 159;
constexpr unsigned char kInstanceJoinAccept = 161;

// The instance message: instance_message.h.
using naval::instance::kInstanceMessage;
using naval::instance::kReliableOrdered;
using naval::instance::kUnreliableSequenced;
using naval::instance::make_instance_message;
using naval::instance::make_instance_message_into;
using naval::instance::naval_crc32;
using naval::instance::send_message;
using naval::instance::set_instance_sequence;
constexpr unsigned char kBattleInformationManager = 0;
constexpr unsigned char kShipsManager = 1;
constexpr unsigned char kRequestManager = 2;
constexpr unsigned char kEnvironmentManager = 4;
constexpr unsigned char kBattleChatManager = 6;
constexpr unsigned char kDefaultAction = 0;
constexpr unsigned char kShipInit = 1;
constexpr unsigned char kShipInitFirstTimeFinished = 2;
constexpr unsigned char kShipInitFinished = 3;
constexpr unsigned char kShipRemove = 4;
constexpr unsigned char kShipEvent = 5;
constexpr unsigned char kShipOwnership = 12;
constexpr unsigned char kInfoPlayers = 13;
constexpr unsigned char kShipUpdate = 6;
constexpr unsigned char kShipHqUpdate = 7;
constexpr unsigned char kShipAdditionalUpdate = 8;
constexpr unsigned char kShipInput = 10;
constexpr unsigned char kAllChat = 19;
constexpr unsigned char kTeamChat = 20;
constexpr unsigned char kSystemChat = 21;
constexpr unsigned char kChatRoleAdmin = 3;  // eChatRole.ADMIN
// A battle chat line's limit, checked before anything else reads the line
// (a frame can carry ~65 KB). The stock chat box's own limit is not in this
// repository; 256 bytes is a long line (128 Cyrillic letters).
constexpr std::size_t kMaxBattleChatBytes = 256;
// --bot-chat: how long a bot takes to answer.
constexpr float kBotAnswerSeconds = 2.0f;
// Battle chat per captain: one line a second, five in a burst. A line over
// that is dropped with one notice, never a disconnect.
constexpr double kChatLinesPerSecond = 1.0;
constexpr double kChatBurst = 5.0;
// Joins (each spawns: every SHIP_INIT again) per connection: one every two
// seconds, three in a burst.
constexpr double kJoinsPerSecond = 0.5;
constexpr double kJoinBurst = 3.0;
// Application packets per peer: a client sends ~20 inputs a second plus
// events; 300 a second (600 in a burst) leaves room. A peer refused more than
// 2,000 packets within 5 s is disconnected.
constexpr double kPeerPacketsPerSecond = 300.0;
constexpr double kPeerPacketBurst = 600.0;
constexpr std::uint64_t kPeerAbuseDrops = 2000;
constexpr auto kPeerAbuseWindow = std::chrono::milliseconds(5000);
// Packets handled per poll (every <= 5 ms), so the simulation step stays on
// time; the rest wait in RakNet's queue for the next poll.
constexpr int kMaxPacketsPerPoll = 2000;
// A connection must send a valid join within this, or it is closed
// (--join-timeout changes it). The game sends its join from Unity's main
// thread once the battle has loaded: 6 s on a cold load, so the
// former 5 s dropped real players. Its instance pings do not help: until the
// join they go to server id 0 and never arrive. Meanwhile the game's network
// thread keeps answering RakNet's keepalive, so a dead client is dropped by
// RakNet's own timeout (10 s) long before this; the limit is only for a live
// connection that never joins. Getting this far takes an address on this
// round's list and the round's password; scanners stay half-open, under
// kIncomingHandshakeTimeoutMs.
constexpr auto kJoinTimeout = std::chrono::milliseconds(90000);
// RakNet's wait for a half-open (unauthenticated) incoming handshake.
constexpr unsigned kIncomingHandshakeTimeoutMs = 5000;
// Connections from one IP (127.0.0.1 and ::1 excepted): Promod gives an IP
// its captains' seats plus kPerIpSpare (a spectator, a reconnect overlapping
// a dying connection); any other IP gets kDefaultConnectionsPerIp.
constexpr unsigned kPerIpSpare = 2;
constexpr unsigned kDefaultConnectionsPerIp = 4;

// A fire zone's distance as the server reads it: at least 5 m (no gun is
// aimed closer), at
// most 5000 m (it only rejects nonsense; the guns' own reach limits shots).
constexpr float kMinZoneDistance = 5.0f;
constexpr float kMaxZoneDistance = 5000.0f;
constexpr std::int32_t kEventFire = 0;
constexpr std::int32_t kEventShipDown = 1;
constexpr std::int32_t kEventCriticals = 10;
// Fire on board (ClientShipController): UPDATE_SPHERES_RADIUS (smoke, fire
// radius), INIT_FIRE (ship-space Vector3) and FIRE_EXPLOSION (bool, Vector3).
constexpr std::int32_t kEventUpdateSpheresRadius = 37;
constexpr std::int32_t kEventInitFire = 38;
constexpr std::int32_t kEventFireExplosion = 39;
constexpr std::int32_t kEventCriticalsReaction = 11;
constexpr std::int32_t kEventBattleStatistics = 45;
constexpr std::int32_t kEventShipStartSurrender = 68;
constexpr std::int32_t kEventShipCancelSurrender = 69;
constexpr std::int32_t kEventCanSurrender = 82;
// eBattleStatisticsEvents
constexpr unsigned char kStatHull = 0;
constexpr unsigned char kStatSail = 1;
constexpr unsigned char kStatMast = 4;
constexpr unsigned char kStatShock = 5;
constexpr unsigned char kStatKill = 6;
constexpr unsigned char kStatHole = 8;
constexpr unsigned char kStatCannon = 9;
constexpr unsigned char kStatCrew = 11;
constexpr unsigned char kStatRam = 13;
// BaseShipController.CancelSurrenderTimeThreshold: a surrender completes
// this long after it starts unless cancelled.
constexpr float kSurrenderSeconds = 15.0f;
constexpr unsigned char kInfoTime = 15;  // BattleInformationManager INFO_TIME
constexpr unsigned char kInfoPlayer = 14;
constexpr unsigned char kCpUpdate = 17;  // BattleInformationManager CP_UPDATE
// ECountdownMode
constexpr std::int32_t kCountdownWaitBeforeBattle = 1;
constexpr std::int32_t kCountdownBattle = 2;
constexpr std::int32_t kCountdownBattleOver = 3;
constexpr std::int32_t kEventShipSinking = 40;
constexpr std::int32_t kEventSyncDecksFlooding = 47;
constexpr std::int32_t kEventSendFloodingInfo = 112;
constexpr unsigned char kShipStatusDeath = 2;  // Naval.Protocol ShipStatus
constexpr std::int32_t kEventFireBullet = 4;
constexpr std::int32_t kEventChangeBullet = 6;
constexpr std::int32_t kEventDepowerSails = 73;
constexpr std::int32_t kEventSwitchCrewMode = 24;
constexpr std::int32_t kEventUseRepairKit = 7;
constexpr std::int32_t kEventSyncReloadingDecksMask = 8;
constexpr std::int32_t kEventRepairIsFinished = 12;
constexpr std::int32_t kEventGetRepairCooldown = 16;
constexpr std::int32_t kEventRepairStatus = 109;
constexpr std::int32_t kEventGetCrewSkillState = 29;
constexpr std::int32_t kEventSetCrewSkillState = 30;
constexpr std::int32_t kEventCrewHitReaction = 72;
constexpr std::int32_t kEventOwcShipActivity = 78;
// Inspect Hold. The frozen client sends
// CAN_ASSIGN_CREW (one byte: target scene id) after its short Assign Crew
// countdown.  It will not open InspectHoldWindowUUI until the listener sends
// the three-byte acknowledgement back. The original server then asked its
// web backend for the derelict's persistent hold; ours gives every NPC a
// private, pre-rolled persistent Ship container before battle starts.
constexpr std::int32_t kEventGetDerelictShipItems = 84;
constexpr std::int32_t kEventReleaseDerelictShipLock = 85;
constexpr std::int32_t kEventCanAssignCrew = 86;
// CrewSkillManager: Sailing, Gunnery, Survival, Boarding in CREW_SKILL_1..4.
constexpr int kCrewSkills = 4;
constexpr int kCrewSkillBoarding = 3;
constexpr std::int32_t kEventHoldSynch = 9;
constexpr std::int32_t kEventShipDataCoreSync = 19;
constexpr std::int32_t kEventSectionDestroy = 21;
constexpr std::int32_t kEventSyncSailHp = 52;
constexpr std::int32_t kEventSyncMastHp = 53;
constexpr std::int32_t kEventSwitchAutoSkipper = 32;
constexpr std::int32_t kEventAckSwitchAutoSkipper = 33;
constexpr std::int32_t kEventSwitchCannonStateCombined = 26;
constexpr std::int32_t kEventBulletsHit = 48;

// Battle ships get scene ids in roster order from here. BATTLE_STATISTICS
// names a sunk ship by a one-byte destroyedID, so ids stay below 256.
constexpr std::int32_t kFirstShipSceneId = 100;
constexpr std::int32_t kLocalShipSceneId = kFirstShipSceneId;  // self-test fixtures
constexpr std::int32_t kTargetShipSceneId = kFirstShipSceneId + 1;
constexpr std::size_t kMaxShipsPerTeam = 25;
// Connections at once: everyone a lobby can hold ([server] max_players goes to
// 64: both teams of 25 and the players who watch), and room for captains who
// reconnect before RakNet has given up their old connection (10 s).
constexpr unsigned short kMaxLobbyPlayers = 64;
constexpr unsigned short kReconnectSpare = 16;
constexpr unsigned short kMaxBattleClients = kMaxLobbyPlayers + kReconnectSpare;
static_assert(kMaxLobbyPlayers >= 2 * kMaxShipsPerTeam, "both full teams must fit");
// ShipHold.MaxBullets: the client's "unlimited" hold amount, which every hold
// type is synced with (vanilla ammunition is not consumed in battle).
constexpr std::int32_t kMaxBullets = 900000;
// HOLD_SYNCH type bytes (ShipHold.eHoldObjectType) of BattleShip::hold's
// ball, chain, canister and gunpowder.
constexpr std::array<unsigned char, 4> kHoldSyncTypes{0, 1, 2, 7};
// Default distance between the two teams' lines at spawn, metres.
constexpr float kDefaultSpawnSeparation = 400.0f;
// Default battle length, minutes. Open-world combat uses a 60-minute clock.
constexpr float kDefaultBattleMinutes = 60.0f;
// WAIT_BEFORE_BATTLE: the red countdown before ships may move or fire.
// Hypothesis: the length is not in the client or Database; 30 s is ours.
constexpr float kDefaultWaitSeconds = 30.0f;
// CP_UPDATE's leave gate has a ten-minute opening lock. Once that has elapsed,
// actual damage closes only the attacker's gate for two minutes.
constexpr float kDefaultLeaveTimerSeconds = 600.0f;
constexpr float kLeaveDamageCooldownSeconds = 120.0f;
// Once INFO_TIME says BattleOver, leave gates are open and captains get
// five minutes to collect wrecks. Activity and reconnects never extend it.
constexpr float kBattleCleanupSeconds = 300.0f;

bool battle_cleanup_due(float battle_over_at, float game_time) {
    return battle_over_at >= 0.0f && game_time >= battle_over_at + kBattleCleanupSeconds;
}

float leave_seconds_remaining(float game_time, float available_at, float timer_started_at) {
    return std::max(0.0f, available_at - std::max(game_time, timer_started_at));
}
// CriticalsMessage carries whole seconds. Shocks are intentionally rare but
// consequential: an earned shock should give the opponent time to exploit it.
constexpr float kShockSeconds = 15.0f;
// Ball splinter damage is fractional per ball; accumulate it until a meaningful
// crew shock is warranted rather than reacting to grazing splinter hits.
constexpr float kCrewShockSailors = 20.0f;
// Reload, rigging and crew shocks require concentrated harm, not a single
// penetrating ball or one splinter.  The game data describes hit chances but
// not shock thresholds, so these are deliberate server-side rules.
// Ordinary sail damage must be concentrated before it prevents sail handling.
constexpr float kRiggingShockDamageFraction = 0.12f;
constexpr float kRiggingShockWindowSeconds = 5.0f;
constexpr float kCrewShockWindowSeconds = 5.0f;
constexpr float kCrewShockDamageFraction = 0.05f;
// Simulation runs at 20 Hz. Every transform goes out every step: the client
// renders max(RTT, 0.1 s) behind its synced clock, and at 10 Hz that target
// kept slipping past the newest sample, forcing extrapolate-then-blend wobble
// (height, pitch and roll freeze, then ease back). Observers' SHIP_UPDATE was
// sent at 10 Hz previously and spent ~29 % of the time extrapolating.
// The environment clock goes out at 1 Hz. Without input for this long the ship is treated
// as STOP with a centred rudder.
constexpr auto kSimulationStep = std::chrono::milliseconds(50);
// Bot skill (0..1) for a battle whose roster has no "#bots" line.
constexpr float kDefaultBotSkill = 0.7f;
constexpr int kStepsPerShipUpdate = 1;
constexpr auto kEnvironmentInterval = std::chrono::seconds(1);
// Hit and repair syncs (SYNC_SAIL_HP, SHIP_DATACORE_SYNC) go out at most this often.
constexpr auto kSyncFlushInterval = std::chrono::milliseconds(250);
constexpr auto kInputTimeout = std::chrono::seconds(1);
// A momentary route loss must not turn a live battle into an immediate loss.
// Keep the captain's ship and its battle state reserved long enough for the
// client to reconnect, but do not leave an abandoned instance occupied.
constexpr auto kReconnectGrace = std::chrono::seconds(120);
constexpr auto kStatusLogInterval = std::chrono::seconds(5);
// The ocean grid is rebuilt every 400 ms of water time and the heights in
// between are interpolated every step (20 Hz). Compared against
// exact rebuilds: 0.7 cm rms, 6 cm worst, on waves of 0.5 m rms; holding a
// 10 Hz grid as before was 1.4 cm rms, 12 cm worst. The rebuild was ~56 % of
// a battle server's CPU at 10 Hz.
constexpr std::uint32_t kWaterKeyframeMs = naval::WaterKeyframes::kKeyframeMs;  // 400
// ClientEnvironmentManager only resyncs its water clock when it is off by
// 2,000 ms or more, and queued environment messages can leave it up to 2 s
// stale after loading. Once the client is live, a deliberately offset value
// followed by the true one forces two resyncs that end exactly on our clock.
constexpr std::uint32_t kWaterResyncNudgeMs = 4000;
// EnvironmentContent.Wind is a whole-degree heading: the direction the wind
// blows to. The client eases its wind vector toward that number with a raw
// lerp, so a live battle keeps sending the nearest equivalent and does not
// wrap through 0. Without --wind, the heading follows wind_schedule.h, the
// same clock as the open world. --wind and /wind pin it.
constexpr std::int16_t kWindHeadingDegrees = 45;
// Ballistic.Gravity is -9.81 in the client. Shells fly as
// ShootingManager.UpdateShot flies them on every client (and flew them on the
// game's own server: it is NavalAction.Common code): explicit Euler in steps
// of at most 3.2 ms, the last step of a frame taking what is left, gravity off
// during the boosted first flight (its useGravity is never set).
constexpr float kBallisticGravity = -9.81f;
constexpr float kShellSubstepSeconds = 0.0032f;
constexpr int kShellMaxSubsteps = 32;

std::atomic<bool> keep_running{true};

// Hard bow-on collisions break only the bowsprit. A hull whose bow meets
// another at a closing speed of at least
// GLOBAL_SHIP_RAM_MIN_HOLE_SPEED_KNOTS (4.94 kn, the data's own hard-ram
// speed; --bowsprit-break-knots overrides) loses its bowsprit, mast 0 of
// BaseShip.RealMasts, the way a shot-away mast falls. No armour damage and no
// ram leaks.
struct ReloadShockRule {
    float damage_fraction = 0.25f;   // of the side's base armour HP
    float window_seconds = 5.0f;     // rolling
    float seconds = 5.0f;            // how long reloads stop
    float immunity_seconds = 60.0f;  // after the shock ends
};

struct Config {
    bool promod = false; // controlled only by the isolated Promod supervisor
    // Promod engagement countdown (promod_engagement.h); 0 seconds disables it.
    float promod_engage_seconds = 0.0f;
    float promod_engage_grace = 0.0f;
    float promod_idle_damage = 2.0f;  // percent of base structure every 10 s
    std::chrono::milliseconds join_timeout = kJoinTimeout;  // --join-timeout seconds (tests)
    std::string bind = "127.0.0.1";
    unsigned short port = 60000;
    std::string instance_id = "local-battle";
    std::string campaign_id = "local-campaign";
    // Who fights, written by the open-world backend or the dev launcher
    // (see parse_roster). Required: the listener never picks ships itself.
    std::string roster;
    // Promod: the lobby's order to record a round (battle_demo.h); empty: none are.
    std::string demo_order;
    std::string database = "Database";
    std::string ship_data = "extracted/ships";
    // The client's combat tables (tools/prefab_extract/extract_combat_data.py).
    std::string combat_data = "extracted/combat";
    // Item modules (perks, upgrades) for the roster's modules field
    // (tools/prefab_extract/extract_item_catalog.py).
    std::string item_catalog = "extracted/items/modules.txt";
    std::int16_t wind = kWindHeadingDegrees;
    bool wind_pinned = false;
    float spawn_separation = kDefaultSpawnSeparation;
    bool captains_astern = false;  // --captains-astern
    float bot_range = 0.0f;  // --bot-range: every bot fights at this distance; 0: by its guns
    std::string bot_chat;  // --bot-chat: what the bots answer in the battle chat
    // Battle length before it ends undecided (BattleTimeContent totalTime).
    float battle_minutes = kDefaultBattleMinutes;
    // --cull-enemy-transforms METRES (off: 0). Experimental, untested with
    // the stock client: a captain's SHIP_UPDATE leaves out enemy ships
    // farther than METRES from every ship of that captain's team.
    float cull_enemy_metres = 0.0f;
    float wait_seconds = kDefaultWaitSeconds;
    // The legacy integrator remains the default until the NOSTALGIA physics
    // profile is explicitly selected for a battle instance.  These are an
    // overlay only: `database` and `ship_data` always load the live roster.
    bool nostalgia_sailing = false;
    std::string nostalgia_database;
    std::string nostalgia_ship_data;
    // The same values as a table (nostalgia_table.h): hosts without the
    // retired client use this. main() fills `nostalgia` from one or the other.
    std::string nostalgia_table_path;
    std::string write_nostalgia_table;   // --write-nostalgia-table OUT, then exit
    bool check_nostalgia_table = false;  // database path vs table, every hull
    std::string check_shots;             // --check-shots FILE: where recorded balls fell in their spread, then exit
    bool describe_ships = false;         // --describe-ships: what the roster's ships may do, then exit
    std::shared_ptr<const naval::NostalgiaTable> nostalgia;
    // Tester trims of the NOSTALGIA profile (1 = retired values): heel angle
    // and the speed sails are raised and lowered.
    float nostalgia_heel_scale = 1.0f;
    float nostalgia_sail_rate_scale = 1.0f;
    // Leak flooding speed (FloodingParams::flow_scale); 1 = the raw vanilla
    // flows. At 0.2 (five leaks sink a frigate in ~3 min).
    float flooding_scale = 1.0f;
    // How fast the Survival crew closes leaks (naval::leak_repair_factor): a
    // factor on HOLE_DECREASE_RATE, and a further one dead in the water.
    float leak_repair_scale = 1.0f;
    float leak_repair_stopped = 1.0f;
    // Reload shock (the client only enforces ArmorCritical):
    // penetrating damage only, a quarter of one
    // armour side within a rolling 5 s, 5 s long, then 60 s without another.
    ReloadShockRule reload_shock;
    // Fire (fire.h): factors on the ignition chance and the per-second
    // magazine explosion chance (0 disables either).
    float fire_chance_scale = 1.0f;
    // --repair-uses: player rows without a repair stock in the roster
    // carry this many full repairs in each hull, sail and crew kit, from the
    // hull's own CalculateRepairRequirements. 0 keeps the preset kits, which
    // hold test values (1 item) that restore almost nothing. Ours.
    int repair_uses = 0;
    float fire_explosion_scale = 1.0f;
    // Spread to other hulls and the magazine blast on them (0 disables).
    float fire_spread_scale = 1.0f;
    float blast_scale = 1.0f;
    // Development: at this game time the first player ship catches fire at
    // its stern (headless fire/spread checks; < 0 off).
    float fire_test_ignite_at = -1.0f;
    // --sure-fire: after this many seconds the next ball to penetrate a
    // captain's hull starts a fire, an ordinary one from there on (< 0 off).
    float sure_fire = -1.0f;
    // Factor on GLOBAL_LEAK_CHANCE_BY_HEEL while a broadside deck is under (0 disables).
    float heel_leak_scale = 1.0f;
    float bowsprit_break_knots = -1.0f;   // < 0: GLOBAL_SHIP_RAM_MIN_HOLE_SPEED_KNOTS
    // Gunnery trims: more precision and range (how far a ball flies
    // before it starts to drop). Factors
    // on each gun deck's CANNON_FORWARD_FLY_TIME (the straight, gravity-free
    // first phase of BallisticEx; long guns 0.4 s = about 170 m) and on
    // CANNON_DISPERSION_PER100M / _VERTICAL_PER100M. Both reach the client
    // as ShipInstance slot modifiers, so its predicted trajectory and spread
    // ellipse match the server's.
    float cannon_flight_scale = 1.0f;
    float cannon_dispersion_scale = 1.0f;
    // --bot-trace: grounding and gunnery counters with the status line
    // (measurements; the name stays for the probes that pass it).
    bool bot_trace = false;
    // --hit-trace: a "HIT" line per ball that strikes a ship and a "Hole:"
    // line per shot hole. Off by default: a broadside wrote hundreds of
    // lines in one step and the log grew all battle.
    bool hit_trace = false;
    bool self_test = false;
    // The open-world height map for terrain battles. The roster's "#terrain
    // x z" line places the battle on it; without one the battle is open sea.
    std::string heightmap;
    double units_per_pixel = 0.0;
    // Requires a NOSTALGIA Database plus a catalog extracted from that client.
    // It never opens a socket or reads a battle roster.
    bool nostalgia_sailing_self_test = false;
    bool bot_self_test = false;
    // --dev-commands: outside Promod, the chat commands that swap ships and
    // pin the wind (/ship, /target, /wind). Off by default.
    bool dev_commands = false;
};

naval::NostalgiaSailingTuning nostalgia_sailing_tuning(const naval::AttributeMap& globals) {
    const auto curve = [&](const char* name) {
        const auto found = globals.find(name);
        return found != globals.end() && found->second.is_curve ? found->second.curve
                                                                 : std::vector<naval::CurveKey>{};
    };
    naval::NostalgiaSailingTuning tuning;
    tuning.sails_area_to_speed_curve = curve("GLOBAL_SAILS_AREA_TO_SPEED_CURVE");
    tuning.battle_sails_turning_speed_bonus =
        curve("GLOBAL_BATTLESAILS_SHIP_TURNING_SPEED_BONUS");
    tuning.battle_sails_rheas_turning_speed_bonus =
        curve("GLOBAL_BATTLESAILS_SHIP_TURNING_SPEED_RHEAS_BONUS");
    tuning.speed_yard_power_curve = curve("GLOBAL_SHIP_SPEED_YARD_POWER_CURVE");
    tuning.wind_shadow_main_sail_curve = curve("GLOBAL_WIND_SHADOW_MAIN_SAIL_CURVE");
    tuning.wind_shadow_jib_sail_curve = curve("GLOBAL_WIND_SHADOW_JIB_SAIL_CURVE");
    tuning.wind_shadow_distance_to_strength_curve =
        curve("GLOBAL_WIND_SHADOW_DISTANCE_TO_STRENGTH_CURVE");
    tuning.wind_shadow_ratio_diff_curve = curve("GLOBAL_WIND_SHADOW_RATIO_DIFF_CURVE");
    tuning.wind_shadow_hull_ratio_diff_curve = curve("GLOBAL_WIND_SHADOW_HULL_RATIO_DIFF_CURVE");
    if (const auto found = globals.find("GLOBAL_RUDDER_TARGET_FORCE_MODIFIER");
        found != globals.end()) {
        tuning.rudder_target_force_modifier = found->second.value;
    }
    if (const auto found = globals.find("GLOBAL_WIND_SHADOW_LENGTH_MULTIPLIER");
        found != globals.end()) {
        tuning.wind_shadow_length_multiplier = found->second.value;
    }
    if (const auto found = globals.find("GLOBAL_WIND_SHADOW_LENGTH_HULL_MULTIPLIER");
        found != globals.end()) {
        tuning.wind_shadow_length_hull_multiplier = found->second.value;
    }
    return tuning;
}

float evaluate_curve_or(const std::vector<naval::CurveKey>& curve, float time, float fallback) {
    return curve.empty() ? fallback
        : naval::evaluate_curve(curve.data(), curve.size(), time);
}

naval::YardState auto_trimmed_yards(const naval::ShipModel& model, float wind_angle) {
    naval::YardState yards;
    for (const naval::SailMast& mast : model.masts) {
        const float angle = naval::auto_yard_angle(mast, wind_angle);
        if (mast.type == 0) {
            if (mast.control == 1 || mast.control == 3) yards.front = angle;
            else if (mast.control == 2) yards.rear = angle;
        } else if (mast.type == 1) {
            yards.spanker = angle;
        }
    }
    return yards;
}

// One server-authoritative ship in this instance. Ship zero is always the
// locally owned player (and therefore retains kLocalShipSceneId semantics);
// later ships are replicated observers such as the stationary target.
// Where a captain's guns can point (take_aim_report).
struct GunAim {
    naval::guard::CaptainGuns guns;  // a captain's, from their reports
    naval::guard::GunSpread spread;
    // Each side's traverse speed, worked out at first use: the client reads
    // its own once, when the ship is made. Negative: not yet.
    std::array<float, naval::guard::CaptainGuns::kSides> speed{-1.0f, -1.0f, -1.0f, -1.0f, -1.0f};
    // The ammunition a side had before its last change, and until when a shot
    // may still be aimed with it: the client changes once the server says so.
    std::array<const naval::ProjectileType*, naval::guard::CaptainGuns::kSides> ammo_before{};
    std::array<float, naval::guard::CaptainGuns::kSides> ammo_until{};
};

// What the server last accepted for one side's fire zone (see enforce_aim).
struct AimTrack {
    bool known = false;
    float angle_deg = 0.0f;   // horizontal, side space
    float time = 0.0f;        // game time of that shot
    float spread = 1.0f;      // the settle modifier used for it
};

struct BattleShip {
    std::int32_t scene_id = 0;
    std::shared_ptr<const naval::Muzzles> muzzles;  // where its captain's range is measured from
    // CheckLandCollision this step: drive cut, helm +30 % (battle_terrain.h).
    bool grounded = false;
    std::string player_name;
    std::uint8_t team = 0;
    std::int32_t nation = 0;
    bool bot = false;
    // Personal-fleet vessels use the ordinary bot replication path (no second
    // game client joins them), but stay still until we implement fleet AI.
    bool autonomous = true;
    std::string fleet_owner;
    naval::ShipLoadout loadout;
    naval::ShipMotion motion;
    naval::WavePitchingState wave;
    naval::ShipControl control;
    // The hull from the extracted ship catalog and, per cannon, the game
    // time its reload ends.
    naval::ShipModel model;
    std::vector<std::vector<float>> reload_until;
    // The client's broadside stand-down command ("Stop reloading") is a
    // bit per prefab deck. Reloads on a disabled deck retain their progress
    // but do not advance; its gun crews become available to enabled decks.
    std::uint16_t reloading_decks_mask = std::numeric_limits<std::uint16_t>::max();
    std::vector<float> reload_paused_at;
    // Waterline footprint for ship-to-ship contact: the convex hull of the
    // HULL_COLLISION mesh projected on the ship's (x, z) plane.
    std::vector<std::array<float, 2>> footprint;
    // Ship-space radii holding every collider and the footprint, worked out
    // on first use: a shell or hull farther off cannot touch (a quick reject
    // before the exact tests).
    mutable float collider_radius = -1.0f;
    mutable float footprint_radius = -1.0f;
    // What the hull and its spars take up on the water (ship_reach), worked
    // out on first use; bow < 0: not yet.
    struct Reach {
        float bow = -1.0f;    // from the middle to the bowsprit's end
        float stern = 0.0f;   // to the taffrail, or a boom past it
        float beam = 0.0f;    // half the hull's width
    };
    mutable Reach reach;
    // Yard angles and the hull's best auto-trimmed sail force (sailing.h).
    naval::YardState yards;
    float sail_reference = 0.0f;
    // Full NOSTALGIA BaseMast calculation for this simulation tick.  The
    // legacy profile leaves this at zero and retains sail_power below.
    naval::SailForces nostalgia_forces;
    float sailing_heel_deg = 0.0f;
    // ServerShip.WindShadowValue: maximum of the nearby windward hulls.
    // It is only updated by the opt-in NOSTALGIA sailing profile.
    float wind_shadow = 0.0f;
    // Upgrades, books, woods, refits and officer perks fitted by the open
    // world. They remain separate so the client gets its matching external
    // module layer in SHIP_INIT and simulation can use the same attributes.
    naval::ShipModifiers modifiers;
    // ShipComplexColliders: decks, crew quarters, powder room, pump, rudder.
    std::vector<naval::ColliderMesh> internal;
    // Per prefab deck and cannon: knocked out by a hit on its deck.
    std::vector<std::vector<bool>> destroyed;
    // Per prefab deck: the projectile its guns are loaded with
    // (AvailableProjectiles; nullptr until the combat tables are applied).
    std::vector<const naval::ProjectileType*> deck_ammo;
    // Per model.sails: hit points and the SYNC_SAIL_HP change stamp.
    // Hypothesis: the SAIL module's MODULE_BASE_HP is split evenly over the
    // hull's sails, and the module's hit points are their sum.
    std::vector<float> sail_hp;
    std::vector<float> sail_base_hp;
    std::vector<int> sail_stamp;
    std::vector<bool> sail_gone;  // went down with its mast; no repair brings it back
    // Changed since the last sync flush: hits and repair ticks mark them and
    // flush_syncs sends one SYNC_SAIL_HP / SHIP_DATACORE_SYNC per ship a
    // quarter second, not one per ball (to avoid UI lag).
    std::vector<bool> sail_dirty;
    bool datacore_dirty = false;
    float gauge_water = 0.0f;  // the water level the clients last got (with_water_gauge)
    // A hull repair also brings knocked-out guns back (DynamicShip.
    // TryRepairModule -> DoCannonsRepair(REPAIR_CANNON)), one at a time over
    // the cannon kit's REPAIR_MODULE_TIME: when it began, how long it runs,
    // how many guns it restores and how many are back so far.
    float cannon_repair_start = -1.0f;
    float cannon_repair_seconds = 0.0f;
    int cannon_repair_total = 0;
    int cannon_repair_done = 0;
    // Module hit points the clients last got, and the partial sync's stamp.
    std::vector<std::array<float, 2>> synced_hp;
    std::int32_t datacore_stamp = 0;
    // Per model.sections: hit points (the MAST module attribute the section
    // names, as BaseShip.Init reads it) and whether it has fallen.
    std::vector<float> section_hp;
    bool masts_dirty = false;
    float shown_masts = 1.0f;  // the share of the masts others were last told (shown_section_hp)
    std::vector<bool> section_down;
    // Leaks and water (flooding.h); the parameters come from its modules.
    naval::FloodingParams flood_params;
    naval::FloodingState flooding;
    std::uint32_t flooded_mask = 0;
    // The underwater hole counts last sent in SHIP_SINKING (send_hole_counts).
    std::array<std::uint8_t, 4> holes_sent{};
    // Fire on board (fire.h); fire_sent is the last CRITICALS fire byte sent.
    naval::FireParams fire_params;
    naval::FireState fire;
    unsigned char fire_sent = 0;
    // The captain's flag (PlayerInfo.flagId; 0 = the nation's own flag).
    std::int32_t flag_id = 0;
    std::uint8_t flooding_info = 0;
    // Battle repairs (repair.h) and the crew aboard at the start, which rum
    // can bring back but not exceed.
    naval::RepairState repairs;
    std::uint8_t repair_status = 0;
    float initial_crew = 0.0f;
    // What this ship did and suffered, for statistics and the battle result.
    float damage_dealt = 0.0f;
    float damage_taken = 0.0f;
    int kills = 0;
    int last_attacker = -1;  // ship index whose shot last struck this one
    int killed_by = -1;      // ship index credited with sinking or striking it
    // ShipHold ammunition: ball, chain, canister, gunpowder. Without a
    // roster hold (bots, dev rosters) it is the client's unlimited amount.
    bool limited_hold = false;
    std::array<std::int32_t, 4> hold{kMaxBullets, kMaxBullets, kMaxBullets, kMaxBullets};
    // Hull damage and sailors lost to each attacker (by ship index): the
    // open world credits kills and assists from them (vanilla rewards).
    std::vector<float> hull_damage_from;
    std::vector<float> crew_lost_to;
    // Crew loss is fractional per ball, but the client statistic is an integer.
    // Keep a short aggregation window so a broadside reports its real total.
    float crew_stat_carry = 0.0f;
    float crew_stat_flush_at = -1.0f;
    // Server-side expiry times for the client's armour/reload, rigging and
    // crew-shock criticals.
    float armor_shock_until = 0.0f;
    // Penetrating armour damage per side, (game time, damage), kept for the
    // rolling reload-shock window; and no new reload shock before this time.
    std::array<std::vector<std::pair<float, float>>, 4> armor_shock_hits;
    float armor_shock_immune_until = 0.0f;
    float rigging_shock_until = 0.0f;
    float rigging_shock_damage = 0.0f;
    float rigging_shock_window_started = -1.0f;
    float crew_shock_until = 0.0f;
    float crew_shock_damage = 0.0f;
    // Per SIDE (front, right, left, back, central): the last accepted aim.
    std::array<AimTrack, 5> aim{};
    GunAim gun_aim;
    float crew_shock_window_started = -1.0f;
    // Surrender: when it completes (-1 none) and whether the colours are struck.
    float surrender_at = -1.0f;
    bool struck = false;
    // Bot captain (G8): when it next decides and when it may next change
    // ammunition, and the enemy it is fighting (ship index, -1 none).
    float bot_next_think = 0.0f;
    float bot_next_ammo_change = 0.0f;
    int bot_target = -1;
    // Its gunnery and envelopment: turning to bring a broadside to bear
    // (bot_mode, until when, which side), the helm held while a broadside
    // rolls, and its station off its target's bow (degrees, + starboard).
    std::uint8_t bot_mode = 0;
    unsigned char bot_yaw_side = 0;
    float bot_mode_until = 0.0f;
    float bot_next_yaw = 0.0f;
    float bot_steady_until = 0.0f;
    bool bot_has_station = false;
    float bot_station = 0.0f;
    float bot_range = 0.0f;  // its fighting range at its last decision
    float bot_next_trace = 0.0f;
    // Bracing its yards to turn with no way on (steer_by_yards), and which
    // way; the heading it chose to get off when it ran aground, held until
    // it is off and under way or the time is up.
    bool bot_bracing = false;
    float bot_brace_direction = 0.0f;
    bool bot_escaping = false;
    float bot_escape_heading = 0.0f;
    float bot_escape_until = 0.0f;
    // Working free of another hull (plan_bot_break_away): the manoeuvre it
    // holds, since when, and when it may choose again. `touching_for`: how
    // long this hull has been against another, less the time it was off it
    // (step_simulation); a bot and a captain's ship alike.
    float touching_for = 0.0f;
    bool bot_breaking_away = false;
    std::int8_t bot_break_drive = 0;   // 1 ahead, -1 astern
    std::int8_t bot_break_turn = 0;    // 1 to starboard, -1 to port
    float bot_break_since = 0.0f;
    float bot_break_until = 0.0f;
    float bot_break_clear_by = 0.0f;   // when it should be clear, as first tried
    // Its habits this battle, drawn when it first decides: factors on its
    // fighting range and its wait between firing turns, so the published
    // defaults are not a script of what every bot will do.
    bool bot_habits = false;
    float bot_range_factor = 1.0f;
    float bot_yaw_cooldown_factor = 1.0f;
    // Its own skill this battle: the roster's skill, give or take its spread
    // (BotTuning), drawn with its habits.
    float bot_skill = 0.0f;
    // Falling back to a mate when badly hurt (bot_fall_back), and when it
    // last stood a broadside down or brought it back (bot_stand_down_mask).
    bool bot_falling_back = false;
    float bot_next_deck_change = 0.0f;
    // Gunnery counters for --bot-trace, captains too: FIREs accepted, shells
    // launched, shells that struck the hull (or a mast) and the sails, and
    // the nearest friendly hull at each trace line.
    int broadsides = 0;
    int shells = 0;
    int shells_hull = 0;
    int shells_sail = 0;
    float mate_distance_sum = 0.0f;
    int mate_distance_samples = 0;
    // Seconds spent grounded, and when the present grounding began (-1 afloat).
    float aground_seconds = 0.0f;
    float aground_since = -1.0f;
    // PlayerInfo rank: an index into the client's PlayerRanksMap.Ranks.
    // Promod uses the career's cosmetic rank. This never drives combat strength.
    std::int32_t rank = 0;
    // SHIP_TURNING_SPEED through ShipInstance at spawn; rudder damage scales
    // the turn rate by the current value over this.
    float base_turning_attribute = 0.0f;
    // Crew focus: Sailing, Gunnery, Survival and Boarding (CREW_SKILL_1..4)
    // each toggle on its own (pressing 6 must not
    // change 7 or 9). Bit n = skill n active.  The server applies a key press
    // immediately; the legacy client-side cooldown made these controls feel
    // unresponsive over a real network.
    unsigned crew_focus = 0;
    // Promod: a sunk captain steers this bot's ship (promod_commands). It
    // stays a bot's row: its name, kills and result are the bot's.
    bool commanded = false;
    unsigned bot_crew_focus = 0;  // the bot's own focus, given back with the ship
    // When the crew focus last changed (-1 never): one change per wait
    // (naval::guard::crew_focus_change_allowed).
    float crew_focus_changed_at = -1.0f;
    float single_shot_due = 0.0f;  // naval::guard::single_shot_allowed
    // Aim accuracy (a player stat): for each of this captain's FIREs at an
    // enemy, how far its aim lay from the server's ideal shot, over the range.
    std::vector<float> aim_gaps;
    std::vector<naval::guard::AimMiss> aim_misses;  // the same, but not the broadside keys' (naval::guard::too_perfect)
    // DEPOWER_SAILS toggles it: the non-rotating sails (jibs, staysails) are
    // furled (BaseShip.SetSailLevel with isDepowerState).
    bool depower_sails = false;
    // Persistent inventory identity from the open-world roster. An NPC's
    // wreck hold is private per captain, server-rolled, and exposed only once
    // the listener has confirmed that vessel is a wreck.
    std::int64_t ship_item_id = 0;
    std::vector<std::pair<std::string, std::int64_t>> wreck_holds;
};

// ClientShipController.GetLiveStatus(checkDeadShips) lets a captain inspect a
// sunk ship only while position.y + 1.1 x SurfaceHullHeight > 0, and the
// stock ShipWavePhysicsPitching pauses sinking once the hull is 0.9 x that
// height down.  A wreck holds there (FloodingParams::hold_depth); once the
// battle is over the hold has no time limit.  0 when the prefab gave no
// height (no hold).
float wreck_hold_depth(const BattleShip& ship) {
    return ship.model.sized && ship.model.surface_hull_height > 0.0f ? 0.9f * ship.model.surface_hull_height : 0.0f;
}

bool wreck_above_inspect_line(const BattleShip& ship) {
    return ship.model.sized && ship.model.surface_hull_height > 0.0f &&
           ship.motion.y + 1.1f * ship.model.surface_hull_height > 0.0f;
}

// A ship is inspectable only once it is no longer fighting.  In the stock
// game this includes a struck vessel and the interval while a sunk vessel is
// still above the waves.  We retain ships through that visual interval, so
// ``flooding.sunk`` is the authoritative equivalent of that latter state.
// The client has already performed its close-range/speed check before it
// sends CAN_ASSIGN_CREW; the listener repeats the range check below before it
// locks a target.
bool is_inspectable_wreck(const BattleShip& ship) {
    return ship.flooding.sunk || ship.struck;
}

bool may_inspect_wreck(const BattleShip& inspector, const BattleShip& target, bool battle_over = false) {
    if (inspector.scene_id == target.scene_id || is_inspectable_wreck(inspector) ||
        !is_inspectable_wreck(target)) {
        return false;
    }
    // ClientShipController.CanAssignCrew skips the distance check once the
    // countdown is BATTLE_OVER; so does the listener.
    if (battle_over) {
        return true;
    }
    const float dx = inspector.motion.x - target.motion.x;
    const float dz = inspector.motion.z - target.motion.z;
    // BaseShipController uses 1.4 times the target hull length while a ship
    // is being captured.  Leave a little room for the 20 Hz replicated
    // transform so a valid client-side prompt does not flap at the boundary.
    const float reach = std::max(20.0f, target.model.hull_length * 1.5f);
    return dx * dx + dz * dz <= reach * reach;
}

std::vector<unsigned char> make_can_assign_crew_context(unsigned char result, bool pvp,
                                                         int locking_scene_id = -1) {
    // ClientShipController.ProcessEventReceived: [result, isPvp,
    // lockingSceneId]. Result 1 opens the hold; 2 says another captain owns
    // the lock. 255 means there is no ship to name in a rejection.
    return {result, static_cast<unsigned char>(pvp ? 1 : 0),
            static_cast<unsigned char>(locking_scene_id >= 0 && locking_scene_id < 255
                                           ? locking_scene_id
                                           : 255)};
}

std::int64_t wreck_hold_for(const BattleShip& ship, const std::string& captain) {
    for (const auto& [owner, item_id] : ship.wreck_holds) {
        if (owner.size() == captain.size() &&
            std::equal(owner.begin(), owner.end(), captain.begin(),
                       [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); })) {
            return item_id;
        }
    }
    return 0;
}

std::vector<unsigned char> make_derelict_ship_items_context(const BattleShip& inspector,
                                                             const BattleShip& wreck,
                                                             std::int64_t wreck_item_id) {
    // GET_DERELICT_SHIP_ITEMS is an ASCII, semicolon-delimited response.  The
    // two ids lead the frozen client to ItemService/GetAllContainerItems,
    // which then uses normal authoritative MoveItems operations.
    const std::string message = "1;" + std::to_string(wreck_item_id) + ";" +
        std::to_string(inspector.ship_item_id) + ";" + wreck.loadout.ship_template + ";" +
        inspector.loadout.ship_template + ";" + std::to_string(wreck.scene_id) + ";" +
        std::to_string(inspector.scene_id) + ";";
    return std::vector<unsigned char>(message.begin(), message.end());
}

// Andrew's monotone chain over the HULL_COLLISION vertices, counter-clockwise.
std::vector<std::array<float, 2>> hull_footprint(const naval::ShipModel& model) {
    std::vector<std::array<float, 2>> points;
    for (const auto& mesh : model.meshes) {
        if (mesh.name != "HULL_COLLISION") {
            continue;
        }
        for (const auto& t : mesh.triangles) {
            for (int vertex = 0; vertex < 3; ++vertex) {
                points.push_back({t[vertex * 3], t[vertex * 3 + 2]});
            }
        }
    }
    std::sort(points.begin(), points.end());
    points.erase(std::unique(points.begin(), points.end()), points.end());
    if (points.size() < 3) {
        return points;
    }
    const auto turn = [](const std::array<float, 2>& o, const std::array<float, 2>& a,
                         const std::array<float, 2>& b) {
        return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0]);
    };
    std::vector<std::array<float, 2>> hull(points.size() * 2);
    std::size_t count = 0;
    for (std::size_t i = 0; i < points.size(); ++i) {
        while (count >= 2 && turn(hull[count - 2], hull[count - 1], points[i]) <= 0.0f) --count;
        hull[count++] = points[i];
    }
    for (std::size_t i = points.size() - 1, lower = count + 1; i-- > 0;) {
        while (count >= lower && turn(hull[count - 2], hull[count - 1], points[i]) <= 0.0f) --count;
        hull[count++] = points[i];
    }
    hull.resize(count - 1);
    return hull;
}

void reset_cannon_reloads(BattleShip& ship) {
    ship.reload_until.assign(ship.model.decks.size(), {});
    ship.reloading_decks_mask = std::numeric_limits<std::uint16_t>::max();
    ship.reload_paused_at.assign(ship.model.decks.size(), -1.0f);
    ship.destroyed.assign(ship.model.decks.size(), {});
    for (std::size_t deck = 0; deck < ship.model.decks.size(); ++deck) {
        ship.reload_until[deck].assign(ship.model.decks[deck].cannons.size(), 0.0f);
        ship.destroyed[deck].assign(ship.model.decks[deck].cannons.size(), false);
    }
}

bool deck_reload_enabled(const BattleShip& ship, std::size_t deck) {
    return deck < 16 && (ship.reloading_decks_mask & (std::uint16_t{1} << deck)) != 0;
}

// Every deck has its own reload clock. While its broadside is stood down the
// clock stops, which lets both the server and HUD keep the exact partial
// reload until that side is enabled again.
float deck_reload_clock(const BattleShip& ship, std::size_t deck, float game_time) {
    if (deck < ship.reload_paused_at.size() && ship.reload_paused_at[deck] >= 0.0f) {
        return ship.reload_paused_at[deck];
    }
    return game_time;
}

// One penetrating armour hit on a side: true when the side's penetrating
// damage inside the rolling window reaches the threshold (and clears it).
bool reload_shock_from_hit(std::vector<std::pair<float, float>>& hits, float base_hp, float damage,
                           float game_time, const ReloadShockRule& rule) {
    if (!(base_hp > 0.0f) || !(damage > 0.0f)) return false;
    hits.erase(std::remove_if(hits.begin(), hits.end(),
                              [&](const std::pair<float, float>& hit) {
                                  return game_time - hit.first > rule.window_seconds;
                              }),
               hits.end());
    hits.emplace_back(game_time, damage);
    float total = 0.0f;
    for (const auto& hit : hits) total += hit.second;
    if (total < base_hp * rule.damage_fraction) return false;
    hits.clear();
    return true;
}

// A deck's reload stops while its broadside is stood down (F5) and, for
// every deck, during reload shock and crew shock: the client's CanReloadCannons stops at
// ArmorCritical ("You cannot reload your guns in reload shock"; the red flag
// with three balls, flag_snake_005), and it equally refuses during crew
// shock (CrewShockCritical), so the server stops there too and the reload
// bar and the guns agree; fire shock (FireCritical 2) likewise. Loaded guns
// still fire. When a deck runs again,
// each gun still reloading at the stop is pushed back by the stop.
void update_reload_freeze(BattleShip& ship, float game_time) {
    const bool reload_shock = ship.armor_shock_until > game_time || ship.crew_shock_until > game_time ||
                              naval::fire_critical(ship.fire, ship.fire_params) >= 2;
    for (std::size_t deck = 0; deck < ship.model.decks.size() && deck < ship.reload_paused_at.size(); ++deck) {
        const bool frozen = !deck_reload_enabled(ship, deck) || reload_shock;
        float& paused_at = ship.reload_paused_at[deck];
        if (frozen && paused_at < 0.0f) {
            paused_at = game_time;
        } else if (!frozen && paused_at >= 0.0f) {
            const float paused_for = std::max(0.0f, game_time - paused_at);
            for (float& until : ship.reload_until[deck]) {
                // A cannon ready before the stop stays ready.
                if (until > paused_at) until += paused_for;
            }
            paused_at = -1.0f;
        }
    }
}

void set_reloading_decks_mask(BattleShip& ship, std::uint16_t requested, float game_time) {
    ship.reloading_decks_mask = requested;
    update_reload_freeze(ship, game_time);
}

std::vector<unsigned char> make_reloading_decks_mask_context(std::uint16_t mask) {
    return {static_cast<unsigned char>(mask & 0xff), static_cast<unsigned char>(mask >> 8)};
}

void init_rigging(BattleShip& ship) {
    const std::size_t sails = ship.model.sails.size();
    const naval::ModuleSlot* sail_module = naval::find_module(ship.loadout, "SAIL");
    const float base = sail_module != nullptr && sails > 0 ? sail_module->base_hp / sails : 0.0f;
    const float ratio = naval::module_ratio(ship.loadout, "SAIL");
    ship.sail_base_hp.assign(sails, base);
    ship.sail_hp.assign(sails, base * ratio);
    ship.sail_stamp.assign(sails, 0);
    ship.sail_dirty.assign(sails, false);
    ship.sail_gone.assign(sails, false);
    const naval::ModuleSlot* mast_module = naval::find_module(ship.loadout, "MAST");
    ship.section_hp.assign(ship.model.sections.size(), 0.0f);
    ship.section_down.assign(ship.model.sections.size(), false);
    for (std::size_t index = 0; index < ship.model.sections.size(); ++index) {
        if (mast_module != nullptr) {
            ship.section_hp[index] = naval::slot_attribute_or(
                ship.loadout, ship.modifiers, mast_module->slot_id,
                ship.model.sections[index].hp_attribute, 0.0f);
        }
    }
}

// The SAIL module's hit points follow its sails.
void sync_sail_module(BattleShip& ship) {
    if (naval::ModuleSlot* module = naval::find_module(ship.loadout, "SAIL")) {
        float total = 0.0f;
        for (float hp : ship.sail_hp) total += hp;
        if (!ship.sail_hp.empty()) module->current_hp = total;
    }
}

constexpr int kMastTypeJib = 2;  // BaseMast MAST_TYPE

// Per ClientShip mast: what is left of its sails. Hypothesis: a mast's sail
// force scales with it (the SAIL module's SHIP_MAX_SPEED is permanent, so
// ShipInstance does not scale speed by sail damage).
// Into `current`, with `base` as working space: both keep their storage
// from step to step.
void mast_health(const BattleShip& ship, std::vector<float>& current, std::vector<float>& base) {
    current.assign(ship.model.masts.size(), 0.0f);
    base.assign(ship.model.masts.size(), 0.0f);
    for (std::size_t index = 0; index < ship.model.sails.size(); ++index) {
        const auto mast = static_cast<std::size_t>(ship.model.sails[index].mast);
        if (mast < current.size()) {
            current[mast] += ship.sail_hp[index];
            base[mast] += ship.sail_base_hp[index];
        }
    }
    for (std::size_t mast = 0; mast < current.size(); ++mast) {
        current[mast] = base[mast] > 0.0f ? current[mast] / base[mast] : 1.0f;
        // New catalogs retain BaseSail.bIsRotatableSail and apply DEPOWER
        // per sail in nostalgia_sail_forces.  Preserve the older jib-only
        // fallback for legacy extracted catalogs.
        if (ship.depower_sails && ship.model.masts[mast].sails.empty() &&
            ship.model.masts[mast].type == kMastTypeJib) {
            current[mast] = 0.0f;
        }
    }
}

std::vector<float> mast_health(const BattleShip& ship) {
    std::vector<float> current, base;
    mast_health(ship, current, base);
    return current;
}

naval::SailForceBonuses sail_force_bonuses(const BattleShip& ship) {
    static const std::string main = "MAST_PHYSICS_MAIN_SAIL_FORCE_BONUS";
    static const std::string spanker = "MAST_PHYSICS_SPANKER_SAIL_FORCE_BONUS";
    static const std::string jib = "MAST_PHYSICS_JIB_SAIL_FORCE_BONUS";
    return {
        naval::ship_attribute_or(ship.loadout, ship.modifiers, main, 0.0f),
        naval::ship_attribute_or(ship.loadout, ship.modifiers, spanker, 0.0f),
        naval::ship_attribute_or(ship.loadout, ship.modifiers, jib, 0.0f),
    };
}

// A mast section at zero falls with every section above it
// (ClientDestructionSection.TopSectionID). Its sails go with it: a sail
// belongs to the real mast whose sections stand nearest it fore and aft, and
// is lost when it sits above the fallen section's centre. Returns the
// ClientMastDestructionVC ids for SECTION_DESTROY and fills `lost_sails`.
std::vector<unsigned char> fell_section(BattleShip& ship, int section, std::vector<int>& lost_sails) {
    std::vector<unsigned char> ids;
    const auto& sections = ship.model.sections;
    const int mast = sections[section].mast;
    const float cut = sections[section].centre[1];
    for (int index = section; index >= 0; index = sections[index].above) {
        if (ship.section_down[index]) break;
        ship.section_down[index] = true;
        ship.section_hp[index] = 0.0f;
        if (sections[index].destruction_id >= 0) {
            ids.push_back(static_cast<unsigned char>(sections[index].destruction_id));
        }
    }
    for (std::size_t sail = 0; sail < ship.model.sails.size(); ++sail) {
        const auto& ref = ship.model.sails[sail];
        int nearest = -1;
        float nearest_dz = 0.0f;
        for (const auto& candidate : sections) {
            const float dz = std::fabs(candidate.centre[2] - ref.centre[2]);
            if (nearest < 0 || dz < nearest_dz) {
                nearest = candidate.mast;
                nearest_dz = dz;
            }
        }
        if (nearest == mast && ref.centre[1] >= cut && !ship.sail_gone[sail]) {
            ship.sail_hp[sail] = 0.0f;
            ship.sail_gone[sail] = true;
            lost_sails.push_back(static_cast<int>(sail));
        }
    }
    sync_sail_module(ship);
    return ids;
}

// Each deck starts loaded with its cannon's CANNON_BULLET_TYPE_1
// (WeaponManager.LoadWeaponManagerData).
void load_deck_ammo(BattleShip& ship, const naval::CombatTables& tables) {
    ship.deck_ammo.assign(ship.model.decks.size(), nullptr);
    for (std::size_t deck = 0; deck < ship.model.decks.size(); ++deck) {
        const naval::ModuleSlot* module = naval::find_module(ship.loadout, ship.model.decks[deck].slot_name);
        const int type = module != nullptr && !module->bullet_types.empty() ? module->bullet_types.front() : 0;
        if (type >= 0 && static_cast<std::size_t>(type) < tables.projectiles.size()) {
            ship.deck_ammo[deck] = &tables.projectiles[static_cast<std::size_t>(type)];
        }
    }
}

bool sync_crew_skills(BattleShip& ship);

// Combat state that needs the combat tables and global variables: loaded
// ammunition and flooding parameters.
void prepare_ship(BattleShip& ship, const naval::CombatTables& tables, const naval::AttributeMap& globals) {
    load_deck_ammo(ship, tables);
    ship.flood_params = naval::flooding_params(ship.loadout, ship.modifiers, globals);
    ship.flood_params.hold_depth = wreck_hold_depth(ship);
    ship.flooding = naval::FloodingState{};
    ship.holes_sent = {};
    ship.flooded_mask = 0;
    ship.flooding_info = 0;
    ship.fire_params = naval::fire_params(ship.loadout, ship.modifiers, globals);
    for (const auto& mesh : ship.internal) {
        if (mesh.name != "POWDER") continue;
        for (const auto& triangle : mesh.triangles) {
            for (int corner = 0; corner < 3; ++corner) {
                ship.fire_params.powder.push_back({triangle[corner * 3], triangle[corner * 3 + 1], triangle[corner * 3 + 2]});
            }
        }
    }
    if (!ship.fire_params.powder.empty()) {
        for (const auto& vertex : ship.fire_params.powder) {
            for (int axis = 0; axis < 3; ++axis) ship.fire_params.powder_centre[axis] += vertex[axis];
        }
        for (auto& axis : ship.fire_params.powder_centre) axis /= static_cast<float>(ship.fire_params.powder.size());
    }
    ship.fire = naval::FireState{};
    ship.fire_sent = 0;
    ship.aim = {};
    ship.gun_aim = {};
    // Sailing (6) and Gunnery (7) start enabled.  The other two priorities
    // remain opt-in.  Current HP is the authoritative active flag in the
    // ShipInstance sent during spawn.
    for (int skill = 1; skill <= kCrewSkills; ++skill) {
        if (naval::ModuleSlot* module = naval::find_module(ship.loadout, "CREW_SKILL_" + std::to_string(skill))) {
            module->current_hp = skill <= 2 ? module->base_hp : 0.0f;
        }
    }
    ship.crew_focus = 1u | 2u;
    sync_crew_skills(ship);
    ship.crew_focus_changed_at = -1.0f;
    ship.single_shot_due = 0.0f;
    ship.aim_gaps.clear();
    ship.aim_misses.clear();
    ship.repairs = naval::RepairState{};
    ship.repair_status = 0;
    const naval::ModuleSlot* crew = naval::find_module(ship.loadout, "CREW");
    ship.initial_crew = crew != nullptr ? crew->current_hp : 0.0f;
    ship.base_turning_attribute = naval::ship_attribute_or(ship.loadout, ship.modifiers, "SHIP_TURNING_SPEED", 0.0f);
    ship.bot_next_think = ship.bot_next_ammo_change = 0.0f;
    ship.bot_mode = 0;
    ship.bot_yaw_side = 0;
    ship.bot_mode_until = ship.bot_next_yaw = ship.bot_steady_until = ship.bot_next_trace = 0.0f;
    ship.bot_has_station = false;
    ship.bot_bracing = false;
    ship.bot_brace_direction = 0.0f;
    ship.bot_escaping = false;
    ship.bot_escape_heading = ship.bot_escape_until = 0.0f;
    ship.touching_for = 0.0f;
    ship.bot_breaking_away = false;
    ship.bot_break_drive = ship.bot_break_turn = 0;
    ship.bot_break_since = ship.bot_break_until = ship.bot_break_clear_by = 0.0f;
    ship.bot_range = 0.0f;
    ship.bot_habits = false;
    ship.bot_range_factor = ship.bot_yaw_cooldown_factor = 1.0f;
    ship.bot_skill = 0.0f;
    ship.bot_falling_back = false;
    ship.bot_next_deck_change = 0.0f;
    ship.broadsides = ship.shells = ship.shells_hull = ship.shells_sail = 0;
    ship.mate_distance_sum = 0.0f;
    ship.mate_distance_samples = 0;
    ship.aground_seconds = 0.0f;
    ship.aground_since = -1.0f;
}

// `ShipLoadout.motion` is the preset's cached baseline.  External modules
// are applied after that cache is built, so scale each supported handling
// component from ShipInstance's attribute engine before every movement step.
// Into `stats`: assigned over a ShipStats kept from an earlier step, its
// seven curves reuse their storage (a fresh one allocates each of them).
void effective_motion(const BattleShip& ship, naval::ShipStats& stats) {
    stats = ship.loadout.motion;
    // The names are built once: most are longer than a short string, so a
    // literal would allocate a std::string on every lookup.
    using Field = float naval::ShipStats::*;
    static const std::pair<std::string, Field> scaled[] = {
        {"SHIP_MAX_SPEED", &naval::ShipStats::max_speed_mps},
        {"SHIP_ACCELERATION", &naval::ShipStats::acceleration},
        {"SHIP_DEACCELERATION_MULTIPLIER", &naval::ShipStats::deceleration_multiplier},
        {"SHIP_TURNING_SPEED", &naval::ShipStats::turning_speed_deg},
        {"SHIP_TURNING_ACCELERATION_TIME", &naval::ShipStats::rudder_time},
        {"SHIP_TURNING_SPEED_RHEAS", &naval::ShipStats::turning_speed_rheas_deg},
        {"SHIP_TURNING_ACCELERATION_TIME_RHEAS", &naval::ShipStats::turning_acceleration_rheas},
        {"RUDDER_HALFTURN_TIME", &naval::ShipStats::rudder_half_turn_time},
        {"SAIL_RISING_SPEED", &naval::ShipStats::sail_rising_speed},
        {"SAIL_DECREASING_SPEED", &naval::ShipStats::sail_decreasing_speed},
        {"SHIP_MAX_ROLL_ANGLE", &naval::ShipStats::max_roll_angle},
        {"SHIP_STAYSAILS_DRIFT", &naval::ShipStats::staysails_drift},
        {"SHIP_SPEED_YARD_POWER_MODIFIER", &naval::ShipStats::speed_yard_power_modifier},
    };
    static const std::string acceleration_modifier = "SHIP_ACCELERATION_MODIFIER";
    static const std::string deceleration_modifier = "SHIP_DECELERATION_MODIFIER";
    static const std::string heel_degrees = "PERK_HEEL_DEGREES_MODIFIER";
    for (const auto& [attribute, field] : scaled) {
        // Without and with the ship's modifiers, from one pass.
        float base = 0.0f, effective = 0.0f;
        naval::ship_attribute_with_base(ship.loadout, ship.modifiers, attribute, base, effective);
        if (std::fabs(base) <= 1e-5f) continue;
        stats.*field *= std::max(0.0f, effective / base);
    }
    // Officer manoeuvring perks use these direct ship modifiers rather than
    // altering a base module attribute.
    stats.acceleration *= std::max(0.0f, 1.0f +
        naval::ship_attribute_or(ship.loadout, ship.modifiers, acceleration_modifier, 0.0f));
    stats.deceleration_multiplier *= std::max(0.0f, 1.0f +
        naval::ship_attribute_or(ship.loadout, ship.modifiers, deceleration_modifier, 0.0f));
    // Seamanship perks are a direct number of degrees, rather than a
    // modifier to the hull's SHIP_MAX_ROLL_ANGLE attribute.
    stats.max_roll_angle = std::max(0.0f, stats.max_roll_angle +
        naval::ship_attribute_or(ship.loadout, ship.modifiers, heel_degrees, 0.0f));
}

// A leaking ship's handling, for its repairs (step_flooding_all): the one
// this step's movement worked out (`step_stats`), while `fresh` says nothing
// has changed its modules since; else worked out again into `scratch`.
const naval::ShipStats& leak_repair_motion(const BattleShip& ship, std::size_t index,
                                           const std::vector<naval::ShipStats>& step_stats,
                                           const std::vector<bool>& fresh, naval::ShipStats& scratch) {
    if (fresh.size() == step_stats.size() && index < fresh.size() && fresh[index]) return step_stats[index];
    effective_motion(ship, scratch);
    return scratch;
}



// The gunnery trims on every gun deck: the server's own dispersion and the
// slot modifiers the client applies to the same attributes.
void apply_gunnery_trims(naval::ShipLoadout& loadout, float flight_scale, float dispersion_scale) {
    loadout.slot_modifiers.clear();
    const int fly_time = naval::attribute_index("CANNON_FORWARD_FLY_TIME");
    const int horizontal = naval::attribute_index("CANNON_DISPERSION_PER100M");
    const int vertical = naval::attribute_index("CANNON_DISPERSION_VERTICAL_PER100M");
    for (naval::ModuleSlot& module : loadout.modules) {
        if (module.slot_name.rfind("DECK_", 0) != 0 || module.cannon_firepower <= 0.0f) continue;
        if (flight_scale != 1.0f) {
            module.cannon_forward_fly_time *= flight_scale;
            if (fly_time >= 0) {
                loadout.slot_modifiers.push_back({module.slot_id, fly_time, 0.0f, flight_scale - 1.0f});
            }
        }
        if (dispersion_scale != 1.0f) {
            module.cannon_dispersion_per100m *= dispersion_scale;
            module.cannon_dispersion_vertical_per100m *= dispersion_scale;
            if (horizontal >= 0) {
                loadout.slot_modifiers.push_back({module.slot_id, horizontal, 0.0f, dispersion_scale - 1.0f});
            }
            if (vertical >= 0) {
                loadout.slot_modifiers.push_back({module.slot_id, vertical, 0.0f, dispersion_scale - 1.0f});
            }
        }
    }
}

// Loads a preset's loadout (Database) and its hull (ship catalog) into `ship`,
// leaving scene id, name, team and position to the caller.
bool load_battle_ship(const std::string& database, const std::string& ship_data,
                      const std::string& preset, BattleShip& ship, std::string& error,
                      const std::string& combat_data = std::string()) {
    naval::ShipLoadout loadout;
    naval::ShipModel model;
    // Parsed once per preset (design_data.h), like its colliders below.
    if (!naval::load_preset_ship(database, ship_data, preset, loadout, model, error)) {
        return false;
    }
    loadout.wave = naval::wave_pitching_stats(model);
    ship.footprint = hull_footprint(model);
    ship.sail_reference = naval::reference_sail_force(model);
    ship.yards = naval::YardState{};
    ship.internal.clear();
    if (!combat_data.empty()) {
        ship.muzzles = naval::load_muzzles(combat_data, error);
        if (ship.muzzles == nullptr) return false;
        std::string internal_error;
        if (!naval::load_internal_colliders(combat_data, loadout.visual_name, ship.internal,
                                            internal_error) &&
            !naval::load_internal_colliders(combat_data, loadout.ship_template, ship.internal,
                                            internal_error)) {
            std::cerr << "No internal colliders for " << preset << " (" << internal_error
                      << "): hits will not reach its decks\n";
        }
    }
    ship.loadout = std::move(loadout);
    ship.model = std::move(model);
    ship.collider_radius = ship.footprint_radius = ship.reach.bow = -1.0f;
    reset_cannon_reloads(ship);
    init_rigging(ship);
    return true;
}

// The retired client predates several live ship presets.  Keep the current
// loadout, weapons and damage slots as the battle source of truth, then overlay
// only navigation inputs where its visual and mast layout are compatible.
// A newer hull still sails with the selected force integrator and its current
// prefab inputs instead of refusing the entire roster.
// tools/nostalgia_donors.py: the retired hull of the same rate whose sailing
// values a live hull without a retired counterpart borrows.
std::string nostalgia_donor(const Config& config, const std::string& preset) {
    std::ifstream donors(config.nostalgia_ship_data + "/donors.tsv");
    std::string line;
    while (std::getline(donors, line)) {
        std::istringstream fields(line);
        std::string live, donor;
        if (std::getline(fields, live, '\t') && std::getline(fields, donor, '\t') && live == preset) {
            return donor;
        }
    }
    return {};
}

// The retired navigation-only values, sail rates included: the retired hulls
// make sail faster than they shorten it (vanilla's live Database has both
// equal). The live hull keeps its own vanilla speed, turning, acceleration
// and masts.
void copy_retired_navigation(naval::ShipStats& live, const naval::ShipStats& retired) {
    live.use_new_inertia = retired.use_new_inertia;
    live.physics_acc_extra_force_mps = retired.physics_acc_extra_force_mps;
    live.physics_acc_extra_force_b_mps = retired.physics_acc_extra_force_b_mps;
    live.physics_dec_extra_force_mps = retired.physics_dec_extra_force_mps;
    live.physics_dec_extra_force_b_mps = retired.physics_dec_extra_force_b_mps;
    live.physics_acc_coef = retired.physics_acc_coef;
    live.physics_dec_coef = retired.physics_dec_coef;
    live.physics_acc_coef_curve = retired.physics_acc_coef_curve;
    live.physics_dec_coef_curve = retired.physics_dec_coef_curve;
    live.turning_curve = retired.turning_curve;
    live.turning_speed_influence_curve = retired.turning_speed_influence_curve;
    live.turning_speed_influence_effect_curve = retired.turning_speed_influence_effect_curve;
    live.rolling_curve = retired.rolling_curve;
    live.turning_speed_rheas_deg = retired.turning_speed_rheas_deg;
    live.turning_acceleration_rheas = retired.turning_acceleration_rheas;
    live.rudder_half_turn_time = retired.rudder_half_turn_time;
    live.sail_rising_speed = retired.sail_rising_speed;
    live.sail_decreasing_speed = retired.sail_decreasing_speed;
    live.max_roll_angle = retired.max_roll_angle;
    live.staysails_drift = retired.staysails_drift;
    live.speed_yard_power_modifier = retired.speed_yard_power_modifier;
}

// The overlay from the table: the same three cases as the direct path below.
void apply_nostalgia_navigation(const Config& config, const std::string& preset, BattleShip& ship) {
    if (!config.nostalgia_sailing || !config.nostalgia) return;
    const naval::NostalgiaTable& table = *config.nostalgia;
    const auto own = table.hulls.find(preset);
    if (own == table.hulls.end() || !own->second.has_model) {
        const auto donor = table.donors.find(preset);
        const auto donor_hull = donor == table.donors.end() ? table.hulls.end() : table.hulls.find(donor->second);
        if (donor_hull != table.hulls.end()) {
            copy_retired_navigation(ship.loadout.motion, donor_hull->second.motion);
            std::cerr << "Nostalgia navigation for " << preset << " borrowed from same-rate "
                      << donor->second << "\n";
            return;
        }
        std::cerr << "Nostalgia navigation fallback for " << preset << ": no retired hull"
                  << (donor == table.donors.end() ? "; no same-rate donor" : "; donor " + donor->second + " missing")
                  << "; retaining current hull inputs\n";
        return;
    }
    const naval::RetiredHull& retired = own->second;
    if (retired.visual_name != ship.loadout.visual_name || retired.masts.size() != ship.model.masts.size()) {
        copy_retired_navigation(ship.loadout.motion, retired.motion);
        std::cerr << "Nostalgia navigation for " << preset
                  << ": retired mast layout differs; live masts with retired sailing values\n";
        return;
    }
    ship.model.masts = retired.masts;
    ship.loadout.motion = retired.motion;
    ship.loadout.rhea_turn_speed = retired.rhea_turn_speed;
    ship.loadout.spanker_turn_speed = retired.spanker_turn_speed;
}

// Promod's own heel limits, over the retired data (which stays as it was in
// the table). The retired Endymion has 37 degrees, the most of any hull, and
// leaned twice as far as the other big frigates; Diana, Trincomalee and
// Indefatigable have 20.
void apply_promod_heel_limits(const Config& config, const std::string& preset, BattleShip& ship) {
    if (!config.nostalgia_sailing) return;
    if (preset == "Endymion") ship.loadout.motion.max_roll_angle = 20.0f;
}

// The original overlay straight from the retired Database and ship catalog;
// --check-nostalgia-table compares it with the table on every hull.
void apply_nostalgia_navigation_direct(const Config& config, const std::string& preset, BattleShip& ship) {
    naval::ShipLoadout retired_loadout;
    naval::ShipModel retired_model;
    std::string retired_error;
    if (!naval::load_ship_loadout(config.nostalgia_database, preset, retired_loadout, retired_error) ||
        !naval::load_loadout_model(config.nostalgia_ship_data, retired_loadout, retired_model, retired_error)) {
        const std::string donor = nostalgia_donor(config, preset);
        naval::ShipLoadout donor_loadout;
        std::string donor_error;
        if (!donor.empty() &&
            naval::load_ship_loadout(config.nostalgia_database, donor, donor_loadout, donor_error)) {
            copy_retired_navigation(ship.loadout.motion, donor_loadout.motion);
            std::cerr << "Nostalgia navigation for " << preset << " borrowed from same-rate "
                      << donor << "\n";
            return;
        }
        std::cerr << "Nostalgia navigation fallback for " << preset << ": " << retired_error
                  << (donor.empty() ? "; no same-rate donor" : "; donor " + donor + ": " + donor_error)
                  << "; retaining current hull inputs\n";
        return;
    }
    if (retired_loadout.visual_name != ship.loadout.visual_name ||
        retired_model.masts.size() != ship.model.masts.size()) {
        // The retired hull's own values still apply; only its masts differ.
        copy_retired_navigation(ship.loadout.motion, retired_loadout.motion);
        std::cerr << "Nostalgia navigation for " << preset
                  << ": retired mast layout differs; live masts with retired sailing values\n";
        return;
    }
    // BaseSail state, mast curves and force weights are navigation-only.  The
    // live decks/colliders/sail references stay in place for combat syncs.
    ship.model.masts = std::move(retired_model.masts);
    ship.loadout.motion = std::move(retired_loadout.motion);
    ship.loadout.rhea_turn_speed = retired_loadout.rhea_turn_speed;
    ship.loadout.spanker_turn_speed = retired_loadout.spanker_turn_speed;
}

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

Vec3 operator+(Vec3 left, Vec3 right) {
    return {left.x + right.x, left.y + right.y, left.z + right.z};
}

Vec3 operator-(Vec3 left, Vec3 right) {
    return {left.x - right.x, left.y - right.y, left.z - right.z};
}

Vec3 operator*(Vec3 value, float scale) {
    return {value.x * scale, value.y * scale, value.z * scale};
}

// Return the first point along a projectile segment that enters the actual
// simulated water surface, or -1 when the segment stays above it.  The ocean
// grid is sub-metre (level1SUN_PVE: about 0.49 m x 0.65 m), while a ball can
// travel tens of metres in one 20 Hz simulation tick.  Sampling each half-cell
// and then bisecting the first crossing prevents a ball from travelling under
// a crest and striking a hull on the far side.
float first_water_crossing(Vec3 from, Vec3 to, const naval::WaterSim& water) {
    return naval::first_water_crossing(from.x, from.y, from.z, to.x, to.y, to.z, water);
}

float dot(Vec3 left, Vec3 right) {
    return left.x * right.x + left.y * right.y + left.z * right.z;
}

float length_xz(Vec3 value) {
    return std::sqrt(value.x * value.x + value.z * value.z);
}

Vec3 normalized_xz(Vec3 value) {
    const float length = length_xz(value);
    return length > 1e-5f ? Vec3{value.x / length, 0.0f, value.z / length}
                          : Vec3{0.0f, 0.0f, 1.0f};
}

Vec3 rotate_y(Vec3 value, float degrees) {
    const float radians = degrees * 3.14159265358979323846f / 180.0f;
    const float cosine = std::cos(radians);
    const float sine = std::sin(radians);
    return {value.x * cosine + value.z * sine, value.y,
            -value.x * sine + value.z * cosine};
}

// Ship space to world, as Quaternion.Euler(pitch, heading, roll) applies it:
// Z (roll), then X (pitch), then Y (heading).
// The sea a hull floats on, at world (x, z): the plane of its own wave
// float (float_ship's lagged, averaged probes: height, pitch and roll), not
// the instantaneous wave there. Leaks use the same moving plane. The ocean
// is the client's own and deterministic, so
// any client can compute the wave at a point; the float plane moves slowly
// with the whole hull, so timing a shot to a passing crest gains nothing.
float hull_sea_height(const BattleShip& ship, float x, float z) {
    const float radians = ship.motion.heading_deg * 3.14159265358979f / 180.0f;
    const float forward_x = std::sin(radians), forward_z = std::cos(radians);
    const float dx = x - ship.motion.x, dz = z - ship.motion.z;
    const float forward = dx * forward_x + dz * forward_z;
    const float right = dx * forward_z - dz * forward_x;
    constexpr float kDegrees = 3.14159265358979f / 180.0f;
    // float_ship: pitch is the stern's rise over the bow's, roll starboard's over port's.
    return ship.wave.height - forward * std::tan(ship.wave.pitch_deg * kDegrees) +
        right * std::tan(ship.wave.roll_deg * kDegrees);
}

// A hit's leak test adds a server-drawn error of this much (1 sigma, metres)
// to that sea, so whether a hit near the waterline leaks is the server's own
// roll, which no client can know in advance.
constexpr float kLeakSeaJitter = 0.15f;

Vec3 ship_point_to_world(const naval::ShipMotion& motion, Vec3 local) {
    constexpr float kDegreesToRadians = 3.14159265358979323846f / 180.0f;
    const float roll = motion.roll_deg * kDegreesToRadians;
    const float pitch = motion.pitch_deg * kDegreesToRadians;
    Vec3 value{local.x * std::cos(roll) - local.y * std::sin(roll),
               local.x * std::sin(roll) + local.y * std::cos(roll), local.z};
    value = {value.x, value.y * std::cos(pitch) - value.z * std::sin(pitch),
             value.y * std::sin(pitch) + value.z * std::cos(pitch)};
    value = rotate_y(value, motion.heading_deg);
    return value + Vec3{motion.x, motion.y, motion.z};
}

struct CannonProfile {
    float speed = 0.0f;
    float forward_fly_time = 0.0f;
    float forward_speed_boost = 1.0f;
    float gravity_multiplier = 1.0f;
    float reload_seconds = 1.0f;
    float basic_damage = 1.0f;
    std::string cannon_name;
};

bool has_suffix(const std::string& value, const char* suffix) {
    const std::size_t suffix_length = std::strlen(suffix);
    return value.size() >= suffix_length &&
        value.compare(value.size() - suffix_length, suffix_length, suffix) == 0;
}

bool slot_matches_side(const std::string& slot_name, unsigned char side) {
    switch (side) {
        case 0: return slot_name == "DECK_FRONT";
        case 1: return has_suffix(slot_name, "_RIGHT");
        case 2: return has_suffix(slot_name, "_LEFT");
        case 3: return slot_name == "DECK_BACK";
        case 4: return slot_name.find("CENTRAL") != std::string::npos;
        default: return false;
    }
}

const naval::ModuleSlot* find_slot(const naval::ShipLoadout& loadout,
                                   const std::string& slot_name) {
    for (const auto& module : loadout.modules) {
        if (module.slot_name == slot_name) {
            return &module;
        }
    }
    return nullptr;
}

// A prefab deck holds real guns only while its slot has an installed, intact
// cannon module (the client's bContainsActualCannons).
const naval::ModuleSlot* armed_deck_module(const BattleShip& ship,
                                           const naval::DeckLayoutDeck& deck) {
    const naval::ModuleSlot* module = find_slot(ship.loadout, deck.slot_name);
    return module != nullptr && module->current_hp > 0.0f && module->cannon_firepower > 0.0f
        ? module
        : nullptr;
}

// ServerShipController.CheckDecksFlooding (retired server, once a second):
// only broadside decks flood. Per side, the sea height (+0.3 m) is sampled
// under the first and last gun of that side's first armed deck; an armed
// deck of that side is flooded while both its first and its last gun stand
// below those heights, in world space, so the hull's settling, heel and the
// waves all count. Bow and stern chasers never flood.
std::uint32_t flooded_decks_in_world(const BattleShip& ship, const naval::WaterSim& water) {
    std::uint32_t mask = 0;
    for (const std::uint8_t side : {std::uint8_t{2}, std::uint8_t{1}}) {  // left, right
        bool sampled = false;
        float first_height = 0.0f;
        float last_height = 0.0f;
        for (std::size_t index = 0; index < ship.model.decks.size() && index < 32; ++index) {
            const auto& deck = ship.model.decks[index];
            if (deck.side != side || deck.cannons.empty() || armed_deck_module(ship, deck) == nullptr) continue;
            const auto& front = deck.cannons.front();
            const auto& back = deck.cannons.back();
            const Vec3 first = ship_point_to_world(ship.motion, {front.x, front.y, front.z});
            const Vec3 last = ship_point_to_world(ship.motion, {back.x, back.y, back.z});
            if (!sampled) {
                first_height = water.height_at(first.x, first.z) + 0.3f;
                last_height = water.height_at(last.x, last.z) + 0.3f;
                sampled = true;
            }
            if (first.y < first_height && last.y < last_height) {
                mask |= std::uint32_t{1} << index;
            }
        }
    }
    return mask;
}

CannonProfile cannon_profile_for_module(const BattleShip& ship, const naval::ModuleSlot& module) {
    const auto attribute = [&](const char* name, float fallback) {
        return naval::slot_attribute_or(ship.loadout, ship.modifiers, module.slot_id, name, fallback);
    };
    const float loss = std::clamp(attribute("CANNON_FORWARD_FIREPOWER_LOSS",
                                            module.cannon_forward_firepower_loss), 0.0f, 0.95f);
    CannonProfile result;
    result.speed = attribute("CANNON_FIREPOWER", module.cannon_firepower) * (1.0f - loss);
    result.forward_fly_time = std::max(0.0f, attribute("CANNON_FORWARD_FLY_TIME", module.cannon_forward_fly_time));
    result.forward_speed_boost = 1.0f / std::max(1.0f - loss, 0.001f);
    result.gravity_multiplier = std::max(0.01f, attribute("CANNON_GRAVITY_MULTIPLIER", module.cannon_gravity_multiplier));
    result.reload_seconds = std::max(1.0f, attribute("CANNON_RELOAD_TIME", module.cannon_reload_seconds));
    result.basic_damage = std::max(1.0f, attribute("CANNON_BASIC_DAMAGE", module.cannon_basic_damage));
    result.cannon_name = module.template_name;
    return result;
}

// The deck's gun with its loaded projectile: ProjectileTrajectoryData for the
// cannon type scales firepower, forward fly time and loss, and gravity; the
// projectile's reloadMultiplier scales the reload
// (WeaponManager.LoadDeckProjectileDependentParameters / LoadDeckReloadParameters).
// `loaded`: with this projectile instead.
CannonProfile deck_cannon_profile(const BattleShip& ship, std::size_t deck, const naval::ProjectileType* loaded = nullptr) {
    const naval::ModuleSlot* module = armed_deck_module(ship, ship.model.decks[deck]);
    if (module == nullptr) {
        return CannonProfile{};
    }
    CannonProfile result = cannon_profile_for_module(ship, *module);
    const naval::ProjectileType* ammo = loaded != nullptr ? loaded : deck < ship.deck_ammo.size() ? ship.deck_ammo[deck] : nullptr;
    if (ammo != nullptr) {
        if (const naval::ProjectileTrajectory* trajectory = ammo->trajectory_for(module->cannon_type)) {
            const float base_firepower = naval::slot_attribute_or(
                ship.loadout, ship.modifiers, module->slot_id, "CANNON_FIREPOWER", module->cannon_firepower);
            const float base_loss = naval::slot_attribute_or(
                ship.loadout, ship.modifiers, module->slot_id, "CANNON_FORWARD_FIREPOWER_LOSS",
                module->cannon_forward_firepower_loss);
            const float loss = std::clamp(base_loss * trajectory->firepower_loss, 0.0f, 0.95f);
            result.speed = base_firepower * trajectory->firepower * (1.0f - loss);
            result.forward_speed_boost = 1.0f / std::max(1.0f - loss, 0.001f);
            result.forward_fly_time *= trajectory->fly_time;
            result.gravity_multiplier *= trajectory->gravity;
        }
        result.reload_seconds *= ammo->reload;
    }
    if (ship.model.decks[deck].side == 4) {
        result.reload_seconds *= std::max(0.001f, 1.0f + naval::ship_attribute_or(
            ship.loadout, ship.modifiers, "PERK_MORTAR_RELOAD_TIME_MODIFIER", 0.0f));
    }
    return result;
}

CannonProfile cannon_profile_for_side(const BattleShip& ship, unsigned char side) {
    const naval::ModuleSlot* selected = nullptr;
    for (const auto& module : ship.loadout.modules) {
        if (!slot_matches_side(module.slot_name, side) || module.current_hp <= 0.0f ||
            module.cannon_firepower <= 0.0f) {
            continue;
        }
        if (selected == nullptr || module.cannon_firepower > selected->cannon_firepower) {
            selected = &module;
        }
    }
    return selected == nullptr ? CannonProfile{} : cannon_profile_for_module(ship, *selected);
}

struct BattleProjectile {
    int shooter = 0;  // index of the firing ship
    int unique_shot_id = 0;
    int unique_bullet_id = 0;
    std::uint8_t deck_index = 0;
    std::uint8_t cannon_index = 0;
    std::uint8_t bullet_id = 0;
    std::uint8_t fire_mode = 0;
    const naval::ProjectileType* projectile = nullptr;  // from the combat tables
    Vec3 position;
    Vec3 origin;  // muzzle position at launch: penetration falls with distance from it
    Vec3 speed;
    float forward_fly_time = 0.0f;
    float forward_speed_boost = 1.0f;
    float gravity_multiplier = 1.0f;
    float damage = 0.0f;
    // The salvo's FIRE time: FIRE_BULLET's Time and BULLETS_HIT's TimeStamp.
    // The client's shooting log groups one line per salvo by that stamp
    // (ShootLoggerGUI.GetMessage), as WeaponManager gives every bullet of a
    // FireCannons call the same Time.
    float fire_time = 0.0f;
    bool play_separate_audio = false;
    float age = 0.0f;
    std::string cannon_name;
    // Sails a ball has already torn through; it keeps flying past them.
    std::vector<std::string> sails_hit;
    // Everything this ball did, reported once when it stops or falls: the
    // client logs and sounds one hit per BULLETS_HIT, so a ball tearing
    // three sails must not count as three hits.
    bool has_hit = false;
    naval::HitResult hit_result;
    int hit_scene = -1;
    Vec3 hit_at;
    unsigned char hit_slot = 0;
    std::string hit_zone;
};

void stop_server(int) {
    keep_running = false;
}

// Ends this battle server when the process that started it is gone. A lobby
// that crashes (or is killed) gives its battle server no word, and an orphan
// keeps the battle's UDP port, so the lobby started again cannot open its
// next battle. Windows: the lobby's job object ends it instead.
void exit_with_parent() {
#ifndef _WIN32
    const pid_t parent = getppid();
    if (parent <= 1) return;  // started by init or a container's first process
    std::thread([parent] {
        while (keep_running) {
            if (getppid() != parent) {
                std::cerr << "The server that started this battle server is gone; stopping\n";
                keep_running = false;
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    }).detach();
#endif
}

using naval::wire::append_7bit_int;
using naval::wire::append_dotnet_string;
using naval::wire::append_f32;
using naval::wire::append_i16;
using naval::wire::append_i32;
using naval::wire::append_i64;
using naval::wire::append_u16;
using naval::wire::append_u32;
using naval::wire::read_f32;
using naval::wire::read_i32;

void append_packed_limited_ushort(
    std::vector<unsigned char>& output, std::int32_t value) {
    if (value < 0 || value > 16383) {
        std::cerr << "Packed UInt16 value out of range\n";
        std::exit(2);
    }
    if (value <= 127) {
        output.push_back(static_cast<unsigned char>(value));
        return;
    }
    output.push_back(static_cast<unsigned char>((value & 0x7f) | 0x80));
    output.push_back(static_cast<unsigned char>((value >> 7) & 0x7f));
}

// Archive.SerializeFloat2Bytes: rounded Int16 count of `unit`.
void append_float_2bytes(
    std::vector<unsigned char>& output, float value, float unit) {
    const long scaled = std::clamp(std::lround(value / unit), -32768L, 32767L);
    append_i16(output, static_cast<std::int16_t>(scaled));
}

// Archive.SerializeFloat3Bytes: magnitude byte with sign bit 0x80, then the
// low UInt16 of the rounded count of `unit`.
void append_float_3bytes(
    std::vector<unsigned char>& output, float value, float unit) {
    const long scaled =
        std::clamp(std::lround(value / unit), -8388607L, 8388607L);
    const unsigned long magnitude = static_cast<unsigned long>(std::labs(scaled));
    unsigned char high = static_cast<unsigned char>(magnitude >> 16);
    if (scaled < 0) {
        high |= 0x80;
    }
    output.push_back(high);
    append_u16(output, static_cast<std::uint16_t>(magnitude & 0xffff));
}

// Archive.SerializeFloatUnsigned3Bytes.
void append_float_unsigned_3bytes(
    std::vector<unsigned char>& output, float value, float unit) {
    const long scaled = std::clamp(std::lround(value / unit), 0L, 16777215L);
    output.push_back(static_cast<unsigned char>(scaled >> 16));
    append_u16(output, static_cast<std::uint16_t>(scaled & 0xffff));
}

std::string read_dotnet_string(const RakNet::Packet* packet) {
    if (packet->length <= 1) {
        return "<missing>";
    }
    std::size_t index = 1;
    std::size_t size = 0;
    unsigned int shift = 0;
    while (index < packet->length && shift <= 28) {
        const auto byte = packet->data[index++];
        size |= static_cast<std::size_t>(byte & 0x7f) << shift;
        if ((byte & 0x80) == 0) {
            break;
        }
        shift += 7;
    }
    if (index + size > packet->length) {
        return "<invalid>";
    }
    return std::string(
        reinterpret_cast<const char*>(packet->data + index), size);
}

std::vector<unsigned char> make_join_accept() {
    std::vector<unsigned char> result;
    result.push_back(kInstanceJoinAccept);
    append_i32(result, 0);  // First Naval reliable-ordered sequence expected.
    return result;
}

// ShipInstance.Serialize(ESerializeMode.ESM_Full), as read by
// ClientShipController.Init before a client ship can be instantiated: the
// preset's populated slots (Naval.Protocol.SlotId numbering), including the
// external modifiers mounted by the open world.  The client reads these after
// skin id and uses them for its stat panels and local weapon visuals.
std::vector<unsigned char> make_ship_context(const naval::ShipLoadout& loadout,
                                             const naval::ShipModifiers& modifiers = {}) {
    std::vector<unsigned char> result;
    result.reserve(4096);

    result.push_back(1);  // ShipInstance full serialization.
    append_dotnet_string(result, loadout.ship_template);
    append_i32(result, static_cast<std::int32_t>(loadout.modules.size()));
    for (std::size_t index = 0; index < loadout.modules.size(); ++index) {
        const auto& module = loadout.modules[index];
        // SlotInstance: id, SlotId, then ModuleInstance.
        append_i64(result, static_cast<std::int64_t>(index));
        append_i32(result, module.slot_id);
        append_i64(result, static_cast<std::int64_t>(index));
        append_dotnet_string(result, module.template_name);
        append_f32(result, module.base_hp);
        append_f32(result, module.current_hp);
        append_f32(result, module.base_hp);  // initial BaseHp
        append_i32(result, 0);                // network change stamp
    }

    // Ship modifiers: none. Slot modifiers: the gunnery trims
    // (ShipAttributeModifier.Serialize: slot, attribute, absolute, relative,
    // applyOnCalculatedValue). Limits are empty.
    append_i32(result, 0);
    append_i32(result, static_cast<std::int32_t>(loadout.slot_modifiers.size()));
    for (const auto& modifier : loadout.slot_modifiers) {
        append_i32(result, modifier.slot_id);       // dictionary key
        append_i32(result, modifier.attribute_id);
        append_i32(result, modifier.slot_id);       // ShipAttributeModifier
        append_i32(result, modifier.attribute_id);
        append_f32(result, modifier.absolute);
        append_f32(result, modifier.relative);
        result.push_back(0);                        // ApplyOnCalculatedValue
    }
    append_i32(result, 0);
    append_i32(result, 0);
    append_i32(result, loadout.skin_id);  // skin id
    // ExternalModules.Serialize: maps are keyed by AttributeId and by
    // (SlotId, AttributeId), followed by a full ShipAttributeModifier.
    std::vector<std::pair<int, naval::AttributeModifier>> external_ship;
    for (const auto& [attribute, modifier] : modifiers.external_ship) {
        const int id = naval::attribute_index(attribute);
        if (id >= 0) external_ship.emplace_back(id, modifier);
    }
    append_i32(result, static_cast<std::int32_t>(external_ship.size()));
    for (const auto& [attribute, modifier] : external_ship) {
        append_i32(result, attribute);
        append_i32(result, 0);  // TargetSlotId.NONE
        append_i32(result, attribute);
        append_f32(result, modifier.absolute);
        append_f32(result, modifier.relative);
        result.push_back(0);    // ApplyOnCalculatedValue
    }
    std::vector<std::tuple<std::int32_t, int, naval::AttributeModifier>> external_slot;
    for (const auto& [key, modifier] : modifiers.external_slot) {
        const int attribute = naval::attribute_index(key.second);
        if (attribute >= 0) external_slot.emplace_back(key.first, attribute, modifier);
    }
    append_i32(result, static_cast<std::int32_t>(external_slot.size()));
    for (const auto& [slot, attribute, modifier] : external_slot) {
        append_i32(result, slot);
        append_i32(result, attribute);
        append_i32(result, slot);
        append_i32(result, attribute);
        append_f32(result, modifier.absolute);
        append_f32(result, modifier.relative);
        result.push_back(0);    // ApplyOnCalculatedValue
    }
    return result;
}

// SHIP_DATACORE_SYNC in ShipInstance.Deserialize's partial form: full=false,
// no external modules, then (i32 slot index, f32 BaseHp, f32 CurrentHp, i32
// change stamp) per changed module, ended by -1. The client updates its
// modules in place. The full form builds a new ShipInstance, and UI that
// cached the old one stopped updating: the crew-focus counters
// (ShipWeaponPanelUUI.InitSkills) and attribute subscribers.
// `synced` holds what the clients last got; empty means send every module.
// Returns an empty vector when nothing changed.
// What only the ship's own captain is shown: a repair kit's uses left
// (REPAIR_*), the crew focus with its sailors (CREW_SKILL_*,
// sync_crew_skills) and the water in the hull (STRUCTURE, the compass's
// gauge: with_water_gauge). The stock game shows none of it on another ship,
// so other clients keep it as at spawn.
bool crew_skill_module(const naval::ModuleSlot& module) {
    return module.slot_name.rfind("CREW_SKILL_", 0) == 0;
}
bool water_gauge_module(const naval::ModuleSlot& module) { return module.slot_name == "STRUCTURE"; }
bool owner_only_module(const naval::ModuleSlot& module) {
    return module.slot_name.rfind("REPAIR_", 0) == 0 || crew_skill_module(module) || water_gauge_module(module);
}

// Who a ship's details are written for.
enum class Viewer {
    Captain,    // their own ship: everything
    Spectator,  // aboard, watching: as Other, with the water gauge their compass shows
    Other,      // everyone else
};

// A module's hit points as other captains get them: the same part of the
// whole, out of what the plain hull has. The stock game shows them only as
// bars and percentages. The crew is shown as a number, so it stays exact.
std::array<float, 2> shown_hp(const naval::ModuleSlot& module, float current_hp) {
    if (module.plain_base_hp <= 0.0f || module.base_hp <= 0.0f || module.slot_name == "CREW") {
        return {module.base_hp, current_hp};
    }
    return {module.plain_base_hp, current_hp / module.base_hp * module.plain_base_hp};
}

// The effects of upgrades, books, woods and perks that another captain's
// game needs, by what reads them: each FIRE is drawn from the shooter's gun
// data (WeaponManager: spread, the zone's angle limit, the mortar and
// carronade perks), and a ball that bounces is drawn from its penetration
// and the hull's thickness and wood (ClientDamageSystem). Each is one total,
// never the item it came from. Everything else (reload, speed, turning,
// repairs, crew, damage, ...) stays on the server.
bool shown_ship_effect(std::string_view attribute) {
    return attribute == "FIREZONE_MAX_HORIZONTAL_ANGLE" || attribute == "PERK_MORTAR_DISPERSION_MODIFIER" ||
        attribute == "PERK_CARRONADE_DISPERSION_MODIFIER" || attribute == "SHIP_MATERIAL";
}
bool shown_slot_effect(std::string_view attribute) {
    return attribute == "CANNON_DISPERSION_PER100M" || attribute == "CANNON_DISPERSION_VERTICAL_PER100M" ||
        attribute == "CANNON_BASIC_PENETRATION" || attribute == "ARMOR_THICKNESS" ||
        attribute == "ARMOR_BONUS_THICKNESS";
}

naval::ShipModifiers shown_modifiers(const naval::ShipModifiers& modifiers) {
    naval::ShipModifiers shown;
    for (const auto& entry : modifiers.external_ship) {
        if (shown_ship_effect(entry.first)) shown.external_ship.insert(entry);
    }
    for (const auto& entry : modifiers.external_slot) {
        if (shown_slot_effect(entry.first.second)) shown.external_slot.insert(entry);
    }
    return shown;
}

// The modules as every other client gets them: full kits, a dry hull, the
// focus every ship starts with (Sailing and Gunnery) with no sailor counts,
// and hit points out of the plain hull's.
void hide_ship_details(naval::ShipLoadout& loadout, bool keep_water_gauge) {
    for (auto& module : loadout.modules) {
        if (crew_skill_module(module)) {
            module.base_hp = 1.0f;
            module.current_hp = module.slot_name == "CREW_SKILL_1" || module.slot_name == "CREW_SKILL_2" ? 1.0f : 0.0f;
        } else if (owner_only_module(module) && !(keep_water_gauge && water_gauge_module(module))) {
            module.current_hp = module.base_hp;
        }
        const auto hp = shown_hp(module, module.current_hp);
        module.base_hp = hp[0];
        module.current_hp = hp[1];
        module.plain_base_hp = 0.0f;
    }
}

// One module's CurrentHp as the clients are to get it, in place of the
// loadout's own (the water gauge, with_water_gauge): no copy of the loadout.
struct ShownHp {
    std::size_t index = static_cast<std::size_t>(-1);  // none
    float current_hp = 0.0f;
};

// `public_out`, when given, gets the same delta for every other client:
// without the owner-only modules (empty when only those changed) and with
// shown_hp. `spectator_out` is that delta and the water gauge.
std::vector<unsigned char> make_ship_hp_delta(const naval::ShipLoadout& loadout,
                                              std::vector<std::array<float, 2>>& synced, std::int32_t stamp,
                                              std::vector<unsigned char>* public_out = nullptr,
                                              ShownHp gauge = {},
                                              std::vector<unsigned char>* spectator_out = nullptr) {
    const bool everything = synced.size() != loadout.modules.size();
    if (everything) synced.assign(loadout.modules.size(), {0.0f, 0.0f});
    const std::vector<unsigned char> empty{0, 0};  // partial; no external modules
    std::vector<unsigned char> result = empty, shown = empty, aboard = empty;
    const auto append = [stamp](std::vector<unsigned char>& out, std::size_t index, std::array<float, 2> hp) {
        append_i32(out, static_cast<std::int32_t>(index));
        append_f32(out, hp[0]);
        append_f32(out, hp[1]);
        append_i32(out, stamp);
    };
    for (std::size_t index = 0; index < loadout.modules.size(); ++index) {
        const auto& module = loadout.modules[index];
        const float current_hp = index == gauge.index ? gauge.current_hp : module.current_hp;
        if (!everything && synced[index][0] == module.base_hp && synced[index][1] == current_hp) continue;
        synced[index] = {module.base_hp, current_hp};
        append(result, index, synced[index]);
        if (!owner_only_module(module)) append(shown, index, shown_hp(module, current_hp));
        if (!owner_only_module(module) || water_gauge_module(module)) append(aboard, index, shown_hp(module, current_hp));
    }
    const auto finished = [&](std::vector<unsigned char>& out) {
        if (out.size() == empty.size()) return std::vector<unsigned char>{};
        append_i32(out, -1);
        return std::move(out);
    };
    if (public_out != nullptr) *public_out = finished(shown);
    if (spectator_out != nullptr) *spectator_out = finished(aboard);
    return finished(result);
}

void append_player_info(
    std::vector<unsigned char>& output, const BattleShip& ship, const std::vector<BattleShip>& ships) {
    output.push_back(ship.team);  // Naval.Protocol.TeamType
    output.push_back(1);  // connected
    output.push_back(ship.struck ? 1 : 0);  // surrendered
    output.push_back(0);  // left
    output.push_back(0);  // left while owning a ship
    output.push_back(1);  // ship was alive when leaving
    append_dotnet_string(output, ship.player_name);
    output.push_back(0);  // temporary player
    output.push_back(0);  // out of competition
    append_i32(output, ship.nation);  // nation id
    append_i32(output, ship.flag_id);  // flag id: a DLC flag of the team's nation (FlagController)
    append_i32(output, ship.rank);  // PlayerRanksMap.Ranks index
    append_dotnet_string(output, "");
    append_dotnet_string(output, "");
    output.push_back(0);  // assists
    output.push_back(static_cast<unsigned char>(std::min(ship.kills, 255)));  // kills
    append_dotnet_string(output, ship.loadout.preset_name);
    append_i32(output, 0);  // template database id is unused client-side here
    append_i32(output, ship.scene_id);
    output.push_back(ship.flooding.sunk || ship.struck ? 2 : 0);  // ShipStatus: ALIVE or DEATH
    output.push_back(ship.bot ? 1 : 0);
    append_f32(output, 0.0f);
    append_dotnet_string(output, ship.fleet_owner);
    output.push_back(0);  // unregistered fleet count
    output.push_back(0);  // reinforcement allowed
    append_f32(output, 0.0f);
    append_i32(output, 0);  // spawn point group
    append_i64(output, 0);  // recently killed status ticks
    output.push_back(0);    // control canceled
    append_i32(output, ship.scene_id);
    append_u32(output, 0);  // player flags
    std::vector<std::int32_t> fleet_scene_ids;
    if (!ship.bot && !ship.player_name.empty()) {
        for (const auto& candidate : ships) {
            if (candidate.fleet_owner == ship.player_name) {
                fleet_scene_ids.push_back(candidate.scene_id);
            }
        }
    }
    append_i32(output, static_cast<std::int32_t>(fleet_scene_ids.size()));
    for (const std::int32_t scene_id : fleet_scene_ids) append_i32(output, scene_id);
    // These are the captain's original ships, not captured reinforcements.
    append_i32(output, static_cast<std::int32_t>(fleet_scene_ids.size()));
    for (const std::int32_t scene_id : fleet_scene_ids) append_i32(output, scene_id);
}

std::vector<unsigned char> make_universal_info_players(
    const std::string& self_name, const std::vector<BattleShip>& ships,
    std::uint8_t self_team = 0) {
    std::vector<unsigned char> universal;
    universal.push_back(kBattleInformationManager);
    universal.push_back(kInfoPlayers);
    std::int32_t left_nation = 0;
    std::int32_t right_nation = 0;
    for (const auto& ship : ships) {
        if (ship.team == 0) left_nation = ship.nation;
        if (ship.team == 1) right_nation = ship.nation;
    }
    append_i32(universal, left_nation);   // leftTeamNation
    append_i32(universal, right_nation);  // rightTeamNation
    append_dotnet_string(universal, "");
    append_dotnet_string(universal, "");
    universal.push_back(self_team);  // TeamType of the joining player
    append_dotnet_string(universal, self_name);
    append_i32(universal, static_cast<std::int32_t>(ships.size()));
    for (const auto& ship : ships) {
        append_player_info(universal, ship, ships);
    }
    return universal;
}

// SyncWeaponsContentCombined begins with element count i32. Each active
// cannon deck then has: SlotId byte, current/next bullet bytes, reload time
// f32, cannon/reload approval masks u32, count+progress bytes, and
// count+state bytes. The client indexes progress/state once per prefab cannon
// (CannonsProgress[n] is whole seconds left), so payload arrays always use the
// protocol's 32-cannon mask capacity. Each cannon reports the server's own
// reload clock: a reloading cannon is approved, so the client counts it down,
// and every other cannon is READY.
std::vector<unsigned char> make_weapons_context(const BattleShip& ship, float game_time) {
    constexpr int kCannonPayloadCapacity = 32;
    constexpr unsigned char kCannonReloading = 2;
    constexpr unsigned char kCannonReady = 3;
    std::vector<const naval::ModuleSlot*> decks;
    for (const auto& module : ship.loadout.modules) {
        // SlotId's contiguous cannon-deck range is DECK_1_LEFT (9) through
        // DECK_CENTRAL (25). CurrentHp identifies an installed deck but must
        // never determine the client-prefab array length.
        if (module.slot_id >= 9 && module.slot_id <= 25 &&
            module.current_hp > 0.0f) {
            decks.push_back(&module);
        }
    }
    if (decks.size() > 32) {
        std::cerr << "too many weapon decks in " << ship.loadout.preset_name << "\n";
        std::exit(2);
    }
    std::vector<unsigned char> context;
    append_i32(context, static_cast<std::int32_t>(decks.size()));
    for (const naval::ModuleSlot* deck : decks) {
        std::array<unsigned char, kCannonPayloadCapacity> progress{};
        std::array<unsigned char, kCannonPayloadCapacity> states;
        states.fill(kCannonReady);
        std::uint32_t reloading_mask = 0;
        std::uint32_t enabled_mask = 0xffffffffU;  // every possible barrel
        for (std::size_t index = 0; index < ship.model.decks.size(); ++index) {
            if (ship.model.decks[index].slot_name != deck->slot_name ||
                index >= ship.reload_until.size()) {
                continue;
            }
            const auto& reloads = ship.reload_until[index];
            for (std::size_t cannon = 0;
                 cannon < ship.destroyed[index].size() && cannon < kCannonPayloadCapacity; ++cannon) {
                if (ship.destroyed[index][cannon]) {
                    // A knocked-out gun leaves the enabled-barrel mask.
                    enabled_mask &= ~(std::uint32_t{1} << cannon);
                }
            }
            for (std::size_t cannon = 0;
                 cannon < reloads.size() && cannon < kCannonPayloadCapacity; ++cannon) {
                const float remaining = reloads[cannon] - deck_reload_clock(ship, index, game_time);
                if (remaining > 0.0f) {
                    progress[cannon] = static_cast<unsigned char>(
                        std::clamp(static_cast<int>(std::ceil(remaining)), 1, 255));
                    states[cannon] = kCannonReloading;
                    // Approval is what makes the client advance its local
                    // reload clock. A stood-down broadside remains visibly
                    // part-loaded but is deliberately not approved.
                    if (deck_reload_enabled(ship, index)) {
                        reloading_mask |= std::uint32_t{1} << cannon;
                    }
                }
            }
        }
        unsigned char loaded = 0;
        float reload_seconds = deck->cannon_reload_seconds;
        for (std::size_t index = 0; index < ship.model.decks.size(); ++index) {
            if (ship.model.decks[index].slot_name == deck->slot_name) {
                if (index < ship.deck_ammo.size() && ship.deck_ammo[index] != nullptr) {
                    loaded = static_cast<unsigned char>(ship.deck_ammo[index]->index);
                }
                reload_seconds = deck_cannon_profile(ship, index).reload_seconds;
                break;
            }
        }
        context.push_back(static_cast<unsigned char>(deck->slot_id));
        context.push_back(loaded);  // current projectile (AvailableProjectiles index)
        context.push_back(loaded);  // next projectile
        append_f32(context, reload_seconds);
        append_u32(context, enabled_mask);
        // The client decrements only approved barrels, so a confirmed shot
        // must set this bit together with RELOADING state.
        append_u32(context, reloading_mask);
        append_i32(context, kCannonPayloadCapacity);
        context.insert(context.end(), progress.begin(), progress.end());
        append_i32(context, kCannonPayloadCapacity);
        context.insert(context.end(), states.begin(), states.end());
    }
    return context;
}

// The compass's water gauge is 1 - CurrentHp / BaseHp of the STRUCTURE module
// (ShipDashboardPanelUUI.UpdateGyroscope). The simulation leaves that module
// whole, as armour and handling read it, so only the copy the clients get
// carries the water in the hull. A ship still afloat keeps a sliver.
// water_gauge_hp is that module's index and shown CurrentHp, for
// make_ship_hp_delta without a copy (index none when it has no STRUCTURE).
ShownHp water_gauge_hp(const BattleShip& ship) {
    ShownHp shown;
    if (const naval::ModuleSlot* hull = naval::find_module(ship.loadout, "STRUCTURE")) {
        const float room = std::clamp(1.0f - ship.flooding.water, ship.flooding.sunk ? 0.0f : 0.01f, 1.0f);
        shown.index = static_cast<std::size_t>(hull - ship.loadout.modules.data());
        shown.current_hp = hull->current_hp * room;
    }
    return shown;
}

naval::ShipLoadout with_water_gauge(const BattleShip& ship) {
    naval::ShipLoadout shown = ship.loadout;
    const ShownHp hull = water_gauge_hp(ship);
    if (hull.index < shown.modules.size()) shown.modules[hull.index].current_hp = hull.current_hp;
    return shown;
}

// The full ShipInstance of `ship` as `viewer` may see it.
std::vector<unsigned char> make_shown_ship_context(const BattleShip& ship, Viewer viewer) {
    naval::ShipLoadout shown = with_water_gauge(ship);
    if (viewer == Viewer::Captain) return make_ship_context(shown, ship.modifiers);
    hide_ship_details(shown, viewer == Viewer::Spectator);
    return make_ship_context(shown, shown_modifiers(ship.modifiers));
}

std::vector<unsigned char> make_universal_ship_init(
    const BattleShip& ship, Viewer viewer) {
    std::vector<unsigned char> universal;
    universal.push_back(kShipsManager);
    universal.push_back(kShipInit);
    append_dotnet_string(universal, naval::universal_prefab_path(ship.loadout));
    universal.push_back(viewer == Viewer::Other ? 0 : 1);  // isSelfControlledShip
    append_i32(universal, ship.scene_id);
    universal.push_back(0);  // uninsured
    append_f32(universal, ship.motion.x);  // Vector3 spawn position
    append_f32(universal, ship.motion.y);
    append_f32(universal, ship.motion.z);
    // Archive serializes Quaternion as Euler angles, not x/y/z/w.
    append_f32(universal, ship.motion.pitch_deg);
    append_f32(universal, ship.motion.heading_deg);
    append_f32(universal, ship.motion.roll_deg);
    append_f32(universal, 0.0f);  // game time

    const auto context = make_shown_ship_context(ship, viewer);
    append_i32(universal, static_cast<std::int32_t>(context.size()));
    universal.insert(universal.end(), context.begin(), context.end());

    // Initial ship creation must be minimal: the client invokes this decoder
    // before it registers the entity or enables its camera/UI. The ready state
    // is sent as an event only after the first input confirms registration.
    append_i32(universal, 4);  // empty SyncWeaponsContentCombined
    append_i32(universal, 0);  // elementsCount

    append_i32(universal, 12);  // crew brace state, preparation, cooldown
    append_i32(universal, 0);
    append_f32(universal, 0.0f);
    append_f32(universal, 0.0f);
    return universal;
}

std::vector<unsigned char> make_universal_ship_ownership(
    const BattleShip& ship) {
    std::vector<unsigned char> universal;
    universal.push_back(kShipsManager);
    universal.push_back(kShipOwnership);
    append_i32(universal, ship.scene_id);
    return universal;
}

std::vector<unsigned char> make_universal_ship_additional_update(
    float game_time, const std::vector<BattleShip>& ships) {
    std::vector<unsigned char> universal;
    universal.reserve(7 + 16 * ships.size());  // its whole size: built a byte at a time, it grew ten times
    universal.push_back(kShipsManager);
    universal.push_back(kShipAdditionalUpdate);
    append_f32(universal, game_time);
    if (ships.size() > 255) {
        std::cerr << "Too many ships for ShipAdditionalUpdateContent\n";
        std::exit(2);
    }
    universal.push_back(static_cast<unsigned char>(ships.size()));
    for (const auto& ship : ships) {
        append_packed_limited_ushort(universal, ship.scene_id);
        // The client shows this as HUD speed: velocity / MovementScalingModifier,
        // which is 1 in BaseShipController.
        append_float_2bytes(universal, ship.motion.speed_mps, 0.001f);
        const auto sail_level = static_cast<unsigned char>(std::lround(std::clamp(
            ship.motion.sail_level_percent >= 0.0f ? ship.motion.sail_level_percent
                                                    : static_cast<float>(naval::sail_level_percent(ship.motion.sail)),
            0.0f, 100.0f)));
        // Only once the canvas is there: before that it is the captain's
        // order, and nobody else is to know it.
        const bool battle_sails = ship.motion.sail == naval::SailState::Battle &&
            sail_level == naval::sail_level_percent(naval::SailState::Battle);
        // Low 7 bits: sail level percentage; bit 7: battle-sail state.
        universal.push_back(static_cast<unsigned char>(
            sail_level | (battle_sails ? 0x80 : 0)));
        universal.push_back(ship.depower_sails ? 1 : 0);  // IsDepowerSailState
        // RudderAngle is read back as value * 0.01.
        universal.push_back(static_cast<unsigned char>(static_cast<std::int8_t>(
            std::lround(ship.motion.rudder_position * 100.0f))));
        // Low nibble ShipStatus (ALIVE 0, DEATH 2); a bot sets bOwnerIsBot
        // and bFirstOwnerWasPureBot.
        universal.push_back(static_cast<unsigned char>((ship.bot ? 0x90 : 0x00) |
                                                       (ship.flooding.sunk || ship.struck ? kShipStatusDeath : 0)));
        // BaseMast.PackAngle: whole degrees as sbyte.
        for (const float angle : {ship.yards.front, ship.yards.rear, ship.yards.spanker}) {
            universal.push_back(static_cast<unsigned char>(static_cast<std::int8_t>(
                std::clamp(std::lround(angle), -127L, 127L))));
        }
        append_u16(universal, 0);  // smoothed fire-zone angle
        universal.push_back(sail_level);  // real sail level
    }
    return universal;
}

// ShipUpdateContent: x and z as floats, y as Float3Bytes, and rotation as
// three FloatUnsigned3Bytes Euler angles in degrees for every battle ship.
// include (optional) picks the ships sent (--cull-enemy-transforms).
std::vector<unsigned char> make_universal_ship_update(
    float game_time, const std::vector<BattleShip>& ships,
    const std::function<bool(std::size_t)>& include = nullptr) {
    std::vector<unsigned char> universal;
    universal.reserve(7 + 21 * ships.size());  // at most: each ship takes 20 or 21 bytes
    universal.push_back(kShipsManager);
    universal.push_back(kShipUpdate);
    append_f32(universal, game_time);
    if (ships.size() > 255) {
        std::cerr << "Too many ships for ShipUpdateContent\n";
        std::exit(2);
    }
    std::size_t count = 0;
    for (std::size_t index = 0; index < ships.size(); ++index) count += !include || include(index);
    universal.push_back(static_cast<unsigned char>(count));
    for (std::size_t index = 0; index < ships.size(); ++index) {
        if (include && !include(index)) continue;
        const BattleShip& ship = ships[index];
        append_packed_limited_ushort(universal, ship.scene_id);
        append_f32(universal, ship.motion.x);
        append_f32(universal, ship.motion.z);
        append_float_3bytes(universal, ship.motion.y, 5e-05f);
        // SerializeQuatCompressed sends Euler angles limited to 0..360.
        auto unsigned_degrees = [](float degrees) {
            degrees = std::fmod(degrees, 360.0f);
            return degrees < 0.0f ? degrees + 360.0f : degrees;
        };
        append_float_unsigned_3bytes(
            universal, unsigned_degrees(ship.motion.pitch_deg), 2.5e-05f);
        append_float_unsigned_3bytes(
            universal, unsigned_degrees(ship.motion.heading_deg), 2.5e-05f);
        append_float_unsigned_3bytes(
            universal, unsigned_degrees(ship.motion.roll_deg), 2.5e-05f);
    }
    return universal;
}

// ShipHQUpdateContent: full-precision transform for the player's own ship.
// ClientShipController.Apply ignores SHIP_UPDATE when isSelfControlledShip, so
// the owner only moves from this message; SHIP_UPDATE serves other observers.
// Into `universal`, whose storage is kept from client to client and step
// to step (built a byte at a time, a fresh one grew five times).
void make_universal_ship_hq_update(std::vector<unsigned char>& universal, float game_time, const BattleShip& ship) {
    universal.clear();
    universal.push_back(kShipsManager);
    universal.push_back(kShipHqUpdate);
    append_f32(universal, game_time);
    append_packed_limited_ushort(universal, ship.scene_id);
    append_f32(universal, ship.motion.x);
    append_f32(universal, ship.motion.y);
    append_f32(universal, ship.motion.z);
    // Archive serializes Quaternion as Euler angles in degrees.
    append_f32(universal, ship.motion.pitch_deg);
    append_f32(universal, ship.motion.heading_deg);
    append_f32(universal, ship.motion.roll_deg);
}

std::vector<unsigned char> make_universal_ship_hq_update(float game_time, const BattleShip& ship) {
    std::vector<unsigned char> universal;
    make_universal_ship_hq_update(universal, game_time, ship);
    return universal;
}

// EnvironmentContent. The client sets WorldTime.Time = Chaka + GameTime -
// GameInitialTime, so ChakaTime is the shared world time at game time 0
// (world_clock.h): the battle keeps the hour of the open world and the port.
// VisibilityCoef 1 leaves the visibility limiter off.
// WaterTime advances in milliseconds alongside GameTime, so after the first
// sync it stays inside the client's 2,000 ms resync window.
// EnvironmentContent.WaterTime and the server's own ocean both use this.
// --world-hour holds the battle at that hour (showcase captures): the
// client's hour is ChakaTime + GameTime, so ChakaTime is the hour minus the
// game time at each send. Between the 1 s environment resends the client's
// clock runs on by at most 1.2 game minutes. Below 0 the battle keeps the
// shared world clock.
double g_world_hour = -1.0;
// Promod keeps daylight: everyone sees the same.
// A world day lasts only kDayRealSeconds, 20 minutes, so
// a round that let the clock run would pass through night. Two ways:
//   sweep (default): the clock runs at the world's speed from a random point
//   between kPromodFirstHour and kPromodLastHour, turns back at either end
//   and runs the other way, so the sun moves but never sets. A client runs
//   its clock only forward between environment updates, so while it runs
//   back the server sends the hour every kSweepEnvironmentInterval, keeping
//   each correction small (0.24 game minutes).
//   hold (roster "#daylight hold"): each round is held at one hour drawn
//   between the same bounds.
// --world-hour wins over both. Below 0 / off, the shared world clock runs.
constexpr double kPromodFirstHour = 9.0;
constexpr double kPromodLastHour = 16.0;
double g_round_hour = -1.0;   // hold: this round's hour
double g_sweep_start = -1.0;  // sweep: hours along the back-and-forth at game time 0
constexpr auto kSweepEnvironmentInterval = std::chrono::milliseconds(100);

// The hour a sweep shows `game_time` seconds in: forward at the world's
// speed, folded back at each bound.
double sweep_hour(double start, float game_time) {
    const double span = kPromodLastHour - kPromodFirstHour;
    const double along = std::fmod(start + game_time * 24.0 / naval::world_clock::kDayRealSeconds, 2.0 * span);
    return kPromodFirstHour + (along <= span ? along : 2.0 * span - along);
}

double battle_chaka_time(float game_time) {
    const double held = g_world_hour >= 0.0 ? g_world_hour
        : g_sweep_start >= 0.0 ? sweep_hour(g_sweep_start, game_time)
        : g_round_hour;
    if (held >= 0.0) {
        return held * naval::world_clock::kDayRealSeconds / 24.0 - game_time;
    }
    return naval::world_clock::world_time(naval::world_clock::unix_seconds() - game_time);
}

std::uint32_t water_time_ms(float game_time) {
    return static_cast<std::uint32_t>(game_time * 1000.0f);
}

std::vector<unsigned char> make_universal_environment(
    float game_time, std::uint32_t water_time_offset_ms = 0,
    std::int16_t wind_heading = kWindHeadingDegrees) {
    std::vector<unsigned char> universal;
    universal.push_back(kEnvironmentManager);
    universal.push_back(kDefaultAction);
    append_f32(universal, static_cast<float>(battle_chaka_time(game_time)));  // ChakaTime
    append_f32(universal, 0.0f);  // StormCoef
    append_f32(universal, 1.0f);  // VisibilityCoef
    append_f32(universal, 0.0f);  // GameInitialTime
    append_f32(universal, game_time);
    append_i16(universal, wind_heading);
    append_u32(universal, water_time_ms(game_time) + water_time_offset_ms);
    return universal;
}

// SHIP_INIT_FIRSTTIME_FINISHED starts the match; SHIP_INIT_FINISHED is the
// same signal for ships created later (OnAllPlayerShipsCreated(false)).
std::vector<unsigned char> make_universal_ship_init_finished(bool first_time = true) {
    return std::vector<unsigned char>{
        kShipsManager, first_time ? kShipInitFirstTimeFinished : kShipInitFinished};
}

// RemoveContent: the scene id. ClientShipsManager.RemoveShip deregisters the
// entity (camera, minimap, crew hooks) and destroys its GameObject.
std::vector<unsigned char> make_universal_ship_remove(std::int32_t scene_id) {
    std::vector<unsigned char> universal{kShipsManager, kShipRemove};
    append_i32(universal, scene_id);
    return universal;
}

// ChatMessage: Name, Message (archive strings) and Role. The client shows a
// message only when Name is a participant, so replies carry the player's name.
std::vector<unsigned char> make_universal_system_chat(
    const std::string& participant_name, const std::string& text) {
    std::vector<unsigned char> universal{kBattleChatManager, kSystemChat};
    append_dotnet_string(universal, participant_name);
    append_dotnet_string(universal, text);
    universal.push_back(kChatRoleAdmin);
    return universal;
}

bool read_archive_string(const unsigned char* data, std::size_t length, std::size_t& offset,
                         std::string& value) {
    std::size_t size = 0;
    unsigned int shift = 0;
    for (;;) {
        if (offset >= length || shift > 28) {
            return false;
        }
        const unsigned char byte = data[offset++];
        size |= static_cast<std::size_t>(byte & 0x7f) << shift;
        if ((byte & 0x80) == 0) {
            break;
        }
        shift += 7;
    }
    if (offset + size > length) {
        return false;
    }
    value.assign(reinterpret_cast<const char*>(data + offset), size);
    offset += size;
    return true;
}

// A captain's battle chat line as every client receives it (ALL_CHAT or
// TEAM_CHAT): ClientBattleChatManager.ProcessMessage shows it under Name when
// Name is a participant. Role is always USER: senders cannot claim another.
std::vector<unsigned char> make_universal_player_chat(unsigned char action, const std::string& participant_name,
                                                      const std::string& text) {
    std::vector<unsigned char> universal{kBattleChatManager, action};
    append_dotnet_string(universal, participant_name);
    append_dotnet_string(universal, text);
    universal.push_back(0);  // eChatRole.USER
    return universal;
}

// Client battle chat (ClientBattleChatManager.SendChatMessage): returns the
// message text of an ALL_CHAT / TEAM_CHAT ChatMessage.
bool decode_chat_text(const unsigned char* content, std::size_t length, std::string& text) {
    std::size_t offset = 0;
    std::string name;
    return read_archive_string(content, length, offset, name) &&
        read_archive_string(content, length, offset, text) && offset + 1 <= length;
}

// No links in battle chat; the filter is in battle_guard.h.
using naval::guard::contains_link;
const char* const kLinkMessage = "Links are not allowed in chat.";
const char* const kChatOffMessage = "Chat is turned off for this account.";
const char* const kChatLongMessage = "Message too long for chat.";
const char* const kChatRateMessage = "Too many messages; wait a moment.";

std::vector<unsigned char> make_info_players(
    const std::string& player_name, const std::vector<BattleShip>& ships,
    std::int32_t sequence, std::uint8_t self_team = 0) {
    return make_instance_message(
        std::vector<std::vector<unsigned char>>{
            make_universal_info_players(player_name, ships, self_team)},
        kReliableOrdered,
        sequence);
}

struct ReceivedUniversal {
    bool valid = false;
    unsigned char reliability = 0;
    unsigned char handler = 0;
    unsigned char action = 0;
    const unsigned char* content = nullptr;  // after handler and action
    std::size_t content_length = 0;
    // Why an invalid frame was refused, for the caller's (throttled) log: a
    // client must not be able to write a log line per packet it sends.
    std::string error;
};

// Client-to-server 163 frames: reliability, the Naval ordered counter only
// when reliable-ordered, CRC32, then a direct u16 length and one universal
// message. The unsplit marker byte exists only in server-to-client framing.
ReceivedUniversal parse_instance_message(const RakNet::Packet* packet) {
    ReceivedUniversal refused;
    if (packet->length < 2) {
        refused.error = "malformed packet";
        return refused;
    }

    const unsigned char reliability = packet->data[1];
    std::size_t index = 2;
    if (reliability == kReliableOrdered) {
        index += 4;
    }
    if (index + 4 + 2 > packet->length) {
        refused.error = "truncated envelope bytes=" + std::to_string(packet->length);
        return refused;
    }
    const std::uint32_t crc = static_cast<std::uint32_t>(packet->data[index]) |
        (static_cast<std::uint32_t>(packet->data[index + 1]) << 8) |
        (static_cast<std::uint32_t>(packet->data[index + 2]) << 16) |
        (static_cast<std::uint32_t>(packet->data[index + 3]) << 24);
    index += 4;
    if (crc != naval_crc32(packet->data + index, packet->length - index)) {
        refused.error = "CRC mismatch bytes=" + std::to_string(packet->length);
        return refused;
    }

    const std::size_t universal_length =
        static_cast<std::size_t>(packet->data[index]) |
        (static_cast<std::size_t>(packet->data[index + 1]) << 8);
    index += 2;
    if (index + universal_length > packet->length || universal_length < 2) {
        refused.error = "invalid universal length=" + std::to_string(universal_length) +
            " bytes=" + std::to_string(packet->length);
        return refused;
    }

    ReceivedUniversal received;
    received.valid = true;
    received.reliability = reliability;
    received.handler = packet->data[index];
    received.action = packet->data[index + 1];
    received.content = packet->data + index + 2;
    received.content_length = universal_length - 2;
    return received;
}

void write_f32(std::vector<unsigned char>& output, std::size_t offset, float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    for (int byte = 0; byte < 4; ++byte) {
        output[offset + byte] = static_cast<unsigned char>((bits >> (8 * byte)) & 0xff);
    }
}

struct ReceivedShipEvent {
    bool valid = false;
    std::int32_t event_type = 0;
    std::int32_t scene_id = 0;
    const unsigned char* context = nullptr;
    std::size_t context_length = 0;
};

// EventContent.Serialize: EventRPCType i32, ShipSceneID i32, then the
// MemoryStream as its signed i32 byte length followed by its contents.
bool decode_ship_event(
    const ReceivedUniversal& received, ReceivedShipEvent& event) {
    if (received.handler != kShipsManager || received.action != kShipEvent ||
        received.content_length < 12) {
        return false;
    }
    const std::int32_t context_length = read_i32(received.content + 8);
    if (context_length < 0 ||
        static_cast<std::size_t>(context_length) != received.content_length - 12) {
        return false;
    }
    event.valid = true;
    event.event_type = read_i32(received.content);
    event.scene_id = read_i32(received.content + 4);
    event.context = received.content + 12;
    event.context_length = static_cast<std::size_t>(context_length);
    return true;
}

std::vector<unsigned char> make_universal_ship_event(
    std::int32_t scene_id, std::int32_t event_type,
    const std::vector<unsigned char>& context) {
    std::vector<unsigned char> universal;
    universal.reserve(2 + 12 + context.size());
    universal.push_back(kShipsManager);
    universal.push_back(kShipEvent);
    append_i32(universal, event_type);
    append_i32(universal, scene_id);
    append_i32(universal, static_cast<std::int32_t>(context.size()));
    universal.insert(universal.end(), context.begin(), context.end());
    return universal;
}

// HoldStatusMessage.Serialize: sceneId i32, ShipHold.eHoldObjectType byte,
// amount i32, block bool, hasReloadingCannon bool, then BinaryWriter string.
// The empty string is its one-byte 7-bit encoded zero length. sceneId -1 is
// explicitly routed by ClientShipController to the controlled ship's hold.
std::vector<unsigned char> make_hold_status_context(
    unsigned char hold_type, std::int32_t amount) {
    std::vector<unsigned char> context;
    context.reserve(12);
    append_i32(context, -1);
    context.push_back(hold_type);
    append_i32(context, amount);
    context.push_back(0);  // block = false
    context.push_back(1);  // hasReloadingCannon = true
    context.push_back(0);  // BinaryWriter empty string length
    return context;
}

// ChangeSailHpMessage: u16 mast | sail << 4 | init << 8 | drawHoles << 9,
// CurrentSailHp, BaseSailHp (init only), NetworkSyncChangesStamp.
std::vector<unsigned char> make_sail_hp_context(int mast, int sail, float current, float base,
                                                bool init, int stamp) {
    std::vector<unsigned char> context;
    append_u16(context, static_cast<std::uint16_t>((mast & 0xF) | ((sail & 0xF) << 4) |
                                                    ((init ? 1 : 0) << 8) | (1 << 9)));
    append_f32(context, current);
    if (init) {
        append_f32(context, base);
    }
    append_i32(context, stamp);
    return context;
}

// What another captain's game is told a sail's or a mast section's hit points
// are out of, as a part of what they are: 1 without upgrades on them. It
// measures sails against the init message's base and masts against its own
// MAST data (shown_modifiers), so both must be the plain hull's (shown_hp).
float shown_sail_scale(const BattleShip& ship) {
    const naval::ModuleSlot* sail = naval::find_module(ship.loadout, "SAIL");
    return sail != nullptr && sail->base_hp > 0.0f ? shown_hp(*sail, sail->base_hp)[1] / sail->base_hp : 1.0f;
}
float shown_section_scale(const BattleShip& ship, int section) {
    const naval::ModuleSlot* mast = naval::find_module(ship.loadout, "MAST");
    if (mast == nullptr) return 1.0f;
    const std::string& attribute = ship.model.sections[static_cast<std::size_t>(section)].hp_attribute;
    const float whole = naval::slot_attribute_or(ship.loadout, ship.modifiers, mast->slot_id, attribute, 0.0f);
    return whole > 0.0f ? naval::slot_attribute_or(ship.loadout, {}, mast->slot_id, attribute, whole) / whole : 1.0f;
}

// The hit points of every mast section as other captains get them. The stock
// game shows a target's masts as one percentage of them all, so each section
// standing has the same share: which one is about to fall stays with its
// captain. A fallen one has none, as everyone saw it fall.
std::vector<float> shown_section_hp(const BattleShip& ship, float& share) {
    const naval::ModuleSlot* mast = naval::find_module(ship.loadout, "MAST");
    std::vector<float> shown(ship.model.sections.size(), 0.0f);
    float whole = 0.0f, standing = 0.0f, left = 0.0f;
    for (std::size_t section = 0; section < shown.size() && mast != nullptr; ++section) {
        const float plain = naval::slot_attribute_or(ship.loadout, {}, mast->slot_id,
                                                     ship.model.sections[section].hp_attribute, 0.0f);
        whole += plain;
        left += ship.section_hp[section] * shown_section_scale(ship, static_cast<int>(section));
        if (ship.section_down[section]) continue;
        shown[section] = plain;
        standing += plain;
    }
    share = whole > 0.0f ? std::clamp(left / whole, 0.0f, 1.0f) : 1.0f;
    const float of_standing = standing > 0.0f ? std::clamp(left / standing, 0.0f, 1.0f) : 1.0f;
    for (float& hp : shown) hp *= of_standing;
    return shown;
}

// RepairMessage: the repaired slot and each kit's cooldown left in whole
// seconds, serialized crew, modules (generic), sails, hull
// (RepairMessage.Serialize; hull and sails follow the client order).
std::vector<unsigned char> make_repair_context(const BattleShip& ship, unsigned char slot, float now) {
    const auto left = [&](const char* kit) {
        const auto found = ship.repairs.cooldown_until.find(kit);
        return found == ship.repairs.cooldown_until.end()
            ? 0
            : std::max(0, static_cast<int>(std::ceil(found->second - now)));
    };
    std::vector<unsigned char> context{slot};
    append_i32(context, left("REPAIR_CREW"));
    append_i32(context, left("REPAIR_GENERIC"));
    append_i32(context, left("REPAIR_SAIL"));
    append_i32(context, left("REPAIR_ARMOR"));
    return context;
}

// BattleTimeContent (INFO_TIME): minutes left, total minutes, ECountdownMode,
// the winning TeamType (-1 none).
std::vector<unsigned char> make_universal_info_time(float minutes_left, float total_minutes,
                                                    std::int32_t mode, int win_team) {
    std::vector<unsigned char> universal{kBattleInformationManager, kInfoTime};
    append_f32(universal, minutes_left);
    append_f32(universal, total_minutes);
    append_i32(universal, mode);
    universal.push_back(static_cast<unsigned char>(static_cast<std::int8_t>(win_team)));
    return universal;
}

// CP_UPDATE with OpenWorldCombat_UpdateCPContent: whether the independent
// leave timer is open, its seconds left, then battle-rating leave and
// reinforcement flags (none here).
std::vector<unsigned char> make_universal_cp_update(bool leave_allowed, float seconds_left) {
    std::vector<unsigned char> universal{kBattleInformationManager, kCpUpdate};
    universal.push_back(leave_allowed ? 1 : 0);
    append_f32(universal, std::max(seconds_left, 0.0f));
    universal.push_back(0);  // bLeaveBattleByBattleRatingPossible
    universal.push_back(0);  // reinforcement conditions, left team
    universal.push_back(0);  // reinforcement conditions, right team
    universal.push_back(0);  // reinforcement request sent
    return universal;
}

// INFO_PLAYER: one PlayerInfo, as INFO_PLAYERS carries them.
std::vector<unsigned char> make_universal_info_player(
    const BattleShip& ship, const std::vector<BattleShip>& ships) {
    std::vector<unsigned char> universal{kBattleInformationManager, kInfoPlayer};
    append_player_info(universal, ship, ships);
    return universal;
}

// BattleStatisticsMessage: eBattleStatisticsEvents id, value, direct, and
// for a kill the sunk ship's scene id.
std::vector<unsigned char> make_statistics_context(unsigned char id, float value, int destroyed_scene = 0) {
    std::vector<unsigned char> context{id};
    append_u16(context, static_cast<std::uint16_t>(std::clamp(static_cast<int>(std::lround(value)), 0, 32767)));
    context.push_back(1);  // direct
    context.push_back(static_cast<unsigned char>(destroyed_scene & 0xFF));
    return context;
}

// CriticalsMessage: armour/reload, rigging/sails and crew shock in whole
// seconds, followed by the fire-critical state.
std::vector<unsigned char> make_criticals_context(int armor, int rigging, int crew, unsigned char fire = 0) {
    std::vector<unsigned char> context;
    append_i16(context, static_cast<std::int16_t>(std::clamp(armor, 0, 32767)));
    append_i16(context, static_cast<std::int16_t>(std::clamp(rigging, 0, 32767)));
    append_i16(context, static_cast<std::int16_t>(std::clamp(crew, 0, 32767)));
    context.push_back(fire);
    return context;
}

// OWCShipActivityMessage. A captain marked inactive is allowed to leave once
// the battle timer has opened; without this event the client keeps its Leave
// button locked even after CP_UPDATE reaches zero.
std::vector<unsigned char> make_owc_ship_activity_context(bool inactive, float seconds_left = 0.0f,
                                                           float seconds_left_max = 0.0f,
                                                           float invader_seconds = 0.0f,
                                                           float invader_seconds_max = 0.0f) {
    std::vector<unsigned char> context{static_cast<unsigned char>(inactive ? 1 : 0)};
    append_f32(context, seconds_left);
    append_f32(context, seconds_left_max);
    append_f32(context, invader_seconds);
    append_f32(context, invader_seconds_max);
    return context;
}

// The battle result the open world applies when a captain leaves: a first
// "battle" line (over 0|1, winning team or -1, seconds) and one "ship" line
// per roster entry, tab separated: name, bot, team, preset, status
// (alive|sunk|struck), damage dealt, damage taken, kills, crew now, crew at
// the start, then health 0..1 of LeftArmor RightArmor FrontArmor BackArmor
// Sails InternalStructure Rudder Pump (the open world's Status keys), then
// the hull,sail,crew repair items left. Then, per ship (by line order), an
// "hp" line with its hull hit points at full health (armour and structure)
// and who sank or struck it (-1 nobody), an "ammo" line with the ball,
// chain, canister and gunpowder left when the roster gave a hold, and a "hit" line per attacker: target, attacker, hull damage, crew killed.
// The middle value (the upper middle of an even count); 0 for none.
float median_of(std::vector<float> values) {
    if (values.empty()) return 0.0f;
    const std::size_t middle = values.size() / 2;
    std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(middle), values.end());
    return values[middle];
}

// The ships by address: write_result passes the live ships and the Promod
// archive without copying either (it copied every ship every two seconds).
std::string battle_result_text(const std::vector<const BattleShip*>& ships, bool over, int win_team, float seconds,
                               const std::vector<std::string>& timed_out = {},
                               const std::string& zone_carrier = "", float zone_seconds = 0.0f) {
    std::ostringstream out;
    out << "battle\t" << (over ? 1 : 0) << "\t" << win_team << "\t" << seconds << "\n";
    if (!zone_carrier.empty()) {
        // A port assault: how long the flag carrier has held the zone.
        out << "zone\t" << naval::guard::field_text(zone_carrier) << "\t" << zone_seconds << "\n";
    }
    for (const std::string& name : timed_out) {
        // Names come from the roster; field_text keeps any stray tab or line
        // break from adding a field or a line the lobby would read.
        out << "timeout\t" << naval::guard::field_text(name) << "\n";
    }
    for (const BattleShip* listed : ships) {
        const BattleShip& ship = *listed;
        const naval::ModuleSlot* crew = naval::find_module(ship.loadout, "CREW");
        const auto kit = [&](const char* slot) {
            const naval::ModuleSlot* module = naval::find_module(ship.loadout, slot);
            return module != nullptr ? static_cast<int>(module->current_hp) : 0;
        };
        out << "ship\t" << naval::guard::field_text(ship.player_name) << "\t" << (ship.bot ? 1 : 0) << "\t"
            << static_cast<int>(ship.team) << "\t" << naval::guard::field_text(ship.loadout.preset_name) << "\t"
            << (ship.flooding.sunk ? "sunk" : ship.struck ? "struck" : "alive") << "\t" << ship.damage_dealt
            << "\t" << ship.damage_taken << "\t" << ship.kills << "\t" << (crew != nullptr ? crew->current_hp : 0.0f)
            << "\t" << ship.initial_crew;
        for (const char* slot : {"ARMOR_LEFT", "ARMOR_RIGHT", "ARMOR_FRONT", "ARMOR_BACK", "SAIL",
                                 "INTERNAL_STRUCTURE", "RUDDER", "WATER_PUMP"}) {
            out << "\t" << (ship.flooding.sunk ? 0.0f : naval::module_ratio(ship.loadout, slot));
        }
        out << "\t" << kit("REPAIR_ARMOR") << "," << kit("REPAIR_SAIL") << "," << kit("REPAIR_CREW")
            << "\t" << naval::guard::field_text(ship.fleet_owner) << "\n";
    }
    for (std::size_t target = 0; target < ships.size(); ++target) {
        const BattleShip& ship = *ships[target];
        float hull_hp = 0.0f;
        for (const char* slot : {"ARMOR_LEFT", "ARMOR_RIGHT", "ARMOR_FRONT", "ARMOR_BACK", "INTERNAL_STRUCTURE"}) {
            const naval::ModuleSlot* module = naval::find_module(ship.loadout, slot);
            hull_hp += module != nullptr ? module->base_hp : 0.0f;
        }
        out << "hp\t" << target << "\t" << hull_hp << "\t" << ship.killed_by << "\n";
        if (ship.limited_hold) {
            out << "ammo\t" << target << "\t" << ship.hold[0] << "," << ship.hold[1] << "," << ship.hold[2] << ","
                << ship.hold[3] << "\n";
        }
        for (std::size_t attacker = 0; attacker < ship.hull_damage_from.size(); ++attacker) {
            if (ship.hull_damage_from[attacker] > 0.0f || ship.crew_lost_to[attacker] > 0.0f) {
                out << "hit\t" << target << "\t" << attacker << "\t" << ship.hull_damage_from[attacker] << "\t"
                    << ship.crew_lost_to[attacker] << "\n";
            }
        }
        // Aim accuracy (a player stat): how many FIREs were measured and the
        // median gap from the server's ideal shot, as a share of the range.
        if (!ship.bot && !ship.aim_gaps.empty()) {
            out << "aim\t" << target << "\t" << ship.aim_gaps.size() << "\t" << median_of(ship.aim_gaps) << "\n";
        }
    }
    return out.str();
}

std::string battle_result_text(const std::vector<BattleShip>& ships, bool over, int win_team, float seconds,
                               const std::vector<std::string>& timed_out = {},
                               const std::string& zone_carrier = "", float zone_seconds = 0.0f) {
    std::vector<const BattleShip*> listed;
    listed.reserve(ships.size());
    for (const BattleShip& ship : ships) listed.push_back(&ship);
    return battle_result_text(listed, over, win_team, seconds, timed_out, zone_carrier, zone_seconds);
}

// The result file sits beside the roster: x.roster -> x.result.
std::string result_path(const std::string& roster) {
    const std::string suffix = ".roster";
    if (roster.size() > suffix.size() && roster.compare(roster.size() - suffix.size(), suffix.size(), suffix) == 0) {
        return roster.substr(0, roster.size() - suffix.size()) + ".result";
    }
    return roster + ".result";
}

// Replaces path with temporary in one step, so a reader sees the old file or
// the new one, never half of one. std::rename does that on POSIX; on Windows
// it refuses an existing target, and MoveFileEx can also fail for a moment
// while the lobby has the file open, so it is retried briefly.
void replace_file(const std::string& temporary, const std::string& path) {
#ifdef _WIN32
    for (int attempt = 0; attempt < 50; ++attempt) {
        if (MoveFileExA(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return;
        Sleep(2);
    }
    std::remove(temporary.c_str());
#else
    std::rename(temporary.c_str(), path.c_str());
#endif
}

void write_battle_result(const std::string& path, const std::string& text) {
    const std::string temporary = path + ".tmp";
    {
        // binary: the same bytes on every system (no \r\n on Windows).
        std::ofstream out(temporary, std::ios::trunc | std::ios::binary);
        if (!out) return;
        out << text;
    }
    replace_file(temporary, path);
}

// SHIP_SINKING: per board (front, back, left, right) the hole count above
// and below the waterline (ClientShipController boardHoles /
// underWaterBoardHoles). The game's panel shows both under "Leaks", so the
// holes above the water, which do not leak, are sent as none:
// one is counted once the sea reaches it.
std::vector<unsigned char> make_holes_context(const naval::FloodingState& flooding) {
    std::vector<unsigned char> context;
    for (int board = 0; board < 4; ++board) {
        context.push_back(0);
        context.push_back(flooding.underwater_holes[board]);
    }
    return context;
}

// ChangeMastHpMessage: byte mast | section << 3, CurrentSectionHp.
std::vector<unsigned char> make_mast_hp_context(int mast, int section, float current) {
    std::vector<unsigned char> context;
    context.push_back(static_cast<unsigned char>((mast & 7) | ((section & 7) << 3)));
    append_f32(context, current);
    return context;
}

// What a client that comes aboard mid-battle has missed of a ship's masts, for
// its SHIP_INIT makes them all whole: SYNC_MAST_HP for sections that are hurt
// (as `viewer` may see them), then a SECTION_DESTROY for every mast that is
// down, without the effects of its fall. One a mast, from its lowest fallen
// section up, as when it falls.
std::vector<std::vector<unsigned char>> make_masts_so_far(const BattleShip& ship, Viewer viewer) {
    std::vector<std::vector<unsigned char>> events;
    const auto& sections = ship.model.sections;
    float share = 1.0f;
    const std::vector<float> shown = shown_section_hp(ship, share);
    const naval::ModuleSlot* mast = naval::find_module(ship.loadout, "MAST");
    const bool captain = viewer == Viewer::Captain;
    std::vector<bool> on_fallen(sections.size(), false);  // stood on another that is down
    for (std::size_t section = 0; section < sections.size(); ++section) {
        if (ship.section_down[section] && sections[section].above >= 0) {
            on_fallen[static_cast<std::size_t>(sections[section].above)] = true;
        }
        const float whole = mast == nullptr ? 0.0f
            : naval::slot_attribute_or(ship.loadout, ship.modifiers, mast->slot_id, sections[section].hp_attribute, 0.0f);
        if (captain ? ship.section_hp[section] >= whole : share > 0.999f) continue;
        events.push_back(make_universal_ship_event(
            ship.scene_id, kEventSyncMastHp,
            make_mast_hp_context(sections[section].mast, sections[section].section,
                                 captain ? ship.section_hp[section] : shown[section])));
    }
    for (std::size_t lowest = 0; lowest < sections.size(); ++lowest) {
        if (!ship.section_down[lowest] || on_fallen[lowest]) continue;
        std::vector<unsigned char> destroyed{0};  // playEffects, then section ids
        for (int index = static_cast<int>(lowest); index >= 0; index = sections[static_cast<std::size_t>(index)].above) {
            const int id = sections[static_cast<std::size_t>(index)].destruction_id;
            if (id >= 0) destroyed.push_back(static_cast<unsigned char>(id));
        }
        if (destroyed.size() > 1) events.push_back(make_universal_ship_event(ship.scene_id, kEventSectionDestroy, destroyed));
    }
    return events;
}

// ShipFireMessage.Serialize has fixed-width fields: Side, decks, six floats,
// bullet/mode/distribution/gyro bytes, separate-audio mask, then BitMask72
// (two little-endian UInt64 values, side-cannon bits 0..127). Client preflight
// leaves both masks empty. The server sets the cannon mask to the guns it
// fired, and the separate-audio mask once those guns' bullet counts are known
// (assign_separate_audio), so the shooter's echoed FireCannons plays the gun
// sound instead of a group broadside.
constexpr std::size_t kShipFireMessageBytes = 49;
constexpr std::size_t kShipFireMaskOffset = 33;
constexpr std::size_t kShipFireSeparateAudioOffset = 31;
constexpr std::size_t kShipFireSideOffset = 0;
constexpr std::size_t kShipFireDecksOffset = 1;
constexpr std::size_t kShipFireModeOffset = 28;
constexpr std::size_t kShipFireDistributionOffset = 29;
constexpr unsigned char kFireModeSingle = 1;
// What a stock FIRE can carry at most (make_authoritative_fire_context).
constexpr float kMaxFireGameTime = 1e7f;      // seconds of battle clock
constexpr float kMaxFireZoneWidth = 1e4f;     // metres; enforce_aim cuts it to the hull's
constexpr float kMaxFireScaledAngle = 2.0f;   // x 90 degrees: a half turn
constexpr float kMaxFireSpread = 100.0f;      // settle modifier; enforce_aim caps it at 3
// A captain's game time further than this from the server's is replaced in
// the echoed FIRE (other captains read it).
constexpr float kFireGameTimeToleranceSeconds = 30.0f;
constexpr unsigned char kFireDistributionRandom = 0;
constexpr unsigned char kFireDistributionRollingFront = 1;
constexpr unsigned char kFireDistributionRollingBack = 2;

bool make_authoritative_fire_context(
    const ReceivedShipEvent& event, std::vector<unsigned char>& context) {
    if (!event.valid || event.event_type != kEventFire ||
        event.context_length != kShipFireMessageBytes) {
        return false;
    }
    const unsigned char* input = event.context;
    const std::uint16_t decks = static_cast<std::uint16_t>(input[1]) |
        (static_cast<std::uint16_t>(input[2]) << 8);
    if (input[0] > 4 || decks == 0 || input[27] > 6 || input[28] > 2 ||
        input[29] > 2) {
        return false;
    }
    // Time, target-zone, and dispersion values must be finite and within what
    // a stock client sends: the scaled angle is degrees / 90 and never past a
    // half turn (mortars wrap at +-180), the width and the spread are never
    // negative. Out-of-range values are refused, not clamped; enforce_aim
    // clamps the rest to the hull.
    for (std::size_t offset = 3; offset <= 23; offset += 4) {
        if (!std::isfinite(read_f32(input + offset))) {
            return false;
        }
    }
    const float game_time = read_f32(input + 3);
    const float width = read_f32(input + 15);
    const float scaled_angle = read_f32(input + 19);
    const float spread = read_f32(input + 23);
    if (std::fabs(game_time) > kMaxFireGameTime || width < 0.0f || width > kMaxFireZoneWidth ||
        std::fabs(scaled_angle) > kMaxFireScaledAngle || spread < 0.0f || spread > kMaxFireSpread) {
        return false;
    }
    context.assign(input, input + event.context_length);
    std::fill(context.begin() + kShipFireMaskOffset, context.end(), 0);
    // Focus distance: the client sends the zone distance itself, or 100 m
    // or 250 m when the sector is locked to a focus (ClientShipInput:
    // SectorLockedMode; ClientWeaponManager.PrepareFireCannons). Any other
    // value would converge every gun on a point of the sender's choosing.
    // The zone distance is clamped first (kMinZoneDistance..kMaxZoneDistance,
    // as plan_fired_bullets reads it) and written back, then the focus snaps
    // to it or to a lock distance.
    {
        const float zone = std::clamp(read_f32(context.data() + 7), kMinZoneDistance, kMaxZoneDistance);
        write_f32(context, 7, zone);
        const float focus = read_f32(context.data() + 11);
        float snapped = zone;
        for (const float allowed : {100.0f, 250.0f}) {
            if (std::fabs(focus - allowed) < std::fabs(focus - snapped)) snapped = allowed;
        }
        write_f32(context, 11, snapped);
    }
    // FireLaunchTimeDistributionMode.Random is not offered on this server
    // because it fires as a rolling broadside from
    // the bow, and the echoed FIRE tells the client so.
    if (context[kShipFireDistributionOffset] == kFireDistributionRandom) {
        context[kShipFireDistributionOffset] = kFireDistributionRollingFront;
    }
    return true;
}

struct FiredCannon {
    std::uint8_t deck = 0;
    std::uint8_t cannon = 0;
    int side_index = 0;
};

// Server side of WeaponManager.FireCannons: decks on the fired side whose bit
// is in ShootDecksMask, then each armed deck's cannons in the client's order
// (reversed for the left side, reversed again for Rolling_Back), skipping
// guns still reloading. Single fire stops after the first gun. Aim-angle and
// additional-deck distance limits are not modelled yet.
std::vector<FiredCannon> select_fired_cannons(
    const BattleShip& ship, const std::vector<unsigned char>& fire_context, float game_time) {
    const unsigned char side = fire_context[kShipFireSideOffset];
    const std::uint16_t decks_mask =
        static_cast<std::uint16_t>(fire_context[kShipFireDecksOffset]) |
        (static_cast<std::uint16_t>(fire_context[kShipFireDecksOffset + 1]) << 8);
    const bool single = fire_context[kShipFireModeOffset] == kFireModeSingle;
    const bool reverse =
        (side == 2) != (fire_context[kShipFireDistributionOffset] == kFireDistributionRollingBack);
    std::vector<FiredCannon> fired;
    for (std::size_t deck = 0; deck < ship.model.decks.size() && deck < 16; ++deck) {
        const auto& layout = ship.model.decks[deck];
        if (layout.side != side || (decks_mask & (1u << deck)) == 0 ||
            armed_deck_module(ship, layout) == nullptr) {
            continue;
        }
        const std::size_t count = layout.cannons.size();
        for (std::size_t order = 0; order < count; ++order) {
            const std::size_t cannon = reverse ? count - 1 - order : order;
            if (ship.reload_until[deck][cannon] > deck_reload_clock(ship, deck, game_time) || ship.destroyed[deck][cannon] ||
                (ship.flooded_mask & (std::uint32_t{1} << deck)) != 0) {
                continue;
            }
            fired.push_back({static_cast<std::uint8_t>(deck),
                             static_cast<std::uint8_t>(cannon),
                             layout.cannons[cannon].side_index});
            if (single) {
                return fired;
            }
        }
    }
    return fired;
}

// ShipHold.UseAmmo for one gun of a deck: Ball, Chain and Canister use one
// of their own and the gun's CANNON_GUNPOWDER_AMOUNT; Double Shot two balls
// and the powder; Double Charge one ball and twice the powder. hold[] is
// ball, chain, canister, gunpowder. Returns false (and takes nothing) when
// the hold cannot supply the shot. A gun without the attribute uses no
// powder (vanilla would refuse it; no shipped cannon lacks it).
bool take_shot_ammo(BattleShip& ship, std::size_t deck) {
    if (!ship.limited_hold) return true;
    const naval::ModuleSlot* module = armed_deck_module(ship, ship.model.decks[deck]);
    int powder = 0;
    if (module != nullptr && module->attributes) {
        const auto found = module->attributes->find("CANNON_GUNPOWDER_AMOUNT");
        powder = found == module->attributes->end() ? 0 : static_cast<int>(found->second.value + 0.5f);
    }
    const naval::ProjectileType* ammo = deck < ship.deck_ammo.size() ? ship.deck_ammo[deck] : nullptr;
    const int hold_type = ammo != nullptr ? ammo->hold_type : 0;
    std::array<std::int32_t, 4> need{};
    switch (hold_type) {
        case 1: need = {0, 1, 0, powder}; break;           // CHAIN
        case 2: need = {0, 0, 1, powder}; break;           // CANISTER
        case 3: need = {2, 0, 0, powder}; break;           // DOUBLESHOT
        case 4: need = {1, 0, 0, 2 * powder}; break;       // DOUBLECHARGE
        default: need = {1, 0, 0, powder}; break;          // BALL (and mortars)
    }
    for (std::size_t kind = 0; kind < need.size(); ++kind) {
        if (ship.hold[kind] < need[kind]) return false;
    }
    for (std::size_t kind = 0; kind < need.size(); ++kind) ship.hold[kind] -= need[kind];
    return true;
}

void set_fired_cannon_mask(std::vector<unsigned char>& fire_context,
                           const std::vector<FiredCannon>& fired) {
    std::fill(fire_context.begin() + kShipFireMaskOffset, fire_context.end(), 0);
    for (const auto& cannon : fired) {
        if (cannon.side_index >= 0 && cannon.side_index < 128) {
            fire_context[kShipFireMaskOffset + cannon.side_index / 8] |=
                static_cast<unsigned char>(1u << (cannon.side_index % 8));
        }
    }
}

// --- Fire zone, traverse spread and rolling launch (WeaponManager.FireCannons,
// FireZone, CalculateLaunchTimes). Side space is FireZone.ConvertToSideSpace:
// the fired side looks along +X and angles are degrees from +X towards +Z.

// Common/CannonDispersionTable: broadside launch-time spread in seconds,
// indexed by the largest per-deck bullet count; the detailed column applies
// when only one deck fires.
constexpr std::array<float, 20> kLaunchSpread = {
    0.5f, 0.7f, 1.0f, 1.0f, 1.75f, 1.75f, 3.0f, 3.0f, 3.0f, 3.0f,
    4.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f};
constexpr std::array<float, 20> kLaunchSpreadDetailed = {
    0.5f, 0.7f, 1.0f, 1.0f, 1.75f, 1.75f, 3.0f, 3.0f, 3.0f, 3.0f,
    3.0f, 3.0f, 3.0f, 3.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f};
// GlobalVariables GLOBAL_MAX_DISPERSION_MODIFIER: ceiling of the aim-settle
// modifier the client reports in HorizontalCannonDispersionModifier.
constexpr float kGlobalMaxDispersionModifier = 3.0f;
constexpr float kSingleShotChainDispersionModifier = 1.25f;
constexpr float kKnotsPerMetrePerSecond = 1.0f / 0.62f;
constexpr float kUiKnotsPerKnot = 0.9f;

Vec3 to_side_space(unsigned char side, Vec3 p) {
    switch (side) {
        case 2: return {-p.x, p.y, -p.z};
        case 0: return {p.z, p.y, -p.x};
        case 3: return {-p.z, p.y, p.x};
        default: return p;  // right and central
    }
}

Vec3 from_side_space(unsigned char side, Vec3 p) {
    switch (side) {
        case 2: return {-p.x, p.y, -p.z};
        case 0: return {-p.z, p.y, p.x};
        case 3: return {p.z, p.y, -p.x};
        default: return p;
    }
}

float side_space_angle(Vec3 value) {  // FireZone.CalcAngleSideSpace
    return std::atan2(value.z, value.x) * 180.0f / 3.14159265358979323846f;
}

Vec3 side_space_point(float angle_degrees, float distance) {
    const float radians = angle_degrees * 3.14159265358979323846f / 180.0f;
    return Vec3{std::cos(radians), 0.0f, std::sin(radians)} * distance;
}

Vec3 cross_up(Vec3 value) {  // Vector3.Cross(value, Vector3.up)
    return {-value.z, 0.0f, value.x};
}

Vec3 normalized(Vec3 value) {
    const float length = std::sqrt(dot(value, value));
    return length > 1e-6f ? value * (1.0f / length) : Vec3{};
}

Vec3 cannon_side_position(const naval::DeckLayoutDeck& deck, std::size_t cannon) {
    const auto& locator = deck.cannons[cannon];
    return to_side_space(deck.side, {locator.x, locator.y, locator.z});
}

struct DeckBorders {
    Vec3 tangent;          // first gun minus last gun, side space
    float left_offset = 0.0f;   // first gun along the tangent
    float right_offset = 0.0f;  // last gun along the tangent
};

DeckBorders deck_borders(const naval::DeckLayoutDeck& deck) {
    DeckBorders borders;
    const Vec3 first = cannon_side_position(deck, 0);
    const Vec3 last = cannon_side_position(deck, deck.cannons.size() - 1);
    borders.tangent = normalized(first - last);
    borders.left_offset = dot(first, borders.tangent);
    borders.right_offset = dot(last, borders.tangent);
    return borders;
}

float zone_width_modifier(unsigned char side) {
    return side == 0 || side == 3 ? 0.2f : side == 4 ? 0.0f : 1.0f;
}

float zone_angle_limit_degrees(const naval::FireZoneStats& stats, unsigned char side) {
    return side == 0 || side == 3 ? stats.max_horizontal_angle * 0.5f
        : side == 4               ? 180.0f
                                  : stats.max_horizontal_angle;
}

// The fire zone's stats with the captain's perks and books (Brawler widens
// FIREZONE_MAX_HORIZONTAL_ANGLE); the loadout keeps only the hull's values.
naval::FireZoneStats effective_fire_zone(const BattleShip& ship) {
    static const std::string width = "FIREZONE_HORIZONTAL_WIDTH";
    static const std::string angle = "FIREZONE_MAX_HORIZONTAL_ANGLE";
    static const std::string per_degree = "FIREZONE_DISPERSION_MODIFIER_PER_DEGREE";
    naval::FireZoneStats stats = ship.loadout.fire_zone;
    stats.horizontal_width =
        naval::ship_attribute_or(ship.loadout, ship.modifiers, width, stats.horizontal_width);
    stats.max_horizontal_angle =
        naval::ship_attribute_or(ship.loadout, ship.modifiers, angle, stats.max_horizontal_angle);
    stats.dispersion_per_degree =
        naval::ship_attribute_or(ship.loadout, ship.modifiers, per_degree, stats.dispersion_per_degree);
    return stats;
}

// --- Server-side aim ---
// The client turns its fire zone at the guns' traverse speed and lets the
// aim spread settle (FireZone.UpdateZone, UpdateDispersionModifier). The
// server keeps both itself, per side, and holds each FIRE to them. An honest
// client's shots pass unchanged. Between shots a captain's client reports
// where its guns point (take_aim_report, CaptainGuns).
//
// Allowance for network timing: a shot may reach the server later than the
// previous one did relative to when they were fired.
constexpr float kAimJitterSeconds = 0.3f;
constexpr float kAimTraverseSlack = 1.05f;      // times the traverse speed
constexpr float kAimTraverseToleranceDeg = 0.25f;
constexpr float kAmmoChangeSeconds = 2.0f;      // the client may still aim with the old ammunition
constexpr float kShotAngleSlackDeg = 0.1f;     // a captain's shot against the report before it: rounding
constexpr float kGunRaiseDegPerS = 10.0f;       // FireZone.zoneVerticalAngleInterpSpeed; an eighth for mortars

struct SideAimStats {
    float traverse_deg_per_s = 0.0f;  // 0: unknown, not limited
    float settle_speed = 0.0f;        // CANNON_DISPERSION_REDUCTION_SPEED
    float settle_per_degree = 0.0f;   // CANNON_DISPERSION_REDUCTION_ANGLE_CHANGE_MULTIPLIER
};

// FireZoneManager.UpdateFireZonesParameters: the largest value over the
// side's armed decks; the traverse is a deck's CANNON_FIREZONE_HORIZONTAL_
// ROTATION_SPEED when one has it, else the hull's FIREZONE_HORIZONTAL_
// ROTATION_SPEED (x4 for mortars, GetZoneRotationSpeedModifierForSide).
SideAimStats side_aim_stats(const BattleShip& ship, unsigned char side) {
    static const std::string deck_traverse = "CANNON_FIREZONE_HORIZONTAL_ROTATION_SPEED";
    static const std::string settle_speed = "CANNON_DISPERSION_REDUCTION_SPEED";
    static const std::string settle_per_degree = "CANNON_DISPERSION_REDUCTION_ANGLE_CHANGE_MULTIPLIER";
    static const std::string hull_traverse = "FIREZONE_HORIZONTAL_ROTATION_SPEED";
    SideAimStats stats;
    float deck_rate = 0.0f;
    for (const auto& deck : ship.model.decks) {
        if (deck.side != side) continue;
        const naval::ModuleSlot* module = armed_deck_module(ship, deck);
        if (module == nullptr) continue;
        const auto attribute = [&](const std::string& name) {
            return naval::slot_attribute_or(ship.loadout, ship.modifiers, module->slot_id, name, 0.0f);
        };
        deck_rate = std::max(deck_rate, attribute(deck_traverse));
        stats.settle_speed = std::max(stats.settle_speed, attribute(settle_speed));
        stats.settle_per_degree = std::max(stats.settle_per_degree, attribute(settle_per_degree));
    }
    stats.traverse_deg_per_s = deck_rate > 0.0f
        ? deck_rate
        : naval::ship_attribute_or(ship.loadout, ship.modifiers, hull_traverse, 0.0f) *
            (side == 4 ? 4.0f : 1.0f);
    return stats;
}

float wrapped_degrees(float degrees) {
    degrees = std::fmod(degrees + 180.0f, 360.0f);
    if (degrees < 0.0f) degrees += 360.0f;
    return degrees - 180.0f;
}

float traverse_speed(BattleShip& ship, unsigned char side) {
    float& speed = ship.gun_aim.speed[side];
    if (speed < 0.0f) speed = side_aim_stats(ship, side).traverse_deg_per_s;
    return speed;
}

// SHIP_INPUT's aim report (client/loader/AimReport.cs). In the stock content:
// the `aiming` byte's top bit says there is one and bits 4 to 6 name the side
// being turned; the i16 is how far, scaled as FIRE's (1 = 90 degrees) times
// 16000 (the stock client sends the mortars' angle whatever is being aimed);
// interpolatorTime, which the server has no use for, is the report's own
// seconds. After the stock content, twelve bytes more:
//   25 u8  the camera (DemoLook.Camera), with kAimTurning, kAimShot, kAimKeys
//   26 i16 the guns' height, and 28 i16 the height aimed for (x 360)
//   30 i16 where the captain looks, off the bow (x 180), and 32 i16 how high (x 360)
//   34 u16 how high the camera is above the sea, centimetres
//   36 u8  its field of view, degrees
constexpr std::size_t kInputContentBytes = 25;
constexpr std::size_t kAimedInputBytes = 37;
constexpr unsigned char kAimReported = 0x80;
constexpr float kAimReportScale = 16000.0f;
constexpr unsigned char kAimTurning = 0x10;  // the guns follow the look
constexpr unsigned char kAimShot = 0x20;     // sent just before a shot
constexpr unsigned char kAimKeys = 0x40;     // the full broadside keys
constexpr unsigned char kAimUnseen = 0x80;   // the screen did not show the look the guns followed
constexpr float kAimHeightScale = 360.0f;
constexpr float kAimYawScale = 180.0f;
enum class AimCamera : unsigned char { None, Free, AimingFree, Firing, Aiming, Mortar, Spyglass, Death, Flying };

struct AimReport {
    unsigned char side = 0;
    float angle_deg = 0.0f;
    float sent = 0.0f;
    AimCamera camera = AimCamera::None;
    bool turning = false, shot = false, keys = false;
    float up_deg = 0.0f, up_wanted_deg = 0.0f;
    float look_deg = 0.0f, look_up_deg = 0.0f;  // off the bow to starboard, and above the horizon
    float camera_height = 0.0f;
};

bool decode_aim_report(const ReceivedUniversal& received, AimReport& report) {
    if (received.content_length != kAimedInputBytes) return false;
    const unsigned char* data = received.content;
    const auto i16 = [&](std::size_t at) { return static_cast<float>(static_cast<std::int16_t>(data[at] | data[at + 1] << 8)); };
    report.side = (data[14] >> 4) & 7;
    const unsigned char camera = data[25] & 0x0f;
    if (!(data[14] & kAimReported) || report.side >= naval::guard::CaptainGuns::kSides ||
        camera > static_cast<unsigned char>(AimCamera::Flying)) return false;
    report.angle_deg = i16(23) / kAimReportScale * 90.0f;
    report.sent = read_f32(data + 19);
    report.camera = static_cast<AimCamera>(camera);
    // Guns follow what the captain sees, nothing else.
    report.turning = (data[25] & kAimTurning) != 0 && (data[25] & kAimUnseen) == 0;
    report.shot = data[25] & kAimShot;
    report.keys = data[25] & kAimKeys;
    report.up_deg = i16(26) / kAimHeightScale;
    report.up_wanted_deg = i16(28) / kAimHeightScale;
    report.look_deg = i16(30) / kAimYawScale;
    report.look_up_deg = i16(32) / kAimHeightScale;
    report.camera_height = static_cast<float>(data[34] | data[35] << 8) * 0.01f;
    return std::isfinite(report.sent);
}

float within_zone(const naval::FireZoneStats& zone, unsigned char side, float angle_deg) {
    const float limit = zone_angle_limit_degrees(zone, side);
    return side == 4 ? wrapped_degrees(angle_deg) : std::clamp(angle_deg, -limit, limit);
}

// The deck a side is aimed with (WeaponManager.RecalculateMainDeckIndices):
// the fastest guns, the higher ones between equals. -1: none.
int aiming_deck(const BattleShip& ship, unsigned char side, const naval::ProjectileType* ammo, naval::guard::ZoneGuns& guns);

// How far that side stands up from the sea, degrees, as the game adds it to
// what its guns can do (BaseShipController.UpdateDecksAimingAnglesShipRoll).
float side_heel(const BattleShip& ship, unsigned char side);

// What the side's guns can be raised and lowered to, heel included.
struct GunLimits { float bottom = -90.0f, top = 90.0f; };
GunLimits gun_limits(const BattleShip& ship, unsigned char side, int deck) {
    static const std::string top_angle = "CANNON_MIN_ANGLE", bottom_angle = "CANNON_MAX_ANGLE";
    const naval::ModuleSlot* module = deck < 0 ? nullptr : armed_deck_module(ship, ship.model.decks[static_cast<std::size_t>(deck)]);
    if (module == nullptr) return {};
    const float heel = side_heel(ship, side);
    return {heel - naval::slot_attribute_or(ship.loadout, ship.modifiers, module->slot_id, bottom_angle, 90.0f),
            heel + naval::slot_attribute_or(ship.loadout, ship.modifiers, module->slot_id, top_angle, 90.0f)};
}

// What the guns turn to for a captain who looks there (ClientShipInput.
// UpdateCamera): the aiming view's own direction, its height drawn 1.5 times
// as steep above the horizon and measured to the sea under the crosshair
// below it; the firing view points straight out and a little up. The height
// comes from the client's exact figures, held to `slack` degrees of the
// server's, whose ship may be a wave apart.
constexpr float kAimHudScale = 1.5f;
constexpr float kAimHeightSlackDeg = 0.02f;    // the arithmetic and the rounding
constexpr float kAimHeelSlackDeg = 1.5f;       // where the ship's heel comes in
constexpr float kAimCameraSlackMetres = 1.0f;  // the camera's height, over the waves

naval::guard::CaptainGuns::Aim aim_for_look(const BattleShip& ship, const AimReport& report) {
    static constexpr float kSideYaw[] = {0.0f, 90.0f, -90.0f, 180.0f, 90.0f};
    naval::guard::ZoneGuns guns;
    const int index = aiming_deck(ship, report.side, nullptr, guns);
    const GunLimits limits = gun_limits(ship, report.side, index);
    const float wanted = report.up_wanted_deg;
    if (report.camera == AimCamera::Firing || report.camera == AimCamera::Flying) {
        const float up = limits.bottom + (limits.top - limits.bottom) * 0.3f;
        return {0.0f, index < 0 ? wanted : std::clamp(wanted, up - kAimHeelSlackDeg, up + kAimHeelSlackDeg)};
    }
    const float across = within_zone(effective_fire_zone(ship), report.side, -wrapped_degrees(report.look_deg - kSideYaw[report.side]));
    if (index < 0) return {across, wanted};
    const float down = -report.look_up_deg * 3.14159265358979323846f / 180.0f;
    if (report.camera == AimCamera::Mortar) {
        // Where the crosshair meets the sea, at the steeper of the two heights
        // that reach it (Ballistic.GetHigherAngle).
        const float reach = down > 1e-4f ? report.camera_height / std::tan(down) : 0.0f;
        const double power = guns.speed * guns.speed, g = guns.gravity;
        const double far = std::min<double>(reach, std::sqrt(std::max(0.0, power * power - 2.0 * g * guns.altitude * power)) / std::fabs(g));
        const double half = g * far * far / (2.0 * power);
        float up = limits.top;
        if (std::fabs(half) > 1e-5) {
            up = static_cast<float>(std::atan((-far - std::sqrt(std::max(0.0, far * far - 4.0 * half * (guns.altitude + half)))) / (2.0 * half)) *
                                    180.0 / 3.14159265358979323846);
            up = std::clamp(up, limits.bottom, std::max(limits.bottom, limits.top));
        }
        return {across, std::clamp(wanted, up - kAimHeelSlackDeg, up + kAimHeelSlackDeg)};
    }
    if (report.look_up_deg >= 0.0f) {
        const float up = report.look_up_deg / kAimHudScale;
        return {across, std::clamp(wanted, up - kAimHeightSlackDeg, up + kAimHeightSlackDeg)};
    }
    const auto& deck = ship.model.decks[static_cast<std::size_t>(index)];
    const Vec3 camera{deck.aim_x, deck.aim_y, deck.aim_z};
    const auto gun = [&](std::size_t n) { return Vec3{deck.cannons[n].x, deck.cannons[n].y, deck.cannons[n].z}; };
    const Vec3 along = normalized(gun(deck.cannons.size() - 1) - gun(0)), off = camera - gun(0);
    const Vec3 beside = off - along * dot(off, along);
    const float ours = ship_point_to_world(ship.motion, camera).y;
    const float height = std::clamp(report.camera_height, ours - kAimCameraSlackMetres, ours + kAimCameraSlackMetres);
    const float reach = std::max(0.0f, height / std::tan(down) - std::sqrt(dot(beside, beside)));
    const float up = std::max(static_cast<float>(naval::guard::zone_height_for(guns, reach)), std::min(limits.bottom, 0.0f));
    return {across, std::clamp(wanted, up - 0.1f, std::min(0.0f, up + 0.1f))};
}

naval::guard::GunSpread::Rate spread_rate(const BattleShip& ship, unsigned char side) {
    const SideAimStats stats = side_aim_stats(ship, side);
    return {stats.settle_speed, stats.settle_per_degree * stats.settle_speed};
}

void take_aim_report(BattleShip& ship, const AimReport& report, float now) {
    naval::guard::CaptainGuns::Report taken;
    taken.side = report.side;
    taken.guns = {within_zone(effective_fire_zone(ship), report.side, report.angle_deg), report.up_deg};
    // The guns follow the look in these views and no other.
    taken.turning = report.turning && (report.camera == AimCamera::Aiming || report.camera == AimCamera::Mortar ||
                                       report.camera == AimCamera::Firing || report.camera == AimCamera::Flying);
    if (taken.turning && !report.keys) taken.look = aim_for_look(ship, report);
    else taken.look.up = ship.gun_aim.guns.last_height();  // the keys put a side to the height last looked for
    taken.shot = report.shot;
    taken.keys = report.keys;
    taken.sent = report.sent;
    ship.gun_aim.guns.report(taken, {traverse_speed(ship, report.side), report.side == 4 ? kGunRaiseDegPerS * 0.125f : kGunRaiseDegPerS}, now);
    ship.gun_aim.spread.at(report.side, ship.gun_aim.guns.guns(report.side), spread_rate(ship, report.side), now, report.keys);
}

// The zone distance a captain's shot may have for guns held at `up` degrees:
// its own when the game would draw it there, give or take what the report
// rounds off and the guns' place on the server's hull, else the game's.
constexpr float kZoneHeightSlackDeg = 0.03f;
constexpr float kZoneDistanceSlack = 1.0f;  // metres
float zone_distance_for(const BattleShip& ship, unsigned char side, float up, float claimed, float now) {
    float best = claimed;
    float gap = std::numeric_limits<float>::infinity();
    for (const bool before : {false, true}) {  // the ammunition loaded, and the one just changed from
        if (before && (side >= ship.gun_aim.ammo_until.size() || now > ship.gun_aim.ammo_until[side] || ship.gun_aim.ammo_before[side] == nullptr)) continue;
        naval::guard::ZoneGuns guns;
        if (aiming_deck(ship, side, before ? ship.gun_aim.ammo_before[side] : nullptr, guns) < 0) return claimed;
        const auto at = [&](float height) {
            return std::clamp(static_cast<float>(naval::guard::zone_distance_at(guns, height)), kMinZoneDistance, kMaxZoneDistance);
        };
        const float a = at(up - kZoneHeightSlackDeg), b = at(up + kZoneHeightSlackDeg);
        if (std::isfinite(claimed) && claimed >= std::min(a, b) - kZoneDistanceSlack && claimed <= std::max(a, b) + kZoneDistanceSlack) return claimed;
        const float exact = at(up);
        if (std::fabs(exact - claimed) < gap || !std::isfinite(claimed)) {
            gap = std::fabs(exact - claimed);
            best = exact;
        }
    }
    return best;
}

// Rewrites a FIRE context (scaled horizontal angle at 19, settle modifier at
// 23) to what the guns could reach and remembers it. `reported`: a captain's
// shot, held to their client's aim reports; a bot sends none, so its guns are
// held to what they turn between its shots.
void enforce_aim(BattleShip& ship, std::vector<unsigned char>& context, float now, bool reported) {
    const unsigned char side = context[kShipFireSideOffset];
    if (side >= ship.aim.size()) return;
    AimTrack& track = ship.aim[side];
    const naval::FireZoneStats zone = effective_fire_zone(ship);
    const SideAimStats stats = side_aim_stats(ship, side);
    // The echoed FIRE goes to every captain: its time and width are the
    // server's to bound too. The time stays the captain's when close.
    const float claimed_time = read_f32(context.data() + 3);
    if (!std::isfinite(claimed_time) || std::fabs(claimed_time - now) > kFireGameTimeToleranceSeconds) {
        write_f32(context, 3, now);
    }
    const float claimed_width = read_f32(context.data() + 15);
    const float width_limit = zone.horizontal_width * zone_width_modifier(side);
    if (!std::isfinite(claimed_width) || claimed_width < 0.0f || claimed_width > width_limit) {
        write_f32(context, 15, std::isfinite(claimed_width) ? std::clamp(claimed_width, 0.0f, width_limit) : 0.0f);
    }
    const float claimed = read_f32(context.data() + 19) * 90.0f;
    float angle = !std::isfinite(claimed) ? (track.known ? track.angle_deg : 0.0f)
        : within_zone(zone, side, claimed);
    if (!std::isfinite(angle)) angle = 0.0f;
    if (reported) {
        // A captain's shot leaves from where the report before it put the
        // guns; what the shot itself says is only kept when it agrees.
        const naval::guard::CaptainGuns::Aim held = ship.gun_aim.guns.shot(side, now);
        const float off = side == 4 ? wrapped_degrees(angle - held.across) : angle - held.across;
        if (std::fabs(off) > kShotAngleSlackDeg) angle = held.across;
        const float asked = read_f32(context.data() + 7);
        const float distance = zone_distance_for(ship, side, held.up, asked, now);
        if (distance != asked) {
            if (read_f32(context.data() + 11) == asked) write_f32(context, 11, distance);  // not locked to 100 or 250 m
            write_f32(context, 7, distance);
            LogLine() << "Range rewritten: scene=" << ship.scene_id << " side=" << static_cast<int>(side)
                      << " " << asked << " m -> " << distance << " m, guns at " << held.up << " degrees\n";
        }
    }
    float moved = 0.0f;
    float elapsed = 0.0f;
    if (track.known) {
        elapsed = std::max(0.0f, now - track.time) + kAimJitterSeconds;
        const float delta = side == 4 ? wrapped_degrees(angle - track.angle_deg) : angle - track.angle_deg;
        const float reach = stats.traverse_deg_per_s * elapsed * kAimTraverseSlack + kAimTraverseToleranceDeg;
        // ClientShipInput.MakeForceFire snaps the zone straight to 0
        // (FireZone.ResetAngles) without raising the spread.
        const bool reset = claimed == 0.0f;
        if (!reported && stats.traverse_deg_per_s > 0.0f && std::fabs(delta) > reach && !reset) {
            const float allowed = std::clamp(delta, -reach, reach);
            angle = side == 4 ? wrapped_degrees(track.angle_deg + allowed) : track.angle_deg + allowed;
            moved = reach;
        } else {
            moved = reset && std::fabs(delta) > reach ? 0.0f : std::fabs(delta);
        }
    }
    // FireZone.IncreaseDispersionModifier / UpdateDispersionModifier: each
    // degree turned adds settle_per_degree x settle_speed (never above the
    // maximum), and the spread falls back toward the angle's minimum at
    // settle_speed per second. The lowest an honest spread can be is every
    // turn first, capped, then the longest settle the time allows.
    const float minimum = std::clamp(1.0f + std::fabs(angle) * zone.dispersion_per_degree, 1.0f, 5.0f);
    float floor_spread = minimum;
    if (reported) {
        floor_spread = std::max(minimum, ship.gun_aim.spread.least(side, spread_rate(ship, side), now));
    } else if (track.known) {
        const float turned = std::min(track.spread + moved * stats.settle_per_degree * stats.settle_speed,
                                      kGlobalMaxDispersionModifier);
        floor_spread = std::max(minimum, turned - stats.settle_speed * elapsed);
    }
    floor_spread = std::min(floor_spread, kGlobalMaxDispersionModifier);
    const float claimed_spread = read_f32(context.data() + 23);
    const float spread = std::max(std::isfinite(claimed_spread)
                                      ? std::min(claimed_spread, kGlobalMaxDispersionModifier)
                                      : kGlobalMaxDispersionModifier,
                                  floor_spread);
    if (std::fabs(angle - claimed) > 0.01f || spread != claimed_spread) {
        write_f32(context, 19, angle / 90.0f);
        write_f32(context, 23, spread);
        // A raise from below the angle's minimum is the old clamp, not a
        // rewrite; anything else means the client claimed more than it had.
        if (std::fabs(angle - claimed) > 0.01f ||
            (claimed_spread < floor_spread - 0.01f && floor_spread > minimum + 0.01f)) {
            LogLine() << "Aim rewritten: scene=" << ship.scene_id << " side=" << static_cast<int>(side)
                      << " angle " << claimed << " -> " << angle << " spread " << claimed_spread
                      << " -> " << spread << "\n";
        }
    }
    // ClientShipInput: every aimed shot (volley or single) ends with
    // ResetActiveZoneDispersion, the side's spread back to its maximum, so
    // the aim must settle again (0.3 per second, about 6.7 s). The quick-
    // fire keys (MakeForceFire) fire at exactly 0 and keep the spread.
    // Only finite values are remembered.
    const float kept_spread = claimed == 0.0f ? spread : kGlobalMaxDispersionModifier;
    if (reported && !ship.gun_aim.guns.by_keys()) ship.gun_aim.spread.fired(side);
    track = {true, std::isfinite(angle) ? angle : 0.0f, now,
             std::isfinite(kept_spread) ? kept_spread : kGlobalMaxDispersionModifier};
}

// One bullet the server has scheduled. The target is a ship-space water point:
// like the client's gyroscope launch, the gun re-aims at it from wherever the
// ship is when the bullet actually leaves.
struct PlannedBullet {
    float launch_time = 0.0f;
    std::uint8_t deck = 0;
    std::uint8_t cannon = 0;
    std::uint8_t shot_index = 0;  // pellet within the gun, WeaponManager ShotIndex
    bool play_separate_audio = false;
    Vec3 ship_space_target;
    // Where it was aimed and how far from there it may fall, each way: half of
    // these to either side (--check-shots holds a recorded ball against them).
    Vec3 aim;
    Vec3 across;
    Vec3 along;
};

// Own-ship half of WeaponManager.CalculateAppropriateFireSoundParameters.
// Observers recompute this in FireCannons callMode 0, including the enemy
// distance table. The shooter's client (callMode 1) does not: it plays the
// group sound for every deck missing from the echoed mask, and the gun sound
// only for FIRE_BULLET packets whose flag is set. Nostalgia's server forwards
// that flag; the thresholds below are the same in both clients.
void own_ship_group_sound(int bullets, bool detailed, int& group_type, int& group_count) {
    group_type = 0;
    group_count = 0;
    if (detailed) {
        if (bullets <= 7) return;
        if (bullets <= 13) {
            group_count = 6;
            return;
        }
        group_type = 1;
        group_count = 12;
        return;
    }
    if (bullets >= 10) {
        group_type = 1;
        group_count = 12;
        return;
    }
    if (bullets >= 5) group_count = 6;
}

// WeaponManager.FireCannons, callMode 0, on the bullet list before it is
// sorted into launch order. A deck drops out of the group broadside when the
// scheme forces per-gun audio or the deck has at most five bullets. The first
// pellet of each of its guns then plays that gun's own sound, and a spread of
// the leftover count plays too. bForceSeparateAudioEffects and
// ShipDeck.bPlaySeparateAudioEffects stay at the client default, false.
std::uint16_t assign_separate_audio(std::vector<PlannedBullet>& bullets, std::size_t deck_count) {
    std::vector<int> per_deck(deck_count, 0);
    for (const auto& bullet : bullets) {
        if (bullet.deck < deck_count) ++per_deck[bullet.deck];
    }
    int firing = 0;
    for (int count : per_deck) firing += count > 0 ? 1 : 0;
    const bool detailed = firing == 1;
    std::uint16_t mask = 0;
    const int limit = static_cast<int>(std::min<std::size_t>(deck_count, 16));
    std::vector<int> remain(static_cast<std::size_t>(limit), 0);
    for (int deck = 0; deck < limit; ++deck) {
        const int count = per_deck[static_cast<std::size_t>(deck)];
        if (count <= 0) continue;
        int group_type = 0;
        int group_count = 0;
        own_ship_group_sound(count, detailed, group_type, group_count);
        const int remaining = std::max(count - group_count, 0);
        const int cap = detailed ? 6 : 3;  // DetailedMax and RistrictedMax remain counts
        remain[static_cast<std::size_t>(deck)] = std::min(remaining, cap);
        const bool force = group_count == 0 && group_type == 0 && detailed;
        if (force || count <= 5) mask = static_cast<std::uint16_t>(mask | (1u << deck));
    }
    for (auto& bullet : bullets) {
        bullet.play_separate_audio =
            bullet.deck < 16 && bullet.shot_index == 0 && (mask & (1u << bullet.deck)) != 0;
    }
    for (int deck = 0; deck < limit; ++deck) {
        const int count = per_deck[static_cast<std::size_t>(deck)];
        const int extra = remain[static_cast<std::size_t>(deck)];
        if (count == 0 || extra == 0 || extra == count) continue;
        std::vector<std::size_t> on_deck;
        for (std::size_t index = bullets.size(); index-- > 0;) {
            if (bullets[index].deck == deck) on_deck.push_back(index);
        }
        if (on_deck.empty()) continue;
        const float step = static_cast<float>(count) / static_cast<float>(extra);
        for (int n = 0; n < extra; ++n) {
            const int pick = std::clamp(static_cast<int>(step * static_cast<float>(n)), 0,
                                        static_cast<int>(on_deck.size()) - 1);
            bullets[on_deck[static_cast<std::size_t>(pick)]].play_separate_audio = true;
        }
    }
    return mask;
}

// The fire zone's anchor on a side: the side's longest deck, between its
// border guns at the deck's aiming-camera position (side space, flat).
// `alpha` is where the origin lies between the border guns, kept to 0..1;
// `deck` is -1 when the side has no guns.
struct ZoneAnchor {
    int deck = -1;
    Vec3 origin;
    float alpha = 0.0f;
};

ZoneAnchor fire_zone_anchor(const BattleShip& ship, unsigned char side) {
    ZoneAnchor result;
    float zone_span = 0.0f;
    for (std::size_t index = 0; index < ship.model.decks.size(); ++index) {
        const auto& deck = ship.model.decks[index];
        if (deck.side != side || deck.cannons.empty()) {
            continue;
        }
        const DeckBorders borders = deck_borders(deck);
        const float span = std::fabs(borders.right_offset - borders.left_offset);
        if (result.deck == -1 || span > zone_span) {
            result.deck = static_cast<int>(index);
            zone_span = span;
        }
    }
    if (result.deck == -1) {
        return result;
    }
    const auto& anchor = ship.model.decks[result.deck];
    const Vec3 left_gun = cannon_side_position(anchor, 0);
    const Vec3 right_gun = cannon_side_position(anchor, anchor.cannons.size() - 1);
    const float border_distance = std::sqrt(dot(right_gun - left_gun, right_gun - left_gun));
    float origin_alpha = 0.0f;
    if (border_distance > 0.01f) {
        const Vec3 aim = to_side_space(side, {anchor.aim_x, anchor.aim_y, anchor.aim_z});
        origin_alpha = dot(aim - left_gun, (right_gun - left_gun) * (1.0f / border_distance)) /
            border_distance;
    }
    const Vec3 left_flat{left_gun.x, 0.0f, left_gun.z};
    const Vec3 right_flat{right_gun.x, 0.0f, right_gun.z};
    result.origin = left_flat * (1.0f - origin_alpha) + right_flat * origin_alpha;
    result.alpha = std::clamp(origin_alpha, 0.0f, 1.0f);
    return result;
}

// One gun's shot rectangle at `zone_distance`, metres: across the line of
// fire and along it (CalcShipCannonFiringRandomRectanglePoint).
struct GunSpread {
    float across = 0.0f;
    float along = 0.0f;
};

GunSpread gun_spread(const BattleShip& ship, std::size_t deck_index, float zone_distance,
                     float dispersion_modifier, bool single) {
    const auto& deck = ship.model.decks[deck_index];
    const naval::ModuleSlot& module = *armed_deck_module(ship, deck);
    // AvailableProjectiles[loaded].dispersionMultiplier; the shipped
    // client's DeckSideDispersionModifiers is empty, so 1.
    const naval::ProjectileType* ammo = deck_index < ship.deck_ammo.size() ? ship.deck_ammo[deck_index] : nullptr;
    const float projectile_multiplier = ammo != nullptr ? ammo->dispersion : 1.0f;
    const float per100 = naval::slot_attribute_or(
        ship.loadout, ship.modifiers, module.slot_id, "CANNON_DISPERSION_PER100M",
        module.cannon_dispersion_per100m) * projectile_multiplier;
    const float vertical_per100 = naval::slot_attribute_or(
        ship.loadout, ship.modifiers, module.slot_id, "CANNON_DISPERSION_VERTICAL_PER100M",
        module.cannon_dispersion_vertical_per100m) * projectile_multiplier;
    const float speed_ui_knots =
        std::fabs(ship.motion.speed_mps) * kKnotsPerMetrePerSecond * kUiKnotsPerKnot;
    const float speed_modifier = module.cannon_dispersion_speed_curve.empty()
        ? 0.0f
        : naval::evaluate_curve(module.cannon_dispersion_speed_curve.data(),
                                module.cannon_dispersion_speed_curve.size(),
                                speed_ui_knots);
    // GetSmoothedShipPitchAndRoll is not modelled; shipped cannons use a
    // zero pitching modifier.
    float horizontal_spread = per100 * (zone_distance / 100.0f) *
        (dispersion_modifier + speed_modifier);
    if (deck.side == 4) {
        horizontal_spread *= std::max(0.001f, 1.0f + naval::ship_attribute_or(
            ship.loadout, ship.modifiers, "PERK_MORTAR_DISPERSION_MODIFIER", 0.0f));
    } else if (module.cannon_type == 3) {  // CannonType.Carronade
        horizontal_spread *= std::max(0.001f, 1.0f + naval::ship_attribute_or(
            ship.loadout, ship.modifiers, "PERK_CARRONADE_DISPERSION_MODIFIER", 0.0f));
    }
    if (single && ammo != nullptr && ammo->damage_type == naval::kDamageChain) {
        horizontal_spread *= kSingleShotChainDispersionModifier;
    }
    const float range_spread = per100 == 0.0f || vertical_per100 == 0.0f
        ? horizontal_spread
        : horizontal_spread * (vertical_per100 / per100);
    return {horizontal_spread, range_spread};
}

// Whose luck a shot draws on (common/shot_luck.h): the round's, for this
// ship's how manieth shot.
struct ShotLuck {
    const naval::luck::Shots& round;
    int ship;
    int shot;
};

// luck: where in its spread each ball falls; none: `random` says.
std::vector<PlannedBullet> plan_fired_bullets(
    const BattleShip& ship, const std::vector<unsigned char>& fire_context,
    const std::vector<FiredCannon>& fired, float game_time, std::mt19937& random,
    std::uint16_t& separate_audio_mask, const ShotLuck* luck = nullptr) {
    separate_audio_mask = 0;
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    const unsigned char side = fire_context[kShipFireSideOffset];
    const bool single = fire_context[kShipFireModeOffset] == kFireModeSingle;
    const unsigned char distribution = fire_context[kShipFireDistributionOffset];
    const naval::FireZoneStats stats = effective_fire_zone(ship);
    // The zone is client aim input; the client limits it by the guns' top
    // elevation and trajectory (a longer --cannon-flight-scale reaches
    // farther). 5000 m only rejects nonsense, so such shots are not cut short.
    const float zone_distance = std::clamp(read_f32(fire_context.data() + 7), kMinZoneDistance, kMaxZoneDistance);
    // make_authoritative_fire_context snapped the focus to the zone or a lock
    // distance; clamp it the same way in case a context came another way.
    const float focus_distance =
        std::clamp(read_f32(fire_context.data() + 11), kMinZoneDistance, kMaxZoneDistance);
    const float zone_width = std::clamp(read_f32(fire_context.data() + 15), 0.0f,
                                        stats.horizontal_width * zone_width_modifier(side));
    const float angle_limit = zone_angle_limit_degrees(stats, side);
    const float scaled_angle = std::clamp(read_f32(fire_context.data() + 19),
                                          -angle_limit / 90.0f, angle_limit / 90.0f);
    const float min_dispersion_modifier = std::clamp(
        1.0f + std::fabs(scaled_angle * 90.0f) * stats.dispersion_per_degree, 1.0f, 5.0f);
    const float dispersion_modifier = std::max(
        std::clamp(read_f32(fire_context.data() + 23), 1.0f, kGlobalMaxDispersionModifier),
        min_dispersion_modifier);
    const float focus_ratio =
        std::fabs(focus_distance) < 0.001f ? 1.0f : zone_distance / focus_distance;
    // The zone is anchored on the side's longest deck, between its border
    // guns at the deck's aiming-camera position.
    const ZoneAnchor zone = fire_zone_anchor(ship, side);
    if (zone.deck == -1) {
        return {};
    }
    const DeckBorders anchor_borders = deck_borders(ship.model.decks[zone.deck]);
    const Vec3 zone_origin = zone.origin;
    const float origin_alpha = zone.alpha;
    const Vec3 focus_point = side_space_point(scaled_angle * 90.0f, focus_distance);
    const Vec3 zone_centre = focus_point + zone_origin;
    const Vec3 zone_axis = side == 4 ? normalized(cross_up(focus_point)) : Vec3{0.0f, 0.0f, 1.0f};
    const Vec3 zone_right = zone_centre + zone_axis * (zone_width * origin_alpha);
    const Vec3 zone_left = zone_centre - zone_axis * (zone_width * (1.0f - origin_alpha));

    std::vector<PlannedBullet> bullets;
    std::vector<int> per_deck_bullets(ship.model.decks.size(), 0);
    for (const FiredCannon& gun : fired) {
        const auto& deck = ship.model.decks[gun.deck];
        const DeckBorders borders = deck_borders(deck);
        const naval::ModuleSlot& module = *armed_deck_module(ship, deck);

        // CalcShipCannonFiringHorizontalAngles: guns map from their place
        // along the deck onto the zone width, then clamp to the traverse limit.
        const Vec3 gun_position = cannon_side_position(deck, gun.cannon);
        const Vec3 gun_flat{gun_position.x, 0.0f, gun_position.z};
        const float along = dot(gun_position, borders.tangent);
        const float t = std::clamp(
            (along - anchor_borders.right_offset) /
                std::max(anchor_borders.left_offset - anchor_borders.right_offset, 1e-5f),
            0.0f, 1.0f);
        const Vec3 zone_point = zone_left + (zone_right - zone_left) * t;
        const Vec3 to_zone = zone_point - gun_flat;
        const float centre_angle =
            std::clamp(side_space_angle(to_zone), -angle_limit, angle_limit);
        const float aim_distance = std::sqrt(dot(to_zone, to_zone)) * focus_ratio;
        const Vec3 ellipse_centre = side_space_point(centre_angle, aim_distance) + gun_flat;
        // The spread is that of the distance this gun is actually aimed at
        // (about the zone distance). Mortars (side 4) keep the zone
        // distance: their aim is not changed here.
        const float spread_distance =
            deck.side == 4 ? zone_distance : std::clamp(aim_distance, kMinZoneDistance, kMaxZoneDistance);
        const GunSpread spread = gun_spread(ship, gun.deck, spread_distance, dispersion_modifier, single);
        const float horizontal_spread = spread.across;
        const float range_spread = spread.along;
        const Vec3 range_axis = normalized(ellipse_centre - gun_flat);
        const Vec3 traverse_axis = normalized(cross_up(ellipse_centre - gun_flat));
        const int shots = single ? 1 : std::max(1, module.cannon_bullets_per_shot);
        for (int shot = 0; shot < shots; ++shot) {
            // CalcShipCannonFiringRandomRectanglePoint.
            naval::luck::Draw draw;
            if (luck != nullptr) {
                draw = luck->round.ball(luck->ship, luck->shot, gun.deck, gun.cannon, shot);
            } else {
                draw.across = unit(random);
                draw.along = unit(random);
            }
            const float across = (draw.across - 0.5f) * horizontal_spread;
            const float lengthwise = (draw.along - 0.5f) * range_spread;
            const Vec3 target = ellipse_centre + traverse_axis * across + range_axis * lengthwise;
            PlannedBullet bullet;
            bullet.deck = gun.deck;
            bullet.cannon = gun.cannon;
            bullet.shot_index = static_cast<std::uint8_t>(shot);
            bullet.ship_space_target = from_side_space(side, {target.x, 0.0f, target.z});
            bullet.aim = from_side_space(side, {ellipse_centre.x, 0.0f, ellipse_centre.z});
            bullet.across = from_side_space(side, traverse_axis * horizontal_spread);
            bullet.along = from_side_space(side, range_axis * range_spread);
            bullets.push_back(bullet);
            ++per_deck_bullets[gun.deck];
        }
    }

    // Audio uses the pre-sort order, as WeaponManager marks bullets before
    // CalculateLaunchTimes reorders them.
    separate_audio_mask = assign_separate_audio(bullets, ship.model.decks.size());

    // CalculateLaunchTimes: one deck firing uses the detailed column; bow,
    // stern and central batteries spread over one second; Single has none.
    int busiest_deck = 0;
    int decks_firing = 0;
    for (const int count : per_deck_bullets) {
        busiest_deck = std::max(busiest_deck, count);
        decks_firing += count > 0 ? 1 : 0;
    }
    const auto& table = decks_firing == 1 ? kLaunchSpreadDetailed : kLaunchSpread;
    const float spread = single ? 0.0f
        : side == 1 || side == 2
            ? table[std::clamp(busiest_deck, 0, static_cast<int>(table.size()) - 1)]
            : 1.0f;
    const auto locator = [&](const PlannedBullet& bullet) {
        return ship.model.decks[bullet.deck].cannons[bullet.cannon];
    };
    const bool back = distribution == kFireDistributionRollingBack;
    if (distribution == 1 || back) {
        // Rolling: broadsides go bow to stern (Rolling_Front) or stern to bow;
        // the bow battery rolls left to right, the stern one right to left.
        std::stable_sort(bullets.begin(), bullets.end(),
                         [&](const PlannedBullet& a, const PlannedBullet& b) {
                             const auto la = locator(a);
                             const auto lb = locator(b);
                             if (side == 1 || side == 2) {
                                 return back ? la.z < lb.z : la.z > lb.z;
                             }
                             if (side == 0) {
                                 return back ? la.x > lb.x : la.x < lb.x;
                             }
                             return back ? la.x < lb.x : la.x > lb.x;
                         });
    } else {
        std::shuffle(bullets.begin(), bullets.end(), random);
    }
    const int slots = std::clamp(static_cast<int>(std::ceil(spread / 0.5f)), 1,
                                 std::max(1, static_cast<int>(bullets.size())));
    for (std::size_t index = 0; index < bullets.size(); ++index) {
        int slot = static_cast<int>(static_cast<float>(index) /
                                    static_cast<float>(std::max<std::size_t>(1, bullets.size() - 1)) *
                                    static_cast<float>(slots));
        slot = std::clamp(slot, 0, slots - 1);
        const float from = spread * static_cast<float>(slot) / static_cast<float>(slots);
        const float to = spread * static_cast<float>(slot + 1) / static_cast<float>(slots);
        bullets[index].launch_time = game_time + from + (to - from) * unit(random);
    }
    return bullets;
}

// ShipFireBulletMessage.Serialize is fixed 53 bytes: time, deck/cannon,
// position/speed vectors, three trajectory floats, bullet/shot ids, mode, and
// one bool. The client uses Position and Speed directly in BulletDirectLaunch.
std::vector<unsigned char> make_fire_bullet_context(const BattleProjectile& projectile,
                                                     float game_time) {
    std::vector<unsigned char> context;
    context.reserve(53);
    append_f32(context, game_time);
    context.push_back(projectile.deck_index);
    context.push_back(projectile.cannon_index);
    append_f32(context, projectile.position.x);
    append_f32(context, projectile.position.y);
    append_f32(context, projectile.position.z);
    append_f32(context, projectile.speed.x);
    append_f32(context, projectile.speed.y);
    append_f32(context, projectile.speed.z);
    append_f32(context, projectile.forward_fly_time);
    append_f32(context, projectile.forward_speed_boost);
    append_f32(context, projectile.gravity_multiplier);
    context.push_back(projectile.bullet_id);
    append_i32(context, projectile.unique_shot_id);
    append_i32(context, projectile.unique_bullet_id);
    context.push_back(projectile.fire_mode);
    // The shooter's FireBullet plays the gun's preliminary (single) or single
    // (broadside) sound only when this is set. A group broadside leaves it
    // clear except for the few extra shots the vanilla spread keeps.
    context.push_back(projectile.play_separate_audio ? 1 : 0);
    return context;
}

// ShootLoggerMessage is the authoritative result received by the firing
// client: where the ball landed, whether it penetrated, the penetration and
// armour thickness behind that decision, and what each slot lost. A water
// impact has no slot records.
std::vector<unsigned char> make_shoot_logger_context(
    const BattleProjectile& projectile, Vec3 hit_position, std::int32_t owner_scene_id,
    std::int32_t hit_scene_id, bool hit_water, float game_time, unsigned char hit_slot_id,
    const std::string& hit_object_name, const naval::HitResult* result = nullptr) {
    const float total = result != nullptr ? result->total_damage() : 0.0f;
    std::vector<unsigned char> context;
    append_i32(context, projectile.unique_shot_id);
    context.push_back(hit_water ? 1 : 0);
    // Not forced: the shooter's client pairs this report with its own ball by
    // the unique bullet id (ClientShootLogger.OnServerBulletCollide) and logs
    // the pair once. ForceLog marks enemy shots (red) and skips the pairing,
    // so its own collision was counted again.
    context.push_back(0);  // ForceLog
    append_i32(context, projectile.unique_bullet_id);
    append_dotnet_string(context, hit_water ? "Water" : hit_object_name);
    append_f32(context, hit_position.x);
    append_f32(context, hit_position.y);
    append_f32(context, hit_position.z);
    append_i32(context, hit_water ? -1 : hit_scene_id);
    context.push_back(!hit_water && result != nullptr && result->penetrated ? 1 : 0);
    append_f32(context, total);
    append_dotnet_string(context, projectile.cannon_name);
    append_i32(context, owner_scene_id);
    context.push_back(projectile.deck_index);
    append_f32(context, game_time);
    context.push_back(hit_water ? 0 : hit_slot_id);
    context.push_back(hit_water ? 1 : 0);  // IsMissed
    // DamageHitType of the projectile (BULLET_DEFAULT for Ball).
    context.push_back(static_cast<unsigned char>(
        projectile.projectile != nullptr ? projectile.projectile->damage_type : naval::kDamageBall));
    append_f32(context, projectile.age);
    const float horizontal_speed = length_xz(projectile.speed);
    const float angle = std::atan2(projectile.speed.y, horizontal_speed) *
        180.0f / 3.14159265358979323846f;
    append_f32(context, angle);
    append_f32(context, result != nullptr ? result->penetration : 0.0f);
    append_f32(context, result != nullptr ? result->thickness : 0.0f);
    append_f32(context, result != nullptr ? result->final_thickness : 0.0f);
    const std::size_t entries = hit_water || result == nullptr ? 0 : result->damage.size();
    append_i32(context, static_cast<std::int32_t>(entries));
    for (std::size_t i = 0; i < entries; ++i) {
        append_f32(context, result->damage[i].damage);
        context.push_back(static_cast<unsigned char>(result->damage[i].slot_id));
    }
    return context;
}

Vec3 side_direction(float heading_degrees, unsigned char side, float zone_angle) {
    const float radians = heading_degrees * 3.14159265358979323846f / 180.0f;
    const Vec3 forward{std::sin(radians), 0.0f, std::cos(radians)};
    const Vec3 right{std::cos(radians), 0.0f, -std::sin(radians)};
    Vec3 result;
    switch (side) {
        case 0: result = forward; break;
        case 1: result = right; break;
        case 2: result = right * -1.0f; break;
        case 3: result = forward * -1.0f; break;
        default: result = forward; break;
    }
    return normalized_xz(rotate_y(result, zone_angle));
}

float ballistic_height_at_range(float angle, float range, float origin_y,
                                float target_y, const CannonProfile& profile) {
    const float cosine = std::cos(angle);
    if (cosine < 1e-4f) {
        return std::numeric_limits<float>::infinity();
    }
    const float forward_duration = profile.forward_fly_time;
    const float boost_average = (profile.forward_speed_boost + 1.0f) * 0.5f;
    const float boost_distance = profile.speed * cosine * boost_average * forward_duration;
    const float boost_height = profile.speed * std::sin(angle) * boost_average *
        forward_duration;
    const float post_boost_time = std::max(0.0f, range - boost_distance) /
        (profile.speed * cosine);
    const float y = origin_y + boost_height + profile.speed * std::sin(angle) *
        post_boost_time + 0.5f * kBallisticGravity * profile.gravity_multiplier *
        post_boost_time * post_boost_time;
    return y - target_y;
}

// The launch elevation (radians) that brings a shell from origin_y down to
// target_y at `range`: the first upward crossing over -0.25..1.0 rad, then
// bisection. `found` is false when no elevation reaches (0.10 rad is used).
float ballistic_elevation(float range, float origin_y, float target_y,
                          const CannonProfile& profile, bool& found) {
    float previous_angle = -0.25f;
    float previous_height = ballistic_height_at_range(
        previous_angle, range, origin_y, target_y, profile);
    float low = previous_angle;
    float high = 0.20f;
    found = false;
    for (int step = 1; step <= 160; ++step) {
        const float angle = -0.25f + static_cast<float>(step) * 1.25f / 160.0f;
        const float height = ballistic_height_at_range(angle, range, origin_y, target_y, profile);
        if (std::isfinite(height) && previous_height <= 0.0f && height >= 0.0f) {
            low = previous_angle;
            high = angle;
            found = true;
            break;
        }
        previous_angle = angle;
        previous_height = height;
    }
    if (found) {
        for (int iteration = 0; iteration < 24; ++iteration) {
            const float middle = (low + high) * 0.5f;
            if (ballistic_height_at_range(middle, range, origin_y, target_y, profile) >= 0.0f) {
                high = middle;
            } else {
                low = middle;
            }
        }
    }
    return found ? (low + high) * 0.5f : 0.10f;
}

Vec3 calculate_ballistic_velocity(Vec3 direction, float range, float origin_y,
                                  float target_y, const CannonProfile& profile,
                                  float max_elevation = 10.0f) {
    bool found = false;
    const float angle = std::min(ballistic_elevation(range, origin_y, target_y, profile, found),
                                 max_elevation);
    const float horizontal = profile.speed * std::cos(angle);
    return direction * horizontal + Vec3{0.0f, profile.speed * std::sin(angle), 0.0f};
}

// How far, in seconds of base speed, a shell has flown after `seconds`: the
// integral of step_projectiles' speed factor, which ramps from the boost
// down to 1 over the forward fly time. Horizontal travel is this times the
// shell's horizontal speed, and the shooter's velocity, which the shell
// inherits, carries it the same way.
float shell_carry_time(const CannonProfile& profile, float seconds) {
    const float boost = profile.forward_speed_boost;
    const float forward = profile.forward_fly_time;
    if (forward <= 0.0f) return seconds;
    if (seconds <= forward) return boost * seconds + (1.0f - boost) * seconds * seconds / (2.0f * forward);
    return forward * (boost + 1.0f) * 0.5f + (seconds - forward);
}

// Seconds a shell fired at `elevation` takes to cover `range` horizontally
// (the inverse of shell_carry_time).
float shot_flight_time(const CannonProfile& profile, float range, float elevation) {
    const float horizontal = std::max(profile.speed * std::cos(elevation), 1.0f);
    const float carry = std::max(range, 0.0f) / horizontal;
    const float boost = profile.forward_speed_boost;
    const float forward = profile.forward_fly_time;
    const float boosted = forward * (boost + 1.0f) * 0.5f;
    if (forward <= 0.0f) return carry;
    if (carry >= boosted) return forward + (carry - boosted);
    // boost t + (1 - boost) t^2 / (2 forward) = carry, the root in 0..forward.
    const float quadratic = (1.0f - boost) / (2.0f * forward);
    const float root = std::sqrt(std::max(boost * boost + 4.0f * quadratic * carry, 0.0f));
    return 2.0f * carry / std::max(boost + root, 1e-4f);
}

// Where a shell fired at `elevation` comes back down to target_y under the
// solver's model: the zone distance at which the server fires at that
// elevation. At the guns' top elevation (CANNON_MIN_ANGLE, see
// gun_max_elevation) it is their reach. Needs an elevation that clears the boosted first flight.
float landing_range(const CannonProfile& profile, float elevation, float origin_y, float target_y) {
    float low = 1.0f;
    float high = 1000.0f;
    while (high < 20000.0f &&
           ballistic_height_at_range(elevation, high, origin_y, target_y, profile) > 0.0f) {
        low = high;
        high *= 2.0f;
    }
    for (int iteration = 0; iteration < 32; ++iteration) {
        const float middle = (low + high) * 0.5f;
        if (ballistic_height_at_range(elevation, middle, origin_y, target_y, profile) > 0.0f) {
            low = middle;
        } else {
            high = middle;
        }
    }
    return low;
}

// `seconds` of a shell's flight, as ShootingManager.UpdateShot flies it in one
// client frame (see kShellSubstepSeconds): the server's 50 ms step is one
// frame. Previously the server took the whole 50 ms as one Euler step:
// its shells flew higher and landed long (14-17 m at 2 km) of what every
// client drew, so a bot's shell that hit on the server fell short into the
// water on screens, and a captain's shell drawn hitting could fly on.
void fly_shell(Vec3& position, Vec3& speed, float& age, float forward_fly_time, float forward_speed_boost,
               float gravity_multiplier, float seconds) {
    for (int step = 0; seconds > 1e-5f && step < kShellMaxSubsteps; ++step) {
        const float dt = step == kShellMaxSubsteps - 1 ? seconds : std::min(seconds, kShellSubstepSeconds);
        float factor = 1.0f, gravity = kBallisticGravity * gravity_multiplier;
        if (age < forward_fly_time) {
            factor = forward_speed_boost +
                (1.0f - forward_speed_boost) * std::clamp(age / std::max(forward_fly_time, 0.001f), 0.0f, 1.0f);
            gravity = 0.0f;
        }
        position = position + speed * (factor * dt);
        speed.y += gravity * dt;
        seconds -= dt;
        age += dt;
    }
}

// A shell's height above its target's water when it has flown `range`
// horizontally, fired at `elevation` from `origin_y` above that water and
// flown as the battle flies it (fly_shell, in server steps). Negative, by how
// far it fell short, if it came down before.
float stepped_shell_height(const CannonProfile& profile, float elevation, float origin_y, float range) {
    const float dt = std::chrono::duration<float>(kSimulationStep).count();
    Vec3 position{0.0f, origin_y, 0.0f};
    Vec3 speed{profile.speed * std::cos(elevation), profile.speed * std::sin(elevation), 0.0f};
    float age = 0.0f;
    for (int step = 0; step < 800; ++step) {
        const Vec3 before = position;
        fly_shell(position, speed, age, profile.forward_fly_time, profile.forward_speed_boost,
                  profile.gravity_multiplier, dt);
        if (position.x >= range)
            return before.y + (position.y - before.y) * (range - before.x) / std::max(position.x - before.x, 1e-4f);
        if (position.y < 0.0f) return -1.0f - (range - position.x);
    }
    return -1e6f;
}

// How far a gun may be raised (radians above the horizon): the deck's
// ShipDeck.topAimingAngle (CANNON_MIN_ANGLE, despite its name: Sniper adds
// to it) plus aimingAngleShipRoll, the heel of that side
// (BaseShipController.UpdateDecksAimingAnglesShipRoll: broadsides gain the
// raised side's roll x SHIP_ROLL_ANGLE_AIMING_MODIFIER, chasers the bow's or
// stern's pitch). The client never aims higher, so a farther zone distance
// is out of reach: the shell leaves at the top elevation and falls where the gun
// can send it. Half a degree covers the client's smoothed roll.
// Mortars are not capped (their arcs are steeper than the solver's).
constexpr float kAimElevationToleranceDeg = 0.5f;

float gun_max_elevation(const BattleShip& ship, std::size_t deck_index) {
    static const std::string top_angle = "CANNON_MIN_ANGLE";
    constexpr float kDegrees = 3.14159265358979323846f / 180.0f;
    const auto& deck = ship.model.decks[deck_index];
    const naval::ModuleSlot* module = armed_deck_module(ship, deck);
    if (module == nullptr || deck.side == 4) return 10.0f;
    float top = 0.0f;
    if (!naval::slot_attribute(ship.loadout, ship.modifiers, module->slot_id, top_angle, top)) return 10.0f;
    return (top + side_heel(ship, deck.side) + kAimElevationToleranceDeg) * kDegrees;
}

float side_heel(const BattleShip& ship, unsigned char side) {
    static const std::string roll_modifier = "SHIP_ROLL_ANGLE_AIMING_MODIFIER";
    Vec3 outward{0.0f, 0.0f, 0.0f};
    switch (side) {
        case 0: outward = {0.0f, 0.0f, 1.0f}; break;
        case 1: outward = {1.0f, 0.0f, 0.0f}; break;
        case 2: outward = {-1.0f, 0.0f, 0.0f}; break;
        case 3: outward = {0.0f, 0.0f, -1.0f}; break;
        default: return 0.0f;
    }
    const float rise = ship_point_to_world(ship.motion, outward).y - ship_point_to_world(ship.motion, {}).y;
    const float heel = std::asin(std::clamp(rise, -1.0f, 1.0f)) * 180.0f / 3.14159265358979323846f;
    return side == 1 || side == 2 ? heel * naval::ship_attribute_or(ship.loadout, ship.modifiers, roll_modifier, 0.0f) : heel;
}

// The client counts the rules' gunnery trims, sent as slot modifiers, into the
// flight time it aims with; cannon_profile_for_module does not. This is the
// client's figure over the server's.
float client_flight_ratio(const BattleShip& ship, const naval::ModuleSlot& module) {
    static const std::string fly_time = "CANNON_FORWARD_FLY_TIME";
    static const int index = naval::attribute_index(fly_time.c_str());
    float trim = 0.0f;
    for (const auto& modifier : ship.loadout.slot_modifiers) {
        if (modifier.slot_id == module.slot_id && modifier.attribute_id == index) trim = modifier.relative;
    }
    static const naval::ShipModifiers bare;
    const float base = naval::slot_attribute_or(ship.loadout, bare, module.slot_id, fly_time, 0.0f);
    const float ours = naval::slot_attribute_or(ship.loadout, ship.modifiers, module.slot_id, fly_time, 0.0f);
    if (trim == 0.0f || ours <= 0.0f) return 1.0f;
    const auto upgrades = ship.modifiers.external_slot.find(naval::SlotAttributeKey{module.slot_id, fly_time});
    return 1.0f + trim * base * (1.0f + (upgrades == ship.modifiers.external_slot.end() ? 0.0f : upgrades->second.relative)) / ours;
}

int aiming_deck(const BattleShip& ship, unsigned char side, const naval::ProjectileType* ammo, naval::guard::ZoneGuns& guns) {
    int found = -1;
    for (std::size_t index = 0; index < ship.model.decks.size(); ++index) {
        const auto& deck = ship.model.decks[index];
        const naval::ModuleSlot* module = deck.side != side || deck.cannons.empty() ? nullptr : armed_deck_module(ship, deck);
        if (module == nullptr) continue;
        const CannonProfile profile = deck_cannon_profile(ship, index, ammo);
        static const naval::Muzzles none;
        const double altitude = (ship.muzzles ? *ship.muzzles : none).altitude(ship.model.visual_name, index, deck, module->template_name);
        if (found >= 0 && (profile.speed < guns.speed || (profile.speed == guns.speed && altitude <= guns.altitude))) continue;
        found = static_cast<int>(index);
        guns = {profile.forward_fly_time * client_flight_ratio(ship, *module), profile.forward_speed_boost, naval::guard::kAimGravity * profile.gravity_multiplier, altitude, profile.speed};
    }
    return found;
}

// One planned bullet leaving its gun: like the client's gyroscope launch,
// the gun aims from its current locator at the planned ship-space water
// point, and the shell inherits the ship's velocity. The deck's loaded
// projectile (nullptr if none), not the client's request. False when the
// deck has no gun.
bool make_launched_shell(const BattleShip& shooter, const PlannedBullet& plan, BattleProjectile& projectile) {
    const Vec3 ship_position{shooter.motion.x, shooter.motion.y, shooter.motion.z};
    const Vec3 ship_velocity = side_direction(shooter.motion.heading_deg, 0, 0.0f) * shooter.motion.speed_mps;
    const auto& deck = shooter.model.decks[plan.deck];
    const CannonProfile profile = deck_cannon_profile(shooter, plan.deck);
    if (profile.speed <= 1.0f) {
        return false;
    }
    const auto& locator = deck.cannons[plan.cannon];
    const Vec3 muzzle = ship_point_to_world(shooter.motion, {locator.x, locator.y, locator.z});
    const Vec3 target = rotate_y(plan.ship_space_target, shooter.motion.heading_deg) + ship_position;
    const Vec3 flat{target.x - muzzle.x, 0.0f, target.z - muzzle.z};
    projectile.deck_index = plan.deck;
    projectile.cannon_index = plan.cannon;
    projectile.projectile = plan.deck < shooter.deck_ammo.size() ? shooter.deck_ammo[plan.deck] : nullptr;
    projectile.play_separate_audio = plan.play_separate_audio;
    projectile.position = muzzle;
    projectile.origin = muzzle;
    projectile.speed = calculate_ballistic_velocity(normalized_xz(flat), std::max(length_xz(flat), 1.0f),
                                                    muzzle.y, ship_position.y, profile,
                                                    gun_max_elevation(shooter, plan.deck)) +
        ship_velocity;
    projectile.forward_fly_time = profile.forward_fly_time;
    projectile.forward_speed_boost = profile.forward_speed_boost;
    projectile.gravity_multiplier = profile.gravity_multiplier;
    projectile.damage = profile.basic_damage;
    projectile.cannon_name = profile.cannon_name;
    return true;
}

// One server step of a shell's flight: straight at a speed that ramps from the
// boost down to 1 over the forward fly time, then falling (fly_shell).
void advance_shell(BattleProjectile& projectile, float step_seconds) {
    fly_shell(projectile.position, projectile.speed, projectile.age, projectile.forward_fly_time,
              projectile.forward_speed_boost, projectile.gravity_multiplier, step_seconds);
}

// World to ship space: the inverse of ship_point_to_world.
Vec3 ship_world_to_point(const naval::ShipMotion& motion, Vec3 world) {
    constexpr float kDegreesToRadians = 3.14159265358979323846f / 180.0f;
    Vec3 value = rotate_y(world - Vec3{motion.x, motion.y, motion.z}, -motion.heading_deg);
    const float pitch = motion.pitch_deg * kDegreesToRadians;
    const float roll = motion.roll_deg * kDegreesToRadians;
    value = {value.x, value.y * std::cos(pitch) + value.z * std::sin(pitch),
             -value.y * std::sin(pitch) + value.z * std::cos(pitch)};
    return {value.x * std::cos(roll) + value.y * std::sin(roll),
            -value.x * std::sin(roll) + value.y * std::cos(roll), value.z};
}

Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

// Entry parameter of segment a->b into a convex mesh (each triangle's plane
// bounds the hull, oriented away from the vertex centroid), or -1 on a miss.
// `entry_normal`, when given, receives the outward normal of the face the
// segment enters through.
float segment_enters_convex(Vec3 a, Vec3 b, const naval::ColliderMesh& mesh,
                            Vec3* entry_normal = nullptr) {
    Vec3 centroid;
    for (const auto& t : mesh.triangles) {
        centroid = centroid + Vec3{t[0] + t[3] + t[6], t[1] + t[4] + t[7], t[2] + t[5] + t[8]};
    }
    centroid = centroid * (1.0f / (3.0f * static_cast<float>(mesh.triangles.size())));
    float enter = 0.0f;
    float leave = 1.0f;
    Vec3 enter_normal{0.0f, 0.0f, 0.0f};
    for (const auto& t : mesh.triangles) {
        const Vec3 p0{t[0], t[1], t[2]};
        Vec3 normal = cross(Vec3{t[3], t[4], t[5]} - p0, Vec3{t[6], t[7], t[8]} - p0);
        const float length = std::sqrt(dot(normal, normal));
        if (length < 1e-6f) {
            continue;
        }
        normal = normal * (1.0f / length);
        if (dot(normal, centroid - p0) > 0.0f) {
            normal = normal * -1.0f;
        }
        const float da = dot(normal, a - p0);
        const float db = dot(normal, b - p0);
        if (da > 0.0f && db > 0.0f) {
            return -1.0f;
        }
        if (da > 0.0f) {
            const float entry = da / (da - db);
            if (entry >= enter) {
                enter = entry;
                enter_normal = normal;
            }
        } else if (db > 0.0f) {
            leave = std::min(leave, da / (da - db));
        }
        if (enter > leave) {
            return -1.0f;
        }
    }
    if (entry_normal != nullptr) {
        *entry_normal = enter_normal;
    }
    return enter;
}

// First crossing of segment a->b with any triangle of a mesh (Moller-Trumbore),
// as a parameter in [0, 1], or -1. For the internal colliders, which are
// triangle soups (a deck is one piece per gun), not convex hulls.
float segment_crosses_mesh(Vec3 a, Vec3 b, const naval::ColliderMesh& mesh) {
    const Vec3 direction = b - a;
    float best = -1.0f;
    for (const auto& t : mesh.triangles) {
        const Vec3 p0{t[0], t[1], t[2]};
        const Vec3 e1 = Vec3{t[3], t[4], t[5]} - p0;
        const Vec3 e2 = Vec3{t[6], t[7], t[8]} - p0;
        const Vec3 h = cross(direction, e2);
        const float det = dot(e1, h);
        if (std::fabs(det) < 1e-9f) {
            continue;
        }
        const float inverse = 1.0f / det;
        const Vec3 offset = a - p0;
        const float u = dot(offset, h) * inverse;
        if (u < 0.0f || u > 1.0f) {
            continue;
        }
        const Vec3 q = cross(offset, e1);
        const float v = dot(direction, q) * inverse;
        if (v < 0.0f || u + v > 1.0f) {
            continue;
        }
        const float t_hit = dot(e2, q) * inverse;
        if (t_hit >= 0.0f && t_hit <= 1.0f && (best < 0.0f || t_hit < best)) {
            best = t_hit;
        }
    }
    return best;
}

float segment_enters_box(Vec3 a, Vec3 b, const naval::ColliderBox& box) {
    const Vec3 centre{box.centre[0], box.centre[1], box.centre[2]};
    float enter = 0.0f;
    float leave = 1.0f;
    for (const auto& axis : box.axes) {
        Vec3 direction{axis[0], axis[1], axis[2]};
        const float half = std::sqrt(dot(direction, direction));
        if (half < 1e-6f) {
            return -1.0f;
        }
        direction = direction * (1.0f / half);
        const float pa = dot(a - centre, direction);
        const float pb = dot(b - centre, direction);
        const float movement = pb - pa;
        if (std::fabs(movement) < 1e-7f) {
            if (pa < -half || pa > half) {
                return -1.0f;
            }
            continue;
        }
        float first = (-half - pa) / movement;
        float last = (half - pa) / movement;
        if (first > last) {
            std::swap(first, last);
        }
        enter = std::max(enter, first);
        leave = std::min(leave, last);
        if (enter > leave) {
            return -1.0f;
        }
    }
    return enter;
}

// Which part of a ship a shell met, from the prefab's own colliders: armour
// sides, crew and hull meshes, mast sections and sails (rest-pose yards).
struct ShipHit {
    float t = 2.0f;  // segment parameter of the entry point
    std::string zone;
    int layer = 0;
    Vec3 normal;  // ship-space outward normal of the entered face (meshes)
    Vec3 centre;  // ship-space centre of the entered box (sails, mast sections)
};

constexpr int kLayerHull = 16;
constexpr int kLayerCrew = 9;
constexpr int kLayerSail = 28;
constexpr int kLayerMast = 29;

// The sail or mast section a struck box belongs to: same collider name,
// nearest centre (names repeat on some hulls). -1 if none.
template <typename Ref>
int rigging_index(const std::vector<Ref>& refs, const std::string& name, Vec3 centre) {
    int best = -1;
    float best_distance = 0.0f;
    for (std::size_t index = 0; index < refs.size(); ++index) {
        if (refs[index].collider != name) continue;
        const Vec3 offset = centre - Vec3{refs[index].centre[0], refs[index].centre[1], refs[index].centre[2]};
        const float distance = dot(offset, offset);
        if (best < 0 || distance < best_distance) {
            best = static_cast<int>(index);
            best_distance = distance;
        }
    }
    return best;
}

// BaseSail.CheckSailCollider: below half its hit points a sail's collider is
// disabled and shot passes through it; so is every sail of a fallen mast.
constexpr float kSailColliderThreshold = 0.5f;

// Earliest solid hit (hull, armour, crew, mast) along from->to, plus every
// sail the segment crosses before it that this shell has not torn yet.
// Margin over the colliders' extent, for rounding in the quick rejects.
constexpr float kQuickRejectMargin = 0.5f;

float collider_radius(const BattleShip& ship) {
    if (ship.collider_radius >= 0.0f) return ship.collider_radius;
    float radius = 0.0f;
    for (const auto& mesh : ship.model.meshes) {
        for (const auto& t : mesh.triangles) {
            for (int v = 0; v < 9; v += 3) {
                radius = std::max(radius, std::sqrt(t[v] * t[v] + t[v + 1] * t[v + 1] + t[v + 2] * t[v + 2]));
            }
        }
    }
    for (const auto& box : ship.model.boxes) {
        float extent = std::sqrt(box.centre[0] * box.centre[0] + box.centre[1] * box.centre[1] +
                                 box.centre[2] * box.centre[2]);
        for (const auto& axis : box.axes) extent += std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
        radius = std::max(radius, extent);
    }
    return ship.collider_radius = radius + kQuickRejectMargin;
}

// Whether the segment a->b (ship space) passes within `radius` of the origin.
bool segment_near_origin(const Vec3& a, const Vec3& b, float radius) {
    const Vec3 d = b - a;
    const float length = dot(d, d);
    const float t = length > 1e-12f ? std::clamp(-dot(a, d) / length, 0.0f, 1.0f) : 0.0f;
    const Vec3 closest = a + d * t;
    return dot(closest, closest) <= radius * radius;
}

// The world-space form of that sphere test, a metre wider: the hull's
// rotation keeps distances from its origin, so a segment this far off in
// world space is off in ship space too (the rounding of the rotation is
// some millimetres at most, at a few kilometres). It needs no sine or
// cosine, so a shell far from a hull is passed over without the two
// transforms into its space; every shell met every hull's transforms each
// step before.
constexpr float kWorldRejectMargin = 1.0f;

bool segment_far_from_ship(const Vec3& from, const Vec3& to, const BattleShip& target) {
    const Vec3 centre{target.motion.x, target.motion.y, target.motion.z};
    const float reach = collider_radius(target) + kWorldRejectMargin;
    const Vec3 a = from - centre;
    const Vec3 d = to - from;
    const float length = dot(d, d);
    const float t = length > 1e-12f ? std::clamp(-dot(a, d) / length, 0.0f, 1.0f) : 0.0f;
    const Vec3 closest = a + d * t;
    return dot(closest, closest) > reach * reach;  // false on NaN: the exact test decides
}

// Coarser still, for a shell's step against every hull: the sphere about
// the step's midpoint `middle` of radius `half` (half the step) clear of
// the same reach. A step clear of it is clear of segment_far_from_ship's
// test too, so it only spares that test's work.
bool step_far_from_ship(const Vec3& middle, float half, const BattleShip& target) {
    const Vec3 offset = middle - Vec3{target.motion.x, target.motion.y, target.motion.z};
    const float reach = collider_radius(target) + kWorldRejectMargin + half;
    return dot(offset, offset) > reach * reach;  // false on NaN
}

bool segment_hits_ship(const Vec3& from, const Vec3& to, const BattleShip& target,
                       const std::vector<std::string>& sails_already_hit, ShipHit& solid,
                       std::vector<ShipHit>& sails) {
    solid = ShipHit{};
    sails.clear();
    if (segment_far_from_ship(from, to, target)) {
        return false;
    }
    const Vec3 a = ship_world_to_point(target.motion, from);
    const Vec3 b = ship_world_to_point(target.motion, to);
    // Every mesh lies inside its vertices' hull and every box inside its
    // centre plus half-axes, so a segment clear of that sphere hits nothing.
    if (!segment_near_origin(a, b, collider_radius(target))) {
        return false;
    }
    // HULL_COLLISION shares the armour meshes' outer surface; it is the
    // ship-contact volume and only counts where no armour or crew zone is hit.
    ShipHit hull;
    for (const auto& mesh : target.model.meshes) {
        Vec3 normal;
        const float t = segment_enters_convex(a, b, mesh, &normal);
        ShipHit& best = mesh.name == "HULL_COLLISION" ? hull : solid;
        if (t >= 0.0f && t < best.t) {
            best = {t, mesh.name, mesh.layer, normal, Vec3{}};
        }
    }
    for (const auto& box : target.model.boxes) {
        if (box.layer != kLayerMast && box.layer != kLayerSail) {
            continue;
        }
        const float t = segment_enters_box(a, b, box);
        if (t < 0.0f) {
            continue;
        }
        const Vec3 centre{box.centre[0], box.centre[1], box.centre[2]};
        if (box.layer == kLayerMast) {
            const int section = rigging_index(target.model.sections, box.name, centre);
            if (section >= 0 && target.section_down[section]) {
                continue;
            }
            if (t < solid.t) {
                solid = {t, box.name, box.layer, Vec3{}, centre};
            }
        } else if (std::find(sails_already_hit.begin(), sails_already_hit.end(), box.name) ==
                   sails_already_hit.end()) {
            const int sail = rigging_index(target.model.sails, box.name, centre);
            if (sail >= 0 && target.sail_hp[sail] < kSailColliderThreshold * target.sail_base_hp[sail]) {
                continue;
            }
            sails.push_back({t, box.name, box.layer, Vec3{}, centre});
        }
    }
    if (solid.t > 1.0f) {
        solid = hull;
    }
    sails.erase(std::remove_if(sails.begin(), sails.end(),
                               [&](const ShipHit& sail) { return sail.t > solid.t; }),
                sails.end());
    return solid.t <= 1.0f || !sails.empty();
}

// Ship-to-ship contact at the waterline: separating-axis test between the two
// footprints (yaw only). Overlapping ships are pushed apart half each along
// the minimum separation, and each loses the part of its speed driving into
// the other (a head-on ram stops it, a glancing touch keeps most of it).
// Collision damage belongs to the damage model.
constexpr float kContactTolerance = 1e-3f;  // metres

struct ShipContact {
    Vec3 normal;  // from the first ship towards the second, horizontal
    float depth = 0.0f;
};

std::vector<Vec3> world_footprint(const BattleShip& ship) {
    std::vector<Vec3> points;
    points.reserve(ship.footprint.size());
    for (const auto& p : ship.footprint) {
        points.push_back(rotate_y({p[0], 0.0f, p[1]}, ship.motion.heading_deg) +
                         Vec3{ship.motion.x, 0.0f, ship.motion.z});
    }
    return points;
}

float footprint_radius(const BattleShip& ship) {
    if (ship.footprint_radius >= 0.0f) return ship.footprint_radius;
    float radius = 0.0f;
    for (const auto& p : ship.footprint) radius = std::max(radius, std::sqrt(p[0] * p[0] + p[1] * p[1]));
    return ship.footprint_radius = radius + kQuickRejectMargin;
}

// The test itself, on two outlines in the world.
bool outlines_overlap(const std::vector<Vec3>& a, const std::vector<Vec3>& b, ShipContact& contact) {
    if (a.size() < 3 || b.size() < 3) {
        return false;
    }
    contact.depth = std::numeric_limits<float>::infinity();
    for (const auto* polygon : {&a, &b}) {
        for (std::size_t i = 0; i < polygon->size(); ++i) {
            const Vec3 edge = (*polygon)[(i + 1) % polygon->size()] - (*polygon)[i];
            const Vec3 axis = normalized_xz({edge.z, 0.0f, -edge.x});
            float a_min = std::numeric_limits<float>::infinity(), a_max = -a_min;
            float b_min = a_min, b_max = -a_min;
            for (const Vec3& p : a) {
                a_min = std::min(a_min, dot(p, axis));
                a_max = std::max(a_max, dot(p, axis));
            }
            for (const Vec3& p : b) {
                b_min = std::min(b_min, dot(p, axis));
                b_max = std::max(b_max, dot(p, axis));
            }
            // Distance to clear the second hull along +axis or -axis; the
            // smaller one is the penetration on this axis (correct even when
            // one footprint spans the other).
            const float forward_clear = a_max - b_min;
            const float backward_clear = b_max - a_min;
            const float overlap = std::min(forward_clear, backward_clear);
            if (overlap <= kContactTolerance) {
                return false;
            }
            if (overlap < contact.depth) {
                contact.depth = overlap;
                contact.normal = forward_clear <= backward_clear ? axis : axis * -1.0f;
            }
        }
    }
    return true;
}

bool footprints_overlap(const BattleShip& first, const BattleShip& second, ShipContact& contact) {
    const float dx = first.motion.x - second.motion.x, dz = first.motion.z - second.motion.z;
    const float reach = footprint_radius(first) + footprint_radius(second);
    if (dx * dx + dz * dz > reach * reach) {
        return false;
    }
    return outlines_overlap(world_footprint(first), world_footprint(second), contact);
}

// What a hull takes up on the water: its footprint, and fore and aft its
// spars as well (mast sections and sails, layers 29 and 28), so whoever
// keeps clear of a ship keeps clear of its bowsprit. The spars count up to
// 0.45 of the footprint's length past it. Without a footprint, the prefab's
// length and beam and a bowsprit of a quarter of the length.
const BattleShip::Reach& ship_reach(const BattleShip& ship) {
    BattleShip::Reach& reach = ship.reach;
    if (reach.bow >= 0.0f) return reach;
    if (ship.footprint.size() < 3) {
        const float length = std::max(ship.model.hull_length, 1.0f);
        reach.stern = length * 0.5f;
        reach.beam = (ship.model.ship_size_x > 0.0f ? ship.model.ship_size_x : length * 0.25f) * 0.5f;
        reach.bow = length * 0.75f;
        return reach;
    }
    float fore = 0.0f, aft = 0.0f, side = 0.0f;
    for (const auto& p : ship.footprint) {
        side = std::max(side, std::fabs(p[0]));
        fore = std::max(fore, p[1]);
        aft = std::max(aft, -p[1]);
    }
    float bow = fore, stern = aft;
    for (const auto& box : ship.model.boxes) {
        if (box.layer != 28 && box.layer != 29) continue;
        float half = 0.0f;
        for (const auto& axis : box.axes) half += std::fabs(axis[2]);
        bow = std::max(bow, box.centre[2] + half);
        stern = std::max(stern, half - box.centre[2]);
    }
    const float spars = 0.45f * (fore + aft);
    reach.beam = side;
    reach.stern = std::min(stern, aft + spars);
    reach.bow = std::min(bow, fore + spars);
    return reach;
}

// The least distance between two segments on the water.
float segment_distance_xz(Vec3 a0, Vec3 a1, Vec3 b0, Vec3 b1) {
    const float ux = a1.x - a0.x, uz = a1.z - a0.z, vx = b1.x - b0.x, vz = b1.z - b0.z;
    const float wx = a0.x - b0.x, wz = a0.z - b0.z;
    const float cross = ux * vz - uz * vx;
    if (std::fabs(cross) > 1e-6f) {
        const float s = (vx * wz - vz * wx) / cross, t = (ux * wz - uz * wx) / cross;
        if (s >= 0.0f && s <= 1.0f && t >= 0.0f && t <= 1.0f) return 0.0f;
    }
    const auto to_segment = [](float px, float pz, float dx, float dz) {  // p from the segment's start, d along it
        const float along = std::clamp((px * dx + pz * dz) / std::max(dx * dx + dz * dz, 1e-6f), 0.0f, 1.0f);
        const float ex = px - dx * along, ez = pz - dz * along;
        return ex * ex + ez * ez;
    };
    return std::sqrt(std::min({to_segment(wx, wz, vx, vz), to_segment(wx + ux, wz + uz, vx, vz),
                               to_segment(-wx, -wz, ux, uz), to_segment(vx - wx, vz - wz, ux, uz)}));
}

// The water between two hulls lying at the given places, spars fore and aft
// included; negative when they overlap.
float hull_gap(const BattleShip& first, float x, float z, float sine, float cosine,
               const BattleShip& second, float other_x, float other_z, float other_sine, float other_cosine) {
    // Each keel line drawn in by half its beam, so its round ends are the ship's.
    const auto& a = ship_reach(first);
    const auto& b = ship_reach(second);
    const float a_bow = a.bow - a.beam, a_stern = a.stern - a.beam;
    const float b_bow = b.bow - b.beam, b_stern = b.stern - b.beam;
    return segment_distance_xz({x + sine * a_bow, 0.0f, z + cosine * a_bow},
                               {x - sine * a_stern, 0.0f, z - cosine * a_stern},
                               {other_x + other_sine * b_bow, 0.0f, other_z + other_cosine * b_bow},
                               {other_x - other_sine * b_stern, 0.0f, other_z - other_cosine * b_stern}) -
           a.beam - b.beam;
}

float hull_gap(const BattleShip& first, const BattleShip& second) {
    constexpr float kRadians = 3.14159265358979323846f / 180.0f;
    const float a = first.motion.heading_deg * kRadians, b = second.motion.heading_deg * kRadians;
    return hull_gap(first, first.motion.x, first.motion.z, std::sin(a), std::cos(a),
                    second, second.motion.x, second.motion.z, std::sin(b), std::cos(b));
}

void bleed_speed_into(naval::ShipMotion& motion, Vec3 towards_other) {
    const Vec3 forward = side_direction(motion.heading_deg, 0, 0.0f);
    const float closing = dot(forward, towards_other) * motion.speed_mps;
    if (closing > 0.0f) {
        motion.speed_mps -= closing * dot(forward, towards_other);
    }
}

// A pair of hulls in contact this step and how fast they closed along the
// contact normal (metres per second, before the push apart).
struct ContactEvent {
    std::size_t first = 0;
    std::size_t second = 0;
    Vec3 normal;  // from first towards second
    float closing_mps = 0.0f;
};

int resolve_ship_contacts(std::vector<BattleShip>& ships, std::vector<ContactEvent>* events = nullptr) {
    int contacts = 0;
    for (std::size_t i = 0; i < ships.size(); ++i) {
        for (std::size_t j = i + 1; j < ships.size(); ++j) {
            ShipContact contact;
            if (!footprints_overlap(ships[i], ships[j], contact)) {
                continue;
            }
            ++contacts;
            if (events != nullptr) {
                const Vec3 vi = side_direction(ships[i].motion.heading_deg, 0, 0.0f) * ships[i].motion.speed_mps;
                const Vec3 vj = side_direction(ships[j].motion.heading_deg, 0, 0.0f) * ships[j].motion.speed_mps;
                events->push_back({i, j, contact.normal, dot(vi - vj, contact.normal)});
            }
            const Vec3 push = contact.normal * (contact.depth * 0.5f);
            ships[i].motion.x -= push.x;
            ships[i].motion.z -= push.z;
            ships[j].motion.x += push.x;
            ships[j].motion.z += push.z;
            bleed_speed_into(ships[i].motion, contact.normal);
            bleed_speed_into(ships[j].motion, contact.normal * -1.0f);
        }
    }
    return contacts;
}

// How long each hull has been against another (BattleShip::touching_for).
// Hulls pushed apart come together again every few steps, so time off counts
// down as time on counts up, to 5 seconds of it: a brush is soon forgotten.
void note_touching(std::vector<BattleShip>& ships, const std::vector<ContactEvent>& contacts, float step_seconds) {
    for (BattleShip& ship : ships) ship.touching_for = std::max(0.0f, ship.touching_for - step_seconds);
    for (const ContactEvent& contact : contacts) {
        for (const std::size_t index : {contact.first, contact.second}) {
            ships[index].touching_for = std::min(5.0f, ships[index].touching_for + 2.0f * step_seconds);
        }
    }
}

// SlotId of the module a hit zone belongs to: armour meshes carry their slot
// name; HULL_COLLISION is the structure behind them.
std::string hit_slot_name(const ShipHit& hit) {
    if (hit.layer == kLayerSail) return "SAIL";
    if (hit.layer == kLayerMast) return "MAST";
    if (hit.layer == kLayerCrew) return "CREW";
    if (hit.zone.rfind("ARMOR_", 0) == 0) return hit.zone;
    return "INTERNAL_STRUCTURE";
}

std::uint8_t slot_id_of(const std::string& slot) {
    const std::int32_t id = naval::slot_id(slot);
    return static_cast<std::uint8_t>(id < 0 ? 65 : id);
}

// InputContent.Serialize order: horizontal f32, vertical u8, rheaRear f32,
// yInput f32, fire1 u8, aiming u8, rheaFront f32, interpolatorTime f32,
// smoothedFireZoneScaledHorizontalAngle i16 (25 bytes). Rudder, sail state
// and the two yard commands are used.
bool decode_ship_input(
    const ReceivedUniversal& received, naval::ShipControl& control) {
    if (received.content_length != kInputContentBytes && received.content_length != kAimedInputBytes) {
        return false;
    }
    const float rudder = read_f32(received.content);
    const unsigned char sail = received.content[4];
    if (!std::isfinite(rudder) ||
        sail > static_cast<unsigned char>(naval::SailState::Full)) {
        return false;
    }
    const float rear_yards = read_f32(received.content + 5);
    const float front_yards = read_f32(received.content + 15);
    if (!std::isfinite(rear_yards) || !std::isfinite(front_yards)) {
        return false;
    }
    control.rudder = std::clamp(rudder, -1.0f, 1.0f);
    control.sail = static_cast<naval::SailState>(sail);
    control.rear_yards = std::clamp(rear_yards, -1.0f, 1.0f);
    control.front_yards = std::clamp(front_yards, -1.0f, 1.0f);
    return true;
}

void send_message(
    RakNet::RakPeerInterface* peer,
    const RakNet::Packet* packet,
    const std::vector<unsigned char>& message,
    PacketReliability reliability) {
    send_message(peer, packet->guid, message, reliability);
}

Config parse_args(int argc, char** argv) {
    Config config;
    for (int index = 1; index < argc; ++index) {
        const std::string argument(argv[index]);
        auto take_value = [&](const char* name) -> std::string {
            if (index + 1 >= argc) {
                std::cerr << name << " requires a value\n";
                std::exit(2);
            }
            return argv[++index];
        };
        if (argument == "--bind") {
            config.bind = take_value("--bind");
        } else if (argument == "--port") {
            const auto value = std::stoul(take_value("--port"));
            if (value == 0 || value > 65535) {
                std::cerr << "--port must be 1..65535\n";
                std::exit(2);
            }
            config.port = static_cast<unsigned short>(value);
        } else if (argument == "--instance-id") {
            config.instance_id = take_value("--instance-id");
        } else if (argument == "--campaign-id") {
            config.campaign_id = take_value("--campaign-id");
        } else if (argument == "--promod") {
            config.promod = true;
        } else if (argument == "--join-timeout") {
            const float seconds = std::stof(take_value("--join-timeout"));
            if (!(seconds >= 1.0f && seconds <= 600.0f)) {
                std::cerr << "--join-timeout: 1 to 600 seconds\n";
                std::exit(2);
            }
            config.join_timeout = std::chrono::milliseconds(static_cast<long long>(seconds * 1000.0f));
        } else if (argument == "--promod-engage-seconds") {
            config.promod_engage_seconds = std::stof(take_value("--promod-engage-seconds"));
        } else if (argument == "--promod-engage-grace") {
            config.promod_engage_grace = std::stof(take_value("--promod-engage-grace"));
        } else if (argument == "--promod-idle-damage") {
            config.promod_idle_damage = std::stof(take_value("--promod-idle-damage"));
        } else if (argument == "--roster") {
            config.roster = take_value("--roster");
        } else if (argument == "--demo-order") {
            config.demo_order = take_value("--demo-order");
        } else if (argument == "--heightmap") {
            config.heightmap = take_value("--heightmap");
        } else if (argument == "--units-per-pixel") {
            config.units_per_pixel = std::stod(take_value("--units-per-pixel"));
        } else if (argument == "--database") {
            config.database = take_value("--database");
        } else if (argument == "--sailing-model") {
            const std::string model = take_value("--sailing-model");
            if (model == "legacy") {
                config.nostalgia_sailing = false;
            } else if (model == "nostalgia") {
                config.nostalgia_sailing = true;
            } else {
                std::cerr << "--sailing-model must be legacy or nostalgia\n";
                std::exit(2);
            }
        } else if (argument == "--nostalgia-table") {
            config.nostalgia_table_path = take_value("--nostalgia-table");
        } else if (argument == "--write-nostalgia-table") {
            config.write_nostalgia_table = take_value("--write-nostalgia-table");
        } else if (argument == "--check-nostalgia-table") {
            config.check_nostalgia_table = true;
        } else if (argument == "--check-shots") {
            config.check_shots = take_value("--check-shots");
        } else if (argument == "--describe-ships") {
            config.describe_ships = true;
        } else if (argument == "--nostalgia-database") {
            config.nostalgia_database = take_value("--nostalgia-database");
        } else if (argument == "--nostalgia-ship-data") {
            config.nostalgia_ship_data = take_value("--nostalgia-ship-data");
        } else if (argument == "--nostalgia-heel-scale") {
            config.nostalgia_heel_scale = std::stof(take_value("--nostalgia-heel-scale"));
        } else if (argument == "--cannon-flight-scale") {
            config.cannon_flight_scale = std::stof(take_value("--cannon-flight-scale"));
            if (!(config.cannon_flight_scale > 0.0f && config.cannon_flight_scale <= 5.0f)) {
                std::cerr << "--cannon-flight-scale must be above 0 and at most 5\n";
                std::exit(2);
            }
        } else if (argument == "--cannon-dispersion-scale") {
            config.cannon_dispersion_scale = std::stof(take_value("--cannon-dispersion-scale"));
            if (!(config.cannon_dispersion_scale > 0.0f && config.cannon_dispersion_scale <= 2.0f)) {
                std::cerr << "--cannon-dispersion-scale must be above 0 and at most 2\n";
                std::exit(2);
            }
        } else if (argument == "--leak-repair-scale") {
            config.leak_repair_scale = std::stof(take_value("--leak-repair-scale"));
            if (!(config.leak_repair_scale > 0.0f && config.leak_repair_scale <= 100.0f)) {
                std::cerr << "--leak-repair-scale must be above 0 and at most 100\n";
                std::exit(2);
            }
        } else if (argument == "--leak-repair-stopped") {
            config.leak_repair_stopped = std::stof(take_value("--leak-repair-stopped"));
            if (!(config.leak_repair_stopped >= 1.0f && config.leak_repair_stopped <= 20.0f)) {
                std::cerr << "--leak-repair-stopped must be 1 to 20\n";
                std::exit(2);
            }
        } else if (argument == "--flooding-scale") {
            config.flooding_scale = std::stof(take_value("--flooding-scale"));
            if (!(config.flooding_scale > 0.0f && config.flooding_scale <= 10.0f)) {
                std::cerr << "--flooding-scale must be above 0 and at most 10\n";
                std::exit(2);
            }
        } else if (argument == "--fire-chance-scale") {
            config.fire_chance_scale = std::stof(take_value("--fire-chance-scale"));
        } else if (argument == "--fire-explosion-scale") {
            config.fire_explosion_scale = std::stof(take_value("--fire-explosion-scale"));
        } else if (argument == "--repair-uses") {
            config.repair_uses = std::atoi(take_value("--repair-uses").c_str());
            if (config.repair_uses < 0 || config.repair_uses > 100) {
                std::cerr << "--repair-uses must be 0-100\n";
                std::exit(2);
            }
        } else if (argument == "--fire-spread-scale") {
            config.fire_spread_scale = std::stof(take_value("--fire-spread-scale"));
        } else if (argument == "--fire-test-ignite-at") {
            config.fire_test_ignite_at = std::stof(take_value("--fire-test-ignite-at"));
        } else if (argument == "--sure-fire") {
            config.sure_fire = std::stof(take_value("--sure-fire"));
        } else if (argument == "--blast-scale") {
            config.blast_scale = std::stof(take_value("--blast-scale"));
        } else if (argument == "--heel-leak-scale") {
            config.heel_leak_scale = std::stof(take_value("--heel-leak-scale"));
        } else if (argument == "--bowsprit-break-knots") {
            config.bowsprit_break_knots = std::stof(take_value("--bowsprit-break-knots"));
        } else if (argument == "--reload-shock-fraction") {
            config.reload_shock.damage_fraction = std::stof(take_value("--reload-shock-fraction"));
        } else if (argument == "--reload-shock-window") {
            config.reload_shock.window_seconds = std::stof(take_value("--reload-shock-window"));
        } else if (argument == "--reload-shock-seconds") {
            config.reload_shock.seconds = std::stof(take_value("--reload-shock-seconds"));
        } else if (argument == "--reload-shock-immunity") {
            config.reload_shock.immunity_seconds = std::stof(take_value("--reload-shock-immunity"));
        } else if (argument == "--nostalgia-sail-rate-scale") {
            config.nostalgia_sail_rate_scale = std::stof(take_value("--nostalgia-sail-rate-scale"));
        } else if (argument == "--world-hour") {
            g_world_hour = std::stod(take_value("--world-hour"));
            if (!(g_world_hour >= 0.0 && g_world_hour < 24.0)) {
                std::cerr << "--world-hour must be 0..24\n";
                std::exit(2);
            }
        } else if (argument == "--wind") {
            config.wind = static_cast<std::int16_t>(
                ((std::stoi(take_value("--wind")) % 360) + 360) % 360);
            config.wind_pinned = true;
        } else if (argument == "--spawn-separation") {
            config.spawn_separation = std::stof(take_value("--spawn-separation"));
            if (!(config.spawn_separation >= 50.0f && config.spawn_separation <= 5000.0f)) {
                std::cerr << "--spawn-separation must be 50..5000 metres\n";
                std::exit(2);
            }
        } else if (argument == "--captains-astern") {
            config.captains_astern = true;
        } else if (argument == "--bot-range") {
            config.bot_range = std::stof(take_value("--bot-range"));
            if (!(config.bot_range >= 100.0f && config.bot_range <= 450.0f)) {
                std::cerr << "--bot-range must be 100..450 metres\n";
                std::exit(2);
            }
        } else if (argument == "--bot-chat") {
            config.bot_chat = take_value("--bot-chat");
        } else if (argument == "--cull-enemy-transforms") {
            config.cull_enemy_metres = std::stof(take_value("--cull-enemy-transforms"));
            if (!(config.cull_enemy_metres >= 0.0f && config.cull_enemy_metres <= 100000.0f)) {
                std::cerr << "--cull-enemy-transforms must be 0..100000 metres\n";
                std::exit(2);
            }
        } else if (argument == "--battle-minutes") {
            config.battle_minutes = std::stof(take_value("--battle-minutes"));
            if (!(config.battle_minutes >= 1.0f && config.battle_minutes <= 60.0f)) {
                std::cerr << "--battle-minutes must be 1..60 (the timer panel shows MM:SS)\n";
                std::exit(2);
            }
        } else if (argument == "--battle-wait-seconds") {
            config.wait_seconds = std::stof(take_value("--battle-wait-seconds"));
            if (!(config.wait_seconds >= 0.0f && config.wait_seconds < 600.0f)) {
                std::cerr << "--battle-wait-seconds must be 0..599\n";
                std::exit(2);
            }
        } else if (argument == "--ship-data") {
            config.ship_data = take_value("--ship-data");
        } else if (argument == "--combat-data") {
            config.combat_data = take_value("--combat-data");
        } else if (argument == "--item-catalog") {
            config.item_catalog = take_value("--item-catalog");
        } else if (argument == "--self-test") {
            config.self_test = true;
        } else if (argument == "--dev-commands") {
            config.dev_commands = true;
        } else if (argument == "--bot-trace") {
            config.bot_trace = true;
        } else if (argument == "--hit-trace") {
            config.hit_trace = true;
        } else if (argument == "--self-test-bots") {
            config.bot_self_test = true;
        } else if (argument == "--self-test-nostalgia-sailing") {
            config.nostalgia_sailing_self_test = true;
        } else if (argument == "--help") {
            std::cout
                << "Usage: naval-action-local-battle --roster PATH [--bind ADDRESS]"
                << " [--port PORT] [--instance-id ID] [--campaign-id ID] [--database DIR]"
                << " [--ship-data DIR] [--wind DEGREES] [--spawn-separation METRES]\n"
                << "       naval-action-local-battle --self-test\n"
                << "       naval-action-local-battle --self-test-bots\n"
                << "       naval-action-local-battle --self-test-nostalgia-sailing "
                   "--database NOSTALGIA/Database --ship-data var/nostalgia-sailing/ships\n"
                << "  --roster     who fights: one tab-separated line per ship,\n"
                << "               player|bot, team 0|1, nation, preset, name\n"
                << "  --heightmap PNG --units-per-pixel N  the open world's height map: a roster line\n"
                << "               \"#terrain x z\" puts the battle there, with land and shallows\n"
                << "  --database   the game's Database directory (default Database)\n"
                << "  --sailing-model  legacy (default) or nostalgia; nostalgia overlays retired "
                   "navigation data while the current roster stays authoritative\n"
                << "  --nostalgia-table  the NOSTALGIA sailing values as a table (data/nostalgia_sailing.tsv); "
                   "replaces --nostalgia-database/--nostalgia-ship-data\n"
                << "  --write-nostalgia-table OUT  write that table from the retired data, then exit\n"
                << "  --check-nostalgia-table  compare the table with the retired data on every hull\n"
                << "  --nostalgia-database/--nostalgia-ship-data  retired-client data required "
                   "when --sailing-model nostalgia is selected\n"
                << "  --nostalgia-heel-scale/--nostalgia-sail-rate-scale  tester trims of the "
                   "NOSTALGIA heel angle and sail make/shorten speed (default 1)\n"
                << "  --flooding-scale  leak flooding speed, water in and pumps out alike "
                   "(default 1, the raw vanilla flows)\n"
                << "  --leak-repair-scale/--leak-repair-stopped  factor on how fast the Survival "
                   "crew closes leaks, and a further one with the ship stopped (default 1)\n"
                << "  --fire-chance-scale/--fire-explosion-scale  factors on the chance a "
                   "penetration starts a fire and on the magazine's explosion chance (default 1; 0 "
                   "disables)\n"
                << "  --repair-uses  full repairs per hull, sail and crew kit for rows without a "
                   "repair stock (default 0: the preset kits)\n"
                << "  --fire-spread-scale/--blast-scale  factors on a fire spreading to other hulls "
                   "and on a magazine blast's damage to them (default 1; 0 disables)\n"
                << "  --heel-leak-scale  factor on GLOBAL_LEAK_CHANCE_BY_HEEL while a broadside deck "
                   "is under water (default 1; 0 disables)\n"
                << "  --bowsprit-break-knots  closing speed at which a bow-on ram breaks the "
                   "bowsprit (default GLOBAL_SHIP_RAM_MIN_HOLE_SPEED_KNOTS)\n"
                << "  --reload-shock-fraction/-window/-seconds/-immunity  reload shock: share of one "
                   "armour side's HP in penetrating damage (0.25) within a rolling window (5 s), "
                   "its length (5 s) and the immunity after it (60 s)\n"
                << "  --cannon-flight-scale  factor on every gun's straight flight before the "
                   "ball drops (default 1)\n"
                << "  --cannon-dispersion-scale  factor on every gun's dispersion (default 1)\n"
                << "  --dev-commands  outside Promod: the /ship, /target and /wind chat commands\n"
                << "  --bot-trace  log groundings and every ship's gunnery counters\n"
                << "  --hit-trace  log every ball that strikes a ship (HIT) and every shot hole (Hole:)\n"
                << "  --wind       pin the wind to this heading in degrees, the direction it blows to. "
                   "Without it the wind turns on the open-world schedule\n"
                << "  --spawn-separation  metres between the two teams' lines (default "
                << kDefaultSpawnSeparation << ")\n"
                << "  --captains-astern  captains start behind their team's bots in the line; for the demonstration\n"
                << "  --sure-fire SECONDS  from then on the next ball to penetrate a captain's hull starts a "
                   "fire; for the demonstration\n"
                << "  --bot-range METRES  the distance every bot fights at, in place of its guns' own; "
                   "for the demonstration\n"
                << "  --bot-chat FILE  what the bots answer in the battle chat: a line of FILE to each line of a "
                   "captain, in their order; for the demonstration\n"
                << "  --cull-enemy-transforms METRES  experimental, off by default and untested with the "
                   "stock client: leave enemy ships farther than METRES from all of a captain's team out of "
                   "that captain's position updates\n"
                << "  --battle-minutes  battle length before it ends undecided (default "
                << kDefaultBattleMinutes << ")\n"
                << "  --battle-wait-seconds  countdown before ships may move or fire (default "
                << kDefaultWaitSeconds << ")\n"
                << "  --ship-data  ship catalog from tools/prefab_extract/extract_ships.py "
                   "(default extracted/ships)\n"
                << "  --self-test-nostalgia-sailing  validate retired sail thresholds, force, "
                   "torque, inertia and leeway from a NOSTALGIA catalog\n"
                << "  --combat-data combat tables from tools/prefab_extract/extract_combat_data.py "
                   "(default extracted/combat)\n";
            std::exit(0);
        } else {
            std::cerr << "Unknown argument: " << argument << "\n";
            std::exit(2);
        }
    }
    if (!config.self_test && !config.bot_self_test && !config.nostalgia_sailing_self_test &&
        config.write_nostalgia_table.empty() && !config.check_nostalgia_table && config.roster.empty()) {
        std::cerr << "--roster is required (see --help)\n";
        std::exit(2);
    }
    if ((config.nostalgia_sailing && config.nostalgia_table_path.empty()) ||
        !config.write_nostalgia_table.empty() || config.check_nostalgia_table) {
        if (config.nostalgia_database.empty() || config.nostalgia_ship_data.empty()) {
            std::cerr << "--sailing-model nostalgia requires --nostalgia-table, or --nostalgia-database "
                         "and --nostalgia-ship-data\n";
            std::exit(2);
        }
    }
    return config;
}

std::uint32_t read_u32(
    const std::vector<unsigned char>& input, std::size_t offset) {
    return static_cast<std::uint32_t>(input[offset]) |
        (static_cast<std::uint32_t>(input[offset + 1]) << 8) |
        (static_cast<std::uint32_t>(input[offset + 2]) << 16) |
        (static_cast<std::uint32_t>(input[offset + 3]) << 24);
}

// What the crew can man: each enabled reloading deck needs
// CANNON_CREW_REQUIRED per standing gun and sails need SAILING_CREW_REQUIRED.
// A stood-down broadside does not claim gunners; F5 therefore transfers its
// crew capacity to every deck still reloading. Focus decides who is manned
// first (Sailing: sails, Gunnery: guns); otherwise both get the same share.
struct CrewShares {
    float guns = 1.0f;
    float sails = 1.0f;
    float pumps = 1.0f;
    // The sailors each job takes at a full share.
    float guns_need = 0.0f;
    float sails_need = 0.0f;
    float pumps_need = 0.0f;
};

// The ship's wait between crew focus changes (naval::guard::crew_focus_wait).
float ship_crew_focus_wait(const BattleShip& ship) {
    return naval::guard::crew_focus_wait(
        naval::ship_attribute_or(ship.loadout, ship.modifiers, "CREW_SKILL_COOLDOWN", 0.0f));
}

CrewShares crew_shares(const BattleShip& ship) {
    const naval::ModuleSlot* crew_module = naval::find_module(ship.loadout, "CREW");
    const float crew = crew_module != nullptr ? crew_module->current_hp : 0.0f;
    float guns = 0.0f;
    for (std::size_t deck = 0; deck < ship.model.decks.size(); ++deck) {
        if (!deck_reload_enabled(ship, deck)) continue;
        const naval::ModuleSlot* module = armed_deck_module(ship, ship.model.decks[deck]);
        if (module == nullptr) continue;
        const float per_gun = naval::slot_attribute_or(ship.loadout, ship.modifiers, module->slot_id,
                                                        "CANNON_CREW_REQUIRED", 0.0f);
        int standing = 0;
        for (bool down : ship.destroyed[deck]) standing += down ? 0 : 1;
        guns += per_gun * standing;
    }
    float sails = 0.0f;
    if (const naval::ModuleSlot* sail = naval::find_module(ship.loadout, "SAIL")) {
        sails = naval::slot_attribute_or(ship.loadout, ship.modifiers, sail->slot_id,
                                         "SAILING_CREW_REQUIRED", 0.0f);
    }
    // The pump's PUMP_REQUIRED_CREW (a share of the full crew, 0.1 on stock
    // pumps) is only claimed while water is coming in. The Survival focus
    // mans the pumps first; otherwise they share what the other focus leaves.
    float pumps = 0.0f;
    if (ship.flooding.inflow > 0.0f || ship.flooding.water > 0.0f) {
        if (const naval::ModuleSlot* pump = naval::find_module(ship.loadout, "WATER_PUMP")) {
            pumps = naval::slot_attribute_or(ship.loadout, ship.modifiers, pump->slot_id, "PUMP_REQUIRED_CREW", 0.0f) *
                    (crew_module != nullptr ? crew_module->base_hp : 0.0f);
        }
    }
    CrewShares shares;
    shares.guns_need = guns;
    shares.sails_need = sails;
    shares.pumps_need = pumps;
    const auto share = [](float have, float need) { return need > 0.0f ? std::clamp(have / need, 0.0f, 1.0f) : 1.0f; };
    const bool sailing = (ship.crew_focus & 1u) != 0;
    const bool gunnery = (ship.crew_focus & 2u) != 0;
    float left = crew;
    if ((ship.crew_focus & 4u) != 0) {
        shares.pumps = share(left, pumps);
        left = std::max(0.0f, left - pumps);
        pumps = 0.0f;
    }
    if (sailing && !gunnery) {
        shares.sails = share(left, sails);
        shares.guns = share(std::max(0.0f, left - sails), guns + pumps);
        if (pumps > 0.0f) shares.pumps = shares.guns;
    } else if (gunnery && !sailing) {
        shares.guns = share(left, guns);
        shares.sails = share(std::max(0.0f, left - guns), sails + pumps);
        if (pumps > 0.0f) shares.pumps = shares.sails;
    } else {
        shares.guns = shares.sails = share(left, guns + sails + pumps);
        if (pumps > 0.0f) shares.pumps = shares.guns;
    }
    return shares;
}

// The captain's focus counters (CREW_SKILL_1..4: Sailing, Gunnery, Survival,
// Boarding) show the module's hit points, and the same module scales its
// focus's attributes by CurrentHp / BaseHp (module_effect_factor, on the
// client too). So an active focus carries the sailors on its job as both
// BaseHp and CurrentHp: the counter reads the sailors and the focus stays at
// full strength. An inactive focus carries none (no strength), as before.
//   Sailing: the sailors manning the sails.  Gunnery: the gun crews.
//   Survival: the pump crews and every hand left over (fires and leaks).
//   Boarding: the hands left over, shared with Survival when both are on.
// Whole sailors, and at least one while active, since a module with no
// BaseHp would lose its strength. True when a module changed.
bool sync_crew_skills(BattleShip& ship) {
    if (ship.destroyed.size() < ship.model.decks.size()) return false;  // guns not set up yet
    const naval::ModuleSlot* crew_module = naval::find_module(ship.loadout, "CREW");
    const float crew = crew_module != nullptr ? std::max(0.0f, crew_module->current_hp) : 0.0f;
    const CrewShares shares = crew_shares(ship);
    const float sailing = shares.sails_need * shares.sails;
    const float gunnery = shares.guns_need * shares.guns;
    const float pumps = shares.pumps_need * shares.pumps;
    const float spare = std::max(0.0f, crew - sailing - gunnery - pumps);
    const bool survival_on = (ship.crew_focus & 4u) != 0;
    const bool boarding_on = (ship.crew_focus & 8u) != 0;
    const float shared_spare = survival_on && boarding_on ? spare / 2.0f : spare;
    const std::array<float, kCrewSkills> jobs{sailing, gunnery, pumps + shared_spare, shared_spare};
    bool changed = false;
    for (int skill = 0; skill < kCrewSkills; ++skill) {
        naval::ModuleSlot* module = naval::find_module(ship.loadout, "CREW_SKILL_" + std::to_string(skill + 1));
        if (module == nullptr) continue;
        if ((ship.crew_focus >> skill) & 1u) {
            const float sailors = std::max(1.0f, std::floor(jobs[static_cast<std::size_t>(skill)] + 1e-3f));
            if (module->base_hp != sailors || module->current_hp != sailors) {
                module->base_hp = module->current_hp = sailors;
                changed = true;
            }
        } else if (module->current_hp != 0.0f) {
            module->current_hp = 0.0f;
            changed = true;
        }
    }
    return changed;
}

// The gun crew share changed (crew focus, a broadside stood down): every
// reload still running continues at the new share, as if each advanced tick
// by tick at the share of the moment. gunners_before is the share before the
// change, floored like fire_ship's. True when a reload changed.
bool rescale_running_reloads(BattleShip& ship, float gunners_before, float game_time) {
    const float gunners_after = std::max(crew_shares(ship).guns, 0.05f);
    if (!(gunners_after > 0.0f) || gunners_before == gunners_after) return false;
    bool changed = false;
    for (std::size_t deck = 0; deck < ship.reload_until.size(); ++deck) {
        const float clock = deck_reload_clock(ship, deck, game_time);
        for (const float until : ship.reload_until[deck]) changed = changed || until > clock;
        naval::guard::rescale_remaining(ship.reload_until[deck], clock, gunners_before / gunners_after);
    }
    return changed;
}

// CrewFocusMessage (SET_CREW_SKILL_STATE): gunnery, sailing, survival,
// boarding priorities, each on its own; the client marks Sailing/Gunnery
// selected at 2 and Survival/Boarding at 3, others 1 (Boarding 0).
std::vector<unsigned char> make_crew_focus_context(unsigned focus) {
    return {static_cast<unsigned char>(focus & 2u ? 2 : 1), static_cast<unsigned char>(focus & 1u ? 2 : 1),
            static_cast<unsigned char>(focus & 4u ? 3 : 1), static_cast<unsigned char>(focus & 8u ? 3 : 0)};
}

// The client's PlayerRanksMap.Ranks: PlayerInfo's rank is an index into it.
constexpr std::int32_t kPlayerRankCount = 12;

// Angles shared by the battle code.

float wrap180(float degrees) {
    degrees = std::fmod(degrees + 180.0f, 360.0f);
    return degrees < 0.0f ? degrees + 180.0f : degrees - 180.0f;
}

// Heading (0 = +Z, clockwise) from one point towards another.
float bearing_to(float from_x, float from_z, float to_x, float to_z) {
    return std::atan2(to_x - from_x, to_z - from_z) * 180.0f / 3.14159265358979323846f;
}

// The range a bot fights at: where its heaviest gun's penetration has
// fallen to 70 % (CANNON_PENETRATION_DEGRADATION over km), kept to
// 150..450 m.
float bot_fighting_range(const BattleShip& ship) {
    float best = 0.0f;
    for (const auto& deck : ship.model.decks) {
        const naval::ModuleSlot* module = armed_deck_module(ship, deck);
        if (module == nullptr || !module->attributes) continue;
        const auto found = module->attributes->find("CANNON_PENETRATION_DEGRADATION");
        if (found == module->attributes->end() || !found->second.is_curve || found->second.curve.empty()) continue;
        float km = 0.0f;
        while (km < 1.5f &&
               naval::evaluate_curve(found->second.curve.data(), found->second.curve.size(), km) > 0.7f) {
            km += 0.01f;
        }
        best = std::max(best, km * 1000.0f);
    }
    return std::clamp(best, 150.0f, 450.0f);
}

// Land ahead of a bot: the water it needs to come to a heading and hold it.
// The hull holds its course for kBotHelmLagSeconds while the helm goes over,
// turns the short way on the circle its way and turning speed give it, then
// sails the new course; the hull centre and CheckLandCollision's feelers are
// sampled at least every hull length. A bot looks kBotLookAheadLengths hull
// lengths along the new course, or as far as kBotLookAheadSeconds of its
// present way if that is further. A heading whose turn meets land, or with
// land inside that reach, costs more than any sailing score, nearer land the
// more; land within twice the reach costs a little, so a bot keeps off a
// shore rather than skirting it. A hull with no way on (or aground) pivots
// where it lies, so a heading its feelers touch there is blocked too.
constexpr float kBotLookAheadLengths = 4.0f;
constexpr float kBotLookAheadSeconds = 25.0f;
constexpr float kBotHelmLagSeconds = 3.0f;
constexpr float kBotLandCost = 2.0f;
constexpr float kBotNearLandCost = 0.3f;

float bot_look_ahead(const BattleShip& ship) {
    return std::max(std::max(ship.model.hull_length, 1.0f) * kBotLookAheadLengths,
                    std::fabs(ship.motion.speed_mps) * kBotLookAheadSeconds);
}

// How far along `heading` the course is clear, out to `reach`; -1 when the
// turn onto it, or the hull where it lies, meets land.
float bot_course_clear(const naval::BattleTerrain& terrain, const BattleShip& ship, float heading, float reach,
                       float turning_speed_deg) {
    if (!terrain.active) return reach;
    constexpr float kRadians = 3.14159265f / 180.0f;
    const float length = std::max(ship.model.hull_length, 1.0f);
    const auto touches = [&](double x, double z, float at) {
        return naval::hull_blocked(terrain, x, z)
            || naval::feelers_touch(terrain, x, z, at, ship.model.hull_length, ship.model.hull_height);
    };
    double x = ship.motion.x;
    double z = ship.motion.z;
    const float speed = std::fabs(ship.motion.speed_mps);
    if ((ship.grounded || speed < 1.0f) && touches(x, z, heading)) return -1.0f;
    const float from = ship.motion.heading_deg;
    const float turn = wrap180(heading - from);
    if (speed > 0.0f && std::fabs(turn) > 1.0f) {
        const float lag = speed * kBotHelmLagSeconds;
        for (float along = std::min(length, lag); along <= lag; along += length) {
            if (touches(x + std::sin(from * kRadians) * along, z + std::cos(from * kRadians) * along, from)) {
                return -1.0f;
            }
        }
        x += std::sin(from * kRadians) * lag;
        z += std::cos(from * kRadians) * lag;
        const float radius = speed / (std::max(turning_speed_deg, 0.5f) * kRadians);
        const float side = turn >= 0.0f ? 1.0f : -1.0f;
        const int samples = std::max(1, static_cast<int>(std::ceil(radius * std::fabs(turn) * kRadians / length)));
        double end_x = x;
        double end_z = z;
        for (int sample = 1; sample <= samples; ++sample) {
            const float theta = turn * sample / samples;
            end_x = x + side * radius * (std::cos(from * kRadians) - std::cos((from + theta) * kRadians));
            end_z = z + side * radius * (std::sin((from + theta) * kRadians) - std::sin(from * kRadians));
            if (touches(end_x, end_z, from + theta)) return -1.0f;
        }
        x = end_x;
        z = end_z;
    }
    const int samples = std::max(4, static_cast<int>(std::ceil(reach / length)));
    for (int sample = 1; sample <= samples; ++sample) {
        const float along = reach * sample / samples;
        if (touches(x + std::sin(heading * kRadians) * along, z + std::cos(heading * kRadians) * along, heading)) {
            return reach * (sample - 1) / samples;
        }
    }
    return reach;
}

// Whether a bot may hold its present course: clear ahead for its reach.
bool bot_heading_clear(const naval::BattleTerrain& terrain, const BattleShip& ship, float heading) {
    const float reach = bot_look_ahead(ship);
    return bot_course_clear(terrain, ship, heading, reach, 0.0f) >= reach;
}

// Whether the map rises above the shelf (alpha 4 and up; the shelf draws at
// -27 m and deeper, below any hull's feelers) within `radius` of a hull:
// where it does not, no heading can ground it and the land costs are skipped.
bool land_near(const naval::BattleTerrain& terrain, const BattleShip& ship, float radius) {
    if (!terrain.active) return false;
    const double step = terrain.units_per_pixel;
    const int cells = static_cast<int>(std::ceil(radius / step)) + 1;
    // Each pixel of the square, through the block index (battle_terrain.h).
    return terrain.land_in_square(ship.motion.x, ship.motion.z, step, cells);
}

float bot_land_cost(const naval::BattleTerrain& terrain, const BattleShip& ship, float heading,
                    float turning_speed_deg) {
    const float reach = bot_look_ahead(ship);
    const float clear = bot_course_clear(terrain, ship, heading, 2.0f * reach, turning_speed_deg);
    if (clear < 0.0f) return kBotLandCost + 1.0f;
    if (clear < reach) return kBotLandCost + 1.0f - clear / reach;
    return kBotNearLandCost * (2.0f - clear / reach);
}

// The heading that makes the most way towards `wanted`: auto-trimmed sail
// power x cos(angle off `wanted`), in 5-degree steps, less a small cost for
// turning away from the current heading so a bot holds its tack. Upwind of
// its goal a bot therefore beats to windward on one tack, then the other.
// A heading the sails cannot drive (in irons) is a last resort: a hull with
// no way on cannot steer, and a land or collision cost could otherwise make
// it the best of a poor choice, over sailing along a shore.
// `extra_cost` (per heading) steers a bot off land and other hulls.
constexpr float kBotMinWayPower = 0.2f;
constexpr float kBotNoWayCost = 1.0f;

float best_heading(const BattleShip& ship, float wanted, float wind_heading,
                   const std::function<float(float)>& extra_cost = {}) {
    float best = wanted;
    float best_score = -1e9f;
    const naval::SailForceBonuses bonuses = sail_force_bonuses(ship);
    for (int degrees = 0; degrees < 360; degrees += 5) {
        const float heading = static_cast<float>(degrees);
        const float power = naval::trimmed_sail_power(
            ship.model, ship.sail_reference, naval::ship_wind_angle(heading, wind_heading), bonuses);
        const float toward = std::cos(wrap180(heading - wanted) * 3.14159265358979323846f / 180.0f);
        const float turn = std::fabs(wrap180(heading - ship.motion.heading_deg)) / 180.0f;
        const float score = power * toward - 0.15f * turn - (power < kBotMinWayPower ? kBotNoWayCost : 0.0f) -
                            (extra_cost ? extra_cost(heading) : 0.0f);
        if (score > best_score) {
            best_score = score;
            best = heading;
        }
    }
    return best;
}

// A bot with no way on cannot steer by its rudder (the rudder's force
// follows the speed), so it braces its yards for the turn, as a captain
// does in irons: NOSTALGIA's ApplyManualMastEffect turns a stopped hull.
// Without way it cannot tack either, so it turns the way round that keeps
// its bow off the wind's eye (in irons: falls off, then wears if the heading
// it wants is across the wind). It lets the yards go back to the
// auto-skipper once it has come round, or has way on, out of irons, with the
// short way round clear of the eye. It keeps the side it started turning to
// (a heading nearly astern would otherwise flip it from think to think).
// Fore and aft groups are tried over their travel in quarters for the
// hardest swing.
constexpr float kBotNoWaySpeed = 1.0f;     // m/s
constexpr float kBotWaySpeed = 2.0f;       // m/s
constexpr float kBotBraceTurn = 20.0f;     // degrees off the wanted heading
constexpr float kBotBracedTurn = 10.0f;
constexpr float kBotYardCommandDegrees = 5.0f;   // a full yard command until this close
// A bot that runs aground picks its way off once and holds it until it is
// afloat with way on, or this long, then chooses again if still aground: on
// the line where its feelers just touch, choosing every think would turn it
// back onto the shoal as soon as they cleared. It pivots where it lies, so
// the way off is a heading its feelers clear there, as far inside the clear
// arc as it can be (a heading at the edge may touch once the hull gets
// there; margins count up to kBotEscapeMargin), and one its sails drive.
// With none clear it points down the slope.
constexpr float kBotEscapeSeconds = 45.0f;
constexpr int kBotEscapeMargin = 9;   // 5-degree steps

float bot_escape_heading(const naval::BattleTerrain& terrain, const BattleShip& ship, float wind_heading) {
    std::array<bool, 72> clear{};
    bool any = false;
    for (int step = 0; step < 72; ++step) {
        const float heading = static_cast<float>(step * 5);
        clear[step] = !naval::hull_blocked(terrain, ship.motion.x, ship.motion.z) &&
            !naval::feelers_touch(terrain, ship.motion.x, ship.motion.z, heading, ship.model.hull_length,
                                  ship.model.hull_height);
        any = any || clear[step];
    }
    if (!any) {
        const float reach = std::max(ship.model.hull_length, 1.0f);
        const double east = terrain.height(ship.motion.x + reach, ship.motion.z) -
                            terrain.height(ship.motion.x - reach, ship.motion.z);
        const double north = terrain.height(ship.motion.x, ship.motion.z + reach) -
                             terrain.height(ship.motion.x, ship.motion.z - reach);
        return std::atan2(static_cast<float>(-east), static_cast<float>(-north)) * 180.0f / 3.14159265f;
    }
    float best = ship.motion.heading_deg;
    float best_score = -1e9f;
    const naval::SailForceBonuses bonuses = sail_force_bonuses(ship);
    for (int step = 0; step < 72; ++step) {
        if (!clear[step]) continue;
        int margin = 0;
        while (margin < 35 && clear[(step + margin + 1) % 72] && clear[(step + 71 - margin) % 72]) {
            ++margin;
        }
        const float heading = static_cast<float>(step * 5);
        const float power = naval::trimmed_sail_power(ship.model, ship.sail_reference,
                                                      naval::ship_wind_angle(heading, wind_heading),
                                                      bonuses);
        // Past the cap, a wider margin only breaks ties.
        const float score = static_cast<float>(std::min(margin, kBotEscapeMargin)) / kBotEscapeMargin +
                            std::max(power, 0.0f) + 0.001f * static_cast<float>(margin);
        if (score > best_score) {
            best_score = score;
            best = heading;
        }
    }
    return best;
}

struct YardBrace {
    float front = 0.0f;
    float rear = 0.0f;
    float torque = 0.0f;   // towards the wanted side; 0 when no setting turns it so
};

// +1 to turn to starboard onto `wanted`, -1 to port: the short way, unless
// the wind's eye lies on it.
float wearing_direction(float heading, float wanted, float wind_heading) {
    const float off = wrap180(wanted - heading);
    const float direction = off >= 0.0f ? 1.0f : -1.0f;
    const float eye = wrap180(wind_heading + 180.0f - heading);
    return eye * direction > 0.0f && std::fabs(eye) < std::fabs(off) ? -direction : direction;
}

YardBrace yard_brace(const naval::ShipModel& model, float wind_angle, float sail_level_percent, float direction) {
    float front_limit = 0.0f;
    float rear_limit = 0.0f;
    for (const naval::SailMast& mast : model.masts) {
        if (mast.type != 0) continue;
        if (mast.control == 1 || mast.control == 3) front_limit = static_cast<float>(mast.max_angle);
        else if (mast.control == 2) rear_limit = static_cast<float>(mast.max_angle);
    }
    naval::YardState yards = auto_trimmed_yards(model, wind_angle);
    yards.front_manual = yards.rear_manual = true;
    YardBrace best;
    for (int front = -4; front <= 4; ++front) {
        for (int rear = -4; rear <= 4; ++rear) {
            yards.front = front_limit * static_cast<float>(front) / 4.0f;
            yards.rear = rear_limit * static_cast<float>(rear) / 4.0f;
            const naval::SailForces forces =
                naval::nostalgia_sail_forces(model, wind_angle, yards, sail_level_percent, false);
            const float torque = (forces.front_mast_torque + forces.rear_mast_torque) * direction;
            if (torque > best.torque) best = {yards.front, yards.rear, torque};
        }
    }
    return best;
}

// One think of the brace for a bot that wants `wanted`: whether it braces
// (bot_bracing), its yard commands, and the rudder to the same side. When it
// does not brace, its yards are the auto-skipper's. `pivot`: it is aground.
bool steer_by_yards(BattleShip& bot, float wanted, float wind_heading, float& rudder, bool pivot = false) {
    const float wind_angle = naval::ship_wind_angle(bot.motion.heading_deg, wind_heading);
    const float off = wrap180(wanted - bot.motion.heading_deg);
    const float speed = std::fabs(bot.motion.speed_mps);
    const bool irons = naval::trimmed_sail_power(bot.model, bot.sail_reference, wind_angle,
                                                 sail_force_bonuses(bot)) < kBotMinWayPower;
    // Aground it pivots the short way (it has no way to lose to the eye).
    const float direction = pivot ? (off >= 0.0f ? 1.0f : -1.0f)
                                  : wearing_direction(bot.motion.heading_deg, wanted, wind_heading);
    if (pivot) bot.bot_brace_direction = direction;
    if (!bot.bot_bracing) {
        bot.bot_bracing = speed < kBotNoWaySpeed && std::fabs(off) > kBotBraceTurn;
        bot.bot_brace_direction = direction;
    } else if (std::fabs(off) < kBotBracedTurn ||
               (speed > kBotWaySpeed && !irons && direction == (off >= 0.0f ? 1.0f : -1.0f))) {
        bot.bot_bracing = false;
    }
    if (!bot.bot_bracing) {
        bot.control.front_yards = bot.control.rear_yards = 0.0f;
        bot.yards.front_manual = bot.yards.rear_manual = false;
        return false;
    }
    const YardBrace brace = yard_brace(bot.model, wind_angle, bot.motion.sail_level_percent, bot.bot_brace_direction);
    bot.control.front_yards = std::clamp((brace.front - bot.yards.front) / kBotYardCommandDegrees, -1.0f, 1.0f);
    bot.control.rear_yards = std::clamp((brace.rear - bot.yards.rear) / kBotYardCommandDegrees, -1.0f, 1.0f);
    rudder = bot.bot_brace_direction;
    return true;
}

// A ShipFireMessage context as the client builds it: side, every deck, the
// zone at `distance` and `angle_deg` in the side's space (off the beam,
// towards the bow for the right side), the loaded projectile, a rolling
// broadside (from the bow unless `distribution` says from the stern).
std::vector<unsigned char> make_bot_fire_context(const BattleShip& ship, unsigned char side, float game_time,
                                                 float distance, float angle_deg,
                                                 unsigned char distribution = kFireDistributionRollingFront) {
    std::vector<unsigned char> context;
    context.push_back(side);
    append_u16(context, 0xffff);
    append_f32(context, game_time);
    append_f32(context, distance);
    append_f32(context, distance);
    append_f32(context, ship.loadout.fire_zone.horizontal_width);
    append_f32(context, angle_deg / 90.0f);
    append_f32(context, 1.0f);
    unsigned char bullet = 0;
    for (std::size_t deck = 0; deck < ship.model.decks.size(); ++deck) {
        if (ship.model.decks[deck].side == side && deck < ship.deck_ammo.size() && ship.deck_ammo[deck] != nullptr) {
            bullet = static_cast<unsigned char>(ship.deck_ammo[deck]->index);
            break;
        }
    }
    context.push_back(bullet);
    context.push_back(0);  // FireMode.All
    context.push_back(distribution);
    context.push_back(0);  // no gyroscope
    append_u16(context, 0);
    context.insert(context.end(), 16, 0);  // BitMask72, set by the server
    return context;
}

// Guns on a side that are loaded now, and how many the side has.
std::pair<int, int> side_readiness(const BattleShip& ship, unsigned char side, float game_time) {
    int ready = 0, total = 0;
    for (std::size_t deck = 0; deck < ship.model.decks.size(); ++deck) {
        if (ship.model.decks[deck].side != side || armed_deck_module(ship, ship.model.decks[deck]) == nullptr) continue;
        for (std::size_t gun = 0; gun < ship.reload_until[deck].size(); ++gun) {
            if (ship.destroyed[deck][gun] || (ship.flooded_mask & (std::uint32_t{1} << deck)) != 0) continue;
            ++total;
            ready += ship.reload_until[deck][gun] <= game_time ? 1 : 0;
        }
    }
    return {ready, total};
}

// Bot captains (G8). How sharp a battle's bots are, 0..1, and whether they
// fight or run: the roster's "#bots skill role" line (battle_roster.py
// write_roster) times --bot-skill-scale. Skill sets how quickly a bot
// decides, how wide its aim errs (kBotAimError, drawn by the server), and
// which tactics it uses (spreading
// over targets and turning to fire from 0.35, crossing
// a crippled enemy's stern and quick raking fire from 0.5, fighting with
// its healthier side from 0.6). The roster's "#run preset" lines name the
// trader hulls of a merchant fleet: those bots run from the enemy and fire
// whenever a broadside or a stern chaser bears; their escorts fight.
//
// A host also sets (Promod: lobby [server] bot_skill, bot_skill_spread,
// bot_max_on_player, bot_repairs): "#botspread S" gives each bot its own
// skill, the roster's give or take up to S; "#botcap N" lets at
// most N bots chase one ship a player steers (0: no cap); "#botrepairs" lets
// bots use repair kits under the players' rules (off by default: kits are
// the players' edge); "#botmatchaim" lets a bot aim as well as the player it
// fights (bot_aim_sigma), and "#botmaxmiss S" caps how badly any bot aims.
// The cap on one player is that player's fair share
// of the bot's side plus one (choose_bot_target), at most "#botcap N".
struct BotTuning {
    float skill = kDefaultBotSkill;
    float spread = 0.0f;
    int max_on_player = 0;
    bool repairs = false;
    bool match_aim = false;
    float max_miss = 0.0f;  // "#botmaxmiss S": no bot aims worse than S (1 sigma, share of range); 0: none
    std::vector<std::string> run_presets;
};

constexpr float kBotSpreadSkill = 0.35f;
constexpr float kBotRakeSkill = 0.5f;
constexpr float kBotArmourSkill = 0.6f;
// Swapping to the other battery must not send a warship through a half
// circle away from its enemy just because the first broadside is reloading.
constexpr float kBotBroadsideTurnCost = 1.25f;
constexpr float kBotThreatRange = 500.0f;    // an enemy whose broadside bears this close draws fire
// Promod: a ship a human steers is worth chasing at this share of its
// distance, and crowding it costs this much per bot already on it (other
// targets: kBotCrowdCost), so most of a side converges on the human players.
constexpr float kBotHumanPriority = 0.5f;
constexpr float kBotHumanCrowdCost = 0.08f;
// Promod: an enemy also costs this much per metre between it and the nearest
// ship a player steers (either side), so both sides fight around the players
// instead of chasing each other away from them.
constexpr float kBotHumanAnchor = 2.0f;
constexpr float kBotCrowdCost = 0.25f;
constexpr float kBotRakeArc = 35.0f;         // degrees either side of bow or stern
// A running merchant eases to battle sails beyond this, so a slower captain
// still catches it: the battle cannot be left before it ends.
constexpr float kBotRunEaseDistance = 1200.0f;
// Bot gunnery never turns client-visible state into a sendable aim. A bot
// sends the server an intent, a side and an enemy, never an aim
// (BotVolley); the server resolves it with its own bot-only shot model
// (resolve_bot_aim) from what only the server holds: where the enemy will
// be, stepped on its captain's own helm, sail and yard commands
// (server_lookahead; clients are sent positions, headings, speed, the
// rudder's angle, sail level and yard angles, never the commands), and an
// error drawn from the server's own random stream. Its misjudgement, as a
// share of the range (1 sigma) along and across the line of fire: the base,
// plus the second figure x (1 - skill).
constexpr float kBotAimError = 0.01f;
constexpr float kBotAimErrorSloppy = 0.04f;  // 0.06 until 2026-12-22 (user: bots missed too much)
// Matching the target's aim (2026-12-22, user: "copy target precision"):
// against a player with at least kBotMatchAimShots measured shots, a bot
// aims as well as that player does (their median aim gap; a 2D error of
// sigma per axis has a median of kMedianGapPerSigma sigma), never worse
// than its own skill and never better than kBotAimError. A player who misses
// on purpose therefore gets the skill's bots, no worse.
constexpr std::size_t kBotMatchAimShots = 5;
constexpr float kMedianGapPerSigma = 1.1774f;
// A bot fires once the enemy bears inside the side's arc, within this many
// times its fighting range and this share of its guns' reach.
constexpr float kBotEngageRanges = 2.0f;
constexpr float kBotEngageReach = 0.85f;
// A turning target is expected to keep turning for at most this much
// (predict_pose, the self-test's measure of where shells fall).
constexpr float kBotTurnLeadCap = 45.0f;
// Turning to fire: onto the heading inside the side's arc (this far from
// its edge) that sails best, if that heading has at least this share of the
// hull's best sail power on any heading and is at most this far round. It
// lasts the time to turn 90 degrees plus kBotYawExtraSeconds; a bot that
// slows under kBotYawStallSpeed gives up, and either way it waits
// kBotYawCooldown before turning to fire again, including after a shot.
constexpr float kBotYawArcMargin = 10.0f;
constexpr float kBotYawMinPower = 0.5f;
constexpr float kBotYawMaxTurn = 120.0f;
constexpr float kBotYawExtraSeconds = 3.0f;
constexpr float kBotYawStallSpeed = 1.5f;
constexpr float kBotYawCooldown = 15.0f;
// Envelopment: stations off the target's bow, quarters first (outside its
// broadside arc), at least this many degrees apart and kBotSpacingLengths
// hull lengths apart at the fighting range.
constexpr float kBotStationBearing = 130.0f;
constexpr float kBotStationMinGap = 25.0f;
// Chase the hull itself until this many times the fighting range, then take
// the station. The station sits inside gun range, so arriving there is a
// fight rather than a pass along the edge.
constexpr float kBotStationCommit = 1.15f;
constexpr float kBotFightInside = 0.85f;
// Sheer off only this far inside the fighting range. Opening at 0.6x broke
// off a fight that had just started.
constexpr float kBotOpenRange = 0.45f;
// Bots keep this many hull lengths from friendly hulls, looking this far
// ahead; the cost peaks below a collision's.
constexpr float kBotSpacingLengths = 3.0f;
constexpr float kBotSpacingSeconds = 30.0f;
constexpr float kBotSpacingWeight = 0.4f;
// An intercept course looks at most this far ahead, assuming at least this
// speed (a bot turning or getting under way is slower than it will be).
constexpr float kBotInterceptSeconds = 60.0f;
constexpr float kBotMinInterceptSpeed = 3.0f;
constexpr std::uint8_t kBotModeClose = 0;
constexpr std::uint8_t kBotModeYaw = 1;

BotTuning read_roster_bots(std::istream& input, float scale) {
    BotTuning tuning;
    for (std::string line; std::getline(input, line);) {
        std::istringstream fields(line);
        std::string directive, preset;
        float skill = 0.0f;
        if (!(fields >> directive)) continue;
        if (directive == "#bots" && fields >> skill && std::isfinite(skill)) {
            tuning.skill = skill;
        } else if (directive == "#botspread") {
            float spread = 0.0f;
            if (fields >> spread && std::isfinite(spread)) tuning.spread = std::clamp(spread, 0.0f, 0.5f);
        } else if (directive == "#botcap") {
            int cap = 0;
            if (fields >> cap) tuning.max_on_player = std::clamp(cap, 0, 25);
        } else if (directive == "#botrepairs") {
            tuning.repairs = true;
        } else if (directive == "#botmatchaim") {
            tuning.match_aim = true;
        } else if (directive == "#botmaxmiss") {
            float miss = 0.0f;
            if (fields >> miss && std::isfinite(miss)) tuning.max_miss = std::clamp(miss, 0.0f, 0.2f);
        } else if (directive == "#run" && fields >> preset) {
            tuning.run_presets.push_back(preset);
        }
    }
    tuning.skill = std::clamp(tuning.skill * scale, 0.0f, 1.0f);
    return tuning;
}

BotTuning read_roster_bots(const std::string& path, float scale) {
    std::ifstream input(path);
    return read_roster_bots(input, scale);
}

// The rank a battle's bots show (PlayerInfo rank, an index into the
// client's 12 PlayerRanksMap.Ranks, E-085, kPlayerRankCount): skill spread
// evenly over the ladder, so skill 1 is the top admiral rank and skill 0 the lowest.

std::int32_t bot_rank(float skill) {
    return static_cast<std::int32_t>(
        std::lround(std::clamp(skill, 0.0f, 1.0f) * static_cast<float>(kPlayerRankCount - 1)));
}

// Seconds between a bot's decisions: 0.25 at skill 1, 0.75 at skill 0.
float bot_think_interval(float skill) {
    return 0.25f + 0.5f * (1.0f - skill);
}

// Hit points left on the four armour sides, 0..1.
float hull_health(const BattleShip& ship) {
    float sum = 0.0f;
    for (const char* side : {"ARMOR_FRONT", "ARMOR_BACK", "ARMOR_LEFT", "ARMOR_RIGHT"}) {
        sum += naval::module_ratio(ship.loadout, side);
    }
    return sum / 4.0f;
}

// Where a point lies off `ship`'s bow: 0 dead ahead, +-180 dead astern,
// positive to starboard.
float bearing_off_bow(const BattleShip& ship, float x, float z) {
    return wrap180(bearing_to(ship.motion.x, ship.motion.z, x, z) - ship.motion.heading_deg);
}

// A point in `ship`'s bow or stern arc, where its broadsides cannot bear
// and a broadside rakes it end to end.
bool in_rake_arc(const BattleShip& ship, float x, float z) {
    const float off = std::fabs(bearing_off_bow(ship, x, z));
    return off < kBotRakeArc || off > 180.0f - kBotRakeArc;
}

// The enemy a bot fights. Nearest first; from kBotSpreadSkill a bot also
// stays with its target, prefers a battered one, answers whoever has a
// broadside on it, leaves a target its side already crowds, and leaves
// idle personal-fleet ships until their captains are dealt with. `away`
// marks ships no bot may engage (a captain reconnecting); `human`, when
// given (Promod), marks ships a connected player steers, which bots prefer.
// Once its fair share of bots (see below; at most `max_on_player`, 0: no
// ceiling) already chase one such ship, a bot takes another enemy if there
// is one, so a lone player is not hunted by a whole side.
int choose_bot_target(const std::vector<BattleShip>& ships, std::size_t index, float skill,
                      const std::function<bool(std::size_t)>& away,
                      const std::function<bool(std::size_t)>& human = {}, int max_on_player = 0) {
    const BattleShip& bot = ships[index];
    // Bots on one player: its fair share of this side (this side's ships
    // afloat over the enemy's, rounded up) plus one, so 5 v 5 lets 2 chase
    // one player and 5 v 1 lets every one; never more than max_on_player
    // when that is set (2026-12-22, user: smarter than a fixed 2).
    int friends = 0, foes = 0;
    for (const BattleShip& ship : ships) {
        if (ship.flooding.sunk || ship.struck) continue;
        (ship.team == bot.team ? friends : foes) += 1;
    }
    const bool fair_share = static_cast<bool>(human) && foes > 0;
    int cap = fair_share ? (friends + foes - 1) / foes + 1 : 0;
    if (max_on_player > 0) cap = std::min(cap, max_on_player);
    std::vector<std::size_t> players;
    for (std::size_t ship = 0; human && ship < ships.size(); ++ship) {
        if (human(ship) && !ships[ship].flooding.sunk && !ships[ship].struck) players.push_back(ship);
    }
    int best = -1;
    float best_score = 0.0f;
    for (std::size_t other = 0; other < ships.size(); ++other) {
        const BattleShip& enemy = ships[other];
        if (enemy.team == bot.team || enemy.flooding.sunk || enemy.struck || (away && away(other))) continue;
        const float d = std::hypot(enemy.motion.x - bot.motion.x, enemy.motion.z - bot.motion.z);
        float score = d;
        if (!players.empty()) {
            float anchor = std::numeric_limits<float>::max();
            for (const std::size_t player : players) {
                anchor = std::min(anchor, std::hypot(enemy.motion.x - ships[player].motion.x,
                                                     enemy.motion.z - ships[player].motion.z));
            }
            score += kBotHumanAnchor * anchor;
        }
        const bool steered = human && human(other);
        if (steered) score *= kBotHumanPriority;
        if (steered && fair_share) {
            int chasing = 0;
            for (std::size_t friendly = 0; friendly < ships.size(); ++friendly) {
                const BattleShip& mate = ships[friendly];
                chasing += friendly != index && mate.bot && mate.team == bot.team && !mate.flooding.sunk &&
                    !mate.struck && mate.bot_target == static_cast<int>(other);
            }
            if (chasing >= cap) score += 1.0e6f;  // only if nothing else is left
        }
        if (skill >= kBotSpreadSkill) {
            if (static_cast<int>(other) == bot.bot_target) score *= 0.75f;
            score *= 1.0f - 0.35f * (1.0f - hull_health(enemy));
            const float off = std::fabs(bearing_off_bow(enemy, bot.motion.x, bot.motion.z));
            if (d < kBotThreatRange && off > 55.0f && off < 125.0f) score *= 0.8f;
            if (!enemy.autonomous) score *= 1.5f;
            int crowd = 0;
            for (std::size_t friendly = 0; friendly < ships.size(); ++friendly) {
                const BattleShip& mate = ships[friendly];
                crowd += friendly != index && mate.bot && mate.team == bot.team && !mate.flooding.sunk &&
                    !mate.struck && mate.bot_target == static_cast<int>(other);
            }
            score *= 1.0f + (steered ? kBotHumanCrowdCost : kBotCrowdCost) * static_cast<float>(crowd);
        }
        if (best < 0 || score < best_score) {
            best = static_cast<int>(other);
            best_score = score;
        }
    }
    return best;
}

// Every hull's heading as its sine and cosine, from the radians that
// ship_velocity_xz works out: best_heading weighs the
// spacing cost below at 72 headings a decision, and they read every other hull's
// course each time, so the sines are taken once a decision instead of 72
// times. The same floats either way.
struct HeadingTrig {
    float sine = 0.0f;
    float cosine = 1.0f;
};

void heading_trig(const std::vector<BattleShip>& ships, std::vector<HeadingTrig>& trig) {
    trig.resize(ships.size());
    for (std::size_t index = 0; index < ships.size(); ++index) {
        const float radians = ships[index].motion.heading_deg * 3.14159265358979323846f / 180.0f;
        trig[index] = {std::sin(radians), std::cos(radians)};
    }
}

// ship_velocity_xz with the heading's sine and cosine given.
std::pair<float, float> ship_velocity_xz(const naval::ShipMotion& motion, const HeadingTrig& trig) {
    return {trig.sine * motion.speed_mps + trig.cosine * motion.lateral_speed_mps,
            trig.cosine * motion.speed_mps - trig.sine * motion.lateral_speed_mps};
}

// Keeping clear of other hulls. A bot follows its own course ahead as its
// hull will really sail it: the present swing carries on while the helm goes
// over, the turn builds up to what the hull has at its present speed, then
// the new course holds. Every other hull keeps its speed and, for a while,
// its swing. Both take up their whole length with the bowsprit, and half
// their beam (ship_reach), and a bot wants kBotClearance metres of water
// between them, and kBotClearanceShare of both hull lengths. The largest
// hulls need some 300 m to turn away from a ship ahead, hence the look
// kBotCollisionSeconds ahead.
constexpr float kBotCollisionSeconds = 48.0f;
constexpr float kBotCollisionStep = 1.5f;
constexpr float kBotClearance = 10.0f;
constexpr float kBotClearanceShare = 0.1f;
// The cost (best_heading's scale; land costs 2 to 3) of a course that meets
// a hull at once, of one that meets it at the end of the look ahead, and of
// one that only just passes, at once.
constexpr float kBotCollisionCost = 2.0f;
constexpr float kBotLateCollisionCost = 0.8f;
constexpr float kBotClosePassCost = 0.8f;
constexpr float kBotPassingHold = 12.0f;   // seconds clear ahead for a steady helm

// The hulls near one bot, and where each will be at every step of the look
// ahead: worked out once a decision, read for each heading.
struct BotTraffic {
    struct Hull {
        const BattleShip* ship = nullptr;
        float clearance = 0.0f;   // metres of water wanted
        float gap = 0.0f;         // metres of water now
        float radius = 0.0f;      // both hulls' reach: farther apart than this and `clearance`, nothing to weigh
        int first = 1, last = 0;  // the steps at which any course at all could bring them that near
    };
    struct Pose {
        float x = 0.0f, z = 0.0f, sine = 0.0f, cosine = 1.0f;
    };
    static constexpr int kSteps = static_cast<int>(kBotCollisionSeconds / kBotCollisionStep);
    std::vector<Hull> hulls;
    std::vector<Pose> poses;      // hulls x (kSteps + 1)
    float turn_rate = 0.0f;       // degrees per second the bot's turn builds up to
    float turn_seconds = 0.0f;    // how long the build-up takes
};

void bot_traffic(const std::vector<BattleShip>& ships, std::size_t index, const naval::ShipStats& stats,
                 BotTraffic& traffic) {
    constexpr float kRadians = 3.14159265358979323846f / 180.0f;
    const BattleShip& bot = ships[index];
    traffic.hulls.clear();
    traffic.poses.clear();
    const float share = std::clamp(std::fabs(bot.motion.speed_mps) / std::max(stats.max_speed_mps, 0.1f), 0.0f, 1.0f);
    // The rudder's hold on the water at this speed; with little way on the
    // yards turn the hull (steer_by_yards), at a degree or so a second.
    const float hold = stats.turning_curve.empty()
        ? share : naval::evaluate_curve(stats.turning_curve.data(), stats.turning_curve.size(), share);
    traffic.turn_rate = std::max(stats.turning_speed_deg * std::clamp(hold, 0.0f, 1.0f), 1.0f);
    traffic.turn_seconds = std::clamp(stats.rudder_time + 0.5f * stats.rudder_half_turn_time, 1.0f, 12.0f);
    const float reach = std::max(ship_reach(bot).bow, ship_reach(bot).stern);
    const float speed = std::max(std::fabs(bot.motion.speed_mps), 2.0f);
    for (std::size_t other = 0; other < ships.size(); ++other) {
        const BattleShip& ship = ships[other];
        if (other == index) continue;   // a wreck still stands in the way (resolve_ship_contacts)
        BotTraffic::Hull hull;
        hull.ship = &ship;
        hull.radius = reach + std::max(ship_reach(ship).bow, ship_reach(ship).stern);
        hull.clearance = kBotClearance + kBotClearanceShare *
            (std::max(bot.model.hull_length, 1.0f) + std::max(ship.model.hull_length, 1.0f));
        const float dx = ship.motion.x - bot.motion.x, dz = ship.motion.z - bot.motion.z;
        const float far = hull.radius + hull.clearance +
            (speed + std::hypot(ship.motion.speed_mps, ship.motion.lateral_speed_mps)) * kBotCollisionSeconds;
        if (dx * dx + dz * dz > far * far) continue;
        const std::size_t start = traffic.poses.size();
        // Its swing holds for 45 degrees at most (predict_pose), and none
        // for a hull that is hardly moving.
        const float rate = std::fabs(ship.motion.speed_mps) > 0.5f
            ? ship.motion.final_turn_speed_deg + ship.motion.mast_turn_speed_deg : 0.0f;
        float x = ship.motion.x, z = ship.motion.z, turned = 0.0f;
        for (int step = 0; step <= BotTraffic::kSteps; ++step) {
            const float radians = (ship.motion.heading_deg + turned) * kRadians;
            const BotTraffic::Pose pose{x, z, std::sin(radians), std::cos(radians)};
            traffic.poses.push_back(pose);
            const float worth = hull.radius + hull.clearance + speed * static_cast<float>(step) * kBotCollisionStep;
            const float ox = x - bot.motion.x, oz = z - bot.motion.z;
            if (step > 0 && ox * ox + oz * oz <= worth * worth) {
                if (hull.last == 0) hull.first = step;
                hull.last = step;
            }
            x += (pose.sine * ship.motion.speed_mps + pose.cosine * ship.motion.lateral_speed_mps) * kBotCollisionStep;
            z += (pose.cosine * ship.motion.speed_mps - pose.sine * ship.motion.lateral_speed_mps) * kBotCollisionStep;
            turned = std::clamp(turned + rate * kBotCollisionStep, -45.0f, 45.0f);
        }
        if (hull.last == 0) {
            traffic.poses.resize(start);
            continue;
        }
        hull.gap = hull_gap(bot, ship);
        traffic.hulls.push_back(hull);
    }
}

// What coming to `heading` costs for the hulls near `bot`: 0 when it keeps
// its clearance of them all, up to kBotCollisionCost for a course that is
// about to meet one. Only water a course loses counts: with another hull
// close by already, the headings that open the gap cost nothing, and between
// those that keep it, the one that is clearer soon costs less.
// `within`: look no farther ahead than this many seconds.
float bot_collision_cost(const BotTraffic& traffic, const BattleShip& bot, float heading,
                         float within = kBotCollisionSeconds) {
    if (traffic.hulls.empty()) return 0.0f;
    constexpr float kRadians = 3.14159265358979323846f / 180.0f;
    const int steps = std::min(BotTraffic::kSteps, static_cast<int>(within / kBotCollisionStep));
    std::array<BotTraffic::Pose, BotTraffic::kSteps + 1> path;
    const float speed = std::max(bot.motion.speed_mps, 2.0f);
    float x = bot.motion.x, z = bot.motion.z;
    float left = std::remainder(heading - bot.motion.heading_deg, 360.0f);
    float rate = bot.motion.final_turn_speed_deg + bot.motion.mast_turn_speed_deg;
    const float build = traffic.turn_rate / traffic.turn_seconds * kBotCollisionStep;
    float radians = (heading - left) * kRadians;
    path[0] = {x, z, std::sin(radians), std::cos(radians)};
    for (int step = 1; step <= steps; ++step) {
        const BotTraffic::Pose& before = path[static_cast<std::size_t>(step) - 1];
        BotTraffic::Pose& now = path[static_cast<std::size_t>(step)];
        if (left == 0.0f && rate == 0.0f) {   // steadied on the course
            now.sine = before.sine;
            now.cosine = before.cosine;
        } else {
            const float wanted = std::clamp(left / kBotCollisionStep, -traffic.turn_rate, traffic.turn_rate);
            rate = wanted > rate ? std::min(wanted, rate + build) : std::max(wanted, rate - build);
            left -= rate * kBotCollisionStep;
            if (std::fabs(left) < 0.1f && std::fabs(rate) <= build) left = rate = 0.0f;
            radians = (heading - left) * kRadians;
            now.sine = std::sin(radians);
            now.cosine = std::cos(radians);
        }
        x += 0.5f * (before.sine + now.sine) * speed * kBotCollisionStep;
        z += 0.5f * (before.cosine + now.cosine) * speed * kBotCollisionStep;
        now.x = x;
        now.z = z;
    }
    float cost = 0.0f;
    for (std::size_t other = 0; other < traffic.hulls.size(); ++other) {
        const BotTraffic::Hull& hull = traffic.hulls[other];
        const BotTraffic::Pose* poses = &traffic.poses[other * (BotTraffic::kSteps + 1)];
        // Closer than it likes already: it must not get closer still.
        const float clearance = std::min(hull.clearance, std::max(hull.gap - 1.0f, 2.0f));
        const float worth = hull.radius + hull.clearance;
        float soon = hull.gap;
        for (int step = hull.first; step <= std::min(steps, hull.last); ++step) {
            const BotTraffic::Pose &own = path[static_cast<std::size_t>(step)], &its = poses[step];
            const float dx = own.x - its.x, dz = own.z - its.z;
            const bool apart = dx * dx + dz * dz > worth * worth;
            const float gap = apart ? hull.clearance
                : hull_gap(bot, own.x, own.z, own.sine, own.cosine, *hull.ship, its.x, its.z, its.sine, its.cosine);
            if (step * kBotCollisionStep <= 15.0f) soon = gap;
            if (gap >= clearance || (hull.gap < 2.0f && gap >= hull.gap)) continue;
            const float late = static_cast<float>(step) / static_cast<float>(BotTraffic::kSteps);
            if (gap <= 1.0f) {
                cost = std::max(cost, kBotCollisionCost + (kBotLateCollisionCost - kBotCollisionCost) * late);
                break;   // the first contact is the dearest
            }
            cost = std::max(cost, kBotClosePassCost * (1.0f - gap / std::max(clearance, 1.0f)) * (1.0f - 0.6f * late));
        }
        if (hull.gap < hull.clearance && soon < hull.clearance) {
            cost = std::max(cost, 0.4f * (1.0f - std::max(soon, 0.0f) / hull.clearance));
        }
    }
    return cost;
}

// The heading that puts the enemy (at `to_enemy`) inside `side`'s arc,
// kBotYawArcMargin from its edge, and sails best on this wind, less a
// small cost for turning; with its trimmed sail power as a share of the
// hull's best on any heading. A warship outside fighting range must not
// choose the opening half of the arc and turn a firing pass into a retreat.
std::pair<float, float> bot_firing_heading(const BattleShip& ship, unsigned char side, float to_enemy,
                                           float wind_heading) {
    const naval::SailForceBonuses bonuses = sail_force_bonuses(ship);
    const auto power = [&](float heading) {
        return naval::trimmed_sail_power(ship.model, ship.sail_reference,
                                         naval::ship_wind_angle(heading, wind_heading), bonuses);
    };
    float best_power = 0.0f;
    for (int degrees = 0; degrees < 360; degrees += 5) best_power = std::max(best_power, power(static_cast<float>(degrees)));
    const float beam = wrap180(to_enemy + (side == 1 ? -90.0f : 90.0f));
    const float limit = std::max(ship.loadout.fire_zone.max_horizontal_angle - kBotYawArcMargin, 0.0f);
    float best = beam;
    float best_score = -1e9f;
    float best_share = 0.0f;
    for (float offset = -limit; offset <= limit + 1e-3f; offset += 5.0f) {
        const float heading = wrap180(beam + offset);
        if (std::cos(wrap180(heading - to_enemy) * 3.14159265f / 180.0f) < -1e-4f) continue;
        const float share = best_power > 0.0f ? power(heading) / best_power : 0.0f;
        const float score = share - 0.15f * std::fabs(wrap180(heading - ship.motion.heading_deg)) / 180.0f;
        if (score > best_score) {
            best_score = score;
            best = heading;
            best_share = share;
        }
    }
    return {best, best_share};
}

// A ship's velocity over the water (x, z), metres per second: along its keel
// plus its drift to starboard.
std::pair<float, float> ship_velocity_xz(const naval::ShipMotion& motion) {
    const float radians = motion.heading_deg * 3.14159265358979323846f / 180.0f;
    return {std::sin(radians) * motion.speed_mps + std::cos(radians) * motion.lateral_speed_mps,
            std::cos(radians) * motion.speed_mps - std::sin(radians) * motion.lateral_speed_mps};
}

// Positive only while the actual relative velocity closes the range. Speed
// along the bot's keel alone counts a broadside pass or a retreat as pursuit.
float bot_closing_speed(const BattleShip& bot, const BattleShip& enemy) {
    const float dx = enemy.motion.x - bot.motion.x;
    const float dz = enemy.motion.z - bot.motion.z;
    const float distance = std::hypot(dx, dz);
    if (distance < 1e-4f) return 0.0f;
    const auto [vx, vz] = ship_velocity_xz(bot.motion);
    const auto [enemy_vx, enemy_vz] = ship_velocity_xz(enemy.motion);
    return ((vx - enemy_vx) * dx + (vz - enemy_vz) * dz) / distance;
}

// A poor closing rate while the bow is turned away says that the bot must
// complete its pursuit turn, not that it cannot catch this enemy. Only a
// ship under way with the target ahead can interrupt pursuit to turn and
// fire. This also keeps full sails from widening an outward recovery turn.
bool bot_pursuing(const BattleShip& bot, const BattleShip& enemy) {
    return bot.motion.speed_mps >= kBotWaySpeed &&
           std::fabs(bearing_off_bow(bot, enemy.motion.x, enemy.motion.z)) < 90.0f;
}

bool bot_may_turn_to_fire(const BattleShip& bot, const BattleShip& enemy, float game_time) {
    return bot.bot_mode != kBotModeYaw && !bot.grounded &&
           game_time >= bot.bot_next_yaw && bot_pursuing(bot, enemy);
}

// The range is falling, or holding. Stay on the chase. A firing turn is only
// for an enemy that is pulling away: leaving a closing course to shoot is
// what left fleets aligning outside gun range.
bool bot_commits_to_chase(const BattleShip& bot, const BattleShip& enemy) {
    return bot_closing_speed(bot, enemy) >= 0.0f;
}

void finish_bot_firing_turn(BattleShip& bot, float game_time) {
    bot.bot_mode = kBotModeClose;
    bot.bot_next_yaw = game_time + kBotYawCooldown * bot.bot_yaw_cooldown_factor;
}

naval::SailState bot_sail_state(const BattleShip& bot, const BattleShip& enemy, float range, bool runs) {
    const float distance = std::hypot(enemy.motion.x - bot.motion.x, enemy.motion.z - bot.motion.z);
    if (runs) return distance < kBotRunEaseDistance ? naval::SailState::Full : naval::SailState::Battle;
    // Full sails until the enemy is inside gun range, and again whenever the
    // range is opening. Battle sails are for the fight itself. The bow still
    // has to be toward the enemy: full sails while facing away sail out of
    // the battle.
    return bot_pursuing(bot, enemy) && (distance > range || bot_closing_speed(bot, enemy) < 0.0f)
        ? naval::SailState::Full : naval::SailState::Battle;
}

// How far a heading would bring `ships[index]` within kBotSpacingLengths
// hull lengths of a friendly hull over the next kBotSpacingSeconds, on
// straight courses at present speeds: 0 clear, up to kBotSpacingWeight for
// a mate it would close on soon. Drawing away from a mate costs nothing, so
// bots that started bunched can still find the headings that spread them.
float bot_spacing_cost(const std::vector<BattleShip>& ships, std::size_t index, float heading,
                       const std::vector<HeadingTrig>* trig = nullptr) {
    const BattleShip& bot = ships[index];
    const float radians = heading * 3.14159265358979323846f / 180.0f;
    const float speed = std::max(bot.motion.speed_mps, 2.0f);
    const float vx = std::sin(radians) * speed;
    const float vz = std::cos(radians) * speed;
    float cost = 0.0f;
    for (std::size_t other = 0; other < ships.size(); ++other) {
        const BattleShip& mate = ships[other];
        if (other == index || mate.team != bot.team || mate.flooding.sunk || mate.struck) continue;
        const float keep = kBotSpacingLengths *
            std::max({bot.model.hull_length, mate.model.hull_length, 1.0f});
        const float rx = mate.motion.x - bot.motion.x;
        const float rz = mate.motion.z - bot.motion.z;
        const auto [mate_vx, mate_vz] =
            trig != nullptr ? ship_velocity_xz(mate.motion, (*trig)[other]) : ship_velocity_xz(mate.motion);
        const float dvx = mate_vx - vx;
        const float dvz = mate_vz - vz;
        const float closing = dvx * dvx + dvz * dvz;
        const float approach = -(rx * dvx + rz * dvz);
        if (closing < 1e-4f || approach <= 0.0f) continue;
        const float t = std::min(approach / closing, kBotSpacingSeconds);
        const float miss = std::hypot(rx + dvx * t, rz + dvz * t);
        if (miss < keep) {
            cost = std::max(cost, kBotSpacingWeight * (1.0f - miss / keep) * (1.0f - 0.5f * t / kBotSpacingSeconds));
        }
    }
    return cost;
}

// Where to steer to meet a point moving at (vx, vz) from (x, z) at `speed`:
// the point's position when the ship can reach it, at most
// kBotInterceptSeconds ahead (then where the point will be by then, so a
// faster enemy is followed along its track rather than chased astern).
std::pair<float, float> intercept_point(float x, float z, float speed, float px, float pz, float vx, float vz) {
    const float rx = px - x;
    const float rz = pz - z;
    const float a = vx * vx + vz * vz - speed * speed;
    const float b = 2.0f * (rx * vx + rz * vz);
    const float c = rx * rx + rz * rz;
    float t = kBotInterceptSeconds;
    if (std::fabs(a) < 1e-4f) {
        if (b < 0.0f) t = -c / b;
    } else {
        const float discriminant = b * b - 4.0f * a * c;
        if (discriminant >= 0.0f) {
            const float root = std::sqrt(discriminant);
            for (const float candidate : {(-b - root) / (2.0f * a), (-b + root) / (2.0f * a)}) {
                if (candidate > 0.0f && candidate < t) t = candidate;
            }
        }
    }
    t = std::clamp(t, 0.0f, kBotInterceptSeconds);
    return {px + vx * t, pz + vz * t};
}

// A bot's station in the world: `station` degrees off the enemy's bow
// (positive to starboard) at `range`.
std::pair<float, float> station_point(const BattleShip& enemy, float station, float range) {
    const float radians = (enemy.motion.heading_deg + station) * 3.14159265358979323846f / 180.0f;
    return {enemy.motion.x + std::sin(radians) * range, enemy.motion.z + std::cos(radians) * range};
}

// Envelopment: when several bots fight one enemy, each takes a station off
// that enemy's bow, half to starboard and half to port (a side short of
// bots takes those nearest the enemy's bow-stern line), from
// kBotStationBearing outwards in steps of kBotStationMinGap degrees, or
// kBotSpacingLengths hull lengths at the fighting range if wider. The bot
// nearest the bow gets the station nearest the bow, so none crosses
// another. A bot alone on its target has no station.
void assign_bot_stations(std::vector<BattleShip>& ships) {
    std::map<int, std::vector<std::size_t>> groups;
    for (std::size_t index = 0; index < ships.size(); ++index) {
        BattleShip& bot = ships[index];
        bot.bot_has_station = false;
        if (bot.bot && bot.autonomous && !bot.flooding.sunk && !bot.struck && bot.bot_target >= 0 &&
            static_cast<std::size_t>(bot.bot_target) < ships.size()) {
            groups[bot.bot_target].push_back(index);
        }
    }
    for (const auto& [target, members] : groups) {
        if (members.size() < 2) continue;
        const BattleShip& enemy = ships[static_cast<std::size_t>(target)];
        std::vector<std::pair<float, std::size_t>> sides[2];  // starboard, port: (off the bow, ship)
        float length = 1.0f;
        float range = 1e9f;
        for (const std::size_t member : members) {
            const float off = bearing_off_bow(enemy, ships[member].motion.x, ships[member].motion.z);
            sides[off >= 0.0f ? 0 : 1].push_back({std::fabs(off), member});
            length = std::max(length, ships[member].model.hull_length);
            range = std::min(range, ships[member].bot_range > 0.0f ? ships[member].bot_range : 300.0f);
        }
        while (std::abs(static_cast<int>(sides[0].size()) - static_cast<int>(sides[1].size())) > 1) {
            auto& from = sides[0].size() > sides[1].size() ? sides[0] : sides[1];
            auto& to = &from == &sides[0] ? sides[1] : sides[0];
            const auto nearest_line = std::min_element(from.begin(), from.end(), [](const auto& a, const auto& b) {
                return std::min(a.first, 180.0f - a.first) < std::min(b.first, 180.0f - b.first);
            });
            to.push_back(*nearest_line);
            from.erase(nearest_line);
        }
        const float gap = std::max(kBotStationMinGap,
                                   kBotSpacingLengths * length / std::max(range, 1.0f) * 180.0f / 3.14159265f);
        for (int side = 0; side < 2; ++side) {
            auto& seats = sides[side];
            std::sort(seats.begin(), seats.end());
            std::vector<float> stations;
            for (int step = 0; stations.size() < seats.size() && step < 64; ++step) {
                const int k = (step + 1) / 2;
                const float bearing = kBotStationBearing + (step % 2 == 1 ? 1.0f : -1.0f) * static_cast<float>(k) * gap;
                if (bearing >= 15.0f && bearing <= 175.0f) stations.push_back(bearing);
            }
            std::sort(stations.begin(), stations.end());
            for (std::size_t seat = 0; seat < seats.size() && seat < stations.size(); ++seat) {
                BattleShip& bot = ships[seats[seat].second];
                bot.bot_has_station = true;
                bot.bot_station = side == 0 ? stations[seat] : -stations[seat];
            }
        }
    }
}

// The broadside a bot turns towards the enemy (1 right, 2 left): the one
// with more guns loaded and, from kBotArmourSkill, the one with more armour
// left, allowing for the turn needed to bear. `relative` (where the enemy
// lies off the bow) breaks a tie.
unsigned char bot_broadside_side(const BattleShip& bot, float relative, float game_time, float skill) {
    float score[3] = {0.0f, 0.0f, 0.0f};
    for (unsigned char side = 1; side <= 2; ++side) {
        const auto readiness = side_readiness(bot, side, game_time);
        if (readiness.second == 0) {
            score[side] = -1e6f;
            continue;
        }
        score[side] = static_cast<float>(readiness.first) / readiness.second;
        if (skill >= kBotArmourSkill) {
            score[side] += 0.75f * naval::module_ratio(bot.loadout, side == 1 ? "ARMOR_RIGHT" : "ARMOR_LEFT");
        }
        const float turn = std::fabs(wrap180(relative + (side == 1 ? -90.0f : 90.0f)));
        score[side] -= kBotBroadsideTurnCost * turn / 180.0f;
    }
    if (std::fabs(score[1] - score[2]) < 0.05f) return relative >= 0.0f ? 1 : 2;
    return score[1] > score[2] ? 1 : 2;
}

// A trader hull of a merchant fleet (the roster's "#run" lines) runs.
bool bot_runs(const BotTuning& tuning, const BattleShip& bot) {
    return std::find(tuning.run_presets.begin(), tuning.run_presets.end(), bot.loadout.preset_name) !=
        tuning.run_presets.end();
}

// The heading a bot wants before wind and obstacles: a merchant runs; a
// warship closes from afar on an intercept course (on the enemy itself until
// kBotStationCommit, then on its station inside gun range), lays `side` on
// inside its fighting range and opens the range under kBotOpenRange. From
// kBotRakeSkill it makes for the stern
// of an enemy too slow or dismasted to turn its broadside back.
float bot_course(const BattleShip& bot, const BattleShip& enemy, float range, unsigned char side,
                 const BotTuning& tuning) {
    const float distance = std::hypot(enemy.motion.x - bot.motion.x, enemy.motion.z - bot.motion.z);
    const float bearing = bearing_to(bot.motion.x, bot.motion.z, enemy.motion.x, enemy.motion.z);
    if (bot_runs(tuning, bot)) return wrap180(bearing + 180.0f);
    if (distance > range) {
        // Close on where the enemy, or this bot's station off its bow, will
        // be when the bot gets there.
        const auto [vx, vz] = ship_velocity_xz(enemy.motion);
        auto [px, pz] = std::make_pair(enemy.motion.x, enemy.motion.z);
        if (bot.bot_has_station && distance <= range * kBotStationCommit) {
            std::tie(px, pz) = station_point(enemy, bot.bot_station, range * kBotFightInside);
        }
        const auto [ix, iz] = intercept_point(bot.motion.x, bot.motion.z,
                                              std::max(bot.motion.speed_mps, kBotMinInterceptSpeed), px, pz, vx, vz);
        return bearing_to(bot.motion.x, bot.motion.z, ix, iz);
    }
    const bool crippled = enemy.motion.speed_mps < 1.5f || naval::module_ratio(enemy.loadout, "SAIL") < 0.35f;
    if (tuning.skill >= kBotRakeSkill && crippled && !in_rake_arc(enemy, bot.motion.x, bot.motion.z)) {
        const float radians = enemy.motion.heading_deg * 3.14159265358979323846f / 180.0f;
        const float stern_x = enemy.motion.x - std::sin(radians) * range * 0.5f;
        const float stern_z = enemy.motion.z - std::cos(radians) * range * 0.5f;
        if (std::hypot(stern_x - bot.motion.x, stern_z - bot.motion.z) > range * 0.25f) {
            return bearing_to(bot.motion.x, bot.motion.z, stern_x, stern_z);
        }
    }
    const float abeam = side == 1 ? -90.0f : 90.0f;
    return wrap180(bearing + (distance < range * kBotOpenRange ? abeam * 110.0f / 90.0f : abeam));
}

// Falling back: a bot whose hull or structure is under kBotFallBackHealth
// makes for the far side of its nearest sounder mate from its enemy,
// kBotFallBackLengths hull lengths beyond it, and fights again from there.
// With no such mate within kBotFallBackReach it fights on where it is.
constexpr float kBotFallBackHealth = 0.3f;
constexpr float kBotFallBackMateMargin = 0.2f;  // the mate's health over the bot's
constexpr float kBotFallBackReach = 3000.0f;
constexpr float kBotFallBackLengths = 2.0f;

float bot_health(const BattleShip& ship) {
    return std::min(hull_health(ship), naval::module_ratio(ship.loadout, "INTERNAL_STRUCTURE"));
}

// True, with the heading to steer, while `ships[index]` should fall back.
bool bot_fall_back(const std::vector<BattleShip>& ships, std::size_t index, const BattleShip& enemy,
                   float& heading) {
    const BattleShip& bot = ships[index];
    const float health = bot_health(bot);
    if (health >= kBotFallBackHealth) return false;
    const BattleShip* mate = nullptr;
    float nearest = kBotFallBackReach;
    for (std::size_t other = 0; other < ships.size(); ++other) {
        const BattleShip& ship = ships[other];
        if (other == index || ship.team != bot.team || ship.flooding.sunk || ship.struck) continue;
        if (bot_health(ship) < health + kBotFallBackMateMargin) continue;
        const float d = std::hypot(ship.motion.x - bot.motion.x, ship.motion.z - bot.motion.z);
        if (d < nearest) {
            nearest = d;
            mate = &ship;
        }
    }
    if (mate == nullptr) return false;
    float ax = mate->motion.x - enemy.motion.x, az = mate->motion.z - enemy.motion.z;
    const float length = std::hypot(ax, az);
    if (length < 1.0f) return false;
    const float beyond = kBotFallBackLengths * std::max(bot.model.hull_length, 20.0f);
    const float px = mate->motion.x + ax / length * beyond;
    const float pz = mate->motion.z + az / length * beyond;
    if (std::hypot(px - bot.motion.x, pz - bot.motion.z) < 0.75f * beyond) return false;  // there: fight
    heading = bearing_to(bot.motion.x, bot.motion.z, px, pz);
    return true;
}

// Penetration of `bullet` (client BulletType index) from the first armed
// deck of `side` at `distance`; -1 when that deck cannot load it.
float bot_side_penetration(const naval::CombatTables& tables, const BattleShip& bot, unsigned char side,
                           int bullet, float distance) {
    if (bullet < 0 || static_cast<std::size_t>(bullet) >= tables.projectiles.size()) return -1.0f;
    for (const auto& deck : bot.model.decks) {
        if (deck.side != side) continue;
        const naval::ModuleSlot* module = armed_deck_module(bot, deck);
        if (module == nullptr) continue;
        if (std::find(module->bullet_types.begin(), module->bullet_types.end(), bullet) == module->bullet_types.end()) {
            return -1.0f;
        }
        naval::Shot shot;
        shot.cannon = module;
        shot.cannon_ship = &bot.loadout;
        shot.cannon_modifiers = &bot.modifiers;
        shot.projectile = &tables.projectiles[static_cast<std::size_t>(bullet)];
        shot.distance_m = distance;
        return naval::shot_penetration(tables, shot);
    }
    return -1.0f;
}

// Heavier shot: with ball chosen, double shot at close range
// against a side ball already beats, double charge when ball no longer
// beats the side it faces and double charge does. `ball` is the choice so
// far; returns the client BulletType index to load.
constexpr float kBotDoubleShotRange = 120.0f;
constexpr int kBulletBall = 0, kBulletDouble = 2, kBulletDoubleCharge = 4;

int bot_heavy_shot(const naval::CombatTables& tables, const BattleShip& bot, unsigned char side,
                   const BattleShip& enemy, const char* board, float distance) {
    float base = 0.0f, thickness = 0.0f;
    naval::armour_thickness(tables, enemy.loadout, enemy.modifiers, board, 0.0f, base, thickness);
    const float ball = bot_side_penetration(tables, bot, side, kBulletBall, distance);
    if (ball < 0.0f) return kBulletBall;
    if (ball >= thickness) {
        const float doubled = bot_side_penetration(tables, bot, side, kBulletDouble, distance);
        return distance < kBotDoubleShotRange && doubled >= thickness ? kBulletDouble : kBulletBall;
    }
    const float charged = bot_side_penetration(tables, bot, side, kBulletDoubleCharge, distance);
    return charged >= thickness ? kBulletDoubleCharge : kBulletBall;
}

// Standing a broadside down (F5) when the crew is short: the side away from
// the enemy stops reloading, so its gunners man the engaged side. Both come
// back when the crew is full again, the enemy is not clearly on one beam, or
// another enemy is close on the far side. Returns the reloading-deck mask.
constexpr float kBotStandDownGunners = 0.95f;
constexpr float kBotDeckChangeSeconds = 20.0f;

std::uint16_t bot_reloading_mask(const BattleShip& bot, float gunners, float relative, bool far_side_threat) {
    const float beam = std::fabs(relative);
    if (gunners >= kBotStandDownGunners || beam < 50.0f || beam > 130.0f || far_side_threat) {
        return std::numeric_limits<std::uint16_t>::max();
    }
    const unsigned char away = relative >= 0.0f ? 2 : 1;
    std::uint16_t mask = std::numeric_limits<std::uint16_t>::max();
    for (std::size_t deck = 0; deck < bot.model.decks.size() && deck < 16; ++deck) {
        if (bot.model.decks[deck].side == away) mask = static_cast<std::uint16_t>(mask & ~(std::uint16_t{1} << deck));
    }
    return mask;
}

// Sail trim: a bot in the fight heeling past this share of its hull's
// SHIP_MAX_ROLL_ANGLE takes in sail (one step under battle sails), since
// the heel lifts or drops its guns and puts a holed lee side under.
constexpr float kBotHeelTrim = 0.6f;

// Yaw rate, degrees per second (rudder and yards).
float yaw_rate_deg(const naval::ShipMotion& motion) {
    return motion.final_turn_speed_deg + motion.mast_turn_speed_deg;
}

// Where a ship will be after `seconds` on its present speed and drift and,
// if `turning`, its present yaw rate, the turn capped at kBotTurnLeadCap.
struct PredictedPose {
    float x = 0.0f;
    float z = 0.0f;
    float heading = 0.0f;
};

PredictedPose predict_pose(const naval::ShipMotion& motion, float seconds, bool turning) {
    PredictedPose pose{motion.x, motion.z, motion.heading_deg};
    const float rate = turning ? yaw_rate_deg(motion) : 0.0f;
    const int steps = std::clamp(static_cast<int>(std::ceil(std::max(seconds, 0.0f) / 0.1f)), 1, 400);
    const float dt = std::max(seconds, 0.0f) / static_cast<float>(steps);
    float turned = 0.0f;
    for (int step = 0; step < steps; ++step) {
        const float before = turned;
        turned = std::clamp(turned + rate * dt, -kBotTurnLeadCap, kBotTurnLeadCap);
        const float radians = (motion.heading_deg + (before + turned) * 0.5f) * 3.14159265358979323846f / 180.0f;
        pose.x += (std::sin(radians) * motion.speed_mps + std::cos(radians) * motion.lateral_speed_mps) * dt;
        pose.z += (std::cos(radians) * motion.speed_mps - std::sin(radians) * motion.lateral_speed_mps) * dt;
    }
    pose.heading = wrap180(motion.heading_deg + turned);
    return pose;
}

// The hull a ship heading `heading` shows along a line of fire on
// `bearing`: its width across that line and its depth along it, from the
// prefab's hull length and beam.
std::pair<float, float> presented_size(const BattleShip& ship, float heading, float bearing) {
    const float length = std::max(ship.model.hull_length, 1.0f);
    const float beam = ship.model.ship_size_x > 0.0f ? ship.model.ship_size_x
                       : ship.model.hull_width > 0.0f ? ship.model.hull_width
                                                      : length * 0.25f;
    const float radians = (bearing - heading) * 3.14159265358979323846f / 180.0f;
    const float s = std::fabs(std::sin(radians));
    const float c = std::fabs(std::cos(radians));
    return {length * s + beam * c, length * c + beam * s};
}

// Height of a ship's hull above the water: SurfaceHullHeight from the
// prefab, else half its hull height.
float freeboard(const BattleShip& ship) {
    if (ship.model.surface_hull_height > 0.0f) return ship.model.surface_hull_height;
    return ship.model.hull_height > 0.0f ? ship.model.hull_height * 0.5f : 3.0f;
}

// A side's guns as one battery: its armed deck with the most barrels (whose
// gun stands for the side), how many of its decks are armed, and how long a
// full broadside rolls (plan_fired_bullets' CalculateLaunchTimes).
struct SideBattery {
    int deck = -1;
    int decks = 0;
    float roll = 0.0f;
};

SideBattery side_battery(const BattleShip& ship, unsigned char side) {
    SideBattery battery;
    int busiest = 0;
    for (std::size_t index = 0; index < ship.model.decks.size(); ++index) {
        const auto& deck = ship.model.decks[index];
        const naval::ModuleSlot* module = deck.side == side ? armed_deck_module(ship, deck) : nullptr;
        if (module == nullptr || deck.cannons.empty()) continue;
        ++battery.decks;
        const int bullets = static_cast<int>(deck.cannons.size()) * std::max(1, module->cannon_bullets_per_shot);
        if (battery.deck < 0 || bullets > busiest) {
            battery.deck = static_cast<int>(index);
            busiest = bullets;
        }
    }
    if (battery.deck >= 0) {
        const auto& table = battery.decks == 1 ? kLaunchSpreadDetailed : kLaunchSpread;
        battery.roll = side == 1 || side == 2
            ? table[std::clamp(busiest, 0, static_cast<int>(table.size()) - 1)]
            : 1.0f;
    }
    return battery;
}

// A world point in `side`'s space (plan_fired_bullets' frame) from a ship at
// `motion`: the inverse of the launch's rotate_y(heading), flat.
Vec3 side_space_of(const naval::ShipMotion& motion, unsigned char side, float x, float z) {
    return to_side_space(side, rotate_y(Vec3{x - motion.x, 0.0f, z - motion.z}, -motion.heading_deg));
}

// Where a ship will be after `seconds` as the server will move it: its own
// motion model stepped from its exact present state (drift and turn speeds
// included) on its captain's present commands, which only the server holds,
// with its present sail forces. Grounding and contacts are left out.
naval::ShipMotion lookahead_motion(naval::ShipMotion motion, const naval::ShipStats& stats,
                                   const naval::ShipControl& control, const naval::SailForces& forces,
                                   const naval::NostalgiaSailingTuning& tuning, bool nostalgia, bool manual,
                                   bool bot, float seconds) {
    constexpr float kStep = 0.1f;
    const int steps = std::clamp(static_cast<int>(std::ceil(std::max(seconds, 0.0f) / kStep)), 0, 100);
    const float dt = steps > 0 ? seconds / static_cast<float>(steps) : 0.0f;
    for (int step = 0; step < steps; ++step) {
        if (nostalgia) {
            naval::update_nostalgia_sail_level(motion, stats, control.sail, dt);
            naval::step_nostalgia_ship(motion, stats, control, forces, tuning, manual, bot, dt);
        } else {
            naval::step_ship(motion, stats, control, dt);
        }
    }
    return motion;
}

naval::ShipMotion server_lookahead(const BattleShip& ship, float seconds, bool nostalgia,
                                   const naval::NostalgiaSailingTuning& tuning) {
    thread_local naval::ShipStats stats;  // a bot's aim asks three times a shot
    effective_motion(ship, stats);
    if (ship.base_turning_attribute > 0.0f) {
        stats.turning_speed_deg *= std::clamp(
            naval::ship_attribute_or(ship.loadout, ship.modifiers, "SHIP_TURNING_SPEED", 0.0f) /
                ship.base_turning_attribute,
            0.0f, 1.0f);
    }
    return lookahead_motion(ship.motion, stats, ship.control, ship.nostalgia_forces, tuning, nostalgia,
                            ship.yards.front_manual || ship.yards.rear_manual, ship.bot && !ship.commanded, seconds);
}

// Working free of another hull. A bot whose hull has been against another
// for kBotTouchSeconds, or that lies against one with hardly any way on,
// stops sailing for its enemy and does what a captain does: furl the jibs,
// lay the yards aback and go astern, swing where it lies, or draw ahead,
// with the rudder and the yards turning the bow one way, the other, or not
// at all. It tries each in its head on the server's own motion model (its
// present way, sails, yards and wind, the hulls and the land about it),
// kept up or followed by drawing ahead, takes the one that is clear of
// every hull soonest, and holds it until it has kBotBrokenAway metres of
// water. Now and then it looks again, and changes only for a way that is
// much quicker. Its commands are a player's: sail, jibs, rudder and yards.
constexpr float kBotTouchSeconds = 1.0f;
constexpr float kBotBrokenAway = 12.0f;       // metres of water
constexpr float kBotBreakLook = 80.0f;        // seconds tried ahead
constexpr float kBotBreakFirst = 25.0f;       // ... of them on the manoeuvre before drawing ahead
constexpr float kBotBreakAgain = 12.0f;       // seconds before it looks again
constexpr float kBotBreakStep = 0.25f;
constexpr float kBotBreakLate = 5.0f;         // seconds past its time before a way is given up
constexpr float kBotBreakYardSeconds = 5.0f;  // how often the tried yards are laid anew
constexpr float kBotBreakChange = 10.0f;      // seconds quicker a new way must be

struct BreakAway {
    int drive = 0;          // 1 ahead, 0 swinging where it lies, -1 astern
    int turn = 0;           // 1 to starboard, -1 to port
    float clear_in = 0.0f;  // seconds until kBotBrokenAway metres of water; kBotBreakLook: not in sight
};

// The yards for a manoeuvre, over their travel in quarters: the forward
// force it wants, and the swing. (The legacy sailing model's yards swing no
// hull, so there `turn` is 0 here and the rudder's alone.)
YardBrace break_away_yards(const naval::ShipModel& model, float wind_angle, float sail_level_percent, int drive, int turn) {
    float front_limit = 0.0f, rear_limit = 0.0f;
    for (const naval::SailMast& mast : model.masts) {
        if (mast.type != 0) continue;
        if (mast.control == 1 || mast.control == 3) front_limit = static_cast<float>(mast.max_angle);
        else if (mast.control == 2) rear_limit = static_cast<float>(mast.max_angle);
    }
    naval::YardState yards = auto_trimmed_yards(model, wind_angle);
    yards.front_manual = yards.rear_manual = true;
    YardBrace best;
    float best_score = -1e9f;
    for (int front = -2; front <= 2; ++front) {
        for (int rear = -2; rear <= 2; ++rear) {
            if (rear != 0 && rear_limit <= 0.0f) continue;
            yards.front = front_limit * static_cast<float>(front) / 2.0f;
            yards.rear = rear_limit * static_cast<float>(rear) / 2.0f;
            const naval::SailForces forces =
                naval::nostalgia_sail_forces(model, wind_angle, yards, sail_level_percent, drive <= 0);
            const float torque = (forces.front_mast_torque + forces.rear_mast_torque) * static_cast<float>(turn);
            const float score = 2.0f * forces.forward * static_cast<float>(drive) + torque;
            if (score > best_score) {
                best_score = score;
                best = {yards.front, yards.rear, torque};
            }
        }
    }
    return best;
}

// Of the ways out for `ships[index]` (see above), the best. `wanted`: the
// heading it would sail if it were free, which settles a close choice.
// `held`: the manoeuvre it is on, or nullptr; `failed`: it should have been
// clear by now, so another way is taken.
BreakAway plan_bot_break_away(const std::vector<BattleShip>& ships, std::size_t index, float wanted, float wind_heading,
                              const naval::ShipStats& stats, const naval::NostalgiaSailingTuning& tuning, bool nostalgia,
                              const naval::BattleTerrain& terrain, const BreakAway* held = nullptr, bool failed = false) {
    constexpr float kRadians = 3.14159265358979323846f / 180.0f;
    const BattleShip& bot = ships[index];
    struct Near {
        const BattleShip* ship;
        std::vector<Vec3> outline;
        float vx, vz, sine, cosine;
    };
    std::vector<Near> near;
    for (std::size_t other = 0; other < ships.size(); ++other) {
        const BattleShip& ship = ships[other];
        if (other == index || std::hypot(ship.motion.x - bot.motion.x, ship.motion.z - bot.motion.z) >
                                  ship_reach(bot).bow + ship_reach(ship).bow + 60.0f) continue;
        const auto [vx, vz] = ship_velocity_xz(ship.motion);
        near.push_back({&ship, world_footprint(ship), vx, vz, std::sin(ship.motion.heading_deg * kRadians),
                        std::cos(ship.motion.heading_deg * kRadians)});
    }
    const bool shore = land_near(terrain, bot, 4.0f * std::max(bot.model.hull_length, 1.0f));
    const naval::SailForceBonuses bonuses = sail_force_bonuses(bot);
    const std::vector<float> health = mast_health(bot);
    const float wind_factor = std::clamp(1.0f - bot.wind_shadow, 0.0f, 1.0f);
    std::vector<float> pushed;
    std::vector<Vec3> own, theirs;
    const auto lever = [](float to, float from) { return std::clamp((to - from) / kBotYardCommandDegrees, -1.0f, 1.0f); };
    // Seconds until clear, more for one that is not or that ends badly.
    const auto try_way = [&](int first_drive, int turn, bool then_ahead, float give_up, float& clear_in) {
        naval::ShipMotion motion = bot.motion;
        naval::YardState yards = bot.yards;
        naval::ShipControl control;
        control.sail = naval::SailState::Full;
        control.rudder = static_cast<float>(turn);
        YardBrace brace;
        naval::SailForces forces;
        pushed.assign(near.size() * 2, 0.0f);
        clear_in = kBotBreakLook;
        float water = 0.0f, foul = 0.0f, aground = 0.0f;
        const int steps = static_cast<int>(kBotBreakLook / kBotBreakStep);
        const int lay = static_cast<int>(kBotBreakYardSeconds / kBotBreakStep);
        for (int step = 0; step < steps; ++step) {
            const float after = static_cast<float>(step + 1) * kBotBreakStep;
            if (after + 0.1f * foul + 2.0f * aground >= give_up) return give_up;   // no better than the best so far
            const int drive = then_ahead && after > kBotBreakFirst ? 1 : first_drive;
            const float wind_angle = naval::ship_wind_angle(motion.heading_deg, wind_heading);
            if (step % lay == 0) {
                brace = break_away_yards(bot.model, wind_angle, std::max(motion.sail_level_percent, 50.0f), drive,
                                         nostalgia ? turn : 0);
            }
            naval::step_yards(yards, bot.model, bot.loadout.rhea_turn_speed, bot.loadout.spanker_turn_speed,
                              lever(brace.front, yards.front), lever(brace.rear, yards.rear), wind_angle, kBotBreakStep);
            // Aground as step_simulation has it: no way ahead, a pivot by the helm.
            const bool grounded = shore && naval::feelers_touch(terrain, motion.x, motion.z, motion.heading_deg,
                                                                bot.model.hull_length, bot.model.hull_height);
            if (grounded) motion.speed_mps = std::min(motion.speed_mps, 0.0f);
            if (nostalgia) {
                if (step % 4 == 0) {
                    forces = naval::nostalgia_sail_forces(bot.model, wind_angle, yards, std::max(motion.sail_level_percent, 0.0f),
                                                          drive <= 0, &health, bonuses);
                    forces.forward *= wind_factor;
                    forces.front_mast_torque *= wind_factor;
                    forces.rear_mast_torque *= wind_factor;
                }
                naval::SailForces driving = forces;
                if (grounded) driving.forward = std::min(driving.forward, 0.0f);
                naval::update_nostalgia_sail_level(motion, stats, control.sail, kBotBreakStep);
                naval::step_nostalgia_ship(motion, stats, control, driving, tuning, true, true, kBotBreakStep);
            } else {
                control.sail_power = naval::sail_power(bot.model, bot.sail_reference, wind_angle, yards, &health, bonuses);
                if (grounded) control.sail_power = std::min(control.sail_power, 0.0f);
                naval::step_ship(motion, stats, control, kBotBreakStep);
            }
            if (grounded) {
                motion.heading_deg = naval::grounded_heading(motion.heading_deg, control.rudder, stats.turning_speed_deg,
                                                             kBotBreakStep);
                aground += kBotBreakStep;
            }
            // Against the others, as resolve_ship_contacts has it: each
            // gives way by half, and the way into the other hull is lost.
            const float sine = std::sin(motion.heading_deg * kRadians), cosine = std::cos(motion.heading_deg * kRadians);
            water = std::numeric_limits<float>::max();
            for (std::size_t other = 0; other < near.size(); ++other) {
                const Near& hull = near[other];
                const float ox = pushed[other * 2] + hull.vx * after, oz = pushed[other * 2 + 1] + hull.vz * after;
                const float gap = hull_gap(bot, motion.x, motion.z, sine, cosine, *hull.ship, hull.ship->motion.x + ox,
                                           hull.ship->motion.z + oz, hull.sine, hull.cosine);
                water = std::min(water, gap);
                if (gap >= 2.0f) continue;
                own.clear();
                for (const auto& p : bot.footprint) {
                    own.push_back({motion.x + p[0] * cosine + p[1] * sine, 0.0f, motion.z - p[0] * sine + p[1] * cosine});
                }
                theirs = hull.outline;
                for (Vec3& p : theirs) p = p + Vec3{ox, 0.0f, oz};
                ShipContact contact;
                if (!outlines_overlap(own, theirs, contact)) continue;
                const Vec3 push = contact.normal * (contact.depth * 0.5f);
                motion.x -= push.x;
                motion.z -= push.z;
                pushed[other * 2] += push.x;
                pushed[other * 2 + 1] += push.z;
                bleed_speed_into(motion, contact.normal);
                foul += kBotBreakStep;
            }
            if (water >= kBotBrokenAway) {
                clear_in = after;
                break;
            }
        }
        const float short_of = clear_in < kBotBreakLook ? 0.0f : kBotBrokenAway - std::clamp(water, -20.0f, kBotBrokenAway);
        const float off = std::fabs(wrap180(wanted - motion.heading_deg)) / 180.0f;
        return clear_in + 3.0f * short_of + 0.1f * foul + 2.0f * aground + 4.0f * off;
    };
    BreakAway best;
    float best_score = 1e9f;
    if (held != nullptr && !failed) {
        best = *held;
        for (const bool then_ahead : {false, true}) {
            float clear_in = 0.0f;
            const float score = try_way(held->drive, held->turn, then_ahead, best_score, clear_in);
            if (score < best_score) {
                best_score = score;
                best.clear_in = clear_in;
            }
        }
        best_score -= kBotBreakChange;
    }
    for (const int drive : {-1, 1, 0}) {
        for (const int turn : {0, -1, 1}) {
            for (const bool then_ahead : {false, true}) {
                if ((drive == 0 && (turn == 0 || !nostalgia)) || (drive == 1 && then_ahead)) continue;
                if (failed && held != nullptr && drive == held->drive && turn == held->turn) continue;
                float clear_in = 0.0f;
                const float score = try_way(drive, turn, then_ahead, best_score, clear_in);
                if (score < best_score) {
                    best_score = score;
                    best = {drive, turn, clear_in};
                }
            }
        }
    }
    return best;
}

// One think of the manoeuvre a bot holds: its sails, jibs, yards and rudder.
void steer_break_away(BattleShip& bot, float wind_heading, bool nostalgia) {
    const YardBrace brace = break_away_yards(bot.model, naval::ship_wind_angle(bot.motion.heading_deg, wind_heading),
                                             std::max(bot.motion.sail_level_percent, 50.0f), bot.bot_break_drive,
                                             nostalgia ? bot.bot_break_turn : 0);
    bot.control.front_yards = std::clamp((brace.front - bot.yards.front) / kBotYardCommandDegrees, -1.0f, 1.0f);
    bot.control.rear_yards = std::clamp((brace.rear - bot.yards.rear) / kBotYardCommandDegrees, -1.0f, 1.0f);
    bot.control.sail = naval::SailState::Full;
    bot.control.rudder = static_cast<float>(bot.bot_break_turn);
    bot.depower_sails = bot.bot_break_drive <= 0;
}

// It is free, or no longer minds: the yards go back to the auto-skipper and
// the jibs are set.
void end_break_away(BattleShip& bot) {
    if (!bot.bot_breaking_away) return;
    bot.bot_breaking_away = false;
    bot.yards.front_manual = bot.yards.rear_manual = false;
    bot.depower_sails = false;
}

// Whether `ships[index]` is foul of a hull, or still too near the one it was
// foul of: the least water to any other hull.
float least_water(const std::vector<BattleShip>& ships, std::size_t index) {
    const BattleShip& bot = ships[index];
    float least = std::numeric_limits<float>::max();
    for (std::size_t other = 0; other < ships.size(); ++other) {
        const BattleShip& ship = ships[other];
        const float dx = ship.motion.x - bot.motion.x, dz = ship.motion.z - bot.motion.z;
        const float reach = ship_reach(bot).bow + ship_reach(ship).bow + 2.0f * kBotBrokenAway;
        if (other == index || dx * dx + dz * dz > reach * reach) continue;
        least = std::min(least, hull_gap(bot, ship));
    }
    return least;
}

// Whether a bot's side bears on `enemy` (the bot at `motion`, which may be a
// heading it is only considering): the enemy where it lies now inside the
// side's arc, within kBotEngageRanges x its fighting range and
// kBotEngageReach of the guns' reach. This decides whether to fire; it is not
// an aim. The aim is resolve_bot_aim's.
struct BotShot {
    bool valid = false;
    bool in_arc = false;
    bool fires = false;     // in the arc and in range: worth a broadside
    float range = 0.0f;     // to the enemy, now
    float roll = 0.0f;      // seconds the broadside rolls
    float reach = 0.0f;     // metres
    float width = 0.0f;     // the enemy's presented width
    unsigned char distribution = kFireDistributionRollingFront;
};

BotShot plan_bot_shot(const BattleShip& bot, const naval::ShipMotion& motion, unsigned char side,
                      const BattleShip& enemy) {
    BotShot shot;
    const SideBattery battery = side_battery(bot, side);
    const ZoneAnchor zone = fire_zone_anchor(bot, side);
    if (battery.deck < 0 || zone.deck < 0) return shot;
    const CannonProfile profile = deck_cannon_profile(bot, static_cast<std::size_t>(battery.deck));
    if (profile.speed <= 1.0f) return shot;
    const auto& deck = bot.model.decks[static_cast<std::size_t>(battery.deck)];
    const naval::ModuleSlot* module = armed_deck_module(bot, deck);
    const float gun_height = std::max(deck.cannons.front().y, 0.5f);
    const float max_angle = naval::slot_attribute_or(bot.loadout, bot.modifiers, module->slot_id, "CANNON_MAX_ANGLE", 0.0f);
    const float top = max_angle > 0.0f ? max_angle * 3.14159265358979323846f / 180.0f : 1.0f;
    shot.reach = landing_range(profile, top, gun_height, 0.0f);
    shot.roll = battery.roll;
    shot.range = std::hypot(enemy.motion.x - motion.x, enemy.motion.z - motion.z);
    shot.width = presented_size(enemy, enemy.motion.heading_deg,
                                bearing_to(motion.x, motion.z, enemy.motion.x, enemy.motion.z)).first;
    const Vec3 offset = side_space_of(motion, side, enemy.motion.x, enemy.motion.z) - zone.origin;
    shot.in_arc = std::fabs(side_space_angle(offset)) <= zone_angle_limit_degrees(bot.loadout.fire_zone, side);
    shot.fires = shot.in_arc && std::hypot(offset.x, offset.z) <= shot.reach * kBotEngageReach &&
                 shot.range <= kBotEngageRanges * (bot.bot_range > 0.0f ? bot.bot_range : bot_fighting_range(bot));
    // Rolling_Front fires bow to stern, so its fall of shot sweeps aft.
    const auto [own_vx, own_vz] = ship_velocity_xz(motion);
    const auto [enemy_vx, enemy_vz] = ship_velocity_xz(enemy.motion);
    const float keel_radians = motion.heading_deg * 3.14159265358979323846f / 180.0f;
    const float keel = (enemy_vx - own_vx) * std::sin(keel_radians) + (enemy_vz - own_vz) * std::cos(keel_radians);
    shot.distribution = keel <= 0.0f ? kFireDistributionRollingFront : kFireDistributionRollingBack;
    shot.valid = true;
    return shot;
}

// A bot's intent: fire this side at this enemy. It carries no aim, so the
// client's input format cannot express it; the server alone turns it into
// one (resolve_bot_aim).
struct BotVolley {
    int target = -1;
    unsigned char side = 0;
};

struct BotAim {
    bool valid = false;
    float distance = 0.0f;  // zone distance from the zone origin, as the FIRE context carries it
    float angle = 0.0f;     // side-space degrees, as the FIRE context carries it (over 90)
    float flight = 0.0f;    // seconds
};

// The server's bot-only shot model: where the enemy will be when the shell
// lands (`future`, seconds ahead to the enemy's motion: server_lookahead in a
// battle), the shell's flight on the server's own ballistics, the shooter's
// own way carried by the shell, then `along` and `across` metres of drawn
// error. Without the server's lookahead there is nothing to aim from here.
BotAim resolve_bot_aim(const BattleShip& bot, unsigned char side, const naval::ShipMotion& enemy_now,
                       const std::function<naval::ShipMotion(float)>& future, float along, float across) {
    BotAim aim;
    const SideBattery battery = side_battery(bot, side);
    const ZoneAnchor zone = fire_zone_anchor(bot, side);
    if (battery.deck < 0 || zone.deck < 0 || !future) return aim;
    const CannonProfile profile = deck_cannon_profile(bot, static_cast<std::size_t>(battery.deck));
    if (profile.speed <= 1.0f) return aim;
    const auto& deck = bot.model.decks[static_cast<std::size_t>(battery.deck)];
    const float gun_height = std::max(deck.cannons.front().y, 0.5f);
    const naval::ShipMotion& motion = bot.motion;
    const float mid_roll = battery.roll * 0.5f;
    const auto [own_vx, own_vz] = ship_velocity_xz(motion);
    const float keel_radians = motion.heading_deg * 3.14159265358979323846f / 180.0f;
    const float keel_vx = std::sin(keel_radians) * motion.speed_mps;
    const float keel_vz = std::cos(keel_radians) * motion.speed_mps;
    float aim_x = enemy_now.x;
    float aim_z = enemy_now.z;
    for (int iteration = 0; iteration < 3; ++iteration) {
        const float range = std::max(std::hypot(aim_x - motion.x, aim_z - motion.z), 1.0f);
        bool found = false;
        aim.flight = shot_flight_time(profile, range, ballistic_elevation(range, gun_height, 0.0f, profile, found));
        const naval::ShipMotion landing = future(mid_roll + aim.flight);
        const float carried = shell_carry_time(profile, aim.flight);
        aim_x = landing.x - own_vx * mid_roll - keel_vx * carried;
        aim_z = landing.z - own_vz * mid_roll - keel_vz * carried;
    }
    const float rx = aim_x - motion.x;
    const float rz = aim_z - motion.z;
    const float length = std::max(std::hypot(rx, rz), 1.0f);
    aim_x += rx / length * along + rz / length * across;
    aim_z += rz / length * along - rx / length * across;
    const Vec3 offset = side_space_of(motion, side, aim_x, aim_z) - zone.origin;
    aim.distance = std::max(std::hypot(offset.x, offset.z), 1.0f);
    aim.angle = side_space_angle(offset);
    aim.valid = true;
    return aim;
}

// Aim accuracy, a player stat: how far each FIRE's aim point
// (zone `distance` at `angle_deg` in side space) lay from the server's own
// ideal shot at the enemy it was aimed at, in metres.
float aim_gap(float distance, float angle_deg, const BotAim& ideal) {
    const Vec3 claimed = side_space_point(angle_deg, distance);
    const Vec3 best = side_space_point(ideal.angle, ideal.distance);
    return std::hypot(claimed.x - best.x, claimed.z - best.z);
}

// The same gap by its two parts, in shares of `range`: past the enemy, and to
// the side of the line of fire.
naval::guard::AimMiss aim_miss(float distance, float angle_deg, const BotAim& ideal, float range) {
    const float radians = (angle_deg - ideal.angle) * 3.14159265358979323846f / 180.0f;
    return {(distance * std::cos(radians) - ideal.distance) / range, distance * std::sin(radians) / range};
}

// A bot's aim error (1 sigma, a share of the range) at `target`: its skill's,
// or the player's own measured aim where that is better (kBotMatchAimShots),
// and never worse than `max_miss` (the host's max miss; 0: none). The max
// miss and the skill only ever cap the error, so a player who misses on
// purpose cannot make bots miss more.
float bot_aim_sigma(float skill, const BattleShip& target, bool match_aim, float max_miss = 0.0f) {
    float sigma = kBotAimError + kBotAimErrorSloppy * (1.0f - std::clamp(skill, 0.0f, 1.0f));
    if (match_aim && !target.bot && target.aim_gaps.size() >= kBotMatchAimShots) {
        sigma = std::min(sigma, std::max(kBotAimError, median_of(target.aim_gaps) / kMedianGapPerSigma));
    }
    if (max_miss > 0.0f) sigma = std::min(sigma, std::max(kBotAimError, max_miss));
    return sigma;
}


// One battle instance: the roster's players and bots in one simulation.
//
// The open-world backend (or the dev launcher) writes the roster before it
// sends anyone here; the listener re-reads it whenever a battle starts, so it
// never decides which ships fight. Each line is tab separated:
//
//     player|bot|fleet <TAB> team <TAB> nation <TAB> preset <TAB> name [<TAB> repairs [<TAB> crew
//         [<TAB> modules [<TAB> skin,flag [<TAB> ammunition [<TAB> fleet-owner]]]]]]
//
// ammunition is ball,chain,grape,gunpowder items in the hold ("-" or absent:
// the client's unlimited hold, as for bots); firing spends it (take_shot_ammo).
//
// The optional repairs field is the hull,sail,crew repair items in the ship's
// hold ("-" for none given); they become its REPAIR_ARMOR, REPAIR_SAIL and
// REPAIR_CREW kits. The optional crew is the sailors aboard. Without them
// the preset's kits stand and the ship sails with its CREW module's full
// complement (presets carry test values such as 20).
//
// team is Naval.Protocol TeamType (0 Left, 1 Right), nation a client nation
// index, preset a Database/DesignModel/Presets name. A player line's name is
// the captain's login as the client sends it in InstanceJoinInfo ("*" accepts
// any one captain, for local development). Blank lines and lines starting
// with '#' are ignored.
struct RosterEntry {
    bool bot = false;
    bool autonomous = true;
    std::uint8_t team = 0;
    std::int32_t nation = 0;
    std::string preset;
    std::string name;
    std::array<int, 3> repairs{-1, -1, -1};  // hull, sail, crew items; -1 keeps the preset's
    int crew = -1;                           // sailors aboard; -1 is a full complement
    // Item templates applied as external modules: frame, planking, refits,
    // fitted upgrades, knowledge books and officer perks
    // (extracted/items/modules.txt).
    std::vector<int> modules;
    // The captain's ship skin (ShipInstance.skinId) and flag (PlayerInfo.flagId).
    std::int32_t skin = 0;
    std::int32_t flag = 0;
    // Ammunition in the hold: ball, chain, grape, gunpowder; -1 is unlimited.
    std::array<std::int32_t, 4> ammo{-1, -1, -1, -1};
    std::string fleet_owner;
    // The ordinary persistent Ship item controlled by this row. NPCs carry
    // a separate private wreck Ship item for every eligible captain.
    std::int64_t ship_item_id = 0;
    std::vector<std::pair<std::string, std::int64_t>> wreck_holds;
    // Explicit physical batteries from an owned ship.  Empty template means
    // the captain deliberately has no cannon in that deck group.
    std::vector<std::pair<std::string, std::string>> cannons;
    int cosmetic_rank = -1;  // Promod-only presentation, independent of bot skill.
};

bool valid_preset_name(const std::string& preset) {
    return !preset.empty() && std::all_of(preset.begin(), preset.end(), [](unsigned char value) {
        return std::isalnum(value) || value == '_';
    });
}

// promod: no wildcard names. The lobby's nicknames come from players, so a
// captain called "*" must not become the open world's "any captain" row.
bool parse_roster(std::istream& input, std::vector<RosterEntry>& roster, std::string& error, bool bot_only = false,
                  bool promod = false) {
    roster.clear();
    std::string line;
    int number = 0;
    std::map<int, int> cosmetic_ranks;
    while (std::getline(input, line)) {
        ++number;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.rfind("#promod-rank ", 0) == 0) {
            std::istringstream fields(line.substr(13));
            int slot = -1, rank = -1;
            std::string extra;
            if (!(fields >> slot >> rank) || (fields >> extra) || slot < 0 || rank < 0 || rank >= kPlayerRankCount ||
                !cosmetic_ranks.emplace(slot, rank).second) {
                error = "invalid or duplicate Promod cosmetic rank";
                return false;
            }
            continue;
        }
        if (line.empty() || line[0] == '#') {
            continue;
        }
        std::vector<std::string> fields;
        std::size_t start = 0;
        for (std::size_t tab; (tab = line.find('\t', start)) != std::string::npos; start = tab + 1) {
            fields.push_back(line.substr(start, tab - start));
        }
        fields.push_back(line.substr(start));
        RosterEntry entry;
        const auto fail = [&](const std::string& why) {
            error = "roster line " + std::to_string(number) + ": " + why;
            return false;
        };
        if (fields.size() < 5 || fields.size() > 14) {
            return fail("expected kind, team, nation, preset, name, optional repairs, crew, modules, skin,flag "
                        "ammunition, fleet owner, ship item id, wreck holds and fitted cannons");
        }
        if (fields.size() >= 14 && fields[13] != "-") {
            std::istringstream cannons(fields[13]);
            for (std::string value; std::getline(cannons, value, ',');) {
                const std::size_t separator = value.find('=');
                if (separator == std::string::npos || separator == 0 ||
                    value.find('=', separator + 1) != std::string::npos) {
                    return fail("fitted cannon must be DECK_group=module-template or DECK_group=-");
                }
                const std::string group = value.substr(0, separator);
                const std::string template_name = value.substr(separator + 1) == "-"
                    ? std::string{} : value.substr(separator + 1);
                const bool valid_group = group == "DECK_1" || group == "DECK_2" || group == "DECK_3" ||
                    group == "DECK_4" || group == "DECK_FRONT" || group == "DECK_2_FRONT" ||
                    group == "DECK_3_FRONT" || group == "DECK_4_FRONT" || group == "DECK_BACK" ||
                    group == "DECK_2_BACK" || group == "DECK_3_BACK" || group == "DECK_4_BACK" ||
                    group == "DECK_CENTRAL";
                if (!valid_group || template_name.size() > 128 ||
                    std::any_of(template_name.begin(), template_name.end(), [](unsigned char c) {
                        return c < 0x20 || c == ',' || c == '=' || c == '/' || c == '\\';
                    }) || std::any_of(entry.cannons.begin(), entry.cannons.end(),
                                      [&](const auto& cannon) { return cannon.first == group; })) {
                    return fail("invalid or duplicate fitted cannon");
                }
                entry.cannons.emplace_back(group, template_name);
            }
        }
        if (fields.size() >= 11 && fields[10] != "-") {
            entry.fleet_owner = fields[10];
            if (entry.fleet_owner.empty() || entry.fleet_owner.size() > 64 ||
                std::any_of(entry.fleet_owner.begin(), entry.fleet_owner.end(),
                            [](unsigned char value) { return value < 0x20; })) {
                return fail("fleet owner must be a printable captain name");
            }
        }
        if (fields.size() >= 12 && fields[11] != "-") {
            if (fields[11].empty() || fields[11].size() > 18 ||
                !std::all_of(fields[11].begin(), fields[11].end(), ::isdigit)) {
                return fail("ship item id must be a positive integer or -");
            }
            try {
                entry.ship_item_id = std::stoll(fields[11]);
            } catch (const std::exception&) {
                return fail("ship item id is out of range");
            }
            if (entry.ship_item_id <= 0) {
                return fail("ship item id must be positive");
            }
        }
        if (fields.size() >= 13 && fields[12] != "-") {
            std::istringstream holds(fields[12]);
            for (std::string value; std::getline(holds, value, ',');) {
                const std::size_t separator = value.rfind(':');
                if (separator == std::string::npos || separator == 0 || separator + 1 == value.size()) {
                    return fail("wreck hold must be captain:item-id");
                }
                const std::string captain = value.substr(0, separator);
                const std::string id = value.substr(separator + 1);
                if (captain.size() > 64 ||
                    std::any_of(captain.begin(), captain.end(), [](unsigned char c) { return c < 0x20; }) ||
                    id.size() > 18 || !std::all_of(id.begin(), id.end(), ::isdigit)) {
                    return fail("wreck hold must name a printable captain and positive item id");
                }
                try {
                    const std::int64_t item_id = std::stoll(id);
                    if (item_id <= 0 || std::any_of(entry.wreck_holds.begin(), entry.wreck_holds.end(),
                            [&](const auto& hold) {
                                return hold.first.size() == captain.size() &&
                                    std::equal(hold.first.begin(), hold.first.end(), captain.begin(),
                                               [](unsigned char a, unsigned char b) {
                                                   return std::tolower(a) == std::tolower(b);
                                               });
                            })) {
                        return fail("wreck hold item id must be positive and captain unique");
                    }
                    entry.wreck_holds.emplace_back(captain, item_id);
                } catch (const std::exception&) {
                    return fail("wreck hold item id is out of range");
                }
            }
        }
        if (fields.size() >= 10 && fields[9] != "-") {
            int ball = -1, chain = -1, grape = -1, powder = -1;
            char extra = 0;
            if (std::sscanf(fields[9].c_str(), "%d,%d,%d,%d%c", &ball, &chain, &grape, &powder, &extra) != 4 ||
                ball < 0 || chain < 0 || grape < 0 || powder < 0) {
                return fail("ammunition must be ball,chain,grape,gunpowder item counts");
            }
            entry.ammo = {ball, chain, grape, powder};
        }
        if (fields.size() >= 9 && fields[8] != "-") {
            int skin = -1, flag = -1;
            char extra = 0;
            if (std::sscanf(fields[8].c_str(), "%d,%d%c", &skin, &flag, &extra) != 2 || skin < 0 || skin > 255 ||
                flag < 0 || flag > 100000) {
                return fail("skin,flag must be two small non-negative numbers");
            }
            entry.skin = skin;
            entry.flag = flag;
        }
        if (fields.size() >= 8 && fields[7] != "-") {
            std::istringstream ids(fields[7]);
            for (std::string id; std::getline(ids, id, ',');) {
                if (id.empty() || id.size() > 9 || !std::all_of(id.begin(), id.end(), ::isdigit)) {
                    return fail("modules must be item template ids");
                }
                entry.modules.push_back(std::stoi(id));
            }
        }
        if (fields.size() >= 7 && fields[6] != "-") {
            if (fields[6].empty() || fields[6].size() > 6 ||
                !std::all_of(fields[6].begin(), fields[6].end(), ::isdigit)) {
                return fail("crew must be a sailor count");
            }
            entry.crew = std::stoi(fields[6]);
        }
        if (fields.size() >= 6 && fields[5] != "-") {
            int hull = -1, sail = -1, crew = -1;
            char extra = 0;
            if (std::sscanf(fields[5].c_str(), "%d,%d,%d%c", &hull, &sail, &crew, &extra) != 3 || hull < 0 ||
                sail < 0 || crew < 0) {
                return fail("repairs must be hull,sail,crew item counts");
            }
            entry.repairs = {hull, sail, crew};
        }
        if (fields[0] != "player" && fields[0] != "bot" && fields[0] != "fleet") {
            return fail("kind must be player, bot or fleet");
        }
        entry.bot = fields[0] != "player";
        entry.autonomous = fields[0] == "bot";
        if ((fields[0] == "fleet") != !entry.fleet_owner.empty()) {
            return fail("only a fleet row may name a fleet owner");
        }
        if (!entry.wreck_holds.empty() && (fields[0] != "bot" || !entry.fleet_owner.empty())) {
            return fail("only an NPC bot row may have wreck holds");
        }
        if (fields[1] != "0" && fields[1] != "1") {
            return fail("team must be 0 (Left) or 1 (Right)");
        }
        entry.team = static_cast<std::uint8_t>(fields[1][0] - '0');
        if (fields[2].empty() || fields[2].size() > 3 ||
            !std::all_of(fields[2].begin(), fields[2].end(), ::isdigit) ||
            std::stoi(fields[2]) > 255) {
            return fail("nation must be 0..255");
        }
        entry.nation = std::stoi(fields[2]);
        if (!valid_preset_name(fields[3])) {
            return fail("preset must be a Presets file name");
        }
        entry.preset = fields[3];
        entry.name = fields[4];
        if (entry.name.empty() || entry.name.size() > 64 ||
            std::any_of(entry.name.begin(), entry.name.end(),
                        [](unsigned char value) { return value < 0x20; })) {
            return fail("name must be 1..64 printable characters");
        }
        if (entry.bot && entry.name == "*") {
            return fail("a bot needs a name");
        }
        if (promod && entry.name == "*") {
            return fail("a Promod captain needs a name, not the wildcard *");
        }
        roster.push_back(std::move(entry));
    }
    if (roster.empty() || (!bot_only && std::none_of(roster.begin(), roster.end(), [](const RosterEntry& e) { return !e.bot; }))) {
        error = "roster has no player";
        return false;
    }
    const auto left = std::count_if(roster.begin(), roster.end(),
                                    [](const RosterEntry& entry) { return entry.team == 0; });
    const auto right = std::count_if(roster.begin(), roster.end(),
                                     [](const RosterEntry& entry) { return entry.team == 1; });
    if (left > static_cast<std::ptrdiff_t>(kMaxShipsPerTeam) ||
        right > static_cast<std::ptrdiff_t>(kMaxShipsPerTeam)) {
        error = "a battle side has more than " + std::to_string(kMaxShipsPerTeam) + " ships";
        return false;
    }
    for (const auto& [slot, rank] : cosmetic_ranks) {
        if (static_cast<std::size_t>(slot) >= roster.size()) {
            error = "Promod cosmetic rank references an absent slot";
            return false;
        }
        roster[slot].cosmetic_rank = rank;
    }
    return true;
}

bool read_roster(const std::string& path, std::vector<RosterEntry>& roster, std::string& error, bool bot_only = false,
                 bool promod = false) {
    std::ifstream input(path);
    if (!input) {
        error = "cannot open roster " + path;
        return false;
    }
    return parse_roster(input, roster, error, bot_only, promod);
}

// The roster's "#terrain x z" line (battle_roster.py write_roster): the
// open-world point under battle (0, 0). False without one.
std::string read_battle_generation(std::istream& input) {
    std::string line;
    while (std::getline(input, line)) {
        if (line.rfind("#battle ", 0) == 0) return line.substr(8);
        if (!line.empty() && line[0] != '#') break;
    }
    return {};
}

std::string read_battle_generation(const std::string& path) {
    std::ifstream input(path);
    return read_battle_generation(input);
}

// Promod: the roster's "#campaign <secret>" line, this round's half of the
// RakNet password (instance|campaign). Empty when absent.
std::string read_roster_campaign(const std::string& path) {
    std::ifstream input(path);
    std::string line;
    while (std::getline(input, line)) {
        if (line.rfind("#campaign ", 0) == 0) return line.substr(10);
        if (!line.empty() && line[0] != '#') break;
    }
    return {};
}

// Promod: "#addr <slot> <ip>" lines. A player slot accepts its captain's name
// only from the IP that joined the server over HTTP.
std::map<int, std::string> read_roster_addresses(std::istream& input) {
    std::map<int, std::string> addresses;
    for (std::string line; std::getline(input, line);) {
        if (!line.empty() && line[0] != '#') break;
        std::istringstream fields(line);
        std::string directive, address;
        int slot = -1;
        if (fields >> directive && directive == "#addr" && fields >> slot >> address && slot >= 0) {
            addresses[slot] = address;
        }
    }
    return addresses;
}

std::map<int, std::string> read_roster_addresses(const std::string& path) {
    std::ifstream input(path);
    return read_roster_addresses(input);
}

// Promod, optional: "#token <slot> <secret>" lines give a captain's join token
// and "#require-token" makes it compulsory. A join may carry it after the
// name ("<name>\x1f<token>", battle_guard.h split_join_token); the stock
// client sends the bare name, which is accepted unless the roster requires a
// token.
std::map<int, std::string> read_roster_tokens(std::istream& input, bool& required) {
    std::map<int, std::string> tokens;
    required = false;
    for (std::string line; std::getline(input, line);) {
        if (!line.empty() && line[0] != '#') break;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream fields(line);
        std::string directive, token;
        int slot = -1;
        if (!(fields >> directive)) continue;
        if (directive == "#require-token") {
            required = true;
        } else if (directive == "#token" && fields >> slot >> token && slot >= 0 && token.size() >= 16 &&
                   token.size() <= 128) {
            tokens[slot] = token;
        }
    }
    return tokens;
}

std::map<int, std::string> read_roster_tokens(const std::string& path, bool& required) {
    std::ifstream input(path);
    return read_roster_tokens(input, required);
}

// Same-length comparison that does not stop at the first difference.
bool same_secret(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    unsigned char difference = 0;
    for (std::size_t i = 0; i < a.size(); ++i) difference |= static_cast<unsigned char>(a[i] ^ b[i]);
    return difference == 0;
}

// An IP as the lobby writes it (#addr/#allow, and a watcher's address on a
// "watch" command): hex digits, dots and colons.
bool plain_address(const std::string& address) {
    return address.size() >= 2 && address.size() <= 45 &&
           std::all_of(address.begin(), address.end(), [](unsigned char c) {
               return std::isxdigit(c) || c == '.' || c == ':';
           });
}

// The round's shot luck (common/shot_luck.h): the "#luck <64 hex digits>" line.
// "" without one, from an older lobby: the balls fall as this server's own chance has it.
std::string read_roster_luck(const std::string& path) {
    std::ifstream input(path);
    for (std::string line; std::getline(input, line) && (line.empty() || line[0] == '#');) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("#luck ", 0) != 0) continue;
        const std::string key = line.substr(6);
        const bool whole = key.size() == 64 && std::all_of(key.begin(), key.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
        return whole ? key : "";
    }
    return {};
}

// Every IP that may send battle traffic: the "#addr" captains and the
// "#allow <ip>" lines the lobby writes for everyone it has admitted
// (spectators and takeovers included). The battle server hands this list to
// RakNet, which accepts connections only from these addresses.
std::set<std::string> read_roster_allow(std::istream& input) {
    std::set<std::string> allowed;
    for (std::string line; std::getline(input, line);) {
        if (!line.empty() && line[0] != '#') break;
        std::istringstream fields(line);
        std::string directive;
        if (!(fields >> directive)) continue;
        if (directive == "#allow") {
            std::string address;
            if (fields >> address) allowed.insert(address);
        } else if (directive == "#addr") {
            int slot = -1;
            std::string address;
            if (fields >> slot >> address && slot >= 0) allowed.insert(address);
        }
    }
    return allowed;
}

bool read_roster_terrain(const std::string& path, double& x, double& z) {
    std::ifstream input(path);
    for (std::string line; std::getline(input, line);) {
        std::istringstream fields(line);
        std::string directive;
        if (fields >> directive && directive == "#terrain" && fields >> x >> z && std::isfinite(x)
            && std::isfinite(z)) {
            return true;
        }
    }
    return false;
}

// --bot-chat: the bots' answers, a line each, the text as a captain's would be
// shown. Empty lines, those starting with # and any that a captain could not
// send are left out.
std::vector<std::string> read_bot_chat(std::istream& input) {
    std::vector<std::string> lines;
    for (std::string line; std::getline(input, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#' || line.size() > kMaxBattleChatBytes || contains_link(line)) continue;
        line = naval::guard::chat_display_text(line);
        if (!line.empty() && line[0] != '/') lines.push_back(line);
    }
    return lines;
}

// Who says the next of those lines: the team's next bot afloat after the last
// that spoke, or the other team's when it has none. -1: no bot is left.
int next_bot_speaker(const std::vector<BattleShip>& ships, int team, std::array<int, 2>& last) {
    const int count = static_cast<int>(ships.size());
    for (const int side : {team, 1 - team}) {
        for (int step = 1; step <= count; ++step) {
            const int index = (last[side] + step) % count;
            const BattleShip& ship = ships[index];
            if (ship.team == side && ship.bot && !ship.commanded && !ship.player_name.empty() && !ship.flooding.sunk && !ship.struck) {
                return last[side] = index;
            }
        }
    }
    return -1;
}

// The roster's "#nochat <name>" lines (battle_roster.py write_roster):
// captains on a minor's account, who neither send nor receive battle chat.
// Read at each chat line, so a late joiner's row counts at once.
std::vector<std::string> read_roster_no_chat(const std::string& path) {
    std::vector<std::string> names;
    std::ifstream input(path);
    const std::string directive = "#nochat ";
    for (std::string line; std::getline(input, line);) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.compare(0, directive.size(), directive) == 0 && line.size() > directive.size()) {
            names.push_back(line.substr(directive.size()));
        }
    }
    return names;
}

// Promod: the roster's "#item <id> <EFFECT> <factor>" lines, the ruleset's
// item values for this round (lobby/battle.cpp roster_text). A line out of
// range is ignored.
using ItemScales = std::map<int, std::map<std::string, float>>;

ItemScales read_roster_item_scales(std::istream& input) {
    ItemScales scales;
    for (std::string line; std::getline(input, line);) {
        std::istringstream fields(line);
        std::string directive, effect;
        int id = 0;
        float factor = 0.0f;
        if (fields >> directive && directive == "#item" && fields >> id >> effect >> factor && id > 0 &&
            !effect.empty() && std::isfinite(factor) && factor >= 0.0f && factor <= 3.0f) {
            scales[id][effect] = factor;
        }
    }
    return scales;
}

ItemScales read_roster_item_scales(const std::string& path) {
    std::ifstream input(path);
    return read_roster_item_scales(input);
}

// The roster's "#hold seconds team" line (battle_roster.py write_roster): a
// port assault. Until `seconds` of battle have passed, `team` (the defenders)
// having no ship afloat does not end the battle, so defenders can still join
// while the flag carrier holds on. False without one.
bool read_roster_hold(const std::string& path, float& seconds, int& team) {
    std::ifstream input(path);
    for (std::string line; std::getline(input, line);) {
        std::istringstream fields(line);
        std::string directive;
        if (fields >> directive && directive == "#hold" && fields >> seconds >> team && std::isfinite(seconds)
            && seconds > 0.0f && (team == 0 || team == 1)) {
            return true;
        }
    }
    return false;
}

// The roster's "#zone radius seconds carrier name" line: the flag carrier of
// a port assault must spend `seconds` afloat within `radius` metres of the
// defenders' starting point. Until then an empty defending side does not end
// the battle. False without one.
bool read_roster_zone(const std::string& path, float& radius, float& seconds, std::string& carrier) {
    std::ifstream input(path);
    for (std::string line; std::getline(input, line);) {
        std::istringstream fields(line);
        std::string directive;
        if (fields >> directive && directive == "#zone" && fields >> radius >> seconds && std::isfinite(radius)
            && radius > 0.0f && std::isfinite(seconds) && seconds > 0.0f) {
            std::getline(fields >> std::ws, carrier);
            return !carrier.empty();
        }
    }
    return false;
}

// Captain names compare case-insensitively and exactly (names_equal). Only a
// roster row may be the wildcard "*" (any one captain, for open-world local
// development), and never in Promod, where parse_roster refuses it too.
using naval::guard::names_equal;
bool roster_name_accepts(const std::string& roster_name, const std::string& joined_name, bool promod) {
    if (roster_name == "*") {
        return !promod;
    }
    return names_equal(roster_name, joined_name);
}

// Spawn layout: each team in line ahead, both lines heading +Z, the Right
// team `separation` metres to the Left team's starboard. Ships in a line are
// spaced by the longer neighbour's hull length plus one beam-length gap of
// the same, so any mix of hulls starts clear of each other. In roster order,
// or with captains_astern the bots first.
void place_teams(std::vector<BattleShip>& ships, float separation, bool captains_astern = false) {
    std::vector<BattleShip*> line;
    for (auto& ship : ships) line.push_back(&ship);
    if (captains_astern) {
        std::stable_partition(line.begin(), line.end(), [](const BattleShip* ship) { return ship->bot; });
    }
    for (std::uint8_t team = 0; team < 2; ++team) {
        float z = 0.0f;
        float previous_length = 0.0f;
        bool first = true;
        for (BattleShip* placed : line) {
            BattleShip& ship = *placed;
            if (ship.team != team) {
                continue;
            }
            const float length = std::max(ship.model.hull_length, 1.0f);
            if (!first) {
                z -= std::max(previous_length, length) * 2.0f;
            }
            first = false;
            previous_length = length;
            ship.motion = naval::ShipMotion{};
            ship.motion.x = team == 0 ? 0.0f : separation;
            ship.motion.z = z;
            ship.wave = naval::WavePitchingState{};
            ship.control = naval::ShipControl{};
            ship.yards = naval::YardState{};
            reset_cannon_reloads(ship);
        }
    }
}

// Random spawns: each round the server draws one
// layout for the first team and mirrors it for the second, so neither starts
// with the weather gauge or a better formation. The teams' centres sit
// across the wind from each other, the same distance upwind; the second
// team is the first reflected in the line between them that runs with the
// wind, so every ship has its twin at the same angle to the wind. Drawn
// within the host's limits (roster "#spawn"): the distance between the
// teams' centres (metres), the gap between ships in a formation (hull
// lengths of the longest hull) and how far the first team's heading may
// turn away from straight at the enemy (degrees). Formations: line ahead,
// line abreast, echelon, a compact block and a loose group.
struct SpawnLimits {
    float distance_min = 400.0f, distance_max = 800.0f;
    float gap_min = 2.0f, gap_max = 3.0f;
    float angle = 45.0f;
};

struct SpawnSpot {
    float x = 0.0f, z = 0.0f, heading = 0.0f;
};

enum class SpawnFormation { LineAhead, LineAbreast, Echelon, Block, Loose };

// Offsets (lateral to starboard, forward) of `count` ships `gap` metres apart.
std::vector<std::pair<float, float>> formation_offsets(SpawnFormation formation, std::size_t count, float gap,
                                                       std::mt19937& random) {
    std::vector<std::pair<float, float>> offsets;
    const float n = static_cast<float>(count);
    // More than ten ships sail in several lines of at most nine, side by side
    // (25 in one line would be over 3 km long), or in a wider block.
    const std::size_t lines = count > 10 ? (count + 8) / 9 : 1;
    const std::size_t per_line = std::max<std::size_t>(1, (count + lines - 1) / lines);
    const int columns = count > 10 ? static_cast<int>(std::ceil(std::sqrt(n))) : 2;
    for (std::size_t i = 0; i < count; ++i) {
        const float k = static_cast<float>(i % per_line) - (static_cast<float>(per_line) - 1.0f) / 2.0f;
        const float beside = (static_cast<float>(i / per_line) - (static_cast<float>(lines) - 1.0f) / 2.0f) * gap;
        switch (formation) {
            case SpawnFormation::LineAhead: offsets.push_back({beside, -k * gap}); break;
            case SpawnFormation::LineAbreast: offsets.push_back({k * gap, -beside}); break;
            case SpawnFormation::Echelon:
                offsets.push_back({k * gap * 0.7071f + beside * 0.7072f, -k * gap * 0.7071f + beside * 0.7072f});
                break;
            case SpawnFormation::Block: {
                const int row = static_cast<int>(i) / columns, column = static_cast<int>(i) % columns;
                const int rows = (static_cast<int>(count) + columns - 1) / columns;
                offsets.push_back({(column - (columns - 1) / 2.0f) * gap, -(row - (rows - 1) / 2.0f) * gap});
                break;
            }
            case SpawnFormation::Loose: break;
        }
    }
    if (formation == SpawnFormation::Loose) {
        // Scattered inside a circle, never closer than `gap`; a line ahead if
        // the draw keeps failing.
        // A big team is drawn tighter, or its last ships start over 1 km from the first.
        const float radius = gap * std::max(1.0f, std::sqrt(n)) * (count > 10 ? 0.9f : 1.2f);
        std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
        for (int attempt = 0; attempt < 2000 && offsets.size() < count; ++attempt) {
            const float x = unit(random) * radius, z = unit(random) * radius;
            if (x * x + z * z > radius * radius) continue;
            bool clear = true;
            for (const auto& [ox, oz] : offsets) clear = clear && std::hypot(x - ox, z - oz) >= gap;
            if (clear) offsets.push_back({x, z});
        }
        if (offsets.size() < count) return formation_offsets(SpawnFormation::LineAhead, count, gap, random);
    }
    if (formation == SpawnFormation::Loose || count > 10) {
        // The team's middle is its centre: a scatter, or lines of which the last is short.
        float mx = 0.0f, mz = 0.0f;
        for (const auto& [x, z] : offsets) {
            mx += x / n;
            mz += z / n;
        }
        for (auto& [x, z] : offsets) {
            x -= mx;
            z -= mz;
        }
    }
    return offsets;
}

// Where each team's ships start: `counts` ships per team, mirrored across
// the wind (wind_heading: where it blows towards), centred on (cx, cz).
std::array<std::vector<SpawnSpot>, 2> mirrored_spawns(std::array<std::size_t, 2> counts, float longest_hull,
                                                       float wind_heading, const SpawnLimits& limits,
                                                       std::mt19937& random, float cx = 0.0f, float cz = 0.0f) {
    const auto draw = [&](float low, float high) {
        return std::uniform_real_distribution<float>(std::min(low, high), std::max(low, high))(random);
    };
    const auto formation = static_cast<SpawnFormation>(std::uniform_int_distribution<int>(0, 4)(random));
    const float length = std::max(longest_hull, 10.0f);
    const float gap = std::max(draw(limits.gap_min, limits.gap_max), 1.5f) * length;
    const std::size_t most = std::max(counts[0], counts[1]);
    const auto offsets = formation_offsets(formation, most, gap, random);
    float distance = draw(limits.distance_min, limits.distance_max);
    constexpr float kRadians = 3.14159265358979f / 180.0f;
    const float across = wind_heading + 90.0f;  // from the first team's centre towards the second's
    const float heading = across + draw(-limits.angle, limits.angle);
    const float forward_x = std::sin(heading * kRadians), forward_z = std::cos(heading * kRadians);
    const float right_x = forward_z, right_z = -forward_x;
    // Reflection in the line through (cx, cz) running with the wind.
    const float wx = std::sin(wind_heading * kRadians), wz = std::cos(wind_heading * kRadians);
    const auto reflect = [&](float x, float z) {
        const float dx = x - cx, dz = z - cz;
        const float along = dx * wx + dz * wz;
        return std::make_pair(cx + 2.0f * along * wx - dx, cz + 2.0f * along * wz - dz);
    };
    std::array<std::vector<SpawnSpot>, 2> spots;
    // The drawn distance, opened out (50 m at a time) only if two enemies
    // would start closer than three hull lengths.
    for (int widen = 0; widen < 200; ++widen, distance += 50.0f) {
        const float ax = cx - std::sin(across * kRadians) * distance / 2.0f;
        const float az = cz - std::cos(across * kRadians) * distance / 2.0f;
        spots = {};
        for (std::size_t i = 0; i < most; ++i) {
            SpawnSpot first;
            first.x = ax + right_x * offsets[i].first + forward_x * offsets[i].second;
            first.z = az + right_z * offsets[i].first + forward_z * offsets[i].second;
            first.heading = wrap180(heading);
            SpawnSpot second;
            std::tie(second.x, second.z) = reflect(first.x, first.z);
            second.heading = wrap180(2.0f * wind_heading - heading);
            if (i < counts[0]) spots[0].push_back(first);
            if (i < counts[1]) spots[1].push_back(second);
        }
        float closest = std::numeric_limits<float>::max();
        for (const auto& a : spots[0]) {
            for (const auto& b : spots[1]) closest = std::min(closest, std::hypot(a.x - b.x, a.z - b.z));
        }
        if (closest >= 3.0f * length) break;
    }
    return spots;
}

// "#spawn DISTANCE_MIN DISTANCE_MAX GAP_MIN GAP_MAX ANGLE" (the lobby's
// [server] spawn_* keys); false when the roster has no such line.
bool read_roster_spawn(const std::string& path, SpawnLimits& limits) {
    std::ifstream input(path);
    for (std::string line; std::getline(input, line);) {
        std::istringstream fields(line);
        std::string directive;
        SpawnLimits read;
        if (fields >> directive && directive == "#spawn" &&
            fields >> read.distance_min >> read.distance_max >> read.gap_min >> read.gap_max >> read.angle) {
            read.distance_min = std::clamp(read.distance_min, 100.0f, 5000.0f);
            read.distance_max = std::clamp(read.distance_max, read.distance_min, 5000.0f);
            read.gap_min = std::clamp(read.gap_min, 1.5f, 10.0f);
            read.gap_max = std::clamp(read.gap_max, read.gap_min, 10.0f);
            read.angle = std::clamp(read.angle, 0.0f, 90.0f);
            limits = read;
            return true;
        }
    }
    return false;
}

// A terrain battle starts where every hull is clear of land and its
// feelers: the layout moves out from the battle centre in rings until it fits.
void place_on_water(std::vector<BattleShip>& ships, const naval::BattleTerrain& terrain) {
    if (!terrain.active || ships.empty()) {
        return;
    }
    const auto clear_at = [&](float dx, float dz) {
        for (const BattleShip& ship : ships) {
            const double x = ship.motion.x + dx;
            const double z = ship.motion.z + dz;
            if (naval::hull_blocked(terrain, x, z)
                || naval::feelers_touch(terrain, x, z, ship.motion.heading_deg, ship.model.hull_length,
                                        ship.model.hull_height)) {
                return false;
            }
        }
        return true;
    };
    constexpr float kRingStep = 200.0f;
    constexpr float kMaxShift = 20000.0f;
    constexpr int kDirections = 16;
    for (float radius = 0.0f; radius <= kMaxShift; radius += kRingStep) {
        for (int direction = 0; direction < (radius == 0.0f ? 1 : kDirections); ++direction) {
            const float angle = direction * 6.2831853f / kDirections;
            const float dx = radius * std::sin(angle);
            const float dz = radius * std::cos(angle);
            if (!clear_at(dx, dz)) continue;
            for (BattleShip& ship : ships) {
                ship.motion.x += dx;
                ship.motion.z += dz;
            }
            if (radius > 0.0f) {
                LogLine() << "Terrain: battle layout moved " << radius << " units off land\n";
            }
            return;
        }
    }
    std::cerr << "Terrain: no open water for the battle layout within " << kMaxShift << " units\n";
}

// A ShipTemplate stores physical batteries as regular broadside decks, then
// bow, stern and mortar decks.  The roster already converted those physical
// slots to these canonical group names.  A regular battery must replace both
// side modules; prefab locator positions remain attached to their slots.
bool apply_fitted_cannons(const std::string& database, BattleShip& ship,
                          const RosterEntry& entry, std::string& error) {
    const auto group_slots = [](const std::string& group) -> std::vector<std::string> {
        if (group == "DECK_1") return {"DECK_1_LEFT", "DECK_1_RIGHT"};
        if (group == "DECK_2") return {"DECK_2_LEFT", "DECK_2_RIGHT"};
        if (group == "DECK_3") return {"DECK_3_LEFT", "DECK_3_RIGHT"};
        if (group == "DECK_4") return {"DECK_4_LEFT", "DECK_4_RIGHT"};
        return {group};
    };
    for (const auto& [group, template_name] : entry.cannons) {
        bool changed = false;
        for (const std::string& slot_name : group_slots(group)) {
            naval::ModuleSlot* slot = naval::find_module(ship.loadout, slot_name);
            if (slot == nullptr) continue;
            changed = true;
            if (template_name.empty()) {
                // Empty inventory deck: retain a valid module shape for the
                // client but make bContainsActualCannons false for battle.
                slot->current_hp = 0.0f;
            } else if (!naval::replace_module_template(database, *slot, template_name, error)) {
                error = group + " fitted cannon " + template_name + ": " + error;
                return false;
            }
        }
        if (!changed) {
            error = entry.preset + " has no battle slots for fitted " + group;
            return false;
        }
    }
    return true;
}

// Builds the roster's rows from `first` on and appends them to `ships`.
// Scene ids follow roster order from kFirstShipSceneId.
bool build_roster_rows(const Config& config, const naval::CombatTables& tables,
                       const naval::AttributeMap& globals, const std::vector<RosterEntry>& roster,
                       std::size_t first, std::vector<BattleShip>& ships, std::string& error,
                       std::int32_t npc_rank, const ItemScales* roster_scales) {
    // The round's item values (Promod rulesets), read with the roster
    // (roster_scales: already read from it).
    const ItemScales scales = roster_scales != nullptr ? *roster_scales
        : config.roster.empty() ? ItemScales{} : read_roster_item_scales(config.roster);
    for (std::size_t index = first; index < roster.size(); ++index) {
        const RosterEntry& entry = roster[index];
        BattleShip ship;
        if (!load_battle_ship(config.database, config.ship_data, entry.preset, ship, error,
                              config.combat_data)) {
            error = entry.preset + ": " + error;
            return false;
        }
        if (!entry.cannons.empty() && !apply_fitted_cannons(config.database, ship, entry, error)) {
            return false;
        }
        apply_nostalgia_navigation(config, entry.preset, ship);
        apply_promod_heel_limits(config, entry.preset, ship);
        if (config.nostalgia_sailing) {
            ship.loadout.motion.sail_rising_speed *= config.nostalgia_sail_rate_scale;
            ship.loadout.motion.sail_decreasing_speed *= config.nostalgia_sail_rate_scale;
        }
        if (naval::ModuleSlot* crew = naval::find_module(ship.loadout, "CREW")) {
            crew->current_hp = entry.crew >= 0 ? std::min(static_cast<float>(entry.crew), crew->base_hp)
                                               : crew->base_hp;
        }
        // Frame/planking/refits, upgrades, books and officer perks: their
        // modifiers join the external layer, as the open world mounted them
        // before a vanilla battle. A missing catalog or an unknown id leaves
        // the ship as it is.
        if (!entry.modules.empty()) {
            static std::map<int, naval::ItemModule> catalog;
            static bool loaded = false;
            if (!loaded) {
                std::string catalog_error;
                if (!naval::load_item_catalog(config.item_catalog, catalog, catalog_error)) {
                    std::cerr << "Item modules ignored: " << catalog_error << "\n";
                }
                loaded = true;
            }
            for (int id : entry.modules) {
                const auto found = catalog.find(id);
                if (found == catalog.end()) {
                    std::cerr << "Item module " << id << " of " << entry.name << " is not in the catalog\n";
                    continue;
                }
                const auto scaled = scales.find(id);
                naval::apply_external_module(ship.modifiers, scaled == scales.end()
                                                                 ? found->second
                                                                 : naval::scaled_module(found->second, scaled->second));
            }
        }
        naval::materialize_external_base_hp(ship.loadout, ship.modifiers);
        // load_battle_ship initializes rigging for a bare preset.  Base-HP
        // upgrades have now been materialised, so rebuild that cached state
        // before it is sent or used in damage calculations.
        init_rigging(ship);
        const char* kits[] = {"REPAIR_ARMOR", "REPAIR_SAIL", "REPAIR_CREW"};
        for (int kit = 0; kit < 3; ++kit) {
            naval::ModuleSlot* module = naval::find_module(ship.loadout, kits[kit]);
            if (module != nullptr && entry.repairs[kit] >= 0) {
                module->current_hp = static_cast<float>(entry.repairs[kit]);
            } else if (module != nullptr && config.repair_uses > 0) {
                module->current_hp = static_cast<float>(
                    config.repair_uses * naval::repair_requirements(ship.loadout, ship.modifiers, kits[kit]));
            }
        }
        apply_gunnery_trims(ship.loadout, config.cannon_flight_scale, config.cannon_dispersion_scale);
        prepare_ship(ship, tables, globals);
        ship.flood_params.flow_scale = config.flooding_scale;
        ship.scene_id = kFirstShipSceneId + static_cast<std::int32_t>(index);
        ship.player_name = entry.name == "*" ? std::string() : entry.name;
        ship.loadout.skin_id = entry.skin;
        ship.flag_id = entry.flag;
        if (entry.ammo[0] >= 0) {
            ship.limited_hold = true;
            ship.hold = entry.ammo;
        }
        ship.team = entry.team;
        ship.nation = entry.nation;
        ship.bot = entry.bot;
        ship.autonomous = entry.autonomous;
        ship.rank = config.promod && entry.cosmetic_rank >= 0 ? entry.cosmetic_rank
            : entry.bot && entry.autonomous ? npc_rank : 0;
        ship.fleet_owner = entry.fleet_owner;
        ship.ship_item_id = entry.ship_item_id;
        ship.wreck_holds = entry.wreck_holds;
        ships.push_back(std::move(ship));
    }
    return true;
}

// A new battle's opening layout: both lines (place_teams), moved off land,
// and the guns of the ships from `first_loading` on still loading.
void place_new_battle(std::vector<BattleShip>& ships, const Config& config, const naval::BattleTerrain* terrain,
                      std::size_t first_loading = 0) {
    place_teams(ships, config.spawn_separation, config.captains_astern);
    if (terrain != nullptr) {
        place_on_water(ships, *terrain);
    }
    // Loading is a real opening state, not just a HUD animation.  Vanilla's
    // Prepared perk is the sole exception (BaseShipController switches modes
    // immediately for PERK_START_ALL_GUNS_LOADED).
    for (std::size_t index = first_loading; index < ships.size(); ++index) {
        BattleShip& ship = ships[index];
        if (naval::ship_attribute_or(ship.loadout, ship.modifiers,
                                     "PERK_START_ALL_GUNS_LOADED", 0.0f) > 0.001f) {
            continue;
        }
        for (std::size_t deck = 0; deck < ship.model.decks.size(); ++deck) {
            if (armed_deck_module(ship, ship.model.decks[deck]) == nullptr) continue;
            const float reload = deck_cannon_profile(ship, deck).reload_seconds;
            for (float& until : ship.reload_until[deck]) until = reload;
        }
    }
}

bool build_battle_ships(const Config& config, const naval::CombatTables& tables,
                        const naval::AttributeMap& globals, const std::vector<RosterEntry>& roster,
                        std::vector<BattleShip>& ships, std::string& error,
                        const naval::BattleTerrain* terrain = nullptr, std::int32_t npc_rank = 0,
                        const ItemScales* roster_scales = nullptr) {
    ships.clear();
    if (!build_roster_rows(config, tables, globals, roster, 0, ships, error, npc_rank, roster_scales)) {
        return false;
    }
    place_new_battle(ships, config, terrain);
    return true;
}

// A late join's layout before its new rows are built: where the rows
// already fighting stood when the whole roster was placed. place_new_battle
// reads only a row's team, whether a bot sails it (captains astern) and its
// hull's length and height, so a stand-in with those takes each fighting
// ship's place: the new rows land where building and placing the whole
// roster again put them, without loading every hull of the battle again.
std::vector<BattleShip> late_join_layout(const std::vector<RosterEntry>& roster,
                                         const std::vector<BattleShip>& fighting) {
    std::vector<BattleShip> layout(fighting.size());
    for (std::size_t index = 0; index < fighting.size(); ++index) {
        layout[index].team = roster[index].team;
        layout[index].bot = roster[index].bot;
        layout[index].model.hull_length = fighting[index].model.hull_length;
        layout[index].model.hull_height = fighting[index].model.hull_height;
    }
    return layout;
}

// The share of one FIRE's shells that strike `enemy`'s hull (a box of its
// length, beam and freeboard), each bullet planned, launched and flown as
// the server does, with both ships on their present courses (the enemy on
// its turn).
float fire_hit_fraction(BattleShip shooter, const BattleShip& enemy, const std::vector<unsigned char>& fire,
                        std::mt19937& random) {
    const naval::ShipMotion start = shooter.motion;
    const auto fired = select_fired_cannons(shooter, fire, 0.0f);
    std::uint16_t mask = 0;
    const auto bullets = plan_fired_bullets(shooter, fire, fired, 0.0f, random, mask);
    const float length = std::max(enemy.model.hull_length, 1.0f);
    const float beam = enemy.model.ship_size_x > 0.0f ? enemy.model.ship_size_x : length * 0.25f;
    const float height = freeboard(enemy);
    int hits = 0;
    for (const PlannedBullet& plan : bullets) {
        const PredictedPose at = predict_pose(start, plan.launch_time, false);
        shooter.motion = start;
        shooter.motion.x = at.x;
        shooter.motion.z = at.z;
        BattleProjectile shell;
        if (!make_launched_shell(shooter, plan, shell)) continue;
        while (shell.age < 20.0f && shell.position.y > -1.0f) {
            advance_shell(shell, 0.05f);
            const PredictedPose target = predict_pose(enemy.motion, plan.launch_time + shell.age, true);
            const Vec3 local = rotate_y(Vec3{shell.position.x - target.x, 0.0f, shell.position.z - target.z},
                                        -target.heading);
            if (std::fabs(local.x) <= beam * 0.5f && std::fabs(local.z) <= length * 0.5f &&
                shell.position.y <= height) {
                ++hits;
                break;
            }
            if (shell.position.y < 0.0f) break;
        }
    }
    return bullets.empty() ? 0.0f : static_cast<float>(hits) / static_cast<float>(bullets.size());
}

// The bot's FIRE: the lead by the enemy's speed over range /
// muzzle speed, the zone at that point, rolling from the bow (for the
// self-test's before/after comparison).
std::vector<unsigned char> previous_bot_fire(const BattleShip& bot, const BattleShip& enemy, unsigned char side) {
    float shot_speed = 300.0f;
    for (std::size_t deck = 0; deck < bot.model.decks.size(); ++deck) {
        const CannonProfile profile = deck_cannon_profile(bot, deck);
        if (profile.speed > 1.0f) {
            shot_speed = profile.speed;
            break;
        }
    }
    const float nearest = std::hypot(enemy.motion.x - bot.motion.x, enemy.motion.z - bot.motion.z);
    const float flight = nearest / std::max(shot_speed, 50.0f);
    const Vec3 velocity = side_direction(enemy.motion.heading_deg, 0, 0.0f) * enemy.motion.speed_mps;
    const float aim_x = enemy.motion.x + velocity.x * flight;
    const float aim_z = enemy.motion.z + velocity.z * flight;
    const float relative = wrap180(bearing_to(bot.motion.x, bot.motion.z, aim_x, aim_z) - bot.motion.heading_deg);
    const float off_beam = side == 1 ? 90.0f - relative : -(90.0f + relative);
    return make_bot_fire_context(bot, side, 0.0f, std::hypot(aim_x - bot.motion.x, aim_z - bot.motion.z), off_beam);
}

int run_self_test(const Config& config) {
    bool passed = true;
    auto require = [&](bool condition, const char* description) {
        if (!condition) {
            std::cerr << "Self-test failed: " << description << "\n";
            passed = false;
        }
    };
    {
        // Promod ruleset item values: a named effect wins over "*", others are kept.
        naval::ItemModule module;
        module.modifiers = {{"NONE", "SHIP_MAX_SPEED", 1.0f, 4.0f}, {"NONE", "SHIP_TURNING_SPEED", 2.0f, 0.0f},
                            {"DECK_1", "CANNON_RELOAD_TIME", 0.0f, -6.0f}};
        const naval::ItemModule scaled = naval::scaled_module(module, {{"SHIP_MAX_SPEED", 1.5f}, {"*", 0.5f}});
        require(scaled.modifiers[0].absolute == 1.5f && scaled.modifiers[0].percentage == 6.0f &&
                    scaled.modifiers[1].absolute == 1.0f && scaled.modifiers[2].percentage == -3.0f,
                "item values scale the named effect, then every other one by *");
        const naval::ItemModule kept = naval::scaled_module(module, {{"SHIP_MAX_SPEED", 0.0f}});
        require(kept.modifiers[0].absolute == 0.0f && kept.modifiers[0].percentage == 0.0f &&
                    kept.modifiers[1].absolute == 2.0f && kept.modifiers[2].percentage == -6.0f,
                "an item value of 0 removes that effect and leaves the others");
        const std::string path = "promod-item-scales-self-test.roster";
        {
            std::ofstream roster(path);
            roster << "#battle abc\n#item 1100 SHIP_MAX_SPEED 1.5\n#item 1100 * 0.5\n#item 1200 * 4\n#item 0 * 1\n"
                      "#item 1300 * nan\nplayer\t0\t2\tBasicCutter\tA\n";
        }
        const auto scales = read_roster_item_scales(path);
        std::remove(path.c_str());
        require(scales.size() == 1 && scales.at(1100).size() == 2 && scales.at(1100).at("SHIP_MAX_SPEED") == 1.5f &&
                    scales.at(1100).at("*") == 0.5f,
                "the roster's #item lines are read; out of range ones are ignored");
    }
    {
        naval::PromodClock clock;
        clock.reset(900.0f);
        require(clock.remaining(0) == 900 && clock.remaining(900) == 0,
                "Promod starts at fifteen minutes and expires without a sinking");
        require(clock.sink(0, 360) == 180 && clock.remaining(360) == 720,
                "Promod first sinking adds half the interval from round start");
        require(clock.sink(1, 370) == 5 && clock.remaining(370) == 715,
                "Promod subsequent sinking resets the measured interval");
        require(clock.sink(1, 380) == 0 && clock.deadline == 1085 && clock.last_sink == 370,
                "Promod duplicate hull loss cannot extend or reset the interval");
        require(clock.sink(2, 370) == 0 && clock.sunk_slots.size() == 3 && clock.deadline == 1085,
                "Promod simultaneous losses share one extension");
        require(clock.sink(3, 360) == 0 && clock.sunk_slots.size() == 3,
                "Promod stale sinking cannot move the interval backwards");
        require(clock.sink(3, 1085) == 0 && clock.sink(4, 1100) == 0 && clock.remaining(1100) == 0,
                "Promod sinking at or after expiry cannot revive the round");
        clock.reset(900);
        require(clock.sunk_slots.empty() && clock.last_sink == 0 && clock.last_extension == 0 &&
                    clock.sink(0, 10) == 5 && clock.remaining(10) == 895,
                "Promod rotation clears hull losses and extension history");
        const int none[2] = {0, 0}, one_sided[2] = {1, 3}, even[2] = {2, 2};
        const float dealt[2] = {9000.0f, 4000.0f}, tied[2] = {5000.0f, 5000.0f};
        require(naval::promod_expiry_winner(none, dealt) == -1,
                "Promod expiry without a hull lost is a draw, whatever the damage");
        require(naval::promod_expiry_winner(one_sided, tied) == 0,
                "Promod expiry goes to the side that lost fewer hulls");
        require(naval::promod_expiry_winner(even, dealt) == 0 && naval::promod_expiry_winner(even, tied) == -1,
                "Promod expiry with equal losses goes to the side that dealt more hull damage");
        const float shown_tie[2] = {5000.3f, 4999.6f}, shown_apart[2] = {5000.6f, 5000.4f};
        require(naval::promod_expiry_winner(even, shown_tie) == -1 && naval::promod_expiry_winner(even, shown_apart) == 0,
                "Promod expiry compares damage in whole points, as the scoreboard shows it");
        require(naval::promod_shown_damage(1234.56f) == 1234.6f, "Promod damage counts to a tenth, as the scoreboard");

    }
    {
        naval::PromodEngagement engage;
        engage.limit = 180.0f;
        engage.grace = 300.0f;
        engage.reset(2);
        require(engage.seconds_left(0, 0) == 300 && engage.penalty(0, 299) == 0,
                "Promod engagement waits out the opening grace");
        engage.engaged(0, 100);
        require(engage.deadline(0) == 300, "Promod engagement inside the grace keeps the grace deadline");
        engage.engaged(0, 250);
        require(engage.deadline(0) == 430 && engage.deadline(1) == 300,
                "Promod engagement restarts only the hulls that traded fire");
        require(engage.warning(0, 370) == 60 && engage.warning(0, 371) == -1 && engage.warning(0, 425) == 10,
                "Promod engagement warns once per threshold and skips passed ones");
        require(engage.penalty(0, 429) == 0 && engage.penalty(0, 430) == 0.02f && engage.penalty(0, 435) == 0 &&
                    engage.penalty(0, 440) == 0.02f,
                "Promod idle penalty removes 2 % structure every ten seconds once the countdown ends");
        require(engage.warning(0, 441) == 0 && engage.warning(0, 450) == -1,
                "Promod engagement announces the penalty once");
        engage.engaged(0, 445);
        require(engage.penalty(0, 446) == 0 && engage.seconds_left(0, 445) == 180 && engage.warning(0, 565) == 60,
                "Promod engagement after the penalty stops it and rearms the warnings");
        engage.limit = 0.0f;
        require(engage.penalty(1, 10000) == 0 && engage.warning(1, 10000) == -1,
                "Promod engagement off by default");
    }
    {
        const auto held = naval::wind::sample_at(80.0);
        const auto still = naval::wind::sample_at(120.0);
        const auto fluttered = naval::wind::sample_at(160.0);
        const auto before_shift = naval::wind::sample_at(1000.0);
        const auto after_shift = naval::wind::sample_at(1400.0);
        const double veer = std::fabs(std::remainder(after_shift.degrees - before_shift.degrees, 360.0));
        require(std::fabs(held.degrees - still.degrees) < 1.0e-6
                    && std::fabs(std::remainder(fluttered.degrees - held.degrees, 360.0) - 14.0) < 1.0e-4
                    && veer >= 95.0 - 0.05 && veer <= 180.0 + 0.05
                    && naval::wind::open_world_byte(90.0) == 64,
                "wind schedule holds, flutters by 14 deg, then veers 95 to 180");
        if (!passed) {
            return 1;
        }
    }

    // Spawn data comes from the local game Database (never committed).
    naval::ShipLoadout loadout;
    std::string load_error;
    if (!naval::load_ship_loadout(config.database, "BasicCutter", loadout, load_error)) {
        std::cerr << "Self-test needs the game Database: " << load_error << "\n";
        return 1;
    }
    require(loadout.ship_template == "BasicCutter" && loadout.visual_name == "Cutter" &&
                loadout.modules.size() == 29,
            "BasicCutter preset: template, Cutter visual, 29 populated slots");
    auto find_module = [](const naval::ShipLoadout& ship, const std::string& slot) {
        for (const auto& module : ship.modules) {
            if (module.slot_name == slot) {
                return module;
            }
        }
        naval::ModuleSlot missing{};
        missing.slot_id = -1;
        missing.slot_name = slot;
        return missing;
    };
    const auto cutter_crew = find_module(loadout, "CREW");
    const auto cutter_front = find_module(loadout, "ARMOR_FRONT");
    const auto cutter_guns = find_module(loadout, "DECK_1_LEFT");
    require(cutter_crew.slot_id == 52 && cutter_crew.current_hp == 40.0f &&
                cutter_front.current_hp == cutter_front.base_hp &&
                cutter_front.base_hp == 346.0f && cutter_guns.current_hp == 7.0f,
            "BasicCutter: SlotId numbering, crew 40, repaired armour, 7 guns");
    const auto loaded_cutter = loadout.motion;
    const auto reference_cutter = naval::basic_cutter_stats();
    require(std::fabs(loaded_cutter.max_speed_mps - reference_cutter.max_speed_mps) < 1e-4f &&
                loaded_cutter.turning_speed_deg == reference_cutter.turning_speed_deg &&
                loaded_cutter.rudder_time == reference_cutter.rudder_time &&
                loaded_cutter.sail_acceleration_curve.size() == 3,
            "BasicCutter motion stats from module sums");

    naval::ShipLoadout de_ruyter;
    require(naval::load_ship_loadout(config.database, "De_Ruyter", de_ruyter, load_error) &&
                de_ruyter.visual_name == "De_Ruyter" &&
                naval::universal_prefab_path(de_ruyter) ==
                    "Assets/Resources/Common/Prefabs/Ships/UniversalDe_Ruyter.prefab" &&
                find_module(de_ruyter, "RUDDER").current_hp == 209.0f &&
                find_module(de_ruyter, "DECK_3_LEFT").current_hp == 14.0f &&
                std::fabs(de_ruyter.motion.max_speed_mps - 13.02f * 0.62f) < 1e-3f &&
                de_ruyter.motion.turning_speed_deg == 3.63f,
            "De_Ruyter preset: prefab, repaired rudder, 14 guns, 13.02 kn, 3.63 deg/s");

    // Hulls come from the extracted ship catalog (never committed).
    BattleShip fixture_player;
    BattleShip fixture_target;
    if (!load_battle_ship(config.database, config.ship_data, "BasicCutter", fixture_player,
                          load_error) ||
        !load_battle_ship(config.database, config.ship_data, "De_Ruyter", fixture_target,
                          load_error, config.combat_data)) {
        std::cerr << "Self-test needs the extracted ship catalog: " << load_error << "\n";
        return 1;
    }
    fixture_player.scene_id = kLocalShipSceneId;
    fixture_player.player_name = "fixture-captain";
    fixture_player.team = 0;  // TeamType.Left
    {
        BattleShip wreck = fixture_target;
        wreck.scene_id = kTargetShipSceneId;
        wreck.flooding.sunk = true;
        wreck.motion.x = fixture_player.motion.x + 10.0f;
        wreck.motion.z = fixture_player.motion.z;
        const auto granted = make_can_assign_crew_context(1, false);
        const auto locked = make_can_assign_crew_context(2, false, wreck.scene_id);
        require(is_inspectable_wreck(wreck) && may_inspect_wreck(fixture_player, wreck) &&
                    !may_inspect_wreck(wreck, fixture_player) && granted.size() == 3 &&
                    granted[0] == 1 && locked[0] == 2 && locked[2] == wreck.scene_id,
                "only an afloat captain in range may inspect a sunk wreck, with stock lock responses");
        BattleShip far_wreck = wreck;
        far_wreck.motion.x = fixture_player.motion.x + 2000.0f;
        const float depth = wreck_hold_depth(far_wreck);
        far_wreck.motion.y = -depth;
        const bool held = wreck_above_inspect_line(far_wreck);
        far_wreck.motion.y = -1.3f * depth;
        require(!may_inspect_wreck(fixture_player, far_wreck) &&
                    may_inspect_wreck(fixture_player, far_wreck, true) && depth > 0.0f && held &&
                    !wreck_above_inspect_line(far_wreck),
                "after the battle a wreck held at its hold depth is inspectable from any range");
    }
    require(std::fabs(fixture_target.model.hull_length - 66.7686f) < 1e-3f &&
                std::fabs(fixture_target.model.ship_size_x - 14.3f) < 1e-3f &&
                std::fabs(fixture_target.model.ship_size_y - 66.7f) < 1e-3f &&
                fixture_target.loadout.wave.ship_size_z == fixture_target.model.ship_size_y &&
                std::fabs(fixture_player.loadout.wave.ship_size_x - 7.7f) < 1e-3f &&
                std::fabs(fixture_target.model.size_z - 133.6429f) < 1e-3f,
            "battle hull sizes come from the Client prefab, not the 2x open-world ShipSize");
    require(fixture_target.model.masts.size() == 6 &&
                fixture_target.model.masts[2].type == 0 &&
                fixture_target.model.masts[2].control == 1 &&
                fixture_target.model.masts[2].max_angle == 50 &&
                fixture_target.model.masts[5].type == 1 &&
                !fixture_target.model.masts[2].wind_curve.empty() &&
                fixture_target.model.meshes.size() == 6 &&
                fixture_target.model.boxes.size() >= 30,
            "De_Ruyter masts (2 jibs, fore/aft yards, spanker) and colliders load");
    {
        // What bots keep clear of (ship_reach): the hull, and the bowsprit
        // past it, read from the spars' colliders.
        const BattleShip::Reach& reach = ship_reach(fixture_target);
        LogLine() << "De_Ruyter takes up " << reach.bow << " m ahead of its middle, " << reach.stern << " m astern, "
                  << reach.beam << " m a side\n";
        require(reach.bow > reach.stern * 0.8f && reach.bow < fixture_target.model.hull_length &&
                    reach.stern > 0.3f * fixture_target.model.hull_length && reach.beam > 3.0f && reach.beam < 15.0f,
                "a ship's reach on the water comes from its hull and spars");
    }
    {
        // Gunnery trims: the server's dispersion scales and the client gets
        // one slot modifier per gun deck and attribute.
        naval::ShipLoadout trimmed = fixture_target.loadout;
        const auto plain_size = make_ship_context(trimmed).size();
        const naval::ModuleSlot& deck = find_module(trimmed, "DECK_1_RIGHT");
        const float per100 = deck.cannon_dispersion_per100m;
        const float flight = deck.cannon_forward_fly_time;
        apply_gunnery_trims(trimmed, 1.5f, 0.8f);
        int gun_decks = 0;
        for (const auto& module : trimmed.modules) {
            gun_decks += module.slot_name.rfind("DECK_", 0) == 0 && module.cannon_firepower > 0.0f ? 1 : 0;
        }
        require(gun_decks > 0 && trimmed.slot_modifiers.size() == static_cast<std::size_t>(gun_decks) * 3 &&
                    std::fabs(find_module(trimmed, "DECK_1_RIGHT").cannon_dispersion_per100m - per100 * 0.8f) <
                        1e-4f &&
                    std::fabs(find_module(trimmed, "DECK_1_RIGHT").cannon_forward_fly_time - flight * 1.5f) < 1e-4f &&
                    make_ship_context(trimmed).size() == plain_size + trimmed.slot_modifiers.size() * 25,
                "gunnery trims scale the server's flight and dispersion and ride in the ShipInstance slot modifiers");
    }
    const auto catalog = naval::spawnable_presets(config.database, config.ship_data);
    require(catalog.size() >= 70 &&
                std::find(catalog.begin(), catalog.end(), "De_Ruyter") != catalog.end() &&
                std::find(catalog.begin(), catalog.end(), "Fort_A") == catalog.end(),
            "every preset with a sized, armed catalog hull is spawnable; forts are not");
    require(fixture_player.model.decks.size() == 2 &&
                fixture_player.model.decks[0].side == 2 &&
                fixture_player.model.decks[0].slot_name == "DECK_1_LEFT" &&
                fixture_player.model.decks[1].side == 1 &&
                fixture_player.model.decks[1].cannons.size() == 6 &&
                fixture_player.model.decks[1].cannons[0].side_index == 0 &&
                fixture_player.model.decks[1].cannons[0].x > 3.0f,
            "Cutter prefab deck layout: left deck 0, right deck 1, six guns each");
    fixture_target.scene_id = kTargetShipSceneId;
    fixture_target.player_name = "Fixture Bot";
    fixture_target.team = 1;  // TeamType.Right
    fixture_target.bot = true;
    fixture_target.motion.x = 400.0f;
    std::vector<BattleShip> fixture_ships{fixture_player, fixture_target};

    const auto context = make_ship_context(loadout);
    require(!context.empty() && context[0] == 1,
            "ship context must begin with full ShipInstance mode");
    const auto ready_weapons = make_weapons_context(fixture_player, 0.0f);
    require(read_i32(ready_weapons.data()) == 2 &&
                ready_weapons.size() == 2 * (23 + 2 * 32) + 4 &&
                ready_weapons[4] == 9 && ready_weapons[5] == 0 &&
                ready_weapons[6] == 0 && read_u32(ready_weapons, 11) == 0xffffffffU &&
                read_u32(ready_weapons, 15) == 0 &&
                read_i32(ready_weapons.data() + 19) == 32 &&
                std::all_of(ready_weapons.begin() + 23, ready_weapons.begin() + 55,
                            [](unsigned char byte) { return byte == 0; }) &&
                read_i32(ready_weapons.data() + 55) == 32 &&
                std::all_of(ready_weapons.begin() + 59, ready_weapons.begin() + 91,
                            [](unsigned char byte) { return byte == 3; }) &&
                ready_weapons[91] == 13,
            "ready SyncWeaponsContentCombined uses full cannon capacity");
    BattleShip reloading_player = fixture_player;
    reloading_player.reload_until[0][1] = 10.5f;  // DECK_1_LEFT gun 1
    const auto reloading_weapons = make_weapons_context(reloading_player, 2.0f);
    require(reloading_weapons.size() == ready_weapons.size() &&
                read_u32(reloading_weapons, 15) == 0x2U &&
                reloading_weapons[23] == 0 && reloading_weapons[24] == 9 &&
                reloading_weapons[59] == 3 && reloading_weapons[60] == 2 &&
                reloading_weapons[91] == 13 && read_u32(reloading_weapons, 102) == 0,
            "weapon state approves and counts down only the reloading cannon");

    const CannonProfile cutter_profile = cannon_profile_for_side(fixture_player, 1);
    require(cutter_profile.speed > 1.0f && cutter_profile.forward_fly_time > 0.0f &&
                cutter_profile.forward_speed_boost > 1.0f &&
                cutter_profile.gravity_multiplier > 0.0f && cutter_profile.basic_damage > 0.0f,
            "cannon profile is sourced from the selected deck module");
    BattleProjectile fixture_projectile;
    fixture_projectile.unique_shot_id = 42;
    fixture_projectile.unique_bullet_id = 43;
    fixture_projectile.deck_index = 1;
    fixture_projectile.cannon_index = 0;
    fixture_projectile.bullet_id = 0;
    fixture_projectile.position = {19.0f, 6.0f, 0.0f};
    fixture_projectile.speed = calculate_ballistic_velocity(
        {1.0f, 0.0f, 0.0f}, 400.0f, 6.0f, 6.0f, cutter_profile);
    fixture_projectile.forward_fly_time = cutter_profile.forward_fly_time;
    fixture_projectile.forward_speed_boost = cutter_profile.forward_speed_boost;
    fixture_projectile.gravity_multiplier = cutter_profile.gravity_multiplier;
    fixture_projectile.damage = cutter_profile.basic_damage;
    fixture_projectile.cannon_name = cutter_profile.cannon_name;
    const auto fire_bullet = make_fire_bullet_context(fixture_projectile, 12.5f);
    fixture_projectile.play_separate_audio = true;
    const auto separate_bullet = make_fire_bullet_context(fixture_projectile, 12.5f);
    require(fire_bullet.size() == 53 && separate_bullet.size() == 53 &&
                read_u32(fire_bullet, 0) == 0x41480000U &&
                fire_bullet[4] == 1 && fire_bullet[5] == 0 &&
                read_u32(fire_bullet, 6) == 0x41980000U &&
                read_i32(fire_bullet.data() + 43) == 42 &&
                read_i32(fire_bullet.data() + 47) == 43 &&
                fire_bullet.back() == 0 && separate_bullet.back() == 1,
            "FIRE_BULLET uses the client 53-byte ShipFireBulletMessage layout");
    {
        std::vector<PlannedBullet> one(1);
        one[0].deck = 2;
        const auto one_mask = assign_separate_audio(one, 4);
        std::vector<PlannedBullet> broadside(15);
        for (auto& bullet : broadside) bullet.deck = 1;
        const auto broad_mask = assign_separate_audio(broadside, 3);
        int broad_flags = 0;
        for (const auto& bullet : broadside) broad_flags += bullet.play_separate_audio ? 1 : 0;
        std::vector<PlannedBullet> split(10);
        for (int index = 0; index < 4; ++index) split[static_cast<std::size_t>(index)].deck = 0;
        for (int index = 4; index < 10; ++index) split[static_cast<std::size_t>(index)].deck = 1;
        const auto split_mask = assign_separate_audio(split, 2);
        int small_flags = 0;
        int large_flags = 0;
        for (const auto& bullet : split) {
            if (!bullet.play_separate_audio) continue;
            if (bullet.deck == 0) ++small_flags;
            else ++large_flags;
        }
        require(one_mask == (1u << 2) && one[0].play_separate_audio &&
                    broad_mask == 0 && broad_flags == 3 &&
                    split_mask == 1u && small_flags == 4 && large_flags == 0,
                "separate-audio mask matches WeaponManager: one gun and a four-gun deck "
                "play each gun, a 15-gun broadside keeps three extra shots, a six-gun deck "
                "plays only the short group");
    }
    ShipHit side_hit;
    std::vector<ShipHit> side_sails;
    const Vec3 side_from{350.0f, 4.0f, 0.0f};
    const Vec3 side_to{450.0f, 4.0f, 0.0f};
    const bool side_hits = segment_hits_ship(side_from, side_to, fixture_target, {}, side_hit,
                                             side_sails);
    const Vec3 collision_point = side_from + (side_to - side_from) * side_hit.t;
    require(fixture_projectile.speed.x > 0.0f && side_hits && side_hit.zone == "ARMOR_LEFT" &&
                hit_slot_name(side_hit) == "ARMOR_LEFT" && side_sails.empty() &&
                collision_point.x > 390.0f && collision_point.x < 396.0f,
            "a beam shot at the waterline strikes the port armour mesh, about 7 m off centre");
    ShipHit rig_hit;
    std::vector<ShipHit> rig_sails;
    const bool rig_hits = segment_hits_ship({400.0f, 29.0f, 100.0f}, {400.0f, 29.0f, -100.0f},
                                            fixture_target, {}, rig_hit, rig_sails);
    BattleShip turned_target = fixture_target;
    turned_target.motion.heading_deg = 90.0f;
    ShipHit bow_hit;
    std::vector<ShipHit> bow_sails;
    require(rig_hits && rig_hit.layer == kLayerMast && hit_slot_name(rig_hit) == "MAST" &&
                !rig_sails.empty() && rig_sails.front().layer == kLayerSail &&
                segment_hits_ship({350.0f, 7.0f, 0.5f}, {450.0f, 7.0f, 0.5f}, turned_target, {},
                                  bow_hit, bow_sails) &&
                bow_hit.zone == "ARMOR_BACK",
            "a raking shot tears sails and stops on a mast; a stern-on target shows its stern");
    if (std::ifstream(config.ship_data + "/Sixtrate.ship").good()) {
        BattleShip custom_target = fixture_target;
        std::string custom_error;
        const bool loaded = naval::load_ship_model(config.ship_data, "Sixtrate", custom_target.model, custom_error);
        require(loaded, "local Sixtrate model loads for collision regression");
        if (loaded) {
            custom_target.motion.x = 400.0f; custom_target.motion.z = 0.0f;
            custom_target.motion.y = 0.0f; custom_target.motion.heading_deg = 0.0f;
            custom_target.motion.roll_deg = 0.0f; custom_target.motion.pitch_deg = 0.0f;
            custom_target.section_down.assign(custom_target.model.sections.size(), false);
            custom_target.sail_hp.assign(custom_target.model.sails.size(), 100.0f);
            custom_target.sail_base_hp.assign(custom_target.model.sails.size(), 100.0f);
            ShipHit distant, near, beside;
            std::vector<ShipHit> crossed;
            require(!segment_hits_ship({0.0f,2.0f,0.0f}, {12.0f,2.0f,0.0f},
                                       custom_target, {}, distant, crossed),
                    "a Sixtrate 400 m away cannot be hit in the first shell step");
            require(!segment_hits_ship({380.0f,2.0f,100.0f}, {420.0f,2.0f,100.0f},
                                       custom_target, {}, beside, crossed),
                    "a segment beside Sixtrate misses every bounded armour volume");
            require(segment_hits_ship({380.0f,2.0f,0.0f}, {420.0f,2.0f,0.0f},
                                      custom_target, {}, near, crossed)
                        && near.zone == "ARMOR_LEFT" && near.t > 0.3f && near.t < 0.6f,
                    "a Sixtrate beam shot strikes port armour only when it reaches the hull");
        }
    }
    // Shells land where clients draw them: a shell flown in the server's 50 ms
    // steps comes down within 2 m, at 2 km, of the same shell flown at 60 and
    // 144 frames a second (ShootingManager.UpdateShot). Previously one
    // 50 ms Euler step put it 14-17 m beyond.
    {
        const auto landing = [](float frame_seconds) {
            Vec3 position{0.0f, 4.0f, 0.0f};
            constexpr float kElevation = 0.035f;  // about 2 degrees
            Vec3 speed{420.0f * std::cos(kElevation), 420.0f * std::sin(kElevation), 0.0f};
            float age = 0.0f;
            for (int frame = 0; frame < 100000 && position.y > 0.0f; ++frame) {
                const Vec3 before = position;
                fly_shell(position, speed, age, 0.8f, 1.2f, 1.0f, frame_seconds);
                if (position.y <= 0.0f) return before.x + (position.x - before.x) * before.y / (before.y - position.y);
            }
            return -1.0f;
        };
        const float server = landing(std::chrono::duration<float>(kSimulationStep).count());
        const float screen60 = landing(1.0f / 60.0f), screen144 = landing(1.0f / 144.0f);
        LogLine() << "Shell landing: server " << server << " m, 60 fps " << screen60 << " m, 144 fps " << screen144
                  << " m\n";
        require(server > 500.0f && std::fabs(server - screen60) < 2.0f && std::fabs(server - screen144) < 2.0f,
                "a shell lands where clients draw it");
    }
    // Wind and yards (sailing.h). Wind heading is where the wind blows to, so a
    // ship heading the same way runs before it.
    require(std::fabs(naval::ship_wind_angle(0.0f, 0.0f)) < 1e-3f &&
                std::fabs(naval::ship_wind_angle(0.0f, 180.0f) - 180.0f) < 1e-3f &&
                std::fabs(naval::ship_wind_angle(0.0f, 90.0f) +
                          naval::ship_wind_angle(0.0f, 270.0f) - 360.0f) < 1e-3f,
            "ship-wind angle: 0 running before the wind, 180 head to wind");
    const auto power_at = [](const BattleShip& ship, float wind_angle) {
        naval::YardState trimmed;
        const naval::ShipLoadout& loadout = ship.loadout;
        for (int settle = 0; settle < 400; ++settle) {
            naval::step_yards(trimmed, ship.model, loadout, 0.0f, 0.0f, wind_angle, 0.05f);
        }
        return naval::sail_power(ship.model, ship.sail_reference, wind_angle, trimmed);
    };
    const float square_run = power_at(fixture_target, 15.0f);
    const float square_beam = power_at(fixture_target, 90.0f);
    const float square_head = power_at(fixture_target, 180.0f);
    const float cutter_run = power_at(fixture_player, 0.0f);
    const float cutter_close = power_at(fixture_player, 120.0f);
    require(fixture_target.sail_reference > 0.0f && square_run > 0.9f &&
                square_beam > 0.5f && square_head < 0.3f && cutter_close > cutter_run &&
                cutter_close > 0.6f,
            "square rig is fastest off the wind; the fore-and-aft cutter peaks near 120 deg");
    naval::YardState manual_yards;
    for (int step = 0; step < 200; ++step) {  // 10 s of "fore yards right"
        naval::step_yards(manual_yards, fixture_target.model, fixture_target.loadout, 1.0f, 0.0f,
                          90.0f, 0.05f);
    }
    const bool held = manual_yards.front_manual && manual_yards.front == 50.0f &&
        !manual_yards.rear_manual;
    for (int step = 0; step < 200; ++step) {  // released: stays where it was put
        naval::step_yards(manual_yards, fixture_target.model, fixture_target.loadout, 0.0f, 0.0f,
                          90.0f, 0.05f);
    }
    const bool stayed = manual_yards.front == 50.0f;
    manual_yards.front_manual = false;  // Autoskipper
    for (int step = 0; step < 400; ++step) {
        naval::step_yards(manual_yards, fixture_target.model, fixture_target.loadout, 0.0f, 0.0f,
                          90.0f, 0.05f);
    }
    const float auto_front = naval::auto_yard_angle(fixture_target.model.masts[2], 90.0f);
    naval::YardState aback;
    aback.front = aback.rear = -auto_front;  // braced the wrong way
    aback.front_manual = aback.rear_manual = true;
    require(held && stayed && std::fabs(manual_yards.front - auto_front) < 1e-3f &&
                naval::sail_power(fixture_target.model, fixture_target.sail_reference, 170.0f,
                                  aback) < 0.0f,
            "manual yards turn at RHEA_TURN_SPEED, clamp, hold until Autoskipper; aback backs");

    // Ship contact: a Cutter driven bow-first into the De_Ruyter's beam.
    std::vector<BattleShip> rammers{fixture_player, fixture_target};
    rammers[0].motion = naval::ShipMotion{};
    rammers[0].motion.x = 392.0f;
    rammers[0].motion.heading_deg = 90.0f;  // facing +X, into the target's port side
    rammers[0].motion.speed_mps = 5.0f;
    rammers[1].motion = naval::ShipMotion{};
    rammers[1].motion.x = 400.0f;
    ShipContact ram;
    const bool rammed = footprints_overlap(rammers[0], rammers[1], ram);
    const int contacts = resolve_ship_contacts(rammers);
    ShipContact after;
    require(!fixture_player.footprint.empty() && rammed && ram.normal.x > 0.9f &&
                contacts == 1 && !footprints_overlap(rammers[0], rammers[1], after) &&
                rammers[0].motion.speed_mps < 0.5f && rammers[1].motion.x > 400.0f,
            "a ram is separated along the contact normal and loses its closing speed");
    const auto hit_log = make_shoot_logger_context(
        fixture_projectile, collision_point, kLocalShipSceneId, fixture_target.scene_id, false, 13.0f, 65,
        "De_Ruyter_Hull");
    require(read_i32(hit_log.data()) == 42 && hit_log.size() > 70 &&
                hit_log[4] == 0 && hit_log[5] == 0 &&
                read_i32(hit_log.data() + 6) == fixture_projectile.unique_bullet_id,
            "BULLETS_HIT pairs with the client's own ball by its unique bullet id");
    BattleShip damaged_target = fixture_target;
    const float hp_after_damage = naval::damage_module(damaged_target.loadout, "INTERNAL_STRUCTURE", 10.0f);
    require(hp_after_damage > 0.0f &&
                make_ship_context(damaged_target.loadout).front() == 1,
            "target hull damage updates a serializable ShipInstance");
    {
        BattleShip synced = fixture_target;
        const auto first = make_ship_hp_delta(synced.loadout, synced.synced_hp, 1);
        require(first.size() == 2 + synced.loadout.modules.size() * 16 + 4 && first[0] == 0 && first[1] == 0,
                "the first partial SHIP_DATACORE_SYNC carries every module");
        require(make_ship_hp_delta(synced.loadout, synced.synced_hp, 2).empty(),
                "an unchanged ship sends no SHIP_DATACORE_SYNC");
        naval::damage_module(synced.loadout, "INTERNAL_STRUCTURE", 5.0f);
        const auto delta = make_ship_hp_delta(synced.loadout, synced.synced_hp, 3);
        require(delta.size() == 2 + 16 + 4 && read_i32(delta.data() + 14) == 3 &&
                    read_i32(delta.data() + 18) == -1,
                "a partial SHIP_DATACORE_SYNC carries only the changed module, with its stamp");
    }

    const auto ship_init = make_universal_ship_init(fixture_ships[0], Viewer::Captain);
    const auto target_init = make_universal_ship_init(fixture_ships[1], Viewer::Other);
    const std::size_t target_init_prefix =
        3 + naval::universal_prefab_path(fixture_ships[1].loadout).size();
    require(ship_init.size() > 2 && ship_init[0] == kShipsManager &&
                ship_init[1] == kShipInit,
            "SHIP_INIT universal header");
    require(target_init.size() > target_init_prefix + 10 &&
                target_init[target_init_prefix] == 0 &&
                read_u32(target_init, target_init_prefix + 1) == kTargetShipSceneId &&
                read_u32(target_init, target_init_prefix + 6) == 0x43c80000U,
            "target SHIP_INIT uses observer prefab, the second scene id, and x=400");
    const auto additional =
        make_universal_ship_additional_update(0.0f, fixture_ships);
    require(additional.size() == 2 + 4 + 1 + 2 * 13 &&
                additional[0] == kShipsManager &&
                additional[1] == kShipAdditionalUpdate && additional[6] == 2 &&
                additional[13] == 0 && additional[26] == 0x90,
            "SHIP_ADDITIONAL_UPDATE carries both ships and target bot flags");
    naval::ShipMotion moving;
    moving.speed_mps = 5.0f;
    moving.sail = naval::SailState::Battle;
    moving.rudder_position = -0.5f;
    fixture_ships[0].motion = moving;
    const auto moving_additional =
        make_universal_ship_additional_update(1.0f, fixture_ships);
    require(moving_additional[8] == 0x88 && moving_additional[9] == 0x13 &&
                moving_additional[10] == (75 | 0x80) &&
                moving_additional[12] == static_cast<unsigned char>(-50) &&
                moving_additional[19] == 75,
            "SHIP_ADDITIONAL_UPDATE velocity, sail level, and rudder");

    // Encoders against hand-computed Archive bytes.
    std::vector<unsigned char> encoded;
    append_float_3bytes(encoded, -1.0f, 5e-05f);  // -20000 = 0x004e20
    require(encoded == std::vector<unsigned char>{0x80, 0x20, 0x4e},
            "Float3Bytes negative value");
    encoded.clear();
    append_float_unsigned_3bytes(encoded, 359.99f, 2.5e-05f);  // 14399600
    require(encoded == std::vector<unsigned char>{0xdb, 0x70, 0xb8},
            "FloatUnsigned3Bytes 359.99 degrees");

    naval::ShipMotion placed;
    placed.x = 1.5f;
    placed.z = -2.0f;
    placed.heading_deg = 90.0f;
    fixture_ships[0].motion = placed;
    const auto ship_update = make_universal_ship_update(2.0f, fixture_ships);
    // CalcSerializedSize assumes a one-byte scene id, which ids below 128 are.
    require(ship_update.size() == 2 + 4 + 1 + 2 * 21 &&
                ship_update[1] == kShipUpdate && ship_update[6] == 2 &&
                ship_update[28] == kTargetShipSceneId &&
                read_u32(ship_update, 29) == 0x43c80000U,
            "SHIP_UPDATE carries two entries with target x=400");
    require(ship_update[16] == 0 && ship_update[17] == 0 && ship_update[18] == 0 &&
                ship_update[22] == 0x36 && ship_update[23] == 0x80 &&
                ship_update[24] == 0xee,
            "SHIP_UPDATE waterline and 90 degree heading");

    const auto hq_update = make_universal_ship_hq_update(2.0f, fixture_ships[0]);
    require(hq_update.size() == 2 + 4 + 1 + 24 && hq_update[1] == kShipHqUpdate &&
                read_u32(hq_update, 7) == 0x3fc00000U &&    // x = 1.5
                read_u32(hq_update, 15) == 0xc0000000U &&   // z = -2
                read_u32(hq_update, 23) == 0x42b40000U,     // yaw = 90
            "SHIP_HQ_UPDATE own-ship transform");

    const auto environment = make_universal_environment(3.5f);
    require(environment.size() == 2 + 4 * 5 + 2 + 4 &&
                environment[0] == kEnvironmentManager,
            "EnvironmentContent size");

    const auto unreliable = make_instance_message(
        std::vector<std::vector<unsigned char>>{ship_update},
        kUnreliableSequenced,
        0);
    require(unreliable[1] == kUnreliableSequenced && unreliable[6] == 0 &&
                read_u32(unreliable, 2) == naval_crc32(std::vector<unsigned char>(
                    unreliable.begin() + 6, unreliable.end())),
            "unreliable 163 frame has no ordered counter");

    // Client SHIP_INPUT: FULL sails, rudder 0.5 right.
    std::vector<unsigned char> input_universal{kShipsManager, kShipInput};
    append_f32(input_universal, 0.5f);
    input_universal.push_back(4);
    append_f32(input_universal, 0.0f);
    append_f32(input_universal, 0.0f);
    input_universal.push_back(0);
    input_universal.push_back(0);
    append_f32(input_universal, 0.0f);
    append_f32(input_universal, 0.05f);
    append_i16(input_universal, 0);
    std::vector<unsigned char> input_frame;
    append_u16(input_frame, static_cast<std::uint16_t>(input_universal.size()));
    input_frame.insert(
        input_frame.end(), input_universal.begin(), input_universal.end());
    std::vector<unsigned char> input_packet_bytes{kInstanceMessage, 0};
    append_u32(input_packet_bytes, naval_crc32(input_frame));
    input_packet_bytes.insert(
        input_packet_bytes.end(), input_frame.begin(), input_frame.end());
    RakNet::Packet input_packet{};
    input_packet.data = input_packet_bytes.data();
    input_packet.length = static_cast<unsigned int>(input_packet_bytes.size());
    const auto parsed_input = parse_instance_message(&input_packet);
    naval::ShipControl decoded;
    require(input_packet_bytes.size() == 35 && parsed_input.valid &&
                parsed_input.action == kShipInput &&
                decode_ship_input(parsed_input, decoded) &&
                decoded.sail == naval::SailState::Full && decoded.rudder == 0.5f,
            "SHIP_INPUT 35-byte frame decode");

    // Client FIRE arrives as EventContent (action 5) with a fixed 49-byte
    // ShipFireMessage payload. It intentionally has an empty BitMask72; the
    // server confirms the accepted guns before returning FIRE.
    std::vector<unsigned char> client_fire_context;
    client_fire_context.push_back(1);  // SIDE.RightSide
    append_u16(client_fire_context, 0x0007);  // three selected decks
    append_f32(client_fire_context, 12.5f);   // game time
    append_f32(client_fire_context, 400.0f);  // zone distance
    append_f32(client_fire_context, 400.0f);  // focus distance
    append_f32(client_fire_context, 20.0f);   // horizontal width
    append_f32(client_fire_context, 0.0f);    // horizontal angle
    append_f32(client_fire_context, 1.0f);    // dispersion modifier
    client_fire_context.push_back(0);  // Ball
    client_fire_context.push_back(0);  // FireMode.All
    client_fire_context.push_back(1);  // Rolling_Front
    client_fire_context.push_back(0);  // gyroscope
    append_u16(client_fire_context, 0);
    append_i64(client_fire_context, 0);  // BitMask72 low UInt64
    append_i64(client_fire_context, 0);  // BitMask72 high UInt64
    const auto client_fire_universal = make_universal_ship_event(
        kLocalShipSceneId, kEventFire, client_fire_context);
    ReceivedUniversal received_fire;
    received_fire.valid = true;
    received_fire.handler = client_fire_universal[0];
    received_fire.action = client_fire_universal[1];
    received_fire.content = client_fire_universal.data() + 2;
    received_fire.content_length = client_fire_universal.size() - 2;
    ReceivedShipEvent decoded_fire;
    std::vector<unsigned char> authoritative_fire_context;
    require(decode_ship_event(received_fire, decoded_fire) &&
                decoded_fire.scene_id == kLocalShipSceneId &&
                make_authoritative_fire_context(decoded_fire, authoritative_fire_context) &&
                authoritative_fire_context.size() == kShipFireMessageBytes &&
                authoritative_fire_context[0] == 1 &&
                authoritative_fire_context[1] == 7 &&
                std::all_of(authoritative_fire_context.begin() + kShipFireMaskOffset,
                            authoritative_fire_context.end(),
                            [](unsigned char byte) { return byte == 0; }),
            "SHIP_EVENT FIRE decode starts with no confirmed cannons");
    {
        // A focus the client cannot offer snaps to the nearest one it can:
        // the zone distance, 100 m or 250 m.
        const auto focus_after = [&](float focus) {
            std::vector<unsigned char> odd_context = client_fire_context;
            write_f32(odd_context, 11, focus);
            auto universal = make_universal_ship_event(kLocalShipSceneId, kEventFire, odd_context);
            ReceivedUniversal received;
            received.valid = true;
            received.handler = universal[0];
            received.action = universal[1];
            received.content = universal.data() + 2;
            received.content_length = universal.size() - 2;
            ReceivedShipEvent decoded;
            std::vector<unsigned char> result;
            require(decode_ship_event(received, decoded) && make_authoritative_fire_context(decoded, result),
                    "an unknown focus still decodes");
            return read_f32(result.data() + 11);
        };
        require(focus_after(400.0f) == 400.0f && focus_after(250.0f) == 250.0f &&
                    focus_after(100.0f) == 100.0f && focus_after(620.0f) == 400.0f &&
                    focus_after(140.0f) == 100.0f && focus_after(30.0f) == 100.0f,
                "the focus distance is one the client offers: the zone, 100 m or 250 m");
        // the zone is clamped before the focus snaps, so a 0.002 m zone
        // and focus give 5 m and 5 m (focus ratio 1), never ratio 500.
        {
            std::vector<unsigned char> tiny = client_fire_context;
            write_f32(tiny, 7, 0.002f);
            write_f32(tiny, 11, 0.002f);
            auto universal = make_universal_ship_event(kLocalShipSceneId, kEventFire, tiny);
            ReceivedUniversal received;
            received.valid = true;
            received.handler = universal[0];
            received.action = universal[1];
            received.content = universal.data() + 2;
            received.content_length = universal.size() - 2;
            ReceivedShipEvent decoded;
            std::vector<unsigned char> result;
            require(decode_ship_event(received, decoded) && make_authoritative_fire_context(decoded, result) &&
                        read_f32(result.data() + 7) == kMinZoneDistance &&
                        read_f32(result.data() + 11) == kMinZoneDistance,
                    "a zone below the minimum is clamped before the focus snaps to it");
        }
    }

    // The live client sends ShootDecksMask 65535 for a broadside: only the
    // fired side's decks may shoot, each gun once, in FireCannons order.
    std::vector<unsigned char> broadside = authoritative_fire_context;
    broadside[kShipFireDecksOffset] = 0xff;
    broadside[kShipFireDecksOffset + 1] = 0xff;
    const auto right_all = select_fired_cannons(fixture_player, broadside, 1.0f);
    require(right_all.size() == 6 &&
                std::all_of(right_all.begin(), right_all.end(),
                            [](const FiredCannon& gun) { return gun.deck == 1; }) &&
                right_all.front().cannon == 0 && right_all.back().cannon == 5,
            "right broadside fires only the right deck's six guns");
    set_fired_cannon_mask(broadside, right_all);
    require(broadside[kShipFireMaskOffset] == 0x3f &&
                std::all_of(broadside.begin() + kShipFireMaskOffset + 1, broadside.end(),
                            [](unsigned char byte) { return byte == 0; }),
            "FIRE echo confirms exactly the fired side-cannon bits");
    broadside[kShipFireModeOffset] = kFireModeSingle;
    const auto right_single = select_fired_cannons(fixture_player, broadside, 1.0f);
    broadside[kShipFireSideOffset] = 2;
    const auto left_single = select_fired_cannons(fixture_player, broadside, 1.0f);
    require(right_single.size() == 1 && right_single[0].deck == 1 &&
                right_single[0].cannon == 0 && left_single.size() == 1 &&
                left_single[0].deck == 0 && left_single[0].cannon == 5,
            "single shot fires one gun, left side counted from the far end");
    BattleShip reloaded_left = fixture_player;
    reloaded_left.reload_until[0][5] = 20.0f;
    const auto next_left = select_fired_cannons(reloaded_left, broadside, 1.0f);
    broadside[kShipFireDecksOffset] = 0x02;  // deck 1 only: on the right side
    require(next_left.size() == 1 && next_left[0].cannon == 4 &&
                select_fired_cannons(fixture_player, broadside, 1.0f).empty(),
            "reloading guns and other-side decks are never fired");
    naval::ShipMotion turned;
    turned.x = 10.0f;
    turned.heading_deg = 90.0f;
    const Vec3 starboard_gun = ship_point_to_world(turned, {1.0f, 2.0f, 0.0f});
    require(std::fabs(starboard_gun.x - 10.0f) < 1e-4f &&
                std::fabs(starboard_gun.y - 2.0f) < 1e-4f &&
                std::fabs(starboard_gun.z + 1.0f) < 1e-4f,
            "cannon locators follow ship heading into world space");

    // Traverse spread and rolling launch for a Cutter starboard broadside
    // aimed 400 m out with a 20 m wide zone.
    require(fixture_player.loadout.fire_zone.horizontal_width > 0.0f &&
                fixture_player.loadout.fire_zone.max_horizontal_angle > 0.0f &&
                find_module(loadout, "DECK_1_RIGHT").cannon_dispersion_per100m > 0.0f,
            "fire-zone and cannon dispersion attributes load from the Database");
    std::mt19937 fixture_random(7);
    std::vector<unsigned char> roll = authoritative_fire_context;
    roll[kShipFireDecksOffset] = 0xff;
    roll[kShipFireDecksOffset + 1] = 0xff;
    const auto roll_guns = select_fired_cannons(fixture_player, roll, 1.0f);
    std::uint16_t roll_audio = 0;
    const auto rolled = plan_fired_bullets(fixture_player, roll, roll_guns, 1.0f, fixture_random, roll_audio);
    bool rolled_in_window = rolled.size() == 6;
    bool rolled_on_target = rolled.size() == 6;
    float previous_launch = 1.0f;
    float previous_z = std::numeric_limits<float>::infinity();
    bool rolled_bow_to_stern = true;
    for (const auto& bullet : rolled) {
        const auto& gun = fixture_player.model.decks[bullet.deck].cannons[bullet.cannon];
        rolled_in_window = rolled_in_window && bullet.launch_time >= 1.0f &&
            bullet.launch_time <= 1.0f + kLaunchSpreadDetailed[6] &&
            bullet.launch_time + 0.5f >= previous_launch;
        rolled_bow_to_stern = rolled_bow_to_stern && gun.z <= previous_z;
        rolled_on_target = rolled_on_target && bullet.ship_space_target.x > 340.0f &&
            bullet.ship_space_target.x < 460.0f && std::fabs(bullet.ship_space_target.z) < 60.0f;
        previous_launch = bullet.launch_time;
        previous_z = gun.z;
    }
    const float first_launch = rolled.empty() ? 0.0f : rolled.front().launch_time;
    const float last_launch = rolled.empty() ? 0.0f : rolled.back().launch_time;
    require(rolled_in_window && rolled_bow_to_stern && rolled_on_target &&
                last_launch - first_launch > 1.0f,
            "rolling broadside goes bow to stern over the detailed 3 s window, on target");
    require(roll_audio != 0 &&
                std::all_of(rolled.begin(), rolled.end(),
                            [](const PlannedBullet& bullet) { return bullet.play_separate_audio; }),
            "a six-gun broadside plays each gun's own sound, not the group broadside");
    roll[kShipFireModeOffset] = kFireModeSingle;
    std::uint16_t single_audio = 0;
    const auto single_plan = plan_fired_bullets(
        fixture_player, roll, select_fired_cannons(fixture_player, roll, 1.0f), 1.0f,
        fixture_random, single_audio);
    roll[kShipFireSideOffset] = 2;
    roll[kShipFireModeOffset] = 0;
    std::uint16_t port_audio = 0;
    const auto port_plan = plan_fired_bullets(
        fixture_player, roll, select_fired_cannons(fixture_player, roll, 1.0f), 1.0f,
        fixture_random, port_audio);
    require(single_plan.size() == 1 && single_plan[0].launch_time == 1.0f &&
                single_plan[0].play_separate_audio && single_audio != 0 &&
                port_plan.size() == 6 && port_audio != 0 &&
                std::all_of(port_plan.begin(), port_plan.end(), [](const PlannedBullet& b) {
                    return b.ship_space_target.x < -340.0f && b.play_separate_audio;
                }),
            "single shot leaves at once and plays the gun sound; port broadside lands to port");
    write_f32(roll, 19, 1.0f);  // scaled angle 90 deg: beyond the hull's traverse
    std::uint16_t traversed_audio = 0;
    const auto traversed = plan_fired_bullets(
        fixture_player, roll, select_fired_cannons(fixture_player, roll, 1.0f), 1.0f,
        fixture_random, traversed_audio);
    const float limit = fixture_player.loadout.fire_zone.max_horizontal_angle;
    require(!traversed.empty() &&
                std::all_of(traversed.begin(), traversed.end(), [&](const PlannedBullet& b) {
                    const Vec3 side = to_side_space(2, b.ship_space_target);
                    return std::fabs(side_space_angle(side)) < limit + 15.0f;
                }),
            "traverse is clamped to FIREZONE_MAX_HORIZONTAL_ANGLE");

    // Server-side aim: what the guns can do passes unchanged; a turn, a
    // spread or a range they can't reach is held to what they can.
    {
        BattleShip aimer = fixture_player;
        aimer.aim = {};
        const SideAimStats aim_stats = side_aim_stats(aimer, 1);
        require(aim_stats.traverse_deg_per_s > 0.0f && aim_stats.settle_speed > 0.0f,
                "the fixture's right side has a traverse speed and a settle speed");
        const auto shot = [&](float angle_deg, float spread, float time) {
            std::vector<unsigned char> context = broadside;
            write_f32(context, 19, angle_deg / 90.0f);
            write_f32(context, 23, spread);
            enforce_aim(aimer, context, time, false);
            return std::make_pair(read_f32(context.data() + 19) * 90.0f, read_f32(context.data() + 23));
        };
        const float target = std::min(15.0f, aimer.loadout.fire_zone.max_horizontal_angle * 0.75f);
        const float ten_seconds = std::max(10.0f, 1.2f * target / aim_stats.traverse_deg_per_s);
        const auto first = shot(0.0f, 3.0f, 100.0f);
        const auto honest = shot(target, 1.0f, 100.0f + ten_seconds);
        require(first.first == 0.0f && first.second == 3.0f &&
                    std::fabs(honest.first - target) < 0.01f && honest.second < 1.0f + 0.01f + target * 0.1f,
                "a turn and a settled aim, given time, pass unchanged");
        const auto early = shot(-target, 1.0f, 100.0f + ten_seconds + 0.1f);
        const float reach = aim_stats.traverse_deg_per_s * (0.1f + kAimJitterSeconds) * kAimTraverseSlack +
            kAimTraverseToleranceDeg;
        require(early.first >= target - reach - 0.01f && early.first < target,
                "a turn is held to what the guns do in that time");
        require(early.second > 2.5f,
                "the spread just after a shot is raised: every aimed shot resets it");
        const auto quick = shot(0.0f, 1.0f, 100.0f + ten_seconds + 0.2f);
        require(quick.first == 0.0f, "the quick-fire keys may snap the aim back to 0");

        std::size_t right_deck = aimer.model.decks.size();
        for (std::size_t deck = 0; deck < aimer.model.decks.size(); ++deck) {
            if (aimer.model.decks[deck].side == 1 && armed_deck_module(aimer, aimer.model.decks[deck])) {
                right_deck = deck;
                break;
            }
        }
        require(right_deck < aimer.model.decks.size(), "the fixture has an armed right deck");
        const float cap = gun_max_elevation(aimer, right_deck);
        const CannonProfile right_profile = deck_cannon_profile(aimer, right_deck);
        const Vec3 farthest = calculate_ballistic_velocity({1.0f, 0.0f, 0.0f}, 4500.0f, 3.0f, 0.0f,
                                                         right_profile, cap);
        const float farthest_elevation = std::atan2(farthest.y, std::sqrt(farthest.x * farthest.x + farthest.z * farthest.z));
        bool found = false;
        const float honest_far = landing_range(right_profile, cap - 0.6f * 3.14159265f / 180.0f, 3.0f, 0.0f);
        const float honest_elevation = ballistic_elevation(honest_far, 3.0f, 0.0f, right_profile, found);
        require(cap > 3.0f * 3.14159265f / 180.0f && cap < 20.0f * 3.14159265f / 180.0f &&
                    farthest_elevation <= cap + 1e-4f && found && honest_elevation < cap,
                "a zone beyond the guns' reach fires at their top elevation; one within it is untouched");
    }

    // Ship selection over battle chat.
    std::vector<unsigned char> chat_content;
    append_dotnet_string(chat_content, "fixture-captain");
    append_dotnet_string(chat_content, "/ship Constitution");
    chat_content.push_back(0);  // eChatRole.USER
    std::string chat_text;
    require(decode_chat_text(chat_content.data(), chat_content.size(), chat_text) &&
                chat_text == "/ship Constitution" &&
                !decode_chat_text(chat_content.data(), chat_content.size() - 1, chat_text),
            "client ChatMessage decodes to its text and rejects a truncated role");
    const auto relayed = make_universal_player_chat(kTeamChat, "Ada", "Ahoy");
    std::string relayed_text;
    require(relayed[0] == kBattleChatManager && relayed[1] == kTeamChat && relayed.back() == 0 &&
                decode_chat_text(relayed.data() + 2, relayed.size() - 2, relayed_text) && relayed_text == "Ahoy",
            "a relayed battle chat line names its captain, keeps its text and carries role USER");
    std::istringstream said("# notes\nAhoy, captains\n\nsee https://x.y\n/ships\nSecond line\r\n");
    require(read_bot_chat(said) == std::vector<std::string>{"Ahoy, captains", "Second line"},
            "the bots' chat lines: in order, without notes, links and commands");
    {
        std::vector<BattleShip> crowd(5);
        for (int i = 0; i < 5; ++i) {
            crowd[i].team = i < 3 ? 0 : 1;
            crowd[i].bot = i != 0;
            crowd[i].player_name = "ship";
        }
        std::array<int, 2> last{-1, -1};
        const int first = next_bot_speaker(crowd, 0, last), second = next_bot_speaker(crowd, 1, last);
        const int third = next_bot_speaker(crowd, 0, last), fourth = next_bot_speaker(crowd, 1, last);
        crowd[3].struck = crowd[4].struck = true;
        const int fifth = next_bot_speaker(crowd, 1, last);
        crowd[1].struck = crowd[2].struck = true;
        require(first == 1 && second == 3 && third == 2 && fourth == 4 && fifth == 1 &&
                    next_bot_speaker(crowd, 0, last) == -1,
                "every bot afloat speaks in turn, never a captain");
    }
    for (const char* link : {"https://x.y", "veja discord.gg/abc", "www.google", "site.com.br",
                             "discord[.]gg/x", "discord dot com", "meusite ponto xyz", "discord . gg / abc",
                             "192.168.0.1", "\xef\xbd\x84iscord\xef\xbc\x8egg", "disc\xe2\x80\x8bord.gg",
                             "youtube\xe3\x80\x82" "com", "bit.ly", "a\xc3\xa7\xc3\xa3o.com", "STEAM://run/1"}) {
        require(contains_link(link), "battle chat link caught");
    }
    for (const char* plain : {"estou no porto. com ele", "um ponto com certeza", "ok.vamos", "1.5 n\xc3\xb3s",
                              "pontos: 3/5", "Atacar em 5 min", "ponto de encontro", "/ship Constitution"}) {
        require(!contains_link(plain), "battle chat plain line kept");
    }
    const auto reply = make_universal_system_chat("fixture-captain", "Now sailing X");
    const auto removal = make_universal_ship_remove(kLocalShipSceneId);
    require(reply[0] == kBattleChatManager && reply[1] == kSystemChat &&
                reply[2] == 15 && reply.back() == kChatRoleAdmin &&
                removal.size() == 6 && removal[1] == kShipRemove &&
                read_i32(removal.data() + 2) == kLocalShipSceneId &&
                make_universal_ship_init_finished(false)[1] == kShipInitFinished,
            "system chat reply, SHIP_REMOVE and later SHIP_INIT_FINISHED layouts");
    const auto server_fire_universal = make_universal_ship_event(
        kLocalShipSceneId, kEventFire, authoritative_fire_context);
    require(server_fire_universal.size() == 2 + 12 + kShipFireMessageBytes &&
                server_fire_universal[0] == kShipsManager &&
                server_fire_universal[1] == kShipEvent &&
                read_u32(server_fire_universal, 2) == kEventFire &&
                read_u32(server_fire_universal, 6) == kLocalShipSceneId &&
                read_u32(server_fire_universal, 10) == kShipFireMessageBytes,
            "server FIRE EventContent envelope");
    const auto ball_hold_context = make_hold_status_context(0, 900000);
    const auto ball_hold_universal = make_universal_ship_event(
        kLocalShipSceneId, kEventHoldSynch, ball_hold_context);
    require(ball_hold_context.size() == 12 &&
                read_i32(ball_hold_context.data()) == -1 &&
                ball_hold_context[4] == 0 &&
                read_i32(ball_hold_context.data() + 5) == 900000 &&
                ball_hold_context[9] == 0 && ball_hold_context[10] == 1 &&
                ball_hold_context[11] == 0 &&
                ball_hold_universal.size() == 2 + 12 + ball_hold_context.size() &&
                read_i32(ball_hold_universal.data() + 2) == kEventHoldSynch &&
                read_i32(ball_hold_universal.data() + 10) == 12,
            "HOLD_SYNCH self-ship ammunition envelope");
    client_fire_context[0] = 5;  // SIDE.Count: invalid
    const auto invalid_fire_universal = make_universal_ship_event(
        kLocalShipSceneId, kEventFire, client_fire_context);
    ReceivedUniversal invalid_fire;
    invalid_fire.valid = true;
    invalid_fire.handler = invalid_fire_universal[0];
    invalid_fire.action = invalid_fire_universal[1];
    invalid_fire.content = invalid_fire_universal.data() + 2;
    invalid_fire.content_length = invalid_fire_universal.size() - 2;
    ReceivedShipEvent decoded_invalid_fire;
    require(decode_ship_event(invalid_fire, decoded_invalid_fire) &&
                !make_authoritative_fire_context(
                    decoded_invalid_fire, authoritative_fire_context),
            "FIRE rejects an invalid side");

    // Motion model.
    const auto stats = naval::basic_cutter_stats();
    require(std::fabs(stats.max_speed_mps - 16.51f * 0.62f) < 0.01f,
            "BasicCutter max speed 16.51 game knots");
    // Flat tangents give smoothstep; a linear key pair with matching
    // tangents stays linear.
    const naval::CurveKey flat[] = {{0.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 0.0f, 0.0f}};
    const naval::CurveKey linear[] = {{0.0f, 0.0f, 1.0f, 1.0f}, {2.0f, 2.0f, 1.0f, 1.0f}};
    require(std::fabs(naval::evaluate_curve(flat, 0.25f) - 0.15625f) < 1e-6f &&
                std::fabs(naval::evaluate_curve(linear, 0.5f) - 0.5f) < 1e-6f &&
                naval::evaluate_curve(linear, 5.0f) == 2.0f,
            "AnimationCurve Hermite evaluation and clamping");
    naval::ShipMotion sim;
    naval::ShipControl full{naval::SailState::Full, 0.0f};
    float time_to_95 = -1.0f;
    for (int step = 1; step <= 1200; ++step) {
        const float before_x = sim.x;
        const float before_z = sim.z;
        naval::step_ship(sim, stats, full, 0.05f);
        require(std::hypot(sim.x - before_x, sim.z - before_z) < 25.0f,
                "no interpolator-reset jump");
        if (time_to_95 < 0.0f && sim.speed_mps >= 0.95f * stats.max_speed_mps) {
            time_to_95 = step * 0.05f;
        }
    }
    require(time_to_95 > 5.0f && time_to_95 < 30.0f,
            "FULL sails reach 95% speed in a plausible time");
    require(std::fabs(sim.x) < 0.001f && sim.z > 0.0f,
            "heading 0 sails toward +Z");
    naval::ShipControl full_right{naval::SailState::Full, 1.0f};
    for (int step = 0; step < 100; ++step) {
        naval::step_ship(sim, stats, full_right, 0.05f);
    }
    const float heading_before = sim.heading_deg;
    naval::step_ship(sim, stats, full_right, 1.0f);
    const float turn =
        std::fmod(sim.heading_deg - heading_before + 540.0f, 360.0f) - 180.0f;
    require(std::fabs(turn - stats.turning_speed_deg) < 0.5f,
            "full rudder at full speed turns at SHIP_TURNING_SPEED");
    // Ocean: heights from the game's own WaterWorker.dll for level1SUN_PVE,
    // captured with tools/water_reference (water time, x, z, height).
    struct WaterFixture {
        std::uint32_t time_ms;
        float x, z, height;
    };
    const WaterFixture water_fixtures[] = {
        {12345, -146.75f, -165.75f, -0.05546288f}, {12345, 153.25f, -124.75f, -0.08751032f},
        {12345, 115.75f, -42.75f, 0.14164418f},    {12345, 78.25f, 39.25f, -0.31828922f},
        {12345, 40.75f, 121.25f, -0.46008548f},    {60000, 3.25f, -165.75f, -1.2675585f},
        {60000, -34.25f, -83.75f, -0.099667795f},  {60000, -71.75f, -1.75f, 0.008804349f},
        {60000, -109.25f, 80.25f, 0.22713728f},    {60000, -146.75f, 162.25f, -0.52974844f},
    };
    naval::WaterSim water(naval::battle_ocean_params());
    float worst_water_error = 0.0f;
    std::uint32_t water_time = 0;
    for (const auto& fixture : water_fixtures) {
        if (fixture.time_ms != water_time) {
            water.update(fixture.time_ms);
            water_time = fixture.time_ms;
        }
        worst_water_error = std::max(
            worst_water_error, std::fabs(water.height_at(fixture.x, fixture.z) - fixture.height));
    }
    require(worst_water_error < 0.01f, "ocean heights match WaterWorker.dll within 1 cm");
    const float water_surface = water.height_at(3.25f, -165.75f);
    const float water_crossing = first_water_crossing(
        {3.25f, water_surface + 1.0f, -165.75f}, {3.25f, water_surface - 1.0f, -165.75f}, water);
    require(std::fabs(water_crossing - 0.5f) < 0.001f &&
                first_water_crossing({3.25f, water_surface + 1.0f, -165.75f},
                                     {3.25f, water_surface + 0.1f, -165.75f}, water) < 0.0f,
            "projectiles stop at the simulated wave surface, not y = 0");

    // Floating: with the ocean frozen, SimpleWavePitching settles on the
    // original's weighted height and bow-to-stern slope.
    const auto wave_stats = fixture_player.loadout.wave;
    naval::ShipMotion floating;
    floating.x = 20.0f;
    floating.z = -35.0f;
    floating.heading_deg = 30.0f;
    naval::WavePitchingState wave_state;
    for (int step = 0; step < 600; ++step) {
        naval::float_ship(floating, wave_state, wave_stats, water, 0.05f);
    }
    const float bow_reach = wave_stats.ship_size_z * 0.4f;
    const float heading_rad = 30.0f * 3.14159265358979f / 180.0f;
    const float bow = water.height_at(20.0f + std::sin(heading_rad) * bow_reach,
                                      -35.0f + std::cos(heading_rad) * bow_reach);
    const float stern = water.height_at(20.0f - std::sin(heading_rad) * bow_reach,
                                        -35.0f - std::cos(heading_rad) * bow_reach);
    const float settled = (2.0f * bow + 2.0f * stern + water.height_at(20.0f, -35.0f)) * 0.2f;
    const float settled_pitch =
        std::atan2(stern - bow, 2.0f * bow_reach) * 57.29578f;
    require(std::fabs(floating.y - settled) < 1e-3f &&
                std::fabs(floating.pitch_deg - settled_pitch) < 1e-2f,
            "SimpleWavePitching settles on weighted height and bow-stern slope");

    naval::ShipControl stop{};
    for (int step = 0; step < 1200; ++step) {
        naval::step_ship(sim, stats, stop, 0.05f);
    }
    require(sim.speed_mps == 0.0f && sim.rudder_position == 0.0f,
            "STOP decays speed and centres the rudder");
    const float stopped_heading = sim.heading_deg;
    naval::step_ship(sim, stats, naval::ShipControl{naval::SailState::Stop, 1.0f}, 1.0f);
    require(std::fabs(sim.heading_deg - stopped_heading) < 1e-4f,
            "stopped ship does not turn");

    const auto info_universal =
        make_universal_info_players(fixture_player.player_name, fixture_ships);
    const auto right_info_universal =
        make_universal_info_players(
            fixture_target.player_name, fixture_ships, fixture_target.team);
    require(info_universal[12] == fixture_player.team &&
                right_info_universal[12] == fixture_target.team,
            "INFO_PLAYERS tells each participant its own team");
    std::vector<unsigned char> fixture_player_info;
    append_player_info(fixture_player_info, fixture_ships[0], fixture_ships);
    const std::size_t participant_count_offset =
        14 + fixture_player.player_name.size();
    const std::size_t target_player_info_offset =
        participant_count_offset + 4 + fixture_player_info.size();
    const std::size_t target_scene_offset =
        30 + fixture_target.player_name.size() + fixture_target.loadout.preset_name.size();
    const std::size_t target_bot_offset = target_scene_offset + 5;
    require(read_u32(info_universal, participant_count_offset) == 2 &&
                info_universal[target_player_info_offset] == 1 &&
                read_u32(info_universal, target_player_info_offset + target_scene_offset) ==
                    kTargetShipSceneId &&
                info_universal[target_player_info_offset + target_bot_offset] == 1,
            "INFO_PLAYERS includes the Right-team bot target in scene 1001");

    const auto info = make_info_players("fixture-captain", fixture_ships, 0);
    require(info.size() > 14 && info[0] == kInstanceMessage &&
                info[1] == kReliableOrdered && info[10] == 0 &&
                info[13] == kBattleInformationManager && info[14] == kInfoPlayers,
            "server INFO_PLAYERS 163 frame");
    require(read_u32(info, 6) == naval_crc32(
                std::vector<unsigned char>(info.begin() + 10, info.end())),
            "server INFO_PLAYERS CRC");

    const std::vector<unsigned char> request_universal{
        kRequestManager, kDefaultAction};
    std::vector<unsigned char> client_request;
    client_request.push_back(kInstanceMessage);
    client_request.push_back(kReliableOrdered);
    append_i32(client_request, 0);
    std::vector<unsigned char> client_frame;
    append_u16(client_frame,
               static_cast<std::uint16_t>(request_universal.size()));
    client_frame.insert(
        client_frame.end(), request_universal.begin(), request_universal.end());
    append_u32(client_request, naval_crc32(client_frame));
    client_request.insert(
        client_request.end(), client_frame.begin(), client_frame.end());
    require(client_request.size() == 14 && client_request[10] == 2 &&
                client_request[11] == 0 && client_request[12] == kRequestManager &&
                client_request[13] == kDefaultAction,
            "client RequestManager 163 fixture");
    require(read_u32(client_request, 6) == naval_crc32(
                std::vector<unsigned char>(
                    client_request.begin() + 10, client_request.end())),
            "client RequestManager CRC");

    {
        std::vector<RosterEntry> roster;
        std::string roster_error;
        std::istringstream good(
            "# battle\nplayer\t0\t2\tBasicCutter\tKayo Silva\t30,12,4\r\n\nplayer\t1\t5\tDe_Ruyter\tFleet leader\n");
        require(parse_roster(good, roster, roster_error) && roster.size() == 2 &&
                    !roster[0].bot && roster[0].name == "Kayo Silva" && roster[0].nation == 2 &&
                    !roster[1].bot && roster[1].team == 1 && roster[1].preset == "De_Ruyter" &&
                    roster[0].repairs == std::array<int, 3>{30, 12, 4} && roster[1].repairs[0] == -1,
                "roster parses players with spaced names");
        std::istringstream with_bot("player\t0\t2\tBasicCutter\tKayo\nbot\t1\t5\tDe_Ruyter\tBot\n");
        require(parse_roster(with_bot, roster, roster_error) && roster.size() == 2 && !roster[0].bot &&
                    roster[1].bot && roster[1].autonomous, "roster takes bot rows beside a captain's");
        const std::string ranked_rows = "player\t0\t4\tBasicCutter\tRanked captain\n"
                                        "player\t1\t3\tBasicCutter\tRanked second\n";
        std::istringstream ranked("#promod-rank 0 11\n#promod-rank 1 2\n" + ranked_rows);
        require(parse_roster(ranked, roster, roster_error) && roster[0].cosmetic_rank == 11 &&
                    roster[1].cosmetic_rank == 2, "roster accepts independent cosmetic ranks");
        naval::CombatTables rank_tables;
        naval::AttributeMap rank_globals;
        std::vector<BattleShip> ranked_ships, ordinary_ships;
        Config rank_config = config;
        rank_config.promod = true;
        require(naval::load_combat_tables(config.combat_data, rank_tables, roster_error) &&
                    naval::load_global_variables(config.database, rank_globals, roster_error) &&
                    build_battle_ships(rank_config, rank_tables, rank_globals, roster, ranked_ships,
                                       roster_error, nullptr, 8) &&
                    build_battle_ships(config, rank_tables, rank_globals, roster, ordinary_ships,
                                       roster_error, nullptr, 8) &&
                    ranked_ships[0].rank == 11 && ranked_ships[1].rank == 2 &&
                    ordinary_ships[0].rank == 0 && ordinary_ships[1].rank == 0 &&
                    ranked_ships[1].autonomous == ordinary_ships[1].autonomous &&
                    ranked_ships[1].loadout.motion.max_speed_mps == ordinary_ships[1].loadout.motion.max_speed_mps &&
                    find_module(ranked_ships[0].loadout, "CREW").base_hp ==
                        find_module(ordinary_ships[0].loadout, "CREW").base_hp,
                "Promod ranks decorate native ships without altering skill, motion or crew; OW ranks unchanged");
        {
            // Promod rows carry no hold: --repair-uses fills the kits with that
            // many full repairs of the hull's own requirement; given stocks stand.
            std::istringstream stocked("player\t0\t2\tDe_Ruyter\tKit captain\n"
                                       "player\t1\t2\tDe_Ruyter\tHold captain\t30,12,4\n");
            std::vector<RosterEntry> kit_roster;
            std::vector<BattleShip> kit_ships;
            Config kit_config = config;
            kit_config.repair_uses = 3;
            bool kits_ok = parse_roster(stocked, kit_roster, roster_error) &&
                build_battle_ships(kit_config, rank_tables, rank_globals, kit_roster, kit_ships, roster_error, nullptr, 0);
            for (const char* kit : {"REPAIR_ARMOR", "REPAIR_SAIL", "REPAIR_CREW"}) {
                const int needed = naval::repair_requirements(kit_ships[0].loadout, kit_ships[0].modifiers, kit);
                kits_ok = kits_ok && needed > 1 && find_module(kit_ships[0].loadout, kit).current_hp == 3.0f * needed;
            }
            kits_ok = kits_ok && find_module(kit_ships[1].loadout, "REPAIR_ARMOR").current_hp == 30.0f &&
                find_module(kit_ships[1].loadout, "REPAIR_CREW").current_hp == 4.0f;
            require(kits_ok, "--repair-uses fills kits without a stock; roster stocks stand");
        }
        for (const char* bad : {"#promod-rank 0 12\n", "#promod-rank 2 1\n",
                               "#promod-rank 0 -1\n", "#promod-rank 0 1\n#promod-rank 0 2\n"}) {
            std::istringstream invalid(std::string(bad) + ranked_rows);
            require(!parse_roster(invalid, roster, roster_error), "roster refuses invalid cosmetic rank metadata");
        }
        std::istringstream personal_fleet(
            "player\t0\t2\tBasicCutter\tKayo Silva\n"
            "fleet\t0\t2\tBasicCutter\tKayo Silva fleet 1\t3,2,1\t28\t-\t2,5\t40,0,3,900\tKayo Silva\n"
            "player\t1\t5\tDe_Ruyter\tFleet leader\n");
        require(parse_roster(personal_fleet, roster, roster_error) && roster.size() == 3 &&
                    roster[1].bot && !roster[1].autonomous && roster[1].fleet_owner == "Kayo Silva" &&
                    roster[1].repairs == std::array<int, 3>{3, 2, 1} && roster[1].crew == 28 &&
                    roster[1].skin == 2 && roster[1].flag == 5 &&
                    roster[1].ammo == std::array<std::int32_t, 4>{40, 0, 3, 900},
                "roster parses an owned, idle personal fleet ship");
        for (const char* bad : {"player\t2\t0\tBasicCutter\tx\n", "bot\t1\t0\tDe_Ruyter\tOnly bots\n",
                                "player\t0\t0\t../etc\tx\n", "player\t0\t999\tBasicCutter\tx\n",
                                "player\t0\t0\tBasicCutter\n", "bot\t1\t0\tDe_Ruyter\t*\n",
                                "player\t0\t0\tBasicCutter\tx\t1,2\n", "player\t0\t0\tBasicCutter\tx\t-1,0,0\n"}) {
            std::istringstream input(bad);
            require(!parse_roster(input, roster, roster_error), "roster rejects malformed line");
        }
        std::ostringstream overfull_text;
        for (std::size_t index = 0; index <= kMaxShipsPerTeam; ++index) {
            overfull_text << "player\t1\t2\tBasicCutter\tCaptain " << index << "\n";
        }
        std::istringstream overfull_input(overfull_text.str());
        require(!parse_roster(overfull_input, roster, roster_error),
                "roster rejects more than 25 ships on a side");
        std::istringstream wildcard_input("player\t0\t0\tTest_Fixture_Ship\t*\n");
        std::istringstream wildcard_open_world("player\t0\t0\tTest_Fixture_Ship\t*\n");
        require(parse_roster(wildcard_open_world, roster, roster_error, true, false),
                "an open-world roster may still use the * development row");
        require(roster_name_accepts("*", "anyone", false) && !roster_name_accepts("*", "anyone", true) &&
                    !names_equal("*", "anyone") && names_equal("kayo silva", "Kayo Silva") &&
                    !names_equal("Kayo", "Kayo Silva") && roster_name_accepts("kayo silva", "Kayo Silva", true) &&
                    !parse_roster(wildcard_input, roster, roster_error, true, true),
                "roster names match case-insensitively; * is a wildcard only in an open-world roster");
        std::vector<BattleShip> layout{fixture_player, fixture_target, fixture_target};
        layout[0].team = 0;
        layout[1].team = 1;
        layout[2].team = 1;
        place_teams(layout, 400.0f);
        require(layout[0].motion.x == 0.0f && layout[1].motion.x == 400.0f &&
                    layout[2].motion.x == 400.0f && layout[1].motion.z == 0.0f &&
                    layout[2].motion.z <= -2.0f * fixture_target.model.hull_length,
                "teams spawn in two lines, ships in a line clear of each other");
        layout[0].bot = layout[1].bot = false;
        layout[2].bot = true;
        place_teams(layout, 400.0f, true);
        require(layout[2].motion.z == 0.0f && layout[0].motion.z == 0.0f &&
                    layout[1].motion.z <= -2.0f * fixture_target.model.hull_length,
                "with --captains-astern a captain starts behind their team's bots");
        place_teams(layout, 400.0f);
        require(layout[1].motion.z == 0.0f && layout[2].motion.z < 0.0f, "without it the line keeps the roster's order");
    }

    {
        // Damage model (server/battle/damage.h) on the vanilla tables.
        naval::CombatTables tables;
        std::string tables_error;
        require(naval::load_combat_tables(config.combat_data, tables, tables_error) &&
                    tables.by_damage_type(naval::kDamageChain) != nullptr &&
                    tables.by_hold_type(0) == tables.by_damage_type(naval::kDamageBall),
                "combat tables load: Ball is hold type 0, Chain exists");
        naval::ShipLoadout gun_ship;
        std::string gun_error;
        require(naval::load_ship_loadout(config.database, "De_Ruyter", gun_ship, gun_error),
                "De_Ruyter loads for the damage fixtures");
        naval::ShipLoadout cutter_probabilities;
        std::string cutter_probability_error;
        require(naval::load_ship_loadout(config.database, "BasicCutter", cutter_probabilities,
                                         cutter_probability_error),
                "BasicCutter loads its own DynamicShip probabilities");
        const naval::ModuleSlot* cutter_powder = naval::find_module(cutter_probabilities, "POWDER");
        const naval::ModuleSlot* cutter_side = naval::find_module(cutter_probabilities, "ARMOR_LEFT");
        require(cutter_powder != nullptr && cutter_side != nullptr &&
                    std::fabs(cutter_powder->hit_probability - 0.001f) < 0.00001f &&
                    std::fabs(cutter_side->crew_hit_probability - 0.01f) < 0.00001f,
                "each hull reads its own powder and crew hit chances from DynamicShip");
        naval::ModuleSlot long24;  // De_Ruyter's middle deck: Cannon 24 pd Medium
        for (auto& module : gun_ship.modules) {
            if (module.slot_name == "DECK_2_LEFT") long24 = module;
        }
        naval::Shot shot;
        shot.cannon = &long24;
        shot.projectile = tables.by_damage_type(naval::kDamageBall);
        shot.distance_m = 0.0f;
        const float point_blank = naval::shot_penetration(tables, shot);
        shot.distance_m = 950.0f;
        const float far = naval::shot_penetration(tables, shot);
        require(point_blank > 150.0f && far < point_blank * 0.6f && far > point_blank * 0.3f,
                "penetration falls over distance (CANNON_PENETRATION_DEGRADATION over km)");

        const naval::ShipModifiers none;
        float base = 0.0f, square = 0.0f, angled = 0.0f;
        naval::armour_thickness(tables, fixture_target.loadout, none, "ARMOR_LEFT", 0.0f, base, square);
        naval::armour_thickness(tables, fixture_target.loadout, none, "ARMOR_LEFT", 75.0f, base, angled);
        require(base > 50.0f && std::fabs(square - base) < 1.0f && angled > base * 4.0f,
                "armour is its thickness square on and far thicker at a glancing angle");

        shot.distance_m = 300.0f;
        naval::Impact side;
        side.slot = "ARMOR_LEFT";
        side.impact_angle_deg = 10.0f;
        naval::ShipLoadout victim = fixture_target.loadout;
        const float side_before = naval::find_module(victim, "ARMOR_LEFT")->current_hp;
        const float structure_before = naval::find_module(victim, "INTERNAL_STRUCTURE")->current_hp;
        const naval::HitResult through = naval::resolve_hit(tables, victim, none, shot, side);
        require(through.penetrated &&
                    naval::find_module(victim, "ARMOR_LEFT")->current_hp < side_before &&
                    naval::find_module(victim, "INTERNAL_STRUCTURE")->current_hp == structure_before,
                "a penetrating ball damages the side, not the structure behind a healthy side");
        naval::find_module(victim, "ARMOR_LEFT")->current_hp = 0.0f;
        naval::resolve_hit(tables, victim, none, shot, side);
        require(naval::find_module(victim, "INTERNAL_STRUCTURE")->current_hp < structure_before,
                "a broken side lets damage through to the structure");

        naval::ShipLoadout healthy = fixture_target.loadout;
        side.impact_angle_deg = 80.0f;
        const naval::HitResult glancing = naval::resolve_hit(tables, healthy, none, shot, side);
        require(!glancing.penetrated && glancing.final_thickness > glancing.penetration,
                "a glancing ball bounces off");

        side.impact_angle_deg = 0.0f;
        shot.projectile = tables.by_damage_type(naval::kDamageCanister);
        const float crew_before = naval::find_module(healthy, "CREW")->current_hp;
        const naval::HitResult grape_full = naval::resolve_hit(tables, healthy, none, shot, side);
        naval::find_module(healthy, "ARMOR_LEFT")->current_hp *= 0.1f;
        const naval::HitResult grape_broken = naval::resolve_hit(tables, healthy, none, shot, side);
        require(!grape_full.penetrated && grape_broken.penetrated &&
                    naval::find_module(healthy, "CREW")->current_hp < crew_before,
                "grape stops at a healthy side and kills crew through a broken one");
        naval::ShipLoadout crew_protected = fixture_target.loadout;
        naval::find_module(crew_protected, "ARMOR_LEFT")->current_hp *= 0.1f;
        const float protected_crew_before = naval::find_module(crew_protected, "CREW")->current_hp;
        const naval::HitResult crew_suppressed =
            naval::resolve_hit(tables, crew_protected, none, shot, side, false);
        require(crew_suppressed.penetrated &&
                    naval::find_module(crew_protected, "CREW")->current_hp == protected_crew_before,
                "a failed DynamicShip crew-hit roll leaves the crew untouched");
        shot.distance_m = 600.0f;
        const naval::HitResult grape_far = naval::resolve_hit(tables, healthy, none, shot, side);
        require(grape_far.total_damage() == 0.0f, "grape is spent beyond its range");

        shot.projectile = tables.by_damage_type(naval::kDamageChain);
        shot.distance_m = 300.0f;
        naval::Impact sail;
        sail.slot = "SAIL";
        naval::ShipLoadout rigged = fixture_target.loadout;
        const naval::HitResult chain = naval::resolve_hit(tables, rigged, none, shot, sail);
        shot.projectile = tables.by_damage_type(naval::kDamageBall);
        const naval::HitResult ball_sail = naval::resolve_hit(tables, rigged, none, shot, sail);
        require(chain.total_damage() > ball_sail.total_damage() && ball_sail.total_damage() > 0.0f,
                "chain tears sails more than ball");

        BattleShip loaded = fixture_target;
        load_deck_ammo(loaded, tables);
        bool all_ball = !loaded.deck_ammo.empty();
        for (const auto* ammo : loaded.deck_ammo) all_ball = all_ball && ammo != nullptr && ammo->index == 0;
        const CannonProfile ball_profile = deck_cannon_profile(loaded, 1);
        loaded.deck_ammo[1] = tables.by_damage_type(naval::kDamageChain);
        const CannonProfile chain_profile = deck_cannon_profile(loaded, 1);
        require(all_ball && chain_profile.speed < ball_profile.speed * 0.95f &&
                    chain_profile.speed > ball_profile.speed * 0.85f,
                "decks spawn with Ball; chain flies at its trajectory record's 0.9 firepower");

        // Rigging (G3): sails split the SAIL module, sections read the MAST
        // module, a falling lower section takes the mast above and its sails.
        BattleShip rigged_ship = fixture_target;
        float sail_total = 0.0f;
        for (float hp : rigged_ship.sail_hp) sail_total += hp;
        const naval::ModuleSlot* sail_module = naval::find_module(rigged_ship.loadout, "SAIL");
        int main_bottom = -1;
        for (std::size_t i = 0; i < rigged_ship.model.sections.size(); ++i) {
            if (rigged_ship.model.sections[i].collider == "Section_002_001") main_bottom = static_cast<int>(i);
        }
        require(rigged_ship.model.sails.size() == 20 && sail_module != nullptr &&
                    std::fabs(sail_total - sail_module->current_hp) < 1.0f && main_bottom >= 0 &&
                    rigged_ship.section_hp[main_bottom] == 804.0f,
                "De_Ruyter: 20 sails share the SAIL module, the main mast's bottom section has 804 HP");
        const float sails_before = sail_module != nullptr ? sail_module->current_hp : 0.0f;
        std::vector<int> lost_sails;
        const auto fallen = fell_section(rigged_ship, main_bottom, lost_sails);
        const std::vector<float> health = mast_health(rigged_ship);
        require(fallen.size() == 3 && lost_sails.size() >= 4 &&
                    naval::find_module(rigged_ship.loadout, "SAIL")->current_hp < sails_before &&
                    *std::min_element(health.begin(), health.end()) == 0.0f,
                "the main mast falls whole and its sails go with it");
        require(make_sail_hp_context(3, 2, 10.0f, 20.0f, true, 1).size() == 14 &&
                    make_sail_hp_context(3, 2, 10.0f, 20.0f, false, 2).size() == 10 &&
                    make_sail_hp_context(3, 2, 10.0f, 20.0f, true, 1)[0] == (3 | (2 << 4)) &&
                    make_mast_hp_context(2, 1, 5.0f).size() == 5,
                "SYNC_SAIL_HP / SYNC_MAST_HP layouts");

        // Flooding (G4) on the De_Ruyter's own hull, pump and globals.
        naval::AttributeMap globals;
        std::string globals_error;
        require(naval::load_global_variables(config.database, globals, globals_error),
                "GlobalVariables load");
        const naval::FloodingParams flood = naval::flooding_params(fixture_target.loadout, none, globals);
        require(flood.board_flow[naval::kBoardLeft] > 0.0f && flood.hole_size > 0.0f &&
                    flood.leaks_limit > 0.0f && flood.pump_bailing > 0.0f && flood.max_draft > 0.0f,
                "flooding parameters come from the hull, pump and GlobalVariables");
        naval::FloodingState water_state;
        std::mt19937 holes(3);
        require(naval::open_hole(water_state, flood, naval::kBoardLeft, 2.0f, 0.0f, holes) &&
                    water_state.board_holes[naval::kBoardLeft] == 1 && water_state.leaks.empty(),
                "a hole above the waterline is counted but does not leak");
        for (int i = 0; i < 40; ++i) naval::open_hole(water_state, flood, naval::kBoardLeft, -1.0f, 0.0f, holes);
        float leak_total = 0.0f;
        for (const auto& leak : water_state.leaks) leak_total += leak.size;
        require(!water_state.leaks.empty() && leak_total <= flood.leaks_limit + 1e-3f,
                "holes below the waterline leak, up to SHIP_TOTAL_LEAKS_SIZE_LIMIT");
        naval::ShipLoadout flooding_ship = fixture_target.loadout;
        bool sank = false;
        float seconds = 0.0f;
        for (; seconds < 3600.0f && !sank; seconds += 0.05f) {
            sank = naval::step_flooding(water_state, flood, flooding_ship, 0.05f);
        }
        naval::FloodingState pumped;
        pumped.leaks = {{naval::kBoardLeft, flood.hole_size}, {naval::kBoardRight, flood.hole_size}};
        naval::ShipLoadout pumped_ship = fixture_target.loadout;
        bool pumped_sank = false;
        for (int step = 0; step < 20 * 600 && !pumped_sank; ++step) {
            pumped_sank = naval::step_flooding(pumped, flood, pumped_ship, 0.05f);
        }
        require(!pumped_sank && pumped.water == 0.0f, "a working pump keeps up with two leaks");
        require(sank, "a holed hull fills and sinks");
        {
            // Upper speed to the hold depth, held for sinkingCooldown, then
            // the lower speed; a battle-end hold never runs out.
            naval::FloodingParams sinking = flood;
            sinking.hold_depth = wreck_hold_depth(fixture_target);
            naval::FloodingState wreck = water_state;
            const float room = sinking.hold_depth - wreck.water * sinking.max_draft;
            float to_hold = 0.0f;
            for (; to_hold < 3600.0f && !wreck.reached_hold; to_hold += 0.05f) {
                naval::step_flooding(wreck, sinking, flooding_ship, 0.05f);
            }
            naval::FloodingState kept = wreck;
            kept.hold_forever = true;
            for (int step = 0; step < 20 * 1700; ++step) naval::step_flooding(wreck, sinking, flooding_ship, 0.05f);
            const float held_draft = naval::flooding_draft(wreck, sinking);
            for (int step = 0; step < 20 * 200; ++step) {
                naval::step_flooding(wreck, sinking, flooding_ship, 0.05f);
                naval::step_flooding(kept, sinking, flooding_ship, 0.05f);
            }
            require(room > 0.0f && std::fabs(to_hold - room / sinking.sinking_speed_upper) < 0.2f &&
                        std::fabs(held_draft - sinking.hold_depth) < 1e-3f &&
                        naval::flooding_draft(wreck, sinking) > sinking.hold_depth + 10.0f &&
                        std::fabs(naval::flooding_draft(kept, sinking) - sinking.hold_depth) < 1e-3f,
                    "a wreck sinks at the upper speed, holds at the inspect depth, then goes down");
            LogLine() << "Wreck sinking: " << to_hold << " s to the hold depth " << sinking.hold_depth << " m\n";
        }
        {
            // No empty leaks at SHIP_TOTAL_LEAKS_SIZE_LIMIT; heel
            // leaks follow GLOBAL_LEAK_CHANCE_BY_HEEL (none below 4.25 deg);
            // an unmanned pump does not bail.
            naval::FloodingParams capped = flood;
            capped.hole_probability = 1.0f;
            capped.leaks_limit = capped.hole_size;
            naval::FloodingState full;
            std::mt19937 rolls(7);
            const bool first_leak = naval::open_hole(full, capped, naval::kBoardLeft, -1.0f, 0.0f, rolls);
            const bool over_cap = naval::open_hole(full, capped, naval::kBoardLeft, -1.0f, 0.0f, rolls);
            naval::FloodingParams heel = flood;
            heel.heel_leak_curve = {{0.0f, 0.0f, 0.0f, 0.0f}, {4.25f, 0.0f, 0.0f, 0.0f}, {5.0f, 0.5f, 0.0f, 0.0f},
                                    {15.0f, 0.5f, 0.0f, 0.0f}};
            naval::FloodingState upright, heeled;
            int upright_leaks = 0, heeled_leaks = 0;
            for (int step = 0; step < 200; ++step) {
                upright_leaks += naval::roll_heel_leak(upright, heel, naval::kBoardLeft, 3.0f, 0.05f, 1.0f, rolls);
                heeled_leaks += naval::roll_heel_leak(heeled, heel, naval::kBoardLeft, -10.0f, 0.05f, 1.0f, rolls);
            }
            naval::FloodingState manned, unmanned;
            manned.water = unmanned.water = 0.5f;
            naval::step_flooding(manned, flood, flooding_ship, 1.0f, 0.0f, nullptr, 0.0f, 1.0f);
            naval::step_flooding(unmanned, flood, flooding_ship, 1.0f, 0.0f, nullptr, 0.0f, 0.0f);
            require(first_leak && !over_cap && full.leaks.size() == 1 &&
                        full.underwater_holes[naval::kBoardLeft] == 1 && upright_leaks == 0 &&
                        heeled_leaks > 0 && (flood.pump_bailing <= 0.0f || manned.water < unmanned.water),
                    "leaks stop at the size limit, heel leaks need 5 deg, pumps need their crew");
        }
        {
            // Fire (fire.h): grows untouched, the crew fight it only after the
            // threshold, the magazine goes once the fire covers it.
            naval::FireParams params = naval::fire_params(fixture_target.loadout, none, globals);
            params.powder = {{0.0f, 0.0f, 5.0f}, {0.0f, 1.0f, 5.0f}};
            params.powder_centre = {0.0f, 0.5f, 5.0f};
            std::mt19937 rolls(3);
            const float intact = naval::fire_ignition_chance(params, 0.07f, 1.0f, naval::kBoardLeft);
            const float battered = naval::fire_ignition_chance(params, 0.07f, 0.05f, naval::kBoardLeft);
            naval::FireState fought;
            naval::ignite(fought, params, {0.0f, 0.0f, 0.0f}, naval::kBoardLeft, 1);
            float fought_for = 0.0f;
            while (fought.burning && fought_for < 120.0f) {
                naval::step_fire(fought, params, 0.77f, 0.05f, 0.0f, rolls);
                fought_for += 0.05f;
            }
            naval::FireState left;
            naval::ignite(left, params, {0.0f, 0.0f, 0.0f}, naval::kBoardLeft, 1);
            float until_explosion = 0.0f;
            bool shocked = false;
            while (!left.exploded && until_explosion < 600.0f) {
                naval::step_fire(left, params, 0.07f, 0.05f, 1.0f, rolls);
                shocked = shocked || naval::fire_critical(left, params) == 2;
                until_explosion += 0.05f;
            }
            require(params.increase_rate > 0.0f && params.spread_distance > 0.0f && params.fight_delay > 0.0f &&
                        intact > 0.0f && battered > intact && fought_for > params.fight_delay &&
                        fought_for < params.fight_delay + 10.0f && !fought.exploded && left.exploded &&
                        until_explosion > 40.0f && until_explosion < 120.0f && !shocked,
                    "fires grow, are put out once the crew reach them, and blow the magazine when left");
            // Spread and blast geometry: a hull 40 m long, 10 m wide, 12 m
            // tall with 6 m above the water.
            const naval::HullContact alongside = naval::nearest_hull_point({-8.0f, 0.0f, 3.0f}, 40.0f, 10.0f, 12.0f, 6.0f);
            const naval::HullContact ahead = naval::nearest_hull_point({0.0f, 2.0f, 30.0f}, 40.0f, 10.0f, 12.0f, 6.0f);
            const naval::HullContact within = naval::nearest_hull_point({1.0f, 1.0f, 1.0f}, 40.0f, 10.0f, 12.0f, 6.0f);
            require(std::fabs(alongside.distance - 3.0f) < 1e-4f && alongside.board == naval::kBoardLeft &&
                        std::fabs(ahead.distance - 10.0f) < 1e-4f && ahead.board == naval::kBoardFront &&
                        within.distance == 0.0f && naval::blast_falloff(0.0f, 100.0f) == 1.0f &&
                        std::fabs(naval::blast_falloff(40.0f, 100.0f) - 0.36f) < 1e-4f &&
                        naval::blast_falloff(100.0f, 100.0f) == 0.0f && naval::fire_spread_chance(5.0f, 5.0f) == 0.0f &&
                        naval::fire_spread_chance(0.0f, 5.0f) > naval::fire_spread_chance(2.5f, 5.0f),
                    "a blast fades as (1 - d/R)^2 from the facing board; fire spreads only within its radius");
            LogLine() << "Fire: fought out after " << fought_for << " s; left alone, the magazine (5 m) goes after "
                      << until_explosion << " s\n";
        }
        {
            // Deck flooding in world space: afloat, no deck; settled 10 m
            // deeper, every broadside deck and never a chaser.
            naval::WaterSim calm(naval::battle_ocean_params());
            BattleShip afloat = fixture_target;
            afloat.motion = naval::ShipMotion{};
            const std::uint32_t dry_mask = flooded_decks_in_world(afloat, calm);
            afloat.motion.y = -10.0f;
            const std::uint32_t deep_mask = flooded_decks_in_world(afloat, calm);
            bool broadsides = true, chasers_dry = true;
            for (std::size_t deck = 0; deck < afloat.model.decks.size(); ++deck) {
                const bool armed = armed_deck_module(afloat, afloat.model.decks[deck]) != nullptr &&
                    !afloat.model.decks[deck].cannons.empty();
                const bool flooded = (deep_mask & (std::uint32_t{1} << deck)) != 0;
                const auto side = afloat.model.decks[deck].side;
                if ((side == 1 || side == 2) && armed && !flooded) broadsides = false;
                if (side != 1 && side != 2 && flooded) chasers_dry = false;
            }
            require(dry_mask == 0 && deep_mask != 0 && broadsides && chasers_dry,
                    "decks flood only below the sea in world space, broadsides only (CheckDecksFlooding)");
        }
        naval::FloodingState dry;
        naval::find_module(flooding_ship, "INTERNAL_STRUCTURE")->current_hp = 0.0f;
        require(naval::step_flooding(dry, flood, flooding_ship, 0.05f), "a ship with no structure sinks");
        require(make_holes_context(water_state).size() == 8, "SHIP_SINKING carries four boards' holes");
        naval::FloodingState holed;
        holed.board_holes[naval::kBoardLeft] = 3;
        holed.underwater_holes[naval::kBoardLeft] = 2;
        require(make_holes_context(holed) == std::vector<unsigned char>{0, 0, 0, 0, 0, 2, 0, 0},
                "the Leaks panel counts the holes under water only");

        // Crew (G5): who mans what, the focus message, Survival patching leaks.
        BattleShip crewed = fixture_target;
        prepare_ship(crewed, tables, globals);
        const naval::ModuleSlot* sailing_skill = naval::find_module(crewed.loadout, "CREW_SKILL_1");
        const naval::ModuleSlot* gunnery_skill = naval::find_module(crewed.loadout, "CREW_SKILL_2");
        const naval::ModuleSlot* survival_skill = naval::find_module(crewed.loadout, "CREW_SKILL_3");
        require(crewed.crew_focus == (1u | 2u) && sailing_skill != nullptr && gunnery_skill != nullptr &&
                    survival_skill != nullptr && sailing_skill->current_hp == sailing_skill->base_hp &&
                    gunnery_skill->current_hp == gunnery_skill->base_hp && survival_skill->current_hp == 0.0f,
                "Sailing and Gunnery are enabled at battle spawn; Survival remains opt-in");
        const CrewShares full = crew_shares(crewed);
        naval::find_module(crewed.loadout, "CREW")->current_hp = 250.0f;
        crewed.crew_focus = 2u;
        const CrewShares gunnery = crew_shares(crewed);
        crewed.crew_focus = 1u;
        const CrewShares sailing = crew_shares(crewed);
        crewed.crew_focus = 0u;
        const CrewShares even = crew_shares(crewed);
        require(full.guns == full.sails && full.guns > 0.0f && gunnery.guns > even.guns &&
                    sailing.sails == 1.0f && sailing.guns < even.guns && even.guns == even.sails &&
                    even.guns < 1.0f,
                "a short crew mans guns or sails first by its focus, else both alike");
        BattleShip stood_down = fixture_target;
        prepare_ship(stood_down, tables, globals);
        naval::find_module(stood_down.loadout, "CREW")->current_hp = 1.0f;
        int stopped_side = -1;
        std::size_t stopped_deck = stood_down.model.decks.size();
        for (std::size_t deck = 0; deck < stood_down.model.decks.size() && deck < 16; ++deck) {
            const unsigned char side = stood_down.model.decks[deck].side;
            if ((side == 1 || side == 2) && armed_deck_module(stood_down, stood_down.model.decks[deck]) != nullptr &&
                !stood_down.model.decks[deck].cannons.empty()) {
                stopped_side = side;
                stopped_deck = deck;
                break;
            }
        }
        const CrewShares both_broadsides = crew_shares(stood_down);
        std::uint16_t stopped_mask = std::numeric_limits<std::uint16_t>::max();
        for (std::size_t deck = 0; deck < stood_down.model.decks.size() && deck < 16; ++deck) {
            if (stood_down.model.decks[deck].side == stopped_side) {
                stopped_mask &= static_cast<std::uint16_t>(~(std::uint16_t{1} << deck));
            }
        }
        stood_down.reload_until[stopped_deck][0] = 80.0f;
        set_reloading_decks_mask(stood_down, stopped_mask, 50.0f);
        const CrewShares one_broadside = crew_shares(stood_down);
        const float paused_clock = deck_reload_clock(stood_down, stopped_deck, 70.0f);
        set_reloading_decks_mask(stood_down, std::numeric_limits<std::uint16_t>::max(), 90.0f);
        require(stopped_side >= 0 && stopped_deck < stood_down.model.decks.size() &&
                    one_broadside.guns > both_broadsides.guns && paused_clock == 50.0f &&
                    deck_reload_enabled(stood_down, stopped_deck) &&
                    stood_down.reload_until[stopped_deck][0] == 120.0f,
                "F5 stands down one broadside, pauses its reload and reallocates its gun crews");
        {
            // Reload shock pauses every deck's reload (loaded guns still
            // fire); with a deck already stood down, nothing counts twice.
            BattleShip shocked = stood_down;
            reset_cannon_reloads(shocked);
            std::size_t other_deck = stopped_deck;
            for (std::size_t deck = 0; deck < shocked.model.decks.size() && deck < 16; ++deck) {
                const unsigned char side = shocked.model.decks[deck].side;
                if ((side == 1 || side == 2) && side != stopped_side && !shocked.model.decks[deck].cannons.empty()) {
                    other_deck = deck;
                    break;
                }
            }
            shocked.reload_until[stopped_deck][0] = 30.0f;
            if (other_deck != stopped_deck) shocked.reload_until[other_deck][0] = 30.0f;
            set_reloading_decks_mask(shocked, stopped_mask, 5.0f);   // stood down at 5
            shocked.armor_shock_until = 25.0f;                        // shock 10..25
            update_reload_freeze(shocked, 10.0f);
            const float shocked_clock = deck_reload_clock(shocked, other_deck, 20.0f);
            shocked.armor_shock_until = 0.0f;
            update_reload_freeze(shocked, 25.0f);
            const float other_after = shocked.reload_until[other_deck][0];
            set_reloading_decks_mask(shocked, std::numeric_limits<std::uint16_t>::max(), 40.0f);
            require(other_deck != stopped_deck && (shocked_clock == 10.0f && other_after == 45.0f &&
                        shocked.reload_until[stopped_deck][0] == 65.0f &&
                        deck_reload_clock(shocked, other_deck, 50.0f) == 50.0f),
                    "reload shock pauses reloading on every deck; a stand-down overlapping it counts once");
        }
        {
            // Rare and short: a quarter of the side in a rolling
            // window, and the window forgets old hits.
            const ReloadShockRule rule;
            std::vector<std::pair<float, float>> hits;
            const bool first = reload_shock_from_hit(hits, 1000.0f, 100.0f, 0.0f, rule);
            const bool second = reload_shock_from_hit(hits, 1000.0f, 100.0f, 1.0f, rule);
            const bool third = reload_shock_from_hit(hits, 1000.0f, 100.0f, 2.0f, rule);
            std::vector<std::pair<float, float>> spread;
            const bool spread_shock = reload_shock_from_hit(spread, 1000.0f, 100.0f, 0.0f, rule) ||
                                      reload_shock_from_hit(spread, 1000.0f, 100.0f, 6.0f, rule) ||
                                      reload_shock_from_hit(spread, 1000.0f, 100.0f, 7.0f, rule);
            BattleShip crew_shocked = stood_down;
            reset_cannon_reloads(crew_shocked);
            crew_shocked.reload_until[stopped_deck][0] = 30.0f;
            set_reloading_decks_mask(crew_shocked, std::numeric_limits<std::uint16_t>::max(), 0.0f);
            crew_shocked.crew_shock_until = 20.0f;
            update_reload_freeze(crew_shocked, 10.0f);
            crew_shocked.crew_shock_until = 0.0f;
            update_reload_freeze(crew_shocked, 20.0f);
            require(!first && !second && third && hits.empty() && !spread_shock &&
                        crew_shocked.reload_until[stopped_deck][0] == 40.0f,
                    "reload shock needs a quarter of one side inside a rolling 5 s; crew shock pauses reloads too");
        }
        require(make_reloading_decks_mask_context(0xa55au) == std::vector<unsigned char>{0x5a, 0xa5},
                "F5 echoes the little-endian reloading-deck mask the client needs to toggle again");
        require(make_crew_focus_context(2u) == std::vector<unsigned char>{2, 1, 1, 0} &&
                    make_crew_focus_context(4u) == std::vector<unsigned char>{1, 1, 3, 0} &&
                    make_crew_focus_context(1u | 2u | 8u) == std::vector<unsigned char>{2, 2, 1, 3},
                "SET_CREW_SKILL_STATE marks each active focus on its own");
        const float no_patch = naval::ship_attribute_or(crewed.loadout, crewed.modifiers, "HOLE_DECREASE_RATE", 0.0f);
        naval::ModuleSlot* survival = naval::find_module(crewed.loadout, "CREW_SKILL_3");
        if (survival != nullptr) survival->current_hp = survival->base_hp;
        const float patch = naval::ship_attribute_or(crewed.loadout, crewed.modifiers, "HOLE_DECREASE_RATE", 0.0f);
        naval::FloodingState patched;
        patched.leaks = {{naval::kBoardLeft, 0.5f}};
        patched.underwater_holes[naval::kBoardLeft] = 1;
        bool closed = false;
        for (int step = 0; step < 20 * 600 && patched.leaks.size() == 1; ++step) {
            naval::step_flooding(patched, flood, crewed.loadout, 0.05f, patch, &closed);
        }
        require(no_patch < 1e-4f && patch > 0.0f && closed && patched.underwater_holes[naval::kBoardLeft] == 0,
                "the Survival focus patches leaks (HOLE_DECREASE_RATE)");
        {
            // An Endymion's leak, Survival on: 2 min 37 s from the data
            // alone, about a minute at the shipped ruleset's 2.5 and full
            // speed, about twenty seconds stopped (3 times faster).
            BattleShip endymion;
            std::string why;
            require(naval::load_ship_loadout(config.database, "Endymion", endymion.loadout, why) &&
                        naval::load_loadout_model(config.ship_data, endymion.loadout, endymion.model, why),
                    "the Endymion loads for the leak times");
            endymion.destroyed.resize(endymion.model.decks.size());
            prepare_ship(endymion, tables, globals);
            Config sailing_rules = config;
            sailing_rules.nostalgia_sailing = true;
            BattleShip diana = endymion;
            endymion.loadout.motion.max_roll_angle = diana.loadout.motion.max_roll_angle = 37.0f;
            apply_promod_heel_limits(sailing_rules, "Endymion", endymion);
            apply_promod_heel_limits(sailing_rules, "Diana", diana);
            require(endymion.loadout.motion.max_roll_angle == 20.0f && diana.loadout.motion.max_roll_angle == 37.0f,
                    "the Endymion heels like the other big frigates, and no other hull is touched");
            const naval::FloodingParams hull = naval::flooding_params(endymion.loadout, endymion.modifiers, globals);
            const auto seconds_to_close = [&](unsigned focus, float speed, float scale, float stopped) {
                endymion.crew_focus = focus;
                sync_crew_skills(endymion);
                const float rate = std::max(0.0f, naval::ship_attribute_or(
                    endymion.loadout, endymion.modifiers, "HOLE_DECREASE_RATE", 0.0f)) *
                    naval::leak_repair_factor(speed, 10.0f, scale, stopped);
                naval::FloodingState leaking;
                leaking.leaks = {{naval::kBoardLeft, hull.hole_size}};
                int step = 0;
                while (!leaking.leaks.empty() && step < 20 * 600)
                    naval::step_flooding(leaking, hull, endymion.loadout, 0.05f, rate), ++step;
                return static_cast<float>(step) * 0.05f;
            };
            const float data = seconds_to_close(7u, 10.0f, 1.0f, 1.0f);
            const float sailing = seconds_to_close(7u, 10.0f, 2.5f, 3.0f);
            const float half_way = seconds_to_close(7u, 5.0f, 2.5f, 3.0f);
            const float stopped = seconds_to_close(7u, 0.0f, 2.5f, 3.0f);
            const float astern = seconds_to_close(7u, -10.0f, 2.5f, 3.0f);
            std::cout << "Leak times (Endymion): data " << data << " s, sailing " << sailing << " s, half speed "
                      << half_way << " s, stopped " << stopped << " s\n";
            require(data > 150.0f && data < 165.0f && sailing > 58.0f && sailing < 68.0f && stopped > 18.0f &&
                        stopped < 24.0f && half_way > stopped && half_way < sailing &&
                        std::fabs(astern - sailing) < 0.1f && seconds_to_close(3u, 0.0f, 2.5f, 3.0f) >= 599.0f,
                    "Survival closes a leak faster the less way is on, and nothing closes without it");
            endymion.flooding.water = 0.25f;
            const naval::ModuleSlot* whole = naval::find_module(endymion.loadout, "STRUCTURE");
            const naval::ShipLoadout gauge = with_water_gauge(endymion);
            const naval::ModuleSlot* shown_hull = naval::find_module(gauge, "STRUCTURE");
            endymion.flooding.water = 1.0f;
            const float brim = naval::find_module(with_water_gauge(endymion), "STRUCTURE")->current_hp;
            endymion.flooding.sunk = true;
            require(whole->current_hp == whole->base_hp && whole->base_hp > 0.0f &&
                        std::fabs(shown_hull->current_hp / shown_hull->base_hp - 0.75f) < 1e-4f && brim > 0.0f &&
                        naval::find_module(with_water_gauge(endymion), "STRUCTURE")->current_hp == 0.0f,
                    "the compass water gauge follows the water, and the hull itself stays whole");
        }

        // Repairs (G6): the shared RepairManager rules on the De_Ruyter.
        naval::ShipLoadout damaged = fixture_target.loadout;
        naval::find_module(damaged, "ARMOR_LEFT")->current_hp = 1000.0f;
        naval::find_module(damaged, "REPAIR_ARMOR")->current_hp = 100.0f;
        const int hull_items = naval::repair_requirements(damaged, none, "REPAIR_ARMOR");
        naval::RepairState repairs;
        require(hull_items == 25 && naval::start_repair(repairs, damaged, none, globals, "ARMOR_LEFT", "REPAIR_ARMOR") &&
                    !naval::start_repair(repairs, damaged, none, globals, "ARMOR_RIGHT", "REPAIR_ARMOR") &&
                    naval::use_kit(damaged, none, "REPAIR_ARMOR") &&
                    naval::find_module(damaged, "REPAIR_ARMOR")->current_hp == 75.0f &&
                    naval::repair_status(repairs) == naval::kRepairHull,
                "a hull repair uses 25 items (side HP x 50 % / 100) and starts only on damaged sides");
        bool finished = false;
        float repair_seconds = 0.0f;
        while (!finished && repair_seconds < 600.0f) {
            naval::update_repairs(repairs, damaged, 0.05f, finished);
            repair_seconds += 0.05f;
        }
        const float side_base = naval::find_module(damaged, "ARMOR_LEFT")->base_hp;
        require(finished && std::fabs(naval::find_module(damaged, "ARMOR_LEFT")->current_hp - (1000.0f + side_base * 0.5f)) < 2.0f &&
                    repair_seconds > 119.0f && repair_seconds < 126.0f,
                "it restores half the side over the side's REPAIR_MODULE_TIME (120 s)");
        naval::find_module(damaged, "REPAIR_ARMOR")->current_hp = 5.0f;
        naval::find_module(damaged, "ARMOR_LEFT")->current_hp = 1000.0f;
        naval::RepairState partial;
        naval::start_repair(partial, damaged, none, globals, "ARMOR_LEFT", "REPAIR_ARMOR");
        require(std::fabs(partial.timers.front().left - side_base * 0.5f * 5.0f / 25.0f) < 1.0f,
                "a kit short of items repairs proportionally less");
        naval::find_module(damaged, "CREW")->current_hp = 300.0f;
        naval::find_module(damaged, "REPAIR_CREW")->current_hp = 999.0f;
        naval::RepairState rum;
        naval::start_repair(rum, damaged, none, globals, "CREW", "REPAIR_CREW", 1.0f, 320.0f);
        for (int step = 0; step < 20 * 200; ++step) naval::update_repairs(rum, damaged, 0.05f, finished);
        require(naval::find_module(damaged, "CREW")->current_hp == 320.0f, "rum restores crew only up to the crew at the start");
        naval::find_module(damaged, "RUDDER")->current_hp = 0.0f;
        naval::RepairState auto_repair;
        require(naval::add_damaged_module(auto_repair, damaged, none, "RUDDER"), "a destroyed rudder starts recovering on its own");
        for (int step = 0; step < 20 * 41; ++step) naval::update_repairs(auto_repair, damaged, 0.05f, finished);
        require(naval::find_module(damaged, "RUDDER")->current_hp == naval::find_module(damaged, "RUDDER")->base_hp / 2.0f,
                "it comes back to half after its REPAIR_MODULE_TIME");

        // Ramming (G7): a hole above GLOBAL_SHIP_RAM_MIN_HOLE_SPEED_KNOTS.
        naval::FloodingState rammed;
        require(flood.ram_min_knots > 0.0f && !naval::open_ram_hole(rammed, flood, naval::kBoardLeft, flood.ram_min_knots - 1.0f) &&
                    naval::open_ram_hole(rammed, flood, naval::kBoardLeft, flood.ram_min_knots + 1.0f) &&
                    rammed.leaks.size() == 1 && rammed.leaks.front().ram &&
                    rammed.underwater_holes[naval::kBoardLeft] == 1,
                "a collision holes the struck board only above the minimum ram speed");
        std::vector<BattleShip> colliding{fixture_player, fixture_target};
        colliding[0].motion = naval::ShipMotion{};
        colliding[1].motion = naval::ShipMotion{};
        colliding[1].motion.x = 5.0f;
        colliding[0].motion.heading_deg = 90.0f;  // sailing +X, into the other's port side
        colliding[0].motion.speed_mps = 4.0f;
        std::vector<ContactEvent> rams;
        resolve_ship_contacts(colliding, &rams);
        require(rams.size() == 1 && rams.front().closing_mps > 3.0f,
                "a contact reports how fast the hulls closed");


        // Bot captain pieces (G8).
        BattleShip captain = fixture_target;
        prepare_ship(captain, tables, globals);
        const float upwind = 225.0f;  // the wind blows towards 45
        const float beat = best_heading(captain, upwind, 45.0f);
        const float off_wind = std::fabs(wrap180(beat - upwind));
        require(off_wind >= 45.0f && off_wind <= 100.0f,
                "a bot beats to windward instead of sailing into the wind");
        require(std::fabs(wrap180(best_heading(captain, 45.0f, 45.0f) - 45.0f)) <= 20.0f,
                "a bot runs straight downwind when that is where it wants to go");
        const float range = bot_fighting_range(captain);
        const auto bot_fire = make_bot_fire_context(captain, 1, 3.0f, 300.0f, 10.0f);
        ReceivedShipEvent bot_event;
        bot_event.valid = true;
        bot_event.event_type = kEventFire;
        bot_event.context = bot_fire.data();
        bot_event.context_length = bot_fire.size();
        std::vector<unsigned char> accepted_bot_fire;
        require(range >= 150.0f && range <= 450.0f && bot_fire.size() == kShipFireMessageBytes &&
                    make_authoritative_fire_context(bot_event, accepted_bot_fire) &&
                    !select_fired_cannons(captain, accepted_bot_fire, 3.0f).empty(),
                "a bot's FIRE is an ordinary ShipFireMessage that passes the server's checks");
        const auto readiness = side_readiness(captain, 1, 0.0f);
        require(readiness.second > 0 && readiness.first == readiness.second, "a fresh bot has every gun loaded");

        // Bot gunnery end to end: the bot's planned FIRE, every
        // bullet planned, launched and flown as the server does, against a
        // moving De_Ruyter; the previous aim alongside.
        {
            struct Case {
                const char* name;
                float x, z, heading, speed, turn;
            };
            const Case cases[] = {
                {"passing 500 m on opposite courses", 500.0f, 0.0f, 180.0f, 6.0f, 0.0f},
                {"overtaking 600 m off", 600.0f, -100.0f, 0.0f, 8.0f, 0.0f},
                {"turning away 450 m off", 450.0f, 0.0f, 180.0f, 7.0f, -3.0f},
                {"beating 900 m off", 900.0f, 0.0f, 150.0f, 5.0f, 0.0f},
            };
            BattleShip shooter = captain;
            shooter.motion = naval::ShipMotion{};
            shooter.motion.speed_mps = 6.0f;
            for (const Case& test : cases) {
                BattleShip enemy = fixture_target;
                enemy.motion = naval::ShipMotion{};
                enemy.motion.x = test.x;
                enemy.motion.z = test.z;
                enemy.motion.heading_deg = test.heading;
                enemy.motion.speed_mps = test.speed;
                enemy.motion.final_turn_speed_deg = test.turn;
                const BotShot shot = plan_bot_shot(shooter, shooter.motion, 1, enemy);
                // The enemy on its present course and turn stands in for the
                // battle's lookahead (fire_hit_fraction flies it the same way).
                const auto course = [&](float seconds) {
                    naval::ShipMotion ahead = enemy.motion;
                    const PredictedPose pose = predict_pose(enemy.motion, seconds, true);
                    ahead.x = pose.x;
                    ahead.z = pose.z;
                    ahead.heading_deg = pose.heading;
                    return ahead;
                };
                const BotAim resolved = resolve_bot_aim(shooter, 1, enemy.motion, course, 0.0f, 0.0f);
                const auto aimed =
                    make_bot_fire_context(shooter, 1, 0.0f, resolved.distance, resolved.angle, shot.distribution);
                const auto previous = previous_bot_fire(shooter, enemy, 1);
                auto other_roll = aimed;
                other_roll[kShipFireDistributionOffset] = shot.distribution == kFireDistributionRollingFront
                    ? kFireDistributionRollingBack
                    : kFireDistributionRollingFront;
                float now = 0.0f, before = 0.0f, rolled = 0.0f;
                for (unsigned seed = 1; seed <= 12; ++seed) {
                    std::mt19937 random_now(seed), random_before(seed), random_rolled(seed);
                    now += fire_hit_fraction(shooter, enemy, aimed, random_now) / 12.0f;
                    before += fire_hit_fraction(shooter, enemy, previous, random_before) / 12.0f;
                    rolled += fire_hit_fraction(shooter, enemy, other_roll, random_rolled) / 12.0f;
                }
                LogLine() << "Bot aim, " << test.name << ": " << std::lround(now * 100.0f) << "% of shells strike (was "
                          << std::lround(before * 100.0f) << "%; other roll " << std::lround(rolled * 100.0f)
                          << "%), zone " << resolved.distance
                          << " m, flight " << resolved.flight << " s\n";
                require(shot.valid && shot.in_arc && resolved.valid && now + 0.05f >= before,
                        "the server's bot aim strikes an enemy on its course at least as often as a plain lead");
            }
            BattleShip enemy = fixture_target;
            enemy.motion = naval::ShipMotion{};
            enemy.motion.x = 300.0f;
            const BotShot near = plan_bot_shot(shooter, shooter.motion, 1, enemy);
            const auto here = [&](float) { return enemy.motion; };
            const BotAim exact = resolve_bot_aim(shooter, 1, enemy.motion, here, 0.0f, 0.0f);
            const BotAim longer = resolve_bot_aim(shooter, 1, enemy.motion, here, 20.0f, 0.0f);
            enemy.motion.x = 5000.0f;
            const BotShot beyond = plan_bot_shot(shooter, shooter.motion, 1, enemy);
            require(near.fires && longer.distance > exact.distance + 15.0f && !beyond.fires && near.reach > 1000.0f,
                    "a bot fires in range and not past its guns' reach, and an error long lays the shot longer");
            const SideBattery bow = side_battery(shooter, 0);
            if (bow.deck >= 0) {
                enemy.motion.x = 0.0f;
                enemy.motion.z = 400.0f;
                enemy.motion.heading_deg = 90.0f;
                const BotShot chaser = plan_bot_shot(shooter, shooter.motion, 0, enemy);
                const BotAim laid = resolve_bot_aim(shooter, 0, enemy.motion, [&](float) { return enemy.motion; },
                                                    0.0f, 0.0f);
                std::mt19937 random(7);
                const float struck = fire_hit_fraction(
                    shooter, enemy, make_bot_fire_context(shooter, 0, 0.0f, laid.distance, laid.angle), random);
                LogLine() << "Bot aim, bow chaser 400 m ahead: " << std::lround(struck * 100.0f)
                          << "% of shells strike, angle " << laid.angle << "\n";
                require(chaser.in_arc && std::fabs(laid.angle) < 1.0f && struck > 0.0f,
                        "a bow chaser aims dead ahead from its own place at the bow");
            }
        }

        // Battle setup: crew from the roster, the open-world
        // battle timer, no random broadside.
        std::vector<RosterEntry> crewed_roster;
        std::string crewed_error;
        std::istringstream crewed_input("player\t0\t2\tBasicCutter\tKayo\t-\t812\nplayer\t1\t5\tDe_Ruyter\tSecond\n");
        require(parse_roster(crewed_input, crewed_roster, crewed_error) && crewed_roster[0].crew == 812 &&
                    crewed_roster[0].repairs[0] == -1 && crewed_roster[1].crew == -1,
                "a roster carries the sailors aboard; '-' leaves the repair kits alone");
        {
            // Officer perks ride in the roster, and the
            // repair cooldowns go out in RepairMessage order.
            std::vector<RosterEntry> perked;
            std::istringstream perked_input("player\t0\t2\tBasicCutter\tKayo\t-\t-\t2852,659\n");
            require(parse_roster(perked_input, perked, crewed_error) && perked[0].crew == -1 &&
                        perked[0].modules == std::vector<int>{2852, 659},
                    "a roster carries the captain's officer perks as item modules");
            std::vector<RosterEntry> dressed;
            std::istringstream dressed_input("player\t0\t2\tBasicCutter\tKayo\t-\t-\t-\t3,12\n");
            require(parse_roster(dressed_input, dressed, crewed_error) && dressed[0].skin == 3 &&
                        dressed[0].flag == 12 && dressed[0].modules.empty(),
                    "a roster carries the captain's ship skin and flag");
            std::vector<RosterEntry> stocked;
            std::istringstream stocked_input("player\t0\t2\tBasicCutter\tKayo\t-\t-\t-\t-\t40,0,3,90\n");
            require(parse_roster(stocked_input, stocked, crewed_error) && stocked[0].skin == 0 &&
                        stocked[0].ammo == std::array<std::int32_t, 4>{40, 0, 3, 90} &&
                        dressed[0].ammo[0] == -1,
                    "a roster carries the hold's ball, chain, grape and gunpowder");
            {
                BattleShip armed = fixture_target;
                prepare_ship(armed, tables, globals);
                std::size_t deck = 0;
                while (deck < armed.model.decks.size() && armed_deck_module(armed, armed.model.decks[deck]) == nullptr) {
                    ++deck;
                }
                require(deck < armed.model.decks.size(), "the fixture has an armed deck");
                require(take_shot_ammo(armed, deck), "an unlimited hold always supplies a shot");
                armed.limited_hold = true;
                armed.deck_ammo[deck] = tables.by_hold_type(0);
                armed.hold = {1, 0, 0, 1000};
                require(take_shot_ammo(armed, deck) && armed.hold[0] == 0 && armed.hold[3] < 1000,
                        "a ball shot takes one ball and the gun's powder");
                require(!take_shot_ammo(armed, deck) && armed.hold[0] == 0,
                        "an empty hold refuses the shot and takes nothing");
                armed.hold = {5, 0, 0, 0};
                require(!take_shot_ammo(armed, deck) && armed.hold[0] == 5, "no gunpowder, no shot");
            }
            naval::ShipLoadout painted = fixture_target.loadout;
            const auto unpainted = make_ship_context(painted);
            painted.skin_id = 3;
            const auto repainted = make_ship_context(painted);
            require(unpainted.size() == repainted.size() && unpainted != repainted,
                    "the skin id rides in the full ShipInstance");
            BattleShip cooling = fixture_target;
            cooling.repairs.cooldown_until["REPAIR_ARMOR"] = 100.0f;
            cooling.repairs.cooldown_until["REPAIR_SAIL"] = 50.0f;
            const auto repair = make_repair_context(cooling, 0, 0.0f);
            require(read_i32(repair.data() + 9) == 50 && read_i32(repair.data() + 13) == 100,
                    "RepairMessage carries crew, modules, sails, hull");
        }
        const auto cp = make_universal_cp_update(false, 600.0f);
        require(cp.size() == 2 + 1 + 4 + 4 && cp[1] == kCpUpdate && read_f32(cp.data() + 3) == 600.0f,
                "CP_UPDATE carries the independent open-world leave timer");
        require(kDefaultBattleMinutes == 60.0f, "the default battle duration is 60 minutes");
        require(!battle_cleanup_due(-1.0f, 10000.0f) &&
                    !battle_cleanup_due(630.0f, 929.99f) && battle_cleanup_due(630.0f, 930.0f) &&
                    battle_cleanup_due(630.0f, 1200.0f) &&
                    !battle_cleanup_due(3630.0f, 3929.99f) && battle_cleanup_due(3630.0f, 3930.0f) &&
                    battle_cleanup_due(0.0f, 300.0f),
                "only finished battles close, exactly five minutes after victory or the battle clock expires");
        require(kDefaultLeaveTimerSeconds == 600.0f && kLeaveDamageCooldownSeconds == 120.0f,
                "the initial leave lock is ten minutes and damage cooldown is two");
        const float initial_leave_at = 630.0f;  // 30 s pre-battle wait + 10 min.
        const float late_initial_damage_leave_at = std::max(initial_leave_at, 590.0f + kLeaveDamageCooldownSeconds);
        const float post_open_damage_leave_at = std::max(initial_leave_at, 700.0f + kLeaveDamageCooldownSeconds);
        require(leave_seconds_remaining(0.0f, initial_leave_at, 30.0f) == kDefaultLeaveTimerSeconds &&
                    leave_seconds_remaining(630.0f, initial_leave_at, 30.0f) == 0.0f &&
                    leave_seconds_remaining(590.0f, late_initial_damage_leave_at, 30.0f) == kLeaveDamageCooldownSeconds &&
                    leave_seconds_remaining(630.0f, late_initial_damage_leave_at, 30.0f) == 80.0f &&
                    leave_seconds_remaining(700.0f, post_open_damage_leave_at, 30.0f) == kLeaveDamageCooldownSeconds,
                "damage leaves the initial ten-minute lock intact and then starts a two-minute cooldown");
        require(make_criticals_context(5, 4, 3) == std::vector<unsigned char>{5, 0, 4, 0, 3, 0, 0},
                "CRITICALS carries armour, rigging and crew shock seconds");
        require(kShockSeconds == 15.0f && kCrewShockSailors == 20.0f &&
                    ReloadShockRule{}.damage_fraction == 0.25f && ReloadShockRule{}.seconds == 5.0f &&
                    ReloadShockRule{}.immunity_seconds == 60.0f &&
                    kRiggingShockDamageFraction == 0.12f && kRiggingShockWindowSeconds == 5.0f &&
                    kCrewShockWindowSeconds == 5.0f && kCrewShockDamageFraction == 0.05f,
                "shocks are substantial; reload shock is rare and short");
        const auto activity = make_owc_ship_activity_context(true);
        require(activity.size() == 17 && activity[0] == 1 && read_f32(activity.data() + 1) == 0.0f,
                "OWC_SHIP_ACTIVITY marks a captain safe to leave");
        std::vector<unsigned char> random_fire(client_fire_context);
        random_fire[0] = 1;  // the shared fixture was made invalid above
        random_fire[kShipFireDistributionOffset] = kFireDistributionRandom;
        ReceivedShipEvent random_event;
        random_event.valid = true;
        random_event.event_type = kEventFire;
        random_event.context = random_fire.data();
        random_event.context_length = random_fire.size();
        std::vector<unsigned char> rolled;
        require(make_authoritative_fire_context(random_event, rolled) &&
                    rolled[kShipFireDistributionOffset] == kFireDistributionRollingFront,
                "a random broadside fires as a rolling one");

        // Lifecycle (G9): INFO_TIME, statistics, the result file.
        const auto over = make_universal_info_time(0.0f, 90.0f, kCountdownBattleOver, 0);
        require(over.size() == 2 + 4 + 4 + 4 + 1 && over[0] == kBattleInformationManager && over[1] == kInfoTime &&
                    read_i32(over.data() + 10) == kCountdownBattleOver && over[14] == 0,
                "INFO_TIME: minutes left, total, BATTLE_OVER, the winning team");
        const auto wait = make_universal_info_time(0.25f, 0.5f, kCountdownWaitBeforeBattle, -1);
        require(read_i32(wait.data() + 10) == 1 && wait[14] == 0xFF,
                "INFO_TIME: WAIT_BEFORE_BATTLE is ECountdownMode 1, no winner");
        require(make_statistics_context(kStatKill, 1.0f, kTargetShipSceneId) ==
                    std::vector<unsigned char>{kStatKill, 1, 0, 1, static_cast<unsigned char>(kTargetShipSceneId)},
                "BATTLE_STATISTICS names the sunk ship by its one-byte scene id");
        std::vector<BattleShip> result_ships{crewed};
        result_ships[0].player_name = "Kayo Silva";
        result_ships[0].flooding.sunk = true;
        result_ships[0].kills = 2;
        result_ships.push_back(crewed);
        result_ships[1].hull_damage_from = {120.5f};
        result_ships[1].crew_lost_to = {7.0f};
        const std::string result = battle_result_text(result_ships, true, 1, 300.0f, {"Ada"});
        require(result.find("hit\t1\t0\t120.5\t7\n") != std::string::npos &&
                    result.find("hp\t0\t") != std::string::npos &&
                    result.find("timeout\tAda\n") != std::string::npos,
                "the result credits damage and carries an expired reconnect name");
        require(result.rfind("battle\t1\t1\t300\n", 0) == 0 &&
                    result.find("ship\tKayo Silva\t1\t") != std::string::npos &&
                    result.find("\tsunk\t") != std::string::npos &&
                    result_path("var/battles/fleet.roster") == "var/battles/fleet.result",
                "the result file has the battle line and a ship line per roster entry");

        std::mt19937 random(7);
        int lost = 0;
        for (int trial = 0; trial < 4000; ++trial) {
            lost += naval::resolve_gun_hit(fixture_target.loadout, none, {}, 0.0f, random) ? 1 : 0;
        }
        require(lost > 1800 && lost < 2200,
                "a struck gun is lost at the hull's SHIP_CANNON_DESTROY_PROBABILITY (0.5)");
        // Vanilla's curve: a sound side keeps its guns; under a quarter of
        // the side, 0.25 of the hull's 0.5.
        const auto found_curve = globals.find("GLOBAL_SHIP_CANNON_DESTROY_CURVE_PROBABILITY");
        require(found_curve != globals.end() && found_curve->second.is_curve,
                "GLOBAL_SHIP_CANNON_DESTROY_CURVE_PROBABILITY loads as a curve");
        int sound = 0, broken = 0;
        for (int trial = 0; trial < 4000; ++trial) {
            sound += naval::resolve_gun_hit(fixture_target.loadout, none, found_curve->second.curve, 0.8f, random);
            broken += naval::resolve_gun_hit(fixture_target.loadout, none, found_curve->second.curve, 0.1f, random);
        }
        require(sound == 0 && broken > 400 && broken < 600,
                "guns behind a side above half HP are never lost; under a quarter, 1 in 8 crossings");
        require(!fixture_target.internal.empty(), "De_Ruyter internal colliders load");
        const naval::ColliderMesh* deck = nullptr;
        for (const auto& mesh : fixture_target.internal) {
            if (mesh.name == "DECK_2_LEFT") deck = &mesh;
        }
        require(deck != nullptr &&
                    segment_crosses_mesh(Vec3{-20.0f, 4.2f, 4.0f}, Vec3{0.0f, 4.2f, 4.0f}, *deck) >= 0.0f &&
                    segment_crosses_mesh(Vec3{-20.0f, 4.2f, 0.0f}, Vec3{0.0f, 4.2f, 0.0f}, *deck) < 0.0f,
                "a ball at gun-deck height strikes a gun's box, and passes between guns");
    }

    // Terrain battles (battle_terrain.h) on a synthetic 64 x 64 window at 100
    // units per pixel, centred on open-world (0, 0): PNG rows 0-19 (z above
    // 1,200) are land at alpha 9 (+32 m), rows 20-23 (z 800-1,200) a shoal at
    // alpha 5 (-6.75 m drawn: the coast's slope, where vanilla's feelers
    // touch), the rest deep water. Texel centres: row 23 at z 850, row 19 at
    // 1,250; drawn sea level is about z 1,172.
    {
        naval::BattleTerrain terrain;
        terrain.active = true;
        terrain.units_per_pixel = 100.0;
        terrain.window.map_width = terrain.window.width = 64;
        terrain.window.map_height = terrain.window.height = 64;
        terrain.window.alpha.assign(64 * 64, 0);
        for (int row = 0; row < 24; ++row) {
            for (int column = 0; column < 64; ++column) {
                terrain.window.alpha[static_cast<std::size_t>(row) * 64 + column] = row < 20 ? 9 : 5;
            }
        }
        const double length = 40.0;
        const double height = 12.0;   // a feeler ends 8 m down
        require(!naval::feelers_touch(terrain, 0.0, -1000.0, 0.0, length, height) &&
                    naval::feelers_touch(terrain, 0.0, 840.0, 0.0, length, height) &&
                    !naval::feelers_touch(terrain, 0.0, 840.0, 180.0, length, height) &&
                    naval::hull_blocked(terrain, 0.0, 1180.0) && !naval::hull_blocked(terrain, 0.0, 1160.0) &&
                    std::abs(naval::height_map::drawn_height(5.0) + 6.75) < 0.01 &&
                    std::abs(naval::height_map::drawn_height(0.0) + 88.07) < 0.01,
                "terrain: the client's height curve; feelers touch the shoal ahead but not deep water or astern; "
                "drawn land blocks a hull");
        // The deep-water skip (deep_around) answers as the feelers do.
        naval::BattleTerrain indexed = terrain;
        indexed.index_blocks();
        bool same = true;
        int skipped = 0;
        for (double z = -3200.0; z <= 3200.0; z += 37.0) {
            for (double x = -3200.0; x <= 3200.0; x += 211.0) {
                for (double heading = 0.0; heading < 360.0; heading += 45.0) {
                    same = same && naval::feelers_touch(indexed, x, z, heading, length, height) ==
                                       naval::feelers_touch(terrain, x, z, heading, length, height);
                }
                skipped += indexed.deep_around(x, z, length / 1.5);
            }
        }
        require(same && skipped > 0, "terrain: feelers over open deep water are skipped with the same answer");
        std::vector<BattleShip> layout(2);
        for (BattleShip& ship : layout) {
            ship.model.hull_length = static_cast<float>(length);
            ship.model.hull_height = static_cast<float>(height);
        }
        layout[0].motion.z = 1300.0f;   // on land
        layout[1].motion.x = 400.0f;
        layout[1].motion.z = 1300.0f;
        place_on_water(layout, terrain);
        bool clear = true;
        for (const BattleShip& ship : layout) {
            clear = clear && !naval::hull_blocked(terrain, ship.motion.x, ship.motion.z) &&
                    !naval::feelers_touch(terrain, ship.motion.x, ship.motion.z, ship.motion.heading_deg, length,
                                          height);
        }
        require(clear && layout[1].motion.x - layout[0].motion.x == 400.0f,
                "terrain: a layout on land moves, whole, to open water");
        require(std::fabs(naval::grounded_heading(10.0f, 1.0f, 4.0f, 1.0f) - 11.2f) < 1e-4f &&
                    std::fabs(naval::grounded_heading(0.5f, -1.0f, 4.0f, 1.0f) - 359.3f) < 1e-3f,
                "terrain: a grounded hull pivots by 30 % of its turning speed, whatever its way");
    }

    if (!passed) {
        return 1;
    }
    LogLine() << "Self-test passed: BasicCutter context=" << context.size()
              << " bytes, SHIP_INIT=" << ship_init.size()
              << " bytes, two battle ships, De_Ruyter " << de_ruyter.modules.size() << " slots"
              << ", 95% speed after " << time_to_95
              << " s, worst ocean height error " << worst_water_error << " m\n";
    return 0;
}

// --self-test-bots: the bot captain's decisions on bare hulls, with no game
// data, so it runs anywhere the listener builds.
int run_bot_self_test() {
    bool passed = true;
    auto require = [&](bool condition, const char* description) {
        if (!condition) {
            std::cerr << "Bot self-test failed: " << description << "\n";
            passed = false;
        }
    };
    const auto ship_at = [](std::uint8_t team, float x, float z, float heading, bool bot) {
        BattleShip ship;
        ship.team = team;
        ship.bot = bot;
        ship.motion.x = x;
        ship.motion.z = z;
        ship.motion.heading_deg = heading;
        ship.model.hull_length = 40.0f;
        return ship;
    };

    {
        std::istringstream merchant("#terrain 1 2\n#bots 0.4 merchant\n#run Indiaman\n#run TradersBrig\n"
                                    "bot\t1\t0\tIndiaman\tA\nbot\t1\t0\tFrigate\tA: Frigate\n");
        std::istringstream warship("#bots 0.9 patrol\n");
        std::istringstream none("bot\t1\t0\tBasicCutter\tA\n");
        const BotTuning run = read_roster_bots(merchant, 1.0f);
        const BotTuning fight = read_roster_bots(warship, 2.0f);
        const BotTuning plain = read_roster_bots(none, 1.0f);
        require(std::fabs(run.skill - 0.4f) < 1e-6f &&
                    run.run_presets == std::vector<std::string>{"Indiaman", "TradersBrig"} &&
                    fight.skill == 1.0f && fight.run_presets.empty() &&
                    plain.skill == kDefaultBotSkill && plain.run_presets.empty(),
                "the roster's #bots line sets skill, its #run lines the trader hulls that run; "
                "the scale applies and skill stays 0..1");
        require(bot_rank(1.0f) == kPlayerRankCount - 1 && bot_rank(0.0f) == 0 && bot_rank(0.45f) == 5 &&
                    bot_rank(0.7f) == 8 && bot_rank(0.8f) == 9 && bot_rank(2.0f) == kPlayerRankCount - 1,
                "bot skill maps onto the rank ladder, skill 1 the top admiral rank");
        require(bot_think_interval(1.0f) == 0.25f && bot_think_interval(0.0f) == 0.75f,
                "a sharp bot decides four times a second, a careless one slower");
        std::istringstream hosted("#bots 0.5\n#botspread 0.2\n#botcap 2\n#botrepairs\n#botmatchaim\n#botmaxmiss 0.02\n");
        const BotTuning host = read_roster_bots(hosted, 1.0f);
        require(std::fabs(host.skill - 0.5f) < 1e-6f && std::fabs(host.spread - 0.2f) < 1e-6f &&
                    host.max_on_player == 2 && host.repairs && host.match_aim &&
                    std::fabs(host.max_miss - 0.02f) < 1e-6f && !plain.match_aim && plain.max_miss == 0.0f &&
                    plain.spread == 0.0f &&
                    plain.max_on_player == 0 && !plain.repairs && run.spread == 0.0f,
                "a host's bot lines set the spread, the cap on one player and repairs; none of them by default");
    }

    {
        // A bot at the origin; enemies A at 300 m and B at 330 m.
        std::vector<BattleShip> ships{ship_at(1, 0, 0, 0, true), ship_at(0, 300, 0, 0, false),
                                      ship_at(0, 0, 330, 90, false)};
        const auto nobody_away = [](std::size_t) { return false; };
        require(choose_bot_target(ships, 0, 0.0f, nobody_away) == 1, "a careless bot fights the nearest enemy");
        ships[0].bot_target = 2;
        require(choose_bot_target(ships, 0, 0.7f, nobody_away) == 2, "a bot stays with its target");
        require(choose_bot_target(ships, 0, 0.0f, nobody_away) == 1, "a careless bot does not");
        ships[0].bot_target = -1;
        ships.push_back(ship_at(1, 10, 0, 0, true));
        ships.push_back(ship_at(1, 20, 0, 0, true));
        ships[3].bot_target = 1;
        ships[4].bot_target = 1;
        require(choose_bot_target(ships, 0, 0.7f, nobody_away) == 2,
                "a bot leaves a target its side already crowds");
        ships[3].bot_target = ships[4].bot_target = -1;
        ships[1].autonomous = false;
        require(choose_bot_target(ships, 0, 0.7f, nobody_away) == 2,
                "an idle personal-fleet ship waits until its captain is dealt with");
        ships[1].autonomous = true;
        require(choose_bot_target(ships, 0, 0.7f, [](std::size_t ship) { return ship == 1; }) == 2,
                "a bot never engages a captain who is reconnecting");
        {
            // Promod: a human at 450 m against a bot at 300 m, with three
            // more bots of the side already on the human.
            std::vector<BattleShip> arena{ship_at(1, 0, 0, 0, true), ship_at(0, 300, 0, 0, true),
                                          ship_at(0, 0, 450, 90, false)};
            const auto human = [](std::size_t ship) { return ship == 2; };
            require(choose_bot_target(arena, 0, 0.7f, nobody_away) == 1,
                    "without the Promod rule a bot fights the nearer bot");
            require(choose_bot_target(arena, 0, 0.7f, nobody_away, human) == 2,
                    "a Promod bot prefers the human even when he is farther");
            for (int mate = 0; mate < 3; ++mate) {
                arena.push_back(ship_at(1, 10.0f * (mate + 1), 0, 0, true));
                arena.back().bot_target = 2;
            }
            // 4 v 2: the human's fair share is 4 / 2 + 1 = 3 bots.
            require(choose_bot_target(arena, 0, 0.7f, nobody_away, human) == 1,
                    "once its fair share of bots chase a human, a bot takes another enemy");
            arena.back().bot_target = -1;  // two chase now
            require(choose_bot_target(arena, 0, 0.7f, nobody_away, human) == 2,
                    "Promod bots converge on a human until its fair share chase it");
            require(choose_bot_target(arena, 0, 0.7f, nobody_away, human, 2) == 1,
                    "the host's ceiling lowers the fair share");
            arena[1].flooding.sunk = true;  // 4 v 1: everyone may chase the human
            arena.back().bot_target = 2;
            require(choose_bot_target(arena, 0, 0.7f, nobody_away, human) == 2 &&
                        choose_bot_target(arena, 0, 0.7f, nobody_away, human, 2) == 2,
                    "a human is still chased when no other enemy is left");
        }
        {
            // Promod: a player at the origin; his bot chases an enemy bot 3 km
            // out while another enemy bot sails 600 m from the player.
            std::vector<BattleShip> arena{ship_at(0, 0, 0, 0, false), ship_at(0, 3000, 0, 0, true),
                                          ship_at(1, 3300, 0, 0, true), ship_at(1, 600, 0, 0, true)};
            const auto human = [](std::size_t ship) { return ship == 0; };
            require(choose_bot_target(arena, 1, 0.7f, nobody_away) == 2,
                    "without the Promod rule the bot keeps chasing the nearer enemy away");
            require(choose_bot_target(arena, 1, 0.7f, nobody_away, human) == 3,
                    "a Promod bot fights the enemy near its player");
            require(choose_bot_target(arena, 2, 0.7f, nobody_away, human) == 0,
                    "a far Promod enemy bot turns back to the player");
        }
        ships[1].flooding.sunk = true;
        ships[2].struck = true;
        require(choose_bot_target(ships, 0, 0.7f, nobody_away) == -1, "sunk and struck ships are no targets");
    }

    {
        // A hull 40 m long takes up its bowsprit as well: from the end of it
        // to a hull lying 60 m off the middle is 60 - 30 - 5 m.
        std::vector<BattleShip> ships{ship_at(1, 0, 0, 0, true), ship_at(1, 0, 60, 90, true)};
        require(std::fabs(hull_gap(ships[0], ships[1]) - 25.0f) < 0.01f &&
                    std::fabs(hull_gap(ships[1], ships[0]) - 25.0f) < 0.01f,
                "the water between two hulls is measured from the bowsprit's end");
        ships[1].motion.heading_deg = 0.0f;
        ships[1].motion.z = 0.0f;
        ships[1].motion.x = 18.0f;
        require(std::fabs(hull_gap(ships[0], ships[1]) - 8.0f) < 0.01f, "side by side, it is the water between the beams");
        ships[1].motion.x = 5.0f;
        require(hull_gap(ships[0], ships[1]) < 0.0f, "hulls in each other have none");

        // A hull stopped 250 m ahead, across the bow.
        naval::ShipStats handling{};
        handling.max_speed_mps = 10.0f;
        handling.turning_speed_deg = 3.0f;
        handling.rudder_time = 4.0f;
        BotTraffic traffic;
        const auto cost = [&](float heading, float within = kBotCollisionSeconds) {
            bot_traffic(ships, 0, handling, traffic);
            return bot_collision_cost(traffic, ships[0], heading, within);
        };
        ships[0].motion.speed_mps = 8.0f;
        ships[1].motion.x = 0.0f;
        ships[1].motion.z = 250.0f;
        ships[1].motion.heading_deg = 90.0f;
        require(cost(0.0f) > 1.0f && cost(90.0f) == 0.0f && cost(-90.0f) == 0.0f && cost(180.0f) == 0.0f,
                "a course into a hull costs, half a minute off; one clear of it does not");
        require(cost(0.0f, kBotPassingHold) == 0.0f, "the helm may still be held for a broadside that far off");
        // The course that clears the middle of the hull but not its bowsprit.
        const float at_bowsprit = std::atan2(28.0f, 250.0f) * 180.0f / 3.14159265f;
        require(cost(at_bowsprit) > cost(-90.0f) + 0.5f, "a course over a stopped ship's bowsprit costs as one into its side");
        // It counts the turn: 70 m off, no turn clears the hull any more.
        ships[1].motion.z = 70.0f;
        require(cost(90.0f) > 1.0f, "a turn the hull cannot make in time clears nothing");
        // Alongside, drawing off is free and closing is not.
        ships[1].motion.x = 14.0f;
        ships[1].motion.z = 0.0f;
        ships[1].motion.heading_deg = 0.0f;
        ships[1].motion.speed_mps = 8.0f;
        require(cost(-30.0f) < cost(0.0f) && cost(0.0f) < cost(30.0f), "side by side, the headings that open the water cost least");
        ships[1].motion.speed_mps = 0.0f;
        ships[1].motion.z = 3000.0f;
        require(cost(0.0f) == 0.0f, "a distant hull costs nothing");
        // A wreck still stands in the way of a hull.
        ships[1].motion.x = 0.0f;
        ships[1].motion.z = 250.0f;
        ships[1].flooding.sunk = true;
        require(cost(0.0f) > 0.5f, "a bot sails round a wreck");
    }

    {
        const BattleShip enemy = ship_at(0, 0, 0, 0, false);  // heading north, stopped
        BattleShip bot = ship_at(1, 300, 0, 0, true);       // abeam to starboard
        require(!in_rake_arc(enemy, bot.motion.x, bot.motion.z) && in_rake_arc(enemy, 0, -300) &&
                    in_rake_arc(enemy, 30, 300),
                "the rake arcs are the bow and stern");
        BotTuning tuning;
        tuning.skill = 0.3f;
        const float to_enemy = bearing_to(bot.motion.x, bot.motion.z, 0, 0);
        require(std::fabs(wrap180(bot_course(bot, enemy, 400.0f, 1, tuning) - (to_enemy - 90.0f))) < 1e-3f &&
                    std::fabs(wrap180(bot_course(bot, enemy, 400.0f, 2, tuning) - (to_enemy + 90.0f))) < 1e-3f,
                "inside its range a bot lays the chosen broadside on");
        require(std::fabs(wrap180(bot_course(bot, enemy, 200.0f, 1, tuning) - to_enemy)) < 1e-3f,
                "beyond its range a bot closes");
        bot.motion.x = 0.0f;
        bot.motion.z = -200.0f;
        const float alongside = bearing_to(bot.motion.x, bot.motion.z, enemy.motion.x, enemy.motion.z);
        require(std::fabs(wrap180(bot_course(bot, enemy, 400.0f, 1, tuning) - (alongside - 90.0f))) < 1e-3f,
                "a warship stays alongside until it is inside half its gun range");
        {
            const float saved_x = bot.motion.x;
            const float saved_z = bot.motion.z;
            bot.bot_has_station = true;
            bot.bot_station = 90.0f;
            bot.motion.x = 0.0f;
            bot.motion.z = -2000.0f;
            require(std::fabs(wrap180(bot_course(bot, enemy, 400.0f, 1, tuning))) < 5.0f,
                    "far outside gun range a warship chases the hull, not a wide station");
            bot.motion.z = -450.0f;
            require(std::fabs(wrap180(bot_course(bot, enemy, 400.0f, 1, tuning))) > 20.0f,
                    "as it reaches gun range a warship takes its station inside that range");
            bot.bot_has_station = false;
            bot.motion.x = saved_x;
            bot.motion.z = saved_z;
        }
        bot.motion.x = 300.0f;
        bot.motion.z = 0.0f;
        tuning.skill = 0.7f;
        const float stern = bearing_to(bot.motion.x, bot.motion.z, 0, -200.0f);
        require(std::fabs(wrap180(bot_course(bot, enemy, 400.0f, 1, tuning) - stern)) < 1e-3f,
                "a sharp bot makes for a stopped enemy's stern");
        bot.motion.x = 0.0f;
        bot.motion.z = -200.0f;
        require(std::fabs(std::fabs(wrap180(bot_course(bot, enemy, 300.0f, 1, tuning))) - 90.0f) < 1e-3f,
                "under its stern a bot crosses it, broadside on");
        tuning.run_presets = {"Indiaman"};
        const float escort_course = bot_course(bot, enemy, 300.0f, 1, tuning);
        require(std::fabs(std::fabs(wrap180(escort_course)) - 90.0f) < 1e-3f,
                "a merchant fleet's warship escort fights");
        bot.loadout.preset_name = "Indiaman";
        require(std::fabs(wrap180(bot_course(bot, enemy, 400.0f, 1, tuning) - 180.0f)) < 1e-3f,
                "a merchant fleet's trader runs from the enemy");
    }

    {
        BattleShip bot = ship_at(1, 0, 0, 0, true);
        require(bot_broadside_side(bot, 30.0f, 0.0f, 1.0f) == 1 && bot_broadside_side(bot, -30.0f, 0.0f, 1.0f) == 2,
                "with nothing to choose between them a bot turns the side nearer the enemy");
        for (unsigned char side = 1; side <= 2; ++side) {
            naval::ModuleSlot gun{};
            gun.slot_name = side == 1 ? "DECK_1_RIGHT" : "DECK_1_LEFT";
            gun.current_hp = gun.cannon_firepower = 1.0f;
            bot.loadout.modules.push_back(gun);
            naval::DeckLayoutDeck deck{};
            deck.side = side;
            deck.slot_name = gun.slot_name;
            deck.cannons.push_back({});
            bot.model.decks.push_back(deck);
        }
        reset_cannon_reloads(bot);
        bot.reload_until[0][0] = 60.0f;
        require(bot_broadside_side(bot, 90.0f, 0.0f, 0.7f) == 1,
                "a reloading broadside does not turn a warship away through half a circle");
        require(bot_broadside_side(bot, 0.0f, 0.0f, 0.7f) == 2,
                "with equal turns a warship still favours its loaded battery");
        bot.reload_until[0][0] = 0.0f;
        bot.reload_until[1][0] = 60.0f;
        require(bot_broadside_side(bot, -90.0f, 0.0f, 0.7f) == 2,
                "the port broadside also stays engaged while it reloads");
        bot.loadout.modules[0].current_hp = 0.0f;
        require(bot_broadside_side(bot, 90.0f, 0.0f, 0.7f) == 2,
                "a warship still turns to its surviving guns when the near battery is lost");
    }

    {
        BattleShip bot = ship_at(1, 0, 0, 0, true);
        BattleShip enemy = ship_at(0, 0, 500, 0, false);
        bot.motion.speed_mps = 6.0f;
        enemy.motion.speed_mps = 2.0f;
        require(std::fabs(bot_closing_speed(bot, enemy) - 4.0f) < 1e-4f,
                "pursuit uses relative velocity along the line to the enemy");
        bot.motion.heading_deg = 180.0f;
        require(std::fabs(bot_closing_speed(bot, enemy) + 8.0f) < 1e-4f,
                "a warship sailing away is never counted as closing");
        bot.motion.heading_deg = 90.0f;
        bot.motion.lateral_speed_mps = -3.0f;
        require(std::fabs(bot_closing_speed(bot, enemy) - 1.0f) < 1e-4f,
                "closing speed includes sideways drift as well as way along the keel");
        enemy.motion = bot.motion;
        enemy.motion.z = 500.0f;
        require(std::fabs(bot_closing_speed(bot, enemy)) < 1e-4f,
                "ships on the same velocity hold their range");
    }

    {
        BattleShip bot = ship_at(1, 0, 0, 0, true);
        bot.loadout.fire_zone.max_horizontal_angle = 30.0f;
        for (unsigned char side = 1; side <= 2; ++side) {
            bot.motion.heading_deg = side == 1 ? -120.0f : 120.0f;
            const auto [heading, power] = bot_firing_heading(bot, side, 0.0f, 45.0f);
            require(power > 0.0f && std::fabs(wrap180(heading)) <= 90.001f,
                    "a turn to fire chooses the closing half of either broadside arc");
        }
    }

    {
        BattleShip bot = ship_at(1, 0, 0, 180, true);
        BattleShip enemy = ship_at(0, 0, 900, 0, false);
        bot.motion.speed_mps = 7.0f;
        require(bot_closing_speed(bot, enemy) < 0.0f && !bot_may_turn_to_fire(bot, enemy, 100.0f) &&
                    bot_sail_state(bot, enemy, 450.0f, false) == naval::SailState::Battle,
                "a retreating warship completes pursuit instead of starting another firing turn or accelerating away");
        bot.motion.heading_deg = 90.0f;
        require(!bot_may_turn_to_fire(bot, enemy, 100.0f),
                "an outward broadside pass must return to pursuit before another firing turn");
        bot.motion.heading_deg = 0.0f;
        enemy.motion.speed_mps = 9.0f;
        require(bot_closing_speed(bot, enemy) < 0.0f && !bot_commits_to_chase(bot, enemy) &&
                    bot_may_turn_to_fire(bot, enemy, 100.0f) &&
                    bot_sail_state(bot, enemy, 450.0f, false) == naval::SailState::Full,
                "a warship pursuing a faster enemy may still turn to fire and chase on full sails");
        enemy.motion.speed_mps = 0.0f;
        enemy.motion.z = 400.0f;
        require(bot_sail_state(bot, enemy, 450.0f, false) == naval::SailState::Battle,
                "a warship already closing inside its fighting range uses battle sails");
        enemy.motion.z = 500.0f;
        require(bot_sail_state(bot, enemy, 450.0f, false) == naval::SailState::Full &&
                    bot_commits_to_chase(bot, enemy),
                "short of gun range a closing warship chases on full sails and does not give up the chase");
        bot.grounded = true;
        require(!bot_may_turn_to_fire(bot, enemy, 100.0f), "a grounded warship cannot start a firing turn");
        bot.grounded = false;
        bot.motion.speed_mps = 0.0f;
        require(!bot_may_turn_to_fire(bot, enemy, 100.0f),
                "a warship without way first gets under way instead of repeatedly starting stalled firing turns");
        bot.motion.speed_mps = 7.0f;
        bot.bot_mode = kBotModeYaw;
        finish_bot_firing_turn(bot, 100.0f);
        require(bot.bot_mode == kBotModeClose && !bot_may_turn_to_fire(bot, enemy, 100.01f) &&
                    !bot_may_turn_to_fire(bot, enemy, 100.0f + kBotYawCooldown - 0.01f) &&
                    bot_may_turn_to_fire(bot, enemy, 100.0f + kBotYawCooldown),
                "finishing a firing turn enforces the pursuit cooldown, including after a successful shot");
        bot.motion.heading_deg = 180.0f;
        enemy.motion.z = 900.0f;
        require(bot_sail_state(bot, enemy, 450.0f, true) == naval::SailState::Full,
                "an explicit trader still runs at full sails within its ease distance");
        enemy.motion.z = 1500.0f;
        require(bot_sail_state(bot, enemy, 450.0f, true) == naval::SailState::Battle,
                "an explicit trader still eases beyond its chase distance");
    }

    {
        // An 18 pd long gun at the live trims: firepower 600 with 58.5 %
        // forward loss, 0.4 s x 1.5 boosted flight, gravity x 1.1.
        CannonProfile gun;
        gun.speed = 600.0f * (1.0f - 0.585f);
        gun.forward_speed_boost = 1.0f / (1.0f - 0.585f);
        gun.forward_fly_time = 0.6f;
        gun.gravity_multiplier = 1.1f;
        // Fly each shell as the server does and compare: when it passes the
        // range, its height there, and the hull it was aimed to strike.
        float worst_time = 0.0f;
        float worst_height = 0.0f;
        for (const float range : {150.0f, 400.0f, 800.0f, 1200.0f}) {
            bool found = false;
            const float elevation = ballistic_elevation(range, 3.0f, 0.0f, gun, found);
            BattleProjectile shell;
            shell.position = {0.0f, 3.0f, 0.0f};
            shell.speed = calculate_ballistic_velocity({1.0f, 0.0f, 0.0f}, range, 3.0f, 0.0f, gun);
            shell.forward_fly_time = gun.forward_fly_time;
            shell.forward_speed_boost = gun.forward_speed_boost;
            shell.gravity_multiplier = gun.gravity_multiplier;
            Vec3 before = shell.position;
            float before_age = 0.0f;
            while (shell.position.x < range && shell.age < 20.0f) {
                before = shell.position;
                before_age = shell.age;
                advance_shell(shell, 0.05f);
            }
            const float t = (range - before.x) / std::max(shell.position.x - before.x, 1e-4f);
            const float passed_at = before_age + (shell.age - before_age) * t;
            const float height = before.y + (shell.position.y - before.y) * t;
            worst_time = std::max(worst_time, std::fabs(passed_at - shot_flight_time(gun, range, elevation)));
            worst_height = std::max(worst_height, std::fabs(height - stepped_shell_height(gun, elevation, 3.0f, range)));
        }
        require(worst_time < 0.06f && worst_height < 0.01f,
                "the bot's flight time and shell heights match a shell stepped at 20 Hz");
        LogLine() << "Bot flight model: worst " << worst_time << " s against 20 Hz steps\n";
        const float naive = 800.0f / gun.speed;
        bool found = false;
        require(shot_flight_time(gun, 800.0f, ballistic_elevation(800.0f, 3.0f, 0.0f, gun, found)) < naive - 0.3f,
                "the boosted first flight makes a shell arrive sooner than range / speed");
        require(std::fabs(shell_carry_time(gun, 2.0f) - (2.0f + 0.6f * (gun.forward_speed_boost - 1.0f) * 0.5f)) < 1e-4f,
                "the shooter's way carries a shell as far as the boost carries the shell");
        const float top = 8.0f * 3.14159265f / 180.0f;
        const float reach = landing_range(gun, top, 3.0f, 0.0f);
        require(reach > 1000.0f && ballistic_elevation(reach * 0.95f, 3.0f, 0.0f, gun, found) <= top + 1e-3f &&
                    ballistic_elevation(reach * 1.05f, 3.0f, 0.0f, gun, found) > top,
                "the guns' reach is where their top elevation lands");
    }

    {
        naval::ShipMotion motion;
        motion.speed_mps = 10.0f;
        motion.final_turn_speed_deg = 9.0f;
        const PredictedPose straight = predict_pose(motion, 5.0f, false);
        const PredictedPose arc = predict_pose(motion, 5.0f, true);
        const float radius = 10.0f / (9.0f * 3.14159265f / 180.0f);
        require(std::fabs(straight.z - 50.0f) < 0.01f && std::fabs(straight.x) < 0.01f &&
                    std::fabs(arc.heading - 45.0f) < 0.01f &&
                    std::fabs(arc.x - radius * (1.0f - std::cos(3.14159265f / 4.0f))) < 0.5f &&
                    std::fabs(arc.z - radius * std::sin(3.14159265f / 4.0f)) < 0.5f,
                "a turning target is expected on its arc");
        const PredictedPose capped = predict_pose(motion, 10.0f, true);
        require(std::fabs(capped.heading - kBotTurnLeadCap) < 0.01f, "a turn is expected to end at the cap");
    }

    {
        // Bow on to the enemy, a ship crossing 400 m ahead at 8 m/s.
        const auto [ix, iz] = intercept_point(0.0f, 0.0f, 10.0f, 300.0f, 400.0f, -8.0f, 0.0f);
        const float t = std::fabs(300.0f - ix) / 8.0f;
        require(std::fabs(std::hypot(ix, iz) - 10.0f * t) < 1.0f && ix < 300.0f && iz == 400.0f,
                "an intercept point is where the bot meets the enemy");
        const auto [fx, fz] = intercept_point(0.0f, 0.0f, 3.0f, 0.0f, 600.0f, 0.0f, 8.0f);
        require(std::fabs(fz - (600.0f + 8.0f * kBotInterceptSeconds)) < 1e-3f && fx == 0.0f,
                "a faster enemy is followed along its track");
    }

    {
        // Four bots on one enemy heading north: three to its starboard, one
        // to port.
        std::vector<BattleShip> ships{ship_at(0, 0, 0, 0, false), ship_at(1, 300, 100, 0, true),
                                      ship_at(1, 320, -50, 0, true), ship_at(1, 310, 200, 0, true),
                                      ship_at(1, -300, 50, 0, true)};
        for (std::size_t index = 1; index < ships.size(); ++index) {
            ships[index].bot_target = 0;
            ships[index].bot_range = 400.0f;
        }
        assign_bot_stations(ships);
        // The starboard bot nearest the bow-stern line (at 57 degrees) goes
        // to port; each side then holds its two stations from the quarter.
        const float first = kBotStationBearing;
        const float second = kBotStationBearing + kBotStationMinGap;
        bool placed = true;
        for (std::size_t index = 1; index < ships.size(); ++index) placed = placed && ships[index].bot_has_station;
        require(placed && std::fabs(ships[1].bot_station - first) < 1e-3f &&
                    std::fabs(ships[2].bot_station - second) < 1e-3f &&
                    std::fabs(ships[3].bot_station + first) < 1e-3f &&
                    std::fabs(ships[4].bot_station + second) < 1e-3f,
                "bots on one enemy split between its sides, the one nearer its bow on the station nearer its bow");
        ships.resize(2);
        assign_bot_stations(ships);
        require(!ships[1].bot_has_station, "a bot alone on its enemy has no station");

        // Far off, a bot chases the hull. It takes its station only as it
        // reaches gun range, and that station sits inside the range.
        BattleShip far = ship_at(1, 0, -1500, 0, true);
        far.bot_has_station = true;
        far.bot_station = 90.0f;
        BotTuning tuning;
        require(std::fabs(wrap180(bot_course(far, ships[0], 400.0f, 1, tuning))) < 5.0f,
                "far outside gun range a warship chases the hull, not its station");
        far.motion.z = -450.0f;
        const auto [station_x, station_z] = station_point(ships[0], 90.0f, 400.0f * kBotFightInside);
        const float to_station = bearing_to(far.motion.x, far.motion.z, station_x, station_z);
        require(std::fabs(wrap180(bot_course(far, ships[0], 400.0f, 1, tuning) - to_station)) < 0.5f,
                "as it reaches gun range a warship sails for its station inside that range");
    }

    {
        // A friendly hull 100 m ahead, stopped; an enemy there costs nothing.
        std::vector<BattleShip> ships{ship_at(1, 0, 0, 0, true), ship_at(1, 0, 100, 90, true)};
        ships[0].motion.speed_mps = 5.0f;
        require(bot_spacing_cost(ships, 0, 0.0f) > 0.1f && bot_spacing_cost(ships, 0, 180.0f) == 0.0f,
                "a bot keeps its distance from a mate ahead and is free to open it");
        ships[1].team = 0;
        require(bot_spacing_cost(ships, 0, 0.0f) == 0.0f, "spacing is kept from mates only");
        ships[1].team = 1;
        ships[1].motion.z = 3000.0f;
        require(bot_spacing_cost(ships, 0, 0.0f) == 0.0f, "a distant mate costs nothing");
    }

    {
        BattleShip enemy = ship_at(0, 0, 0, 0, false);
        enemy.model.ship_size_x = 12.0f;
        const auto [beam_width, beam_depth] = presented_size(enemy, 0.0f, 90.0f);
        const auto [end_width, end_depth] = presented_size(enemy, 0.0f, 0.0f);
        require(std::fabs(beam_width - 40.0f) < 1e-3f && std::fabs(beam_depth - 12.0f) < 1e-3f &&
                    std::fabs(end_width - 12.0f) < 1e-3f && std::fabs(end_depth - 40.0f) < 1e-3f,
                "a hull shows its length on the beam and its beam end on");
    }

    {
        // Bot gunnery lookahead steps the server's
        // own model on the captain's commands, which a client never gets.
        const naval::ShipStats cutter = naval::basic_cutter_stats();
        naval::ShipMotion moving;
        moving.speed_mps = 6.0f;
        moving.sail = naval::SailState::Full;
        naval::ShipControl helm;
        helm.sail = naval::SailState::Full;
        helm.rudder = 1.0f;   // put over: the rudder's angle still reads 0
        const naval::NostalgiaSailingTuning none;
        const naval::ShipMotion commanded =
            lookahead_motion(moving, cutter, helm, naval::SailForces{}, none, false, false, false, 3.0f);
        naval::ShipControl seen = helm;
        seen.rudder = moving.rudder_position;   // all a client can read of the helm
        const naval::ShipMotion visible =
            lookahead_motion(moving, cutter, seen, naval::SailForces{}, none, false, false, false, 3.0f);
        require(std::fabs(wrap180(commanded.heading_deg)) > 1.0f && std::fabs(wrap180(visible.heading_deg)) < 0.01f,
                "the lookahead turns on the helm's command, which the rudder's broadcast angle does not show yet");
        const naval::ShipMotion still =
            lookahead_motion(moving, cutter, helm, naval::SailForces{}, none, false, false, false, 0.0f);
        require(still.x == moving.x && still.z == moving.z, "no time ahead is the present");
        // Dry shot holes (here because this self-test needs no
        // game data): a hole above the water is counted and kept, and leaks
        // only once the sea reaches it.
        naval::FloodingState flooded;
        naval::FloodingParams sure;
        sure.hole_probability = 1.0f;
        sure.hole_size = 1.0f;
        sure.leaks_limit = 10.0f;
        std::mt19937 holes(3);
        require(naval::open_hole(flooded, sure, naval::kBoardLeft, 1.2f, 0.0f, holes) && flooded.leaks.empty() &&
                    flooded.board_holes[naval::kBoardLeft] == 1 && flooded.underwater_holes[naval::kBoardLeft] == 0,
                "a hit above the sea is a hole, not a leak");
        naval::note_dry_hole(flooded, naval::kBoardLeft, -3.0f, 1.2f, 0.0f);
        require(naval::flood_dry_hole(flooded, sure, 0, holes) && flooded.dry_holes.empty() &&
                    flooded.board_holes[naval::kBoardLeft] == 0 && flooded.underwater_holes[naval::kBoardLeft] == 1 &&
                    flooded.leaks.size() == 1,
                "a dry hole the sea reaches becomes one leak");
        require(naval::open_hole(flooded, sure, naval::kBoardRight, -0.2f, 0.0f, holes) &&
                    flooded.underwater_holes[naval::kBoardRight] == 1,
                "a hit under the sea leaks");
        for (std::size_t i = 0; i < naval::kMaxDryHoles + 5; ++i) naval::note_dry_hole(flooded, 0, 0.0f, 1.0f, 0.0f);
        require(flooded.dry_holes.size() == naval::kMaxDryHoles, "a ship keeps at most kMaxDryHoles dry holes");

        // Crew focus counters: an active focus carries the sailors on its job
        // (and keeps full strength), an inactive one carries none.
        BattleShip crewed_skills = ship_at(0, 0, 0, 0, false);
        const auto add_module = [&](const char* slot, float base, float current) {
            naval::ModuleSlot module{};
            module.slot_id = naval::slot_id(slot);
            module.slot_name = slot;
            module.template_name = slot;
            module.base_hp = base;
            module.current_hp = current;
            crewed_skills.loadout.modules.push_back(module);
        };
        add_module("CREW", 250.0f, 250.0f);
        add_module("CREW_SKILL_1", 60.0f, 60.0f);
        add_module("CREW_SKILL_2", 20.0f, 20.0f);
        add_module("CREW_SKILL_3", 60.0f, 0.0f);
        add_module("CREW_SKILL_4", 20.0f, 0.0f);
        const auto skill_hp = [&](int skill) {
            return naval::find_module(crewed_skills.loadout, "CREW_SKILL_" + std::to_string(skill))->current_hp;
        };
        crewed_skills.crew_focus = 4u;
        require(sync_crew_skills(crewed_skills) && skill_hp(1) == 0.0f && skill_hp(2) == 0.0f &&
                    skill_hp(3) == 250.0f && skill_hp(4) == 0.0f &&
                    naval::module_hp_ratio(*naval::find_module(crewed_skills.loadout, "CREW_SKILL_3")) == 1.0f,
                "an active focus shows the sailors on its job at full strength; an inactive one shows none");
        naval::find_module(crewed_skills.loadout, "CREW")->current_hp = 99.6f;
        crewed_skills.crew_focus = 4u | 8u;
        require(sync_crew_skills(crewed_skills) && skill_hp(3) == 49.0f && skill_hp(4) == 49.0f &&
                    !sync_crew_skills(crewed_skills),
                "crew losses move the counters, in whole sailors; Survival and Boarding share the spare hands");
        naval::find_module(crewed_skills.loadout, "CREW")->current_hp = 0.0f;
        require(sync_crew_skills(crewed_skills) && skill_hp(3) == 1.0f &&
                    naval::module_hp_ratio(*naval::find_module(crewed_skills.loadout, "CREW_SKILL_3")) == 1.0f,
                "an active focus keeps one sailor, so it never loses its strength");

        // Promod's round hour holds: the client's hour (ChakaTime + GameTime)
        // stays on the drawn daylight hour however long the round runs.
        {
            const double saved = g_round_hour, saved_world = g_world_hour;
            g_world_hour = -1.0;
            g_round_hour = 10.5;
            const double hour_seconds = 10.5 * naval::world_clock::kDayRealSeconds / 24.0;
            bool held = true;
            for (float t : {0.0f, 60.0f, 900.0f, 2400.0f}) {
                held = held && std::fabs(battle_chaka_time(t) + t - hour_seconds) < 1e-3;
            }
            g_round_hour = saved;
            g_world_hour = saved_world;
            require(held && kPromodFirstHour >= 6.0 && kPromodLastHour <= 18.0,
                    "a Promod round is held at its daylight hour, however long it runs");
            const double rate = 24.0 / naval::world_clock::kDayRealSeconds;  // hours per second
            bool inside = true, smooth = true;
            double previous = sweep_hour(0.0, 0.0f);
            for (int step = 1; step <= 36000; ++step) {   // an hour of play, 0.1 s apart
                const double hour = sweep_hour(0.0, step * 0.1f);
                inside = inside && hour >= kPromodFirstHour - 1e-6 && hour <= kPromodLastHour + 1e-6;
                smooth = smooth && std::fabs(hour - previous) <= rate * 0.1 + 1e-3;
                previous = hour;
            }
            require(inside && smooth && std::fabs(sweep_hour(0.0, 0.0f) - kPromodFirstHour) < 1e-9 &&
                        std::fabs(sweep_hour(7.0, 0.0f) - kPromodLastHour) < 1e-9 &&
                        sweep_hour(7.0, 10.0f) < kPromodLastHour && sweep_hour(1.0, 10.0f) > sweep_hour(1.0, 0.0f),
                    "a daylight sweep runs at the world's speed, turns back at 9:00 and 16:00, and never leaves them");
            g_world_hour = -1.0;
            g_round_hour = -1.0;
            g_sweep_start = 3.0;
            const double at = sweep_hour(3.0, 42.0f);
            require(std::fabs(battle_chaka_time(42.0f) + 42.0f - at * naval::world_clock::kDayRealSeconds / 24.0) < 1e-2,
                    "the environment's ChakaTime shows the sweep's hour");
            g_sweep_start = -1.0;
            g_round_hour = saved;
            g_world_hour = saved_world;
        }

        // Random spawns: one drawn layout, mirrored across the wind.
        {
            std::mt19937 draws(7);
            SpawnLimits limits;
            bool fair = true, clear = true, inside = true, compact = true;
            for (int round = 0; round < 1200; ++round) {
                const std::size_t size = std::array<std::size_t, 4>{5, 8, 13, 25}[static_cast<std::size_t>(round / 300)];
                const float wind = std::uniform_real_distribution<float>(-180.0f, 180.0f)(draws);
                const auto spots = mirrored_spawns({size, size}, 60.0f, wind, limits, draws, 100.0f, -50.0f);
                const float wx = std::sin(wind * 3.14159265f / 180.0f), wz = std::cos(wind * 3.14159265f / 180.0f);
                float upwind[2] = {0.0f, 0.0f}, centre_gap = 0.0f;
                float centres[2][2] = {{0, 0}, {0, 0}};
                for (int team = 0; team < 2; ++team) {
                    for (const auto& spot : spots[team]) {
                        upwind[team] += spot.x * wx + spot.z * wz;
                        centres[team][0] += spot.x / static_cast<float>(size);
                        centres[team][1] += spot.z / static_cast<float>(size);
                    }
                }
                centre_gap = std::hypot(centres[0][0] - centres[1][0], centres[0][1] - centres[1][1]);
                for (std::size_t i = 0; i < size; ++i) {
                    const float a = std::fabs(wrap180(spots[0][i].heading - wind));
                    const float b = std::fabs(wrap180(spots[1][i].heading - wind));
                    fair = fair && std::fabs(a - b) < 0.05f;
                    for (int team = 0; team < 2; ++team) {
                        for (std::size_t j = i + 1; j < size; ++j) {
                            clear = clear && std::hypot(spots[team][i].x - spots[team][j].x,
                                                        spots[team][i].z - spots[team][j].z) >= 1.5f * 60.0f - 0.1f;
                        }
                        for (const auto& enemy : spots[1 - team]) {
                            clear = clear && std::hypot(spots[team][i].x - enemy.x, spots[team][i].z - enemy.z) >=
                                3.0f * 60.0f - 0.1f;
                        }
                    }
                }
                float reach = 0.0f;  // the farthest ship from its team's centre
                for (const auto& spot : spots[0]) reach = std::max(reach, std::hypot(spot.x - centres[0][0], spot.z - centres[0][1]));
                compact = compact && reach <= 5.0f * limits.gap_max * 60.0f;
                fair = fair && std::fabs(upwind[0] - upwind[1]) < 0.05f * static_cast<float>(size);
                inside = inside && centre_gap >= limits.distance_min - 1.0f;
            }
            require(fair && clear && inside,
                    "random spawns mirror one layout across the wind: same upwind, same angle to the wind, "
                    "ships clear of each other, the teams at least the host's distance apart");
            require(compact, "a team of up to 25 starts together, none far behind its own centre");
            std::mt19937 again(7), other(8);
            const auto first = mirrored_spawns({5, 4}, 50.0f, 30.0f, limits, again);
            const auto second = mirrored_spawns({5, 4}, 50.0f, 30.0f, limits, other);
            require(first[0].size() == 5 && first[1].size() == 4 &&
                        (first[0][0].x != second[0][0].x || first[0][0].heading != second[0][0].heading),
                    "uneven teams get their own counts, and another draw gives another layout");
        }

        // Repair kits' uses left go only to the ship's own captain.
        {
            naval::ShipLoadout kits;
            for (const char* slot : {"ARMOR_LEFT", "REPAIR_ARMOR", "CREW_SKILL_2"}) {
                naval::ModuleSlot module{};
                module.slot_id = naval::slot_id(slot);
                module.slot_name = module.template_name = slot;
                module.base_hp = module.current_hp = 3.0f;
                kits.modules.push_back(module);
            }
            std::vector<std::array<float, 2>> synced;
            std::vector<unsigned char> shown;
            const auto everything = make_ship_hp_delta(kits, synced, 1, &shown);
            kits.modules[1].current_hp = 2.0f;  // a repair used
            const auto used = make_ship_hp_delta(kits, synced, 2, &shown);
            const bool kit_hidden = shown.empty();
            kits.modules[2].base_hp = kits.modules[2].current_hp = 90.0f;  // sailors on the guns
            const auto crewed = make_ship_hp_delta(kits, synced, 3, &shown);
            const bool focus_hidden = shown.empty();
            kits.modules[0].current_hp = 1.0f;  // the hull hit
            const auto hit = make_ship_hp_delta(kits, synced, 4, &shown);
            require(everything.size() == 2 + 3 * 16 + 4 && crewed.size() == 2 + 16 + 4 && focus_hidden && used.size() == 2 + 16 + 4 && kit_hidden &&
                        hit.size() == 2 + 16 + 4 && shown == hit && owner_only_module(kits.modules[1]) &&
                        !owner_only_module(kits.modules[0]),
                    "a repair kit's uses and the crew focus go to their captain alone; every other module to every client");
        }

        // Who comes aboard mid-battle is told which masts are down or hurt.
        {
            naval::AttributeMap values;
            const std::array<float, 5> whole{300.0f, 200.0f, 100.0f, 300.0f, 100.0f};
            BattleShip rigged;
            rigged.scene_id = 7;
            for (std::size_t i = 0; i < whole.size(); ++i) {  // a mast of three sections, and one of two
                naval::MastSectionRef section;
                section.mast = i < 3 ? 1 : 2;
                section.section = static_cast<int>(i < 3 ? i : i - 3);
                section.hp_attribute = "TEST_SECTION_" + std::to_string(i);
                section.destruction_id = 10 + static_cast<int>(i);
                section.above = i == 2 || i == 4 ? -1 : static_cast<int>(i) + 1;
                section.centre = {0.0f, 5.0f * static_cast<float>(section.section), i < 3 ? 0.0f : 20.0f};
                rigged.model.sections.push_back(section);
                naval::AttributeDef value{};
                value.value = whole[i];
                values[section.hp_attribute] = value;
            }
            naval::ModuleSlot mast{};
            mast.slot_id = naval::slot_id("MAST");
            mast.slot_name = mast.template_name = "MAST";
            mast.attributes = std::make_shared<naval::AttributeMap>(values);
            rigged.loadout.modules.push_back(mast);
            init_rigging(rigged);
            // The section hit points and the destruction ids a client is sent.
            const auto told = [&](Viewer viewer, std::map<int, float>& hp) {
                std::vector<std::vector<int>> falls;
                for (const auto& event : make_masts_so_far(rigged, viewer)) {
                    const std::vector<unsigned char> context(event.begin() + 14, event.end());
                    std::int32_t type = 0;
                    std::memcpy(&type, event.data() + 2, sizeof(type));
                    if (type == kEventSyncMastHp) hp[context[0]] = read_f32(context.data() + 1);
                    else if (type == kEventSectionDestroy && context[0] == 0) falls.emplace_back(context.begin() + 1, context.end());
                }
                return falls;
            };
            std::map<int, float> hp;
            require(told(Viewer::Captain, hp).empty() && told(Viewer::Other, hp).empty() && hp.empty(),
                    "whole masts need no word to a newcomer");
            rigged.section_hp[3] = 200.0f;  // the second mast's foot hurt
            std::vector<int> lost;
            const auto first = fell_section(rigged, 2, lost), then = fell_section(rigged, 1, lost);  // the top, then the middle
            require(first == std::vector<unsigned char>{12} && then == std::vector<unsigned char>{11}, "each fall names its own sections");
            std::map<int, float> own, others;
            const auto own_falls = told(Viewer::Captain, own), others_falls = told(Viewer::Other, others);
            require(own_falls == std::vector<std::vector<int>>{{11, 12}} && others_falls == own_falls,
                    "a newcomer is told of a fallen mast once, from its lowest fallen section up, without its crash");
            require(own.size() == 3 && own.at(2 | (0 << 3)) == 200.0f && own.at(1 | (1 << 3)) == 0.0f && own.at(1 | (2 << 3)) == 0.0f,
                    "a captain is told the sections that are hurt, exactly");
            // 600 of 1000 left, on sections that had 700: each has 6/7.
            require(others.size() == 5 && std::fabs(others.at(1) - 300.0f * 6.0f / 7.0f) < 0.01f &&
                        std::fabs(others.at(2) - 300.0f * 6.0f / 7.0f) < 0.01f &&
                        std::fabs(others.at(2 | (1 << 3)) - 100.0f * 6.0f / 7.0f) < 0.01f &&
                        others.at(1 | (1 << 3)) == 0.0f && others.at(1 | (2 << 3)) == 0.0f,
                    "others are told one share for every section standing, and none for a fallen one");
        }

        // Leaks are decided against the sea the hull floats on (its own
        // averaged, lagged wave float), not the passing wave at the hit.
        {
            BattleShip floating = ship_at(0, 10.0f, 20.0f, 90.0f, false);  // heading east
            floating.wave.height = 0.4f;
            require(std::fabs(hull_sea_height(floating, 30.0f, 20.0f) - 0.4f) < 1e-4f,
                    "on a level float the sea is the float's height anywhere along the hull");
            floating.wave.roll_deg = 5.0f;   // starboard (south, heading east) higher
            const float starboard = hull_sea_height(floating, 10.0f, 15.0f);
            const float port = hull_sea_height(floating, 10.0f, 25.0f);
            floating.wave.roll_deg = 0.0f;
            floating.wave.pitch_deg = 5.0f;  // stern (west) higher
            require(starboard > 0.4f && port < 0.4f && hull_sea_height(floating, 0.0f, 20.0f) > 0.4f &&
                        hull_sea_height(floating, 20.0f, 20.0f) < 0.4f,
                    "the float plane tilts with the hull's wave pitch and roll as float_ship measures them");
        }

        // Falling back: a bot under kBotFallBackHealth makes for the far side
        // of a sounder mate from its enemy; with none, or once there, it fights.
        {
            const auto with_structure = [&](BattleShip ship, float ratio) {
                naval::ModuleSlot module{};
                module.slot_id = naval::slot_id("INTERNAL_STRUCTURE");
                module.slot_name = module.template_name = "INTERNAL_STRUCTURE";
                module.base_hp = 100.0f;
                module.current_hp = 100.0f * ratio;
                ship.loadout.modules.push_back(module);
                return ship;
            };
            std::vector<BattleShip> fleet{with_structure(ship_at(1, 0, 0, 0, true), 0.2f),
                                          ship_at(1, 0, -400, 0, true), ship_at(0, 0, 300, 180, false)};
            float heading = 0.0f;
            require(bot_fall_back(fleet, 0, fleet[2], heading) && std::fabs(wrap180(heading - 180.0f)) < 1.0f,
                    "a badly hurt bot falls back behind a sounder mate, away from the enemy");
            fleet[0].motion.z = -480.0f;
            require(!bot_fall_back(fleet, 0, fleet[2], heading), "once behind its mate it fights again");
            fleet[0].motion.z = 0.0f;
            fleet[1].flooding.sunk = true;
            require(!bot_fall_back(fleet, 0, fleet[2], heading), "with no mate to fall back on it fights on");
            fleet[1].flooding.sunk = false;
            fleet[0] = with_structure(ship_at(1, 0, 0, 0, true), 0.9f);
            require(!bot_fall_back(fleet, 0, fleet[2], heading), "a sound bot does not fall back");
        }

        // Standing a broadside down: short of crew with the enemy on one
        // beam, the far side stops reloading; otherwise every deck reloads.
        {
            BattleShip gunner = ship_at(1, 0, 0, 0, true);
            naval::DeckLayoutDeck right{}, left{}, bow{};
            right.side = 1;
            left.side = 2;
            bow.side = 0;
            gunner.model.decks = {right, left, bow};
            const std::uint16_t all = std::numeric_limits<std::uint16_t>::max();
            const std::uint16_t short_handed = bot_reloading_mask(gunner, 0.6f, 90.0f, false);
            require((short_handed & 1u) != 0 && (short_handed & 2u) == 0 && (short_handed & 4u) != 0 &&
                        (bot_reloading_mask(gunner, 0.6f, -90.0f, false) & 1u) == 0 &&
                        bot_reloading_mask(gunner, 1.0f, 90.0f, false) == all &&
                        bot_reloading_mask(gunner, 0.6f, 10.0f, false) == all &&
                        bot_reloading_mask(gunner, 0.6f, 90.0f, true) == all,
                    "a short-handed bot stands its far broadside down, not with a full crew, "
                    "the enemy ahead, or another enemy on the far side");
        }

        // Aim error: the skill's, a player's own aim where that is better,
        // never past the max miss and never better than kBotAimError.
        {
            BattleShip player = ship_at(0, 0, 0, 0, false);
            const float own = kBotAimError + kBotAimErrorSloppy * 0.3f;
            require(std::fabs(bot_aim_sigma(0.7f, player, true) - own) < 1e-6f,
                    "with too few shots measured, a bot aims at its skill");
            player.aim_gaps = {0.012f, 0.011f, 0.013f, 0.012f, 0.012f};  // a sharp shot
            const float matched = bot_aim_sigma(0.7f, player, true);
            require(matched < own && std::fabs(matched - 0.012f / kMedianGapPerSigma) < 1e-6f &&
                        bot_aim_sigma(0.7f, player, false) == own,
                    "a bot aims as well as a sharp player, only when matching is on");
            player.aim_gaps.assign(20, 0.3f);  // missing on purpose
            require(bot_aim_sigma(0.7f, player, true) == own,
                    "a player who misses on purpose gets the skill's bots, no worse");
            BattleShip bot_target = ship_at(0, 0, 0, 0, true);
            require(std::fabs(bot_aim_sigma(0.0f, bot_target, true, 0.02f) - 0.02f) < 1e-6f &&
                        bot_aim_sigma(1.0f, bot_target, true, 0.02f) == kBotAimError &&
                        bot_aim_sigma(0.5f, bot_target, true, 0.001f) == kBotAimError,
                    "the max miss caps any bot's error, never below kBotAimError");
        }

        BotAim ideal;
        ideal.distance = 400.0f;
        ideal.angle = 0.0f;
        require(aim_gap(400.0f, 0.0f, ideal) < 1e-3f && std::fabs(aim_gap(420.0f, 0.0f, ideal) - 20.0f) < 1e-3f &&
                    std::fabs(median_of({0.3f, 0.01f, 0.02f}) - 0.02f) < 1e-6f && median_of({}) == 0.0f,
                "aim accuracy measures a FIRE's gap from the ideal shot, and takes the median");
        BattleShip bare = ship_at(0, 0, 0, 0, true);
        require(!resolve_bot_aim(bare, 1, moving, {}, 0.0f, 0.0f).valid &&
                    !resolve_bot_aim(bare, 1, moving, [&](float) { return moving; }, 0.0f, 0.0f).valid,
                "a bot cannot aim without the server's lookahead or without guns");
    }

    {
        // The world-space rejects a shell's step meets first (step_far_from_ship,
        // segment_far_from_ship) pass over only steps the ship-space sphere
        // test rejects as well, whatever the hull's heading, pitch and roll.
        BattleShip hull = ship_at(0, 120.0f, -40.0f, 0, false);
        naval::ColliderBox box;
        box.layer = 16;
        box.centre = {0.0f, 3.0f, 2.0f};
        box.axes = {{{6.0f, 0.0f, 0.0f}, {0.0f, 4.0f, 0.0f}, {0.0f, 0.0f, 22.0f}}};
        hull.model.boxes.push_back(box);
        hull.collider_radius = -1.0f;
        std::mt19937 random(31);
        std::uniform_real_distribution<float> spread(-150.0f, 150.0f), angle(-180.0f, 180.0f), tilt(-12.0f, 12.0f),
            step(-40.0f, 40.0f);
        int rejected = 0, near = 0;
        bool sound = true;
        for (int trial = 0; trial < 20000; ++trial) {
            hull.motion.heading_deg = angle(random);
            hull.motion.pitch_deg = tilt(random);
            hull.motion.roll_deg = tilt(random);
            hull.motion.y = 0.1f * tilt(random);
            const Vec3 from{hull.motion.x + spread(random), 0.1f * spread(random), hull.motion.z + spread(random)};
            const Vec3 to = from + Vec3{step(random), 0.1f * step(random), step(random)};
            const bool exact_near = segment_near_origin(ship_world_to_point(hull.motion, from),
                                                        ship_world_to_point(hull.motion, to), collider_radius(hull));
            const Vec3 middle = (from + to) * 0.5f;
            const Vec3 half_step = (to - from) * 0.5f;
            const bool coarse = step_far_from_ship(middle, std::sqrt(dot(half_step, half_step)), hull);
            const bool fine = segment_far_from_ship(from, to, hull);
            sound = sound && !(exact_near && (coarse || fine)) && (!coarse || fine);
            rejected += fine ? 1 : 0;
            near += exact_near ? 1 : 0;
        }
        require(sound && rejected > 10000 && near > 500,
                "a shell's step is passed over in world space only when the hull's own sphere test misses it");
    }

    {
        // effective_motion into a ShipStats kept from another hull is the
        // fresh one's, every field and curve.
        BattleShip first = ship_at(0, 0, 0, 0, false), second = ship_at(1, 0, 0, 0, false);
        first.loadout.motion = naval::basic_cutter_stats();
        second.loadout.motion = naval::basic_cutter_stats();
        first.loadout.motion.turning_curve = {{0, 1, 0, 0}, {1, 2, 0, 0}, {2, 3, 0, 0}};
        second.loadout.motion.turning_curve = {{0, 5, 0, 0}};
        second.loadout.motion.max_roll_angle = 7.5f;
        naval::ShipStats kept, fresh;
        effective_motion(first, kept);
        effective_motion(second, kept);
        effective_motion(second, fresh);
        const auto same_curve = [](const std::vector<naval::CurveKey>& a, const std::vector<naval::CurveKey>& b) {
            return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(a[0])) == 0);
        };
        require(kept.turning_curve.size() == 1 && same_curve(kept.turning_curve, fresh.turning_curve) &&
                    same_curve(kept.sail_acceleration_curve, fresh.sail_acceleration_curve) &&
                    kept.max_roll_angle == fresh.max_roll_angle && kept.max_speed_mps == fresh.max_speed_mps &&
                    kept.turning_speed_deg == fresh.turning_speed_deg && kept.acceleration == fresh.acceleration,
                "a hull's handling worked out into kept storage is the same as worked out afresh");
        // The spacing costs from a decision's sines are the
        // costs worked out heading by heading.
        std::mt19937 random(41);
        std::uniform_real_distribution<float> place(-250.0f, 250.0f), angle(-180.0f, 180.0f), speed(-2.0f, 9.0f);
        std::vector<BattleShip> fleet;
        for (int index = 0; index < 12; ++index) {
            fleet.push_back(ship_at(static_cast<std::uint8_t>(index % 2), place(random), place(random), angle(random), true));
            fleet.back().motion.speed_mps = speed(random);
            fleet.back().motion.lateral_speed_mps = 0.1f * speed(random);
        }
        fleet[3].flooding.sunk = true;
        std::vector<HeadingTrig> trig;
        heading_trig(fleet, trig);
        bool same_costs = true;
        int costly = 0;
        for (std::size_t index = 0; index < fleet.size(); ++index) {
            for (int degrees = 0; degrees < 360; degrees += 5) {
                const float heading = static_cast<float>(degrees);
                const float c = bot_spacing_cost(fleet, index, heading), d = bot_spacing_cost(fleet, index, heading, &trig);
                same_costs = same_costs && std::memcmp(&c, &d, sizeof c) == 0;
                costly += c > 0.0f ? 1 : 0;
            }
        }
        require(same_costs && costly > 20,
                "a bot's spacing costs from its decision's sines are the very same floats");
        std::vector<unsigned char> buffer(200, 9);
        make_universal_ship_hq_update(buffer, 3.5f, second);
        require(buffer == make_universal_ship_hq_update(3.5f, second),
                "a captain's own transform built into a kept buffer is the one built afresh");
    }

    {
        // A late join builds only the new rows (extend_roster): they must
        // land where building and placing the whole roster puts them, with
        // and without captains astern, on open water and moved off land.
        std::mt19937 random(5150);
        naval::BattleTerrain island;
        island.active = true;
        island.units_per_pixel = 10.0;
        island.window.map_width = island.window.map_height = 4096;
        island.window.width = island.window.height = 200;
        island.window.left = 2048 - 100;
        island.window.top = 2048 - 100;
        island.window.alpha.assign(200 * 200, 0);
        for (int row = 60; row < 140; ++row)
            for (int column = 60; column < 140; ++column) island.window.alpha[row * 200 + column] = 200;
        island.index_blocks();
        bool same_places = true, moved = false;
        for (int round = 0; round < 40; ++round) {
            Config layout_config;
            layout_config.captains_astern = round % 2 == 1;
            const naval::BattleTerrain* terrain = round % 4 >= 2 ? &island : nullptr;
            const std::size_t fighting = 1 + random() % 6, joining = 1 + random() % 4;
            std::vector<RosterEntry> rows(fighting + joining);
            std::vector<BattleShip> whole;
            for (auto& row : rows) {
                row.team = static_cast<std::uint8_t>(random() % 2);
                row.bot = random() % 2 == 0;
                BattleShip ship;
                ship.team = row.team;
                ship.bot = row.bot;
                ship.model.hull_length = 20.0f + static_cast<float>(random() % 60);
                ship.model.hull_height = 5.0f + static_cast<float>(random() % 10);
                whole.push_back(ship);
            }
            // The rows already fighting, out at sea, a bot taken over since.
            std::vector<BattleShip> sailing(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(fighting));
            for (auto& ship : sailing) {
                ship.motion.x = 900.0f;
                ship.motion.heading_deg = 77.0f;
                ship.bot = !ship.bot;  // the layout goes by the roster row
            }
            std::vector<BattleShip> late = late_join_layout(rows, sailing);
            late.insert(late.end(), whole.begin() + static_cast<std::ptrdiff_t>(fighting), whole.end());
            place_new_battle(whole, layout_config, terrain);
            place_new_battle(late, layout_config, terrain, fighting);
            for (std::size_t index = fighting; index < whole.size(); ++index) {
                same_places = same_places && late[index].motion.x == whole[index].motion.x &&
                    late[index].motion.z == whole[index].motion.z &&
                    late[index].motion.heading_deg == whole[index].motion.heading_deg;
            }
            moved = moved || (terrain != nullptr && whole[0].motion.z != 0.0f);
        }
        require(same_places && moved,
                "a late join's new rows take the places a rebuild of the whole roster gives them");
    }

    {
        // The water gauge without a copy of the loadout (water_gauge_hp):
        // the same SHIP_DATACORE_SYNC bytes, and the same synced state, as
        // the delta of the copy with_water_gauge makes.
        BattleShip ship;
        const auto module = [](const char* slot, const char* item, float base, float current) {
            naval::ModuleSlot made{};
            made.slot_name = slot;
            made.template_name = item;
            made.base_hp = base;
            made.current_hp = current;
            return made;
        };
        ship.loadout.modules = {module("ARMOR_LEFT", "a", 900.0f, 900.0f), module("STRUCTURE", "s", 3000.0f, 2800.0f),
                                module("REPAIR_HULL", "r", 3.0f, 3.0f), module("SAIL", "v", 500.0f, 500.0f)};
        std::vector<std::array<float, 2>> copied_synced, shown_synced;
        bool same = true;
        int sent = 0;
        const std::pair<float, bool> levels[] = {{0.0f, false}, {0.0f, false}, {0.003f, false}, {0.25f, false},
                                                 {0.6f, false}, {0.98f, false}, {1.0f, false}, {1.0f, true}};
        for (std::size_t step = 0; step < std::size(levels); ++step) {
            ship.flooding.water = levels[step].first;
            ship.flooding.sunk = levels[step].second;
            if (step == 4) ship.loadout.modules[2].current_hp = 2.0f;  // a kit used: owner-only
            if (step == 5) ship.loadout.modules[1].current_hp = 2500.0f;  // the hull hit
            std::vector<unsigned char> copied_public, shown_public;
            const auto stamp = static_cast<std::int32_t>(step + 1);
            const auto copied = make_ship_hp_delta(with_water_gauge(ship), copied_synced, stamp, &copied_public);
            const auto shown = make_ship_hp_delta(ship.loadout, shown_synced, stamp, &shown_public, water_gauge_hp(ship));
            same = same && copied == shown && copied_public == shown_public && copied_synced == shown_synced;
            sent += copied.empty() ? 0 : 1;
        }
        BattleShip bare;  // no STRUCTURE: nothing changes
        bare.loadout.modules = {module("ARMOR_LEFT", "a", 900.0f, 450.0f)};
        bare.flooding.water = 0.5f;
        std::vector<std::array<float, 2>> bare_copied, bare_shown;
        same = same && water_gauge_hp(bare).index == static_cast<std::size_t>(-1) &&
            make_ship_hp_delta(with_water_gauge(bare), bare_copied, 1) ==
                make_ship_hp_delta(bare.loadout, bare_shown, 1, nullptr, water_gauge_hp(bare));
        require(same && sent == 7 && ship.loadout.modules[1].current_hp == 2500.0f,
                "the water gauge's SHIP_DATACORE_SYNC is the same without a copy of the loadout");
    }

    {
        // A leak's repair reads the step's own handling while it is fresh,
        // and works it out again otherwise: the same top speed either way.
        BattleShip ship;
        ship.loadout.motion.max_speed_mps = 6.5f;
        std::vector<naval::ShipStats> step_stats(2);
        for (auto& stats : step_stats) effective_motion(ship, stats);
        naval::ShipStats scratch;
        scratch.max_speed_mps = -1.0f;
        const std::vector<bool> fresh{true, true}, stale{true, false}, short_list{true};
        const naval::ShipStats& cached = leak_repair_motion(ship, 0, step_stats, fresh, scratch);
        const bool untouched = scratch.max_speed_mps == -1.0f;
        const naval::ShipStats& again = leak_repair_motion(ship, 1, step_stats, stale, scratch);
        const naval::ShipStats& other = leak_repair_motion(ship, 0, step_stats, short_list, scratch);
        const naval::ShipStats& beyond = leak_repair_motion(ship, 2, step_stats, fresh, scratch);
        require(&cached == &step_stats[0] && untouched && &again == &scratch && &other == &scratch &&
                    &beyond == &scratch && cached.max_speed_mps == 6.5f && scratch.max_speed_mps == 6.5f,
                "a leak's repair reads this step's handling while it is current, else works it out again");
    }

    if (!passed) return 1;
    LogLine() << "Bot self-test passed\n";
    return 0;
}

int run_nostalgia_sailing_self_test(const Config& config) {
    bool passed = true;
    const auto require = [&](bool condition, const char* description) {
        if (!condition) {
            std::cerr << "Nostalgia sailing self-test failed: " << description << "\n";
            passed = false;
        }
    };

    naval::AttributeMap globals;
    std::string error;
    if (!naval::load_global_variables(config.database, globals, error)) {
        std::cerr << "Nostalgia sailing self-test needs its Database: " << error << "\n";
        return 1;
    }
    naval::ShipLoadout loadout;
    if (!naval::load_ship_loadout(config.database, "BasicCutter", loadout, error)) {
        std::cerr << "Nostalgia sailing self-test needs BasicCutter: " << error << "\n";
        return 1;
    }
    naval::ShipModel model;
    if (!naval::load_loadout_model(config.ship_data, loadout, model, error)) {
        std::cerr << "Nostalgia sailing self-test needs the extracted ship catalog: " << error << "\n";
        return 1;
    }
    const naval::NostalgiaSailingTuning tuning = nostalgia_sailing_tuning(globals);
    require(!model.masts.empty() && !model.masts.front().sails.empty(),
            "the NOSTALGIA catalog supplies per-sail rising thresholds");
    require(loadout.motion.use_new_inertia && loadout.motion.physics_acc_coef > 0.0f &&
                loadout.motion.turning_speed_rheas_deg > 0.0f &&
                loadout.motion.staysails_drift > 0.0f,
            "BasicCutter supplies the retired inertia, mast-turn and staysail attributes");
    require(!tuning.sails_area_to_speed_curve.empty() && !tuning.speed_yard_power_curve.empty(),
            "the NOSTALGIA global sailing curves load");
    require(tuning.wind_shadow_length_multiplier > 0.0f &&
                !tuning.wind_shadow_main_sail_curve.empty() &&
                !tuning.wind_shadow_distance_to_strength_curve.empty(),
            "the NOSTALGIA global wind-shadow profile loads");

    constexpr float kWindHeading = 135.0f;
    const float ship_wind = naval::ship_wind_angle(0.0f, kWindHeading);
    const naval::YardState trimmed = auto_trimmed_yards(model, ship_wind);
    const naval::SailForces low = naval::nostalgia_sail_forces(
        model, ship_wind, trimmed, 25.0f, false);
    const naval::SailForces full = naval::nostalgia_sail_forces(
        model, ship_wind, trimmed, 100.0f, false);
    const naval::SailForces depowered = naval::nostalgia_sail_forces(
        model, ship_wind, trimmed, 100.0f, true);
    require(low.overall_sails_weight > 0.0f && full.overall_sails_weight > low.overall_sails_weight,
            "sail thresholds change mast area between low and full sail");
    require(depowered.overall_sails_weight > 0.0f &&
                depowered.overall_sails_weight < full.overall_sails_weight,
            "DEPOWER keeps rotatable sails while furling fixed sails");

    // ServerShipController: making sail (level 0 -> 100) uses
    // SAIL_RISING_SPEED (10.5 on the Cutter), shortening it
    // SAIL_DECREASING_SPEED (5.3).
    naval::ShipMotion rate_motion;
    naval::update_nostalgia_sail_level(rate_motion, loadout.motion, naval::SailState::Full, 2.0f);
    require(std::fabs(rate_motion.sail_level_percent - 2.0f * loadout.motion.sail_rising_speed) < 0.001f,
            "making sail advances at the retired controller's SAIL_RISING_SPEED");
    const float made = rate_motion.sail_level_percent;
    naval::update_nostalgia_sail_level(rate_motion, loadout.motion, naval::SailState::Stop, 1.0f);
    require(std::fabs(rate_motion.sail_level_percent - (made - loadout.motion.sail_decreasing_speed)) < 0.001f,
            "shortening sail uses SAIL_DECREASING_SPEED");

    auto apply_sails_area_curve = [&](naval::SailForces forces, float angle) {
        if (tuning.sails_area_to_speed_curve.empty()) return forces;
        const naval::YardState automatic = auto_trimmed_yards(model, angle);
        const naval::SailForces automatic_forces = naval::nostalgia_sail_forces(
            model, angle, automatic, 100.0f, false);
        if (std::fabs(automatic_forces.forward) > 1e-5f) {
            const float ratio = forces.forward / automatic_forces.forward;
            forces.forward *= 1.0f + evaluate_curve_or(
                tuning.sails_area_to_speed_curve, ratio, 0.0f);
        }
        return forces;
    };

    naval::ShipMotion motion;
    naval::ShipControl control;
    control.sail = naval::SailState::Full;
    control.rudder = 0.65f;
    naval::YardState yards;
    constexpr float kStep = 0.05f;
    for (int tick = 0; tick < 520; ++tick) {
        const float angle = naval::ship_wind_angle(motion.heading_deg, kWindHeading);
        naval::step_yards(yards, model, loadout, 0.0f, 0.0f, angle, kStep);
        naval::update_nostalgia_sail_level(motion, loadout.motion, control.sail, kStep);
        naval::SailForces forces = naval::nostalgia_sail_forces(
            model, angle, yards, motion.sail_level_percent, false);
        forces = apply_sails_area_curve(forces, angle);
        naval::step_nostalgia_ship(motion, loadout.motion, control, forces, tuning, false, false, kStep);
    }
    require(motion.sail_level_percent >= 99.99f && std::isfinite(motion.speed_mps) &&
                std::isfinite(motion.x) && std::isfinite(motion.z),
            "continuous sail raising and new-inertia movement remain finite");
    require(std::fabs(motion.speed_mps) > 0.1f && std::fabs(motion.heading_deg) > 0.1f,
            "wind force moves and a rudder turns the NOSTALGIA ship");

    naval::YardState manual_yards = trimmed;
    // A zero-degree square yard has no lateral lever arm. A held manual
    // deflection is the actual manoeuvre that produces mast torque.
    manual_yards.front = 25.0f;
    manual_yards.front_manual = true;
    const naval::SailForces manual_forces = naval::nostalgia_sail_forces(
        model, ship_wind, manual_yards, 100.0f, false);
    naval::ShipMotion manual_motion;
    manual_motion.speed_mps = 3.0f;
    naval::ShipControl manual_control;
    manual_control.sail = naval::SailState::Full;
    naval::step_nostalgia_ship(manual_motion, loadout.motion, manual_control,
                               manual_forces, tuning, true, false, 1.0f);
    require(std::isfinite(manual_forces.front_mast_torque) &&
                std::fabs(manual_motion.mast_turn_speed_deg) > 0.001f,
            "manual yards transfer Nostalgia mast torque into ship turning");

    // steeringTurningSpeedSignCoef: the same starboard helm turns a player's
    // hull to starboard ahead and to port astern; a bot never flips.
    const auto helm_turn = [&](float forward_force, bool bot) {
        naval::ShipMotion helm_motion;
        naval::ShipControl helm_control;
        helm_control.rudder = 1.0f;
        naval::SailForces helm_forces;
        helm_forces.forward = forward_force;
        for (int tick = 0; tick < 400; ++tick) {
            naval::step_nostalgia_ship(helm_motion, loadout.motion, helm_control, helm_forces,
                                       tuning, false, bot, kStep);
        }
        return helm_motion.final_turn_speed_deg;
    };
    require(helm_turn(0.8f, false) > 0.0f && helm_turn(-0.8f, false) < 0.0f &&
                helm_turn(-0.8f, true) > 0.0f,
            "a player's helm reverses while the NOSTALGIA hull backs");

    // ServerShipController casts each windward hull's skewed downwind
    // quadrilateral onto the three probes of a leeward hull.
    naval::ShipMotion windward;
    naval::ShipMotion leeward;
    constexpr float kShadowWindHeading = 45.0f;
    leeward.x = model.ship_size_y * 0.70710678f;
    leeward.z = model.ship_size_y * 0.70710678f;
    const float downwind_angle = naval::ship_wind_angle(windward.heading_deg, kShadowWindHeading);
    const naval::YardState downwind_yards = auto_trimmed_yards(model, downwind_angle);
    const float shadow_coeff = naval::nostalgia_wind_shadow_coefficient(
        model, downwind_angle, downwind_yards, 100.0f, false, tuning);
    float shadow_distance = -1.0f;
    const float shadow_coverage = naval::nostalgia_wind_shadow_coverage(
        model, windward, model, leeward, kShadowWindHeading,
        model.ship_size_y * tuning.wind_shadow_length_multiplier, shadow_distance);
    leeward.x = model.ship_size_x * 10.0f;
    float clear_distance = -1.0f;
    const float clear_coverage = naval::nostalgia_wind_shadow_coverage(
        model, windward, model, leeward, kShadowWindHeading,
        model.ship_size_y * tuning.wind_shadow_length_multiplier, clear_distance);
    require(shadow_coeff > 0.0f && shadow_coverage > 0.0f && shadow_distance > 0.0f &&
                clear_coverage == 0.0f,
            "a downwind ship receives, and a side-by-side ship avoids, Nostalgia wind shadow");

    if (!passed) return 1;
    LogLine() << "Nostalgia sailing self-test passed: " << loadout.visual_name
              << ", " << model.masts.size() << " masts, full force=" << full.forward
              << ", speed=" << motion.speed_mps << " m/s\n";
    return 0;
}

// A captain keeps its roster slot through a short connection loss so a
// reconnect resumes the same battle state rather than restarting it.
struct BattleClient {
    RakNet::RakNetGUID guid;
    std::string name;
    int ship = -1;
    bool connected = false;
    bool spawned = false;
    bool hold_sent = false;
    bool water_clock_forced = false;
    bool spectator = false;
    std::int32_t next_reliable_sequence = 0;
    std::uint16_t demo_id = 0;  // this connection in the server's demo; 0: not in one
    std::chrono::steady_clock::time_point last_input_at{};
    std::chrono::steady_clock::time_point disconnected_at{};
    std::uint64_t inputs = 0;
    // Chat lines, notices about refused lines, and spawn requests (each
    // resends every SHIP_INIT) per captain.
    naval::guard::TokenBucket chat{kChatLinesPerSecond, kChatBurst};
    naval::guard::TokenBucket chat_notices{0.2, 1.0};
    naval::guard::TokenBucket spawns{kJoinsPerSecond, kJoinBurst};
};

// The roster's #nochat names, read again only when the roster file changes.
class RosterNoChat {
public:
    const std::vector<std::string>& names(const std::string& roster) {
        std::error_code error_code;
        const auto written = std::filesystem::last_write_time(roster, error_code);
        const auto size = error_code ? 0 : std::filesystem::file_size(roster, error_code);
        if (error_code) {
            loaded_ = false;
            names_.clear();
        } else if (!loaded_ || written != written_ || size != size_) {
            names_ = read_roster_no_chat(roster);
            loaded_ = true;
            written_ = written;
            size_ = size;
        }
        return names_;
    }

private:
    bool loaded_ = false;
    std::filesystem::file_time_type written_{};
    std::uintmax_t size_ = 0;
    std::vector<std::string> names_;
};

// A volley's ball waiting for its fire time (schedule_fired_bullets).
struct ScheduledBullet {
    int shooter = 0;
    PlannedBullet plan;
    int shot_id = 0;
    unsigned char bullet_id = 0;
    unsigned char fire_mode = 0;
    float fire_time = 0.0f;
};

// The battle's traffic and fire totals, logged with the status line.
struct BattleCounters {
    std::uint64_t inputs_rejected = 0, fires = 0, fires_rejected = 0, projectiles = 0,
                  hits = 0, water = 0, other = 0;
    float damage = 0.0f;
};

// Land for a battle drawn over the open world: the window of the open-world
// map around the roster's centre, read again for every battle. `last` is the
// last window read, so a battle on the same centre does not decode the map
// again (~0.15 s of CPU each time).
constexpr double kTerrainReach = 20000.0;   // battle units each way

void load_battle_terrain(const Config& config, naval::BattleTerrain& terrain, naval::BattleTerrain& last) {
    terrain.active = false;
    double x = 0.0;
    double z = 0.0;
    if (config.heightmap.empty() || !read_roster_terrain(config.roster, x, z)) {
        return;
    }
    if (last.active && last.centre_x == x && last.centre_z == z) {
        terrain = last;
        LogLine() << "Terrain: battle at open-world (" << x << ", " << z << ")\n";
        return;
    }
    std::string terrain_error;
    if (!terrain.load(config.heightmap, config.units_per_pixel, x, z, kTerrainReach, terrain_error)) {
        std::cerr << "Terrain not loaded (open-sea battle): " << terrain_error << "\n";
        return;
    }
    last = terrain;
    LogLine() << "Terrain: battle at open-world (" << x << ", " << z << ")\n";
}

// A port assault's hold time (``#hold``: the team that may be empty, and for
// how long) and capture zone (``#zone``: who must hold it, how long, how
// near), read from the roster for every battle; the zone's progress.
struct PortHold {
    float seconds = 0.0f;
    int team = -1;
    std::string zone_carrier;
    float zone_radius = 0.0f;
    float zone_required = 0.0f;
    float zone_held = 0.0f;
    bool zone_placed = false;
    float zone_x = 0.0f;
    float zone_z = 0.0f;

    void load(const std::string& roster) {
        seconds = 0.0f;
        team = -1;
        if (read_roster_hold(roster, seconds, team)) {
            LogLine() << "Hold: team " << team << " may be empty for " << seconds << " s\n";
        } else {
            seconds = 0.0f;
            team = -1;
        }
        zone_carrier.clear();
        zone_held = 0.0f;
        zone_placed = false;
        if (read_roster_zone(roster, zone_radius, zone_required, zone_carrier)) {
            LogLine() << "Zone: " << zone_carrier << " must hold " << zone_required << " s within "
                      << zone_radius << " m\n";
        }
    }
};

// One battle server instance: what run_battle kept in locals and closures,
// as members and methods. run() is the old function body: the set-up, then
// the loop that steps the battle and answers its clients.
class BattleServer {
public:
    explicit BattleServer(const Config& config_) : config(config_) {}
    BattleServer(const BattleServer&) = delete;
    BattleServer& operator=(const BattleServer&) = delete;
    int run();
    // tests/battle_server_tests.cpp reaches the state and the steps directly.
    friend struct BattleServerTest;

private:
    int start();
    void serve_once();
    void run_control_checks();
    void enforce_battle_deadlines();
    void poll_packets();
    void close_silent_connections();
    void expire_reconnects();
    void keep_result_fresh();
    void step_when_ready();
    void wait_for_next_poll();

    const Config& config;

    using Clock = std::chrono::steady_clock;

    const std::string password = config.instance_id + "|" + config.campaign_id;


    naval::CombatTables tables;

    std::string tables_error;

    naval::AttributeMap globals;

    // NOSTALGIA's GlobalVariables replace the live ones for the sailing tuning.
        naval::AttributeMap sailing_globals{};

        naval::NostalgiaSailingTuning sailing_tuning{};

    // The open world writes a roster just before it sends captains here, so
    // none may exist yet; a roster that does exist must be valid.
    std::vector<RosterEntry> roster;

    std::vector<BattleShip> ships;

    std::string error;

    // Land for this battle (load_battle_terrain), and the last window read.
    naval::BattleTerrain terrain;

    naval::BattleTerrain loaded_terrain;

    auto load_terrain() { load_battle_terrain(config, terrain, loaded_terrain); }

    // A port assault's hold time and capture zone (PortHold); none for
    // every other battle.
    PortHold hold;
    auto load_hold() { hold.load(config.roster); }

    BotTuning bot_tuning;

    std::mt19937 bot_random = std::mt19937(std::random_device{}());

    auto load_bot_tuning() {
        bot_tuning = read_roster_bots(config.roster, 1.0f);
        LogLine() << "Bots: skill " << bot_tuning.skill << ", rank " << bot_rank(bot_tuning.skill) << "\n";
    }


        RakNet::RakPeerInterface* peer{};

    RakNet::SocketDescriptor socket = RakNet::SocketDescriptor(config.port, config.bind.c_str());


    // Only addresses the lobby has listed may open a connection. The lobby
    // writes them in the roster ("#addr"/"#allow"); re-read whenever the
    // roster might have changed. The lobby knows each player's address before
    // it hands out the battle endpoint. Open-world battles keep this off; an
    // empty list leaves it inert.
    // Each listed IP may hold its captains' seats (#addr) plus the watchers
    // the lobby bound to it, plus kPerIpSpare connections (RakNet counts
    // half-open slots too).
    std::map<std::string, unsigned> allowed_addresses;

    std::map<std::string, std::string> promod_watcher_addresses;
  // watcher name -> IP, when the lobby gave it
    // The roster's header lines the 100 ms checks need, from one snapshot of
    // the file (file_snapshot.h): read again only when the file changes,
    // and kept as last read while it cannot be read.
    naval::FileSnapshot roster_snapshot;
    std::string roster_generation;
    std::set<std::string> roster_allow;
    std::map<int, std::string> roster_addresses;
    std::map<int, std::string> roster_tokens;
    bool roster_tokens_required = false;

    // Whether the roster has been read at all.
    auto refresh_roster_header() -> bool {
        if (roster_snapshot.refresh(config.roster)) {
            std::istringstream text(roster_snapshot.text());
            roster_generation = read_battle_generation(text);
            text = std::istringstream(roster_snapshot.text());
            roster_allow = read_roster_allow(text);
            text = std::istringstream(roster_snapshot.text());
            roster_addresses = read_roster_addresses(text);
            text = std::istringstream(roster_snapshot.text());
            roster_tokens = read_roster_tokens(text, roster_tokens_required);
        }
        return roster_snapshot.read_once();
    }

    auto refresh_allow_list() {
        if (!config.promod) return;
        // A roster that cannot be read now (the lobby replacing it) keeps
        // the last list: an empty one would switch the restriction off.
        if (!refresh_roster_header()) return;
        std::map<std::string, unsigned> next;
        for (const std::string& ip : roster_allow) next[ip] = kPerIpSpare;
        for (const auto& [slot, ip] : roster_addresses) {
            (void) slot;
            ++next[ip];
        }
        // A watcher's address (from the lobby's "watch" command) gets a slot
        // of its own; it can only add to a list that is already on, so it
        // never switches the filter on by itself.
        const bool restricted = !next.empty();
        for (const auto& [name, ip] : promod_watcher_addresses) {
            (void) name;
            if (next.count(ip)) ++next[ip];
            else if (restricted) next[ip] = kPerIpSpare;
        }
        if (next == allowed_addresses) return;
        allowed_addresses = std::move(next);
        // In one step under RakNet's lock: built in place, the list would be
        // empty for a moment, which RakNet reads as "filter off".
        std::vector<const char*> ips;
        std::vector<unsigned> limits;
        for (const auto& [ip, limit] : allowed_addresses) {
            ips.push_back(ip.c_str());
            limits.push_back(limit);
        }
        if (allowed_addresses.empty()) peer->SetIncomingConnectionsRestricted(false);
        peer->ReplaceAllowedIncomingAddresses(ips.data(), limits.data(), static_cast<unsigned>(ips.size()));
        if (!allowed_addresses.empty()) peer->SetIncomingConnectionsRestricted(true);
    }


    using Client = BattleClient;

    std::vector<Client> clients;

    // Per connection (RakNetGUID): its packet budget, the joins it may send,
    // the deadline for its first valid join, and its share of the log.
    naval::guard::PeerBudget peer_budget = naval::guard::PeerBudget(kPeerPacketsPerSecond, kPeerPacketBurst, kPeerAbuseDrops,
                                         kPeerAbuseWindow);

    std::map<std::uint64_t, naval::guard::TokenBucket> join_buckets;

    naval::guard::JoinDeadline join_deadline = naval::guard::JoinDeadline(config.join_timeout);

    naval::guard::LogThrottle peer_log = naval::guard::LogThrottle(5, std::chrono::milliseconds(10000));

    // A log line about a peer's bad traffic: the first five per peer every
    // 10 s, then one line with the count held back.
    auto log_peer(std::uint64_t key, const std::string& line) {
        std::uint64_t held = 0;
        const bool shown = peer_log.allow(key, Clock::now(), &held);
        if (held > 0) LogLine() << "(" << held << " more such lines from that peer held back)\n";
        if (shown) LogLine() << naval::guard::field_text(line) << "\n";
    }

    static auto address_key(const RakNet::Packet* packet) {
        return static_cast<std::uint64_t>(std::hash<std::string>{}(packet->systemAddress.ToString(false))) | 1u;
    }

    // The roster's #nochat names, read again only when the roster file changes.
    RosterNoChat no_chat_cache;

    auto roster_no_chat() -> const std::vector<std::string>& { return no_chat_cache.names(config.roster); }

    std::map<int, std::string> promod_tokens;
  // Promod: slot -> join token (#token), optional
    bool promod_tokens_required = false;

    std::map<std::string, int> promod_reservations;

    std::map<std::string, int> promod_watchers;

    // Promod: sunk captain -> the living bot's ship of their team they steer.
    std::map<std::string, int> promod_commands;

    std::vector<BattleShip> promod_archived;

    int promod_ack = 0;

    // A team that gave the round up (supervisor "concede": its captains' vote,
    // or a captainless side down to its last ship); -1 while both fight.
    int promod_conceded = -1;

    // Promod: bots a captain just took over, whose chain or canister goes
    // back to ball (a bot loads chain for a chase; the captain did not).
    std::vector<int> promod_ball_ammo;

    std::string promod_error;

    bool battle_running = false;

    bool battle_over = false;
    float sure_fire = config.sure_fire;  // --sure-fire, until it has happened
    // --bot-chat: the answers, the next one, who spoke last on each team, and the one
    // being given: when (-1: none), to which team and in which chat.
    std::vector<std::string> bot_chat;
    std::size_t bot_chat_next = 0;
    std::array<int, 2> bot_chat_speaker{-1, -1};
    float bot_chat_at = -1.0f;
    int bot_chat_team = 0;
    unsigned char bot_chat_action = kAllChat;

    float battle_over_at = -1.0f;

    std::vector<float> leave_available_at;

    std::vector<bool> leave_activity_announced;

    // Per target roster index: the player-ship index which has its wreck hold
    // open, or -1. The UI releases it on close; disconnects clear it too.
    std::vector<int> wreck_locks;

    // A disconnected player's ship remains in the result, but NPCs neither
    // select it nor damage it while its reconnect window is open.  Timed-out
    // names stay in the result until the open world settles them.
    std::vector<bool> player_paused;

    std::vector<std::string> timed_out_players;

    int win_team = -1;

    float next_result_write = 0.0f;

    const std::string result_file = result_path(config.roster);

    // Writes x.result off the tick thread (result_writer.h). The roster is
    // read there too, just before each write: never an old battle's
    // snapshot over a newly assigned roster.
    naval::ResultWriter result_writer{
        write_battle_result,
        [roster = config.roster](const std::string& generation) {
            return read_battle_generation(roster) == generation;
        }};

    // Promod: x.state, the lobby's view of the battle (promod_control), on a
    // writer of its own: rebuilt every 100 ms, it would otherwise replace a
    // result still waiting in result_writer's one-text mailbox. The lobby
    // polls it for the ack of each command, so nothing waits for its write.
    const std::string state_file = config.roster + ".state";
    naval::ResultWriter state_writer{write_battle_result, nullptr};

    std::string battle_generation;

    // The server's own demo of the round, and the last connection's number in it.
    naval::BattleDemo demo;
    std::uint16_t demo_ids = 0;

    std::string campaign_id = config.campaign_id;
  // Promod: replaced each round by #campaign
    std::map<int, std::string> promod_addresses;
    // Promod: slot -> IP bound by #addr
        Clock::time_point battle_started_at{};

        Clock::time_point next_step_at{};

        Clock::time_point last_environment_at{};

        Clock::time_point last_sweep_at{};

        Clock::time_point last_status_at{};

    // The latest a step ran after its due time since the last status line
    // (sleep overshoot and long steps; shown as late=... ms).
    Clock::duration worst_step_lateness{};

        Clock::time_point last_sync_flush_at{};

    int steps_since_ship_update = 0;

    float next_wind_shadow_update = 0.0f;

    // `water` is what every step reads (battle_water.h).
    naval::WaterKeyframes water_frames = naval::WaterKeyframes(naval::battle_ocean_params());

    naval::WaterSim& water = water_frames.water();

    auto advance_water(std::uint32_t water_ms) { water_frames.advance(water_ms); }

    bool wind_pinned = config.wind_pinned;

    std::int16_t wind_heading = config.wind;

    // The client lerps the raw degree number (battle_wind.h).
    auto follow_heading(int degrees) { return naval::wind::follow_heading(wind_heading, degrees); }

    // Promod has no open world to keep the wind in step with: each round
    // starts the schedule at a phase drawn from the server's own randomness.
    std::mt19937 wind_random = std::mt19937(std::random_device{}());
    double wind_phase = 0.0;

    auto refresh_wind(bool rebase) {
        if (wind_pinned) {
            if (rebase) {
                wind_heading = config.wind;
            }
            return;
        }
        if (rebase && config.promod) {
            wind_phase = std::uniform_real_distribution<double>(0.0, 30.0 * 86400.0)(wind_random);
        }
        const int degrees = naval::wind::sample_at(naval::wind::unix_seconds() + wind_phase).battle_degrees;
        wind_heading = rebase ? naval::wind::signed_heading(degrees) : follow_heading(degrees);
    }

    // Promod: this round's daylight hour (g_round_hour), drawn again each round.
    std::mt19937 hour_random = std::mt19937(std::random_device{}());
    auto pick_round_hour() {
        g_round_hour = g_sweep_start = -1.0;
        if (!config.promod || g_world_hour >= 0.0) return;
        bool hold = false;
        std::ifstream roster_file(config.roster);
        for (std::string line; std::getline(roster_file, line);) hold = hold || line == "#daylight hold";
        const double span = kPromodLastHour - kPromodFirstHour;
        if (hold) {
            g_round_hour = std::uniform_real_distribution<double>(kPromodFirstHour, kPromodLastHour)(hour_random);
            LogLine() << "Round hour: " << g_round_hour << " (held)\n";
        } else {
            g_sweep_start = std::uniform_real_distribution<double>(0.0, 2.0 * span)(hour_random);
            LogLine() << "Round hour: " << sweep_hour(g_sweep_start, 0.0f) << " (sweeping " << kPromodFirstHour
                      << " to " << kPromodLastHour << ")\n";
        }
    }

    // Promod random spawns (mirrored_spawns), once the round's wind is known.
    std::mt19937 spawn_random = std::mt19937(std::random_device{}());
    auto arrange_spawns() {
        SpawnLimits limits;
        if (!config.promod || !read_roster_spawn(config.roster, limits) || ships.empty()) return;
        std::array<std::size_t, 2> counts{0, 0};
        float longest = 0.0f, cx = 0.0f, cz = 0.0f;
        for (const BattleShip& ship : ships) {
            ++counts[ship.team & 1];
            longest = std::max(longest, ship.model.hull_length);
            cx += ship.motion.x;
            cz += ship.motion.z;
        }
        cx /= static_cast<float>(ships.size());
        cz /= static_cast<float>(ships.size());
        const auto spots = mirrored_spawns(counts, longest, static_cast<float>(wind_heading), limits, spawn_random, cx, cz);
        std::array<std::size_t, 2> next{0, 0};
        for (BattleShip& ship : ships) {
            const SpawnSpot& spot = spots[ship.team & 1][next[ship.team & 1]++];
            ship.motion.x = spot.x;
            ship.motion.z = spot.z;
            ship.motion.heading_deg = spot.heading;
        }
        place_on_water(ships, terrain);
        LogLine() << "Spawns: " << counts[0] << " v " << counts[1] << ", mirrored across the wind\n";
    }

    std::mt19937 fire_random = std::mt19937(std::random_device{}());

    // Where each ball falls in its spread, checked by the players after the
    // round. A slot's shots are counted on whoever commands it, a captain who
    // comes back or takes it over included: no draw is ever used twice.
    naval::luck::Shots shot_luck;
    std::vector<int> luck_shots;


    std::vector<ScheduledBullet> scheduled_bullets;

    std::vector<BattleProjectile> projectiles;

    int next_unique_shot_id = 1;

    int next_unique_bullet_id = 1;

    BattleCounters counters;

    bool in_contact = false;


    auto game_time_at(Clock::time_point time) {
        return std::chrono::duration<float>(time - battle_started_at).count();
    }

    // The battle clock starts after WAIT_BEFORE_BATTLE; the game clock (wind,
    // water, reloads) starts when the ships spawn.
    bool battle_clock_announced = false;

    naval::PromodClock promod_clock;

    naval::PromodEngagement engagement;

    auto waiting(float game_time) { return game_time < config.wait_seconds; }

    auto battle_seconds_left(float game_time) {
        if (config.promod) return promod_clock.remaining(game_time - config.wait_seconds);
        return config.battle_minutes * 60.0f - std::max(0.0f, game_time - config.wait_seconds);
    }

    auto leave_seconds_left(int ship, float game_time) {
        const float available_at = ship >= 0 && static_cast<std::size_t>(ship) < leave_available_at.size()
            ? leave_available_at[ship] : config.wait_seconds + kDefaultLeaveTimerSeconds;
        return leave_seconds_remaining(game_time, available_at, config.wait_seconds);
    }

    auto info_time(float game_time) {
        if (battle_over) {
            return make_universal_info_time(0.0f, config.battle_minutes, kCountdownBattleOver, win_team);
        }
        if (waiting(game_time)) {
            return make_universal_info_time((config.wait_seconds - game_time) / 60.0f, config.wait_seconds / 60.0f,
                                            kCountdownWaitBeforeBattle, -1);
        }
        return make_universal_info_time(std::max(0.0f, battle_seconds_left(game_time) / 60.0f),
                                        config.battle_minutes, kCountdownBattle, -1);
    }

    auto client_for(const RakNet::RakNetGUID& guid) -> Client* {
        for (auto& client : clients) {
            if (client.guid == guid) {
                return &client;
            }
        }
        return nullptr;
    }

    auto client_named(const std::string& name) -> Client* {
        for (auto& client : clients) {
            if (names_equal(client.name, name)) {
                return &client;
            }
        }
        return nullptr;
    }

    auto client_of_ship(int ship) -> Client* {
        for (auto& client : clients) {
            if (client.ship == ship && !client.spectator) {
                return &client;
            }
        }
        return nullptr;
    }

    // Promod: a ship a connected player steers (his own or a possessed bot).
    std::function<bool(std::size_t)> promod_human;

    auto npc_protected(std::size_t ship) {
        if (config.promod) return false;
        return ship < ships.size() && !ships[ship].bot && ship < player_paused.size() && player_paused[ship];
    }

    // One reliable-ordered instance message per event: nothing in this
    // repository shows that the client reads more than the first part of a
    // reliable-ordered message, so events are not packed several to one.
    // RakNet packs the step's messages into datagrams up to the MTU
    // (instance_message.h send_message; tests/raknet_tests.cpp counts them).
    auto send_reliable(Client& client, const std::vector<unsigned char>& universal) {
        // The Naval ordered counter advances only for a frame that is sent: a
        // dropped (oversized) one must not leave the client waiting on a gap.
        auto message = make_instance_message(std::vector<const std::vector<unsigned char>*>{&universal},
                                             kReliableOrdered, client.next_reliable_sequence);
        if (message.empty()) return;
        ++client.next_reliable_sequence;
        send_message(peer, client.guid, message, RELIABLE_ORDERED);
        if (demo.active()) demo.sent({client.demo_id}, true, universal);
    }

    // One event to each client `takes` accepts: the message (and its CRC)
    // is built once, each copy taking its client's ordered counter.
    template <typename Takes>
    void send_each(const std::vector<unsigned char>& universal, Takes takes) {
        std::vector<unsigned char> message;
        std::vector<std::uint16_t> to;
        for (auto& client : clients) {
            if (!takes(client)) continue;
            if (message.empty()) {
                message = make_instance_message(std::vector<const std::vector<unsigned char>*>{&universal},
                                                kReliableOrdered, 0);
                if (message.empty()) return;  // oversized: sent to nobody, no counter advances
            }
            set_instance_sequence(message, client.next_reliable_sequence);
            ++client.next_reliable_sequence;
            send_message(peer, client.guid, message, RELIABLE_ORDERED);
            if (demo.active()) to.push_back(client.demo_id);
        }
        demo.sent(to, true, universal);
    }

    // One event to every spawned client.
    auto send_spawned(const std::vector<unsigned char>& universal) {
        send_each(universal, [](const Client& client) { return client.connected && client.spawned; });
    }

    auto send_to_ship_owner(int ship, std::vector<unsigned char> universal) {
        if (Client* owner = client_of_ship(ship); owner != nullptr && owner->connected && owner->spawned) {
            send_reliable(*owner, std::move(universal));
        }
    }

    // SHIP_SINKING when a hull's underwater hole counts differ from the last
    // ones sent, so a broadside's holes in one hull go out once per step
    // (send_hole_counts), and a hole above the water, which leaves them as
    // they were, sends none. Previously every penetrating hole sent one to
    // every client.
    auto send_hole_count(std::size_t index) {
        BattleShip& ship = ships[index];
        if (naval::take_hole_counts(ship.flooding, ship.holes_sent)) {
            // Only the captain and those watching aboard: the stock game
            // shows nobody the leaks of another ship.
            send_each(make_universal_ship_event(ship.scene_id, kEventShipSinking, make_holes_context(ship.flooding)),
                      [&](const Client& client) {
                          return client.connected && client.spawned && client.ship == static_cast<int>(index);
                      });
        }
    }

    auto send_hole_counts() {
        for (std::size_t index = 0; index < ships.size(); ++index) send_hole_count(static_cast<std::size_t>(index));
    }

    // CP_UPDATE and OWC_SHIP_ACTIVITY are per captain: dealing damage resets
    // only that captain's leave countdown and closes an already-open Leave gate.
    auto send_leave_status(Client& client, float game_time) {
        // Promod: a captain whose ship still fights cannot leave before the
        // round ends; a sunk, struck or spectating one can.
        // So can one who steers a bot's ship: the bot takes it back.
        const bool promod_free = client.spectator || client.ship < 0 ||
            static_cast<std::size_t>(client.ship) >= ships.size() || ships[client.ship].bot ||
            ships[client.ship].flooding.sunk || ships[client.ship].struck;
        const bool leave_open = battle_over || (config.promod ? promod_free
                                                              : leave_seconds_left(client.ship, game_time) <= 0.0f);
        const float leave_left = config.promod ? (leave_open ? 0.0f : battle_seconds_left(game_time))
                                               : leave_seconds_left(client.ship, game_time);
        send_reliable(client, make_universal_cp_update(leave_open, leave_left));
        if (leave_open && client.ship >= 0 && static_cast<std::size_t>(client.ship) < leave_activity_announced.size() &&
            !leave_activity_announced[client.ship]) {
            send_reliable(client, make_universal_ship_event(
                                      ships[client.ship].scene_id, kEventOwcShipActivity,
                                      make_owc_ship_activity_context(true)));
            leave_activity_announced[client.ship] = true;
        }
    }

    auto reset_leave_timer_after_damage(int ship, float game_time) {
        if (config.promod || battle_over || ship < 0 || static_cast<std::size_t>(ship) >= ships.size() || ships[ship].bot ||
            static_cast<std::size_t>(ship) >= leave_available_at.size()) {
            return;
        }
        const bool was_open = leave_activity_announced[ship];
        leave_available_at[ship] = std::max(leave_available_at[ship], game_time + kLeaveDamageCooldownSeconds);
        send_to_ship_owner(ship, make_universal_cp_update(false, leave_seconds_left(ship, game_time)));
        if (was_open) {
            send_to_ship_owner(ship, make_universal_ship_event(
                                          ships[ship].scene_id, kEventOwcShipActivity,
                                          make_owc_ship_activity_context(false)));
        }
        leave_activity_announced[ship] = false;
    }

    auto mark_datacore(int ship) { ships[ship].datacore_dirty = true; }

    // Promod engagement: enemy fire dealt or taken restarts the countdown of
    // every hull on both teams. A team counts as fighting while any of its
    // ships trades fire, so five ships against one are not punished for the
    // four that cannot reach it; a team that avoids the
    // fight altogether still is.
    auto note_engagement(int attacker, int target, float game_time) {
        if (!config.promod || attacker < 0 || target < 0 || attacker == target ||
            static_cast<std::size_t>(attacker) >= ships.size() || static_cast<std::size_t>(target) >= ships.size() ||
            ships[attacker].team == ships[target].team) return;
        const float elapsed = game_time - config.wait_seconds;
        for (std::size_t index = 0; index < ships.size(); ++index) {
            engagement.engaged(index, elapsed);
        }
    }

    // The captain's hold counters (HOLD_SYNCH per ammunition kind).
    auto send_hold(int index) {
        const BattleShip& ship = ships[index];
        for (std::size_t kind = 0; kind < ship.hold.size(); ++kind) {
            send_to_ship_owner(index, make_universal_ship_event(
                                          ship.scene_id, kEventHoldSynch,
                                          make_hold_status_context(kHoldSyncTypes[kind], ship.hold[kind])));
        }
    }

    auto release_wreck_locks(int inspector) {
        for (int& lock : wreck_locks) {
            if (lock == inspector) {
                lock = -1;
            }
        }
    }

    auto flush_syncs() {
        for (BattleShip& ship : ships) {
            for (std::size_t sail = 0; sail < ship.sail_dirty.size(); ++sail) {
                if (!ship.sail_dirty[sail]) continue;
                ship.sail_dirty[sail] = false;
                const int stamp = ++ship.sail_stamp[sail];
                send_ship_event(ship, kEventSyncSailHp, [&](bool captain) {
                    const float scale = captain ? 1.0f : shown_sail_scale(ship);
                    return make_sail_hp_context(ship.model.sails[sail].mast, ship.model.sails[sail].sail,
                                                ship.sail_hp[sail] * scale, ship.sail_base_hp[sail] * scale, false, stamp);
                });
            }
            send_shown_masts(ship);
            // Crew lost or repaired, guns lost, a side stood down or water
            // coming in moves the sailors on each focus's job.
            if (!ship.flooding.sunk && sync_crew_skills(ship)) ship.datacore_dirty = true;
            // The water gauge moves in half-percent steps, and to empty or full.
            const float water = ship.flooding.water;
            if (water != ship.gauge_water && (std::fabs(water - ship.gauge_water) >= 0.005f ||
                                              water <= 0.0f || water >= 1.0f)) {
                ship.gauge_water = water;
                ship.datacore_dirty = true;
            }
            if (ship.datacore_dirty) {
                ship.datacore_dirty = false;
                std::vector<unsigned char> shown, aboard;
                auto delta = make_ship_hp_delta(ship.loadout, ship.synced_hp, ship.datacore_stamp + 1, &shown,
                                                water_gauge_hp(ship), &aboard);
                if (!delta.empty()) {
                    ++ship.datacore_stamp;
                    // The captain gets every module; everyone else all but
                    // the owner-only ones (owner_only_module), those
                    // watching aboard also the water gauge.
                    const int owner_index = static_cast<int>(&ship - ships.data());
                    Client* owner = client_of_ship(owner_index);
                    if (owner != nullptr && owner->connected && owner->spawned) {
                        send_reliable(*owner, make_universal_ship_event(ship.scene_id, kEventShipDataCoreSync, delta));
                    }
                    const auto send_to = [&](const std::vector<unsigned char>& content, bool watching) {
                        if (content.empty()) return;
                        const auto universal = make_universal_ship_event(ship.scene_id, kEventShipDataCoreSync, content);
                        send_each(universal, [&](const Client& client) {
                            return client.connected && client.spawned && &client != owner &&
                                (client.ship == owner_index) == watching;
                        });
                    };
                    send_to(shown, false);
                    send_to(aboard, true);
                }
            }
        }
    }

    auto players_in_roster() {
        return static_cast<std::size_t>(std::count_if(
            ships.begin(), ships.end(), [](const BattleShip& ship) { return !ship.bot; }));
    }


    // A new battle: the roster is read again, so the backend can change who
    // fights between battles without restarting the listener.
    // A demo of the round, when the lobby asked for one ([demos] record).
    void begin_demo() {
        demo.stop("{}");
        if (config.demo_order.empty()) return;
        naval::BattleDemo::Order order;
        if (!naval::BattleDemo::read_order(config.demo_order, battle_generation, order)) {
            LogLine(kLogNow) << "Demo: no order for this round; not recorded\n";
            return;
        }
        demo_ids = 0;
        demo.start(order, config.demo_order + ".seal");
        LogLine(kLogNow) << "Demo: recording " << order.file << "\n";
    }

    auto reset_battle() -> bool {
        std::vector<RosterEntry> next_roster;
        std::vector<BattleShip> next_ships;
        std::string reset_error, next_luck;
        // Each part below opens the roster again: read all of it again if the
        // lobby replaced the file meanwhile, so the round has one roster.
        const bool read = naval::read_steady(config.roster, [&] {
            next_roster.clear();
            next_ships.clear();
            reset_error.clear();
            load_terrain();
            load_hold();
            load_bot_tuning();
            if (!read_roster(config.roster, next_roster, reset_error, config.promod, config.promod) ||
                !build_battle_ships(config, tables, globals, next_roster, next_ships, reset_error, &terrain,
                                    bot_rank(bot_tuning.skill)))
                return false;
            battle_generation = read_battle_generation(config.roster);
            next_luck = read_roster_luck(config.roster);
            if (config.promod) {
                const std::string campaign = read_roster_campaign(config.roster);
                if (!campaign.empty() && campaign != campaign_id) {
                    campaign_id = campaign;
                    const std::string next_password = config.instance_id + "|" + campaign_id;
                    peer->SetIncomingPassword(next_password.data(), static_cast<int>(next_password.size()));
                }
                promod_addresses = read_roster_addresses(config.roster);
                promod_tokens = read_roster_tokens(config.roster, promod_tokens_required);
            }
            return true;
        }, [] { LogLine(kLogNow) << "The roster changed while a new round read it; reading it again\n"; });
        if (!read) {
            std::cerr << "Battle not started: " << reset_error << "\n";
            return false;
        }
        roster = std::move(next_roster);
        ships = std::move(next_ships);
        shot_luck = naval::luck::Shots(next_luck);
        luck_shots.clear();
        promod_reservations.clear();
        promod_watchers.clear();
        promod_commands.clear();
        promod_watcher_addresses.clear();
        promod_archived.clear();
        promod_ack = 0;
        promod_conceded = -1;
        promod_error.clear();
        if (config.promod) {
            for (std::size_t i = 0; i < ships.size(); ++i) {
                if (!ships[i].bot) promod_reservations[ships[i].player_name] = static_cast<int>(i);
            }
        }
        battle_running = false;
        battle_over = false;
        bot_chat_next = 0;
        bot_chat_speaker = {-1, -1};
        bot_chat_at = -1.0f;
        battle_over_at = -1.0f;
        promod_clock.reset(config.battle_minutes * 60.0f);
        engagement.reset(ships.size());
        leave_available_at.assign(ships.size(), config.wait_seconds + kDefaultLeaveTimerSeconds);
        leave_activity_announced.assign(ships.size(), false);
        wreck_locks.assign(ships.size(), -1);
        player_paused.assign(ships.size(), false);
        timed_out_players.clear();
        win_team = -1;
        next_result_write = 0.0f;
        scheduled_bullets.clear();
        projectiles.clear();
        next_unique_shot_id = 1;
        next_unique_bullet_id = 1;
        counters = BattleCounters{};
        begin_demo();
        in_contact = false;
        refresh_wind(true);
        pick_round_hour();
        arrange_spawns();
        {
            naval::log::Line line(naval::log::Flush::kNow);
            line << "Battle roster:";
            for (const auto& ship : ships) {
                line << " [scene=" << ship.scene_id << " " << (ship.bot ? "bot" : "player")
                     << " team=" << static_cast<int>(ship.team) << " nation=" << ship.nation
                     << " " << ship.loadout.preset_name << " '" << ship.player_name << "']";
            }
            line << "\n";
        }
        return true;
    }


    // Open-world join of a battle in progress: the backend appends rows to
    // this instance's roster and hands the captain off. The rows already
    // fighting must be unchanged, so a stale or replaced roster is never
    // merged into a running battle. New ships take their team's next
    // formation slot, and every loaded client learns the new participants.
    auto extend_roster() -> bool {
        if (battle_over || clients.empty()) {
            return false;
        }
        std::vector<RosterEntry> next_roster;
        std::string extend_error;
        if (!read_roster(config.roster, next_roster, extend_error, false, config.promod)) {
            std::cerr << "Late join refused: " << extend_error << "\n";
            return false;
        }
        if (next_roster.size() <= roster.size()) {
            return false;
        }
        for (std::size_t index = 0; index < roster.size(); ++index) {
            const RosterEntry& was = roster[index];
            const RosterEntry& now_entry = next_roster[index];
            if (was.bot != now_entry.bot || was.team != now_entry.team || was.name != now_entry.name ||
                was.preset != now_entry.preset) {
                std::cerr << "Late join refused: roster row " << index << " changed\n";
                return false;
            }
        }
        // Only the new rows are built; the rows fighting keep their place
        // in the layout (late_join_layout).
        std::vector<BattleShip> next_ships = late_join_layout(next_roster, ships);
        if (!build_roster_rows(config, tables, globals, next_roster, roster.size(), next_ships, extend_error,
                               bot_rank(bot_tuning.skill), nullptr)) {
            std::cerr << "Late join refused: " << extend_error << "\n";
            return false;
        }
        place_new_battle(next_ships, config, &terrain, roster.size());
        const float game_time = game_time_at(Clock::now());
        const std::size_t first_new = ships.size();
        for (std::size_t index = roster.size(); index < next_ships.size(); ++index) {
            ships.push_back(std::move(next_ships[index]));
            leave_available_at.push_back(game_time + kDefaultLeaveTimerSeconds);
            leave_activity_announced.push_back(false);
            wreck_locks.push_back(-1);
            player_paused.push_back(false);
        }
        // A late join creates private hold ids for every existing NPC. Preserve
        // their live simulation, but refresh those immutable id maps (the
        // roster rows' own, as a rebuilt ship carries them).
        for (std::size_t index = 0; index < first_new; ++index) {
            ships[index].wreck_holds = next_roster[index].wreck_holds;
        }
        battle_generation = read_battle_generation(config.roster);
        roster = std::move(next_roster);
        if (battle_running) {
            for (auto& client : clients) {
                if (!client.connected) {
                    continue;
                }
                send_reliable(client, make_universal_info_players(client.name, ships, ships[client.ship].team));
            }
            for (std::size_t index = first_new; index < ships.size(); ++index) {
                send_spawned(make_universal_ship_init(ships[index], Viewer::Other));
            }
            send_spawned(make_universal_ship_additional_update(game_time, ships));
        }
        {
            naval::log::Line line(naval::log::Flush::kNow);
            line << "Late join roster:";
            for (std::size_t index = first_new; index < ships.size(); ++index) {
                line << " [scene=" << ships[index].scene_id << " " << (ships[index].bot ? "bot" : "player")
                     << " team=" << static_cast<int>(ships[index].team) << " "
                     << ships[index].loadout.preset_name << " '" << ships[index].player_name << "']";
            }
            line << "\n";
        }
        return true;
    }


    auto start_battle() {
        const auto now = Clock::now();
        battle_running = true;
        battle_started_at = now;
        next_step_at = now;
        last_environment_at = now;
        last_status_at = now;
        last_sync_flush_at = now;
        battle_clock_announced = false;
        leave_available_at.assign(ships.size(), config.wait_seconds + kDefaultLeaveTimerSeconds);
        leave_activity_announced.assign(ships.size(), false);
        steps_since_ship_update = 0;
        water_frames.restart();  // fresh keyframes at the new battle's clock
        advance_water(0);
        for (auto& client : clients) {
            client.spawned = false;
            client.last_input_at = now;
            send_reliable(client, make_universal_info_players(client.name, ships, ships[client.ship].team));
        }
        LogLine(kLogNow) << "Battle started: " << ships.size() << " ship(s), " << clients.size()
                         << " captain(s) connected\n";
    }


    // The captain's own seat this round, or -1 (a visitor).
    auto promod_seat(const std::string& name) -> int {
        for (const auto& [key, slot] : promod_reservations) {
            if (names_equal(key, name)) return slot;
        }
        return -1;
    }

    // The name the client is told is its own: the bot's while it steers a
    // bot's ship, so its HUD reads that living ship and not its own wreck.
    auto shown_as(const Client& client) -> const std::string& {
        return ships[client.ship].commanded && !client.spectator ? ships[client.ship].player_name : client.name;
    }

    // The bot has its ship back, as it is: helm, yards, guns and crew focus
    // follow the AI again at its next step.
    auto release_command(const std::string& name) {
        const auto found = std::find_if(promod_commands.begin(), promod_commands.end(),
                                        [&](const auto& entry) { return names_equal(entry.first, name); });
        if (found == promod_commands.end()) return;
        const int slot = found->second;
        promod_commands.erase(found);
        BattleShip& ship = ships[slot];
        if (ship.commanded) {
            ship.commanded = false;
            ship.control = naval::ShipControl{};
            ship.yards.front_manual = ship.yards.rear_manual = false;
            ship.depower_sails = false;
            ship.bot_next_think = 0.0f;
            const float now = game_time_at(Clock::now());
            const float gunners_before = std::max(crew_shares(ship).guns, 0.05f);
            set_reloading_decks_mask(ship, std::numeric_limits<std::uint16_t>::max(), now);
            ship.crew_focus = ship.bot_crew_focus;
            sync_crew_skills(ship);
            rescale_running_reloads(ship, gunners_before, now);
            mark_datacore(slot);
            LogLine() << "Command returned: scene=" << ship.scene_id << " " << ship.player_name << " from " << name << "\n";
        }
        // Their connection goes back to their own seat (a wreck).
        Client* client = client_named(name);
        const int seat = promod_seat(name);
        if (client != nullptr && client->ship == slot && seat >= 0) client->ship = seat;
    }

    // The captain steers it from now on, exactly as the bot left it.
    auto begin_command(Client& client, int slot) {
        BattleShip& ship = ships[slot];
        ship.commanded = true;
        ship.gun_aim = {};  // a new client's guns point straight out
        ship.bot_crew_focus = ship.crew_focus;
        ship.bot_target = -1;
        ship.bot_has_station = false;
        // Their own hands on the yards, and the jibs set, if the bot was
        // working free of another hull.
        end_break_away(ship);
        client.ship = slot;
        client.spectator = false;
        if (static_cast<std::size_t>(slot) < leave_activity_announced.size()) leave_activity_announced[slot] = false;
        LogLine() << "Command taken: scene=" << ship.scene_id << " " << ship.player_name << " by " << client.name << "\n";
    }


    auto spawn_for(Client& client) {
        const float game_time = game_time_at(Clock::now());
        send_reliable(client, make_universal_ship_init(ships[client.ship], client.spectator ? Viewer::Spectator : Viewer::Captain));
        for (std::size_t index = 0; index < ships.size(); ++index) {
            if (static_cast<int>(index) != client.ship) {
                send_reliable(client, make_universal_ship_init(ships[index], Viewer::Other));
            }
        }
        send_reliable(client, make_universal_ship_ownership(ships[client.ship]));
        send_reliable(client, make_universal_environment(game_time, 0, wind_heading));
        send_reliable(client, make_universal_ship_additional_update(game_time, ships));
        send_reliable(client, make_universal_ship_init_finished());
        // ShipInstance has the same module HP state, but the explicit event
        // also initializes the stock CrewSkillManager's button priorities.
        send_reliable(client, make_universal_ship_event(
                                  ships[client.ship].scene_id, kEventSetCrewSkillState,
                                  make_crew_focus_context(ships[client.ship].crew_focus)));
        if (ships[client.ship].commanded && !client.spectator) {
            // Taken in mid-battle: the guns as the bot left them.
            send_reliable(client, make_universal_ship_event(
                                      ships[client.ship].scene_id, kEventSwitchCannonStateCombined,
                                      make_weapons_context(ships[client.ship], game_time)));
        }
        if (ships[client.ship].holes_sent != decltype(BattleShip::holes_sent){}) {
            // Rejoined or taken over with leaks already counted.
            send_reliable(client, make_universal_ship_event(ships[client.ship].scene_id, kEventShipSinking,
                                                            make_holes_context(ships[client.ship].flooding)));
        }
        // A captain gets it with their first input (send_stocked_hold); a
        // spectator sends none.
        if (client.spectator) send_rigging_so_far(client);
        send_reliable(client, info_time(game_time));
        send_leave_status(client, game_time);
        client.spawned = true;
        client.hold_sent = false;
        client.water_clock_forced = false;
        client.last_input_at = Clock::now();
        LogLine(kLogNow) << "Spawned " << client.name << " in scene " << ships[client.ship].scene_id
                         << " (" << ships[client.ship].loadout.preset_name << ")\n";
    }


    // A sunk captain asks for a living bot's ship of their own team: the
    // refusal, or nothing.
    auto take_command(const std::string& name, int slot) -> std::string {
        if (battle_over || slot < 0 || static_cast<std::size_t>(slot) >= ships.size()) return "that ship cannot be taken over";
        const int seat = promod_seat(name);
        if (seat < 0 || !(ships[seat].flooding.sunk || ships[seat].struck)) return "only a captain whose ship is lost can take over a bot";
        const BattleShip& ship = ships[slot];
        if (!ship.bot || ship.flooding.sunk || ship.struck || ship.team != ships[seat].team) return "that ship cannot be taken over";
        if (const auto own = promod_commands.find(name); own != promod_commands.end() && own->second == slot && ship.commanded) return {};
        if (ship.commanded) return "another captain already commands that ship";
        // Asked for by someone who never came: the place is free again.
        for (auto entry = promod_commands.begin(); entry != promod_commands.end();) {
            entry = entry->second == slot ? promod_commands.erase(entry) : std::next(entry);
        }
        release_command(name);
        promod_watchers.erase(name);
        promod_commands[name] = slot;
        Client* owner = client_named(name);
        if (owner != nullptr && owner->connected) {
            begin_command(*owner, slot);
            // Still loading the battle: it asks for its ship when ready.
            const bool loaded = owner->spawned;
            if (loaded) {
                for (const auto& other : ships) send_reliable(*owner, make_universal_ship_remove(other.scene_id));
            }
            send_reliable(*owner, make_universal_info_players(shown_as(*owner), ships, ship.team));
            if (loaded) spawn_for(*owner);
        }
        return {};  // else the join gives them the ship (handle_join)
    }


    // The result snapshot the open world reads when a captain leaves. Built
    // here, written by result_writer; with flush, written before this
    // returns (where the lobby must see it before what follows).
    auto write_result(bool flush = false) {
        std::vector<const BattleShip*> result_ships;
        result_ships.reserve(ships.size() + promod_archived.size());
        for (const BattleShip& ship : ships) result_ships.push_back(&ship);
        if (config.promod) {
            for (const BattleShip& ship : promod_archived) result_ships.push_back(&ship);
        }
        result_writer.post(result_file, battle_generation,
                           (config.promod ? "generation\t" + naval::guard::field_text(battle_generation) + "\n" : "") +
                           battle_result_text(result_ships, battle_over, win_team, game_time_at(Clock::now()),
                                              timed_out_players, hold.zone_carrier, hold.zone_held));
        next_result_write = game_time_at(Clock::now()) + 2.0f;
        if (flush) result_writer.flush();
    }


    // A statistic for whoever commands the ship (bots keep none).
    auto send_statistic(int ship, unsigned char id, float value, int destroyed_scene = 0) {
        if (ship >= 0 && value > 0.0f) {
            send_to_ship_owner(ship, make_universal_ship_event(ships[ship].scene_id, kEventBattleStatistics,
                                                               make_statistics_context(id, value, destroyed_scene)));
        }
    }


    // Crew losses are fractional per ball but BattleStatisticsMessage stores an
    // unsigned integer. Aggregate the close arrivals from one broadside, then
    // flush the fractional remainder shortly after the last ball.
    auto send_crew_statistic(int ship, float crew, float game_time) {
        if (ship < 0 || !(crew > 0.0f)) return;
        BattleShip& shooter = ships[ship];
        shooter.crew_stat_carry += crew;
        const int whole = static_cast<int>(std::floor(shooter.crew_stat_carry));
        if (whole > 0) {
            shooter.crew_stat_carry -= whole;
            send_statistic(ship, kStatCrew, static_cast<float>(whole));
        }
        shooter.crew_stat_flush_at = game_time + 0.5f;
    }

    auto flush_crew_statistics(float game_time) {
        for (std::size_t index = 0; index < ships.size(); ++index) {
            BattleShip& ship = ships[index];
            if (ship.crew_stat_flush_at < 0.0f || game_time < ship.crew_stat_flush_at) continue;
            ship.crew_stat_flush_at = -1.0f;
            const int rounded = static_cast<int>(std::lround(ship.crew_stat_carry));
            ship.crew_stat_carry = 0.0f;
            if (rounded > 0) send_statistic(static_cast<int>(index), kStatCrew, static_cast<float>(rounded));
        }
    }


    // CriticalsMessage is what makes the client show and enforce reload, sail
    // and crew shock. It counts down locally, so only new or expired states
    // need to be synchronized.
    static auto critical_seconds_left(float until, float game_time) {
        return static_cast<int>(std::ceil(std::max(0.0f, until - game_time)));
    }

    auto send_criticals(int index, float game_time) {
        const BattleShip& ship = ships[index];
        send_spawned(make_universal_ship_event(
            ship.scene_id, kEventCriticals,
            make_criticals_context(critical_seconds_left(ship.armor_shock_until, game_time),
                                   critical_seconds_left(ship.rigging_shock_until, game_time),
                                   critical_seconds_left(ship.crew_shock_until, game_time),
                                   naval::fire_critical(ship.fire, ship.fire_params))));
    }

    auto trigger_criticals(int attacker, int target_index, bool armor, bool rigging, bool crew,
                                 float game_time) {
        BattleShip& target = ships[target_index];
        const bool new_shock = (armor && target.armor_shock_until <= game_time) ||
                               (rigging && target.rigging_shock_until <= game_time) ||
                               (crew && target.crew_shock_until <= game_time);
        if (armor) {
            // reload_shock_allowed() was checked by the caller: no chaining.
            target.armor_shock_until = game_time + config.reload_shock.seconds;
            target.armor_shock_immune_until = target.armor_shock_until + config.reload_shock.immunity_seconds;
        }
        if (rigging) target.rigging_shock_until = std::max(target.rigging_shock_until, game_time + kShockSeconds);
        if (crew) target.crew_shock_until = std::max(target.crew_shock_until, game_time + kShockSeconds);
        update_reload_freeze(target, game_time);
        send_criticals(target_index, game_time);
        if (new_shock) {
            send_statistic(attacker, kStatShock, 1.0f);
            send_spawned(make_universal_ship_event(target.scene_id, kEventCriticalsReaction, {0}));
        }
    }

    auto step_criticals(float game_time) {
        for (std::size_t index = 0; index < ships.size(); ++index) {
            BattleShip& ship = ships[index];
            const bool expired = (ship.armor_shock_until > 0.0f && game_time >= ship.armor_shock_until) ||
                                 (ship.rigging_shock_until > 0.0f && game_time >= ship.rigging_shock_until) ||
                                 (ship.crew_shock_until > 0.0f && game_time >= ship.crew_shock_until);
            if (!expired) continue;
            if (game_time >= ship.armor_shock_until) ship.armor_shock_until = 0.0f;
            if (game_time >= ship.rigging_shock_until) ship.rigging_shock_until = 0.0f;
            if (game_time >= ship.crew_shock_until) ship.crew_shock_until = 0.0f;
            update_reload_freeze(ship, game_time);
            send_criticals(static_cast<int>(index), game_time);
        }
    }


    // A ship sank or struck: the enemy whose shot last struck it scores the
    // kill, and every captain's scoreboard learns of both. The kill statistic
    // goes to every captain, bots' kills too: on the killer's entity it is
    // what writes "X sank Y" to each client's battle chat
    // (ClientShipController BATTLE_STATISTICS id 6 -> ReportAboutKill); only
    // the killer's own client counts it on the HUD (isSelfControlledShip).
    auto ship_lost(int index) {
        BattleShip& lost = ships[index];
        const int killer = lost.last_attacker;
        if (killer >= 0 && ships[killer].team != lost.team) {
            ++ships[killer].kills;
            lost.killed_by = killer;
            send_spawned(make_universal_ship_event(ships[killer].scene_id, kEventBattleStatistics,
                                                   make_statistics_context(kStatKill, 1.0f, lost.scene_id)));
            send_spawned(make_universal_info_player(ships[killer], ships));
            // Combat Repairs ("reduce timer of repair after kill enemy"):
            // PERK_REPAIR_REDUCE_TIMER_* seconds come off the kits' cooldowns.
            BattleShip& victor = ships[killer];
            bool shortened = false;
            for (const auto& [attribute, kit] : {std::pair{"PERK_REPAIR_REDUCE_TIMER_ARMOR", "REPAIR_ARMOR"},
                                                 std::pair{"PERK_REPAIR_REDUCE_TIMER_SAILS", "REPAIR_SAIL"},
                                                 std::pair{"PERK_REPAIR_REDUCE_TIMER_CREW", "REPAIR_CREW"}}) {
                const auto perk = victor.modifiers.external_ship.find(attribute);
                const auto cooling = victor.repairs.cooldown_until.find(kit);
                if (perk == victor.modifiers.external_ship.end() || perk->second.absolute >= 0.0f ||
                    cooling == victor.repairs.cooldown_until.end()) {
                    continue;
                }
                cooling->second += perk->second.absolute;
                shortened = true;
            }
            if (shortened) {
                const float now = game_time_at(Clock::now());
                send_to_ship_owner(killer, make_universal_ship_event(victor.scene_id, kEventGetRepairCooldown,
                                                                     make_repair_context(victor, 0, now)));
                LogLine() << "Combat Repairs: scene=" << victor.scene_id << " repair cooldowns shortened\n";
            }
        }
        send_spawned(make_universal_info_player(lost, ships));
        write_result();
    }


    // Every ship's sails and masts as they are now. ClientSail needs its base
    // hit points (an init SYNC_SAIL_HP) before it applies any change; mast
    // sections know theirs, not what they lost (make_masts_so_far).
    void send_rigging_so_far(Client& client) {
        for (const auto& other : ships) {
            const bool aboard = &other == &ships[client.ship];
            const float scale = aboard && !client.spectator ? 1.0f : shown_sail_scale(other);
            for (std::size_t sail = 0; sail < other.model.sails.size(); ++sail) {
                send_reliable(client, make_universal_ship_event(
                                          other.scene_id, kEventSyncSailHp,
                                          make_sail_hp_context(other.model.sails[sail].mast,
                                                               other.model.sails[sail].sail,
                                                               other.sail_hp[sail] * scale,
                                                               other.sail_base_hp[sail] * scale, true,
                                                               other.sail_stamp[sail])));
            }
            for (const auto& event : make_masts_so_far(other, !aboard ? Viewer::Other
                                                                       : client.spectator ? Viewer::Spectator : Viewer::Captain)) {
                send_reliable(client, event);
            }
        }
    }


    // ClientShipsManager can process later packets re-entrantly while it is
    // still constructing SHIP_INIT, and HOLD_SYNCH is not postponed when no
    // entity exists: the first accepted input proves the self entity is
    // registered. The READY cannon state follows for the same reason.
    auto send_stocked_hold(Client& client) {
        const BattleShip& ship = ships[client.ship];
        for (std::size_t kind = 0; kind < ship.hold.size(); ++kind) {
            send_reliable(client, make_universal_ship_event(
                                      ship.scene_id, kEventHoldSynch,
                                      make_hold_status_context(kHoldSyncTypes[kind], ship.hold[kind])));
        }
        send_reliable(client, make_universal_ship_event(
                                  ship.scene_id, kEventSwitchCannonStateCombined,
                                  make_weapons_context(ship, game_time_at(Clock::now()))));
        send_rigging_so_far(client);
        // Captains may strike their colours (vanilla BaseShipController.GetCanSurrender).
        send_reliable(client, make_universal_ship_event(ship.scene_id, kEventCanSurrender, {1}));
        client.hold_sent = true;
    }


    auto send_autoskipper_state(Client& client, bool manual) {
        send_reliable(client, make_universal_ship_event(
                                  ships[client.ship].scene_id, kEventAckSwitchAutoSkipper,
                                  std::vector<unsigned char>{
                                      static_cast<unsigned char>(manual ? 1 : 0)}));
    }


    auto schedule_fired_bullets(int shooter, const std::vector<unsigned char>& fire_context,
                                      const std::vector<PlannedBullet>& planned, float game_time) {
        const int shot_id = next_unique_shot_id++;
        for (const PlannedBullet& plan : planned) {
            scheduled_bullets.push_back(
                {shooter, plan, shot_id, fire_context[27], fire_context[kShipFireModeOffset], game_time});
        }
    }


    // Accepted guns are planned at FIRE time (traverse spread and rolling
    // launch times, see plan_fired_bullets) and each FIRE_BULLET is sent when
    // its launch time comes: the client launches it on arrival, so the server
    // clock is what rolls the broadside. Like the client's gyroscope launch,
    // the gun then aims from its current locator at the planned ship-space
    // water point and the shell inherits the ship's velocity.
    auto launch_due_bullets(float game_time) {
        // One pass: due balls are launched and dropped, the rest kept in order.
        naval::keep_in_order(scheduled_bullets, [&](const ScheduledBullet& due) {
            const ScheduledBullet* const scheduled = &due;
            if (scheduled->plan.launch_time > game_time) {
                return true;
            }
            const BattleShip& shooter = ships[scheduled->shooter];
            BattleProjectile projectile;
            if (!make_launched_shell(shooter, scheduled->plan, projectile)) {
                return false;
            }
            projectile.shooter = scheduled->shooter;
            projectile.unique_shot_id = scheduled->shot_id;
            projectile.unique_bullet_id = next_unique_bullet_id++;
            if (projectile.projectile == nullptr) {
                projectile.projectile = tables.by_damage_type(naval::kDamageBall);
            }
            projectile.bullet_id = static_cast<std::uint8_t>(projectile.projectile->index);
            projectile.fire_mode = scheduled->fire_mode;
            projectile.fire_time = scheduled->fire_time;
            // Only a client whose own ship this is reads FIRE_BULLET (its
            // captain, or a spectator watching from it); the others draw the
            // broadside from FIRE. So only they are told each ball's path.
            const auto bullet = make_universal_ship_event(shooter.scene_id, kEventFireBullet,
                                                          make_fire_bullet_context(projectile, projectile.fire_time));
            send_each(bullet, [&](const Client& client) {
                return client.connected && client.spawned && client.ship == scheduled->shooter;
            });
            projectiles.push_back(std::move(projectile));
            ++counters.projectiles;
            ++ships[scheduled->shooter].shells;
            return false;
        });
    }


    // Dev ship selection over vanilla battle chat: "/ships" lists the catalog,
    // "/ship <preset>" replaces the sender's hull and "/target <preset>" the
    // first enemy bot's, in place, with the client's own SHIP_REMOVE ->
    // SHIP_INIT -> (OWNERSHIP) -> SHIP_INIT_FINISHED sequence. The
    // tools/client_devui picker (Insert) sends these commands.
        std::vector<std::string> spawnable{};

    auto send_system_chat(Client& client, const std::string& text) {
        send_reliable(client, make_universal_system_chat(client.name, text));
    }

    // equipment: the roster row to fit it as; scales: that roster's item
    // values, when already read (else they are read from the roster file).
    auto replace_ship(Client& sender, int index, const std::string& preset,
                            const RosterEntry* equipment = nullptr, const ItemScales* scales = nullptr) {
        BattleShip next;
        std::string replace_error;
        std::vector<BattleShip> equipped;
        const bool loaded = equipment != nullptr
            ? build_battle_ships(config, tables, globals, {*equipment}, equipped, replace_error, &terrain, 0, scales)
            : load_battle_ship(config.database, config.ship_data, preset, next, replace_error, config.combat_data);
        if (std::find(spawnable.begin(), spawnable.end(), preset) == spawnable.end() ||
            !loaded) {
            send_system_chat(sender, "Cannot spawn " + preset +
                                         (replace_error.empty() ? ": not in the ship catalog"
                                                                : ": " + replace_error));
            return false;
        }
        if (equipment != nullptr) next = std::move(equipped.front());
        else {
            apply_gunnery_trims(next.loadout, config.cannon_flight_scale, config.cannon_dispersion_scale);
            prepare_ship(next, tables, globals);
            next.flood_params.flow_scale = config.flooding_scale;
        }
        BattleShip& current = ships[index];
        next.scene_id = current.scene_id;
        next.player_name = current.player_name;
        next.flag_id = current.flag_id;  // the skin belongs to the old hull
        next.team = current.team;
        next.nation = current.nation;
        next.bot = current.bot;
        next.rank = config.promod && equipment != nullptr && equipment->cosmetic_rank >= 0
            ? equipment->cosmetic_rank : current.rank;
        next.motion.x = current.motion.x;
        next.motion.y = current.motion.y;
        next.motion.z = current.motion.z;
        next.motion.heading_deg = current.motion.heading_deg;
        scheduled_bullets.erase(
            std::remove_if(scheduled_bullets.begin(), scheduled_bullets.end(),
                           [&](const ScheduledBullet& bullet) { return bullet.shooter == index; }),
            scheduled_bullets.end());
        current = std::move(next);
        for (auto& client : clients) {
            if (!client.connected || !client.spawned) {
                continue;
            }
            const bool self = client.ship == index;
            send_reliable(client, make_universal_ship_remove(current.scene_id));
            send_reliable(client, make_universal_ship_init(current, !self ? Viewer::Other
                                                                   : client.spectator ? Viewer::Spectator : Viewer::Captain));
            if (self) {
                send_reliable(client, make_universal_ship_ownership(current));
            }
            send_reliable(client, make_universal_ship_init_finished(false));
            if (self) {
                client.hold_sent = false;  // hold and READY state follow the next input
            } else {
                send_reliable(client, make_universal_ship_event(current.scene_id, kEventShipDataCoreSync,
                                                                make_shown_ship_context(current, Viewer::Other)));
            }
        }
        LogLine() << "Scene " << current.scene_id << " replaced: " << preset << " ("
                  << current.loadout.visual_name << ", " << current.model.decks.size()
                  << " decks)\n";
        if (sender.connected) send_system_chat(sender, "Scene " + std::to_string(current.scene_id) + " is now " + preset);
        return true;
    }

    // The .command file, read again only when it changes (file_snapshot.h).
    naval::FileSnapshot command_snapshot;

    // The supervisor owns this local file. No UDP/chat message may issue these
    // commands. Generation + sequence makes retries safe across map changes.
    auto promod_control() {
        if (!config.promod) return;
        command_snapshot.refresh(config.roster + ".command");
        std::istringstream in(command_snapshot.readable() ? command_snapshot.text() : std::string());
        std::string generation, action, name, preset;
        int seq = 0, slot = -1;
        std::string line;
        if (std::getline(in, line)) {
            std::istringstream fields(line);
            std::string number;
            std::getline(fields, generation, '\t');
            std::getline(fields, number, '\t');
            seq = std::atoi(number.c_str());
            std::getline(fields, action, '\t');
            std::getline(fields, name, '\t');
            std::getline(fields, number, '\t');
            slot = std::atoi(number.c_str());
            std::getline(fields, preset, '\t');
        }
        if (generation == battle_generation && seq > promod_ack) {
            promod_error.clear();
            Client* owner = client_named(name);
            // Seated by an earlier admit, or a bot ship a sunk captain has
            // taken over (or asked for, while still loading): not free to admit.
            const auto occupied = [&](int target) {
                for (const auto& reservation : promod_reservations)
                    if (reservation.second == target) return true;
                for (const auto& command : promod_commands)
                    if (command.second == target) return true;
                return static_cast<std::size_t>(target) < ships.size() && ships[target].commanded;
            };
            if (action == "take") {
                promod_error = take_command(name, slot);
            } else if (action == "watch" && slot >= 0 && static_cast<std::size_t>(slot) < ships.size()) {
                release_command(name);
                promod_watchers[name] = slot;
                // Optional: the watcher's own IP in the last field (the lobby
                // knows it from the HTTP session). A watcher's join must then
                // come from it, as a captain's comes from its #addr.
                if (plain_address(preset)) {
                    promod_watcher_addresses[name] = preset;
                    refresh_allow_list();
                }
                if (owner != nullptr) {
                    owner->spectator = true;
                    owner->ship = slot;
                    for (const auto& ship : ships) send_reliable(*owner, make_universal_ship_remove(ship.scene_id));
                    spawn_for(*owner);
                }
            } else if (action == "concede" && (slot == 0 || slot == 1)) {
                if (!battle_over) promod_conceded = slot;
            } else if (action == "say" && !preset.empty() && preset != "-") {
                // A line from the lobby (the update notice) for everyone in the battle.
                const std::string text = preset.substr(0, 200);
                int told = 0;
                for (auto& client : clients) {
                    if (client.connected) {
                        send_system_chat(client, text);
                        ++told;
                    }
                }
                LogLine() << "Promod notice to " << told << " client(s): " << text << std::endl;
            } else if (battle_over || slot < 0 || static_cast<std::size_t>(slot) >= ships.size() ||
                !ships[slot].bot || ships[slot].flooding.sunk || ships[slot].struck || occupied(slot)) {
                promod_error = "bot slot is unavailable";
            } else if (action == "admit" && !promod_reservations.count(name) &&
                       std::find(spawnable.begin(), spawnable.end(), preset) != spawnable.end()) {
                BattleShip previous = ships[slot];  // replace_ship overwrites the slot
                Client temporary;
                temporary.name = name;
                temporary.ship = slot;
                // The roster as the lobby wrote it for this admit, read
                // once (roster_snapshot) for its generation, the row and the
                // round's item values.
                std::vector<RosterEntry> fitted_roster;
                std::string fitted_error;
                ItemScales fitted_scales;
                refresh_roster_header();
                bool fitted = roster_snapshot.readable() && roster_generation == battle_generation;
                if (fitted) {
                    std::istringstream text(roster_snapshot.text());
                    fitted = parse_roster(text, fitted_roster, fitted_error, true, true) &&
                        static_cast<std::size_t>(slot) < fitted_roster.size() &&
                        fitted_roster[slot].name == name && fitted_roster[slot].preset == preset &&
                        fitted_roster[slot].team == previous.team;
                }
                if (fitted) {
                    std::istringstream text(roster_snapshot.text());
                    fitted_scales = read_roster_item_scales(text);
                }
                if (!fitted || !replace_ship(temporary, slot, preset, &fitted_roster[slot], &fitted_scales)) {
                    promod_error = "ship could not be loaded";
                } else {
                    // Move old contributions to an immutable result-only identity.
                    // The ten active slots stay fixed; bot XP is never reassigned
                    // to the fresh human ship which replaced it.
                    const auto archived = ships.size() + promod_archived.size();
                    promod_archived.push_back(std::move(previous));  // not read again
                    for (auto* collection : {&ships, &promod_archived}) {
                        for (auto& target : *collection) {
                            target.hull_damage_from.resize(archived + 1, 0.0f);
                            target.crew_lost_to.resize(archived + 1, 0.0f);
                            target.hull_damage_from[archived] = target.hull_damage_from[slot];
                            target.crew_lost_to[archived] = target.crew_lost_to[slot];
                            target.hull_damage_from[slot] = target.crew_lost_to[slot] = 0.0f;
                            if (target.killed_by == slot) target.killed_by = static_cast<int>(archived);
                        }
                    }
                    projectiles.erase(std::remove_if(projectiles.begin(), projectiles.end(),
                        [&](const BattleProjectile& p) { return p.shooter == slot; }), projectiles.end());
                    ships[slot].player_name = name;
                    ships[slot].bot = false;
                    promod_reservations[name] = slot;
                    promod_watchers.erase(name);
                    send_spawned(make_universal_info_player(ships[slot], ships));
                    if (owner != nullptr) {
                        owner->ship = slot;
                        owner->spectator = false;
                        for (const auto& ship : ships) send_reliable(*owner, make_universal_ship_remove(ship.scene_id));
                        spawn_for(*owner);
                    }
                }
            } else {
                promod_error = "invalid Promod operation";
            }
            promod_ack = seq;
        }
        std::ostringstream state;
        const float elapsed = std::max(0.0f, game_time_at(Clock::now()) - config.wait_seconds);
        // Every text field goes through field_text: a tab or line break in a
        // name would add a field or a row the lobby parses (state()).
        state << naval::guard::field_text(battle_generation) << '\t' << promod_ack << '\t'
              << naval::guard::field_text(promod_error)
              << '\t' << (battle_over ? 0.0f : promod_clock.remaining(elapsed))
              << '\t' << promod_clock.last_extension
              << '\t' << std::max(0.0f, elapsed - promod_clock.last_sink)
              << '\t' << promod_clock.sunk_slots.size() << '\t' << battle_over << '\n';
        for (std::size_t i = 0; i < ships.size(); ++i) {
            std::string controller;
            for (const auto& reservation : promod_reservations) {
                if (reservation.second == static_cast<int>(i)) controller = reservation.first;
            }
            state << i << '\t' << static_cast<int>(ships[i].team) << '\t' << ships[i].bot << '\t'
                  << (!ships[i].flooding.sunk && !ships[i].struck) << '\t'
                  << naval::guard::field_text(ships[i].player_name) << '\t'
                  << naval::guard::field_text(ships[i].loadout.preset_name) << '\t'
                  << naval::guard::field_text(controller) << '\t' << ships[i].rank << '\t';
            if (engagement.enabled()) state << engagement.seconds_left(i, elapsed);
            state << '\t';
            for (const auto& [commander, taken] : promod_commands) {
                if (taken == static_cast<int>(i) && ships[i].commanded && !ships[i].flooding.sunk && !ships[i].struck) state << naval::guard::field_text(commander);
            }
            state << '\n';
        }
        state_writer.post(state_file, battle_generation, state.str());
    }

    auto handle_chat_command(Client& sender, const std::string& text) {
        if (config.promod) {
            send_system_chat(sender, "Use the Promod panel for ships and bot control.");
            return;
        }
        // Swapping ships and pinning the wind are for development only: a
        // battle server started by hand without --promod must not hand them
        // to every captain.
        if (!config.dev_commands) {
            send_system_chat(sender, "Chat commands are off on this server.");
            return;
        }
        std::istringstream words(text);
        std::string command;
        std::string argument;
        words >> command >> argument;
        if (command == "/ships") {
            std::string list = "ships:";
            for (std::size_t i = 0; i < spawnable.size(); ++i) {
                list += (i == 0 ? "" : "|") + spawnable[i];
            }
            send_system_chat(sender, list);
        } else if (command == "/wind" && argument == "auto") {
            wind_pinned = false;
            refresh_wind(false);
            const int shown = ((wind_heading % 360) + 360) % 360;
            send_spawned(make_universal_environment(game_time_at(Clock::now()), 0, wind_heading));
            send_system_chat(sender, "Wind follows the schedule, now toward " + std::to_string(shown) + " degrees");
        } else if (command == "/wind" && !argument.empty()) {
            const int degrees = std::atoi(argument.c_str());
            const int wrapped = ((degrees % 360) + 360) % 360;
            wind_heading = follow_heading(wrapped);
            wind_pinned = true;
            send_spawned(make_universal_environment(game_time_at(Clock::now()), 0, wind_heading));
            send_system_chat(sender, "Wind now blows towards " + std::to_string(wrapped) + " degrees");
        } else if (command == "/ship" && !argument.empty()) {
            replace_ship(sender, sender.ship, argument);
        } else if (command == "/target" && !argument.empty()) {
            const auto bot = std::find_if(ships.begin(), ships.end(), [&](const BattleShip& ship) {
                return ship.bot && ship.team != ships[sender.ship].team;
            });
            if (bot == ships.end()) {
                send_system_chat(sender, "No enemy bot in this battle");
            } else {
                replace_ship(sender, static_cast<int>(bot - ships.begin()), argument);
            }
        } else if (!command.empty() && command[0] == '/') {
            send_system_chat(sender,
                             "Commands: /ships, /ship <preset>, /target <preset>, /wind <degrees>|auto");
        }
    }


    // CHANGE_BULLET: [BulletType, SIDE]. Each armed deck on that side that may
    // load it switches (WeaponManager.SwitchBullet). A gun mid-reload keeps
    // min(time left x the new reloadMultiplier, the new reload), at least
    // half a reload when the ammunition changed (LoadDeckReloadParameters).
    // Hypothesis: a loaded gun is drawn and reloads, taking the switch
    // table's multiplier (Ball -> Double shot 0.4) of a full reload.
    auto change_ammo(int index, int bullet, unsigned char side) {
        BattleShip& ship = ships[index];
        if (bullet < 0 || static_cast<std::size_t>(bullet) >= tables.projectiles.size() || side > 4) {
            return;
        }
        const naval::ProjectileType* next = &tables.projectiles[static_cast<std::size_t>(bullet)];
        const float now = game_time_at(Clock::now());
        bool changed = false;
        for (std::size_t deck = 0; deck < ship.model.decks.size(); ++deck) {
            const auto& layout = ship.model.decks[deck];
            const naval::ModuleSlot* module = armed_deck_module(ship, layout);
            if (layout.side != side || module == nullptr || ship.deck_ammo[deck] == next ||
                std::find(module->bullet_types.begin(), module->bullet_types.end(), bullet) ==
                    module->bullet_types.end()) {
                continue;
            }
            const int previous = ship.deck_ammo[deck] != nullptr ? ship.deck_ammo[deck]->index : 0;
            ship.gun_aim.ammo_before[side] = ship.deck_ammo[deck];
            ship.gun_aim.ammo_until[side] = now + kAmmoChangeSeconds;
            ship.deck_ammo[deck] = next;
            const float reload = deck_cannon_profile(ship, deck).reload_seconds;
            float switch_multiplier = 1.0f;
            for (const auto& change : tables.switches) {
                if (change.from == previous && change.to == bullet) switch_multiplier = change.reload_multiplier;
            }
            const float reload_clock = deck_reload_clock(ship, deck, now);
            for (float& until : ship.reload_until[deck]) {
                const float left = until - reload_clock;
                until = reload_clock + (left > 0.0f ? std::max(std::min(left * next->reload, reload), reload / 2.0f)
                                                    : reload * switch_multiplier);
            }
            changed = true;
        }
        if (changed) {
            send_to_ship_owner(index, make_universal_ship_event(ship.scene_id, kEventSwitchCannonStateCombined,
                                                                make_weapons_context(ship, now)));
            LogLine() << "Ammunition: scene=" << ship.scene_id << " side=" << static_cast<int>(side)
                      << " now " << next->name << "\n";
        }
    }

    auto handle_change_bullet(Client& client, const ReceivedShipEvent& event) {
        if (event.context_length != 2) {
            ++counters.other;
            return;
        }
        change_ammo(client.ship, event.context[0], event.context[1]);
    }


    // USE_REPAIR_KIT: [SlotId]. ARMOR_FRONT repairs the hull (every side and
    // the structure, from REPAIR_ARMOR), SAIL the sails (REPAIR_SAIL), CREW
    // the crew lost this battle (REPAIR_CREW), RUDDER the rudder, pump and
    // powder room (REPAIR_GENERIC). Each kit then rests for its
    // REPAIR_COOLDOWN. Hypothesis: a hull repair also stops every leak.
    auto repair_ship(int index, unsigned char requested) -> bool {
        BattleShip& ship = ships[index];
        // AI captains use repair kits only where the host allows it
        // (#botrepairs, BotTuning::repairs), under the players' rules.
        if (ship.bot && !ship.commanded && !bot_tuning.repairs) return false;
        const float now = game_time_at(Clock::now());
        // A struck ship is out of the fight: no repairs either.
        if (ship.flooding.sunk || ship.struck) return false;
        const std::string requested_slot = [&] {
            for (const char* name : {"ARMOR_FRONT", "SAIL", "CREW", "RUDDER"}) {
                if (naval::slot_id(name) == requested) return std::string(name);
            }
            return std::string();
        }();
        std::string kit;
        std::vector<std::string> targets;
        float ceiling = 0.0f;
        if (requested_slot == "ARMOR_FRONT") {
            kit = "REPAIR_ARMOR";
            targets = {"ARMOR_FRONT", "ARMOR_LEFT", "ARMOR_RIGHT", "ARMOR_BACK", "INTERNAL_STRUCTURE"};
        } else if (requested_slot == "SAIL") {
            kit = "REPAIR_SAIL";
            targets = {"SAIL"};
        } else if (requested_slot == "CREW") {
            kit = "REPAIR_CREW";
            targets = {"CREW"};
            ceiling = ship.initial_crew;
        } else if (requested_slot == "RUDDER") {
            kit = "REPAIR_GENERIC";
            targets = {"RUDDER", "WATER_PUMP", "POWDER"};
        } else {
            return false;
        }
        const auto cooling = ship.repairs.cooldown_until.find(kit);
        if (cooling != ship.repairs.cooldown_until.end() && cooling->second > now) return false;
        bool started = false;
        for (const auto& target : targets) {
            started = naval::start_repair(ship.repairs, ship.loadout, ship.modifiers, globals, target, kit, 1.0f,
                                          target == "CREW" ? ceiling : 0.0f) ||
                started;
        }
        if (!started || !naval::use_kit(ship.loadout, ship.modifiers, kit)) return false;
        float cooldown = 0.0f;
        if (const naval::ModuleSlot* module = naval::find_module(ship.loadout, kit)) {
            cooldown = naval::slot_attribute_or(ship.loadout, ship.modifiers, module->slot_id,
                                                "REPAIR_COOLDOWN", 0.0f);
        }
        // This survival perk is a direct cooldown fraction, not a modifier
        // on an individual repair-kit module.
        cooldown *= std::max(0.0f, 1.0f + naval::ship_attribute_or(
            ship.loadout, ship.modifiers, "PERK_EMERGENCY_REPAIR_COOLDOWN_MODIFIER", 0.0f));
        ship.repairs.cooldown_until[kit] = now + cooldown;
        // Hypothesis: the REPAIR_CANNON handler is server-only. A hull repair
        // restores the cannon kit's REPAIR_PERCENT (x GLOBAL_CANNONS_REPAIR_
        // AMOUNT_MULTIPLIER) of the guns knocked out when it starts, one at a
        // time over the kit's REPAIR_MODULE_TIME, so they visibly come back
        // while the hull repair runs.
        if (kit == "REPAIR_ARMOR") {
            if (const naval::ModuleSlot* cannon_kit = naval::find_module(ship.loadout, "REPAIR_CANNON");
                cannon_kit != nullptr && cannon_kit->attributes != nullptr) {
                const auto value = [&](const char* name) {
                    return naval::slot_attribute_or(ship.loadout, ship.modifiers, cannon_kit->slot_id,
                                                    name, 0.0f);
                };
                const auto multiplier = globals.find("GLOBAL_CANNONS_REPAIR_AMOUNT_MULTIPLIER");
                const float share = value("REPAIR_PERCENT") *
                    (multiplier != globals.end() && !multiplier->second.is_curve ? multiplier->second.value : 1.0f);
                int down = 0;
                for (const auto& deck : ship.destroyed) {
                    down += static_cast<int>(std::count(deck.begin(), deck.end(), true));
                }
                if (share > 0.0f && down > 0) {
                    ship.cannon_repair_start = now;
                    ship.cannon_repair_seconds = std::max(value("REPAIR_MODULE_TIME"), 1.0f);
                    ship.cannon_repair_total = std::min(down, static_cast<int>(std::ceil(down * share)));
                    ship.cannon_repair_done = 0;
                }
            }
        }
        const bool any_holes = !ship.flooding.leaks.empty() || !ship.flooding.dry_holes.empty() ||
            std::any_of(ship.flooding.board_holes.begin(), ship.flooding.board_holes.end(),
                        [](std::uint8_t holes) { return holes > 0; });
        if (kit == "REPAIR_ARMOR" && any_holes) {
            // Hull repair plugs every hole, above the waterline too (previously
            // those counts only ever grew), so a plugged dry hole
            // no longer floods when the sea reaches it.
            ship.flooding.leaks.clear();
            ship.flooding.dry_holes.clear();
            ship.flooding.underwater_holes.fill(0);
            ship.flooding.board_holes.fill(0);
            send_hole_count(index);
        }
        send_to_ship_owner(index, make_universal_ship_event(ship.scene_id, kEventUseRepairKit,
                                                            make_repair_context(ship, requested, now)));
        LogLine() << "Repair: scene=" << ship.scene_id << " " << kit << " (" << ship.repairs.timers.size()
                  << " modules)\n";
        return true;
    }

    auto handle_repair(Client& client, unsigned char requested) { repair_ship(client.ship, requested); }

    auto step_cannon_repairs(float game_time) {
        for (std::size_t index = 0; index < ships.size(); ++index) {
            BattleShip& ship = ships[index];
            if (ship.cannon_repair_start < 0.0f || ship.flooding.sunk) continue;
            const float progress =
                std::clamp((game_time - ship.cannon_repair_start) / ship.cannon_repair_seconds, 0.0f, 1.0f);
            const int due = static_cast<int>(std::floor(ship.cannon_repair_total * progress));
            int restored = 0;
            while (ship.cannon_repair_done < due) {
                // The deck with the most guns down gets the next one back.
                std::size_t best = ship.destroyed.size();
                int best_down = 0;
                for (std::size_t deck = 0; deck < ship.destroyed.size(); ++deck) {
                    const int down = static_cast<int>(
                        std::count(ship.destroyed[deck].begin(), ship.destroyed[deck].end(), true));
                    if (down > best_down) {
                        best = deck;
                        best_down = down;
                    }
                }
                if (best == ship.destroyed.size()) {
                    ship.cannon_repair_done = ship.cannon_repair_total;
                    break;
                }
                auto& deck = ship.destroyed[best];
                *std::find(deck.begin(), deck.end(), true) = false;
                ++ship.cannon_repair_done;
                ++restored;
            }
            if (ship.cannon_repair_done >= ship.cannon_repair_total) {
                ship.cannon_repair_start = -1.0f;
            }
            if (restored == 0) continue;
            send_to_ship_owner(static_cast<int>(index),
                               make_universal_ship_event(ship.scene_id, kEventSwitchCannonStateCombined,
                                                         make_weapons_context(ship, game_time)));
            LogLine() << "Guns repaired: scene=" << ship.scene_id << " " << restored << " ("
                      << ship.cannon_repair_done << "/" << ship.cannon_repair_total << ")\n";
        }
    }


    // Timed repairs tick; a repaired SAIL module spreads over the standing
    // sails (by what each lacks), and every change reaches the captains.
    auto step_repairs(float step_seconds) {
        for (std::size_t index = 0; index < ships.size(); ++index) {
            BattleShip& ship = ships[index];
            if (ship.flooding.sunk) continue;
            const float sails_before = naval::find_module(ship.loadout, "SAIL") != nullptr
                ? naval::find_module(ship.loadout, "SAIL")->current_hp
                : 0.0f;
            bool finished = false;
            const auto changed = naval::update_repairs(ship.repairs, ship.loadout, step_seconds, finished);
            if (std::find(changed.begin(), changed.end(), "SAIL") != changed.end()) {
                float gain = naval::find_module(ship.loadout, "SAIL")->current_hp - sails_before;
                float missing = 0.0f;
                std::vector<std::size_t> standing;
                for (std::size_t sail = 0; sail < ship.model.sails.size(); ++sail) {
                    if (ship.sail_hp[sail] < ship.sail_base_hp[sail] && !ship.sail_gone[sail]) {
                        standing.push_back(sail);
                        missing += ship.sail_base_hp[sail] - ship.sail_hp[sail];
                    }
                }
                for (std::size_t sail : standing) {
                    const float share = missing > 0.0f ? (ship.sail_base_hp[sail] - ship.sail_hp[sail]) / missing : 0.0f;
                    ship.sail_hp[sail] = std::min(ship.sail_base_hp[sail], ship.sail_hp[sail] + gain * share);
                    ship.sail_dirty[sail] = true;
                }
                sync_sail_module(ship);
            }
            if (!changed.empty()) {
                mark_datacore(static_cast<int>(index));
            }
            const std::uint8_t status = naval::repair_status(ship.repairs);
            if (status != ship.repair_status) {
                ship.repair_status = status;
                send_to_ship_owner(static_cast<int>(index),
                                   make_universal_ship_event(ship.scene_id, kEventRepairStatus, {status}));
            }
            if (finished) {
                send_to_ship_owner(static_cast<int>(index),
                                   make_universal_ship_event(ship.scene_id, kEventRepairIsFinished, {}));
            }
        }
    }


    // One ship fires: a validated ShipFireMessage context from its captain or
    // its bot. Returns whether any gun fired.
    auto fire_ship(int index, std::vector<unsigned char> fire_context) -> bool {
        BattleShip& shooter = ships[index];
        if (shooter.flooding.sunk || shooter.struck) {
            ++counters.fires_rejected;
            return false;
        }
        const float fire_game_time = game_time_at(Clock::now());
        // Crew shock stops firing (the client greys every deck out); reload
        // shock only stops reloading (update_reload_freeze).
        if (shooter.crew_shock_until > fire_game_time) {
            ++counters.fires_rejected;
            return false;
        }
        const bool single = fire_context[kShipFireModeOffset] == kFireModeSingle;
        if (single && !naval::guard::single_shot_allowed(shooter.single_shot_due, fire_game_time)) {
            ++counters.fires_rejected;
            return false;
        }
        auto fired = select_fired_cannons(shooter, fire_context, fire_game_time);
        // Each gun takes its shot from the hold; the rest stay loaded.
        const auto hold_before = shooter.hold;
        fired.erase(std::remove_if(fired.begin(), fired.end(),
                                   [&](const FiredCannon& gun) { return !take_shot_ammo(shooter, gun.deck); }),
                    fired.end());
        if (shooter.hold != hold_before) {
            send_hold(index);
        }
        if (fired.empty()) {
            // Nothing on that side is loaded: no echo, so the client fires
            // nothing either.
            ++counters.fires_rejected;
            return false;
        }
        ++counters.fires;
        ++shooter.broadsides;
        if (single) {
            shooter.single_shot_due = naval::guard::after_single_shot(
                shooter.single_shot_due, fire_game_time,
                naval::ship_attribute_or(shooter.loadout, shooter.modifiers, "SHIP_SINGLE_SHOT_COOLDOWN", 0.0f));
        }
        // Short-handed guns reload slower (hypothesis: by the manned share).
        const float gun_crew = std::max(crew_shares(shooter).guns, 0.05f);
        for (const FiredCannon& gun : fired) {
            shooter.reload_until[gun.deck][gun.cannon] =
                deck_reload_clock(shooter, gun.deck, fire_game_time) +
                deck_cannon_profile(shooter, gun.deck).reload_seconds / gun_crew;
        }
        set_fired_cannon_mask(fire_context, fired);
        std::uint16_t separate_audio = 0;
        if (luck_shots.size() < ships.size()) luck_shots.resize(ships.size(), 0);
        const ShotLuck luck{shot_luck, index, ++luck_shots[static_cast<std::size_t>(index)]};
        const auto planned = plan_fired_bullets(shooter, fire_context, fired, fire_game_time,
                                                fire_random, separate_audio, shot_luck.ready() ? &luck : nullptr);
        fire_context[kShipFireSeparateAudioOffset] =
            static_cast<unsigned char>(separate_audio & 0xff);
        fire_context[kShipFireSeparateAudioOffset + 1] =
            static_cast<unsigned char>((separate_audio >> 8) & 0xff);
        // FIRE changes the cannon state and plays recoil for the masked guns
        // on every client; it does not create a projectile. The owner then
        // gets the reload state, and one FIRE_BULLET per bullet follows on
        // the rolling clock. The separate-audio mask is what makes the
        // shooter's client skip the group broadside for a small salvo.
        send_spawned(make_universal_ship_event(shooter.scene_id, kEventFire, fire_context));
        send_to_ship_owner(index, make_universal_ship_event(
                                      shooter.scene_id, kEventSwitchCannonStateCombined,
                                      make_weapons_context(shooter, fire_game_time)));
        schedule_fired_bullets(index, fire_context, planned, fire_game_time);
        LogLine() << "FIRE accepted: scene=" << shooter.scene_id
                  << " side=" << static_cast<unsigned int>(fire_context[0])
                  << " mode=" << static_cast<unsigned int>(fire_context[kShipFireModeOffset])
                  << " cannons=" << fired.size()
                  << " audio=0x" << std::hex << separate_audio << std::dec << "\n";
        return true;
    }

    // Aim accuracy: the enemy nearest a captain's aim point (within a
    // quarter of the range), the server's own ideal shot at it, and the gap.
    auto note_aim(int shooter_index, unsigned char side, float zone_distance, float angle_deg) {
        BattleShip& shooter = ships[static_cast<std::size_t>(shooter_index)];
        if (shooter.bot || side > 4 || !std::isfinite(zone_distance) || !std::isfinite(angle_deg)) return;
        const ZoneAnchor zone = fire_zone_anchor(shooter, side);
        if (zone.deck < 0) return;
        const Vec3 aimed = zone.origin + side_space_point(angle_deg, zone_distance);
        const Vec3 world = rotate_y(from_side_space(side, aimed), shooter.motion.heading_deg);
        const float aim_x = shooter.motion.x + world.x;
        const float aim_z = shooter.motion.z + world.z;
        const float range = std::max(std::hypot(world.x, world.z), 1.0f);
        int target = -1;
        float nearest = std::max(0.25f * range, 60.0f);
        for (std::size_t index = 0; index < ships.size(); ++index) {
            const BattleShip& ship = ships[index];
            if (ship.team == shooter.team || ship.flooding.sunk || ship.struck) continue;
            const float d = std::hypot(ship.motion.x - aim_x, ship.motion.z - aim_z);
            if (d < nearest) {
                nearest = d;
                target = static_cast<int>(index);
            }
        }
        if (target < 0) return;
        const BattleShip& enemy = ships[static_cast<std::size_t>(target)];
        const BotAim ideal = resolve_bot_aim(
            shooter, side, enemy.motion,
            [&](float seconds) { return server_lookahead(enemy, seconds, config.nostalgia_sailing, sailing_tuning); },
            0.0f, 0.0f);
        if (!ideal.valid) return;
        shooter.aim_gaps.push_back(aim_gap(zone_distance, angle_deg, ideal) / range);
        if (shooter.gun_aim.guns.by_keys()) return;
        const naval::guard::AimMiss miss = aim_miss(zone_distance, angle_deg, ideal, range);
        shooter.aim_misses.push_back(miss);
        LogLine() << "Aim: scene=" << shooter.scene_id << " at " << enemy.scene_id << ", " << range << " m, along "
                  << miss.along * 100.0f << "% across " << miss.across * 100.0f << "%\n";
    }

    // At the end of a battle: each captain's aim accuracy, as the round's
    // scoreboard shows it (the result file's aim lines).
    auto report_aim_checks() {
        for (const BattleShip& ship : ships) {
            if (ship.bot || ship.aim_gaps.empty()) continue;
            LogLine() << "Aim accuracy: " << ship.player_name << " shots=" << ship.aim_gaps.size()
                      << " median=" << median_of(ship.aim_gaps) * 100.0f << "% of range"
                      << naval::guard::describe(ship.aim_misses) << "\n";
            if (naval::guard::too_perfect(ship.aim_misses)) {
                LogLine() << "Aim to look into: " << ship.player_name << "'s guns were laid more exactly than people manage, in "
                          << ship.aim_misses.size() << " aimed shots. No proof: watch their demo of this battle.\n";
            }
        }
    }

    auto handle_fire(Client& client, const ReceivedShipEvent& event) {
        std::vector<unsigned char> fire_context;
        if (!client.spawned || event.scene_id != ships[client.ship].scene_id ||
            waiting(game_time_at(Clock::now())) || !make_authoritative_fire_context(event, fire_context)) {
            ++counters.fires_rejected;
            return;
        }
        enforce_aim(ships[client.ship], fire_context, game_time_at(Clock::now()), true);
        const unsigned char side = fire_context[kShipFireSideOffset];
        const float zone_distance = read_f32(fire_context.data() + 7);
        const float angle = read_f32(fire_context.data() + 19) * 90.0f;
        if (fire_ship(client.ship, std::move(fire_context))) note_aim(client.ship, side, zone_distance, angle);
    }


    // An event about `ship` for everyone, in two versions: its captain's and
    // the one for every other client. `content(captain)` makes it.
    template <typename Content>
    void send_ship_event(const BattleShip& ship, std::int32_t event, const Content& content) {
        const int index = static_cast<int>(&ship - ships.data());
        for (const bool captain : {true, false}) {
            send_each(make_universal_ship_event(ship.scene_id, event, content(captain)), [&](const Client& client) {
                return client.connected && client.spawned && (client.ship == index && !client.spectator) == captain;
            });
        }
    }

    // A mast section's hit points, changed: to its captain now, to everyone
    // else as a share of all the masts, once per step (flush_syncs).
    void send_section_hp(BattleShip& ship, int section) {
        const auto& ref = ship.model.sections[static_cast<std::size_t>(section)];
        const int index = static_cast<int>(&ship - ships.data());
        send_each(make_universal_ship_event(ship.scene_id, kEventSyncMastHp,
                                            make_mast_hp_context(ref.mast, ref.section,
                                                                 ship.section_hp[static_cast<std::size_t>(section)])),
                  [&](const Client& client) {
                      return client.connected && client.spawned && client.ship == index && !client.spectator;
                  });
        ship.masts_dirty = true;
    }

    void send_shown_masts(BattleShip& ship) {
        if (!ship.masts_dirty) return;
        ship.masts_dirty = false;
        float share = 1.0f;
        const std::vector<float> shown = shown_section_hp(ship, share);
        // The game shows whole percents.
        if (share == ship.shown_masts || (std::fabs(share - ship.shown_masts) < 0.005f && share > 0.0f)) return;
        ship.shown_masts = share;
        const int index = static_cast<int>(&ship - ships.data());
        for (std::size_t section = 0; section < shown.size(); ++section) {
            const auto& ref = ship.model.sections[section];
            send_each(make_universal_ship_event(ship.scene_id, kEventSyncMastHp,
                                                make_mast_hp_context(ref.mast, ref.section, shown[section])),
                      [&](const Client& client) {
                          return client.connected && client.spawned && (client.ship != index || client.spectator);
                      });
        }
    }

    // A torn sail: its hit points and the SAIL module's (their sum), synced to
    // every captain with a new change stamp.
    auto apply_sail_damage(int index, const ShipHit& hit, const naval::HitResult& result) {
        BattleShip& target = ships[index];
        const int sail = rigging_index(target.model.sails, hit.zone, hit.centre);
        if (sail < 0) {
            return;
        }
        target.sail_hp[sail] = std::max(0.0f, target.sail_hp[sail] - result.total_damage());
        sync_sail_module(target);
        target.sail_dirty[sail] = true;
    }

    auto send_lost_sails(BattleShip& target, const std::vector<int>& lost) {
        for (int sail : lost) {
            target.sail_dirty[sail] = true;
        }
    }

    // BaseMastStructure.DoMastDamage: a section at zero falls, with all above.
    // A mast section falls, with everything above it and its sails.
    auto break_section(int index, int section) {
        BattleShip& target = ships[index];
        const auto& ref = target.model.sections[section];
        std::vector<int> lost;
        std::vector<unsigned char> destroyed{1};  // playEffects, then section ids
        const auto ids = fell_section(target, section, lost);
        target.masts_dirty = true;  // and all above it
        destroyed.insert(destroyed.end(), ids.begin(), ids.end());
        send_spawned(make_universal_ship_event(target.scene_id, kEventSectionDestroy, destroyed));
        send_lost_sails(target, lost);
        mark_datacore(index);
        LogLine() << "Mast down: scene=" << target.scene_id << " " << ref.collider << " ("
                  << ids.size() << " sections, " << lost.size() << " sails)\n";
    }

    auto apply_mast_damage(int index, const ShipHit& hit, const naval::HitResult& result, bool& mast_destroyed) {
        BattleShip& target = ships[index];
        const int section = rigging_index(target.model.sections, hit.zone, hit.centre);
        if (section < 0 || target.section_down[section]) {
            return;
        }
        float damage = 0.0f;
        for (const auto& entry : result.damage) damage += entry.damage;
        target.section_hp[section] = std::max(0.0f, target.section_hp[section] - damage);
        send_section_hp(target, section);
        if (target.section_hp[section] > 0.0f) {
            return;
        }
        break_section(index, section);
        mast_destroyed = true;
    }


    // Applies a DynamicShip chance only when this exact hull supplied one.
    // Unknown values preserve ordinary collision behaviour.
    auto roll_slot_probability(const BattleShip& target, const std::string& slot, bool crew) {
        const naval::ModuleSlot* module = naval::find_module(target.loadout, slot);
        float probability = module == nullptr ? -1.0f :
            (crew ? module->crew_hit_probability : module->hit_probability);
        if (probability < 0.0f || probability >= 1.0f) return true;
        if (probability <= 0.0f) return false;
        return std::uniform_real_distribution<float>(0.0f, 1.0f)(fire_random) < probability;
    }


    // A mast loss always shocks the rigging. Otherwise the damage must be a
    // concentrated burst: 12% of the total sail module within five seconds.
    auto rigging_shock_from_sail_damage(BattleShip& target, float damage, float game_time) {
        if (!(damage > 0.0f)) return false;
        const naval::ModuleSlot* sail = naval::find_module(target.loadout, "SAIL");
        if (sail == nullptr || !(sail->base_hp > 0.0f)) return false;
        if (target.rigging_shock_window_started < 0.0f ||
            game_time - target.rigging_shock_window_started > kRiggingShockWindowSeconds) {
            target.rigging_shock_damage = 0.0f;
            target.rigging_shock_window_started = game_time;
        }
        target.rigging_shock_damage += damage;
        if (target.rigging_shock_damage < sail->base_hp * kRiggingShockDamageFraction) return false;
        target.rigging_shock_damage = 0.0f;
        target.rigging_shock_window_started = -1.0f;
        return true;
    }


    // Reload shock follows heavy penetrating damage to one armour side in a
    // rolling window (config.reload_shock); dents never count, and a ship
    // just out of one is immune for a while.
    auto armor_shock_from_damage(BattleShip& target, const std::string& slot, float damage, float game_time) {
        const int side = slot == "ARMOR_FRONT" ? 0 : slot == "ARMOR_LEFT" ? 1 :
            slot == "ARMOR_RIGHT" ? 2 : slot == "ARMOR_BACK" ? 3 : -1;
        const naval::ModuleSlot* armor = naval::find_module(target.loadout, slot);
        if (side < 0 || armor == nullptr) return false;
        if (target.armor_shock_until > game_time || target.armor_shock_immune_until > game_time) return false;
        return reload_shock_from_hit(target.armor_shock_hits[static_cast<std::size_t>(side)], armor->base_hp,
                                     damage, game_time, config.reload_shock);
    }


    // A ball through a side runs on inside the hull for one beam's width and
    // can strike the guns behind it: the internal DECK_* colliders are one
    // box per gun, and the struck gun is the deck's nearest standing one.
        std::vector<naval::CurveKey> gun_destroy_curve{};

    // Whether the last knock_out_guns ball ran through the powder room.
    bool ball_crossed_powder = false;

    auto knock_out_guns(int index, const std::string& side, Vec3 at, Vec3 direction, float ball_damage,
                              int shooter) {
        ball_crossed_powder = false;
        BattleShip& target = ships[index];
        const float side_ratio = naval::module_ratio(target.loadout, side);
        const float depth = std::max(target.model.hull_width, 1.0f);
        const Vec3 a = ship_world_to_point(target.motion, at);
        const Vec3 b = ship_world_to_point(target.motion, at + direction * depth);
        bool changed = false;
        bool changed_modules = false;
        for (const auto& mesh : target.internal) {
            if (mesh.name == "POWDER") {
                // No module damage: a ball through the magazine is a place
                // for a fire to start (the ignition roll after this call),
                // and fire.h decides whether it blows up.
                ball_crossed_powder = ball_crossed_powder || segment_crosses_mesh(a, b, mesh) >= 0.0f;
                continue;
            }
            if (mesh.name == "RUDDER" || mesh.name == "WATER_PUMP") {
                // A ball must cross the physical collider and pass this hull's
                // own DynamicShip hitProbability.
                if (segment_crosses_mesh(a, b, mesh) >= 0.0f &&
                    roll_slot_probability(target, mesh.name, false)) {
                    naval::damage_module(target.loadout, mesh.name, ball_damage);
                    naval::add_damaged_module(target.repairs, target.loadout, target.modifiers, mesh.name);
                    changed_modules = true;
                }
                continue;
            }
            if (mesh.name.rfind("DECK_", 0) != 0) {
                continue;
            }
            const float t = segment_crosses_mesh(a, b, mesh);
            if (t < 0.0f) {
                continue;
            }
            const Vec3 crossing = a + (b - a) * t;
            for (std::size_t deck = 0; deck < target.model.decks.size(); ++deck) {
                const auto& layout = target.model.decks[deck];
                if (layout.slot_name != mesh.name || armed_deck_module(target, layout) == nullptr) {
                    continue;
                }
                int nearest = -1;
                float nearest_distance = 0.0f;
                for (std::size_t gun = 0; gun < layout.cannons.size(); ++gun) {
                    if (target.destroyed[deck][gun]) continue;
                    const auto& locator = layout.cannons[gun];
                    const Vec3 offset = crossing - Vec3{locator.x, locator.y, locator.z};
                    const float distance = dot(offset, offset);
                    if (nearest < 0 || distance < nearest_distance) {
                        nearest = static_cast<int>(gun);
                        nearest_distance = distance;
                    }
                }
                if (nearest >= 0 && roll_slot_probability(target, mesh.name, false) &&
                    naval::resolve_gun_hit(target.loadout, target.modifiers, gun_destroy_curve, side_ratio,
                                           fire_random)) {
                    target.destroyed[deck][nearest] = true;
                    changed = true;
                    send_statistic(shooter, kStatCannon, 1.0f);
                    LogLine() << "Gun knocked out: scene=" << target.scene_id << " "
                              << layout.slot_name << " cannon " << nearest << "\n";
                }
            }
        }
        if (changed) {
            send_to_ship_owner(index, make_universal_ship_event(
                                          target.scene_id, kEventSwitchCannonStateCombined,
                                          make_weapons_context(target, game_time_at(Clock::now()))));
        }
        if (changed_modules) {
            mark_datacore(index);
        }
    }


    // One BULLETS_HIT per ball: what it struck (sails it tore through and
    // where it stopped, merged), or the water.
    auto report_ball(const BattleProjectile& ball) {
        BattleShip& owner = ships[ball.shooter];
        if (config.bot_trace && owner.bot) {
            // Where a bot's shell went: what it struck, or how far long (or
            // short, negative) and to the side of its target it fell.
            naval::log::Line line;
            line << "Bot shell: scene=" << owner.scene_id << " shot=" << ball.unique_shot_id;
            if (ball.has_hit) {
                line << " struck=" << ball.hit_scene << " slot=" << static_cast<int>(ball.hit_slot);
            } else if (owner.bot_target >= 0 && static_cast<std::size_t>(owner.bot_target) < ships.size()) {
                const BattleShip& target = ships[owner.bot_target];
                const float rx = target.motion.x - ball.origin.x;
                const float rz = target.motion.z - ball.origin.z;
                const float length = std::max(std::hypot(rx, rz), 1.0f);
                const float dx = ball.position.x - target.motion.x;
                const float dz = ball.position.z - target.motion.z;
                line << " water target=" << target.scene_id << " long=" << (dx * rx + dz * rz) / length
                     << " lateral=" << (dx * rz - dz * rx) / length;
            }
            line << "\n";
        }
        if (ball.has_hit) {
            ++counters.hits;
            if (ball.hit_slot == slot_id_of("SAIL")) {
                ++owner.shells_sail;
            } else {
                ++owner.shells_hull;
            }
            send_to_ship_owner(ball.shooter,
                               make_universal_ship_event(
                                   owner.scene_id, kEventBulletsHit,
                                   make_shoot_logger_context(ball, ball.hit_at, owner.scene_id, ball.hit_scene,
                                                             false, ball.fire_time, ball.hit_slot, ball.hit_zone,
                                                             &ball.hit_result)));
            return;
        }
        ++counters.water;
        send_to_ship_owner(ball.shooter,
                           make_universal_ship_event(
                               owner.scene_id, kEventBulletsHit,
                               make_shoot_logger_context(ball, ball.position, owner.scene_id, -1, true,
                                                         ball.fire_time, 0, std::string())));
    }


    // Shells fly in the clients' 3.2 ms steps (fly_shell), checked each server
    // step: the step's segment is tested against every ship but the shooter's.
    auto step_projectiles(float game_time, float step_seconds) {
        // One pass: shells that stop are dropped, the rest kept in order.
        naval::keep_in_order(projectiles, [&](BattleProjectile& shell) {
            BattleProjectile* const projectile = &shell;
            const Vec3 previous_position = projectile->position;
            advance_shell(*projectile, step_seconds);

            // Water is a moving height field, not y == 0.  Test it before
            // accepting any hull/sail collision farther along this tick.
            const float water_t = first_water_crossing(previous_position, projectile->position, water);

            const BattleShip& shooter = ships[projectile->shooter];
            int hit_ship = -1;
            ShipHit solid;
            std::vector<ShipHit> sails_crossed;
            const Vec3 middle = (previous_position + projectile->position) * 0.5f;
            const Vec3 half_step = (projectile->position - previous_position) * 0.5f;
            const float half = std::sqrt(dot(half_step, half_step));
            for (std::size_t index = 0; index < ships.size(); ++index) {
                if (static_cast<int>(index) == projectile->shooter || ships[index].flooding.sunk ||
                    ((config.promod || shooter.bot) && ships[index].team == shooter.team) ||
                    (shooter.bot && npc_protected(index))) {
                    continue;
                }
                // Most hulls are far from a shell: passed over before the
                // two hits are even made (segment_hits_ship tests it too).
                if (step_far_from_ship(middle, half, ships[index]) ||
                    segment_far_from_ship(previous_position, projectile->position, ships[index])) {
                    continue;
                }
                ShipHit candidate;
                std::vector<ShipHit> candidate_sails;
                if (segment_hits_ship(previous_position, projectile->position, ships[index],
                                      projectile->sails_hit, candidate, candidate_sails)) {
                    if (water_t >= 0.0f) {
                        candidate_sails.erase(
                            std::remove_if(candidate_sails.begin(), candidate_sails.end(),
                                           [&](const ShipHit& hit) { return hit.t >= water_t; }),
                            candidate_sails.end());
                        if (candidate.t >= water_t) {
                            candidate.t = 2.0f;
                        }
                        if (candidate.t > 1.0f && candidate_sails.empty()) {
                            continue;
                        }
                    }
                    const float first = std::min(
                        candidate.t, candidate_sails.empty() ? 2.0f : candidate_sails.front().t);
                    const float best = hit_ship < 0 ? 3.0f
                                                    : std::min(solid.t, sails_crossed.empty()
                                                                            ? 2.0f
                                                                            : sails_crossed.front().t);
                    if (first < best) {
                        hit_ship = static_cast<int>(index);
                        solid = candidate;
                        sails_crossed = std::move(candidate_sails);
                    }
                }
            }
            if (hit_ship >= 0) {
                BattleShip& target = ships[hit_ship];
                note_engagement(projectile->shooter, hit_ship, game_time);
                const Vec3 travel = projectile->position - previous_position;
                const Vec3 direction = travel * (1.0f / std::max(std::sqrt(dot(travel, travel)), 1e-4f));
                const Vec3 forward = side_direction(target.motion.heading_deg, 0, 0.0f);
                const float along = dot(normalized_xz(direction), forward);
                const auto& deck = shooter.model.decks.size() > projectile->deck_index
                    ? &shooter.model.decks[projectile->deck_index]
                    : nullptr;
                naval::Shot shot;
                shot.cannon = deck != nullptr ? armed_deck_module(shooter, *deck) : nullptr;
                shot.cannon_ship = &shooter.loadout;
                shot.cannon_modifiers = &shooter.modifiers;
                shot.projectile = projectile->projectile;
                shot.single_shot = projectile->fire_mode == kFireModeSingle;
                bool structure_changed = false;
                auto report_hit = [&](const ShipHit& hit) {
                    const Vec3 at = previous_position + travel * std::clamp(hit.t, 0.0f, 1.0f);
                    const std::string slot = hit_slot_name(hit);
                    shot.distance_m = std::sqrt(dot(at - projectile->origin, at - projectile->origin));
                    naval::Impact impact;
                    impact.slot = slot;
                    // The struck face's normal is in ship space; bring the
                    // ball's direction there to measure the impact angle.
                    const Vec3 local_direction = ship_world_to_point(target.motion, previous_position + direction) -
                        ship_world_to_point(target.motion, previous_position);
                    const float normal_length = std::sqrt(dot(hit.normal, hit.normal));
                    if (normal_length > 1e-4f) {
                        const float cosine = std::clamp(
                            -dot(local_direction, hit.normal) / normal_length, -1.0f, 1.0f);
                        impact.impact_angle_deg = std::acos(cosine) * 180.0f / 3.14159265358979323846f;
                    }
                    impact.rake_angle_deg =
                        std::acos(std::clamp(std::fabs(along), 0.0f, 1.0f)) * 180.0f / 3.14159265358979323846f;
                    impact.from_bow = along < 0.0f;  // travelling towards the stern
                    naval::HitResult result;
                    const bool slot_hit = roll_slot_probability(target, slot, false);
                    const bool crew_hit = slot_hit && roll_slot_probability(target, slot, true);
                    if (shot.cannon != nullptr && slot_hit) {
                        result = naval::resolve_hit(tables, target.loadout, target.modifiers, shot, impact, crew_hit);
                    }
                    bool mast_destroyed = false;
                    if (slot == "SAIL") {
                        apply_sail_damage(hit_ship, hit, result);
                    } else if (slot == "MAST") {
                        apply_mast_damage(hit_ship, hit, result, mast_destroyed);
                    }
                    if (result.penetrated && slot.rfind("ARMOR_", 0) == 0) {
                        knock_out_guns(hit_ship, slot, at, direction,
                                       shot.cannon != nullptr ? shot.cannon->cannon_basic_damage : 0.0f,
                                       projectile->shooter);
                        // Fire (fire.h): a penetrating ball may set the hull
                        // alight, inside the powder room if it ran through it.
                        if (shot.cannon != nullptr && shot.cannon_ship != nullptr && !target.flooding.sunk &&
                            config.fire_chance_scale > 0.0f) {
                            const int board = naval::board_of_slot(slot);
                            const float cannon_fire = naval::slot_attribute_or(
                                *shot.cannon_ship, *shot.cannon_modifiers, shot.cannon->slot_id, "FIRE_PROBABILITY", 0.0f);
                            float chance = std::min(1.0f, config.fire_chance_scale * naval::fire_ignition_chance(
                                target.fire_params, cannon_fire, naval::module_ratio(target.loadout, slot), board));
                            if (sure_fire >= 0.0f && !target.bot && game_time - config.wait_seconds >= sure_fire) {
                                chance = 1.0f;
                                sure_fire = -1.0f;
                            }
                            if (chance > 0.0f && std::uniform_real_distribution<float>(0.0f, 1.0f)(fire_random) < chance) {
                                const bool started = !target.fire.burning;
                                const Vec3 local = ship_world_to_point(target.motion, at);
                                std::array<float, 3> centre{local.x, local.y, local.z};
                                if (ball_crossed_powder && !target.fire_params.powder.empty()) {
                                    centre = target.fire_params.powder_centre;
                                }
                                naval::ignite(target.fire, target.fire_params, centre, board, projectile->shooter);
                                if (started) {
                                    std::vector<unsigned char> context;
                                    append_f32(context, centre[0]);
                                    append_f32(context, centre[1]);
                                    append_f32(context, centre[2]);
                                    send_spawned(make_universal_ship_event(target.scene_id, kEventInitFire, context));
                                    LogLine() << "Fire: scene=" << target.scene_id << " " << slot
                                              << (ball_crossed_powder ? " in the powder room" : "") << " (chance "
                                              << chance << ")\n";
                                }
                            }
                        }
                        // A hole leaks when it is under the sea where it is:
                        // the sea the hull floats on at the impact point, in
                        // world space (hull_sea_height), so the hull's heel
                        // and its settling as it fills count, plus a server-
                        // drawn error (kLeakSeaJitter). One above the water is
                        // kept and floods once the sea reaches it
                        // (flood_dry_hole). Previously a plane
                        // SHIP_WATERLINE_HEIGHT above the sea under the hull's
                        // centre decided it, so ordinary hits above the water
                        // opened leaks.
                        const int board = naval::board_of_slot(slot);
                        const float sea_at = hull_sea_height(target, at.x, at.z) +
                            kLeakSeaJitter * std::normal_distribution<float>(0.0f, 1.0f)(fire_random);
                        const auto holes_before = target.flooding.leaks.size();
                        if (naval::open_hole(target.flooding, target.flood_params, board, at.y, sea_at,
                                             fire_random)) {
                            const bool leaked = target.flooding.leaks.size() > holes_before;
                            if (leaked) {
                                send_statistic(projectile->shooter, kStatHole, 1.0f);
                            } else if (at.y >= sea_at) {
                                const Vec3 local = ship_world_to_point(target.motion, at);
                                naval::note_dry_hole(target.flooding, board, local.x, local.y, local.z);
                            }
                            if (config.hit_trace) {
                                LogLine() << "Hole: scene=" << target.scene_id << " board=" << board
                                          << " height=" << at.y - sea_at << " above the sea"
                                          << (leaked ? ", leak" : at.y >= sea_at ? ", dry" : ", no leak") << "\n";
                            }
                        }
                    }
                    structure_changed = structure_changed || !result.damage.empty();
                    if (!result.damage.empty()) {
                        if (result.total_damage() > 0.0f) {
                            reset_leave_timer_after_damage(projectile->shooter, game_time);
                        }
                        target.last_attacker = projectile->shooter;
                        float crew = 0.0f, hull = 0.0f, armor_damage = 0.0f;
                        for (const auto& entry : result.damage) {
                            if (entry.slot_id == naval::slot_id("CREW")) {
                                crew += entry.damage;
                            } else {
                                hull += entry.damage;
                                if (entry.slot_id == naval::slot_id(slot) && slot.rfind("ARMOR_", 0) == 0) {
                                    armor_damage += entry.damage;
                                }
                            }
                        }
                        ships[projectile->shooter].damage_dealt += hull;
                        target.damage_taken += hull;
                        const auto shooter = static_cast<std::size_t>(projectile->shooter);
                        if (target.hull_damage_from.size() <= shooter) {
                            target.hull_damage_from.resize(shooter + 1, 0.0f);
                            target.crew_lost_to.resize(shooter + 1, 0.0f);
                        }
                        target.hull_damage_from[shooter] += hull;
                        target.crew_lost_to[shooter] += crew;
                        // The HUD adds the value to an "xN" counter, so a
                        // hull, sail or mast hit counts 1 (the client's own
                        // BattleStatisticsHUDTest posts 1f); crew counts
                        // the sailors lost.
                        send_statistic(projectile->shooter,
                                       slot == "SAIL" ? kStatSail : slot == "MAST" ? kStatMast : kStatHull,
                                       hull > 0.0f ? 1.0f : 0.0f);
                        send_crew_statistic(projectile->shooter, crew, game_time);
                        // A shock is a concentrated event. The precise vanilla
                        // thresholds are not in the client assets, so use each
                        // target's own armour and crew pools rather than one
                        // threshold copied from a particular hull.
                        const bool armor_shock = result.penetrated &&
                            armor_shock_from_damage(target, slot, armor_damage, game_time);
                        const bool rigging_shock = mast_destroyed ||
                            (slot == "SAIL" && rigging_shock_from_sail_damage(target, hull, game_time));
                        bool crew_shock = false;
                        if (crew > 0.0f) {
                            const naval::ModuleSlot* crew_module = naval::find_module(target.loadout, "CREW");
                            const float threshold = std::max(
                                kCrewShockSailors,
                                crew_module != nullptr ? crew_module->base_hp * kCrewShockDamageFraction : 0.0f);
                            if (target.crew_shock_window_started < 0.0f ||
                                game_time - target.crew_shock_window_started > kCrewShockWindowSeconds) {
                                target.crew_shock_damage = 0.0f;
                                target.crew_shock_window_started = game_time;
                            }
                            target.crew_shock_damage += crew;
                            if (target.crew_shock_damage >= threshold) {
                                target.crew_shock_damage = 0.0f;
                                target.crew_shock_window_started = -1.0f;
                                crew_shock = true;
                            }
                        }
                        if (armor_shock || rigging_shock || crew_shock) {
                            trigger_criticals(projectile->shooter, hit_ship, armor_shock, rigging_shock,
                                              crew_shock, game_time);
                        }
                        if (crew_shock) {
                            send_spawned(make_universal_ship_event(target.scene_id, kEventCrewHitReaction, {}));
                        }
                    }
                    counters.damage += result.total_damage();
                    // Merge into the ball's one report; the last (deepest)
                    // impact names it, with its penetration and thickness.
                    auto& merged = projectile->hit_result;
                    const auto entries = merged.damage;
                    merged = result;
                    merged.damage.insert(merged.damage.begin(), entries.begin(), entries.end());
                    merged.penetrated = result.penetrated || (projectile->has_hit && !entries.empty());
                    projectile->has_hit = true;
                    projectile->hit_scene = target.scene_id;
                    projectile->hit_at = at;
                    projectile->hit_slot = slot_id_of(slot);
                    projectile->hit_zone = hit.zone;
                    if (config.hit_trace) {
                        naval::log::Line line;
                        line << "HIT scene=" << target.scene_id << " zone=" << hit.zone
                             << " angle=" << impact.impact_angle_deg
                             << " distance=" << shot.distance_m
                             << " penetration=" << result.penetration << "/" << result.final_thickness
                             << (result.penetrated ? " PENETRATED" : " bounced");
                        for (const auto& entry : result.damage) {
                            line << " slot" << entry.slot_id << "=" << entry.damage;
                        }
                        line << "\n";
                    }
                    return at;
                };
                for (const ShipHit& sail : sails_crossed) {
                    report_hit(sail);
                    projectile->sails_hit.push_back(sail.zone);
                }
                const bool stopped = solid.t <= 1.0f;
                if (stopped) {
                    projectile->position = report_hit(solid);
                    report_ball(*projectile);
                }
                // ClientShipController applies a full ShipInstance context on
                // SHIP_DATACORE_SYNC, so this updates the ship's actual module
                // health rather than only presenting a hit notification.
                if (structure_changed) {
                    target.datacore_dirty = true;
                }
                if (stopped) {
                    return false;
                }
            }
            if (water_t >= 0.0f) {
                projectile->position = previous_position +
                    (projectile->position - previous_position) * water_t;
                report_ball(*projectile);
                return false;
            }
            if (projectile->age >= 20.0f) {
                report_ball(*projectile);
                return false;
            }
            return true;
        });
    }


    auto refresh_battle_generation() -> bool {
        refresh_roster_header();
        const std::string next = roster_snapshot.readable() ? roster_generation : std::string();
        if (next.empty() || next == battle_generation) return true;
        LogLine(kLogNow) << "New battle generation: replacing previous battle and reconnect slots\n";
        for (const auto& client : clients) {
            if (client.connected) peer->CloseConnection(client.guid, true);
        }
        clients.clear();
        battle_running = false;
        const bool reset = reset_battle();
        if (reset && config.promod) start_battle();
        return reset;
    }


    auto handle_join(RakNet::Packet* packet) {
        const auto refuse = [&](const std::string& why) {
            log_peer(address_key(packet), "Join refused: " + why);
            peer->CloseConnection(packet->guid, true);
        };
        // Each join spawns the captain again (every SHIP_INIT): a connection
        // gets three, then one every two seconds. Past that, a connection
        // that has joined keeps its seat and the join is ignored; one that
        // has not is refused and closed, so the client learns at once
        // instead of waiting out the join deadline (kJoinTimeout) unanswered.
        if (!join_buckets.try_emplace(packet->guid.g, kJoinsPerSecond, kJoinBurst).first->second.take(Clock::now())) {
            const Client* joined = client_for(packet->guid);
            if (joined == nullptr || !joined->connected) {
                refuse("too many joins from " + std::string(packet->systemAddress.ToString(false)));
                return;
            }
            log_peer(packet->guid.g, "Join ignored: too many joins from " +
                                         std::string(packet->systemAddress.ToString(false)));
            return;
        }
        if (!refresh_battle_generation()) {
            peer->CloseConnection(packet->guid, true);
            return;
        }
        // The joined text is the client's: a name and, from a loader that has
        // one, a join token. It never becomes a ship's name in Promod (the
        // roster's is), and it must be a plain name of at most 64 bytes before
        // it is compared, logged or kept.
        std::string name, token;
        naval::guard::split_join_token(read_dotnet_string(packet), name, token);
        if (!naval::guard::valid_joined_name(name)) {
            refuse("not a valid captain name (" + std::to_string(name.size()) + " bytes) from " +
                   packet->systemAddress.ToString(false));
            return;
        }

        // _write_roster removes the previous result before handing out a new
        // instance state.  Once every old reconnect grace has expired the
        // client list is empty but timed_out_players still names the former
        // battle's captains.  Reload that freshly written roster before
        // consulting those names, otherwise the next battle for the same
        // party is refused as a late reconnect to the old one.
        //
        // Keep the expired-name guard for a genuine stale reconnect: its old
        // result is still present, so it must not reset the finished battle.
        // A result still on its way to the disk is waited for, or its
        // absence would read as the lobby's removal.
        if (!config.promod && clients.empty() && (result_writer.flush(), !std::ifstream(result_file).good()) &&
            !reset_battle()) {
            peer->CloseConnection(packet->guid, true);
            return;
        }
        if (std::any_of(timed_out_players.begin(), timed_out_players.end(), [&](const std::string& timed_out) {
                return names_equal(timed_out, name);
            })) {
            refuse(name + " reconnect grace expired");
            return;
        }
        Client* client = client_for(packet->guid);
        // A connection keeps the captain it first joined as: it cannot join
        // again as someone else and take their seat.
        if (client != nullptr && !names_equal(client->name, name)) {
            refuse(name + ": this connection already joined as " + client->name);
            return;
        }
        if (client == nullptr) {
            client = client_named(name);
        }
        if (client != nullptr && client->connected && client->guid != packet->guid) {
            refuse(name + " already has a live battle connection");
            return;
        }
        // A reconnecting captain gets their own ship back; a new one takes
        // the first free roster player slot that names them. In Promod the
        // lobby's maps name the seat and spell the name.
        int ship = client != nullptr ? client->ship : -1;
        std::string canonical = name;
        bool watcher = false;
        int own_slot = -1;  // Promod: the captain's own reserved seat
        if (config.promod) {
            for (const auto& [key, slot] : promod_reservations) {
                if (names_equal(key, name)) {
                    ship = own_slot = slot;
                    canonical = key;
                }
            }
            for (const auto& [key, slot] : promod_watchers) {
                if (names_equal(key, name)) {
                    ship = slot;
                    canonical = key;
                    watcher = true;
                }
            }
            for (const auto& [key, slot] : promod_commands) {
                // Took over a bot's ship from the lobby: it is theirs if it
                // still floats, else they see their own wreck.
                if (own_slot >= 0 && names_equal(key, name) && !ships[slot].flooding.sunk && !ships[slot].struck) ship = slot;
            }
        }
        const auto free_seat = [&]() {
            for (std::size_t index = 0; index < ships.size() && ship < 0; ++index) {
                if (!ships[index].bot && client_of_ship(static_cast<int>(index)) == nullptr &&
                    roster_name_accepts(roster[index].name, name, config.promod)) {
                    ship = static_cast<int>(index);
                }
            }
        };
        if (ship < 0) free_seat();
        // Not in the battle yet: the open world may have just appended them.
        if (ship < 0 && client == nullptr && extend_roster()) free_seat();
        if (ship < 0 || static_cast<std::size_t>(ship) >= ships.size()) {
            refuse(name + " is not in the battle roster");
            return;
        }
        // One live captain per ship: a second connection cannot take over a
        // ship whose captain is still connected.
        if (!watcher && std::any_of(clients.begin(), clients.end(), [&](const Client& other) {
                return other.connected && !other.spectator && other.ship == ship && other.guid != packet->guid;
            })) {
            refuse(name + ": scene " + std::to_string(ships[ship].scene_id) + " already has its captain connected");
            return;
        }
        if (config.promod) {
            // Captain identity: the IP that joined the lobby for that seat
            // (#addr), and for a watcher the captain's own seat's IP, or the IP
            // the lobby gave with the watch command.
            const std::string from = packet->systemAddress.ToString(false);
            std::string bound;
            if (own_slot >= 0) {
                // Read again: the lobby lists a new address when the captain
                // joins it again from one, in the middle of a round. From the
                // roster's snapshot, which reads the file only if it changed.
                refresh_roster_header();
                if (roster_snapshot.readable() && !roster_addresses.empty()) promod_addresses = roster_addresses;
                // And the seats' tokens: a newcomer admitted into a bot's ship
                // mid-round has one the round began without.
                if (roster_snapshot.readable() && roster_generation == battle_generation && !roster_tokens.empty()) {
                    promod_tokens = roster_tokens;
                    promod_tokens_required = roster_tokens_required;
                }
                const auto address = promod_addresses.find(own_slot);
                if (address != promod_addresses.end()) bound = address->second;
            } else if (watcher) {
                const auto address = promod_watcher_addresses.find(canonical);
                if (address != promod_watcher_addresses.end()) bound = address->second;
            }
            if (!bound.empty() && bound != from) {
                refuse(name + " from " + from + ", not the address that joined");
                return;
            }
            // The optional join token of the captain's seat (#token).
            const auto expected = own_slot >= 0 ? promod_tokens.find(own_slot) : promod_tokens.end();
            if (expected != promod_tokens.end() && !token.empty() && !same_secret(expected->second, token)) {
                refuse(name + ": wrong join token");
                return;
            }
            if (expected != promod_tokens.end() && token.empty() && promod_tokens_required) {
                refuse(name + ": this roster requires a join token");
                return;
            }
        }
        if (client == nullptr) {
            clients.push_back(Client{});
            client = &clients.back();
        }
        client->guid = packet->guid;
        client->name = canonical;
        client->ship = ship;
        client->connected = true;
        client->spectator = watcher;
        client->spawned = false;
        client->next_reliable_sequence = 0;
        if (demo.active()) {
            if (client->demo_id != 0) demo.left(client->demo_id);
            client->demo_id = ++demo_ids;
            demo.joined(client->demo_id, "{\"name\":" + naval::BattleDemo::quoted(canonical) + ",\"ship\":" +
                                             std::to_string(ships[ship].scene_id) + ",\"watcher\":" + (watcher ? "true}" : "false}"));
        }
        naval::guard::JoinDeadline::Timing join_timing;
        if (join_deadline.joined(packet->guid.g, Clock::now(), &join_timing)) {
            naval::log::Line line;
            line << "Join timing: " << canonical << " joined " << join_timing.to_join.count()
                 << " ms after connecting; " << join_timing.pings << " ping(s) before it";
            if (join_timing.pings > 0) line << ", the first at " << join_timing.to_first_ping.count() << " ms";
            line << "\n";
        }
        if (config.promod && !watcher && own_slot >= 0 && ship != own_slot) begin_command(*client, ship);
        if (static_cast<std::size_t>(ship) < player_paused.size()) {
            player_paused[ship] = false;
        }
        // Open world only: a "*" development row takes the joined name. In
        // Promod the roster's name is the ship's, whatever the client sent.
        if (!config.promod && ships[ship].player_name.empty()) {
            ships[ship].player_name = canonical;
        }
        send_message(peer, packet, make_join_accept(), RELIABLE_ORDERED);
        LogLine(kLogNow) << "Join: " << canonical << " -> scene " << ships[ship].scene_id << " ("
                         << clients.size() << "/" << players_in_roster() << " captains)\n";
        if (battle_running) {
            send_reliable(*client, make_universal_info_players(shown_as(*client), ships, ships[ship].team));
        } else if (clients.size() == players_in_roster()) {
            start_battle();
        }
    }


    auto handle_instance_message(RakNet::Packet* packet) {
        Client* client = client_for(packet->guid);
        if (client == nullptr) {
            return;
        }
        const auto received = parse_instance_message(packet);
        if (!received.valid) {
            log_peer(packet->guid.g, "Battle application message from " + client->name + ": " + received.error);
            return;
        }
        demo.received(client->demo_id, received.content - 2, received.content_length + 2);
        if (received.handler == kRequestManager && battle_running && !client->spawned) {
            // The client asks only after it has accepted INFO_PLAYERS and its
            // battle scene has finished loading. Any action counts: the client
            // (BattleClient.SendInitRequest) sets only the handler on a pooled
            // UniversalMessage whose Reset() keeps the last action, so a second
            // battle in one session can send a stale one.
            if (received.action != kDefaultAction) {
                log_peer(packet->guid.g, "Spawn request from " + client->name + " with stale action " +
                                             std::to_string(static_cast<int>(received.action)));
            }
            // A spawn sends every ship's SHIP_INIT: rate-limited per captain.
            if (!client->spawns.take(Clock::now())) {
                log_peer(packet->guid.g, "Spawn request from " + client->name + " ignored: too many");
                return;
            }
            spawn_for(*client);
            return;
        }
        if (client->spectator) return;
        if (received.handler == kShipsManager && received.action == kShipInput) {
            // A struck ship's helm and sails stay where striking left them
            //: its input is read for the client's clock, not applied.
            naval::ShipControl ignored;
            AimReport report;
            const bool aimed = decode_aim_report(received, report);
            // A shot's own report repeats the last helm order and may come late.
            naval::ShipControl& control =
                client->spawned && (ships[client->ship].struck || (aimed && (report.shot || report.keys)))
                    ? ignored : ships[client->ship].control;
            if (!client->spawned || !decode_ship_input(received, control)) {
                ++counters.inputs_rejected;
                return;
            }
            ++client->inputs;
            client->last_input_at = Clock::now();
            if (aimed) {
                take_aim_report(ships[client->ship], report, game_time_at(client->last_input_at));
            }
            if (!client->hold_sent) {
                send_stocked_hold(*client);
            }
            if (!client->water_clock_forced) {
                // First live input: the client has finished loading and
                // processes messages in real time.
                const float now_time = game_time_at(client->last_input_at);
                send_reliable(*client,
                              make_universal_environment(now_time, kWaterResyncNudgeMs, wind_heading));
                send_reliable(*client, make_universal_environment(now_time, 0, wind_heading));
                client->water_clock_forced = true;
            }
            return;
        }
        if (received.handler == kBattleChatManager &&
            (received.action == kAllChat || received.action == kTeamChat)) {
            std::string text;
            if (!client->spawned || !decode_chat_text(received.content, received.content_length, text)) {
                return;
            }
            const auto now = Clock::now();
            const auto notice = [&](const char* message) {
                if (client->chat_notices.take(now)) send_system_chat(*client, message);
            };
            // The length first: nothing else reads a line over the limit.
            if (text.size() > kMaxBattleChatBytes) {
                log_peer(packet->guid.g, "Battle chat from " + client->name + " dropped: " +
                                             std::to_string(text.size()) + " bytes");
                notice(kChatLongMessage);
                return;
            }
            if (!client->chat.take(now)) {
                log_peer(packet->guid.g, "Battle chat from " + client->name + " dropped: rate");
                notice(kChatRateMessage);
                return;
            }
            // One line, no control characters, no rich-text tags; the link
            // check reads the line as sent and as shown.
            const std::string shown = naval::guard::chat_display_text(text);
            if (shown.empty()) return;
            LogLine() << "Battle chat from " << client->name << ": " << shown << "\n";
            const auto& no_chat = roster_no_chat();
            const auto muted = [&](const std::string& name) {
                return std::any_of(no_chat.begin(), no_chat.end(),
                                   [&](const std::string& entry) { return names_equal(entry, name); });
            };
            // Whose team chat a client reads: a captain's own team. A
            // spectator reads only the team of the seat they captain (a sunk
            // captain watching a teammate); a visitor who captains nothing
            // reads no team chat, whichever ship they watch.
            const auto chat_team = [&](const Client& reader) -> int {
                if (!reader.spectator) return ships[reader.ship].team;
                if (!config.promod) return -1;
                for (const auto& [key, slot] : promod_reservations) {
                    if (names_equal(key, reader.name) && slot >= 0 && static_cast<std::size_t>(slot) < ships.size()) {
                        return ships[slot].team;
                    }
                }
                return -1;
            };
            if (shown[0] == '/') {
                handle_chat_command(*client, shown);
            } else if (muted(client->name)) {
                send_system_chat(*client, kChatOffMessage);
            } else if (contains_link(text) || contains_link(shown)) {
                LogLine() << "Battle chat from " << client->name << " dropped: link\n";
                send_system_chat(*client, kLinkMessage);
            } else {
                // Relay to every captain, or only the sender's side for
                // team chat. The sender's own client shows its line only
                // when the server echoes it back. A minor's account gets
                // no one's lines.
                const auto line = make_universal_player_chat(
                    received.action, naval::guard::chat_display_text(client->name), shown);
                const int team = chat_team(*client);
                send_each(line, [&](const Client& other) {
                    return other.connected && other.spawned && !muted(other.name) &&
                           (received.action == kAllChat || (team >= 0 && chat_team(other) == team));
                });
                if (bot_chat_at < 0.0f && bot_chat_next < bot_chat.size() && team >= 0) {
                    bot_chat_at = game_time_at(now) + kBotAnswerSeconds;
                    bot_chat_team = team;
                    bot_chat_action = received.action;
                }
            }
            return;
        }
        if (received.handler == kShipsManager && received.action == kShipEvent) {
            ReceivedShipEvent event;
            if (!decode_ship_event(received, event)) {
                ++counters.fires_rejected;
                return;
            }
            if (event.scene_id != ships[client->ship].scene_id) {
                ++counters.other;
                return;
            }
            if (event.event_type == kEventCanAssignCrew) {
                unsigned char result = 0;
                int locking_scene = -1;
                int target_index = -1;
                std::int64_t wreck_item_id = 0;
                if (event.context_length == 1) {
                    const int wanted_scene = event.context[0];
                    for (std::size_t index = 0; index < ships.size(); ++index) {
                        if (ships[index].scene_id == wanted_scene) {
                            target_index = static_cast<int>(index);
                            break;
                        }
                    }
                    if (target_index >= 0 && static_cast<std::size_t>(target_index) < wreck_locks.size()) {
                        const BattleShip& inspector = ships[client->ship];
                        const BattleShip& target = ships[target_index];
                        wreck_item_id = wreck_hold_for(target, client->name);
                        if (inspector.ship_item_id > 0 && wreck_item_id > 0 &&
                            may_inspect_wreck(inspector, target, battle_over)) {
                            const int owner = wreck_locks[target_index];
                            if (owner < 0 || owner == client->ship) {
                                wreck_locks[target_index] = client->ship;
                                result = 1;
                            } else if (static_cast<std::size_t>(owner) < ships.size()) {
                                result = 2;
                                locking_scene = ships[owner].scene_id;
                            }
                        }
                    }
                }
                send_reliable(*client, make_universal_ship_event(
                                           ships[client->ship].scene_id, kEventCanAssignCrew,
                                           make_can_assign_crew_context(result, false, locking_scene)));
                if (result == 1) {
                    send_reliable(*client, make_universal_ship_event(
                                               ships[client->ship].scene_id, kEventGetDerelictShipItems,
                                               make_derelict_ship_items_context(
                                                   ships[client->ship], ships[target_index], wreck_item_id)));
                    LogLine() << "Inspect wreck: " << client->name << " scene "
                              << ships[target_index].scene_id << " hold " << wreck_item_id << "\n";
                }
                return;
            }
            if (event.event_type == kEventReleaseDerelictShipLock) {
                release_wreck_locks(client->ship);
                return;
            }
            if (event.event_type == kEventSwitchAutoSkipper) {
                ships[client->ship].yards.front_manual = false;
                ships[client->ship].yards.rear_manual = false;
                send_autoskipper_state(*client, false);
                return;
            }
            if (event.event_type == kEventSyncReloadingDecksMask && event.context_length == 2) {
                BattleShip& ship = ships[client->ship];
                const std::uint16_t requested = static_cast<std::uint16_t>(event.context[0]) |
                    (static_cast<std::uint16_t>(event.context[1]) << 8);
                const float now = game_time_at(Clock::now());
                // A stood-down broadside's gunners go to the others: reloads
                // still running continue at the new crew share (see crew focus).
                const float gunners_before = std::max(crew_shares(ship).guns, 0.05f);
                set_reloading_decks_mask(ship, requested, now);
                rescale_running_reloads(ship, gunners_before, now);
                // SetReloadingDecksMask only sends this request: it deliberately
                // does not update WeaponManager.reloadingDecksMask locally. The
                // owner must receive the Event 8 echo to update the deck icons
                // and, crucially, make the next F5 flip the mask back again.
                // (Other clients ignore Event 8 for a non-owned ship.)
                send_to_ship_owner(client->ship, make_universal_ship_event(
                    ship.scene_id, kEventSyncReloadingDecksMask,
                    make_reloading_decks_mask_context(requested)));
                // SWITCH_CANNON_STATE_COMBINED then carries the authoritative
                // partial-reload clocks, making a stood-down broadside visibly
                // pause and resume at the right progress.
                send_to_ship_owner(client->ship, make_universal_ship_event(
                    ship.scene_id, kEventSwitchCannonStateCombined, make_weapons_context(ship, now)));
                return;
            }
            if (event.event_type == kEventFire) {
                handle_fire(*client, event);
                return;
            }
            if (event.event_type == kEventChangeBullet) {
                handle_change_bullet(*client, event);
                return;
            }
            if (event.event_type == kEventSwitchCrewMode && event.context_length == 1 &&
                event.context[0] < kCrewSkills) {
                // Each number-row focus is independent and applies on this
                // input packet, at most once per wait (crew_focus_wait): a
                // change inside the wait is refused and the captain's client
                // gets the focus as it stands, so its icons stay true.
                //
                // Guns reload at their crew share: every running reload
                // continues at the share the new focus gives (as if advanced
                // tick by tick), and the captain's HUD gets the new times.
                BattleShip& ship = ships[client->ship];
                const int skill = event.context[0];
                const float now = game_time_at(Clock::now());
                if (!naval::guard::crew_focus_change_allowed(ship.crew_focus_changed_at, now, ship_crew_focus_wait(ship))) {
                    send_reliable(*client, make_universal_ship_event(
                                               ship.scene_id, kEventSetCrewSkillState,
                                               make_crew_focus_context(ship.crew_focus)));
                    return;
                }
                ship.crew_focus_changed_at = now;
                const float gunners_before = std::max(crew_shares(ship).guns, 0.05f);
                ship.crew_focus ^= 1u << skill;
                sync_crew_skills(ship);
                LogLine() << "Crew focus: scene=" << ship.scene_id << " survival="
                          << ((ship.crew_focus & 4u) != 0 ? "on" : "off") << " mask=" << ship.crew_focus
                          << " leaks=" << ship.flooding.leaks.size() << " water=" << ship.flooding.water << "\n";
                send_reliable(*client, make_universal_ship_event(
                                           ship.scene_id, kEventSetCrewSkillState,
                                           make_crew_focus_context(ship.crew_focus)));
                if (rescale_running_reloads(ship, gunners_before, now)) {
                    send_to_ship_owner(client->ship, make_universal_ship_event(
                        ship.scene_id, kEventSwitchCannonStateCombined, make_weapons_context(ship, now)));
                }
                mark_datacore(client->ship);
                return;
            }
            if (event.event_type == kEventUseRepairKit && event.context_length == 1) {
                handle_repair(*client, event.context[0]);
                return;
            }
            if (event.event_type == kEventGetRepairCooldown) {
                send_reliable(*client, make_universal_ship_event(
                                           ships[client->ship].scene_id, kEventGetRepairCooldown,
                                           make_repair_context(ships[client->ship], 0,
                                                               game_time_at(Clock::now()))));
                return;
            }
            if (event.event_type == kEventGetCrewSkillState) {
                send_reliable(*client, make_universal_ship_event(
                                           ships[client->ship].scene_id, kEventSetCrewSkillState,
                                           make_crew_focus_context(ships[client->ship].crew_focus)));
                return;
            }
            if (event.event_type == kEventShipStartSurrender) {
                BattleShip& ship = ships[client->ship];
                if (ship.commanded) return;  // a bot's ship is not theirs to give up
                if (!ship.struck && !ship.flooding.sunk) ship.surrender_at = game_time_at(Clock::now()) + kSurrenderSeconds;
                return;
            }
            if (event.event_type == kEventShipCancelSurrender) {
                ships[client->ship].surrender_at = -1.0f;
                return;
            }
            if (event.event_type == kEventDepowerSails) {
                ships[client->ship].depower_sails = !ships[client->ship].depower_sails;
                return;
            }
            log_peer(packet->guid.g, "Battle ship event: type=" + std::to_string(event.event_type) +
                                         " scene=" + std::to_string(event.scene_id) +
                                         " context-bytes=" + std::to_string(event.context_length));
            ++counters.other;
            return;
        }
        ++counters.other;
    }


    // Water in and out of every hull; sync what the clients show of it.
    // Bot captains have no number keys: they turn the Survival focus on while
    // they burn or leak below the waterline, and back off after.
    auto bot_survival(int index, float game_time) {
        BattleShip& ship = ships[index];
        if (!ship.bot || ship.commanded || ship.flooding.sunk) return;
        bool leaking = false;
        for (const auto holes : ship.flooding.underwater_holes) leaking = leaking || holes > 0;
        const bool want = ship.fire.burning || leaking;
        if (want == ((ship.crew_focus & 4u) != 0)) return;
        // Bots wait between focus changes as captains do.
        if (!naval::guard::crew_focus_change_allowed(ship.crew_focus_changed_at, game_time, ship_crew_focus_wait(ship))) {
            return;
        }
        ship.crew_focus_changed_at = game_time;
        ship.crew_focus ^= 4u;
        sync_crew_skills(ship);
        mark_datacore(index);
    }


    // Fires (fire.h): growth against the crew, burning damage, the client's
    // spheres and criticals, and the magazine.
    auto send_fire_spheres(const BattleShip& ship) {
        std::vector<unsigned char> context;
        append_f32(context, naval::smoke_radius(ship.fire, ship.fire_params));
        append_f32(context, ship.fire.burning ? ship.fire.radius : 0.0f);
        send_spawned(make_universal_ship_event(ship.scene_id, kEventUpdateSpheresRadius, context));
    }

    // A fire spreading to, or blown onto, another hull (fire.h).
    auto spread_fire(int target_index, const std::array<float, 3>& centre, int board, int attacker,
                           const char* how, int from) {
        BattleShip& target = ships[target_index];
        if (target.flooding.sunk || target.fire.exploded) return;
        const bool started = !target.fire.burning;
        naval::ignite(target.fire, target.fire_params, centre, board, attacker);
        if (!started) return;
        std::vector<unsigned char> context;
        append_f32(context, centre[0]);
        append_f32(context, centre[1]);
        append_f32(context, centre[2]);
        send_spawned(make_universal_ship_event(target.scene_id, kEventInitFire, context));
        LogLine() << "Fire " << how << ": scene=" << ships[from].scene_id << " -> " << target.scene_id << "\n";
    }

    // Where hull B is nearest to a world point, in B's ship space.
    auto hull_contact(const BattleShip& target, Vec3 world) {
        const Vec3 local = ship_world_to_point(target.motion, world);
        return naval::nearest_hull_point({local.x, local.y, local.z}, target.model.hull_length,
                                         target.model.hull_width, target.model.hull_height,
                                         target.model.surface_hull_height);
    }

    // Magazine blast affects nearby ships, including allies. Every afloat
    // hull within 2.5 of the exploder's lengths loses
    // blast_scale x 1.6 x falloff x size of each module's
    // EXPLOSION_DAMAGE_ABSORB_MULTIPLIER share of its base HP: the board
    // facing the blast, the structure, the crew and every sail. It may catch
    // fire, and close in the facing board is holed.
    auto magazine_blast(int exploder_index, float game_time) {
        const BattleShip& exploder = ships[exploder_index];
        if (!(config.blast_scale > 0.0f)) return;
        const auto& powder = exploder.fire_params.powder_centre;
        const Vec3 blast = ship_point_to_world(exploder.motion, Vec3{powder[0], powder[1], powder[2]});
        const float reach = 2.5f * std::max(exploder.model.hull_length, 10.0f);
        const naval::ModuleSlot* exploder_structure = naval::find_module(exploder.loadout, "INTERNAL_STRUCTURE");
        const int attacker = exploder.fire.attacker >= 0 ? exploder.fire.attacker : exploder_index;
        for (std::size_t index = 0; index < ships.size(); ++index) {
            if (static_cast<int>(index) == exploder_index) continue;
            BattleShip& target = ships[index];
            if (target.flooding.sunk) continue;
            const naval::HullContact contact = hull_contact(target, blast);
            const float falloff = naval::blast_falloff(contact.distance, reach);
            if (!(falloff > 0.0f)) continue;
            const naval::ModuleSlot* structure = naval::find_module(target.loadout, "INTERNAL_STRUCTURE");
            const float size = exploder_structure != nullptr && structure != nullptr && structure->base_hp > 0.0f
                ? std::clamp(std::sqrt(exploder_structure->base_hp / structure->base_hp), 0.5f, 2.0f) : 1.0f;
            const float energy = config.blast_scale * 1.6f * falloff * size;
            const auto absorb = [&](const naval::ModuleSlot& module) {
                return naval::slot_attribute_or(target.loadout, target.modifiers, module.slot_id,
                                                "EXPLOSION_DAMAGE_ABSORB_MULTIPLIER", 0.5f);
            };
            const char* boards[] = {"ARMOR_FRONT", "ARMOR_BACK", "ARMOR_LEFT", "ARMOR_RIGHT"};
            float crew_lost = 0.0f;
            for (const char* slot : {boards[std::clamp(contact.board, 0, 3)], "INTERNAL_STRUCTURE", "CREW"}) {
                const naval::ModuleSlot* module = naval::find_module(target.loadout, slot);
                if (module == nullptr || module->current_hp <= 0.0f) continue;
                const float damage = std::min(module->current_hp, energy * absorb(*module) * module->base_hp);
                if (!(damage > 0.0f)) continue;
                naval::damage_module(target.loadout, slot, damage);
                if (std::string(slot) == "CREW") crew_lost = damage;
            }
            if (const naval::ModuleSlot* sail = naval::find_module(target.loadout, "SAIL")) {
                const float share = std::min(1.0f, energy * absorb(*sail));
                for (std::size_t s = 0; s < target.sail_hp.size(); ++s) {
                    if (target.sail_hp[s] <= 0.0f) continue;
                    target.sail_hp[s] = std::max(0.0f, target.sail_hp[s] - share * target.sail_base_hp[s]);
                    target.sail_dirty[s] = true;
                }
                sync_sail_module(target);
            }
            if (crew_lost > 0.0f) send_crew_statistic(attacker, crew_lost, game_time);
            // SHIP_SINKING goes out with the step's other hole changes (send_hole_counts).
            if (falloff >= 0.25f) {
                naval::open_hole(target.flooding, target.flood_params, contact.board, -1.0f, 0.0f, fire_random);
            }
            target.last_attacker = attacker;
            note_engagement(attacker, static_cast<int>(index), game_time);
            mark_datacore(static_cast<int>(index));
            LogLine() << "Blast: scene=" << exploder.scene_id << " -> " << target.scene_id << " d="
                      << contact.distance << " f=" << falloff << " size=" << size << "\n";
            if (std::uniform_real_distribution<float>(0.0f, 1.0f)(fire_random) < falloff) {
                spread_fire(static_cast<int>(index), contact.point, contact.board, attacker, "from blast",
                            exploder_index);
            }
        }
    }

    bool fire_test_done = false;

    auto step_fires_all(float step_seconds, float game_time) {
        if (config.fire_test_ignite_at >= 0.0f && !fire_test_done && game_time >= config.fire_test_ignite_at) {
            fire_test_done = true;
            for (std::size_t index = 0; index < ships.size(); ++index) {
                if (ships[index].bot) continue;
                const float stern = -0.5f * std::max(ships[index].model.hull_length, 1.0f);
                spread_fire(static_cast<int>(index), {0.0f, 1.0f, stern}, naval::kBoardBack, -1, "test",
                            static_cast<int>(index));
                break;
            }
        }
        for (std::size_t index = 0; index < ships.size(); ++index) {
            BattleShip& ship = ships[index];
            bot_survival(static_cast<int>(index), game_time);
            if (!ship.fire.burning && ship.fire_sent == 0) continue;
            if (ship.flooding.sunk && ship.fire.burning) {
                ship.fire.burning = false;   // a sinking hull's fire goes out with it
                ship.fire.radius = 0.0f;
                send_fire_spheres(ship);
            }
            naval::FireStep step;
            if (ship.fire.burning) {
                const naval::ModuleSlot* crew = naval::find_module(ship.loadout, "CREW");
                const float crew_ratio = crew != nullptr && crew->base_hp > 0.0f
                    ? std::clamp(crew->current_hp / crew->base_hp, 0.0f, 1.0f) : 0.0f;
                const float crew_fire = crew != nullptr
                    ? naval::slot_attribute_or(ship.loadout, ship.modifiers, crew->slot_id, "CREW_FIRE", 0.0f) : 0.0f;
                // FIRE_DECREASE_RATE comes from the Survival focus, like
                // HOLE_DECREASE_RATE, and its curve sits a hair below zero without it.
                const float survival = std::max(
                    0.0f, naval::ship_attribute_or(ship.loadout, ship.modifiers, "FIRE_DECREASE_RATE", 0.0f));
                step = naval::step_fire(ship.fire, ship.fire_params, (crew_fire + survival) * crew_ratio,
                                        step_seconds, config.fire_explosion_scale, fire_random);
            }
            if (ship.fire.burning) {
                note_engagement(ship.fire.attacker, static_cast<int>(index), game_time);
                const float share = ship.fire_params.spread_distance > 0.0f
                    ? std::clamp(ship.fire.radius / ship.fire_params.spread_distance, 0.0f, 1.0f) : 0.0f;
                const char* boards[] = {"ARMOR_FRONT", "ARMOR_BACK", "ARMOR_LEFT", "ARMOR_RIGHT"};
                const auto burn = [&](const char* slot, float fraction_per_second, float hp_per_second) {
                    const naval::ModuleSlot* module = naval::find_module(ship.loadout, slot);
                    if (module == nullptr || module->current_hp <= 0.0f) return;
                    const float damage = (fraction_per_second * module->base_hp + hp_per_second) * share * step_seconds;
                    if (damage > 0.0f) naval::damage_module(ship.loadout, slot, damage);
                };
                burn(boards[std::clamp(ship.fire.board, 0, 3)], ship.fire_params.armor_damage_per_second, 0.0f);
                burn("INTERNAL_STRUCTURE", ship.fire_params.structure_damage_per_second, 0.0f);
                // Rigging inside the fire burns on its own: a mast section
                // loses three times the structure rate of its own HP (ours:
                // at 1x a hull always burnt out before its mast fell, ~50 s
                // now) and falls at 0, and
                // the sails inside, or above a burning section of their mast
                // (within 3 m fore and aft of it), lose the sail rate.
                ship.fire.sync_in -= step_seconds;
                const bool tick = ship.fire.sync_in <= 0.0f;
                if (tick) ship.fire.sync_in = 1.0f;
                const float squared = ship.fire.radius * ship.fire.radius;
                const auto inside = [&](const std::array<float, 3>& point) {
                    const float dx = point[0] - ship.fire.centre[0], dy = point[1] - ship.fire.centre[1],
                                dz = point[2] - ship.fire.centre[2];
                    return dx * dx + dy * dy + dz * dz <= squared;
                };
                std::vector<float> burning_masts_z;
                const naval::ModuleSlot* mast_module = naval::find_module(ship.loadout, "MAST");
                for (std::size_t section = 0; section < ship.model.sections.size(); ++section) {
                    if (ship.section_down[section] || !inside(ship.model.sections[section].centre)) continue;
                    const auto& ref = ship.model.sections[section];
                    burning_masts_z.push_back(ref.centre[2]);
                    const float base = mast_module != nullptr
                        ? naval::slot_attribute_or(ship.loadout, ship.modifiers, mast_module->slot_id, ref.hp_attribute, 0.0f)
                        : 0.0f;
                    ship.section_hp[section] = std::max(
                        0.0f, ship.section_hp[section] - 3.0f * ship.fire_params.structure_damage_per_second * base * step_seconds);
                    if (ship.section_hp[section] <= 0.0f) {
                        LogLine() << "Fire: scene=" << ship.scene_id << " burnt through " << ref.collider << "\n";
                        break_section(static_cast<int>(index), static_cast<int>(section));
                    } else if (tick) {
                        send_section_hp(ship, static_cast<int>(section));
                    }
                }
                bool sails_burnt = false;
                for (std::size_t sail = 0; sail < ship.model.sails.size() && sail < ship.sail_hp.size(); ++sail) {
                    if (ship.sail_hp[sail] <= 0.0f) continue;
                    const auto& centre = ship.model.sails[sail].centre;
                    bool burning = inside(centre);
                    for (const float z : burning_masts_z) burning = burning || std::fabs(centre[2] - z) <= 3.0f;
                    if (!burning) continue;
                    ship.sail_hp[sail] = std::max(0.0f, ship.sail_hp[sail] -
                                                            ship.fire_params.sail_damage_per_second * step_seconds);
                    ship.sail_dirty[sail] = true;
                    sails_burnt = true;
                }
                if (sails_burnt) sync_sail_module(ship);
                if (ship.fire.attacker >= 0) ship.last_attacker = ship.fire.attacker;
                mark_datacore(static_cast<int>(index));
                if (tick) {
                    send_fire_spheres(ship);
                    // A fire reaching another hull can set it alight.
                    const Vec3 fire_world = ship_point_to_world(
                        ship.motion, Vec3{ship.fire.centre[0], ship.fire.centre[1], ship.fire.centre[2]});
                    for (std::size_t other = 0; other < ships.size() && config.fire_spread_scale > 0.0f; ++other) {
                        if (other == index || ships[other].flooding.sunk || ships[other].fire.burning) continue;
                        const naval::HullContact contact = hull_contact(ships[other], fire_world);
                        const float chance = config.fire_spread_scale *
                                             naval::fire_spread_chance(contact.distance, ship.fire.radius);
                        if (chance > 0.0f && std::uniform_real_distribution<float>(0.0f, 1.0f)(fire_random) < chance) {
                            spread_fire(static_cast<int>(other), contact.point, contact.board,
                                        ship.fire.attacker >= 0 ? ship.fire.attacker : static_cast<int>(index),
                                        "spread", static_cast<int>(index));
                        }
                    }
                }
            } else if (step.went_out) {
                send_fire_spheres(ship);
                LogLine() << "Fire out: scene=" << ship.scene_id << " after " << ship.fire.age << " s\n";
            }
            if (step.explode) {
                std::vector<unsigned char> context{1};
                append_f32(context, ship.fire_params.powder_centre[0]);
                append_f32(context, ship.fire_params.powder_centre[1]);
                append_f32(context, ship.fire_params.powder_centre[2]);
                send_spawned(make_universal_ship_event(ship.scene_id, kEventFireExplosion, context));
                send_fire_spheres(ship);
                // The structure goes: the next flooding step sinks the hull.
                if (const naval::ModuleSlot* structure = naval::find_module(ship.loadout, "INTERNAL_STRUCTURE")) {
                    naval::damage_module(ship.loadout, "INTERNAL_STRUCTURE", structure->current_hp + 1.0f);
                }
                if (ship.fire.attacker >= 0) ship.last_attacker = ship.fire.attacker;
                mark_datacore(static_cast<int>(index));
                LogLine() << "Explosion: scene=" << ship.scene_id << " " << ship.player_name << " magazine after "
                          << ship.fire.age << " s of fire\n";
                magazine_blast(static_cast<int>(index), game_time);
            }
            const unsigned char critical = naval::fire_critical(ship.fire, ship.fire_params);
            if (critical != ship.fire_sent) {
                ship.fire_sent = critical;
                update_reload_freeze(ship, game_time);
                send_criticals(static_cast<int>(index), game_time);
            }
        }
    }

    auto step_flooding_all(float step_seconds, float game_time) {
        for (std::size_t index = 0; index < ships.size(); ++index) {
            BattleShip& ship = ships[index];
            // HOLE_DECREASE_RATE's effect curve leaves a hair below zero
            // without the Survival skill; that must not grow leaks.
            const float patching = std::max(
                0.0f, naval::ship_attribute_or(ship.loadout, ship.modifiers, "HOLE_DECREASE_RATE", 0.0f));
            const float ram_patching = std::max(
                0.0f, naval::ship_attribute_or(ship.loadout, ship.modifiers, "RAM_DECREASE_RATE", 0.0f));
            // A ship with less way on is easier to patch.
            float repair = 1.0f;
            if (!ship.flooding.leaks.empty()) {
                const naval::ShipStats& motion =
                    leak_repair_motion(ship, index, step_motion_stats, step_motion_fresh, leak_motion);
                repair = naval::leak_repair_factor(ship.motion.speed_mps, motion.max_speed_mps,
                                                   config.leak_repair_scale, config.leak_repair_stopped);
            }
            const std::size_t leaks_before = ship.flooding.leaks.size();
            const bool sank = naval::step_flooding(ship.flooding, ship.flood_params, ship.loadout,
                                                   step_seconds, patching * repair, nullptr,
                                                   ram_patching * repair,
                                                   crew_shares(ship).pumps);
            if (ship.flooding.leaks.size() < leaks_before) {
                LogLine() << "Leak closed: scene=" << ship.scene_id << " left=" << ship.flooding.leaks.size()
                          << " water=" << ship.flooding.water << " speed=" << ship.motion.speed_mps << "\n";
            }
            // A dry shot hole the sea has reached (the hull settled, heeled
            // or rolled it under) lets the water in.
            for (std::size_t hole = 0; !ship.flooding.sunk && hole < ship.flooding.dry_holes.size();) {
                const naval::DryHole& dry = ship.flooding.dry_holes[hole];
                const Vec3 world = ship_point_to_world(ship.motion, Vec3{dry.x, dry.y, dry.z});
                if (world.y >= hull_sea_height(ship, world.x, world.z)) {
                    ++hole;
                    continue;
                }
                const int board = dry.board;
                const bool leaked = naval::flood_dry_hole(ship.flooding, ship.flood_params, hole, fire_random);
                LogLine() << "Hole under: scene=" << ship.scene_id << " board=" << board
                          << (leaked ? ", leak" : ", no leak") << "\n";
            }
            if (sank) {
                if (config.promod && !battle_over && !ship.struck && !waiting(game_time)) {
                    const float bonus = promod_clock.sink(static_cast<int>(index), game_time - config.wait_seconds);
                    if (bonus > 0.0f) {
                        const int seconds = static_cast<int>(std::round(bonus));
                        const std::string notice = "Ship sunk: +" + std::to_string(seconds / 60) + ":" +
                            (seconds % 60 < 10 ? "0" : "") + std::to_string(seconds % 60);
                        for (auto& client : clients) {
                            if (client.connected && client.spawned) send_system_chat(client, notice);
                        }
                        send_spawned(info_time(game_time));
                        LogLine() << "Promod timer: slot=" << index << " elapsed="
                                  << game_time - config.wait_seconds << " extension=" << bonus
                                  << " remaining=" << battle_seconds_left(game_time) << "\n";
                    }
                }
                // DEATH goes out in SHIP_ADDITIONAL_UPDATE's status nibble.
                send_spawned(make_universal_ship_event(ship.scene_id, kEventShipDown, {}));
                scheduled_bullets.erase(
                    std::remove_if(scheduled_bullets.begin(), scheduled_bullets.end(),
                                   [&](const ScheduledBullet& bullet) {
                                       return bullet.shooter == static_cast<int>(index);
                                   }),
                    scheduled_bullets.end());
                LogLine(kLogNow) << "Ship sunk: scene=" << ship.scene_id << " " << ship.player_name
                                 << " (" << ship.loadout.preset_name << ")\n";
                ship_lost(static_cast<int>(index));
            }
            const std::uint32_t mask = flooded_decks_in_world(ship, water);
            if (mask != 0 && !ship.flooding.sunk) {
                // A broadside under water lets the sea in (GLOBAL_LEAK_CHANCE_BY_HEEL).
                bool left = false, right = false;
                for (std::size_t deck = 0; deck < ship.model.decks.size() && deck < 32; ++deck) {
                    if ((mask & (1u << deck)) == 0) continue;
                    left = left || ship.model.decks[deck].side == 2;
                    right = right || ship.model.decks[deck].side == 1;
                }
                for (const int board : {left ? naval::kBoardLeft : -1, right ? naval::kBoardRight : -1}) {
                    if (board >= 0 && naval::roll_heel_leak(ship.flooding, ship.flood_params, board,
                                                            ship.motion.roll_deg, step_seconds,
                                                            config.heel_leak_scale, fire_random)) {
                        LogLine() << "Heel leak: scene=" << ship.scene_id << " board=" << board
                                  << " roll=" << ship.motion.roll_deg << "\n";
                    }
                }
            }
            if (mask != ship.flooded_mask) {
                ship.flooded_mask = mask;
                std::vector<unsigned char> context;
                append_u32(context, mask);
                send_spawned(make_universal_ship_event(ship.scene_id, kEventSyncDecksFlooding, context));
            }
            const std::uint8_t info = naval::flooding_info(ship.flooding);
            if (info != ship.flooding_info) {
                ship.flooding_info = info;
                send_to_ship_owner(static_cast<int>(index),
                                   make_universal_ship_event(ship.scene_id, kEventSendFloodingInfo,
                                                             std::vector<unsigned char>{info}));
            }
        }
    }


    // A new contact closing fast enough holes the board that was struck on
    // each hull (naval::open_ram_hole), and the hull takes the global
    // ramming damage (hypothesis: relative to the struck board's base HP,
    // GLOBAL_SHIP_RAM_HOLE_RELATIVEDAMAGE_INCREASE_PERKNOT per knot over the
    // minimum, x the board's RAM_DAMAGE_MULTIPLIER, x the other hull's mass
    // ratio by GLOBAL_SHIP_RAM_DAMAGE_BYMASS_*_COEF, x
    // GLOBAL_SHIP_RAM_DAMAGE_BY_ANGLE_MULTIPLIER_CURVE, which the shipped data
    // keeps at zero).
    std::set<std::pair<std::size_t, std::size_t>> touching_pairs;

        float bowsprit_break_knots{};

    auto handle_rams(const std::vector<ContactEvent>& contacts) {
        std::set<std::pair<std::size_t, std::size_t>> now_touching;
        for (const auto& contact : contacts) {
            const auto key = std::make_pair(contact.first, contact.second);
            now_touching.insert(key);
            if (touching_pairs.count(key) != 0 || contact.closing_mps <= 0.0f) continue;
            // Allied hulls still collide, but cannot hole or damage each other
            // in Promod. Ordinary open-world ram rules retain their behavior.
            if (config.promod && ships[contact.first].team == ships[contact.second].team) continue;
            // A bot cannot ram a captain whose connection is inside its
            // reconnect grace period.  Keep the collision bookkeeping so a
            // reconnect into the same contact does not manufacture a ram.
            if ((ships[contact.first].bot && npc_protected(contact.second)) ||
                (ships[contact.second].bot && npc_protected(contact.first))) {
                continue;
            }
            const float knots = contact.closing_mps * kKnotsPerMetrePerSecond;
            if (knots < bowsprit_break_knots) continue;
            for (int side = 0; side < 2; ++side) {
                const auto struck_index = side == 0 ? contact.second : contact.first;
                BattleShip& struck = ships[struck_index];
                // The board facing the other hull, in the struck ship's frame.
                const Vec3 towards = side == 0 ? contact.normal * -1.0f : contact.normal;
                const Vec3 local = rotate_y(towards, -struck.motion.heading_deg);
                if (std::fabs(local.x) > std::fabs(local.z) || local.z <= 0.0f) continue;   // not bow-on
                for (std::size_t section = 0; section < struck.model.sections.size(); ++section) {
                    if (struck.model.sections[section].mast != 0 || struck.section_down[section]) continue;
                    struck.section_hp[section] = 0.0f;
                    send_section_hp(struck, static_cast<int>(section));
                    LogLine() << "Ram: scene=" << struck.scene_id << " bowsprit broken at " << knots << " kn\n";
                    break_section(static_cast<int>(struck_index), static_cast<int>(section));
                    if (struck_index < step_motion_fresh.size()) step_motion_fresh[struck_index] = false;
                    break;
                }
            }
        }
        touching_pairs = std::move(now_touching);
    }


    // Bot captains decide 1.3 to 4 times a second, by skill: who to fight;
    // where to sail (chase the hull, then a station inside gun range, clear
    // of mates); when to fire (the enemy in the arc and in range, the aim
    // the server's own (resolve_bot_aim), turning to shoot only when the
    // enemy is pulling away) and which ammunition. Repair kits are
    // player-only.
    auto step_bots(float game_time) {
        assign_bot_stations(ships);
        for (std::size_t index = 0; index < ships.size(); ++index) {
            BattleShip& bot = ships[index];
            Client* controller = client_of_ship(static_cast<int>(index));
            // Only bot rows: a captain's ship whose captain left keeps its helm.
            const bool ai = bot.bot && (controller == nullptr || !controller->connected);
            if (!ai || !bot.autonomous || bot.flooding.sunk || bot.struck || game_time < bot.bot_next_think) continue;
            if (!bot.bot_habits) {
                // Its habits for this battle (see BattleShip::bot_habits),
                // and its own skill: the roster's, give or take its spread.
                std::uniform_real_distribution<float> near(0.85f, 1.15f), wait(0.7f, 1.3f),
                    give(-bot_tuning.spread, bot_tuning.spread);
                bot.bot_range_factor = near(bot_random);
                bot.bot_yaw_cooldown_factor = wait(bot_random);
                bot.bot_skill = std::clamp(bot_tuning.skill + (bot_tuning.spread > 0.0f ? give(bot_random) : 0.0f),
                                           0.0f, 1.0f);
                bot.bot_habits = true;
            }
            const float skill = bot.bot_skill;
            bot.bot_next_think = game_time + bot_think_interval(skill);
            const bool runs = bot_runs(bot_tuning, bot);
            const int target =
                choose_bot_target(ships, index, skill, [&](std::size_t ship) { return npc_protected(ship); },
                                  promod_human, bot_tuning.max_on_player);
            bot.bot_target = target;
            if (target < 0) {
                // Do not sail or fire at a captain who is temporarily away.
                // This also lets a solo PvE battle remain genuinely quiet
                // until that captain reconnects or the grace period expires.
                bot.control = naval::ShipControl{};
                bot.bot_mode = kBotModeClose;
                end_break_away(bot);
                bot.bot_bracing = bot.bot_escaping = false;
                bot.yards.front_manual = bot.yards.rear_manual = false;
                continue;
            }
            const BattleShip& enemy = ships[target];
            const float nearest = std::hypot(enemy.motion.x - bot.motion.x, enemy.motion.z - bot.motion.z);
            const float range = config.bot_range > 0.0f
                ? config.bot_range : std::clamp(bot_fighting_range(bot) * bot.bot_range_factor, 150.0f, 450.0f);
            bot.bot_range = range;
            const float relative = bearing_off_bow(bot, enemy.motion.x, enemy.motion.z);
            const float to_enemy = bearing_to(bot.motion.x, bot.motion.z, enemy.motion.x, enemy.motion.z);

            // Whether the range is falling. A firing turn is refused while it
            // is: the reload is not a reason to leave a chase that is working.
            const float closing = bot_closing_speed(bot, enemy);
            const bool beyond = nearest > range;

            // Repairs, where the host allows them: the same kits, cooldowns
            // and rules as a player's (repair_ship refuses whatever a player
            // could not do).
            if (bot_tuning.repairs) {
                const bool leaking = !bot.flooding.leaks.empty();
                if (hull_health(bot) < 0.5f || naval::module_ratio(bot.loadout, "INTERNAL_STRUCTURE") < 0.5f || leaking) {
                    repair_ship(static_cast<int>(index), static_cast<unsigned char>(naval::slot_id("ARMOR_FRONT")));
                }
                if (naval::module_ratio(bot.loadout, "SAIL") < 0.5f) {
                    repair_ship(static_cast<int>(index), static_cast<unsigned char>(naval::slot_id("SAIL")));
                }
                const naval::ModuleSlot* crew_now = naval::find_module(bot.loadout, "CREW");
                if (crew_now != nullptr && crew_now->current_hp < 0.6f * bot.initial_crew) {
                    repair_ship(static_cast<int>(index), static_cast<unsigned char>(naval::slot_id("CREW")));
                }
                if (naval::module_ratio(bot.loadout, "RUDDER") < 0.3f || naval::module_ratio(bot.loadout, "WATER_PUMP") < 0.3f) {
                    repair_ship(static_cast<int>(index), static_cast<unsigned char>(naval::slot_id("RUDDER")));
                }
            }

            // Badly hurt: fall back behind a sounder mate (bot_fall_back).
            float retreat_heading = 0.0f;
            bot.bot_falling_back = !runs && bot_fall_back(ships, index, enemy, retreat_heading);

            // Sailing: bot_course, or a firing turn only while the enemy is
            // pulling away; then the heading that makes the most way towards it on this
            // wind, clear of other hulls, mates and land. With no way on it
            // braces its yards for the turn (steer_by_yards).
            const unsigned char broadside = bot_broadside_side(bot, relative, game_time, skill);
            effective_motion(bot, bot_stats);
            const float turning_speed = std::max(bot_stats.turning_speed_deg, 0.5f);
            const float yaw_seconds = kBotYawExtraSeconds + 90.0f / turning_speed;
            if (bot.bot_mode == kBotModeYaw) {
                const bool stalled = game_time > bot.bot_mode_until - yaw_seconds + 5.0f &&
                    bot.motion.speed_mps < kBotYawStallSpeed;
                if (game_time >= bot.bot_mode_until || stalled || !beyond || bot.grounded ||
                    !bot_pursuing(bot, enemy) ||
                    side_readiness(bot, bot.bot_yaw_side, game_time).first == 0) {
                    finish_bot_firing_turn(bot, game_time);
                }
            }
            if (!runs && !bot.bot_falling_back && skill >= kBotSpreadSkill && beyond &&
                bot_may_turn_to_fire(bot, enemy, game_time) &&
                !bot_commits_to_chase(bot, enemy)) {
                unsigned char yaw_side = 0;
                float least_turn = kBotYawMaxTurn;
                for (unsigned char side = 1; side <= 2; ++side) {
                    const auto ready = side_readiness(bot, side, game_time);
                    if (ready.second == 0 || ready.first < ready.second) continue;
                    const auto [firing, share] = bot_firing_heading(bot, side, to_enemy, wind_heading);
                    const float turn = std::fabs(wrap180(firing - bot.motion.heading_deg));
                    if (share < kBotYawMinPower || turn > least_turn) continue;
                    naval::ShipMotion turned = bot.motion;
                    turned.heading_deg = firing;
                    turned.final_turn_speed_deg = turned.mast_turn_speed_deg = 0.0f;
                    if (!plan_bot_shot(bot, turned, side, enemy).fires) continue;
                    least_turn = turn;
                    yaw_side = side;
                }
                if (yaw_side != 0) {
                    bot.bot_mode = kBotModeYaw;
                    bot.bot_yaw_side = yaw_side;
                    bot.bot_mode_until = game_time + yaw_seconds;
                }
            }
            if (bot.bot_falling_back && bot.bot_mode == kBotModeYaw) finish_bot_firing_turn(bot, game_time);
            const float wanted = bot.bot_falling_back ? retreat_heading
                : bot.bot_mode == kBotModeYaw
                ? bot_firing_heading(bot, bot.bot_yaw_side, to_enemy, wind_heading).first
                : bot_course(bot, enemy, range, broadside, bot_tuning);
            const bool shore = land_near(terrain, bot, 2.0f * bot_look_ahead(bot) + bot.model.hull_length);
            heading_trig(ships, bot_heading_trig);
            bot_traffic(ships, index, bot_stats, bot_traffic_near);
            const float heading = best_heading(bot, wrap180(wanted), wind_heading, [&](float candidate) {
                return bot_collision_cost(bot_traffic_near, bot, candidate) +
                       bot_spacing_cost(ships, index, candidate, &bot_heading_trig) +
                       (shore ? bot_land_cost(terrain, bot, candidate, turning_speed) : 0.0f);
            });
            if (bot.grounded && !bot.bot_escaping) {
                bot.bot_escaping = true;
                bot.bot_escape_heading = bot_escape_heading(terrain, bot, wind_heading);
                bot.bot_escape_until = game_time + kBotEscapeSeconds;
            } else if (bot.bot_escaping && ((!bot.grounded && std::fabs(bot.motion.speed_mps) > kBotWaySpeed) ||
                                            game_time >= bot.bot_escape_until)) {
                bot.bot_escaping = false;
            }
            // Against another hull: work free of it first (plan_bot_break_away).
            const bool foul = bot.touching_for >= kBotTouchSeconds ||
                (bot.touching_for > 0.0f && std::fabs(bot.motion.speed_mps) < kBotNoWaySpeed);
            if (bot.bot_breaking_away &&
                (bot.touching_for <= 0.0f && least_water(ships, index) >= kBotBrokenAway)) {
                end_break_away(bot);
            }
            if ((foul && !bot.bot_breaking_away) || (bot.bot_breaking_away && game_time >= bot.bot_break_until)) {
                const BreakAway held{bot.bot_break_drive, bot.bot_break_turn, 0.0f};
                const bool failed = bot.bot_breaking_away && foul && game_time > bot.bot_break_clear_by + kBotBreakLate;
                const BreakAway way = plan_bot_break_away(ships, index, heading, wind_heading, bot_stats, sailing_tuning,
                                                          config.nostalgia_sailing, terrain,
                                                          bot.bot_breaking_away ? &held : nullptr, failed);
                if (!bot.bot_breaking_away) bot.bot_break_since = game_time;
                if (!bot.bot_breaking_away || way.drive != held.drive || way.turn != held.turn) {
                    bot.bot_break_clear_by = game_time + (way.clear_in < kBotBreakLook ? way.clear_in : 2.0f * kBotBreakAgain);
                }
                bot.bot_breaking_away = true;
                bot.bot_break_drive = static_cast<std::int8_t>(way.drive);
                bot.bot_break_turn = static_cast<std::int8_t>(way.turn);
                bot.bot_break_until = game_time + kBotBreakAgain;
                bot.bot_bracing = bot.bot_escaping = false;
                if (config.bot_trace) {
                    LogLine() << "Bot foul: scene=" << bot.scene_id << (way.drive > 0 ? " draws ahead" : way.drive < 0 ? " goes astern" : " swings")
                              << " turn=" << way.turn << " clear in " << way.clear_in << " s, foul for "
                              << game_time - bot.bot_break_since << " s\n";
                }
            }
            const float steer = bot.bot_escaping ? bot.bot_escape_heading : heading;
            float rudder = std::clamp(wrap180(steer - bot.motion.heading_deg) / 25.0f, -1.0f, 1.0f);
            if (bot.grounded && std::fabs(wrap180(steer - bot.motion.heading_deg)) > 2.0f) {
                rudder = rudder >= 0.0f ? 1.0f : -1.0f;   // the pivot follows the helm's input
            }
            const bool bracing = config.nostalgia_sailing && !bot.bot_breaking_away &&
                steer_by_yards(bot, steer, wind_heading, rudder, bot.grounded);
            bot.control.sail = bot.bot_falling_back ? naval::SailState::Full : bot_sail_state(bot, enemy, range, runs);
            // Sail trim: heeling hard in the fight, take in a step of sail.
            // (bot_stats is still this bot's: nothing since changed its
            // modules or modifiers.)
            if (config.nostalgia_sailing && !runs && !bot.bot_falling_back && !beyond &&
                bot.control.sail == naval::SailState::Battle &&
                std::fabs(bot.sailing_heel_deg) > kBotHeelTrim * bot_stats.max_roll_angle) {
                bot.control.sail = naval::SailState::Half;
            }

            // Short of crew with the enemy on one beam: stand the far
            // broadside down so its gunners man the engaged one; bring it
            // back at once when it is needed.
            if (skill >= kBotSpreadSkill) {
                bool far_side_threat = false;
                for (std::size_t other = 0; other < ships.size(); ++other) {
                    const BattleShip& ship = ships[other];
                    if (&ship == &enemy || ship.team == bot.team || ship.flooding.sunk || ship.struck) continue;
                    if (std::hypot(ship.motion.x - bot.motion.x, ship.motion.z - bot.motion.z) > kBotThreatRange) continue;
                    const float off = bearing_off_bow(bot, ship.motion.x, ship.motion.z);
                    far_side_threat = far_side_threat || (off >= 0.0f) != (relative >= 0.0f);
                }
                const std::uint16_t wanted_mask =
                    bot_reloading_mask(bot, crew_shares(bot).guns, relative, far_side_threat);
                const bool restoring = (wanted_mask & ~bot.reloading_decks_mask) != 0;
                if (wanted_mask != bot.reloading_decks_mask && (restoring || game_time >= bot.bot_next_deck_change)) {
                    const float gunners_before = std::max(crew_shares(bot).guns, 0.05f);
                    set_reloading_decks_mask(bot, wanted_mask, game_time);
                    rescale_running_reloads(bot, gunners_before, game_time);
                    bot.bot_next_deck_change = game_time + kBotDeckChangeSeconds;
                }
            }

            // Ammunition for the side facing the enemy: grape at a broken
            // side close in, chain at a fleeing ship's rigging (a running
            // merchant's at any pursuer's), else ball. Under kBotSpreadSkill
            // a bot keeps ball.
            const unsigned char side = relative >= 0.0f ? 1 : 2;
            const char* enemy_board = [&] {
                const float seen = bearing_off_bow(enemy, bot.motion.x, bot.motion.z);
                if (std::fabs(seen) < 45.0f) return "ARMOR_FRONT";
                if (std::fabs(seen) > 135.0f) return "ARMOR_BACK";
                return seen > 0.0f ? "ARMOR_RIGHT" : "ARMOR_LEFT";
            }();
            const bool pursued = runs || enemy.motion.speed_mps > bot.motion.speed_mps + 2.0f;
            int ammo = 0;  // Ball
            if (skill < kBotSpreadSkill) {
                ammo = 0;
            } else if (nearest < 150.0f && naval::module_ratio(enemy.loadout, enemy_board) < 0.3f) {
                ammo = 3;  // Canister
            } else if (nearest > 200.0f && nearest < 600.0f && pursued &&
                       naval::module_ratio(enemy.loadout, "SAIL") > 0.6f) {
                ammo = 1;  // Chain
            }
            // Keep chain loaded while the chase lasts, rather than flipping
            // (every switch forces a reload).
            bool chasing = false;
            for (std::size_t deck = 0; deck < bot.model.decks.size(); ++deck) {
                if (bot.model.decks[deck].side == side && bot.deck_ammo[deck] != nullptr &&
                    bot.deck_ammo[deck]->damage_type == naval::kDamageChain) {
                    chasing = true;
                }
            }
            if (ammo == 0 && chasing && skill >= kBotSpreadSkill && nearest > 150.0f &&
                (runs || enemy.motion.speed_mps > bot.motion.speed_mps) &&
                naval::module_ratio(enemy.loadout, "SAIL") > 0.3f) {
                ammo = 1;
            }
            // Heavier shot where it pays (bot_heavy_shot), from kBotRakeSkill.
            if (ammo == 0 && !runs && skill >= kBotRakeSkill) {
                ammo = bot_heavy_shot(tables, bot, side, enemy, enemy_board, nearest);
            }
            if (game_time >= bot.bot_next_ammo_change) {
                for (std::size_t deck = 0; deck < bot.model.decks.size(); ++deck) {
                    if (bot.model.decks[deck].side == side && bot.deck_ammo[deck] != nullptr &&
                        bot.deck_ammo[deck]->index != ammo) {
                        change_ammo(static_cast<int>(index), ammo, side);
                        bot.bot_next_ammo_change = game_time + 60.0f;
                        break;
                    }
                }
            }

            // Fire the side facing the enemy, and a bow or stern chaser, once
            // the shot is a fair chance. A warship does not save its broadside
            // for a perfect shot while it closes: half of one goes at any
            // range. The aim point turns with the hull while
            // a broadside rolls, so the bot steadies its helm first (the hull
            // stops turning and the rudder is amidships) and holds it until
            // the roll is over (unless land or a hull is ahead).
            const bool may_hold = bot_heading_clear(terrain, bot, bot.motion.heading_deg) &&
                bot_collision_cost(bot_traffic_near, bot, bot.motion.heading_deg, kBotPassingHold) < 0.3f;
            bool hold_helm = game_time < bot.bot_steady_until;
            const auto fire_from = [&](unsigned char fire, bool battery) {
                const auto readiness = side_readiness(bot, fire, game_time);
                if (readiness.second == 0 || readiness.first == 0) return;
                // The target first. In Promod the target is often the enemy
                // near a player, so a side that bears on another enemy close
                // by fires at it rather than holding its broadside.
                const BattleShip* aim = &enemy;
                BotShot planned = plan_bot_shot(bot, bot.motion, fire, enemy);
                if (config.promod && (!planned.valid || !planned.fires)) {
                    float nearest_other = std::numeric_limits<float>::max();
                    for (std::size_t other = 0; other < ships.size(); ++other) {
                        const BattleShip& ship = ships[other];
                        if (&ship == &enemy || ship.team == bot.team || ship.flooding.sunk || ship.struck ||
                            npc_protected(other)) continue;
                        const float d = std::hypot(ship.motion.x - bot.motion.x, ship.motion.z - bot.motion.z);
                        if (d >= nearest_other) continue;
                        const BotShot other_shot = plan_bot_shot(bot, bot.motion, fire, ship);
                        if (other_shot.valid && other_shot.fires) {
                            aim = &ship;
                            planned = other_shot;
                            nearest_other = d;
                        }
                    }
                }
                // A full side, or half of a broadside at any range (2026-12-22,
                // user: bots fired too rarely; beyond the fighting range they
                // used to wait for every gun).
                const bool loaded = readiness.first == readiness.second ||
                    (battery && readiness.first * 2 >= readiness.second);
                if (!loaded) return;
                if (!planned.valid || !planned.fires) return;
                // The turn the rudder is about to give counts as well as the
                // present one: a helm put over has not turned the hull yet.
                const float turn = std::max(std::fabs(yaw_rate_deg(bot.motion)),
                                            std::fabs(bot.motion.rudder_position) * turning_speed);
                const float swing = turn * 3.14159265f / 180.0f * planned.roll * planned.range;
                // Hold fire only when the turn would sweep the shot off by
                // more than the target's whole presented width (was half).
                if (swing > planned.width && may_hold) {
                    hold_helm = true;
                    return;
                }
                // The bot's intent goes the bot's own way: the server resolves
                // it from the enemy's future on its captain's commands and an
                // error from its own random stream (resolve_bot_aim). The FIRE
                // then passes the same aim checks as a player's (enforce_aim),
                // so a bot never shoots what a player's guns could not.
                const BotVolley volley{static_cast<int>(aim - ships.data()), fire};
                const BattleShip& target = ships[static_cast<std::size_t>(volley.target)];
                std::normal_distribution<float> error(0.0f, 1.0f);
                const float sigma = bot_aim_sigma(skill, target, bot_tuning.match_aim, bot_tuning.max_miss) * planned.range;
                const float along = sigma * error(bot_random);
                const float across = sigma * error(bot_random);
                const BotAim resolved = resolve_bot_aim(
                    bot, volley.side, target.motion,
                    [&](float seconds) {
                        return server_lookahead(target, seconds, config.nostalgia_sailing, sailing_tuning);
                    },
                    along, across);
                if (!resolved.valid) return;
                auto context = make_bot_fire_context(bot, volley.side, game_time, resolved.distance, resolved.angle,
                                                     planned.distribution);
                enforce_aim(bot, context, game_time, false);
                if (!fire_ship(static_cast<int>(index), std::move(context))) {
                    return;
                }
                const BotShot& shot = planned;
                bot.bot_steady_until = std::max(bot.bot_steady_until, game_time + shot.roll);
                hold_helm = true;
                if (config.bot_trace) {
                    LogLine() << "Bot fire: scene=" << bot.scene_id << " shot=" << next_unique_shot_id - 1
                              << " target=" << aim->scene_id
                              << " side=" << static_cast<int>(fire) << " range=" << shot.range
                              << " zone=" << resolved.distance << " angle=" << resolved.angle
                              << " error=" << along << "," << across
                              << " flight=" << resolved.flight
                              << " roll=" << shot.roll << " yaw=" << yaw_rate_deg(bot.motion)
                              << " rudder=" << bot.motion.rudder_position << " speed=" << bot.motion.speed_mps
                              << (shot.distribution == kFireDistributionRollingBack ? " from-stern" : " from-bow")
                              << (bot.bot_mode == kBotModeYaw ? " turned-to-fire" : "") << "\n";
                }
                if (bot.bot_mode == kBotModeYaw && fire == bot.bot_yaw_side) {
                    finish_bot_firing_turn(bot, game_time);
                }
            };
            fire_from(side, true);
            fire_from(std::fabs(relative) < 90.0f ? 0 : 3, false);
            bot.control.rudder = hold_helm && may_hold && !bracing ? 0.0f : rudder;
            if (bot.bot_breaking_away) steer_break_away(bot, wind_heading, config.nostalgia_sailing);

            if (config.bot_trace && game_time >= bot.bot_next_trace) {
                bot.bot_next_trace = game_time + 5.0f;
                float mate = -1.0f;
                for (const BattleShip& other : ships) {
                    if (&other == &bot || other.team != bot.team || other.flooding.sunk || other.struck) continue;
                    const float d = std::hypot(other.motion.x - bot.motion.x, other.motion.z - bot.motion.z);
                    if (mate < 0.0f || d < mate) mate = d;
                }
                if (mate >= 0.0f) {
                    bot.mate_distance_sum += mate;
                    ++bot.mate_distance_samples;
                }
                naval::log::Line line;
                line << "Bot: scene=" << bot.scene_id << " target=" << enemy.scene_id << " range=" << nearest
                     << " closing=" << closing << " mode="
                     << (runs ? "run" : bot.bot_mode == kBotModeYaw ? "turn-to-fire"
                                                : beyond ? "close" : "fight");
                if (bot.bot_has_station) line << " station=" << bot.bot_station;
                line << " mate=" << mate << " speed=" << bot.motion.speed_mps
                     << " heading=" << bot.motion.heading_deg << " wants=" << steer
                     << (beyond && !runs && !bot_pursuing(bot, enemy) ? " aligning-pursuit" : "")
                     << (bot.bot_bracing ? " bracing" : "") << (bot.grounded ? " aground" : "")
                     << (bot.bot_escaping ? " getting-off" : "") << "\n";
            }
        }
    }


    // Struck colours, the end of the battle, and the result snapshot.
    auto step_lifecycle(float game_time) {
        for (std::size_t index = 0; index < ships.size(); ++index) {
            BattleShip& ship = ships[index];
            if (ship.surrender_at >= 0.0f && game_time >= ship.surrender_at && !ship.flooding.sunk) {
                ship.surrender_at = -1.0f;
                ship.struck = true;
                ship.control = naval::ShipControl{};
                LogLine(kLogNow) << "Colours struck: scene=" << ship.scene_id << " " << ship.player_name << "\n";
                ship_lost(static_cast<int>(index));
            }
        }
        if (config.promod && !battle_over && engagement.enabled() && !waiting(game_time)) {
            const float elapsed = game_time - config.wait_seconds;
            for (std::size_t index = 0; index < ships.size(); ++index) {
                BattleShip& ship = ships[index];
                if (ship.flooding.sunk || ship.struck) continue;
                const int warning = engagement.warning(index, elapsed);
                Client* owner = client_of_ship(static_cast<int>(index));
                if (warning >= 0 && owner != nullptr && owner->connected && owner->spawned) {
                    send_system_chat(*owner, warning > 0
                        ? "No engagement: in " + std::to_string(warning) + " s your hull starts to give way. Exchange fire."
                        : std::string("No engagement: your hull gives way until you exchange fire with the enemy."));
                }
                const float fraction = engagement.penalty(index, elapsed);
                const naval::ModuleSlot* structure = naval::find_module(ship.loadout, "INTERNAL_STRUCTURE");
                if (fraction > 0.0f && structure != nullptr && structure->current_hp > 0.0f) {
                    naval::damage_module(ship.loadout, "INTERNAL_STRUCTURE", fraction * structure->base_hp);
                    mark_datacore(static_cast<int>(index));
                    LogLine() << "Promod idle penalty: slot=" << index << " " << ship.player_name
                              << " structure=" << naval::find_module(ship.loadout, "INTERNAL_STRUCTURE")->current_hp
                              << "\n";
                }
            }
        }
        // --bot-chat: the answer, a moment after the captain's line and where that was said.
        if (!battle_over && bot_chat_at >= 0.0f && game_time >= bot_chat_at && bot_chat_next < bot_chat.size()) {
            bot_chat_at = -1.0f;
            const std::string& text = bot_chat[bot_chat_next++];
            const int speaker = next_bot_speaker(ships, bot_chat_team, bot_chat_speaker);
            if (speaker >= 0 && (bot_chat_action == kAllChat || ships[speaker].team == bot_chat_team)) {
                const auto line = make_universal_player_chat(
                    bot_chat_action, naval::guard::chat_display_text(ships[speaker].player_name), text);
                const auto& no_chat = roster_no_chat();
                send_each(line, [&](const Client& client) {
                    return client.connected && client.spawned &&
                           (bot_chat_action == kAllChat ||
                            (!client.spectator && ships[client.ship].team == bot_chat_team)) &&
                           std::none_of(no_chat.begin(), no_chat.end(),
                                        [&](const std::string& name) { return names_equal(name, client.name); });
                });
                LogLine() << "Bot chat from " << ships[speaker].player_name << ": " << text << "\n";
            }
        }
        if (!battle_over) {
            int standing[2] = {0, 0};
            for (const auto& ship : ships) {
                if (!ship.flooding.sunk && !ship.struck) ++standing[ship.team];
            }
            // A port assault stays open while only its defending side is
            // empty: until the carrier has held the zone (``#zone``), else
            // until the hold time is up (``#hold``).
            const bool attackers_afloat = hold.team >= 0 && standing[hold.team] == 0 && standing[1 - hold.team] > 0;
            const bool holding = attackers_afloat
                && (!hold.zone_carrier.empty() ? hold.zone_held < hold.zone_required : game_time < hold.seconds);
            const bool decided = ((standing[0] == 0 || standing[1] == 0) && !holding) || promod_conceded >= 0;
            if (decided || battle_seconds_left(game_time) <= 0.0f) {
                battle_over = true;
                battle_over_at = game_time;
                report_aim_checks();
                for (auto& client : clients) {
                    if (client.connected && client.spawned) {
                        send_system_chat(client, config.promod ? "Round over. The next ship draft opens in the panel (F8)."
                                                              : "Battle over. The instance closes in 5 minutes.");
                    }
                }
                win_team = standing[0] > 0 && standing[1] == 0 ? 0 : standing[1] > 0 && standing[0] == 0 ? 1 : -1;
                if (promod_conceded >= 0) {
                    win_team = 1 - promod_conceded;
                    for (auto& client : clients) {
                        if (client.connected && client.spawned) {
                            send_system_chat(client, std::string("Team ") + (promod_conceded == 0 ? "A" : "B")
                                + " surrendered the round.");
                        }
                    }
                }
                if (config.promod && !decided) {
                    int lost[2] = {0, 0};
                    float damage[2] = {0.0f, 0.0f};
                    for (const auto& ship : ships) {
                        if (ship.flooding.sunk || ship.struck) ++lost[ship.team];
                        damage[ship.team] += naval::promod_shown_damage(ship.damage_dealt);
                    }
                    win_team = naval::promod_expiry_winner(lost, damage);
                }
                send_spawned(make_universal_info_time(0.0f, config.battle_minutes, kCountdownBattleOver, win_team));
                // A wreck that has already gone under stays down; every other
                // ship, including one that sinks from now on, keeps its hold
                // reachable during the five-minute cleanup window.
                for (auto& ship : ships) {
                    ship.flooding.hold_forever = !ship.flooding.sunk || wreck_above_inspect_line(ship);
                }
                // Open-world combat requires both CP_UPDATE and OWC_SHIP_ACTIVITY
                // before it enables Leave. Mark every surviving captain inactive.
                for (std::size_t index = 0; index < ships.size(); ++index) {
                    if (!ships[index].bot || ships[index].commanded) {
                        send_to_ship_owner(static_cast<int>(index), make_universal_ship_event(
                            ships[index].scene_id, kEventOwcShipActivity, make_owc_ship_activity_context(true)));
                        leave_activity_announced[index] = true;
                    }
                }
                LogLine(kLogNow) << "Battle over: " << (win_team < 0 ? std::string("undecided") : "team " + std::to_string(win_team) + " won")
                                 << "\n";
                write_result();
            }
        }
        if (game_time >= next_result_write) {
            write_result();
        }
    }


    // The carrier's time in the zone, counted while the battle clock runs.
    auto step_zone(float step_seconds) {
        if (hold.zone_carrier.empty() || battle_over) {
            return;
        }
        if (!hold.zone_placed) {
            // The defenders' starting point: their first ship, else where
            // their line would start (place_teams).
            hold.zone_x = config.spawn_separation;
            hold.zone_z = 0.0f;
            for (const auto& ship : ships) {
                if (static_cast<int>(ship.team) == (hold.team >= 0 ? hold.team : 1)) {
                    hold.zone_x = ship.motion.x;
                    hold.zone_z = ship.motion.z;
                    break;
                }
            }
            hold.zone_placed = true;
        }
        for (const auto& ship : ships) {
            if (!ship.bot && !ship.flooding.sunk && !ship.struck && names_equal(hold.zone_carrier, ship.player_name)) {
                const float dx = ship.motion.x - hold.zone_x;
                const float dz = ship.motion.z - hold.zone_z;
                if (dx * dx + dz * dz <= hold.zone_radius * hold.zone_radius) {
                    hold.zone_held += step_seconds;
                }
                break;
            }
        }
    }


    // step_simulation's working space, kept so a step allocates none of it
    // (each ShipStats holds seven curves), and step_bots'.
    std::vector<bool> step_was_manual;
    std::vector<naval::ShipStats> step_motion_stats;
    // Whether step_motion_stats[i] still holds ship i's handling: from this
    // step's movement until its flooding (a ram's broken bowsprit changes
    // the SAIL module in between).
    std::vector<bool> step_motion_fresh;
    naval::ShipStats leak_motion;  // a leaking ship's own speed, for its repairs
    std::vector<float> step_mast_health, step_mast_base;
    std::vector<ContactEvent> step_contacts;
    naval::ShipStats bot_stats;
    std::vector<HeadingTrig> bot_heading_trig;
    BotTraffic bot_traffic_near;
    std::vector<unsigned char> step_hq_update, step_message;
    std::vector<const std::vector<unsigned char>*> step_parts;

    auto step_simulation(float step_seconds) {
        if (config.promod && battle_over) return;
        const float game_time = game_time_at(next_step_at);
        step_criticals(game_time);
        flush_crew_statistics(game_time);
        const bool holding = waiting(game_time);
        if (!holding) {
            if (!battle_clock_announced) {
                battle_clock_announced = true;
                send_spawned(info_time(game_time));
                LogLine(kLogNow) << "Battle clock started\n";
            }
            step_zone(step_seconds);
            step_lifecycle(game_time);
            step_bots(game_time);
        }
        step_cannon_repairs(game_time);
        for (auto& client : clients) {
            if (config.promod && (!client.connected || client.spectator)) continue;
            if (holding || next_step_at - client.last_input_at > kInputTimeout) {
                ships[client.ship].control = naval::ShipControl{};
            }
        }
        // First update every yard and continuous sail level. Wind shadow is
        // evaluated after that shared state is known, then its multiplier is
        // applied to each ship's NOSTALGIA force pass below.
        // Kept from step to step (members), so a step allocates none of them.
        auto& was_manual = step_was_manual;
        was_manual.assign(ships.size(), false);
        // Each hull's handling for this step, worked out once (about thirty
        // attribute lookups): the sail level, the move and the heel below
        // read the same modules and modifiers.
        auto& motion_stats = step_motion_stats;
        motion_stats.resize(ships.size());
        for (std::size_t index = 0; index < ships.size(); ++index) {
            BattleShip& ship = ships[index];
            effective_motion(ship, motion_stats[index]);
            was_manual[index] = ship.yards.front_manual || ship.yards.rear_manual;
            const float wind_angle = naval::ship_wind_angle(ship.motion.heading_deg, wind_heading);
            static const std::string rhea = "RHEA_TURN_SPEED", spanker = "SPANKER_TURN_SPEED";
            const float sail_crew = crew_shares(ship).sails;
            const float rhea_turn_speed =
                naval::ship_attribute_or(ship.loadout, ship.modifiers, rhea, ship.loadout.rhea_turn_speed) * sail_crew;
            const float spanker_turn_speed =
                naval::ship_attribute_or(ship.loadout, ship.modifiers, spanker, ship.loadout.spanker_turn_speed) * sail_crew;
            naval::step_yards(ship.yards, ship.model, rhea_turn_speed, spanker_turn_speed, ship.control.front_yards,
                              ship.control.rear_yards, wind_angle, step_seconds);
            if (config.nostalgia_sailing) {
                naval::update_nostalgia_sail_level(ship.motion, motion_stats[index],
                                                    ship.control.sail, step_seconds);
            }
        }
        step_motion_fresh.assign(ships.size(), true);

        // ServerShipController updates its wind-shadow cache once per second.
        // Each windward hull projects a skewed quadrilateral downwind and the
        // three probes on every leeward hull determine 0, 1/3, 2/3 or full
        // coverage. Only the largest received shadow is retained.
        if (config.nostalgia_sailing && game_time >= next_wind_shadow_update) {
            next_wind_shadow_update = game_time + 1.0f;
            for (auto& ship : ships) ship.wind_shadow = 0.0f;
            for (std::size_t source_index = 0; source_index < ships.size(); ++source_index) {
                const BattleShip& source = ships[source_index];
                if (source.flooding.sunk) continue;
                const float source_angle = naval::ship_wind_angle(source.motion.heading_deg, wind_heading);
                mast_health(source, step_mast_health, step_mast_base);
                const std::vector<float>& source_health = step_mast_health;
                const float source_coefficient = naval::nostalgia_wind_shadow_coefficient(
                    source.model, source_angle, source.yards, source.motion.sail_level_percent,
                    source.depower_sails, sailing_tuning, &source_health);
                const float source_length = std::max(source.model.ship_size_y, source.model.hull_length);
                const float shadow_length = source_length * sailing_tuning.wind_shadow_length_multiplier;
                if (source_coefficient <= 0.0f || shadow_length <= 0.0f) continue;
                for (std::size_t target_index = 0; target_index < ships.size(); ++target_index) {
                    if (source_index == target_index || ships[target_index].flooding.sunk) continue;
                    BattleShip& target = ships[target_index];
                    float distance = -1.0f;
                    const float coverage = naval::nostalgia_wind_shadow_coverage(
                        source.model, source.motion, target.model, target.motion, wind_heading,
                        shadow_length, distance);
                    if (coverage <= 0.0f || distance < 0.0f) continue;
                    distance = std::min(distance, shadow_length);
                    const float length_ratio = source_length /
                        std::max(std::max(target.model.ship_size_y, target.model.hull_length), 0.001f);
                    const float sail_shadow = evaluate_curve_or(
                        sailing_tuning.wind_shadow_ratio_diff_curve,
                        std::clamp(length_ratio, 0.0f, 3.0f), 0.0f) *
                        evaluate_curve_or(sailing_tuning.wind_shadow_distance_to_strength_curve,
                                          distance / shadow_length, 0.0f) *
                        coverage * source_coefficient;
                    const float hull_shadow_length = source_length *
                        sailing_tuning.wind_shadow_length_hull_multiplier;
                    const float hull_shadow = hull_shadow_length > 0.0f
                        ? evaluate_curve_or(sailing_tuning.wind_shadow_hull_ratio_diff_curve,
                                            length_ratio, 0.0f) *
                            evaluate_curve_or(sailing_tuning.wind_shadow_distance_to_strength_curve,
                                              std::clamp(distance / hull_shadow_length, 0.0f, 1.0f), 0.0f) *
                            coverage
                        : 0.0f;
                    target.wind_shadow = std::max(target.wind_shadow,
                                                  std::max(sail_shadow, hull_shadow));
                }
            }
        }

        // Wind and yards now set each ship's sail power before it moves.
        for (auto& ship : ships) {
            const float wind_angle = naval::ship_wind_angle(ship.motion.heading_deg, wind_heading);
            mast_health(ship, step_mast_health, step_mast_base);
            const std::vector<float>& health = step_mast_health;
            const naval::SailForceBonuses sail_bonuses = sail_force_bonuses(ship);
            if (config.nostalgia_sailing) {
                ship.nostalgia_forces = naval::nostalgia_sail_forces(
                    ship.model, wind_angle, ship.yards, ship.motion.sail_level_percent,
                    ship.depower_sails, &health, sail_bonuses);
                // ServerShip.MastsCalculatePhysics boosts/reduces forward
                // force by GLOBAL_SAILS_AREA_TO_SPEED_CURVE relative to the
                // same hull fully raised and auto-trimmed at this wind angle.
                if (!sailing_tuning.sails_area_to_speed_curve.empty()) {
                    const naval::YardState automatic = auto_trimmed_yards(ship.model, wind_angle);
                    const naval::SailForces automatic_forces = naval::nostalgia_sail_forces(
                        ship.model, wind_angle, automatic, 100.0f, false, nullptr, sail_bonuses);
                    if (std::fabs(automatic_forces.forward) > 1e-5f) {
                        const float ratio = ship.nostalgia_forces.forward / automatic_forces.forward;
                        ship.nostalgia_forces.forward *= 1.0f + evaluate_curve_or(
                            sailing_tuning.sails_area_to_speed_curve, ratio, 0.0f);
                    }
                }
                // ServerShip attenuates force, torque and heel by its largest
                // received shadow; jib drift remains a separate staysail force.
                const float wind_factor = std::clamp(1.0f - ship.wind_shadow, 0.0f, 1.0f);
                ship.nostalgia_forces.forward *= wind_factor;
                ship.nostalgia_forces.front_mast_torque *= wind_factor;
                ship.nostalgia_forces.rear_mast_torque *= wind_factor;
                ship.nostalgia_forces.roll *= wind_factor;
                const float flooding = naval::flooding_yard_power(ship.flooding, ship.flood_params) *
                                       naval::flooding_speed_factor(ship.flooding, ship.flood_params);
                ship.nostalgia_forces.forward *= flooding;
                ship.nostalgia_forces.front_mast_torque *= flooding;
                ship.nostalgia_forces.rear_mast_torque *= flooding;
                ship.nostalgia_forces.roll *= flooding;
                ship.nostalgia_forces.jib_drift *= flooding;
                ship.nostalgia_forces.jib_drift_side *= flooding;
                ship.control.sail_power = ship.nostalgia_forces.forward;
            } else {
                ship.control.sail_power =
                    naval::sail_power(ship.model, ship.sail_reference, wind_angle, ship.yards, &health,
                                      sail_bonuses) *
                    naval::flooding_yard_power(ship.flooding, ship.flood_params) *
                    naval::flooding_speed_factor(ship.flooding, ship.flood_params);
            }
            // A sunk or struck ship has no drive.
            if (ship.flooding.sunk || ship.struck) {
                ship.control = naval::ShipControl{};
                ship.control.sail_power = 0.0f;
                ship.nostalgia_forces = naval::SailForces{};
            }
        }
        for (auto& client : clients) {
            const BattleShip& ship = ships[client.ship];
            if (client.connected && client.spawned && !was_manual[client.ship] &&
                (ship.yards.front_manual || ship.yards.rear_manual)) {
                send_autoskipper_state(client, true);
            }
        }
        for (std::size_t index = 0; index < ships.size(); ++index) {
            BattleShip& ship = ships[index];
            // A damaged rudder turns the ship slower: SHIP_TURNING_SPEED
            // through ShipInstance (the rudder's is non-permanent). In place:
            // the heel below reads only this hull's max_roll_angle.
            naval::ShipStats& stats = motion_stats[index];
            if (ship.base_turning_attribute > 0.0f) {
                stats.turning_speed_deg *= std::clamp(
                    naval::ship_attribute_or(ship.loadout, ship.modifiers, "SHIP_TURNING_SPEED", 0.0f) /
                        ship.base_turning_attribute,
                    0.0f, 1.0f);
            }
            // CheckLandCollision: a feeler on the seabed or the shore cancels
            // the hull's way ahead and its drive ahead (sails aback still
            // drive it astern), and the helm turns it by a further share of
            // its turning speed whatever its way (after the step), so a
            // grounded hull can pivot off. The retired controller pushed the
            // whole velocity as an impulse every frame, so its rigidbody kept
            // almost none between frames: it stopped where the feeler
            // touched (inferred; the server prefab's drag is not in our data).
            ship.grounded = naval::feelers_touch(terrain, ship.motion.x, ship.motion.z, ship.motion.heading_deg,
                                                 ship.model.hull_length, ship.model.hull_height);
            if (ship.grounded) {
                ship.motion.speed_mps = std::min(ship.motion.speed_mps, 0.0f);
                ship.control.sail_power = std::min(ship.control.sail_power, 0.0f);
                ship.nostalgia_forces.forward = std::min(ship.nostalgia_forces.forward, 0.0f);
                ship.aground_seconds += step_seconds;
            }
            // Astern, the retired hull's own collider stopped it on the
            // terrain mesh (CheckLandCollision has no feelers aft); here the
            // feelers mirrored aft stand in for it and stop the way and the
            // drive astern. Without them a backing hull ran on until its
            // centre stood on the shoreline, where every feeler touches.
            if (ship.motion.speed_mps < 0.0f &&
                naval::feelers_touch(terrain, ship.motion.x, ship.motion.z, ship.motion.heading_deg + 180.0f,
                                     ship.model.hull_length, ship.model.hull_height)) {
                ship.motion.speed_mps = 0.0f;
                ship.control.sail_power = std::max(ship.control.sail_power, 0.0f);
                ship.nostalgia_forces.forward = std::max(ship.nostalgia_forces.forward, 0.0f);
            }
            if (config.bot_trace && ship.grounded != (ship.aground_since >= 0.0f)) {
                naval::log::Line line;
                line << (ship.grounded ? "Aground: scene=" : "Afloat: scene=") << ship.scene_id
                     << " t=" << game_time << " pos=" << ship.motion.x << "," << ship.motion.z
                     << " heading=" << ship.motion.heading_deg << " speed=" << ship.motion.speed_mps
                     << " rudder=" << ship.control.rudder;
                if (!ship.grounded) line << " after=" << game_time - ship.aground_since;
                line << "\n";
            }
            ship.aground_since = ship.grounded ? (ship.aground_since >= 0.0f ? ship.aground_since : game_time)
                                               : -1.0f;
            const float before_x = ship.motion.x;
            const float before_z = ship.motion.z;
            if (config.nostalgia_sailing) {
                naval::step_nostalgia_ship(
                    ship.motion, stats, ship.control, ship.nostalgia_forces, sailing_tuning,
                    ship.yards.front_manual || ship.yards.rear_manual, ship.bot && !ship.commanded, step_seconds);
            } else {
                naval::step_ship(ship.motion, stats, ship.control, step_seconds);
            }
            // The hull stops on drawn land, as the rigidbody did on the terrain
            // mesh; one already there (an old layout) may back off.
            if (naval::hull_blocked(terrain, ship.motion.x, ship.motion.z)
                && !naval::hull_blocked(terrain, before_x, before_z)) {
                ship.motion.x = before_x;
                ship.motion.z = before_z;
                ship.motion.speed_mps = 0.0f;
                ship.motion.lateral_speed_mps = 0.0f;
            }
            if (ship.grounded) {
                ship.motion.heading_deg = naval::grounded_heading(ship.motion.heading_deg, ship.control.rudder,
                                                                  stats.turning_speed_deg, step_seconds);
            }
        }
        auto& contacts = step_contacts;
        contacts.clear();
        const bool touching = resolve_ship_contacts(ships, &contacts) > 0;
        if (touching && !in_contact) {
            LogLine() << "Ship contact: hulls touched\n";
        }
        in_contact = touching;
        note_touching(ships, contacts, step_seconds);
        handle_rams(contacts);
        advance_water(water_time_ms(game_time));
        for (std::size_t index = 0; index < ships.size(); ++index) {
            BattleShip& ship = ships[index];
            naval::float_ship(ship.motion, ship.wave, ship.loadout.wave, water, step_seconds);
            if (config.nostalgia_sailing) {
                const float target_heel = ship.nostalgia_forces.roll * motion_stats[index].max_roll_angle *
                                          config.nostalgia_heel_scale;
                ship.sailing_heel_deg += (target_heel - ship.sailing_heel_deg) *
                    std::clamp(0.5f * step_seconds, 0.0f, 1.0f);
                // AddRelativeTorque(-Vector3.forward * roll): wind pushing to
                // starboard (positive roll) lowers starboard, i.e. negative Euler Z.
                ship.motion.roll_deg -= ship.sailing_heel_deg;
            }
            // Water in the hull settles it deeper; a sinking hull goes down.
            ship.motion.y -= naval::flooding_draft(ship.flooding, ship.flood_params);
        }
        step_flooding_all(step_seconds, game_time);
        step_motion_fresh.assign(ships.size(), false);
        step_fires_all(step_seconds, game_time);
        if (config.promod) {
            step_lifecycle(game_time);
            if (battle_over) return;
        }
        step_repairs(step_seconds);
        launch_due_bullets(game_time);
        step_projectiles(game_time, step_seconds);
        send_hole_counts();

        const bool include_ship_update = ++steps_since_ship_update >= kStepsPerShipUpdate;
        if (include_ship_update) {
            steps_since_ship_update = 0;
        }
        // The parts every client gets alike are built once per step: the
        // additional update always, the SHIP_UPDATE unless culling makes
        // it per viewer.
        const bool culled = include_ship_update && config.cull_enemy_metres > 0.0f;
        std::vector<unsigned char> additional_update, ship_update;
        bool shared_built = false;
        std::vector<std::uint16_t> updated;  // whom the demo has the shared parts sent to
        for (const auto& client : clients) {
            if (!client.connected || !client.spawned) {
                continue;
            }
            if (!shared_built) {
                additional_update = make_universal_ship_additional_update(game_time, ships);
                if (include_ship_update && !culled) ship_update = make_universal_ship_update(game_time, ships);
                shared_built = true;
            }
            // The client's own parts go in buffers kept from step to step.
            std::vector<unsigned char>& hq_update = step_hq_update;
            make_universal_ship_hq_update(hq_update, game_time, ships[client.ship]);
            std::vector<unsigned char> culled_update;
            std::vector<const std::vector<unsigned char>*>& parts = step_parts;
            parts.assign({&hq_update, &additional_update});
            if (culled) {
                // Experimental (off by default): enemies beyond the range of
                // every ship of the viewer's team (a spectator: the watched
                // ship's team) are left out of this viewer's SHIP_UPDATE.
                const std::uint8_t team = ships[client.ship].team;
                const float range_squared = config.cull_enemy_metres * config.cull_enemy_metres;
                culled_update = make_universal_ship_update(game_time, ships, [&](std::size_t index) {
                    if (ships[index].team == team || static_cast<int>(index) == client.ship) return true;
                    return std::any_of(ships.begin(), ships.end(), [&](const BattleShip& friendly) {
                        const float dx = friendly.motion.x - ships[index].motion.x;
                        const float dz = friendly.motion.z - ships[index].motion.z;
                        return friendly.team == team && !friendly.flooding.sunk && dx * dx + dz * dz <= range_squared;
                    });
                });
                parts.push_back(&culled_update);
            } else if (include_ship_update) {
                parts.push_back(&ship_update);
            }
            make_instance_message_into(step_message, parts, kUnreliableSequenced, 0);
            send_message(peer, client.guid, step_message, UNRELIABLE_SEQUENCED);
            if (demo.active()) {
                // In the order the message has them, the shared parts once for all.
                demo.sent({client.demo_id}, false, hq_update);
                if (culled) demo.sent({client.demo_id}, false, culled_update);
                updated.push_back(client.demo_id);
            }
        }
        demo.sent(updated, false, additional_update);
        if (include_ship_update && !culled) demo.sent(updated, false, ship_update);
    }


    auto handle_packet(RakNet::Packet* packet) {
        if (packet->length == 0) {
            return;
        }
        const unsigned char id = packet->data[0];
        const auto now = Clock::now();
        if (id != ID_NEW_INCOMING_CONNECTION && id != ID_DISCONNECTION_NOTIFICATION && id != ID_CONNECTION_LOST) {
            bool abusive = false;
            if (!peer_budget.admit(packet->guid.g, now, &abusive)) {
                if (abusive) {
                    LogLine(kLogNow) << "Disconnected " << packet->systemAddress.ToString(true)
                                     << ": over its packet budget for " << kPeerAbuseWindow.count() << " ms\n";
                    peer->CloseConnection(packet->guid, true);
                    peer_budget.forget(packet->guid.g);
                }
                return;
            }
        }
        if (id == ID_NEW_INCOMING_CONNECTION) {
            LogLine(kLogNow) << "RakNet connected: " << packet->systemAddress.ToString() << "\n";
            join_deadline.connected(packet->guid.g, now);
        } else if (id == kInstancePing) {
            join_deadline.pinged(packet->guid.g, now);
            send_message(peer, packet, std::vector<unsigned char>{kInstancePong}, UNRELIABLE);
        } else if (id == kInstanceJoinInfo) {
            handle_join(packet);
        } else if (id == kInstanceMessage) {
            handle_instance_message(packet);
        } else if (id == ID_DISCONNECTION_NOTIFICATION || id == ID_CONNECTION_LOST) {
            join_deadline.gone(packet->guid.g);
            join_buckets.erase(packet->guid.g);
            peer_budget.forget(packet->guid.g);
            peer_log.forget(packet->guid.g);
            const auto gone = std::find_if(clients.begin(), clients.end(), [&](const Client& c) {
                return c.connected && c.guid == packet->guid;
            });
            if (gone != clients.end()) {
                LogLine(kLogNow) << "Disconnected: " << gone->name << "; reconnect grace "
                                 << kReconnectGrace.count() << " s\n";
                release_command(gone->name);  // the bot sails on at once
                release_wreck_locks(gone->ship);
                if (gone->ship >= 0 && static_cast<std::size_t>(gone->ship) < player_paused.size()) {
                    player_paused[gone->ship] = true;
                }
                gone->connected = false;
                gone->spawned = false;
                demo.left(gone->demo_id);
                gone->demo_id = 0;
                gone->hold_sent = false;
                gone->disconnected_at = Clock::now();
                ships[gone->ship].control = naval::ShipControl{};
            }
        }
    }


        Clock::time_point next_generation_check{};
};

// The set-up: combat tables, game variables, the roster and the listener.
// 0 when the battle server is ready to serve, else its exit code.
int BattleServer::start() {
    if (!naval::load_combat_tables(config.combat_data, tables, tables_error)) {
        std::cerr << "Cannot load the combat tables: " << tables_error << "\n";
        return 1;
    }
    if (!naval::load_global_variables(config.database, globals, tables_error)) {
        std::cerr << "Cannot load GlobalVariables: " << tables_error << "\n";
        return 1;
    }
    sailing_globals = config.nostalgia_sailing && config.nostalgia ? config.nostalgia->globals : globals;
    sailing_tuning = nostalgia_sailing_tuning(sailing_globals);
    if (std::ifstream(config.roster).good()) {
        load_terrain();
        load_hold();
        load_bot_tuning();
    }
    if (std::ifstream(config.roster).good() &&
        (!read_roster(config.roster, roster, error, config.promod, config.promod) ||
         !build_battle_ships(config, tables, globals, roster, ships, error, &terrain, bot_rank(bot_tuning.skill)))) {
        std::cerr << "Invalid battle roster: " << error << "\n";
        return 1;
    }

    std::signal(SIGINT, stop_server);
    std::signal(SIGTERM, stop_server);
    exit_with_parent();
    peer = RakNet::RakPeerInterface::GetInstance();
    if (const auto startup = peer->Startup(kMaxBattleClients, &socket, 1);
        startup != RakNet::RAKNET_STARTED) {
        std::cerr << "RakNet Startup failed: " << startup << "\n";
        RakNet::RakPeerInterface::DestroyInstance(peer);
        return 1;
    }
    peer->SetMaximumIncomingConnections(kMaxBattleClients);
    peer->SetIncomingPassword(password.data(), static_cast<int>(password.size()));
    // Connection slots: one
    // new connection per IP per 100 ms, a cap on the slots one IP holds
    // (half-open ones included; set per IP below in Promod), and a shorter
    // wait for an unauthenticated handshake. 127.0.0.1 and ::1 are exempt.
    peer->SetLimitIPConnectionFrequency(true);
    peer->SetMaxConnectionsPerIP(kDefaultConnectionsPerIp);
    peer->SetIncomingHandshakeTimeout(kIncomingHandshakeTimeoutMs);
    refresh_allow_list();
    if (!config.bot_chat.empty()) {
        std::ifstream input(config.bot_chat);
        if (!input) std::cerr << "--bot-chat: cannot read " << config.bot_chat << "\n";
        bot_chat = read_bot_chat(input);
    }
    battle_started_at = Clock::now();
    next_step_at = battle_started_at;
    last_environment_at = battle_started_at;
    last_sweep_at = battle_started_at;
    last_status_at = battle_started_at;
    last_sync_flush_at = battle_started_at;
    refresh_wind(true);
    pick_round_hour();
    arrange_spawns();
    engagement.limit = config.promod ? config.promod_engage_seconds : 0.0f;
    engagement.grace = config.promod_engage_grace;
    engagement.damage_percent = config.promod_idle_damage;
    if (config.promod) {
        promod_human = [&](std::size_t ship) {
            const Client* controller = client_of_ship(static_cast<int>(ship));
            if (controller != nullptr && controller->connected) return true;
            // A captain who drops keeps their seat for the round, so the bots
            // still treat that ship as a player's: pulling the connection
            // must not shed their attention.
            for (const auto& reservation : promod_reservations) {
                if (reservation.second == static_cast<int>(ship)) return true;
            }
            return false;
        };
    }
    spawnable = naval::spawnable_presets(config.database, config.ship_data);
    gun_destroy_curve = [&] {
        const auto found = globals.find("GLOBAL_SHIP_CANNON_DESTROY_CURVE_PROBABILITY");
        return found != globals.end() && found->second.is_curve ? found->second.curve
                                                                : std::vector<naval::CurveKey>{};
    }();
    bowsprit_break_knots = [&] {
        if (config.bowsprit_break_knots >= 0.0f) return config.bowsprit_break_knots;
        const auto found = globals.find("GLOBAL_SHIP_RAM_MIN_HOLE_SPEED_KNOTS");
        return found != globals.end() && !found->second.is_curve ? found->second.value : 4.938f;
    }();

    LogLine(kLogNow) << "Battle UDP " << config.bind << ":" << config.port
                     << "; instance " << config.instance_id
                     << "; roster " << config.roster
                     << "\n";
    if (config.promod) {
        LogLine(kLogNow) << "Promod sailing: " << (config.nostalgia_sailing ? "NOSTALGIA" : "legacy")
                         << "; heel scale " << config.nostalgia_heel_scale
                         << "; sail rate scale " << config.nostalgia_sail_rate_scale << "\n";
    }
    if (!roster.empty()) {
        reset_battle();
        if (config.promod) start_battle();
    } else {
        LogLine(kLogNow) << "No roster yet; it is read when the first captain joins\n";
    }
    next_generation_check = Clock::now();
    return 0;
}

int BattleServer::run() {
    if (const int failed = start()) return failed;
    while (keep_running) serve_once();

    demo.stop("{}");
    result_writer.flush();  // the last result reaches the disk before the exit
    state_writer.flush();
    peer->Shutdown(0);
    RakNet::RakPeerInterface::DestroyInstance(peer);
    return 0;
}

// Every 100 ms: the lobby's roster and control files, and the bots taken
// over this round, whose chain or canister goes back to ball.
void BattleServer::run_control_checks() {
    if (Clock::now() >= next_generation_check) {
        refresh_battle_generation();
        refresh_allow_list();  // pick up addresses the lobby added
        promod_control();
        for (const int slot : promod_ball_ammo) {
            for (unsigned char side = 0; side <= 3; ++side) change_ammo(slot, 0, side);  // 0: Ball
        }
        promod_ball_ammo.clear();
        next_generation_check = Clock::now() + std::chrono::milliseconds(100);
    }
}

void BattleServer::enforce_battle_deadlines() {
    // Enforce deadlines outside the simulation: an unspawned/reconnecting
    // client must not pause the battle clock or prolong wreck farming.
    if (battle_running) {
        const float game_time = game_time_at(Clock::now());
        if (!battle_over && battle_seconds_left(game_time) <= 0.0f) {
            step_lifecycle(game_time);
        }
        if (!config.promod && battle_cleanup_due(battle_over_at, game_time)) {
            battle_running = false;
            for (auto& client : clients) {
                if (std::none_of(timed_out_players.begin(), timed_out_players.end(),
                                 [&](const std::string& name) { return names_equal(name, client.name); })) {
                    timed_out_players.push_back(client.name);
                }
                release_wreck_locks(client.ship);
                if (client.ship >= 0 && static_cast<std::size_t>(client.ship) < ships.size()) {
                    player_paused[client.ship] = true;
                    ships[client.ship].control = naval::ShipControl{};
                }
            }
            // Publish each captain's exit before closing their socket
            // (written, not only posted).
            // The control plane's two-second reclaimer settles the final
            // snapshot immediately, without another reconnect grace.
            write_result(true);
            for (const auto& client : clients) {
                if (client.connected) peer->CloseConnection(client.guid, true);
            }
            clients.clear();
            scheduled_bullets.clear();
            projectiles.clear();
            LogLine(kLogNow) << "Battle closed: five-minute cleanup expired\n";
        }
    }
}

void BattleServer::poll_packets() {
    // At most kMaxPacketsPerPoll packets a poll; the rest wait in
    // RakNet's queue for the next one. Each peer's
    // application packets come out of its own budget.
    for (int handled = 0; handled < kMaxPacketsPerPoll; ++handled) {
        RakNet::Packet* packet = peer->Receive();
        if (packet == nullptr) {
            break;
        }
        handle_packet(packet);
        peer->DeallocatePacket(packet);
    }
}

void BattleServer::close_silent_connections() {
    // A connection that has not sent a valid join in time is closed: an
    // allowed address cannot keep slots it does not play in.
    for (const std::uint64_t idle : join_deadline.expired(Clock::now())) {
        const RakNet::RakNetGUID guid(idle);
        if (client_for(guid) == nullptr) {
            LogLine(kLogNow) << "Closed a connection that sent no valid join within "
                             << std::chrono::duration_cast<std::chrono::seconds>(config.join_timeout).count() << " s: "
                             << peer->GetSystemAddressFromGuid(RakNet::RakNetGUID(idle)).ToString(true) << "\n";
            peer->CloseConnection(guid, true);
        }
    }
}

void BattleServer::expire_reconnects() {
    // A lost UDP peer keeps its roster slot for a reconnect.  Once the
    // grace has elapsed the result explicitly names that captain; the
    // open-world reclaimer settles only that row, rather than treating a
    // healthy listener as a crashed battle.
    bool reconnect_expired = false;
    const auto reconnect_now = Clock::now();
    for (auto client = clients.begin(); client != clients.end();) {
        // Promod: a lost captain's seat stays reserved for the whole round
        // (promod_reservations), so the connection's record can go once
        // the grace is over; a rejoin finds the seat by its roster name
        // and must pass every join check again.
        if (config.promod && !client->connected && reconnect_now - client->disconnected_at >= kReconnectGrace) {
            LogLine(kLogNow) << "Reconnect record expired: " << client->name << "\n";
            release_wreck_locks(client->ship);
            client = clients.erase(client);
            continue;
        }
        if (!config.promod && !client->connected && reconnect_now - client->disconnected_at >= kReconnectGrace) {
            LogLine(kLogNow) << "Reconnect timed out: " << client->name << "\n";
            if (std::none_of(timed_out_players.begin(), timed_out_players.end(),
                             [&](const std::string& name) { return names_equal(name, client->name); })) {
                timed_out_players.push_back(client->name);
            }
            release_wreck_locks(client->ship);
            client = clients.erase(client);
            reconnect_expired = true;
        } else {
            ++client;
        }
    }
    if (reconnect_expired) {
        write_result();
        if (clients.empty()) {
            battle_running = false;
            LogLine(kLogNow) << "Battle closed: every reconnect grace expired\n";
        }
    }
}

void BattleServer::keep_result_fresh() {
    // The open world treats a battle whose result file goes quiet as
    // abandoned; keep it fresh while anyone is in the battle, loading
    // included.
    if (battle_running && (config.promod || !clients.empty()) && game_time_at(Clock::now()) >= next_result_write) {
        write_result();
    }
}

// One simulation step once every captain present has spawned, on the
// step clock.
void BattleServer::step_when_ready() {
    const bool any_connected = std::any_of(clients.begin(), clients.end(),
                                           [](const Client& c) { return c.connected; });
    const bool everyone_spawned =
        battle_running && (config.promod || any_connected) &&
        std::all_of(clients.begin(), clients.end(),
                    [&](const Client& c) { return config.promod || !c.connected || c.spawned; });
    if (everyone_spawned) {
        const auto now = Clock::now();
        constexpr float kStepSeconds = std::chrono::duration<float>(kSimulationStep).count();
        // Catch up in fixed steps; drop backlog after a long stall rather
        // than fast-forwarding the ships.
        // A backlog over a second is a pause (waiting for spawns) or a
        // stall: dropped, and not counted as a late step.
        if (now - next_step_at > std::chrono::seconds(1)) {
            next_step_at = now;
        } else if (next_step_at + kSimulationStep <= now) {
            worst_step_lateness = std::max(worst_step_lateness, now - (next_step_at + kSimulationStep));
        }
        while (next_step_at + kSimulationStep <= now) {
            next_step_at += kSimulationStep;
            step_simulation(kStepSeconds);
        }
        if (g_sweep_start >= 0.0 && g_world_hour < 0.0 && now - last_sweep_at >= kSweepEnvironmentInterval &&
            now - last_environment_at < kEnvironmentInterval) {
            // A sweeping daylight clock: the hour goes out ten times a
            // second, so a client's clock running back stays close.
            send_spawned(make_universal_environment(game_time_at(now), 0, wind_heading));
            last_sweep_at = now;
        }
        if (now - last_environment_at >= kEnvironmentInterval) {
            last_sweep_at = now;
            const float game_time = game_time_at(now);
            send_spawned(make_universal_environment(game_time, 0, wind_heading));
            // Keep both the pre-battle and active battle clocks authoritative.
            // INFO_TIME otherwise remains at its initial value
            // in clients that render BattleTime directly.
            send_spawned(info_time(game_time));
            for (auto& client : clients) {
                if (client.connected && client.spawned) send_leave_status(client, game_time);
            }
            last_environment_at = now;
        }
        if (now - last_sync_flush_at >= kSyncFlushInterval) {
            flush_syncs();
            last_sync_flush_at = now;
        }
        if (now - last_status_at >= kStatusLogInterval) {
            {
                naval::log::Line line(naval::log::Flush::kNow);
                line << "t=" << game_time_at(now) << " wind=" << ((wind_heading % 360) + 360) % 360
                     << " fires=" << counters.fires
                     << " fire-rejected=" << counters.fires_rejected
                     << " projectiles=" << counters.projectiles
                     << " live=" << projectiles.size() << " hits=" << counters.hits
                     << " water=" << counters.water << " damage=" << counters.damage
                     << " other=" << counters.other << " late="
                     << std::chrono::duration<float, std::milli>(worst_step_lateness).count() << "ms";
                for (const auto& ship : ships) {
                    line << " [scene=" << ship.scene_id << " " << ship.player_name
                         << " sail=" << static_cast<int>(ship.control.sail)
                         << " speed=" << ship.motion.speed_mps
                         << " heading=" << ship.motion.heading_deg
                         << " pos=" << ship.motion.x << "," << ship.motion.z << "]";
                }
                line << "\n";
            }
            if (config.bot_trace) {
                for (const auto& ship : ships) {
                    LogLine() << "Gunnery: scene=" << ship.scene_id << " " << ship.player_name
                              << " bot=" << (ship.bot ? 1 : 0) << " team=" << static_cast<int>(ship.team)
                              << " fires=" << ship.broadsides << " shells=" << ship.shells
                              << " hull=" << ship.shells_hull << " sail=" << ship.shells_sail
                              << " mate=" << (ship.mate_distance_samples > 0
                                                  ? ship.mate_distance_sum / ship.mate_distance_samples
                                                  : -1.0f)
                              << " damage=" << ship.damage_dealt << " aground=" << ship.aground_seconds
                              << (ship.flooding.sunk ? " sunk" : ship.struck ? " struck" : "") << "\n";
                }
            }
            last_status_at = now;
            worst_step_lateness = Clock::duration::zero();
        }
    }
}

void BattleServer::wait_for_next_poll() {
    // Wake for the next step on time (a flat 5 ms sleep started steps up
    // to 5 ms late, adding to each transform's delivery jitter) while
    // still polling packets at least every 5 ms.
    // A step due in the past means the battle is not stepping (waiting for
    // spawns): poll at the plain rate rather than spin.
    const auto polled_at = Clock::now();
    const auto poll_until = polled_at + std::chrono::milliseconds(5);
    const auto step_due = next_step_at + kSimulationStep;
    std::this_thread::sleep_until(step_due > polled_at ? std::min(poll_until, step_due) : poll_until);
}

// One pass of the battle server loop: control files, deadlines, the
// network, then a step when one is due.
void BattleServer::serve_once() {
    run_control_checks();
    enforce_battle_deadlines();
    refresh_wind(false);
    poll_packets();
    close_silent_connections();
    expire_reconnects();
    keep_result_fresh();
    step_when_ready();
    if (std::string why; !demo.tick(why)) LogLine(kLogNow) << "Demo: recording stopped: " << why << "\n";
    naval::log::flush_if_due(Clock::now());
    wait_for_next_poll();
}

#include "ship_judge.h"

int run_battle(const Config& config) {
    auto server = std::make_unique<BattleServer>(config);
    return server->run();
}

}  // namespace

// --check-nostalgia-table: the table read back from disk gives every hull of
// both clients exactly the sailing the retired Database gives it.
int run_nostalgia_table_check(const Config& config) {
    naval::NostalgiaTable built;
    naval::NostalgiaTable read;
    std::string error;
    const std::string path = config.nostalgia_table_path.empty() ? "/tmp/promod-nostalgia-check.tsv"
                                                                 : config.nostalgia_table_path;
    if (!naval::build_nostalgia_table(config.nostalgia_database, config.nostalgia_ship_data, built, error) ||
        (config.nostalgia_table_path.empty() && !naval::write_nostalgia_table(path, built, error)) ||
        !naval::read_nostalgia_table(path, read, error)) {
        std::cerr << "NOSTALGIA table check: " << error << "\n";
        return 1;
    }
    Config direct = config;
    direct.nostalgia_sailing = true;
    Config tabled = direct;
    tabled.nostalgia = std::make_shared<const naval::NostalgiaTable>(std::move(read));
    std::vector<std::string> presets = naval::spawnable_presets(config.database, config.ship_data);
    for (const auto& [preset, hull] : built.hulls) presets.push_back(preset);
    std::sort(presets.begin(), presets.end());
    presets.erase(std::unique(presets.begin(), presets.end()), presets.end());
    int checked = 0;
    int failed = 0;
    for (const std::string& preset : presets) {
        BattleShip live;
        if (!naval::load_ship_loadout(config.database, preset, live.loadout, error) ||
            !naval::load_loadout_model(config.ship_data, live.loadout, live.model, error)) {
            continue;
        }
        BattleShip a = live;
        BattleShip b = live;
        apply_nostalgia_navigation_direct(direct, preset, a);
        apply_nostalgia_navigation(tabled, preset, b);
        ++checked;
        if (naval::describe_navigation(a.loadout.motion, a.model.masts, a.loadout.rhea_turn_speed,
                                       a.loadout.spanker_turn_speed) !=
            naval::describe_navigation(b.loadout.motion, b.model.masts, b.loadout.rhea_turn_speed,
                                       b.loadout.spanker_turn_speed)) {
            std::cerr << "NOSTALGIA table check: " << preset << " sails differently from the table\n";
            ++failed;
        }
    }
    naval::AttributeMap direct_globals;
    if (!naval::load_global_variables(config.nostalgia_database, direct_globals, error)) {
        std::cerr << "NOSTALGIA table check: " << error << "\n";
        return 1;
    }
    const auto same_curve = [](const std::vector<naval::CurveKey>& x, const std::vector<naval::CurveKey>& y) {
        return x.size() == y.size() && std::equal(x.begin(), x.end(), y.begin(), [](const auto& l, const auto& r) {
            return l.time == r.time && l.value == r.value && l.in_tangent == r.in_tangent &&
                   l.out_tangent == r.out_tangent;
        });
    };
    const naval::NostalgiaSailingTuning want = nostalgia_sailing_tuning(direct_globals);
    const naval::NostalgiaSailingTuning got = nostalgia_sailing_tuning(tabled.nostalgia->globals);
    const bool globals_match =
        same_curve(want.sails_area_to_speed_curve, got.sails_area_to_speed_curve) &&
        same_curve(want.battle_sails_turning_speed_bonus, got.battle_sails_turning_speed_bonus) &&
        same_curve(want.battle_sails_rheas_turning_speed_bonus, got.battle_sails_rheas_turning_speed_bonus) &&
        same_curve(want.speed_yard_power_curve, got.speed_yard_power_curve) &&
        same_curve(want.wind_shadow_main_sail_curve, got.wind_shadow_main_sail_curve) &&
        same_curve(want.wind_shadow_jib_sail_curve, got.wind_shadow_jib_sail_curve) &&
        same_curve(want.wind_shadow_distance_to_strength_curve, got.wind_shadow_distance_to_strength_curve) &&
        same_curve(want.wind_shadow_ratio_diff_curve, got.wind_shadow_ratio_diff_curve) &&
        same_curve(want.wind_shadow_hull_ratio_diff_curve, got.wind_shadow_hull_ratio_diff_curve) &&
        want.rudder_target_force_modifier == got.rudder_target_force_modifier &&
        want.wind_shadow_length_multiplier == got.wind_shadow_length_multiplier &&
        want.wind_shadow_length_hull_multiplier == got.wind_shadow_length_hull_multiplier;
    if (!globals_match) {
        std::cerr << "NOSTALGIA table check: the sailing tuning globals differ\n";
        ++failed;
    }
    LogLine() << "NOSTALGIA table check: " << checked << " hulls, " << failed << " different, "
              << built.hulls.size() << " retired hulls, " << built.donors.size() << " donors\n";
    return failed == 0 && checked > 0 ? 0 : 1;
}

#ifdef _WIN32
// Windows sleeps in whole timer ticks, 15.6 ms by default, so sleep_until
// for the next 50 ms step overshot by up to a tick. One millisecond while
// the battle server runs; Windows also restores it when the process ends.
struct TimerResolution {
    TimerResolution() { timeBeginPeriod(1); }
    ~TimerResolution() { timeEndPeriod(1); }
    TimerResolution(const TimerResolution&) = delete;
    TimerResolution& operator=(const TimerResolution&) = delete;
};
#endif

int main(int argc, char** argv) {
#ifdef _WIN32
    const TimerResolution timer_resolution;
#endif
    Config config = parse_args(argc, argv);
    if (!config.write_nostalgia_table.empty()) {
        naval::NostalgiaTable table;
        std::string error;
        if (!naval::build_nostalgia_table(config.nostalgia_database, config.nostalgia_ship_data, table, error) ||
            !naval::write_nostalgia_table(config.write_nostalgia_table, table, error)) {
            std::cerr << error << "\n";
            return 1;
        }
        LogLine() << table.hulls.size() << " retired hulls, " << table.donors.size() << " donors -> "
                  << config.write_nostalgia_table << "\n";
        return 0;
    }
    if (config.check_nostalgia_table) {
        return run_nostalgia_table_check(config);
    }
    if (config.nostalgia_sailing) {
        auto table = std::make_shared<naval::NostalgiaTable>();
        std::string error;
        const bool loaded = config.nostalgia_table_path.empty()
            ? naval::build_nostalgia_table(config.nostalgia_database, config.nostalgia_ship_data, *table, error)
            : naval::read_nostalgia_table(config.nostalgia_table_path, *table, error);
        if (!loaded) {
            std::cerr << "Cannot load NOSTALGIA sailing: " << error << "\n";
            return 1;
        }
        config.nostalgia = std::move(table);
    }
    if (!config.check_shots.empty()) {
        return check_shots(config);
    }
    if (config.describe_ships) {
        return describe_ships(config);
    }
    if (config.self_test) {
        return run_self_test(config);
    }
    if (config.bot_self_test) {
        return run_bot_self_test();
    }
    if (config.nostalgia_sailing_self_test) {
        return run_nostalgia_sailing_self_test(config);
    }
    return run_battle(config);
}
