// Runs a game's entitlement plugin against a fake Steam bridge: the three outcomes (owned, signed in without the
// application, Steam unavailable) with no Steam client. argv[1] is the plugin's .frust source.
#include "Frust/EngineFrustHost.h"
#include "Frust/SteamBridge.h"
#include "engine/core_components.h"
#include "engine/world.h"

#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>
#include <string>

namespace
{
class FakeSteam final : public ce::frust::SteamBridge
{
public:
    FakeSteam(bool loggedOn, bool owns) : loggedOn_(loggedOn), owns_(owns) {}
    std::string Mode() override { return "development"; }
    std::int64_t ConfiguredAppId() override { return 480; }
    std::string Status() override { return "{}"; }
    bool Init() override { return true; }
    void Pump() override {}
    void Shutdown() override {}
    std::string State() override { return loggedOn_ ? "ready" : "unavailable"; }
    std::string Error() override { return loggedOn_ ? "" : "Steam is not running"; }
    std::int64_t AppId() override { return 480; }
    std::string UserId() override { return loggedOn_ ? "76561190000000001" : ""; }
    std::string UserName() override { return loggedOn_ ? "tester" : ""; }
    bool LoggedOn() override { return loggedOn_; }
    bool OwnsApp(std::int64_t appId) override { return owns_ && appId == 480; }
    std::string TicketCreate() override { return {}; }
    void TicketCancel() override {}
    std::string Events() override { return "[]"; }
    bool ServerInit() override { return false; }
    bool ServerReady() override { return false; }
    std::int64_t ServerValidate(const std::string&, const std::string&) override { return 0; }
    void ServerEnd(const std::string&) override {}
    void ServerShutdown() override {}
private:
    bool loggedOn_;
    bool owns_;
};

bool Run(const std::string& source, bool loggedOn, bool owns, std::int64_t expected)
{
    ce::engine::World world;
    ce::frust::EngineFrustHost host(world);
    std::map<std::string, std::int64_t> published;
    ce::frust::EngineFrustHost::GameplayBindings gameplay;
    gameplay.read = [](const std::string&) { return std::int64_t{0}; };
    gameplay.write = [&published](const std::string& key, std::int64_t value, bool) { published[key] = value; return true; };
    host.setGameplayBindings(std::move(gameplay));
    host.setSteamBridge(std::make_shared<FakeSteam>(loggedOn, owns));
    std::string error;
    if (!host.loadGamePlugin("portals", source, [](const std::string&, std::string&) { return false; }, error)) {
        std::cerr << "plugin did not load: " << error << '\n';
        return false;
    }
    host.beginPlay(0);
    host.tick(60);
    const auto found = published.find("sf_ent_code");
    if (found == published.end() || found->second != expected) {
        std::cerr << "entitlement code " << (found == published.end() ? -1 : found->second) << ", expected " << expected << '\n';
        return false;
    }
    return true;
}
}

int main(int argc, char** argv)
{
    if (argc < 2) { std::cerr << "usage: SteamEntitlementSmoke <plugin.frust>\n"; return 2; }
    std::ifstream in(argv[1], std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    const auto source = text.str();
    if (source.empty()) { std::cerr << "plugin source missing\n"; return 2; }
    const bool ok = Run(source, true, true, 1) && Run(source, true, false, 2) && Run(source, false, false, 3);
    if (!ok) return 1;
    std::cout << "Steam entitlement outcomes (owned, not owned, unavailable) passed.\n";
    return 0;
}
