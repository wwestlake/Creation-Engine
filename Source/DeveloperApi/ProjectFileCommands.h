#pragma once

#include "DeveloperApi.h"

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace ce::developer
{
// The open game's code files (<game>/code/...: plugins, audio, cinematics) over the Developer API. Paths are always relative to
// the game's code root; the provider's functions are the only route to the project, so nothing here knows about the VFS.
enum class ProjectFileAction { list, read, write, remove };

struct ProjectFiles {
    std::function<std::vector<std::string>()> list;                                          // every code file, relative
    std::function<bool(const std::string& path, std::string& text)> read;
    std::function<bool(const std::string& path, const std::string& text, std::string& error)> write;
    std::function<bool(const std::string& path)> remove;
};

using ProjectFilesProvider = std::function<std::shared_ptr<ProjectFiles>()>;

class ProjectFileCommands {
public:
    explicit ProjectFileCommands(Limits limits) : limits_(limits) {}
    void SetProvider(ProjectFilesProvider provider);
    [[nodiscard]] bool Available() const;
    Value Execute(ProjectFileAction action, const Value& arguments);
    [[nodiscard]] static Value Parameters(ProjectFileAction action);
    [[nodiscard]] static const char* Describe(ProjectFileAction action);
    // A relative code path: no empty or dot segments, no backslash, no drive or leading slash. False with a sentence.
    [[nodiscard]] static bool ValidPath(const std::string& path, std::string& why);

private:
    Limits limits_;
    ProjectFilesProvider provider_;
    mutable std::mutex mutex_;
};
} // namespace ce::developer
