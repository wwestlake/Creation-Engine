#pragma once

// Compiled game scripts persist across runs when the FRust host has a folder for them (FRUST_JIT_CACHE_DIR, keyed by content).
// Without one, every start compiles every script again, which dominates a Debug server's or client's start. An executable that
// runs game scripts calls this before it creates a script host. A value already set, or FRUST_JIT_CACHE=0, is left alone.
#include <juce_core/juce_core.h>

#include <cstdlib>

namespace ce::runtime
{
inline void UseScriptCache(const juce::File& folder)
{
    const auto chosen = juce::SystemStats::getEnvironmentVariable("FRUST_JIT_CACHE_DIR", {});
    const auto cache = chosen.isNotEmpty() ? juce::File(chosen) : folder;
    if (cache == juce::File{} || cache.createDirectory().failed()) return;
    // An exported game ships its scripts already compiled, beside the program; they seed the writable cache.
    const auto shipped = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("script-cache");
    if (shipped != cache)
        for (const auto& file : shipped.findChildFiles(juce::File::findFiles, false))
            if (const auto copy = cache.getChildFile(file.getFileName()); !copy.existsAsFile()) file.copyFileTo(copy);
    if (chosen.isNotEmpty()) return;
#if JUCE_WINDOWS
    _putenv_s("FRUST_JIT_CACHE_DIR", cache.getFullPathName().toRawUTF8());
#else
    setenv("FRUST_JIT_CACHE_DIR", cache.getFullPathName().toRawUTF8(), 0);
#endif
}
} // namespace ce::runtime
