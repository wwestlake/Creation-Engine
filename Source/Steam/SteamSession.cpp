#include "SteamSession.h"

#include <fstream>

namespace ce::steam
{
bool LoadRuntimeConfig(const ReadText& read, const std::string& codeRoot, Config& config, std::string& error)
{
    std::string text;
    if (!read || !read(RuntimeConfigPath(codeRoot), text)) return false;
    juce::String message;
    if (!FromJson(juce::JSON::parse(juce::String(text)), config, message)) { error = message.toStdString(); return false; }
    return config.enabled;
}

bool Session::Start(const ReadText& read, const std::string& codeRoot, const std::string& statusFile, const std::string& sdkOverride)
{
    Stop();
    Config config;
    std::string error;
    if (!LoadRuntimeConfig(read, codeRoot, config, error)) return false;
    auto settings = config.RuntimeSettings();
    if (!sdkOverride.empty()) settings.sdkPath = sdkOverride;
    else if (const auto env = juce::SystemStats::getEnvironmentVariable("DJEHUTI_STEAM_SDK", {}); env.isNotEmpty()) settings.sdkPath = env.toStdString();
    auto& runtime = Runtime::Instance();
    runtime.Configure(settings);
    statusFile_ = statusFile;
    active_ = true;
    if (!runtime.Init()) juce::Logger::writeToLog("Steam: " + juce::String(runtime.LastError()));
    else juce::Logger::writeToLog("Steam: ready as " + juce::String(runtime.PersonaName()) + " (" + juce::String(runtime.SteamId()) + "), app " + juce::String(runtime.AppId()));
    lastState_.clear();
    WriteStatus();
    return true;
}

void Session::Pump()
{
    if (!active_) return;
    Runtime::Instance().Pump();
    if (Runtime::Instance().State() != lastState_) WriteStatus();
}

void Session::Stop()
{
    if (!active_) return;
    Runtime::Instance().Shutdown();
    active_ = false;
}

void Session::WriteStatus()
{
    lastState_ = Runtime::Instance().State();
    if (statusFile_.empty()) return;
    std::ofstream file(statusFile_, std::ios::binary | std::ios::trunc);
    file << Runtime::Instance().StatusJson();
}
} // namespace ce::steam
