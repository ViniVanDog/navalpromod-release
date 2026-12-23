// Native Steam Game Server bridge for the Naval Action compatibility backend.
//
// This process is intentionally not an HTTP service.  The Python backend owns
// its stdin/stdout and supplies only validated allowlisted IDs and hex tickets.
// A request succeeds only after Valve sends ValidateAuthTicketResponse_t with
// k_EAuthSessionResponseOK and the real AppID's licence check passes.

#include <chrono>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "poll_wait.h"

namespace {

constexpr std::uint32_t kNavalActionAppId = 311310;
// Defaults; a host running several servers passes --game-port/--query-port.
constexpr std::uint16_t kGamePort = 27015;
constexpr std::uint16_t kQueryPort = 27016;

std::uint16_t port_argument(int argc, char** argv, std::string_view flag, std::uint16_t fallback) {
    for (int index = 1; index + 1 < argc; ++index) {
        if (flag == argv[index]) {
            const long value = std::strtol(argv[index + 1], nullptr, 10);
            if (value > 0 && value <= 65535) return static_cast<std::uint16_t>(value);
        }
    }
    return fallback;
}
constexpr int kServerModeAuthentication = 2;
constexpr int kValidateAuthTicketResponseCallback = 143;  // Steam user callbacks + 43.
constexpr int kAuthSessionResponseOk = 0;
constexpr int kUserHasLicense = 0;

using SteamGameServerPtr = void *;

// SteamAPI's manual-dispatch ABI, kept here so the bridge can be built against
// libsteam_api.so without copying Steamworks SDK headers into this repository.
struct ValidateAuthTicketResponse {
    std::uint64_t steam_id;
    std::int32_t response;
    std::uint32_t padding;
    std::uint64_t owner_steam_id;
};

// This is Valve's CCallbackBase ABI, mirrored from the public Steamworks SDK.
// The gameserver flag makes SteamGameServer_RunCallbacks dispatch callback 143
// to us.  The bridge deliberately observes no other callback as an auth result.
class CallbackBase {
public:
    virtual void Run(void *parameters) = 0;
    virtual void Run(void *parameters, bool io_failure, std::uint64_t api_call) = 0;
    virtual int GetCallbackSizeBytes() = 0;

    std::uint8_t callback_flags = 0;
    int callback = 0;
};

class ValidationCallback final : public CallbackBase {
public:
    ValidationCallback();
    ~ValidationCallback();

    void Run(void *parameters) override {
        const auto *result = reinterpret_cast<const ValidateAuthTicketResponse *>(parameters);
        // A late answer for an earlier ticket (one that timed out) is not this
        // one's: only the SteamID being checked is taken.
        if (result->steam_id != expected_steam_id) return;
        answered = true;
        response = result->response;
        returned_steam_id = result->steam_id;
    }

    void Run(void *parameters, bool, std::uint64_t) override { Run(parameters); }
    int GetCallbackSizeBytes() override { return sizeof(ValidateAuthTicketResponse); }

    std::uint64_t expected_steam_id = 0;
    bool answered = false;
    std::int32_t response = -1;
    std::uint64_t returned_steam_id = 0;
};

extern "C" int SteamInternal_GameServer_Init_V2(
    std::uint32_t ip, std::uint16_t game_port, std::uint16_t query_port,
    int server_mode, const char *version, const char *interface_versions,
    char *error_message);
extern "C" SteamGameServerPtr SteamAPI_SteamGameServer_v015();
extern "C" void SteamAPI_ISteamGameServer_SetProduct(SteamGameServerPtr, const char *);
extern "C" void SteamAPI_ISteamGameServer_SetGameDescription(SteamGameServerPtr, const char *);
extern "C" void SteamAPI_ISteamGameServer_SetModDir(SteamGameServerPtr, const char *);
extern "C" void SteamAPI_ISteamGameServer_SetDedicatedServer(SteamGameServerPtr, bool);
extern "C" void SteamAPI_ISteamGameServer_SetAdvertiseServerActive(SteamGameServerPtr, bool);
extern "C" void SteamAPI_ISteamGameServer_LogOnAnonymous(SteamGameServerPtr);
extern "C" bool SteamAPI_ISteamGameServer_BLoggedOn(SteamGameServerPtr);
extern "C" int SteamAPI_ISteamGameServer_BeginAuthSession(
    SteamGameServerPtr, const void *, int, std::uint64_t);
extern "C" void SteamAPI_ISteamGameServer_EndAuthSession(SteamGameServerPtr, std::uint64_t);
extern "C" int SteamAPI_ISteamGameServer_UserHasLicenseForApp(
    SteamGameServerPtr, std::uint64_t, std::uint32_t);
extern "C" void SteamAPI_RegisterCallback(CallbackBase *, int);
extern "C" void SteamAPI_UnregisterCallback(CallbackBase *);
extern "C" void SteamGameServer_RunCallbacks();
extern "C" void SteamGameServer_Shutdown();

ValidationCallback::ValidationCallback() {
    callback_flags = 0x02;  // k_ECallbackFlagsGameServer
    SteamAPI_RegisterCallback(this, kValidateAuthTicketResponseCallback);
}

ValidationCallback::~ValidationCallback() { SteamAPI_UnregisterCallback(this); }

[[nodiscard]] const char *interface_versions() {
    // These are the current Valve interface labels.  A newer libsteam_api.so
    // gives a clear init error rather than silently accepting a mismatched ABI.
    static constexpr char values[] =
        "SteamUtils011\0"
        "SteamNetworkingUtils004\0"
        "SteamGameServer015\0"
        "SteamGameServerStats001\0"
        "STEAMHTTP_INTERFACE_VERSION003\0"
        "STEAMINVENTORY_INTERFACE_V003\0"
        "SteamNetworking006\0"
        "SteamNetworkingMessages002\0"
        "SteamNetworkingSockets013\0"
        "STEAMUGC_INTERFACE_VERSION021\0\0";
    return values;
}

[[nodiscard]] bool parse_steam_id(std::string_view text, std::uint64_t *steam_id) {
    if (text.size() < 17 || text.size() > 25) return false;
    std::uint64_t value = 0;
    for (const char character : text) {
        if (character < '0' || character > '9') return false;
        const auto digit = static_cast<std::uint64_t>(character - '0');
        if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10) return false;
        value = value * 10 + digit;
    }
    if (value == 0) return false;
    *steam_id = value;
    return true;
}

