#pragma once

#include "Assets/GameResources.h"
#include "GameData/FrustDataBridge.h"
#include "GameData/GameDataHost.h"
#include "Project/EngineGameDocument.h"

#include <juce_core/juce_core.h>
#include <functional>
#include <memory>

namespace ce::developer { struct ProjectFiles; }

namespace ce::runtime
{
// The game's databases as a running game sees them: the authored databases (read through the project or package), the
// runtime databases of one world (committed with the world checkpoint), and the FRust bridge over both.
struct GameDataRuntime {
    std::shared_ptr<gamedata::GameDataHost> host;
    std::shared_ptr<gamedata::RuntimeGameData> runtime;   // null when the game declares no runtime database
    std::shared_ptr<frust::DataBridge> bridge;            // install on the authority host only
    explicit operator bool() const { return host != nullptr; }
};

// A read-only project file space over a game resource view (editor project session or shipped package).
class ResourcesGameDataVfs final : public gamedata::GameDataVfs
{
public:
    explicit ResourcesGameDataVfs(assets::GameResources resources) : resources_(std::move(resources)) {}
    bool Read(const std::string& path, std::string& text) override;
    bool Write(const std::string&, const std::string&, std::string& error) override
    {
        error = "This game's data is read-only here.";
        return false;
    }
    std::vector<std::string> List(const std::string& prefix) override;
    [[nodiscard]] bool Writable() const override { return false; }

private:
    assets::GameResources resources_;
};

// The editor's writable project file space: entries go straight to the Suite VFS service (durable when writeEntry
// returns). Used from the game-data saver thread as well as the message thread, so every call is serialized.
class ProjectGameDataVfs final : public gamedata::GameDataVfs
{
public:
    explicit ProjectGameDataVfs(creation::assets::ProjectSession session) : session_(std::move(session)) {}
    bool Read(const std::string& path, std::string& text) override;
    bool Write(const std::string& path, const std::string& text, std::string& error) override;
    std::vector<std::string> List(const std::string& prefix) override;
    [[nodiscard]] bool Writable() const override { return true; }

private:
    creation::assets::ProjectSession session_;
    std::mutex mutex_;
};

// `storeRoot` is the managed working storage for this game's databases (an OS directory the persistence providers
// need). A game with no data/ folder yields a host with no databases, not an error.
GameDataRuntime OpenGameData(const std::shared_ptr<gamedata::GameDataVfs>& vfs, const juce::String& projectId,
                             const project::GameDocumentInfo& game, const juce::String& storeRoot, const juce::String& provider,
                             bool allowSchemaChanges, juce::String& error);

// The game's code files (<game>/code/...) as the Developer API sees them (project.code.*): relative paths, every call
// serialized, writes and removals durable on the VFS service when they return. Confined to `codeRoot`.
std::shared_ptr<developer::ProjectFiles> MakeProjectCodeFiles(creation::assets::ProjectSession session, const juce::String& codeRoot);
} // namespace ce::runtime
