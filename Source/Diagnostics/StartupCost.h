#pragma once

#include <chrono>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>

namespace ce::diagnostics
{
// Where start-up time goes: named one-off work (shader programs, mesh and texture uploads, physics and network setup, asset
// resolving) accumulated by name from any thread and written to the log with the first performance line.
class StartupCost final
{
public:
    class Scope final
    {
    public:
        explicit Scope(const char* name) : name_(name), start_(std::chrono::steady_clock::now()) {}
        ~Scope() { Add(name_, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_).count()); }
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;
    private:
        const char* name_;
        std::chrono::steady_clock::time_point start_;
    };

    static void Add(const char* name, double milliseconds)
    {
        auto& table = Shared();
        const std::lock_guard lock(table.mutex);
        auto& entry = table.entries[name];
        entry.milliseconds += milliseconds;
        ++entry.calls;
    }

    // "name 123.4 ms (7)" per name, comma separated.
    static std::string Summary()
    {
        auto& table = Shared();
        const std::lock_guard lock(table.mutex);
        std::string text;
        for (const auto& [name, entry] : table.entries)
        {
            char line[160];
            std::snprintf(line, sizeof(line), "%s%s %.1f ms (%d)", text.empty() ? "" : ", ", name.c_str(), entry.milliseconds, entry.calls);
            text += line;
        }
        return text;
    }

private:
    struct Entry { double milliseconds = 0.0; int calls = 0; };
    struct Table { std::mutex mutex; std::map<std::string, Entry> entries; };
    static Table& Shared() { static Table table; return table; }
};
} // namespace ce::diagnostics
