#include "Runtime/GameDataRuntime.h"

#include "DeveloperApi/ProjectFileCommands.h"

namespace ce::runtime
{
bool ResourcesGameDataVfs::Read(const std::string& path, std::string& text)
{
    if (!resources_) return false;
    juce::MemoryBlock block;
    if (!resources_.read(juce::String::fromUTF8(path.c_str()), block)) return false;
    text.assign(static_cast<const char*>(block.getData()), block.getSize());
    return true;
}

std::vector<std::string> ResourcesGameDataVfs::List(const std::string& prefix)
{
    std::vector<std::string> out;
    if (!resources_ || !resources_.entries) return out;
    const auto wanted = juce::String::fromUTF8(prefix.c_str());
    for (const auto& entry : resources_.entries())
        if (entry.startsWith(wanted)) out.emplace_back(entry.toRawUTF8());
    return out;
}

bool ProjectGameDataVfs::Read(const std::string& path, std::string& text)
{
    std::lock_guard lock(mutex_);
    juce::MemoryBlock block;
    if (!session_.readEntry(juce::String::fromUTF8(path.c_str()), block)) return false;
    text.assign(static_cast<const char*>(block.getData()), block.getSize());
    return true;
}

bool ProjectGameDataVfs::Write(const std::string& path, const std::string& text, std::string& error)
{
    std::lock_guard lock(mutex_);
    if (session_.writeEntry(juce::String::fromUTF8(path.c_str()), juce::MemoryBlock(text.data(), text.size()))) return true;
    error = session_.getLastWriteError().toStdString();
    if (error.empty()) error = "The project refused the write.";
    return false;
}

std::vector<std::string> ProjectGameDataVfs::List(const std::string& prefix)
{
    std::lock_guard lock(mutex_);
    std::vector<std::string> out;
    const auto wanted = juce::String::fromUTF8(prefix.c_str());
    for (const auto& entry : session_.listEntryPaths())
        if (entry.startsWith(wanted)) out.emplace_back(entry.toRawUTF8());
    return out;
}

GameDataRuntime OpenGameData(const std::shared_ptr<gamedata::GameDataVfs>& vfs, const juce::String& projectId,
                             const project::GameDocumentInfo& game, const juce::String& storeRoot, const juce::String& provider,
                             bool allowSchemaChanges, juce::String& error)
{
    gamedata::GameDataLocation location;
    location.projectId = projectId.toStdString();
    location.gameId = game.id.toStdString();
    location.assetRoot = game.assetRoot().toStdString();
    location.storeRoot = storeRoot.toStdString();
    if (provider.isNotEmpty() && provider != "memory") location.provider = provider.toStdString();
    GameDataRuntime out;
    out.host = std::make_shared<gamedata::GameDataHost>(std::move(location), vfs);
    if (const auto opened = out.host->Open(); !opened) {
        error = juce::String("Game data could not open: ") + opened.message;
        return {};
    }
    const auto schemas = out.host->Schemas(gamedata::Scope::runtime);
    if (!schemas.empty()) out.runtime = std::make_shared<gamedata::RuntimeGameData>(schemas);
    if (out.runtime) out.host->AttachRuntime(out.runtime);
    const std::weak_ptr<gamedata::GameDataHost> weak = out.host;
    out.bridge = std::make_shared<gamedata::FrustDataBridge>([weak] { return weak.lock(); }, allowSchemaChanges);
    return out;
}

std::shared_ptr<developer::ProjectFiles> MakeProjectCodeFiles(creation::assets::ProjectSession session, const juce::String& codeRoot)
{
    struct State { creation::assets::ProjectSession session; juce::String root; std::mutex mutex; };
    auto state = std::make_shared<State>();
    state->session = std::move(session);
    state->root = codeRoot;
    auto files = std::make_shared<developer::ProjectFiles>();
    files->list = [state] {
        std::lock_guard lock(state->mutex);
        std::vector<std::string> out;
        for (const auto& entry : state->session.listEntryPaths())
            if (entry.startsWith(state->root)) out.emplace_back(entry.substring(state->root.length()).toRawUTF8());
        return out;
    };
    files->read = [state](const std::string& path, std::string& text) {
        std::lock_guard lock(state->mutex);
        juce::MemoryBlock block;
        if (!state->session.readEntry(state->root + juce::String::fromUTF8(path.c_str()), block)) return false;
        text.assign(static_cast<const char*>(block.getData()), block.getSize());
        return true;
    };
    files->write = [state](const std::string& path, const std::string& text, std::string& error) {
        std::lock_guard lock(state->mutex);
        if (state->session.writeEntry(state->root + juce::String::fromUTF8(path.c_str()), juce::MemoryBlock(text.data(), text.size()))) return true;
        error = state->session.getLastWriteError().toStdString();
        return false;
    };
    files->remove = [state](const std::string& path) {
        std::lock_guard lock(state->mutex);
        const auto logical = state->root + juce::String::fromUTF8(path.c_str());
        return state->session.containsEntry(logical) && state->session.removeEntry(logical);
    };
    return files;
}
} // namespace ce::runtime