[[nodiscard]] int hex_nibble(char character) {
    if (character >= '0' && character <= '9') return character - '0';
    if (character >= 'a' && character <= 'f') return character - 'a' + 10;
    if (character >= 'A' && character <= 'F') return character - 'A' + 10;
    return -1;
}

[[nodiscard]] bool decode_ticket(std::string_view text, std::vector<std::uint8_t> *ticket) {
    if (text.empty() || text.size() % 2 != 0 || text.size() > 8192) return false;
    ticket->clear();
    ticket->reserve(text.size() / 2);
    for (std::size_t index = 0; index < text.size(); index += 2) {
        const int high = hex_nibble(text[index]);
        const int low = hex_nibble(text[index + 1]);
        if (high < 0 || low < 0) return false;
        ticket->push_back(static_cast<std::uint8_t>((high << 4) | low));
    }
    return true;
}

[[nodiscard]] bool parse_request(
    const std::string &line, std::uint64_t *steam_id, std::vector<std::uint8_t> *ticket) {
    constexpr std::string_view prefix = "VALIDATE\t";
    if (!line.starts_with(prefix)) return false;
    const std::size_t separator = line.find('\t', prefix.size());
    if (separator == std::string::npos) return false;
    return parse_steam_id(std::string_view(line).substr(prefix.size(), separator - prefix.size()), steam_id)
        && decode_ticket(std::string_view(line).substr(separator + 1), ticket);
}

// Runs callbacks until done() holds or `total` has passed on the steady
// clock, looking every 20 ms rather than every second.
template <class Done>
bool wait_for(Done done, std::chrono::steady_clock::duration total) {
    return promod_steam::poll_until(
        [] { return std::chrono::steady_clock::now(); }, [] { SteamGameServer_RunCallbacks(); }, done,
        [](std::chrono::steady_clock::duration pause) { std::this_thread::sleep_for(pause); }, total);
}

[[nodiscard]] bool logged_on(SteamGameServerPtr server) {
    return wait_for([&] { return SteamAPI_ISteamGameServer_BLoggedOn(server); }, std::chrono::seconds(20));
}

[[nodiscard]] std::uint64_t little_endian(const std::vector<std::uint8_t> &bytes, std::size_t at, std::size_t width) {
    std::uint64_t value = 0;
    for (std::size_t index = 0; index < width; ++index) value |= std::uint64_t{bytes[at + index]} << (8 * index);
    return value;
}

