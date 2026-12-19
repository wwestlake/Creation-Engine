#include "Diagnostics/JuceLoggerBridge.h"

#include "Diagnostics/EngineLog.h"

namespace ce::diagnostics {

JuceLoggerBridge::JuceLoggerBridge() {
    const auto directory = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory().getChildFile("logs");
    if (!directory.createDirectory()) return;
    file_ = directory.getChildFile("engine.log");
    // A fresh run starts a fresh file, unless another Engine process (the script-compiler child) already did in the last minute.
    if (file_.existsAsFile() && (juce::Time::getCurrentTime() - file_.getLastModificationTime()).inSeconds() > 60.0)
        file_.moveFileTo(directory.getChildFile("engine.previous.log"));
}

void JuceLoggerBridge::logMessage(const juce::String& message) {
    EngineLog::Info("General", message);
    if (file_ == juce::File{}) return;
    const auto line = juce::Time::getCurrentTime().formatted("%Y-%m-%d %H:%M:%S.") +
        juce::String(juce::Time::getCurrentTime().getMilliseconds()).paddedLeft('0', 3) + " [" +
        juce::String::toHexString(static_cast<juce::int64>(reinterpret_cast<std::uintptr_t>(juce::Thread::getCurrentThreadId()))) + "] " + message + "\n";
    const juce::ScopedLock guard(lock_);
    file_.appendText(line, false, false, "\n");
}

} // namespace ce::diagnostics
