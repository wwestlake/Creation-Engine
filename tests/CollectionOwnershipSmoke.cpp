#include "creation/frust/PluginRuntime.h"
#include "Diagnostics.h"
#include "DiskLoader.h"

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

// FrustLang#47: FRust Array and Vector ownership. Every function in CollectionOwnership.frust returns a hand-predicted
// value, and running each one many times must leave no FRust allocation unfreed. Each program in
// tests/plugins/ownership must be rejected at compile time with the named diagnostic.
namespace {
struct VectorHeader { const std::int64_t* data; std::int64_t length; std::int64_t capacity; };
int failures = 0;
void expect(bool ok, const std::string& what) { if (!ok) { std::cerr << "FAIL: " << what << '\n'; ++failures; } }

extern "C" std::int64_t host_sum(const VectorHeader* v)
{
    std::int64_t sum = 0;
    for (std::int64_t i = 0; v != nullptr && i < v->length; ++i) sum += v->data[i];
    return sum;
}

extern "C" std::int64_t host_sum_array(const std::int64_t* a)
{
    return a == nullptr ? 0 : a[0] + a[1] + a[2] + a[3];
}

// The known-leak control hands its struct to the host so the optimiser cannot delete the allocation.
extern "C" std::int64_t host_read_point(const std::int64_t* point) { return point == nullptr ? 0 : point[0]; }

// The plugin's malloc/realloc/free are bound to these counting wrappers (host functions are defined ahead of the
// process's own symbols), so `live` is exactly the number of FRust allocations not yet freed.
std::int64_t live = 0;
std::int64_t allocations = 0;
extern "C" void* counting_malloc(std::size_t size)
{
    void* p = std::malloc(size);
    if (p) { ++live; ++allocations; }
    return p;
}
// The JIT optimiser folds "malloc then zero" into calloc, so calloc has to be counted too.
extern "C" void* counting_calloc(std::size_t count, std::size_t size)
{
    void* p = std::calloc(count, size);
    if (p) { ++live; ++allocations; }
    return p;
}
extern "C" void* counting_realloc(void* old, std::size_t size)
{
    void* p = std::realloc(old, size);
    if (!old && p) { ++live; ++allocations; }
    return p;
}
extern "C" void counting_free(void* p)
{
    if (p) --live;
    std::free(p);
}
std::int64_t liveBlocks() { return live; }
} // namespace

