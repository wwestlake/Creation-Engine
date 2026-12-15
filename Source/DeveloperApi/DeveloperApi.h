#pragma once

#include "RuntimeCommands.h"
#include "engine/persistence.h"
#include "GameData/GameDataHost.h"
#include "Steam/SteamService.h"
#include "SceneCommands.h"

#include <chrono>
#include <functional>
#include <memory>

namespace ce::developer
{
struct ProjectFiles;
enum class Access : unsigned char { read, control };

struct Limits {
    int requestBytes = 65536;
    int responseBytes = 524288;
    int pageEntries = 32;
    int outstanding = 32;
    int queueDepth = 16;
    int concurrentJobs = 2;
    int snapshotCount = 16;
    int cursorCount = 256;
    int snapshotMs = 30000;
    int cursorMs = 15000;
    int deadlineMs = 5000;
    int resultMs = 60000;
    int retainedBytes = 16777216;
    int requestHistory = 8192;
    int queryCandidates = 4096;
    int queryPredicateNodes = 64;
    int queryPredicateDepth = 10;
};

struct Settings {
    bool enabled = false;
    bool allowFixture = false;
    bool allowAuthored = true;
    int port = 0;
    String readToken;
    String controlToken;
    String provider;
    String store;
    Limits limits;
};

Settings ReadSettings();

struct PersistenceMount {
    String provider;
    persistence::SessionId id;
    std::shared_ptr<persistence::StorageProvider> owner;
    std::shared_ptr<persistence::Session> session;
};

PersistenceMount MakeTestMount(const Settings& settings);

struct Response {
    int status;
    Value body;
};

class DeveloperApi {
public:
    DeveloperApi(Settings settings, String processMode, String engineVersion,
                 RuntimeCommands& runtime, PersistenceMount persistence = {});
    ~DeveloperApi();

    int Start();
    void Stop();
    void PumpOwner();
    Value Discovery(Access access, const std::string& detail = {}, const std::string& prefix = {}, const std::string& command = {}) const;
    Value OpenApi() const;

    // Direct agent/UI bridges can enqueue exactly the same named commands.
    Response Submit(Access access, const std::string& command, const Value& body);
    Response Job(Access access, const std::string& id, bool cancel);
    const Limits& GetLimits() const noexcept;
    // The game project's databases (authored and runtime), resolved on demand. Null result: none open.
    void SetGameData(std::function<std::shared_ptr<gamedata::GameDataHost>()> provider);
    // The open game's code files (plugins, audio, cinematics), resolved on demand. Null result: no game project open.
    void SetProjectFiles(std::function<std::shared_ptr<ProjectFiles>()> provider);
    // The Steam integration of the open game (editor only). Null result: none.
    void SetSteam(std::function<std::shared_ptr<steam::Service>()> provider);
    // The editor's scene authoring operations, run on the thread that calls PumpOwner. Unset: no scene commands.
    void SetSceneAuthoring(SceneOperations operations);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace ce::developer
