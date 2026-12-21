#pragma once

#include <juce_opengl/juce_opengl.h>

namespace ce::gl {

// GL object names belong to the context that created them. Deleting a name from a thread with no current
// context, or with another context current, is undefined: at best it deletes an unrelated object that has the
// same number in the other context, at worst the driver faults. Every GL wrapper therefore remembers its owner
// context and deletes through here: directly when the owner is current, otherwise the name is queued and the
// owner deletes it on its own thread (Drain, each frame and when it closes).
enum class Kind { buffer, vertexArray, texture };

[[nodiscard]] juce::OpenGLContext* CurrentOwner() noexcept;

// Called from the owning context's callbacks.
void RegisterContext(juce::OpenGLContext* context);
void Drain(juce::OpenGLContext* context);      // owner current: deletes its queued names
void ForgetContext(juce::OpenGLContext* context);  // owner closing and current: drains, then drops anything queued later

void Delete(Kind kind, juce::OpenGLContext* owner, unsigned int name);

} // namespace ce::gl
