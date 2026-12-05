// Application-level persistence (EngineCore application_store.h) on the in-memory provider, and with --sqlite <dir> on a fresh
// SQLite provider for each phase (durable across processes): documents survive closing and
// reopening the store and are independent of world sessions on the same provider; versions, listing, erase, limits; a
// game-defined typed collection alongside.
#include "engine/application_store.h"
#include "engine/in_memory_persistence.h"
#ifdef CE_APPLICATION_STORE_SQLITE
#include "engine/sqlite_persistence.h"
#endif

#include <cstring>
#include <filesystem>
#include <functional>
#include <iostream>

using namespace ce::persistence;

namespace
{
int failures = 0;
void Check(bool condition, const char* what)
{
    if (!condition) { std::cerr << "FAILED: " << what << std::endl; ++failures; }
}

bool durable = false;
std::unique_ptr<ApplicationStore> OpenStore(const std::shared_ptr<StorageProvider>& provider, SessionSchema schema = {})
{
    auto store = ApplicationStore::Open(provider, {"strataforge", std::move(schema), durable});
    if (!store) { std::cerr << store.Error().message << std::endl; return nullptr; }
    return std::move(store).Value();
}
} // namespace

int main(int argc, char* argv[])
{
    std::function<std::shared_ptr<StorageProvider>()> make = [shared = std::shared_ptr<StorageProvider>(CreateInMemoryProvider())] { return shared; };
#ifdef CE_APPLICATION_STORE_SQLITE
    if (argc == 3 && std::strcmp(argv[1], "--sqlite") == 0) {
        const auto directory = std::filesystem::u8path(argv[2]) / "application-store";
        std::filesystem::remove_all(directory);
        durable = true;
        make = [directory]() -> std::shared_ptr<StorageProvider> {
            auto created = CreateSQLiteProvider({directory});
            if (!created) { std::cerr << created.Error().message << std::endl; return nullptr; }
            return std::move(created).Value();
        };
    }
#else
    (void)argc; (void)argv;
#endif
    auto provider = make();
    const CollectionKey characters{{"strataforge"}, {"characters"}};
    SessionSchema schema{{characters, {{1}, {{{"name"}, {FieldType::String}}, {{"profile"}, {FieldType::String}}},
                                       {{{"by_profile"}, {{{"profile"}}, false}}}}}};

    {
        auto store = OpenStore(provider, schema);
        Check(store != nullptr, "store opens");
        if (!store) return 1;
        Check(!ApplicationStore::Open(provider, {"strataforge-x", {{ApplicationStore::DocumentCollection(), {}}}, false}),
              "reserved namespace refused");
        auto put = store->Put("profiles", "player-1", R"({"name":"Ana"})");
        Check(static_cast<bool>(put), "put creates");
        const auto first = put ? put.Value() : RecordVersion{};
        Check(static_cast<bool>(store->Put("profiles", "player-2", "{}", RecordVersion{0})), "put with expected 0 creates");
        Check(!store->Put("profiles", "player-2", "{}", RecordVersion{0}), "expected 0 refuses an existing document");
        Check(!store->Put("profiles", "player-1", "x", RecordVersion{first.value + 7}), "stale version refused");
        auto replaced = store->Put("profiles", "player-1", R"({"name":"Ana B"})", first);
        Check(replaced && replaced.Value().value > first.value, "replace with the current version bumps it");
        Check(static_cast<bool>(store->Put("settings", "audio", R"({"master":0.8})")), "another collection");
        Check(!store->Put("", "x", "y") && !store->Put("profiles", std::string(200, 'a'), "y"), "invalid names refused");
        Check(!store->Put("profiles", "big", std::string(ApplicationStore::maximumTextBytes + 1, 'x')), "oversized refused");

        // A game-defined typed collection in the same session.
        RecordData row;
        row.schemaVersion = {1};
        row.fields = {{{"name"}, std::string("Ilse")}, {{"profile"}, std::string("player-1")}};
        Check(static_cast<bool>(store->TypedSession().Commit({{{MutationKind::Create, {characters, {"c1"}}, row}}})), "typed record written");

        // A world session on the same provider is a different session and does not see application data.
        auto world = provider->OpenSession({{"world-alpha"}, {{{{"gameplay"}, {"worlds"}}, {{1}, {}, {}}}}, {}});
        Check(static_cast<bool>(world), "a world session opens beside it");
        if (world) {
            auto missing = world.Value()->Get({ApplicationStore::DocumentCollection(), {"8:profiles:player-1"}});
            Check(!missing, "a world session cannot read application documents");
            (void)world.Value()->Close();
        }
        Check(static_cast<bool>(store->Close()), "close");
        Check(!store->Get("profiles", "player-1"), "a closed store refuses reads");
    }

    provider = make(); // SQLite: a new provider over the same files, as a new process would open them
    {
        auto store = OpenStore(provider, schema);
        if (!store) return 1;
        auto profile = store->Get("profiles", "player-1");
        Check(profile && profile.Value() && profile.Value()->text == R"({"name":"Ana B"})", "documents survive reopening");
        auto ids = store->List("profiles");
        Check(ids && ids.Value() == std::vector<std::string>{"player-1", "player-2"}, "list in id order");
        auto after = store->List("profiles", "player-1");
        Check(after && after.Value() == std::vector<std::string>{"player-2"}, "list after an id");
        auto settings = store->List("settings");
        Check(settings && settings.Value() == std::vector<std::string>{"audio"}, "collections are separate");
        Check(static_cast<bool>(store->Erase("profiles", "player-2")), "erase");
        Check(static_cast<bool>(store->Erase("profiles", "nobody")), "erasing a missing document succeeds");
        auto gone = store->Get("profiles", "player-2");
        Check(gone && !gone.Value(), "erased document is gone");
        auto typed = store->TypedSession().Get({characters, {"c1"}});
        Check(typed && typed.Value(), "typed records survive reopening");
    }

    if (failures == 0) std::cout << "ApplicationStoreSmoke: all checks passed" << std::endl;
    return failures == 0 ? 0 : 1;
}
