#include "ThreadStackSampler.h"

#if defined(_WIN64)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dbghelp.h>
#include <cstdint>
#include <cstdio>
#include <mutex>

#pragma comment(lib, "dbghelp.lib")

namespace ce::diagnostics
{
namespace
{
std::once_flag symbolsOnce;

void initialiseSymbols()
{
    std::call_once(symbolsOnce, [] {
        SymSetOptions(SYMOPT_DEFERRED_LOADS | SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS);
        SymInitialize(GetCurrentProcess(), nullptr, TRUE);
    });
}
} // namespace

std::string sampleThreadStack(unsigned long threadId, int maxFrames)
{
    if (maxFrames > 32) maxFrames = 32;
    HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, threadId);
    if (!thread) return {};
    initialiseSymbols(); // before the suspend: it allocates and takes locks

    DWORD64 frames[32] = {};
    int count = 0;
    if (SuspendThread(thread) != static_cast<DWORD>(-1)) {
        CONTEXT context{};
        context.ContextFlags = CONTEXT_FULL;
        if (GetThreadContext(thread, &context)) {
            // Unwind with the loader's own tables; nothing here allocates.
            for (; count < maxFrames && context.Rip != 0; ++count) {
                frames[count] = context.Rip;
                DWORD64 imageBase = 0;
                const auto* entry = RtlLookupFunctionEntry(context.Rip, &imageBase, nullptr);
                if (!entry) {
                    if (context.Rsp == 0) break;
                    context.Rip = *reinterpret_cast<DWORD64*>(context.Rsp); // leaf frame without unwind data
                    context.Rsp += 8;
                    continue;
                }
                void* handlerData = nullptr;
                DWORD64 establisher = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, context.Rip, const_cast<PRUNTIME_FUNCTION>(entry), &context,
                                 &handlerData, &establisher, nullptr);
            }
        }
        ResumeThread(thread);
    }
    CloseHandle(thread);

    std::string text;
    const HANDLE process = GetCurrentProcess();
    alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 256] = {};
    for (int i = 0; i < count; ++i) {
        auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
        symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
        symbol->MaxNameLen = 255;
        DWORD64 displacement = 0;
        char module[MAX_PATH] = {};
        const DWORD64 base = SymGetModuleBase64(process, frames[i]);
        if (base) GetModuleFileNameA(reinterpret_cast<HMODULE>(base), module, MAX_PATH);
        const char* moduleName = module;
        for (const char* c = module; *c; ++c) if (*c == '\\' || *c == '/') moduleName = c + 1;
        char line[512];
        if (SymFromAddr(process, frames[i], &displacement, symbol))
            std::snprintf(line, sizeof line, "    %s!%s+0x%llx\n", moduleName, symbol->Name, static_cast<unsigned long long>(displacement));
        else
            std::snprintf(line, sizeof line, "    %s!0x%llx\n", moduleName, static_cast<unsigned long long>(frames[i]));
        text += line;
    }
    return text;
}
} // namespace ce::diagnostics
#else
namespace ce::diagnostics { std::string sampleThreadStack(unsigned long, int) { return {}; } }
#endif
