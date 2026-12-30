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
    if (juce::SystemStats::getEnvironmentVariable("FRUST_JIT_CACHE_DIR", {}).isNotEmpty() || folder == juce::File{}
        || folder.createDirectory().failed())
        return;
#if JUCE_WINDOWS
    _putenv_s("FRUST_JIT_CACHE_DIR", folder.getFullPathName().toRawUTF8());
#else
    setenv("FRUST_JIT_CACHE_DIR", folder.getFullPathName().toRawUTF8(), 0);
#endif
}
} // namespace ce::runtime
