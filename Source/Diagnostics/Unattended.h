#pragma once
// Unattended mode (--unattended): for automated test runs and CI where nobody is there to click a dialog.
// In this mode a fatal or startup error never opens a modal window. It is written to the log and standard
// error with the marker "[FATAL-UNATTENDED]" and the process exits with a nonzero code. Non-fatal alerts that
// would open a modal box are logged with "[ERROR-UNATTENDED]" instead. Command line only: no environment variables.
#include <JuceHeader.h>
#include <atomic>
#include <cstdio>

namespace ce::diagnostics {

inline std::atomic<bool>& UnattendedFlag() { static std::atomic<bool> flag{false}; return flag; }
inline bool IsUnattended() { return UnattendedFlag().load(); }
inline void SetUnattended(bool on) { UnattendedFlag().store(on); }

// Writes the marker line to standard error, the current juce logger, and (when given) a fallback file.
inline void WriteMarker(const juce::String& marker, const juce::String& title, const juce::String& detail, const juce::File& fallbackLog = {})
{
    const auto line = marker + " " + title + ": " + detail;
    std::fprintf(stderr, "%s\n", line.toRawUTF8()); std::fflush(stderr);
    juce::Logger::writeToLog(line);
    if (fallbackLog != juce::File{}) fallbackLog.appendText(juce::Time::getCurrentTime().toISO8601(true) + " " + line + "\n");
}

// Fatal: logs and returns the exit code the caller should use. The caller quits; no dialog is ever shown.
inline int ReportFatal(const juce::String& title, const juce::String& detail, const juce::File& fallbackLog = {})
{
    WriteMarker("[FATAL-UNATTENDED]", title, detail, fallbackLog);
    return 2;
}

// Non-fatal modal alert: shown normally, or logged only when unattended.
inline void Alert(juce::MessageBoxIconType icon, const juce::String& title, const juce::String& detail)
{
    if (IsUnattended()) { WriteMarker("[ERROR-UNATTENDED]", title, detail); return; }
    juce::AlertWindow::showMessageBoxAsync(icon, title, detail);
}

} // namespace ce::diagnostics
