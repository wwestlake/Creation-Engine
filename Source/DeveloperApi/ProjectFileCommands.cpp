#include "ProjectFileCommands.h"

#include "Json.h"

#include <juce_cryptography/juce_cryptography.h>

#include <algorithm>

namespace ce::developer
{
namespace
{
constexpr std::size_t maxPathBytes = 240;
constexpr std::size_t maxFileBytes = 60000; // fits one request body (Limits::requestBytes) with its envelope

Value Struct(std::initializer_list<std::pair<const char*, Value>> fields, std::initializer_list<Value> required)
{
    return Object({{"type", "object"}, {"properties", Object(fields)}, {"required", Array(required)},
                   {"additionalProperties", false}});
}

Value PathSchema()
{
    return Object({{"type", "string"}, {"minLength", 1}, {"maxLength", static_cast<int>(maxPathBytes)}});
}
} // namespace

void ProjectFileCommands::SetProvider(ProjectFilesProvider provider)
{
    std::lock_guard lock(mutex_);
    provider_ = std::move(provider);
}

bool ProjectFileCommands::Available() const
{
    std::lock_guard lock(mutex_);
    return provider_ && provider_() != nullptr;
}

const char* ProjectFileCommands::Describe(ProjectFileAction action)
{
    switch (action) {
        case ProjectFileAction::list: return "Lists the open game's code files (plugins, audio, cinematics), as paths relative to its code root.";
        case ProjectFileAction::read: return "Reads one code file as text.";
        case ProjectFileAction::write: return "Creates or replaces one code file in the game project from text. Durable when it returns.";
        case ProjectFileAction::remove: return "Deletes one code file from the game project.";
    }
    return "";
}

Value ProjectFileCommands::Parameters(ProjectFileAction action)
{
    switch (action) {
        case ProjectFileAction::list:
            return Struct({{"prefix", Object({{"type", "string"}, {"maxLength", static_cast<int>(maxPathBytes)}})}}, {});
        case ProjectFileAction::read:
        case ProjectFileAction::remove: return Struct({{"path", PathSchema()}}, {"path"});
        case ProjectFileAction::write:
            return Struct({{"path", PathSchema()},
                           {"text", Object({{"type", "string"}, {"maxLength", static_cast<int>(maxFileBytes)}})}}, {"path", "text"});
    }
    return Struct({}, {});
}

bool ProjectFileCommands::ValidPath(const std::string& path, std::string& why)
{
    if (path.empty() || path.size() > maxPathBytes) { why = "The path is empty or too long."; return false; }
    if (path.front() == '/' || path.back() == '/' || path.find('\\') != std::string::npos || path.find(':') != std::string::npos ||
        std::ranges::any_of(path, [](unsigned char c) { return c < 0x20; })) {
        why = "Use a relative path with forward slashes, for example plugins/example.frust.";
        return false;
    }
    std::size_t start = 0;
    while (start <= path.size()) {
        const auto end = path.find('/', start);
        const auto segment = path.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (segment.empty() || segment == "." || segment == "..") { why = "The path may not contain empty, '.' or '..' segments."; return false; }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return true;
}

namespace {
std::string Sha256Hex(const std::string& text)
{
    return juce::SHA256(text.data(), text.size()).toHexString().toStdString();
}
} // namespace

Value ProjectFileCommands::Execute(ProjectFileAction action, const Value& arguments)
{
    ProjectFilesProvider provider;
    {
        std::lock_guard lock(mutex_);
        provider = provider_;
    }
    const auto files = provider ? provider() : nullptr;
    if (!files) Reject("unsupported", "No game project is open.", 404);

    if (action == ProjectFileAction::list) {
        const auto prefix = Text(Get(arguments, "prefix"));
        auto names = files->list ? files->list() : std::vector<std::string>{};
        std::ranges::sort(names);
        juce::Array<Value> items;
        for (const auto& name : names)
            if (name.rfind(prefix, 0) == 0) items.add(Utf8(name));
        return Object({{"files", Value(std::move(items))}});
    }

    const auto path = Text(Get(arguments, "path"));
    std::string why;
    if (!ValidPath(path, why)) Reject("invalid_input", why.c_str());

    switch (action) {
        case ProjectFileAction::read: {
            std::string text;
            if (!files->read || !files->read(path, text)) Reject("not_found", "That code file does not exist.", 404);
            if (text.size() > maxFileBytes) Reject("resource_limit", "The file is larger than one response can carry.", 429);
            return Object({{"path", Utf8(path)}, {"text", Utf8(text)}, {"sha256", Utf8(Sha256Hex(text))}});
        }
        case ProjectFileAction::write: {
            const auto text = Text(Get(arguments, "text"));
            if (text.size() > maxFileBytes) Reject("resource_limit", "The file is larger than one request can carry.", 429);
            std::string error;
            if (!files->write || !files->write(path, text, error))
                Reject("storage_failure", error.empty() ? "The project refused the write." : error.c_str(), 500);
            return Object({{"path", Utf8(path)}, {"bytes", static_cast<int>(text.size())}, {"sha256", Utf8(Sha256Hex(text))}});
        }
        case ProjectFileAction::remove: {
            if (!files->remove || !files->remove(path)) Reject("not_found", "That code file does not exist or could not be removed.", 404);
            return Object({{"path", Utf8(path)}, {"removed", true}});
        }
        case ProjectFileAction::list: break;
    }
    return Object();
}
} // namespace ce::developer