int main(int argc, char** argv)
{
    // `CreationEngineCollectionOwnershipSmoke <file.frust>...` only compiles the given programs and reports each one
    // (used to check every Suite FRust source against the ownership rules).
    if (argc > 1) {
        int bad = 0;
        for (int i = 1; i < argc; ++i) {
            // Compile to an object file only: host functions, manifests and plugin init are not involved, so this
            // checks the source against the compiler (ownership rules included) and nothing else.
            const auto object = (std::filesystem::temp_directory_path() / "frust_ownership_check.obj").string();
            std::ostringstream diagnostics;
            bool ok = false;
            {
                frust::DiagnosticCapture capture(diagnostics);
                ok = frust::CompileFilesToObjectFile({argv[i]}, object, "", false);
            }
            std::cout << (ok ? "OK   " : "FAIL ") << argv[i] << '\n';
            if (!ok) { ++bad; std::cout << diagnostics.str(); }
        }
        return bad == 0 ? 0 : 1;
    }

    creation::frust::PluginRuntime runtime("creation-engine");
    runtime.registerHostFunction("host_sum", reinterpret_cast<void*>(&host_sum));
    runtime.registerHostFunction("host_sum_array", reinterpret_cast<void*>(&host_sum_array));
    runtime.registerHostFunction("host_read_point", reinterpret_cast<void*>(&host_read_point));
    runtime.registerHostFunction("malloc", reinterpret_cast<void*>(&counting_malloc));
    runtime.registerHostFunction("calloc", reinterpret_cast<void*>(&counting_calloc));
    runtime.registerHostFunction("realloc", reinterpret_cast<void*>(&counting_realloc));
    runtime.registerHostFunction("free", reinterpret_cast<void*>(&counting_free));
    std::string error;
    if (!runtime.load(CE_COLLECTION_OWNERSHIP_PLUGIN, error)) { std::cerr << "load failed: " << error << '\n'; return 1; }

    using I64Fn = std::int64_t (*)();
    const std::vector<std::pair<const char*, std::int64_t>> cases = {
        {"scope_exit", 6}, {"loop_iterations", 4950}, {"early_return", 17}, {"break_continue", 16},
        {"move_let", 10}, {"returned_owned", 10}, {"temporaries", 20}, {"reassign", 10},
        {"conditional_move", 6}, {"borrowed_param", 10}, {"arrays", 40}, {"if_temporaries", 9},
        {"match_temporaries", 10}, {"block_tail", 7}, {"own_struct_field", 13}, {"shared_struct_field", 6},
        {"while_condition", 1}, {"borrow_alias", 5}, {"churn", 49995000},
    };
    constexpr int runs = 2000;
    const auto probe = reinterpret_cast<I64Fn>(runtime.getFunction("scope_exit"));
    if (probe) probe();
    expect(allocations > 0, "the plugin's allocations are counted (malloc is bound to the counting wrapper)");
    for (const auto& [name, expected] : cases) {
        const auto fn = reinterpret_cast<I64Fn>(runtime.getFunction(name));
        if (!fn) { expect(false, std::string("missing ") + name); continue; }
        expect(fn() == expected, std::string(name) + " returns " + std::to_string(expected));
        const auto before = liveBlocks();
        for (int i = 0; i < runs; ++i) fn();
        const auto leaked = liveBlocks() - before;
        expect(leaked == 0, std::string(name) + " leaves " + std::to_string(leaked) + " heap blocks after " + std::to_string(runs) + " runs");
    }

    {
        // Control: a known leak (plain struct literals are not freed yet) must show up as one allocation per run.
        const auto leaky = reinterpret_cast<I64Fn>(runtime.getFunction("known_leak"));
        const auto before = liveBlocks();
        for (int i = 0; leaky && i < runs; ++i) leaky();
        expect(leaky && liveBlocks() - before == runs, "the leak check sees a known leak (" + std::to_string(liveBlocks() - before) + ")");
    }

    const std::vector<std::pair<const char*, const char*>> rejected = {
        {"use_after_move", "was moved"},
        {"return_borrowed_param", "only return an Array or Vector it owns"},
        {"move_in_loop", "inside a loop it was declared outside of"},
        {"assign_borrowed", "borrows an Array or Vector it doesn't own"},
        {"assign_immutable", "cannot assign to immutable"},
        {"move_while_borrowed", "while a borrow of it is in scope"},
        {"closure_capture", "closure can't capture"},
        {"borrow_outlives_block", "freed when the block ends"},
        {"mixed_branches", "new in some branches and borrowed in others"},
        {"host_returns_vector", "can't return an Array or Vector"},
        {"nested_collection", "collections of collections are not supported"},
        {"store_borrow_in_field", "needs an Array or Vector it can own"},
    };
    const std::filesystem::path negativeDir = CE_COLLECTION_OWNERSHIP_NEGATIVE_DIR;
    for (const auto& [name, message] : rejected) {
        creation::frust::PluginRuntime bad("creation-engine");
        std::string why;
        std::ostringstream diagnostics;
        bool loaded = false;
        {
            frust::DiagnosticCapture capture(diagnostics);
            loaded = bad.load((negativeDir / (std::string(name) + ".frust")).string(), why);
        }
        why += "\n" + diagnostics.str();
        expect(!loaded, std::string(name) + " is rejected");
        expect(why.find(message) != std::string::npos, std::string(name) + " reports \"" + message + "\" (got: " + why + ")");
    }
    if (failures == 0) std::cout << "collection ownership passed\n";
    return failures == 0 ? 0 : 1;
}
