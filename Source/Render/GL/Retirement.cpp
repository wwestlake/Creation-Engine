#include "Render/GL/Retirement.h"

#include <algorithm>
#include <mutex>
#include <set>
#include <utility>
#include <vector>

using namespace juce::gl;

namespace ce::gl {
namespace {
struct State {
    std::mutex mutex;
    std::set<juce::OpenGLContext*> live;
    std::vector<std::pair<juce::OpenGLContext*, std::pair<Kind, unsigned int>>> queued;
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

juce::OpenGLContext* CurrentOwner() noexcept { return juce::OpenGLContext::getCurrentContext(); }

void RegisterContext(juce::OpenGLContext* context) {
    std::lock_guard<std::mutex> lock(S().mutex);
    S().live.insert(context);
}

void Drain(juce::OpenGLContext* context) {
    std::vector<std::pair<Kind, unsigned int>> mine;
    {
        std::lock_guard<std::mutex> lock(S().mutex);
        auto& q = S().queued;
        if (q.empty()) return;
        for (auto it = q.begin(); it != q.end();) {
            if (it->first == context) { mine.push_back(it->second); it = q.erase(it); }
            else ++it;
        }
    }
    for (const auto& [kind, name] : mine) DeleteNow(kind, name);
}

void ForgetContext(juce::OpenGLContext* context) {
    Drain(context);
    std::lock_guard<std::mutex> lock(S().mutex);
    S().live.erase(context);
}

void Delete(Kind kind, juce::OpenGLContext* owner, unsigned int name) {
    if (name == 0) return;
    if (CurrentOwner() == owner && owner != nullptr) { DeleteNow(kind, name); return; }
    std::lock_guard<std::mutex> lock(S().mutex);
    if (owner == nullptr || !S().live.contains(owner)) return;   // its context is gone: the driver freed the name with it
    S().queued.push_back({ owner, { kind, name } });
}

} // namespace ce::gl
