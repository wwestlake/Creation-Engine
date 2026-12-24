#include "SteamBridgeImpl.h"

#include "SteamRuntime.h"
#include <atomic>

namespace ce::steam
{
namespace
{
class RuntimeBridge final : public frust::SteamBridge
{
    static Runtime& R() { return Runtime::Instance(); }

public:
    std::string Mode() override { return R().Configured().mode; }
    std::int64_t ConfiguredAppId() override { return static_cast<std::int64_t>(R().Configured().appId); }
    std::string Status() override { return R().StatusJson(); }
    bool Init() override { return R().Init(); }
    void Pump() override { R().Pump(); }
    void Shutdown() override { R().Shutdown(); }
    std::string State() override { return R().State(); }
    std::string Error() override { return R().LastError(); }
    std::int64_t AppId() override { return static_cast<std::int64_t>(R().AppId()); }
    std::string UserId() override { return R().SteamId(); }
    std::string UserName() override { return R().PersonaName(); }
    bool LoggedOn() override { return R().LoggedOn(); }
    bool OwnsApp(std::int64_t appId) override { return appId > 0 && appId <= 0xffffffffLL && R().OwnsApp(static_cast<std::uint32_t>(appId)); }
    std::string TicketCreate() override { return R().CreateTicket(); }
    void TicketCancel() override { R().CancelTicket(); }
    std::string Events() override { return R().DrainEvents(); }
    bool ServerInit() override { return R().ServerInit(); }
    bool ServerReady() override { return R().ServerReady(); }
    std::int64_t ServerValidate(const std::string& steamId, const std::string& ticket) override { return R().ServerValidateTicket(steamId, ticket); }
    void ServerEnd(const std::string& steamId) override { R().ServerEndSession(steamId); }
    void ServerShutdown() override { R().ServerShutdown(); }
};

// The development-only stand-in selected by a configured TestEntitlement (SteamRuntime.h): the player is signed in and owns the game,
// is signed in without owning it, or Steam is unavailable. Nothing is loaded or initialised, and it never reports a ticket the
// server could accept.
class TestBridge final : public frust::SteamBridge
{
    Settings settings_;
    // One test session per process, like the real Runtime: a host's client plugin starts it and the server plugins in the same
    // process read it through their own bridge object.
    // Each bridge that initialised the session counts once, so a server plugin ending its own use of Steam (a world stopping, a
    // scene changing) does not take the session away from the client plugin that is still using it.
    static std::atomic<int>& Sessions() { static std::atomic<int> value{0}; return value; }
    static bool Initialised() { return Sessions().load() > 0; }
    bool holding_ = false;
    [[nodiscard]] bool Reachable() const { return settings_.test.state != "unavailable"; }

public:
    explicit TestBridge(Settings settings) : settings_(std::move(settings)) {}
    std::string Mode() override { return settings_.mode; }
    std::int64_t ConfiguredAppId() override { return static_cast<std::int64_t>(settings_.appId); }
    std::string Status() override
    {
        return std::string("{\"mode\":\"") + settings_.mode + "\",\"state\":\"" + State() + "\",\"testEntitlement\":\"" + settings_.test.state + "\"}";
    }
    bool Init() override
    {
        if (Reachable() && !holding_) { holding_ = true; ++Sessions(); }
        return Initialised();
    }
    ~TestBridge() override { Shutdown(); }
    void Pump() override {}
    void Shutdown() override
    {
        if (holding_) { holding_ = false; --Sessions(); }
    }
    std::string State() override { return !Reachable() ? "unavailable" : (Initialised() ? "ready" : "uninitialized"); }
    std::string Error() override { return Reachable() ? std::string() : "Steam is not available (test configuration)."; }
    std::int64_t AppId() override { return Initialised() ? static_cast<std::int64_t>(settings_.appId) : 0; }
    std::string UserId() override { return Initialised() ? settings_.test.steamId : std::string(); }
    std::string UserName() override { return Initialised() ? settings_.test.displayName : std::string(); }
    bool LoggedOn() override { return Initialised(); }
    bool OwnsApp(std::int64_t appId) override { return Initialised() && settings_.test.state == "owned" && appId == static_cast<std::int64_t>(settings_.appId); }
    std::string TicketCreate() override { return {}; }
    void TicketCancel() override {}
    std::string Events() override { return "[]"; }
    bool ServerInit() override { return false; }
    bool ServerReady() override { return false; }
    std::int64_t ServerValidate(const std::string&, const std::string&) override { return 99; }
    void ServerEnd(const std::string&) override {}
    void ServerShutdown() override {}
};

// A host installs its bridge before the client plugins configure the runtime, so the choice between the real Steam layer and a
// configured test entitlement is made on every call, from the runtime's current settings.
class SelectingBridge final : public frust::SteamBridge
{
    RuntimeBridge real_;
    std::unique_ptr<TestBridge> test_;
    std::string testKey_;

    frust::SteamBridge& Pick()
    {
        const auto settings = Runtime::Instance().Configured();
        if (!settings.test.Active() || settings.mode == "production") { test_.reset(); testKey_.clear(); return real_; }
        const auto key = settings.test.state + "|" + settings.test.steamId + "|" + settings.test.displayName + "|" + std::to_string(settings.appId);
        if (!test_ || key != testKey_) { test_ = std::make_unique<TestBridge>(settings); testKey_ = key; }
        return *test_;
    }

public:
    std::string Mode() override { return Pick().Mode(); }
    std::int64_t ConfiguredAppId() override { return Pick().ConfiguredAppId(); }
    std::string Status() override { return Pick().Status(); }
    bool Init() override { return Pick().Init(); }
    void Pump() override { Pick().Pump(); }
    void Shutdown() override { Pick().Shutdown(); }
    std::string State() override { return Pick().State(); }
    std::string Error() override { return Pick().Error(); }
    std::int64_t AppId() override { return Pick().AppId(); }
    std::string UserId() override { return Pick().UserId(); }
    std::string UserName() override { return Pick().UserName(); }
    bool LoggedOn() override { return Pick().LoggedOn(); }
    bool OwnsApp(std::int64_t appId) override { return Pick().OwnsApp(appId); }
    std::string TicketCreate() override { return Pick().TicketCreate(); }
    void TicketCancel() override { Pick().TicketCancel(); }
    std::string Events() override { return Pick().Events(); }
    bool ServerInit() override { return Pick().ServerInit(); }
    bool ServerReady() override { return Pick().ServerReady(); }
    std::int64_t ServerValidate(const std::string& steamId, const std::string& ticket) override { return Pick().ServerValidate(steamId, ticket); }
    void ServerEnd(const std::string& steamId) override { Pick().ServerEnd(steamId); }
    void ServerShutdown() override { Pick().ServerShutdown(); }
};
} // namespace

std::shared_ptr<frust::SteamBridge> MakeSteamBridge() { return std::make_shared<SelectingBridge>(); }
} // namespace ce::steam
