#pragma once

#include <string>

namespace ce::diagnostics
{
// Describes where another thread of this process is executing right now (innermost frame first, one per line, as
// "module!function+offset"). It suspends the thread only long enough to read its registers and unwind the stack (no
// allocation while it is suspended), then resumes it and looks the addresses up. Windows only; elsewhere it returns an empty
// string. Used by the UI watchdog to name the operation that is blocking the message thread.
std::string sampleThreadStack(unsigned long threadId, int maxFrames = 14);
} // namespace ce::diagnostics
