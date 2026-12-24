#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

// Steamworks access for the Engine (Steam integration plugin). This is the whole native layer: it loads steam_api64.dll at run
// time from the configured Steamworks SDK location and calls the SDK's flat C API, so building the Engine needs no SDK headers or
// libraries and a game that never enables Steam never loads Steam. Integration behaviour (when to initialize, what to do with the
// identity, how to treat a ticket) lives in the FRust plugin (BuiltInPlugins/steam); the host functions it uses are thin wrappers
// over this class.
//
// One process has one Steam identity, so there is one Runtime (Instance()). It is thread-safe: calls are serialized.
namespace ce::steam
{
// A development-only stand-in for the player's Steam identity and ownership, so automated and unattended tests can drive the
// ownership paths of a game without the Steam client or a login. It is configuration (plugins/steam.config.json,
// "testEntitlement"), never an environment variable, and is refused in production mode: a production configuration that names one
// does not load, does not validate and is never packaged.
struct TestEntitlement
{
    std::string state;                   // "" (off), "owned", "unowned" (signed in, game not owned) or "unavailable"
    std::string steamId = "76561198000000001";
    std::string displayName = "Test Player";
    [[nodiscard]] bool Active() const { return !state.empty(); }
};

struct Settings
{
    TestEntitlement test;               // only ever set from a development-mode configuration
    bool enabled = false;               // set by a host that found the plugin enabled; Init refuses otherwise
    std::string mode = "development";   // "development" (AppID 480, Spacewar) or "production" (the game's own AppID)
    std::uint32_t appId = 480;
    // Where steam_api64.dll comes from: the DLL itself, a directory holding it, or a Steamworks SDK root
    // (<root>/redistributable_bin/win64). Empty: next to the executable.
    std::string sdkPath;
    // Dedicated server identity: a server build may be a different Steam application than the client (0 = same as appId).
    std::uint32_t serverAppId = 0;
    std::uint16_t gamePort = 27640, queryPort = 27641;
    std::string serverVersion = "1.0.0";
};

// What is installed and running on this machine, with no DLL loaded and nothing initialized.
struct Detection
{
    bool clientInstalled = false, clientRunning = false, userSignedIn = false;
    std::string clientPath, dllPath, dllProblem;   // dllPath is empty when the SDK DLL cannot be found
};

class Runtime
{
public:
    static Runtime& Instance();

    void Configure(const Settings& settings);
    [[nodiscard]] Settings Configured() const;

    [[nodiscard]] Detection Detect(const std::string& sdkPath = {});   // sdkPath overrides the configured location

    // Client API. Init is idempotent. It returns false with State() "unavailable" or "failed" and LastError() one sentence.
    bool Init();
    void Pump();       // runs Steam callbacks; call once per frame or tick
    void Shutdown();

    // "uninitialized", "ready", "unavailable" (no DLL or no client) or "failed".
    [[nodiscard]] std::string State() const;
    [[nodiscard]] std::string LastError() const;
    [[nodiscard]] std::uint32_t AppId() const;   // the application identity Steam reports, 0 before init
    [[nodiscard]] std::string SteamId() const;   // decimal SteamID64, empty before init
    [[nodiscard]] std::string PersonaName() const;
    [[nodiscard]] bool LoggedOn() const;
    [[nodiscard]] bool OwnsApp(std::uint32_t appId) const;

    // Session tickets: a client creates one and sends it to the server; the server validates it. Tickets are hex text.
    std::string CreateTicket();
    void CancelTicket();

    // Dedicated server API (SteamGameServer): independent of the client API, so a server process needs no Steam client.
    bool ServerInit();   // ports, version and application identity come from Settings
    void ServerShutdown();
    [[nodiscard]] bool ServerReady() const;
    // 0 when Steam accepted the ticket for this SteamID (the final verdict arrives as a "validate" event), otherwise a code:
    // 1 invalid ticket, 2 duplicate, 3 invalid version, 4 wrong game, 5 expired, 99 server not ready or SDK unavailable.
    int ServerValidateTicket(const std::string& steamId, const std::string& ticketHex);
    void ServerEndSession(const std::string& steamId);

    // Events since the last drain, as a JSON array of {"kind","steamId","code","text"}. kinds: connected, connect_failed,
    // disconnected, ticket_ready, validate.
    std::string DrainEvents();

    // Everything the configuration page and Developer API report, as a JSON object.
    [[nodiscard]] std::string StatusJson();

private:
    Runtime() = default;
    struct Impl;
    Impl& impl() const;
    mutable std::mutex mutex_;
};

std::string HexEncode(const unsigned char* data, std::size_t size);
bool HexDecode(const std::string& text, std::vector<unsigned char>& out);
} // namespace ce::steam
