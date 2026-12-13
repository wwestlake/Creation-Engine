#include "SteamProject.h"

namespace ce::steam
{
namespace
{
std::string Pretty(const juce::var& json) { return juce::JSON::toString(json, false).toStdString(); }
}

bool Project::Load(Config& config, std::string& error) const
{
    config = {};
    std::string text;
    if (vfs_->Read(RuntimeConfigPath(codeRoot_), text)) {
        juce::String message;
        if (!FromJson(juce::JSON::parse(juce::String(text)), config, message)) { error = "plugins/steam.config.json: " + message.toStdString(); return false; }
    }
    if (vfs_->Read(ToolingConfigPath(GameRootOf(codeRoot_)), text)) {
        juce::String message;
        if (!FromJson(juce::JSON::parse(juce::String(text)), config, message)) { error = "config/steam-tooling.json: " + message.toStdString(); return false; }
    }
    return true;
}

bool Project::Save(const Config& config, std::string& error)
{
    if (!vfs_->Writable()) { error = "This project is read-only."; return false; }
    const auto runtime = Pretty(RuntimeJson(config));
    std::string existing;
    if (!vfs_->Read(RuntimeConfigPath(codeRoot_), existing) || existing != runtime)
        if (!vfs_->Write(RuntimeConfigPath(codeRoot_), runtime, error)) return false;
    const auto tooling = Pretty(ToolingJson(config));
    if (!vfs_->Read(ToolingConfigPath(GameRootOf(codeRoot_)), existing) || existing != tooling)
        if (!vfs_->Write(ToolingConfigPath(GameRootOf(codeRoot_)), tooling, error)) return false;
    return true;
}

bool Project::Installed() const
{
    for (const auto& [name, text] : PluginFiles()) {
        std::string current;
        if (!vfs_->Read(codeRoot_ + "plugins/" + name, current) || current != text) return false;
    }
    return true;
}

bool Project::Install(std::string& error)
{
    if (!vfs_->Writable()) { error = "This project is read-only."; return false; }
    for (const auto& [name, text] : PluginFiles()) {
        std::string current;
        if (vfs_->Read(codeRoot_ + "plugins/" + name, current) && current == text) continue;
        if (!vfs_->Write(codeRoot_ + "plugins/" + name, text, error)) return false;
    }
    std::string existing;
    if (!vfs_->Read(RuntimeConfigPath(codeRoot_), existing)) return Save(Config{}, error);
    return true;
}
} // namespace ce::steam