// GetAuthSessionTicket's layout (little-endian): an optional GC section
// (u32 20, u64 GC token, u64 SteamID, u32 time, u32 24, 24-byte session
// header, u32 length of the rest), then the ownership ticket (u32 its length
// without the 128-byte signature, u32 version, u64 SteamID, u32 AppID, ...).
// A ticket must be exactly that long and name the claimed SteamID in each
// section; the lobby checks the same before it asks (auth.cpp
// steam_ticket_key). Valve's answer is still checked against the claim.
[[nodiscard]] bool ticket_names(const std::vector<std::uint8_t> &ticket, std::uint64_t claimed_id) {
    const std::size_t size = ticket.size();
    std::size_t own = 0;
    if (size >= 4 && little_endian(ticket, 0, 4) == 20) {
        if (size < 56 || little_endian(ticket, 24, 4) != 24 || little_endian(ticket, 12, 8) != claimed_id
            || 56 + little_endian(ticket, 52, 4) != size) {
            return false;
        }
        own = 56;
    }
    if (size < own + 20) return false;
    const std::uint64_t length = little_endian(ticket, own, 4);
    return length >= 20 && (own + length == size || own + length + 128 == size)
        && little_endian(ticket, own + 8, 8) == claimed_id;
}

[[nodiscard]] bool validate(
    SteamGameServerPtr server, std::uint64_t claimed_id,
    const std::vector<std::uint8_t> &ticket) {
    if (!ticket_names(ticket, claimed_id)) {
        std::cerr << "ticket is malformed or names another SteamID\n";
        return false;
    }
    // A fast local/relay answer is allowed to be dispatched as soon as
    // BeginAuthSession returns.  Register first, otherwise a valid answer can
    // be lost before the following RunCallbacks loop begins.
    ValidationCallback callback;
    callback.expected_steam_id = claimed_id;
    const int begin_result = SteamAPI_ISteamGameServer_BeginAuthSession(
        server, ticket.data(), static_cast<int>(ticket.size()), claimed_id);
    if (begin_result != 0) {
        std::cerr << "BeginAuthSession rejected ticket: " << begin_result << '\n';
        return false;
    }

    (void)wait_for([&] { return callback.answered; }, std::chrono::seconds(15));
    const bool accepted = callback.answered && callback.response == kAuthSessionResponseOk
        && callback.returned_steam_id == claimed_id;
    if (!callback.answered) {
        std::cerr << "Valve did not answer ticket validation within 15 seconds\n";
    } else if (!accepted) {
        std::cerr << "Valve rejected ticket: response=" << callback.response
                  << " identity_match=" << (callback.returned_steam_id == claimed_id ? "yes" : "no") << '\n';
    }
    int licence_result = -1;
    if (accepted) {
        licence_result = SteamAPI_ISteamGameServer_UserHasLicenseForApp(server, claimed_id, kNavalActionAppId);
        if (licence_result != kUserHasLicense) {
            std::cerr << "Steam licence check rejected user: " << licence_result << '\n';
        }
    }
    SteamAPI_ISteamGameServer_EndAuthSession(server, claimed_id);
    return accepted && licence_result == kUserHasLicense;
}

}  // namespace

int main(int argc, char** argv) {
    const std::uint16_t game_port = port_argument(argc, argv, "--game-port", kGamePort);
    const std::uint16_t query_port = port_argument(argc, argv, "--query-port", kQueryPort);
    // Never let a unit file or operator shell change the title the native API
    // authenticates for.  This does not impersonate another AppID.
    if (setenv("SteamAppId", "311310", 1) != 0) return 1;
    char error[1024] = {};
    if (SteamInternal_GameServer_Init_V2(
            0, game_port, query_port, kServerModeAuthentication, "1.0.0.0",
            interface_versions(), error) != 0) {
        std::cerr << "Steam Game Server init failed: " << error << '\n';
        return 2;
    }
    SteamGameServerPtr server = SteamAPI_SteamGameServer_v015();
    if (server == nullptr) {
        SteamGameServer_Shutdown();
        return 3;
    }
    // Valve requires these fields before LogOn.  They name the real game and
    // its installed directory; this bridge never impersonates another title.
    SteamAPI_ISteamGameServer_SetProduct(server, "311310");
    SteamAPI_ISteamGameServer_SetGameDescription(server, "Naval Action");
    SteamAPI_ISteamGameServer_SetModDir(server, "Naval Action");
    SteamAPI_ISteamGameServer_SetDedicatedServer(server, true);
    // Authentication does not require discovery.  Never publish this bridge
    // as a public Steam server browser entry.
    SteamAPI_ISteamGameServer_SetAdvertiseServerActive(server, false);
    SteamAPI_ISteamGameServer_LogOnAnonymous(server);
    if (!logged_on(server)) {
        std::cerr << "Steam Game Server anonymous login failed\n";
        SteamGameServer_Shutdown();
        return 4;
    }
    std::cout << "READY\n" << std::flush;

    std::string line;
    while (std::getline(std::cin, line)) {
        std::uint64_t steam_id = 0;
        std::vector<std::uint8_t> ticket;
        const bool authenticated = parse_request(line, &steam_id, &ticket)
            && validate(server, steam_id, ticket);
        std::cout << (authenticated ? "OK\n" : "REJECT\n") << std::flush;
    }
    SteamGameServer_Shutdown();
    return 0;
}
