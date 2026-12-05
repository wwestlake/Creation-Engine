#pragma once

#include "DeveloperApi.h"
#include "Steam/SteamService.h"

#include <functional>
#include <memory>
#include <mutex>

namespace ce::developer
{
// The Steam integration plugin over the Developer API: discovery, configuration, status, launch, production build preparation and
// upload. The commands start long work and return an operation id; poll steam.operation.
enum class SteamAction {
    status, configGet, configSet, pluginEnable, secretSet, secretClear, validate, launch, buildPrepare, buildUpload, operation, operationCancel
};

using SteamServiceProvider = std::function<std::shared_ptr<steam::Service>()>;

class SteamCommands {
public:
    explicit SteamCommands(Limits limits) : limits_(limits) {}
    void SetProvider(SteamServiceProvider provider);
    [[nodiscard]] bool Available() const;
    Value Execute(SteamAction action, Access access, const Value& arguments);
    [[nodiscard]] static Value Parameters(SteamAction action);
    [[nodiscard]] static const char* Describe(SteamAction action);

private:
    Limits limits_;
    SteamServiceProvider provider_;
    mutable std::mutex mutex_;
};
} // namespace ce::developer
