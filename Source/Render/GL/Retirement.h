#pragma once

#include <juce_opengl/juce_opengl.h>

#include <cstdint>

namespace ce::gl {

// GL object names belong to the context that created them. Deleting a name from a thread with no current
// context, or with another context current, is undefined: at best it deletes an unrelated object that has the
// same number in the other context, at worst the driver faults. Every GL wrapper therefore remembers its owner
// context and deletes through here: directly when the owner is current, otherwise the name is queued and the
// owner deletes it on its own thread (Drain, each frame and when it closes).
enum class Kind { buffer, vertexArray, texture };

// An owner is one incarnation of a context: the same OpenGLContext object closes and is created again (a window hidden and
// shown, a component re-parented), and its new GL objects share nothing with the old ones, so the owner is a generation
// number, never the context's address. 0 means no context.
using Owner = std::uint64_t;
[[nodiscard]] Owner CurrentOwner() noexcept;
// True when `owner` names an incarnation that has closed: its names mean nothing now (or, worse, mean something else).
[[nodiscard]] bool OwnerGone(Owner owner) noexcept;

// Called from the owning context's callbacks.
void RegisterContext(juce::OpenGLContext* context);
void Drain(juce::OpenGLContext* context);      // owner current: deletes its queued names
void ForgetContext(juce::OpenGLContext* context);  // owner closing and current: drains, then drops anything queued later

void Delete(Kind kind, Owner owner, unsigned int name);

} // namespace ce::gl
