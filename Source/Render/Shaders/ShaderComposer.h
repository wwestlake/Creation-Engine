#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <JuceHeader.h>

#include "creation/assets/VirtualFileSystem.h"

namespace ce {

// Assembles GLSL programs from a library of reusable text chunks before
// handing the result to juce::OpenGLShaderProgram — the "shader language"
// this engine uses is plain GLSL plus this composition layer, not a new
// grammar (capabilities-plan decision, M2).
//
// Two source modes, chosen at construction:
//   - Disk (juce::File root): points straight at Source/Render/Shaders
//     for dev builds — editing a .glsl file on disk is picked up on the
//     next GetProgram() call for that variant, no rebuild needed.
//   - VFS (VFS follow-on plan): reads chunks/entries out of a mounted
//     .zip through VirtualFileSystem instead, for packaged/shipped
//     builds that bake the shader library into an archive.
// Composition logic (#include resolution, #define injection, caching)
// is identical either way — only where the bytes come from differs.
//
// Composition rules:
//   - The entry file's first line must be `#version ...` and stays first.
//   - `#include "path/from/shader/root.glsl"` lines are resolved
//     recursively, always relative to the shader root (disk or virtual)
//     — the same include path works no matter which file it's written
//     in, so chunks don't have to know how deeply nested their includer
//     is. Each resolved path is only ever inlined once per composed
//     source (a chunk defining functions would otherwise redefine them
//     on a second include).
//   - `defines` are injected as `#define KEY VALUE` lines immediately
//     after the version line, before any included content.
//   - A line reading exactly `//$MATERIAL_SOURCE$` (a host template's
//     material-injection point) is replaced with `materialSource` verbatim
//     -- this is how a compiled material graph's generated GLSL
//     (ce::material::CompileMaterialGraph's declarations + evaluateFunction)
//     gets into a host shader like programs/material_host.frag, the same
//     shape Unreal's MaterialTemplate.ush uses for the same purpose, just
//     one marker instead of many. Absent/empty when the entry has no such
//     marker or the caller passes nothing.
class ShaderComposer final {
public:
    explicit ShaderComposer(juce::File shaderRoot);
    ShaderComposer(creation::assets::VirtualFileSystem& vfs, juce::String vfsRootPrefix);

    // vertexEntry/fragmentEntry: paths relative to the shader root, e.g.
    // "programs/pbr_lit.vert" / "programs/pbr_lit.frag". materialSource, if
    // given, fills the entry's `//$MATERIAL_SOURCE$` marker (see class
    // comment) -- since it's per-call generated content rather than a
    // path, the cache key hashes its text instead of naming it. Returns a
    // linked program from the cache (compiling/linking + logging on a
    // miss), or nullptr if compilation/linking failed (also logged).
    juce::OpenGLShaderProgram* GetProgram(const juce::OpenGLContext& context, const juce::String& vertexEntry,
                                           const juce::String& fragmentEntry,
                                           const std::vector<juce::String>& defines = {},
                                           const juce::String& materialSource = {});

    struct Stats {
        std::uint64_t hits = 0, misses = 0, compiles = 0, failures = 0, evictions = 0;
        std::uint64_t binaryLoads = 0, binaryLoadFailures = 0, binaryWrites = 0;   // persistent program-binary cache
        double compileMs = 0.0, binaryLoadMs = 0.0;
    };
    [[nodiscard]] const Stats& GetStats() const noexcept { return stats_; }
    [[nodiscard]] std::size_t ProgramCount() const noexcept { return cache_.size(); }
    // Advances the frame counter used to decide which material programs are unused; call once per rendered frame (GL thread).
    void BeginFrame() { ++frame_; }
    // Marks a program as used this frame (cheap); call when a cached program pointer is reused without asking GetProgram.
    void Touch(const juce::OpenGLShaderProgram* program) {
        if (const auto it = byProgram_.find(program); it != byProgram_.end()) it->second->lastUsedFrame = frame_;
    }
    // Bumps whenever programs were released: anything holding a program pointer from GetProgram must look it up again.
    [[nodiscard]] std::uint64_t Generation() const noexcept { return generation_; }
    // Releases material-graph programs not used for `unusedFrames` frames while more than the limit are cached. GL thread.
    // Returns the number released. Non-material programs (post, shadow, particles...) are never released.
    std::size_t TrimUnused(std::uint64_t unusedFrames = 600);
    void SetMaterialProgramLimit(std::size_t limit) { maxMaterialPrograms_ = limit; }
    // A directory that keeps linked program binaries between sessions (the driver's own binary format). A program whose composed
    // sources, GPU, driver and GL version match a stored binary is loaded instead of compiled; anything that does not load is
    // compiled normally and replaces it. An invalid or empty directory turns the cache off.
    void SetBinaryCacheDirectory(const juce::File& directory) { binaryCacheDirectory_ = directory; }
    [[nodiscard]] const juce::File& BinaryCacheDirectory() const noexcept { return binaryCacheDirectory_; }

    // The complete GLSL a program would be compiled from, without needing a GL context (for diagnostics and shader dumps).
    [[nodiscard]] juce::String ComposeForDiagnostics(const juce::String& entryRelativePath, const std::vector<juce::String>& defines,
                                                     const juce::String& materialSource) {
        return ComposeSource(entryRelativePath, defines, materialSource);
    }

private:
    bool ReadTextByRelativePath(const juce::String& relativePath, juce::String& outText) const;
    juce::String ComposeSource(const juce::String& entryRelativePath, const std::vector<juce::String>& defines,
                               const juce::String& materialSource);
    juce::String ResolveIncludes(const juce::String& source, std::vector<juce::String>& alreadyIncluded);

    juce::File shaderRoot_;                            // valid in disk mode, ignored otherwise.
    creation::assets::VirtualFileSystem* vfs_ = nullptr; // non-null in VFS mode.
    juce::String vfsRootPrefix_;                        // prepended to relative paths in VFS mode.

    struct Entry {
        std::unique_ptr<juce::OpenGLShaderProgram> program;   // null for a program that failed to build (kept so it is not rebuilt)
        std::string error;                                     // why it failed, with the key, logged once
        std::uint64_t lastUsedFrame = 0;
        bool evictable = false;                                // material-graph programs only: they can be rebuilt on demand
    };
    std::unordered_map<std::string, Entry> cache_;
    std::unordered_map<const juce::OpenGLShaderProgram*, Entry*> byProgram_;
    std::uint64_t frame_ = 0;
    // Every composer starts in its own range. Materials remember the generation their cached program was looked up under; a
    // composer rebuilt after its GL context was re-created must not look like the old one, or they would keep programs that died
    // with that context (glUseProgram: GL_INVALID_VALUE).
    static std::uint64_t FirstGeneration() noexcept { static std::atomic<std::uint64_t> instances{ 0 }; return (++instances << 32) | 1u; }
    std::uint64_t generation_ = FirstGeneration();
    std::size_t maxMaterialPrograms_ = 512;
    juce::File binaryCacheDirectory_;
    bool TryLoadBinary(juce::OpenGLShaderProgram& program, const juce::File& file);
    void SaveBinary(juce::OpenGLShaderProgram& program, const juce::File& file);
    juce::File BinaryFileFor(const juce::String& vertexSource, const juce::String& fragmentSource) const;
    Stats stats_;
};

} // namespace ce
