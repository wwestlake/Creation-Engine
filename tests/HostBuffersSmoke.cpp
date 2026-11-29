#include "creation/frust/PanicGuard.h"
#include "creation/frust/PluginRuntime.h"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>

// Probe for how FRust Vector<T> and Array<T,N> cross the host boundary. A Vector<T> is a pointer to a header
// { data, length, capacity }; an Array<T,N> is a bare pointer to N * sizeof(T) bytes (see FrustLang LANGUAGE_GAPS.md #3).
namespace {
struct VectorHeader { void* data; std::int64_t length; std::int64_t capacity; };
int failures = 0;
void expect(bool ok, const char* what) { if (!ok) { std::cerr << "FAIL: " << what << '\n'; ++failures; } }

extern "C" std::int64_t host_take_vector_f32(const VectorHeader* v)
{
    expect(v != nullptr, "vector f32 non-null");
    if (!v) return 0;
    const auto* d = static_cast<const float*>(v->data);
    expect(v->length == 5, "vector f32 length 5");
    expect(v->capacity >= v->length, "vector f32 capacity >= length");
    expect(d[0] == 1.5f && d[4] == 5.5f, "vector f32 contents");
    return v->length;
}

extern "C" std::int64_t host_take_vector_i64(const VectorHeader* v)
{
    expect(v != nullptr && v->length == 3, "vector i64 length 3");
    if (!v) return 0;
    const auto* d = static_cast<const std::int64_t*>(v->data);
    expect(d[0] == 10 && d[2] == 30, "vector i64 contents");
    return v->length;
}

extern "C" std::int64_t host_take_array_f32(const float* a, std::int64_t count)
{
    expect(a != nullptr && count == 8, "array f32 pointer and count");
    if (!a) return 0;
    expect(a[0] == 0.5f && a[1] == 1.5f && a[7] == 7.5f && a[2] == 0.0f, "array f32 contents, zero-filled middle");
    return count;
}

extern "C" std::int64_t host_fill_array_f32(float* a, std::int64_t count)
{
    for (std::int64_t i = 0; i < count; ++i) a[i] = static_cast<float>(i) * 2.0f;
    return count;
}
} // namespace

int main(int argc, char** argv)
{
    creation::frust::PluginRuntime runtime("creation-engine");
    runtime.registerHostFunction("host_take_vector_f32", reinterpret_cast<void*>(&host_take_vector_f32));
    runtime.registerHostFunction("host_take_vector_i64", reinterpret_cast<void*>(&host_take_vector_i64));
    runtime.registerHostFunction("host_take_array_f32", reinterpret_cast<void*>(&host_take_array_f32));
    runtime.registerHostFunction("host_fill_array_f32", reinterpret_cast<void*>(&host_fill_array_f32));
    std::string error;
    if (!runtime.load(CE_HOST_BUFFERS_PLUGIN, error)) { std::cerr << "load failed: " << error << '\n'; return 1; }

    using I64Fn = std::int64_t (*)();
    using F32Fn = float (*)();
    const auto call = [&](const char* name) {
        const auto fn = reinterpret_cast<I64Fn>(runtime.getFunction(name));
        if (!fn) { std::cerr << "missing " << name << '\n'; ++failures; return std::int64_t{-1}; }
        return fn();
    };
    // Out-of-bounds Vector reads must panic (exit 1), so they run in a child process selected by argument.
    if (argc > 1) { call(argv[1]); return 0; } // reaching here means the read did not panic
    expect(call("read_in_bounds") == 3, "in-bounds Vector reads");
    for (const char* name : {"read_oob_bracket", "read_oob_get"}) {
        const std::string command = std::string("\"") + argv[0] + "\" " + name + " >nul 2>&1";
        expect(std::system(command.c_str()) != 0, "out-of-bounds Vector read panics");
    }
    // Guarded invocations: a panic ends only that invocation and the host process survives.
    const auto guardedCall = [&](const char* name, std::int64_t& result) {
        const auto fn = reinterpret_cast<I64Fn>(runtime.getFunction(name));
        return creation::frust::RunGuarded(name, [&] { result = fn(); });
    };
    std::int64_t value = 0;
    int handled = 0;
    bool sawRecoverable = false;
    std::string sawLabel;
    creation::frust::SetPanicHandler([&](const creation::frust::PanicInfo& info) {
        ++handled; sawRecoverable = info.recoverable; sawLabel = info.label;
        return creation::frust::PanicAction::terminateInvocation;
    });
    for (const char* name : {"read_oob_bracket", "read_oob_get"}) {
        const auto fault = guardedCall(name, value);
        expect(fault.has_value(), "guarded out-of-bounds read reports a fault");
        expect(fault && fault->message.find("Vector index out of bounds") != std::string::npos, "fault carries the panic message");
    }
    expect(handled == 2 && sawRecoverable && sawLabel == "read_oob_get", "custom handler saw both panics with label and recoverable");
    expect(!guardedCall("read_in_bounds", value).has_value() && value == 3, "guarded call works after a faulted invocation");
    for (int i = 0; i < 3; ++i) expect(guardedCall("read_oob_get", value).has_value(), "repeated faults recover repeatedly");
    creation::frust::SetPanicHandler({});
    expect(guardedCall("read_oob_bracket", value).has_value(), "default handler recovers a guarded panic");
    expect(!guardedCall("send_array_f32", value).has_value() && value == 8, "default handler leaves later calls working");
    expect(call("send_vector_f32") == 5, "send_vector_f32 result");
    expect(call("send_vector_i64") == 3, "send_vector_i64 result");
    expect(call("send_array_f32") == 8, "send_array_f32 result");
    const auto fill = reinterpret_cast<F32Fn>(runtime.getFunction("fill_array_f32"));
    expect(fill != nullptr && fill() == 6.0f, "host writes into plugin-owned array");
    if (failures == 0) std::cout << "host buffer interop passed\n";
    return failures == 0 ? 0 : 1;
}
