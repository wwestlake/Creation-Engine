#include "Hosting/LocalServerProcess.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <cstdio>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace ce::hosting::process
{
std::string QuoteWindowsArgument(const std::string& argument)
{
    if (!argument.empty() && argument.find_first_of(" \t\n\v\"") == std::string::npos) return argument;
    std::string quoted = "\"";
    std::size_t backslashes = 0;
    for (const char character : argument) {
        if (character == '\\') { ++backslashes; continue; }
        if (character == '"') quoted.append(backslashes * 2 + 1, '\\');
        else quoted.append(backslashes, '\\');
        backslashes = 0;
        quoted.push_back(character);
    }
    quoted.append(backslashes * 2, '\\');
    quoted.push_back('"');
    return quoted;
}

#if defined(_WIN32)
namespace
{
std::wstring Wide(const std::string& text)
{
    if (text.empty()) return {};
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), length);
    return wide;
}
} // namespace

int LaunchDetached(const std::string& executable, const std::vector<std::string>& arguments, const std::string& workingDirectory,
                   std::string& error)
{
    std::string commandLine = QuoteWindowsArgument(executable);
    for (const auto& argument : arguments) commandLine += " " + QuoteWindowsArgument(argument);
    auto wideCommand = Wide(commandLine);
    const auto wideExecutable = Wide(executable);
    const auto wideDirectory = Wide(workingDirectory);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    // No inherited handles, its own process group, no console: closing or killing the client leaves the server running.
    const DWORD flags = DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT;
    if (!CreateProcessW(wideExecutable.c_str(), wideCommand.data(), nullptr, nullptr, FALSE, flags, nullptr,
                        wideDirectory.empty() ? nullptr : wideDirectory.c_str(), &startup, &info)) {
        error = "The server process could not be started (Windows error " + std::to_string(GetLastError()) + ").";
        return 0;
    }
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);
    return static_cast<int>(info.dwProcessId);
}

bool IsAlive(int processId)
{
    if (processId <= 0) return false;
    HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(processId));
    if (handle == nullptr) return false;
    DWORD code = 0;
    const bool alive = GetExitCodeProcess(handle, &code) && code == STILL_ACTIVE;
    CloseHandle(handle);
    return alive;
}

bool ForceTerminate(int processId)
{
    if (processId <= 0) return false;
    HANDLE handle = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, static_cast<DWORD>(processId));
    if (handle == nullptr) return !IsAlive(processId);
    const bool ended = TerminateProcess(handle, 1) && WaitForSingleObject(handle, 5000) == WAIT_OBJECT_0;
    CloseHandle(handle);
    return ended;
}

int CurrentProcessId() { return static_cast<int>(GetCurrentProcessId()); }

#else

int LaunchDetached(const std::string& executable, const std::vector<std::string>& arguments, const std::string& workingDirectory,
                   std::string& error)
{
    // Report the grandchild's id through a pipe: the intermediate child exits at once (no zombie for the caller to reap) and
    // the grandchild, in its own session, is adopted by init and survives the caller.
    int report[2];
    if (pipe(report) != 0) { error = std::string("The server process could not be started: ") + std::strerror(errno) + "."; return 0; }
    const pid_t child = fork();
    if (child < 0) {
        close(report[0]); close(report[1]);
        error = std::string("The server process could not be started: ") + std::strerror(errno) + ".";
        return 0;
    }
    if (child == 0) {
        close(report[0]);
        setsid();
        const pid_t grandchild = fork();
        if (grandchild != 0) {
            const int id = grandchild > 0 ? static_cast<int>(grandchild) : 0;
            [[maybe_unused]] const auto written = write(report[1], &id, sizeof(id));
            _exit(0);
        }
        if (!workingDirectory.empty() && chdir(workingDirectory.c_str()) != 0) _exit(127);
        const int null = open("/dev/null", O_RDWR);
        if (null >= 0) { dup2(null, 0); dup2(null, 1); dup2(null, 2); if (null > 2) close(null); }
        fcntl(report[1], F_SETFD, FD_CLOEXEC);
        std::vector<char*> argv;
        argv.push_back(const_cast<char*>(executable.c_str()));
        for (const auto& argument : arguments) argv.push_back(const_cast<char*>(argument.c_str()));
        argv.push_back(nullptr);
        execv(executable.c_str(), argv.data());
        _exit(127);
    }
    close(report[1]);
    int id = 0;
    const auto received = read(report[0], &id, sizeof(id));
    close(report[0]);
    int status = 0;
    waitpid(child, &status, 0);
    if (received != static_cast<ssize_t>(sizeof(id)) || id <= 0) { error = "The server process could not be started."; return 0; }
    return id;
}

bool IsAlive(int processId)
{
    if (processId <= 0) return false;
    if (kill(static_cast<pid_t>(processId), 0) != 0 && errno == ESRCH) return false;
    // A zombie is not alive. Reap it if it is our own child; otherwise (a detached server belongs to init, or to a subreaper
    // that may be slow) read its state where the system exposes it.
    int status = 0;
    const pid_t reaped = waitpid(static_cast<pid_t>(processId), &status, WNOHANG);
    if (reaped == static_cast<pid_t>(processId)) return false;
#if defined(__linux__)
    if (FILE* stat = std::fopen(("/proc/" + std::to_string(processId) + "/stat").c_str(), "r")) {
        char line[512] = {};
        const bool read = std::fgets(line, sizeof(line), stat) != nullptr;
        std::fclose(stat);
        if (read)
            if (const char* end = std::strrchr(line, ')'); end != nullptr && end[1] == ' ' && end[2] == 'Z') return false;
    }
#endif
    return true;
}

bool ForceTerminate(int processId)
{
    if (processId <= 0) return false;
    if (kill(static_cast<pid_t>(processId), SIGKILL) != 0) return errno == ESRCH;
    for (int i = 0; i < 100 && IsAlive(processId); ++i) usleep(50 * 1000);
    return !IsAlive(processId);
}

int CurrentProcessId() { return static_cast<int>(getpid()); }
#endif
} // namespace ce::hosting::process
