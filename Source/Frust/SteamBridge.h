#pragma once

#include <cstdint>
#include <string>

namespace ce::frust
{
// What an FRust script can do with Steam (engine_steam_* host functions). Plain types only, so the FRust host needs no Steamworks
// knowledge and a game that never enables Steam links none of it; the implementation is steam::Runtime (Steam/SteamBridgeImpl.h).
class SteamBridge
{
public:
    virtual ~SteamBridge() = default;
    virtual std::string Mode() = 0;
    virtual std::int64_t ConfiguredAppId() = 0;
    virtual std::string Status() = 0;    // JSON
    virtual bool Init() = 0;
    virtual void Pump() = 0;
    virtual void Shutdown() = 0;
    virtual std::string State() = 0;
    virtual std::string Error() = 0;
    virtual std::int64_t AppId() = 0;
    virtual std::string UserId() = 0;
    virtual std::string UserName() = 0;
    virtual bool LoggedOn() = 0;
    virtual bool OwnsApp(std::int64_t appId) = 0;
    virtual std::string TicketCreate() = 0;
    virtual void TicketCancel() = 0;
    virtual std::string Events() = 0;    // JSON array, drained
    virtual bool ServerInit() = 0;
    virtual bool ServerReady() = 0;
    virtual std::int64_t ServerValidate(const std::string& steamId, const std::string& ticket) = 0;
    virtual void ServerEnd(const std::string& steamId) = 0;
    virtual void ServerShutdown() = 0;
};
} // namespace ce::frust
