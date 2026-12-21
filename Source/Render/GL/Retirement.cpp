#include "Render/GL/Retirement.h"

#include <algorithm>
#include <mutex>
#include <map>
#include <set>
#include <atomic>
#include <utility>
#include <vector>

using namespace juce::gl;

namespace ce::gl {
namespace {
struct State {
    std::mutex mutex;
    std::map<juce::OpenGLContext*, Owner> live;   // each registered context and its current incarnation
    std::set<Owner> liveOwners;
    Owner next = 0;
    std::vector<std::pair<Owner, std::pair<Kind, unsigned int>>> queued;
};
// Never destroyed: static destruction order must not matter to GL objects that die late.
State& S() { static auto* state = new State(); return *state; }

void DeleteNow(Kind kind, unsigned int name) {
    switch (kind) {
        case Kind::buffer: glDeleteBuffers(1, &name); break;
        case Kind::vertexArray: glDeleteVertexArrays(1, &name); break;
        case Kind::texture: glDeleteTextures(1, &name); break;
    }
}
} // namespace

namespace { std::atomic<std::uint64_t> gEpoch{ 1 }; }

Owner CurrentOwner() noexcept {
    // The lookup takes a lock, so each thread keeps its last answer until a context registers or closes.
    thread_local juce::OpenGLContext* cachedContext = nullptr;
    thread_local Owner cachedOwner = 0;
    thread_local std::uint64_t cachedEpoch = 0;
    auto* context = juce::OpenGLContext::getCurrentContext();
    const auto epoch = gEpoch.load(std::memory_order_acquire);
    if (context != cachedContext || epoch != cachedEpoch) {
        cachedContext = context;
        cachedEpoch = epoch;
        cachedOwner = 0;
        if (context != nullptr) {
            std::lock_guard<std::mutex> lock(S().mutex);
            if (const auto found = S().live.find(context); found != S().live.end()) cachedOwner = found->second;
        }
    }
    return cachedOwner;
}

bool OwnerGone(Owner owner) noexcept {
    if (owner == 0) return false;
    if (owner == CurrentOwner()) return false;
    std::lock_guard<std::mutex> lock(S().mutex);
    return !S().liveOwners.contains(owner);
}

void RegisterContext(juce::OpenGLContext* context) {
    std::lock_guard<std::mutex> lock(S().mutex);
    const auto owner = ++S().next;
    S().live[context] = owner;
    S().liveOwners.insert(owner);
    gEpoch.fetch_add(1, std::memory_order_release);
}

void Drain(juce::OpenGLContext* context) {
    std::vector<std::pair<Kind, unsigned int>> mine;
    {
        std::lock_guard<std::mutex> lock(S().mutex);
        auto& q = S().queued;
        if (q.empty()) return;
        const auto found = S().live.find(context);
        if (found == S().live.end()) return;
        for (auto it = q.begin(); it != q.end();) {
            if (it->first == found->second) { mine.push_back(it->second); it = q.erase(it); }
            else ++it;
        }
    }
    for (const auto& [kind, name] : mine) DeleteNow(kind, name);
}

void ForgetContext(juce::OpenGLContext* context) {
    Drain(context);
    std::lock_guard<std::mutex> lock(S().mutex);
    if (const auto found = S().live.find(context); found != S().live.end()) {
        const auto owner = found->second;
        S().liveOwners.erase(owner);
        S().live.erase(found);
        auto& q = S().queued;
        q.erase(std::remove_if(q.begin(), q.end(), [owner](const auto& entry) { return entry.first == owner; }), q.end());
    }
    gEpoch.fetch_add(1, std::memory_order_release);
}

void Delete(Kind kind, Owner owner, unsigned int name) {
    if (name == 0) return;
    if (owner != 0 && CurrentOwner() == owner) { DeleteNow(kind, name); return; }
    std::lock_guard<std::mutex> lock(S().mutex);
    if (owner == 0 || !S().liveOwners.contains(owner)) return;   // its context is gone: the driver freed the name with it
    S().queued.push_back({ owner, { kind, name } });
}

} // namespace ce::gl
