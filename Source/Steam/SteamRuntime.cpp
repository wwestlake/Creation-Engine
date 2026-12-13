#include "SteamRuntime.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace ce::steam
{
namespace
{
std::string Escape(const std::string& value)
{
    std::string out;
    for (const unsigned char c : value) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) { char buffer[8]; std::snprintf(buffer, sizeof buffer, "\\u%04x", c); out += buffer; }
                else out += static_cast<char>(c);
        }
    }
    return out;
}

std::string Quote(const std::string& value) { return "\"" + Escape(value) + "\""; }

#ifdef _WIN32
std::wstring Wide(const std::string& text)
{
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

std::string Narrow(const std::wstring& text)
{
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}

bool RegistryString(HKEY root, const wchar_t* key, const wchar_t* name, std::string& out)
{
    HKEY handle = nullptr;
    if (RegOpenKeyExW(root, key, 0, KEY_READ | KEY_WOW64_32KEY, &handle) != ERROR_SUCCESS
        && RegOpenKeyExW(root, key, 0, KEY_READ, &handle) != ERROR_SUCCESS)
        return false;
    wchar_t buffer[1024] = {};
    DWORD size = sizeof buffer - sizeof(wchar_t), type = 0;
    const auto status = RegQueryValueExW(handle, name, nullptr, &type, reinterpret_cast<BYTE*>(buffer), &size);
    RegCloseKey(handle);
    if (status != ERROR_SUCCESS || type != REG_SZ) return false;
    out = Narrow(buffer);
    return true;
}

bool RegistryNumber(HKEY root, const wchar_t* key, const wchar_t* name, std::uint32_t& out)
{
    HKEY handle = nullptr;
    if (RegOpenKeyExW(root, key, 0, KEY_READ | KEY_WOW64_32KEY, &handle) != ERROR_SUCCESS
        && RegOpenKeyExW(root, key, 0, KEY_READ, &handle) != ERROR_SUCCESS)
        return false;
    DWORD value = 0, size = sizeof value, type = 0;
    const auto status = RegQueryValueExW(handle, name, nullptr, &type, reinterpret_cast<BYTE*>(&value), &size);
    RegCloseKey(handle);
    if (status != ERROR_SUCCESS || type != REG_DWORD) return false;
    out = value;
    return true;
}

bool ProcessRunning(std::uint32_t pid)
{
    if (pid == 0) return false;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process == nullptr) return false;
    DWORD code = 0;
    const bool alive = GetExitCodeProcess(process, &code) && code == STILL_ACTIVE;
    CloseHandle(process);
    return alive;
}

fs::path ExecutableDirectory()
{
    wchar_t buffer[MAX_PATH * 2] = {};
    GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    return fs::path(buffer).parent_path();
}
#endif

// Where steam_api64.dll might be, best first.
std::vector<fs::path> DllCandidates(const std::string& configured)
{
    std::vector<fs::path> out;
#ifdef _WIN32
    if (!configured.empty()) {
        const fs::path path(Wide(configured));
        std::error_code ignored;
        if (fs::is_regular_file(path, ignored)) out.push_back(path);
        else {
            out.push_back(path / L"steam_api64.dll");
            out.push_back(path / L"redistributable_bin" / L"win64" / L"steam_api64.dll");
            out.push_back(path / L"sdk" / L"redistributable_bin" / L"win64" / L"steam_api64.dll");
        }
    }
    out.push_back(ExecutableDirectory() / L"steam_api64.dll");
#else
    (void) configured;
#endif
    return out;
}

// SDK accessor names carry an interface version (SteamAPI_SteamUser_v023, ...). Newest first so a recent DLL gets its own.
template <typename Function>
Function Versioned(void* module, const char* prefix, int* versionOut = nullptr)
{
#ifdef _WIN32
    for (int version = 60; version >= 1; --version) {
        char name[96];
        std::snprintf(name, sizeof name, "%s_v%03d", prefix, version);
        if (auto* address = GetProcAddress(static_cast<HMODULE>(module), name)) {
            if (versionOut != nullptr) *versionOut = version;
            return reinterpret_cast<Function>(address);
        }
    }
#else
    (void) module; (void) prefix; (void) versionOut;
#endif
    return nullptr;
}

