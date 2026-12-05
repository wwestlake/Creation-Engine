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
} // namespace

std::shared_ptr<frust::SteamBridge> MakeSteamBridge() { return std::make_shared<RuntimeBridge>(); }
} // namespace ce::steam
