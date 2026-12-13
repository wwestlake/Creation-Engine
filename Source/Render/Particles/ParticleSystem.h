#pragma once

#include <functional>
#include <array>
#include <cstdint>
#include <memory>
#include <random>
#include <unordered_map>
#include <vector>

#include <JuceHeader.h>

#include "Render/FrameSnapshot.h"
#include "Render/Particles/ParticleCollision.h"
#include "Render/Scene/Camera.h"

namespace ce {

class ShaderComposer;

// The render thread's particles. Update() advances every emitter in the latest snapshot by the frame time: it applies
// restarts, bursts and one-shot spawns, emits new particles from the emitter's shape along its local +Y, and moves
// particles under gravity, force and drag, bouncing them when asked off a horizontal plane and the scene's collision
// geometry (ParticleCollision). Particles live here between
// snapshots, keyed by emitter id; an emitter that leaves the snapshot is dropped. One-shot spawns become temporary
// emitters that end when their last particle dies.
//
// DrawSprites() draws the sprite emitters (billboard, stretched, horizontal) as instanced quads, back to front between
// emitters and, for translucent ones, between particles; additive ones need no order. Depth is tested, not written.
// MeshInstances() gives the mesh emitters' particles as model matrices for the lit mesh pass.
class ParticleSystem final {
public:
    struct DrawContext {
        const Camera& camera;
        juce::Vector3D<float> eyePosition;
        bool hdrOutput = false;
        std::array<float, 3> fogColour{};
        float fogDensity = 0.0f;
        std::function<void(juce::OpenGLShaderProgram&)> applyMedium;   // environmental volume uniforms (library/medium.glsl)
    };

    struct MeshInstances {
        std::shared_ptr<Mesh> mesh;
        std::shared_ptr<Material> material;
        std::vector<float> matrices;   // 16 floats per particle, column-major
        std::size_t count = 0;
    };

    // `fresh`: the snapshot is new this frame, so its requests (bursts, restarts, spawns) apply.
    void Update(const std::vector<render::ParticleEmitterSnapshot>& emitters,
                const std::vector<render::ParticleColliderSnapshot>& colliders, float deltaSeconds, bool fresh);
    void DrawSprites(ShaderComposer& composer, const juce::OpenGLContext& context, const DrawContext& draw);
    std::vector<MeshInstances> CollectMeshInstances() const;
    void Release();

    int ParticleCount() const { return particleCount_; }
    int EmitterCount() const { return static_cast<int>(emitters_.size()); }
    int SpriteDraws() const { return spriteDraws_; }
    int CollisionShapes() const { return collision_.ShapeCount(); }

    static constexpr int kMaxParticlesPerEmitter = 10000;
    static constexpr int kMaxTemporaryEmitters = 64;

private:
    struct Particle {
        juce::Vector3D<float> position, velocity, axis{ 0.0f, 1.0f, 0.0f };
        float age = 0.0f, life = 1.0f, rotation = 0.0f, spin = 0.0f;
    };
    struct Emitter {
        scene::ParticleEmitter settings;
        juce::Matrix3D<float> world;
        const gl::Texture2D* texture = nullptr;
        std::shared_ptr<Mesh> mesh;
        std::shared_ptr<Material> material;
        std::vector<Particle> particles;
        std::mt19937 random;
        float time = 0.0f;           // into the current loop
        float emitDebt = 0.0f;       // fractional particles owed by the rate
        bool emittedLoopBurst = false;
        bool finished = false;       // one-shot that has stopped emitting
        bool temporary = false;
        int restartSerial = 0;
        bool seen = false;
    };

    void Restart(Emitter& emitter, std::uint32_t id);
    void Emit(Emitter& emitter, int count, const juce::Matrix3D<float>& world);
    void Step(Emitter& emitter, float dt);
    float Uniform(Emitter& emitter, float low, float high);

    std::unordered_map<std::uint32_t, Emitter> emitters_;
    std::vector<Emitter> temporaries_;
    ParticleCollision collision_;
    unsigned int instanceBuffer_ = 0, vertexArray_ = 0;
    std::array<juce::OpenGLShaderProgram*, 2> programs_{};   // without / with texture
    std::vector<float> instanceData_;
    int particleCount_ = 0;
    int spriteDraws_ = 0;
};

} // namespace ce
