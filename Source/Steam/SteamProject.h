#pragma once

#include <memory>
#include <string>

#include "GameData/GameDataHost.h"
#include "SteamConfig.h"

namespace ce::steam
{
// A game's Steam files in its VFS project (see SteamConfig.h for where they live and why they are two files).
class Project
{
public:
    Project(std::shared_ptr<gamedata::GameDataVfs> vfs, std::string codeRoot) : vfs_(std::move(vfs)), codeRoot_(std::move(codeRoot)) {}

    // Defaults (disabled, development) when nothing is saved yet. False only when a saved file is damaged.
    bool Load(Config& config, std::string& error) const;
    // Writes the runtime and tooling files. The runtime file is written only when it changed, so repeated saves do not churn the project.
    bool Save(const Config& config, std::string& error);
    // Are the plugin descriptors and modules present and current?
    [[nodiscard]] bool Installed() const;
    // Writes the plugin files under the code root. Idempotent. Also writes the runtime config if none exists.
    bool Install(std::string& error);
    [[nodiscard]] const std::string& CodeRoot() const { return codeRoot_; }

private:
    std::shared_ptr<gamedata::GameDataVfs> vfs_;
    std::string codeRoot_;
};
} // namespace ce::steam
