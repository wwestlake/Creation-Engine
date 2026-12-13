#pragma once

#include "DeveloperApi.h"
#include "GameData/GameDataHost.h"

#include <functional>
#include <memory>

namespace ce::developer
{
// Game-defined persistence over the Developer API: discovery of named databases, schema management, records,
// queries, transactions, import/export. Commands run on the persistence worker, like the generic persistence commands.
enum class GameDataAction {
    sessions, databases, schemaGet, schemaCreate, schemaUpdate, recordGet, recordPut, recordErase, query, referrers,
    txBegin, txCommit, txRollback, importData, exportData, save, indexes, changes, count
};

using GameDataProvider = std::function<std::shared_ptr<gamedata::GameDataHost>()>;

class GameDataCommands {
public:
    explicit GameDataCommands(Limits limits) : limits_(limits) {}
    void SetProvider(GameDataProvider provider);
    [[nodiscard]] bool Available() const;
    Value Execute(GameDataAction action, Access access, const Value& arguments);
    [[nodiscard]] static Value Parameters(GameDataAction action);
    [[nodiscard]] static const char* Describe(GameDataAction action);

private:
    Limits limits_;
    GameDataProvider provider_;
    mutable std::mutex mutex_;
};
} // namespace ce::developer
