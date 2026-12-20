#include "Render/Shaders/ShaderComposer.h"

#include "Diagnostics/RenderDiagnostics.h"

#include <algorithm>
#include <chrono>
#include <iostream>

namespace ce {

namespace {
int CountOccurrences(const juce::String& text, const juce::String& needle) {
    int count = 0;
    for (int at = text.indexOf(needle); at >= 0; at = text.indexOf(at + needle.length(), needle)) ++count;
    return count;
}
} // namespace

ShaderComposer::ShaderComposer(juce::File shaderRoot) : shaderRoot_(std::move(shaderRoot)) {}

ShaderComposer::ShaderComposer(creation::assets::VirtualFileSystem& vfs, juce::String vfsRootPrefix)
    : vfs_(&vfs), vfsRootPrefix_(std::move(vfsRootPrefix)) {}

bool ShaderComposer::ReadTextByRelativePath(const juce::String& relativePath, juce::String& outText) const {
    if (vfs_ != nullptr) {
        juce::MemoryBlock data;
        if (!vfs_->readFile(vfsRootPrefix_ + relativePath, data)) {
            return false;
        }
        outText = juce::String::createStringFromData(data.getData(), static_cast<int>(data.getSize()));
        return true;
    }

    const juce::File file = shaderRoot_.getChildFile(relativePath);
    if (!file.existsAsFile()) {
        return false;
    }
    outText = file.loadFileAsString();
    return true;
}

juce::String ShaderComposer::ResolveIncludes(const juce::String& source, std::vector<juce::String>& alreadyIncluded) {
    juce::StringArray lines = juce::StringArray::fromLines(source);
    juce::String result;

    for (const auto& line : lines) {
        const auto trimmed = line.trim();

        if (!trimmed.startsWith("#include")) {
            result << line << "\n";
            continue;
        }

        const auto firstQuote = trimmed.indexOfChar('"');
        const auto lastQuote = trimmed.lastIndexOfChar('"');
        if (firstQuote < 0 || lastQuote <= firstQuote) {
            std::cout << "[shader] ERROR: malformed #include directive: " << line << std::endl;
            continue;
        }

        const auto includeRelative = trimmed.substring(firstQuote + 1, lastQuote);

        if (std::find(alreadyIncluded.begin(), alreadyIncluded.end(), includeRelative) != alreadyIncluded.end()) {
            continue; // already inlined elsewhere in this composition — skip, like #pragma once.
        }
        alreadyIncluded.push_back(includeRelative);

        juce::String includedSource;
        if (!ReadTextByRelativePath(includeRelative, includedSource)) {
            std::cout << "[shader] ERROR: include not found: " << includeRelative << std::endl;
            continue;
        }

        result << ResolveIncludes(includedSource, alreadyIncluded) << "\n";
    }

    return result;
}

juce::String ShaderComposer::ComposeSource(const juce::String& entryRelativePath,
                                            const std::vector<juce::String>& defines,
                                            const juce::String& materialSource) {
    juce::String raw;
    if (!ReadTextByRelativePath(entryRelativePath, raw)) {
        std::cout << "[shader] ERROR: entry file not found: " << entryRelativePath << std::endl;
        return {};
    }

    juce::StringArray lines = juce::StringArray::fromLines(raw);
    if (lines.isEmpty() || !lines[0].trim().startsWith("#version")) {
        std::cout << "[shader] ERROR: " << entryRelativePath << " must start with a #version line" << std::endl;
        return {};
    }

    const juce::String versionLine = lines[0];
    lines.remove(0);
    const juce::String rest = lines.joinIntoString("\n");

    std::vector<juce::String> alreadyIncluded{ entryRelativePath };
    juce::String resolvedRest = ResolveIncludes(rest, alreadyIncluded);
    resolvedRest = resolvedRest.replace("//$MATERIAL_SOURCE$", materialSource);

    juce::String defineBlock;
    for (const auto& define : defines) {
        defineBlock << "#define " << define << "\n";
    }

    return versionLine + "\n" + defineBlock + resolvedRest;
}

juce::OpenGLShaderProgram* ShaderComposer::GetProgram(const juce::OpenGLContext& context,
                                                        const juce::String& vertexEntry,
                                                        const juce::String& fragmentEntry,
                                                        const std::vector<juce::String>& defines,
                                                        const juce::String& materialSource) {
    std::vector<juce::String> sortedDefines = defines;
    std::sort(sortedDefines.begin(), sortedDefines.end());

    juce::String keyString = vertexEntry + "|" + fragmentEntry;
    for (const auto& define : sortedDefines) {
        keyString << "|" << define;
    }
    // materialSource is per-call generated text, not a path -- a content
    // hash identifies it uniquely (and cheaply) for cache-keying purposes,
    // same idea as defines above but for text instead of short tokens.
    if (materialSource.isNotEmpty()) {
        keyString << "|material:" << static_cast<juce::int64>(materialSource.hashCode64());
    }
    const std::string key = keyString.toStdString();

    if (auto it = cache_.find(key); it != cache_.end()) {
        std::cout << "[shader] cache hit: " << key << std::endl;
        diagnostics::RenderDiagnostics::Instance().CountShaderCacheHit();
        return it->second.get();
    }

    std::cout << "[shader] compiling: " << key << std::endl;
    const auto diagStart = std::chrono::steady_clock::now();

    const juce::String vertexSource = ComposeSource(vertexEntry, sortedDefines, materialSource);
    const juce::String fragmentSource = ComposeSource(fragmentEntry, sortedDefines, materialSource);
    if (vertexSource.isEmpty() || fragmentSource.isEmpty()) {
        std::cout << "[shader] ERROR: source composition failed for " << key << std::endl;
        juce::Logger::writeToLog("[shader] ERROR: source composition failed for " + juce::String(key));
        return nullptr;
    }

    auto program = std::make_unique<juce::OpenGLShaderProgram>(context);
    if (!program->addVertexShader(vertexSource) || !program->addFragmentShader(fragmentSource) ||
        !program->link()) {
        std::cout << "[shader] ERROR compiling " << key << ": " << program->getLastError() << std::endl;
        juce::Logger::writeToLog("[shader] ERROR compiling " + juce::String(key) + ": " + program->getLastError());
        return nullptr;
    }

    if (diagnostics::RenderDiagnostics::Enabled()) {
        // The composed GLSL of every program built, so what the driver compiled can be read exactly as it received it.
        const auto hash = juce::String::toHexString(static_cast<juce::int64>(keyString.hashCode64()));
        const auto stem = "glsl/" + hash + "_" + juce::File::createLegalFileName(fragmentEntry.fromLastOccurrenceOf("/", false, false));
        auto& diag = diagnostics::RenderDiagnostics::Instance();
        diag.DumpText(stem + ".vert", vertexSource);
        diag.DumpText(stem + ".frag", fragmentSource);
        diag.Event("shader-link", { { "key", juce::String(key) }, { "dump", stem },
                                    { "vertexLines", vertexSource.retainCharacters("\n").length() },
                                    { "fragmentLines", fragmentSource.retainCharacters("\n").length() },
                                    { "fragmentTextureSamples", fragmentSource.indexOfIgnoreCase("texture(") >= 0 ? CountOccurrences(fragmentSource, "texture(") : 0 },
                                    { "fragmentLoops", CountOccurrences(fragmentSource, "for (") + CountOccurrences(fragmentSource, "for(") },
                                    { "materialSourceChars", materialSource.length() },
                                    { "composeAndLinkMs", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - diagStart).count() } });
    }

    auto* rawPtr = program.get();
    cache_.emplace(key, std::move(program));
    return rawPtr;
}

} // namespace ce
