#include "Render/Shaders/ShaderComposer.h"
#include "Diagnostics/StartupCost.h"

#include "Diagnostics/RenderDiagnostics.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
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

namespace {
// 128-bit content identity of generated material text (two seeded FNV-1a passes), replacing a lone 64-bit juce hash.
std::string ContentKey(const juce::String& text) {
    const auto utf8 = text.toUTF8();
    const auto size = std::strlen(utf8.getAddress());
    std::uint64_t a = 1469598103934665603ull, b = 0x9e3779b97f4a7c15ull;
    for (std::size_t i = 0; i < size; ++i) {
        const auto c = static_cast<unsigned char>(utf8.getAddress()[i]);
        a = (a ^ c) * 1099511628211ull;
        b = (b ^ c) * 0x100000001b3ull ^ (b >> 29);
    }
    char buffer[48];
    std::snprintf(buffer, sizeof(buffer), "%016llx%016llx.%zu", static_cast<unsigned long long>(a), static_cast<unsigned long long>(b), size);
    return buffer;
}
} // namespace

juce::OpenGLShaderProgram* ShaderComposer::GetProgram(const juce::OpenGLContext& context,
                                                        const juce::String& vertexEntry,
                                                        const juce::String& fragmentEntry,
                                                        const std::vector<juce::String>& defines,
                                                        const juce::String& materialSource) {
    const diagnostics::StartupCost::Scope startupCost("shader programs");
    std::vector<juce::String> sortedDefines = defines;
    std::sort(sortedDefines.begin(), sortedDefines.end());

    juce::String keyString = vertexEntry + "|" + fragmentEntry;
    for (const auto& define : sortedDefines) {
        keyString << "|" << define;
    }
    // materialSource is per-call generated text, not a path: its 128-bit content hash identifies it.
    if (materialSource.isNotEmpty()) {
        keyString << "|material:" << juce::String(ContentKey(materialSource));
    }
    const std::string key = keyString.toStdString();

    if (auto it = cache_.find(key); it != cache_.end()) {
        ++stats_.hits;
        it->second.lastUsedFrame = frame_;
        diagnostics::RenderDiagnostics::Instance().CountShaderCacheHit();
        return it->second.program.get();   // null for a program already known to fail: not compiled again, not logged again
    }

    ++stats_.misses;
    const auto diagStart = std::chrono::steady_clock::now();
    const auto fail = [&](const juce::String& message) -> juce::OpenGLShaderProgram* {
        ++stats_.failures;
        auto& entry = cache_[key];
        entry.error = message.toStdString();
        entry.lastUsedFrame = frame_;
        entry.evictable = materialSource.isNotEmpty();
        juce::Logger::writeToLog(message);
        return nullptr;
    };

    const juce::String vertexSource = ComposeSource(vertexEntry, sortedDefines, materialSource);
    const juce::String fragmentSource = ComposeSource(fragmentEntry, sortedDefines, materialSource);
    if (vertexSource.isEmpty() || fragmentSource.isEmpty())
        return fail("[shader] ERROR: source composition failed for " + juce::String(key));

    auto program = std::make_unique<juce::OpenGLShaderProgram>(context);
    const auto binaryFile = BinaryFileFor(vertexSource, fragmentSource);
    if (binaryFile != juce::File() && TryLoadBinary(*program, binaryFile)) {
        stats_.binaryLoadMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - diagStart).count();
    } else {
        if (binaryFile != juce::File()) juce::gl::glProgramParameteri(program->getProgramID(), juce::gl::GL_PROGRAM_BINARY_RETRIEVABLE_HINT, juce::gl::GL_TRUE);
        if (!program->addVertexShader(vertexSource) || !program->addFragmentShader(fragmentSource) ||
            !program->link())
            return fail("[shader] ERROR compiling " + juce::String(key) + ": " + program->getLastError());
        ++stats_.compiles;
        stats_.compileMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - diagStart).count();
        if (binaryFile != juce::File()) SaveBinary(*program, binaryFile);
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
                                    { "cacheHits", static_cast<juce::int64>(stats_.hits) }, { "cacheMisses", static_cast<juce::int64>(stats_.misses) },
                                    { "composeAndLinkMs", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - diagStart).count() } });
    }

    auto& entry = cache_[key];
    entry.program = std::move(program);
    entry.lastUsedFrame = frame_;
    entry.evictable = materialSource.isNotEmpty();
    byProgram_[entry.program.get()] = &entry;
    return entry.program.get();
}