template <typename Function>
Function Symbol(void* module, const char* name)
{
#ifdef _WIN32
    return reinterpret_cast<Function>(GetProcAddress(static_cast<HMODULE>(module), name));
#else
    (void) module; (void) name;
    return nullptr;
#endif
}

struct CallbackMessage
{
    std::int32_t user;
    std::int32_t callback;
    std::uint8_t* parameters;
    std::int32_t size;
};

constexpr int kServersConnected = 101, kServerConnectFailure = 102, kServersDisconnected = 103, kValidateAuthTicket = 143,
              kAuthSessionTicketResponse = 163;

using BoolFn = bool (*)();
using VoidFn = void (*)();
using InitFlatFn = int (*)(char* message);
using AccessorFn = void* (*)();
using GetU64Fn = std::uint64_t (*)(void*);
using GetStringFn = const char* (*)(void*);
using GetBoolFn = bool (*)(void*);
using GetU32Fn = std::uint32_t (*)(void*);
using IsSubscribedFn = bool (*)(void*, std::uint32_t);
using GetTicketFn = std::uint32_t (*)(void*, void*, int, std::uint32_t*, const void*);
using CancelTicketFn = void (*)(void*, std::uint32_t);
using PipeFn = std::int32_t (*)();
using DispatchInitFn = void (*)();
using DispatchRunFn = void (*)(std::int32_t);
using DispatchNextFn = bool (*)(std::int32_t, CallbackMessage*);
using DispatchFreeFn = void (*)(std::int32_t);
using ServerInitFlatFn = int (*)(std::uint32_t, std::uint16_t, std::uint16_t, int, const char*, char*);
using ServerInitLegacyFn = bool (*)(std::uint32_t, std::uint16_t, std::uint16_t, std::uint16_t, int, const char*);
using ServerBeginFn = int (*)(void*, const void*, int, std::uint64_t);
using ServerEndFn = void (*)(void*, std::uint64_t);
using ServerLogOnFn = void (*)(void*);
} // namespace

struct Runtime::Impl
{
    Settings settings;
    void* module = nullptr;
    std::string dllPath;
    std::string state = "uninitialized", error;
    bool initialized = false, serverReady = false;
    std::int32_t pipe = 0, serverPipe = 0;
    std::uint32_t appId = 0, ticketHandle = 0;
    std::string steamId, persona;
    std::string events;   // comma separated JSON objects
    bool manualClient = false, manualServer = false;

    BoolFn isRunning = nullptr, restartIfNecessary = nullptr;
    InitFlatFn initFlat = nullptr;
    BoolFn initLegacy = nullptr;   // SteamAPI_Init: SDKs before 1.59 have no InitFlat
    VoidFn shutdown = nullptr, runCallbacks = nullptr;
    PipeFn getPipe = nullptr;
    DispatchInitFn dispatchInit = nullptr;
    DispatchRunFn dispatchRun = nullptr;
    DispatchNextFn dispatchNext = nullptr;
    DispatchFreeFn dispatchFree = nullptr;
    void *user = nullptr, *friends = nullptr, *apps = nullptr, *utils = nullptr, *gameServer = nullptr;
    GetU64Fn getSteamId = nullptr;
    GetStringFn getPersona = nullptr;
    GetBoolFn loggedOn = nullptr;
    GetU32Fn getAppId = nullptr;
    IsSubscribedFn subscribedApp = nullptr;
    GetTicketFn getTicket = nullptr;
    CancelTicketFn cancelTicket = nullptr;
    ServerInitFlatFn serverInitFlat = nullptr;
    ServerInitLegacyFn serverInitLegacy = nullptr;
    VoidFn serverShutdown = nullptr, serverRunCallbacks = nullptr;
    PipeFn serverGetPipe = nullptr;
    ServerBeginFn serverBegin = nullptr;
    ServerEndFn serverEnd = nullptr;
    ServerLogOnFn serverLogOn = nullptr;

