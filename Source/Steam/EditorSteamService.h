#pragma once

#include <atomic>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <thread>

#include "Deployment/Exporter.h"
#include "GameData/GameDataHost.h"
#include "Steam/SteamConfig.h"
#include "Steam/SteamSecrets.h"
#include "Steam/SteamService.h"

namespace ce::steam
{
// The editor's Steam integration for the open game (steam::Service): configuration and plugin installation in the project,
// development launch, production build preparation and SteamPipe upload. Long work runs in background operations.
class EditorSteamService final : public Service
{
public:
    struct Game
    {
        creation::assets::ProjectSession session;
        project::GameDocumentInfo game;
        [[nodiscard]] bool valid() const { return session.isValid() && game.id.isNotEmpty(); }
    };
    struct Environment
    {
        std::function<Game()> current;   // the game open in the editor now (called on any thread)
        juce::File workRoot;             // generated exports, scripts and logs; on a non-system drive
        juce::File secretsDirectory;     // outside any project
    };
    explicit EditorSteamService(Environment environment);
    ~EditorSteamService() override;

    juce::var Status() override;
    bool SetConfig(const juce::var& changes, juce::var& result, std::string& error) override;
    bool EnablePlugin(bool enabled, const std::string& mode, juce::var& result, std::string& error) override;
    bool SetSecret(const std::string& name, const std::string& value, std::string& error) override;
    bool ClearSecret(const std::string& name, std::string& error) override;
    juce::var Validate(const std::string& action) override;
    bool Start(const std::string& kind, const juce::var& arguments, juce::var& operation, std::string& error) override;
    juce::var Operation(const std::string& id) override;
    bool Cancel(const std::string& id, std::string& error) override;

private:
    struct Op
    {
        std::string id, kind, state = "queued", error;
        std::vector<std::string> lines;
        juce::var result;
        juce::int64 started = 0, finished = 0;
        std::atomic<bool> cancel{false};
        std::jthread worker;
    };
    juce::var Describe(const Op&, bool full) const;
    void Run(Op& op, Game game, Config config, juce::var arguments);
    void Log(Op&, const std::string& line);
    void Finish(Op&, const char* state, const std::string& error, juce::var result);
    bool LoadConfig(const Game&, Config&, std::string& error) const;
    std::shared_ptr<gamedata::GameDataVfs> Vfs(const Game&) const;
    juce::File GameWork(const Game&) const;

    Environment environment_;
    SecretStore secrets_;
    mutable std::mutex mutex_;
    std::list<std::unique_ptr<Op>> operations_;
    std::vector<std::unique_ptr<juce::ChildProcess>> children_;   // launched games stay alive after their operation ends
    int counter_ = 0;
};
} // namespace ce::steam
