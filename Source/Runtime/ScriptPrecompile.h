#pragma once

#include <JuceHeader.h>

namespace ce::assets { struct GameResources; }
namespace ce::project { struct GameDocumentInfo; }

namespace ce::runtime
{
struct RuntimeGameSource;

// FRust compiles through LLVM, and a Debug build links the Debug LLVM, which is tens of times slower than the Release
// one. A Debug build therefore has the Release build of the server compile its scripts into the shared script cache
// (docs/SCRIPT_COMPILATION.md); it then only loads them.

// The optimised compiler staged with this Debug build ("script-compiler/" at or above the program's folder), or an empty
// file: in a Release build, or when none was built.
juce::File FindScriptCompiler();

// Runs that compiler with these arguments after --prepare-game-scripts and waits for it. False when there is none or it
// failed; the caller then compiles in this process, which gives the same result, only slower.
bool RunScriptCompiler(const juce::StringArray& arguments);

// Compiles every script a start of this game needs into the script cache, in this process: the engine's bundled
// plugins, the game's plugins and its interface script.
bool CompileGameScripts(const RuntimeGameSource& source, const assets::GameResources& resources,
                        const project::GameDocumentInfo& game, juce::String& error);
}