    void Event(const std::string& kind, const std::string& id, int code, const std::string& text)
    {
        if (!events.empty()) events += ",";
        events += "{\"kind\":" + Quote(kind) + ",\"steamId\":" + Quote(id) + ",\"code\":" + std::to_string(code) + ",\"text\":" + Quote(text) + "}";
        if (events.size() > 64 * 1024) events.erase(0, events.size() - 32 * 1024);   // bounded: drop the oldest
    }

    bool Load(std::string& problem)
    {
#ifdef _WIN32
        if (module != nullptr) return true;
        std::string tried;
        for (const auto& candidate : DllCandidates(settings.sdkPath)) {
            std::error_code ignored;
            if (!fs::is_regular_file(candidate, ignored)) { tried += (tried.empty() ? "" : "; ") + Narrow(candidate.wstring()); continue; }
            const auto directory = candidate.parent_path().wstring();
            SetDllDirectoryW(directory.c_str());
            module = LoadLibraryExW(candidate.wstring().c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
            SetDllDirectoryW(nullptr);
            if (module == nullptr) { problem = "Could not load " + Narrow(candidate.wstring()) + " (Windows error " + std::to_string(GetLastError()) + ")."; return false; }
            dllPath = Narrow(candidate.wstring());
            break;
        }
        if (module == nullptr) {
            problem = "steam_api64.dll was not found; set the Steamworks SDK location (looked in: " + tried + ").";
            return false;
        }
        isRunning = Symbol<BoolFn>(module, "SteamAPI_IsSteamRunning");
        restartIfNecessary = Symbol<BoolFn>(module, "SteamAPI_RestartAppIfNecessary");
        initFlat = Symbol<InitFlatFn>(module, "SteamAPI_InitFlat");
        initLegacy = Symbol<BoolFn>(module, "SteamAPI_Init");
        shutdown = Symbol<VoidFn>(module, "SteamAPI_Shutdown");
        runCallbacks = Symbol<VoidFn>(module, "SteamAPI_RunCallbacks");
        getPipe = Symbol<PipeFn>(module, "SteamAPI_GetHSteamPipe");
        dispatchInit = Symbol<DispatchInitFn>(module, "SteamAPI_ManualDispatch_Init");
        dispatchRun = Symbol<DispatchRunFn>(module, "SteamAPI_ManualDispatch_RunFrame");
        dispatchNext = Symbol<DispatchNextFn>(module, "SteamAPI_ManualDispatch_GetNextCallback");
        dispatchFree = Symbol<DispatchFreeFn>(module, "SteamAPI_ManualDispatch_FreeLastCallback");
        getSteamId = Symbol<GetU64Fn>(module, "SteamAPI_ISteamUser_GetSteamID");
        loggedOn = Symbol<GetBoolFn>(module, "SteamAPI_ISteamUser_BLoggedOn");
        getTicket = Symbol<GetTicketFn>(module, "SteamAPI_ISteamUser_GetAuthSessionTicket");
        cancelTicket = Symbol<CancelTicketFn>(module, "SteamAPI_ISteamUser_CancelAuthTicket");
        getPersona = Symbol<GetStringFn>(module, "SteamAPI_ISteamFriends_GetPersonaName");
        getAppId = Symbol<GetU32Fn>(module, "SteamAPI_ISteamUtils_GetAppID");
        subscribedApp = Symbol<IsSubscribedFn>(module, "SteamAPI_ISteamApps_BIsSubscribedApp");
        serverInitFlat = Symbol<ServerInitFlatFn>(module, "SteamGameServer_InitFlat");
        serverInitLegacy = Symbol<ServerInitLegacyFn>(module, "SteamGameServer_Init");
        serverShutdown = Symbol<VoidFn>(module, "SteamGameServer_Shutdown");
        serverRunCallbacks = Symbol<VoidFn>(module, "SteamGameServer_RunCallbacks");
        serverGetPipe = Symbol<PipeFn>(module, "SteamGameServer_GetHSteamPipe");
        serverBegin = Symbol<ServerBeginFn>(module, "SteamAPI_ISteamGameServer_BeginAuthSession");
        serverEnd = Symbol<ServerEndFn>(module, "SteamAPI_ISteamGameServer_EndAuthSession");
        serverLogOn = Symbol<ServerLogOnFn>(module, "SteamAPI_ISteamGameServer_LogOnAnonymous");
        if ((initFlat == nullptr && initLegacy == nullptr) || shutdown == nullptr || getSteamId == nullptr) {
            problem = "This steam_api64.dll does not export the Steamworks flat API (SteamAPI_InitFlat / SteamAPI_ISteamUser_GetSteamID); use a current Steamworks SDK.";
            FreeLibrary(static_cast<HMODULE>(module));
            module = nullptr;
            return false;
        }
        return true;
#else
        problem = "Steam integration is available on Windows only.";
        return false;
#endif
    }

    void Dispatch(std::int32_t channel)
    {
        if (dispatchRun == nullptr || dispatchNext == nullptr || dispatchFree == nullptr || channel == 0) return;
        dispatchRun(channel);
        CallbackMessage message{};
        while (dispatchNext(channel, &message)) {
            const auto* data = message.parameters;
            switch (message.callback) {
                case kServersConnected: Event("connected", steamId, 0, "Connected to Steam."); break;
                case kServerConnectFailure: {
                    const int result = message.size >= 4 ? *reinterpret_cast<const std::int32_t*>(data) : 0;
                    Event("connect_failed", steamId, result, "Could not connect to Steam.");
                    break;
                }
                case kServersDisconnected: {
                    const int result = message.size >= 4 ? *reinterpret_cast<const std::int32_t*>(data) : 0;
                    Event("disconnected", steamId, result, "Disconnected from Steam.");
                    break;
                }
                case kAuthSessionTicketResponse: {
                    const int result = message.size >= 8 ? *reinterpret_cast<const std::int32_t*>(data + 4) : 0;
                    Event("ticket_ready", steamId, result, result == 1 ? "Ticket ready." : "Ticket was not issued.");
                    break;
                }
                case kValidateAuthTicket: {
                    std::uint64_t id = 0;
                    std::int32_t response = 99;
                    if (message.size >= 12) { std::memcpy(&id, data, 8); std::memcpy(&response, data + 8, 4); }
                    Event("validate", std::to_string(id), response, response == 0 ? "Ticket accepted." : "Ticket rejected.");
                    break;
                }
                default: break;
            }
            dispatchFree(channel);
        }
    }
};

Runtime& Runtime::Instance()
{
    static Runtime instance;
    return instance;
}

Runtime::Impl& Runtime::impl() const
{
    static Impl state;
    return state;
}

void Runtime::Configure(const Settings& settings)
{
    std::lock_guard lock(mutex_);
    auto& s = impl();
    // Changing the identity after Steam started would have no effect; keep the running one.
    if (!s.initialized && !s.serverReady) s.settings = settings;
}

Settings Runtime::Configured() const
{
    std::lock_guard lock(mutex_);
    return impl().settings;
}

Detection Runtime::Detect(const std::string& sdkOverride)
{
    std::lock_guard lock(mutex_);
    Detection result;
#ifdef _WIN32
    std::string path;
    if (RegistryString(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", path)) {
        result.clientInstalled = true;
        std::replace(path.begin(), path.end(), '/', '\\');
        result.clientPath = path;
    } else if (RegistryString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Valve\\Steam", L"InstallPath", path)) {
        result.clientInstalled = true;
        result.clientPath = path;
    }
    std::uint32_t pid = 0, user = 0;
    if (RegistryNumber(HKEY_CURRENT_USER, L"Software\\Valve\\Steam\\ActiveProcess", L"pid", pid)) result.clientRunning = ProcessRunning(pid);
    if (result.clientRunning && RegistryNumber(HKEY_CURRENT_USER, L"Software\\Valve\\Steam\\ActiveProcess", L"ActiveUser", user))
        result.userSignedIn = user != 0;
    auto& s = impl();
    const auto sdkPath = sdkOverride.empty() ? s.settings.sdkPath : sdkOverride;
    for (const auto& candidate : DllCandidates(sdkPath)) {
        std::error_code ignored;
        if (fs::is_regular_file(candidate, ignored)) { result.dllPath = Narrow(candidate.wstring()); break; }
    }
    if (result.dllPath.empty())
        result.dllProblem = sdkPath.empty() ? "Set the Steamworks SDK location." : "steam_api64.dll was not found at the configured SDK location.";
#else
    result.dllProblem = "Steam integration is available on Windows only.";
#endif
    return result;
}

bool Runtime::Init()
{
    std::lock_guard lock(mutex_);
    auto& s = impl();
    if (s.initialized) return true;
    s.error.clear();
    if (!s.settings.enabled) { s.state = "unavailable"; s.error = "The Steam plugin is not enabled for this game."; return false; }
    std::string problem;
    if (!s.Load(problem)) { s.state = "unavailable"; s.error = problem; return false; }
#ifdef _WIN32
    // Steam learns which application this is from the environment (and steam_appid.txt) before the API starts.
    const auto id = std::to_string(s.settings.appId);
    SetEnvironmentVariableA("SteamAppId", id.c_str());
    SetEnvironmentVariableA("SteamGameId", id.c_str());
#endif
    char message[1024] = {};
    // Results: 0 ok, 1 failed, 2 no Steam client (the legacy entry point only says true or false).
    const int result = s.initFlat != nullptr ? s.initFlat(message) : (s.initLegacy() ? 0 : (s.isRunning != nullptr && !s.isRunning() ? 2 : 1));
    if (result != 0) {
        s.state = result == 2 ? "unavailable" : "failed";
        s.error = result == 2 ? "The Steam client is not running or no user is signed in." : (message[0] != '\0' ? std::string(message) : "Steamworks failed to initialize.");
        return false;
    }
    s.user = s.friends = s.apps = s.utils = nullptr;
    if (auto accessor = Versioned<AccessorFn>(s.module, "SteamAPI_SteamUser")) s.user = accessor();
    if (auto accessor = Versioned<AccessorFn>(s.module, "SteamAPI_SteamFriends")) s.friends = accessor();
    if (auto accessor = Versioned<AccessorFn>(s.module, "SteamAPI_SteamApps")) s.apps = accessor();
    if (auto accessor = Versioned<AccessorFn>(s.module, "SteamAPI_SteamUtils")) s.utils = accessor();
    if (s.user == nullptr) {
        if (s.shutdown) s.shutdown();
        s.state = "failed";
        s.error = "Steamworks started but its user interface is unavailable.";
        return false;
    }
    s.steamId = std::to_string(s.getSteamId(s.user));
    s.persona = (s.getPersona != nullptr && s.friends != nullptr) ? std::string(s.getPersona(s.friends) ? s.getPersona(s.friends) : "") : "";
    s.appId = (s.getAppId != nullptr && s.utils != nullptr) ? s.getAppId(s.utils) : s.settings.appId;
    if (s.dispatchInit != nullptr && s.dispatchRun != nullptr && s.dispatchNext != nullptr && s.dispatchFree != nullptr && s.getPipe != nullptr) {
        s.dispatchInit();
        s.pipe = s.getPipe();
        s.manualClient = true;
    }
    s.initialized = true;
    s.state = "ready";
    return true;
}

void Runtime::Pump()
{
    std::lock_guard lock(mutex_);
    auto& s = impl();
    if (s.initialized) {
        if (s.manualClient) s.Dispatch(s.pipe);
        else if (s.runCallbacks != nullptr) s.runCallbacks();
    }
    if (s.serverReady) {
        if (s.manualServer) s.Dispatch(s.serverPipe);
        else if (s.serverRunCallbacks != nullptr) s.serverRunCallbacks();
    }
}

void Runtime::Shutdown()
{
    std::lock_guard lock(mutex_);
    auto& s = impl();
    if (s.initialized && s.shutdown != nullptr) s.shutdown();
    s.initialized = false;
    s.manualClient = false;
    s.pipe = 0;
    s.ticketHandle = 0;
    s.steamId.clear();
    s.persona.clear();
    s.appId = 0;
    s.state = "uninitialized";
}

std::string Runtime::State() const { std::lock_guard lock(mutex_); return impl().state; }
std::string Runtime::LastError() const { std::lock_guard lock(mutex_); return impl().error; }
std::uint32_t Runtime::AppId() const { std::lock_guard lock(mutex_); return impl().appId; }
std::string Runtime::SteamId() const { std::lock_guard lock(mutex_); return impl().steamId; }
std::string Runtime::PersonaName() const { std::lock_guard lock(mutex_); return impl().persona; }

bool Runtime::LoggedOn() const
{
    std::lock_guard lock(mutex_);
    const auto& s = impl();
    return s.initialized && s.loggedOn != nullptr && s.user != nullptr && s.loggedOn(s.user);
}

bool Runtime::OwnsApp(std::uint32_t appId) const
{
    std::lock_guard lock(mutex_);
    const auto& s = impl();
    return s.initialized && s.subscribedApp != nullptr && s.apps != nullptr && s.subscribedApp(s.apps, appId);
}

std::string Runtime::CreateTicket()
{
    std::lock_guard lock(mutex_);
    auto& s = impl();
    if (!s.initialized || s.getTicket == nullptr || s.user == nullptr) { s.error = "Steam is not initialized."; return {}; }
    if (s.ticketHandle != 0 && s.cancelTicket != nullptr) s.cancelTicket(s.user, s.ticketHandle);
    std::vector<unsigned char> buffer(1024);
    std::uint32_t size = 0;
    s.ticketHandle = s.getTicket(s.user, buffer.data(), static_cast<int>(buffer.size()), &size, nullptr);
    if (s.ticketHandle == 0 || size == 0 || size > buffer.size()) { s.ticketHandle = 0; s.error = "Steam did not issue a ticket."; return {}; }
    return HexEncode(buffer.data(), size);
}

void Runtime::CancelTicket()
{
    std::lock_guard lock(mutex_);
    auto& s = impl();
    if (s.ticketHandle != 0 && s.cancelTicket != nullptr && s.user != nullptr) s.cancelTicket(s.user, s.ticketHandle);
    s.ticketHandle = 0;
}

bool Runtime::ServerInit()
{
    std::lock_guard lock(mutex_);
    auto& s = impl();
    if (s.serverReady) return true;
    s.error.clear();
    // One process is a Steam client or a dedicated server, not both; a listen/local host keeps the player's own identity.
    if (!s.settings.enabled) { s.error = "The Steam plugin is not enabled for this game."; return false; }
    if (s.initialized) { s.error = "This process already runs the Steam client API; the game server API is for dedicated servers."; return false; }
    std::string problem;
    if (!s.Load(problem)) { s.error = problem; return false; }
#ifdef _WIN32
    const auto id = std::to_string(s.settings.serverAppId != 0 ? s.settings.serverAppId : s.settings.appId);
    SetEnvironmentVariableA("SteamAppId", id.c_str());
    SetEnvironmentVariableA("SteamGameId", id.c_str());
#endif
    const auto gamePort = s.settings.gamePort, queryPort = s.settings.queryPort;
    const auto& version = s.settings.serverVersion;
    constexpr int kAuthentication = 2;   // eServerModeAuthentication: players are verified, no public server-browser listing
    bool started = false;
    if (s.serverInitFlat != nullptr) {
        char message[1024] = {};
        started = s.serverInitFlat(0, gamePort, queryPort, kAuthentication, version.c_str(), message) == 0;
        if (!started) s.error = message[0] != '\0' ? std::string(message) : "Steam game server failed to initialize.";
    } else if (s.serverInitLegacy != nullptr) {
        started = s.serverInitLegacy(0, 0, gamePort, queryPort, kAuthentication, version.c_str());
        if (!started) s.error = "Steam game server failed to initialize.";
    } else {
        s.error = "This steam_api64.dll has no game server API.";
    }
    if (!started) return false;
    if (auto accessor = Versioned<AccessorFn>(s.module, "SteamAPI_SteamGameServer")) s.gameServer = accessor();
    if (s.gameServer == nullptr) { if (s.serverShutdown) s.serverShutdown(); s.error = "Steam game server interface is unavailable."; return false; }
    if (s.serverLogOn != nullptr) s.serverLogOn(s.gameServer);
    if (s.dispatchInit != nullptr && s.serverGetPipe != nullptr && s.dispatchRun != nullptr && s.dispatchNext != nullptr && s.dispatchFree != nullptr) {
        s.dispatchInit();
        s.serverPipe = s.serverGetPipe();
        s.manualServer = s.serverPipe != 0;
    }
    s.serverReady = true;
    return true;
}

void Runtime::ServerShutdown()
{
    std::lock_guard lock(mutex_);
    auto& s = impl();
    if (s.serverReady && s.serverShutdown != nullptr) s.serverShutdown();
    s.serverReady = false;
    s.manualServer = false;
    s.serverPipe = 0;
    s.gameServer = nullptr;
}

bool Runtime::ServerReady() const { std::lock_guard lock(mutex_); return impl().serverReady; }

int Runtime::ServerValidateTicket(const std::string& steamId, const std::string& ticketHex)
{
    std::lock_guard lock(mutex_);
    auto& s = impl();
    if (!s.serverReady || s.serverBegin == nullptr || s.gameServer == nullptr) return 99;
    std::vector<unsigned char> ticket;
    if (!HexDecode(ticketHex, ticket) || ticket.empty()) return 1;
    char* end = nullptr;
    const auto id = std::strtoull(steamId.c_str(), &end, 10);
    if (id == 0 || end == steamId.c_str()) return 1;
    return s.serverBegin(s.gameServer, ticket.data(), static_cast<int>(ticket.size()), id);
}

void Runtime::ServerEndSession(const std::string& steamId)
{
    std::lock_guard lock(mutex_);
    auto& s = impl();
    if (!s.serverReady || s.serverEnd == nullptr || s.gameServer == nullptr) return;
    const auto id = std::strtoull(steamId.c_str(), nullptr, 10);
    if (id != 0) s.serverEnd(s.gameServer, id);
}

std::string Runtime::DrainEvents()
{
    std::lock_guard lock(mutex_);
    auto& s = impl();
    std::string out = "[" + s.events + "]";
    s.events.clear();
    return out;
}

std::string Runtime::StatusJson()
{
    const auto detection = Detect();
    std::lock_guard lock(mutex_);
    const auto& s = impl();
    std::string json = "{";
    json += "\"mode\":" + Quote(s.settings.mode);
    json += ",\"configuredAppId\":" + std::to_string(s.settings.appId);
    json += ",\"state\":" + Quote(s.state);
    json += ",\"error\":" + Quote(s.error);
    json += std::string(",\"clientInstalled\":") + (detection.clientInstalled ? "true" : "false");
    json += std::string(",\"clientRunning\":") + (detection.clientRunning ? "true" : "false");
    json += std::string(",\"userSignedIn\":") + (detection.userSignedIn ? "true" : "false");
    json += ",\"clientPath\":" + Quote(detection.clientPath);
    json += ",\"sdkDll\":" + Quote(detection.dllPath);
    json += ",\"sdkProblem\":" + Quote(detection.dllProblem);
    json += std::string(",\"initialized\":") + (s.initialized ? "true" : "false");
    json += ",\"appId\":" + std::to_string(s.appId);
    json += ",\"steamId\":" + Quote(s.steamId);
    json += ",\"displayName\":" + Quote(s.persona);
    json += std::string(",\"serverReady\":") + (s.serverReady ? "true" : "false");
    json += "}";
    return json;
}

std::string HexEncode(const unsigned char* data, std::size_t size)
{
    static const char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(size * 2);
    for (std::size_t i = 0; i < size; ++i) { out += digits[data[i] >> 4]; out += digits[data[i] & 15]; }
    return out;
}

bool HexDecode(const std::string& text, std::vector<unsigned char>& out)
{
    out.clear();
    if (text.size() % 2 != 0 || text.size() > 8192) return false;
    const auto value = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < text.size(); i += 2) {
        const int high = value(text[i]), low = value(text[i + 1]);
        if (high < 0 || low < 0) return false;
        out.push_back(static_cast<unsigned char>(high * 16 + low));
    }
    return true;
}
} // namespace ce::steam
