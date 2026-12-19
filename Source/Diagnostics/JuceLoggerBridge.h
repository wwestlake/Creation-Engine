#pragma once

#include <JuceHeader.h>

namespace ce::diagnostics {

// Installed once via juce::Logger::setCurrentLogger so every EXISTING
// juce::Logger::writeToLog(...) call already scattered across this
// codebase (ViewportComponent, MainComponent, ...) flows into EngineLog
// automatically, tagged category "General" -- without touching those call
// sites. New/updated call sites should prefer EngineLog::Info/Warning/
// Error(category, message) directly for a real category instead of
// relying on this bridge's generic one.
class JuceLoggerBridge final : public juce::Logger {
public:
    JuceLoggerBridge();
    void logMessage(const juce::String& message) override;
    // The plain-text file every message is also appended to: logs\\engine.log beside the executable, one line per message
    // with a timestamp and the writing thread id in hex (the editor and its script-compiler child share it). The previous run's file is
    // kept as engine.previous.log. Never on C: for a D: install; written line by line so a hang or crash leaves the trail.
    [[nodiscard]] juce::File logFile() const { return file_; }

private:
    juce::File file_;
    juce::CriticalSection lock_;
};

} // namespace ce::diagnostics
