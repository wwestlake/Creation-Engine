#pragma once

// Operating-system process primitives for hosting a local dedicated server. No JUCE here: the platform headers stay out of
// every JUCE translation unit. Used only by LocalServerHost.
#include <string>
#include <vector>

namespace ce::hosting::process
{
// Starts `executable` with `arguments` in `workingDirectory`, detached from the caller: its own process group/session, no
// inherited handles and no console window, so it keeps running when the caller exits or is killed. Standard input and output
// are the null device; a hosted server writes its own log file. Returns the new process id, or 0 with `error` set.
int LaunchDetached(const std::string& executable, const std::vector<std::string>& arguments, const std::string& workingDirectory,
                   std::string& error);

// True while a process with this id exists.
bool IsAlive(int processId);

// Ends the process at once (TerminateProcess / SIGKILL). The caller has already asked it to stop gracefully.
bool ForceTerminate(int processId);

int CurrentProcessId();

// Windows command-line quoting for one argument (CommandLineToArgvW rules). Exposed for the smoke test.
std::string QuoteWindowsArgument(const std::string& argument);
} // namespace ce::hosting::process