juce::File ShaderComposer::BinaryFileFor(const juce::String& vertexSource, const juce::String& fragmentSource) const {
    if (binaryCacheDirectory_ == juce::File()) return {};
    // The binary is valid only for the GPU, driver and GL version that produced it, and for exactly these sources.
    const auto* renderer = reinterpret_cast<const char*>(juce::gl::glGetString(juce::gl::GL_RENDERER));
    const auto* version = reinterpret_cast<const char*>(juce::gl::glGetString(juce::gl::GL_VERSION));
    const auto* vendor = reinterpret_cast<const char*>(juce::gl::glGetString(juce::gl::GL_VENDOR));
    const juce::String identity = juce::String(vendor != nullptr ? vendor : "") + "|" + (renderer != nullptr ? renderer : "") + "|" + (version != nullptr ? version : "")
        + "|v1|" + vertexSource + "\n\x01\n" + fragmentSource;
    return binaryCacheDirectory_.getChildFile(juce::String(ContentKey(identity)) + ".glbin");
}

bool ShaderComposer::TryLoadBinary(juce::OpenGLShaderProgram& program, const juce::File& file) {
    using namespace juce::gl;
    juce::MemoryBlock block;
    if (!file.existsAsFile() || !file.loadFileAsData(block) || block.getSize() < 8) return false;
    std::uint32_t format = 0, size = 0;
    std::memcpy(&format, block.getData(), 4);
    std::memcpy(&size, static_cast<const char*>(block.getData()) + 4, 4);
    if (size == 0 || block.getSize() != static_cast<std::size_t>(size) + 8) { file.deleteFile(); return false; }
    glProgramParameteri(program.getProgramID(), GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
    glProgramBinary(program.getProgramID(), format, static_cast<const char*>(block.getData()) + 8, static_cast<GLsizei>(size));
    GLint linked = 0;
    glGetProgramiv(program.getProgramID(), GL_LINK_STATUS, &linked);
    if (linked == GL_FALSE) {   // another driver build, or a damaged file: compile it afresh
        ++stats_.binaryLoadFailures;
        file.deleteFile();
        return false;
    }
    ++stats_.binaryLoads;
    return true;
}

void ShaderComposer::SaveBinary(juce::OpenGLShaderProgram& program, const juce::File& file) {
    using namespace juce::gl;
    GLint length = 0;
    glGetProgramiv(program.getProgramID(), GL_PROGRAM_BINARY_LENGTH, &length);
    if (length <= 0) return;
    juce::MemoryBlock block(static_cast<std::size_t>(length) + 8);
    GLsizei written = 0;
    GLenum format = 0;
    glGetProgramBinary(program.getProgramID(), length, &written, &format, static_cast<char*>(block.getData()) + 8);
    if (written <= 0) return;
    const std::uint32_t format32 = static_cast<std::uint32_t>(format), size32 = static_cast<std::uint32_t>(written);
    std::memcpy(block.getData(), &format32, 4);
    std::memcpy(static_cast<char*>(block.getData()) + 4, &size32, 4);
    block.setSize(static_cast<std::size_t>(written) + 8, true);
    if (!binaryCacheDirectory_.createDirectory().wasOk()) return;
    if (file.replaceWithData(block.getData(), block.getSize())) ++stats_.binaryWrites;
}

std::size_t ShaderComposer::TrimUnused(std::uint64_t unusedFrames) {
    std::size_t evictableCount = 0;
    for (const auto& [key, entry] : cache_) if (entry.evictable) ++evictableCount;
    if (evictableCount <= maxMaterialPrograms_) return 0;
    std::size_t released = 0;
    for (auto it = cache_.begin(); it != cache_.end() && evictableCount - released > maxMaterialPrograms_;) {
        if (it->second.evictable && frame_ - it->second.lastUsedFrame >= unusedFrames) {
            if (it->second.program) byProgram_.erase(it->second.program.get());
            it = cache_.erase(it);
            ++released;
        } else ++it;
    }
    if (released > 0) { ++generation_; stats_.evictions += released; }
    return released;
}

} // namespace ce
