#pragma once

#include <memory>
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

    std::unordered_map<std::string, std::unique_ptr<juce::OpenGLShaderProgram>> cache_;
};

} // namespace ce
