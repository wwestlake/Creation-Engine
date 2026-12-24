#include "SteamBridgeImpl.h"

#include "SteamRuntime.h"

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
    bool initialised_ = false;
    [[nodiscard]] bool Reachable() const { return settings_.test.state != "unavailable"; }

public:
    explicit TestBridge(Settings settings) : settings_(std::move(settings)) {}
    std::string Mode() override { return settings_.mode; }
    std::int64_t ConfiguredAppId() override { return static_cast<std::int64_t>(settings_.appId); }
    std::string Status() override
    {
        return std::string("{\"mode\":\"") + settings_.mode + "\",\"state\":\"" + State() + "\",\"testEntitlement\":\"" + settings_.test.state + "\"}";
    }
    bool Init() override { initialised_ = Reachable(); return initialised_; }
    void Pump() override {}
    void Shutdown() override { initialised_ = false; }
    std::string State() override { return !Reachable() ? "unavailable" : (initialised_ ? "ready" : "uninitialized"); }
    std::string Error() override { return Reachable() ? std::string() : "Steam is not available (test configuration)."; }
    std::int64_t AppId() override { return initialised_ ? static_cast<std::int64_t>(settings_.appId) : 0; }
    std::string UserId() override { return initialised_ ? settings_.test.steamId : std::string(); }
    std::string UserName() override { return initialised_ ? settings_.test.displayName : std::string(); }
    bool LoggedOn() override { return initialised_; }
    bool OwnsApp(std::int64_t appId) override { return initialised_ && settings_.test.state == "owned" && appId == static_cast<std::int64_t>(settings_.appId); }
    std::string TicketCreate() override { return {}; }
    void TicketCancel() override {}
    std::string Events() override { return "[]"; }
    bool ServerInit() override { return false; }
    bool ServerReady() override { return false; }
    std::int64_t ServerValidate(const std::string&, const std::string&) override { return 99; }
    void ServerEnd(const std::string&) override {}
    void ServerShutdown() override {}
};
} // namespace

std::shared_ptr<frust::SteamBridge> MakeSteamBridge()
{
    if (const auto settings = Runtime::Instance().Configured(); settings.test.Active() && settings.mode != "production")
        return std::make_shared<TestBridge>(settings);
    return std::make_shared<RuntimeBridge>();
}
} // namespace ce::steam
