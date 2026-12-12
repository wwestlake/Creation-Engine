#include "Render/Particles/ParticleSystem.h"

#include <algorithm>
#include <cmath>

#include "Render/GL/Texture2D.h"
#include "Render/Shaders/ShaderComposer.h"

using namespace juce::gl;

namespace ce {

namespace {
using Vec = juce::Vector3D<float>;
constexpr int kFloatsPerParticle = 16;

Vec TransformPoint(const juce::Matrix3D<float>& m, Vec p)
{
    return { m.mat[0] * p.x + m.mat[4] * p.y + m.mat[8] * p.z + m.mat[12],
             m.mat[1] * p.x + m.mat[5] * p.y + m.mat[9] * p.z + m.mat[13],
             m.mat[2] * p.x + m.mat[6] * p.y + m.mat[10] * p.z + m.mat[14] };
}

Vec TransformDirection(const juce::Matrix3D<float>& m, Vec d)
{
    return { m.mat[0] * d.x + m.mat[4] * d.y + m.mat[8] * d.z,
             m.mat[1] * d.x + m.mat[5] * d.y + m.mat[9] * d.z,
             m.mat[2] * d.x + m.mat[6] * d.y + m.mat[10] * d.z };
}

// World direction into the emitter's local frame (rotation only; the frame's axes are normalised first).
Vec InverseRotate(const juce::Matrix3D<float>& m, Vec d)
{
    Vec x{ m.mat[0], m.mat[1], m.mat[2] }, y{ m.mat[4], m.mat[5], m.mat[6] }, z{ m.mat[8], m.mat[9], m.mat[10] };
    const auto unit = [](Vec v) { const float l = v.length(); return l > 1e-6f ? v / l : v; };
    x = unit(x); y = unit(y); z = unit(z);
    return { x * d, y * d, z * d };
}

Vec Mix(Vec a, Vec b, float t) { return a + (b - a) * t; }
Vec FromEngine(const engine::Vec3& v) { return { v.x, v.y, v.z }; }
} // namespace

float ParticleSystem::Uniform(Emitter& emitter, float low, float high)
{
    if (!(high > low)) return low;
    return std::uniform_real_distribution<float>(low, high)(emitter.random);
}

void ParticleSystem::Restart(Emitter& emitter, std::uint32_t id)
{
    emitter.particles.clear();
    emitter.random.seed(static_cast<std::uint32_t>(emitter.settings.seed) ^ (id * 2654435761u));
    emitter.time = 0.0f;
    emitter.emitDebt = 0.0f;
    emitter.emittedLoopBurst = false;
    emitter.finished = false;
    // A prewarmed looping emitter starts with a full loop of particles already in the air.
    if (emitter.settings.prewarm && emitter.settings.looping && emitter.settings.playing) {
        const float duration = std::clamp(emitter.settings.duration, 0.05f, 30.0f);
        for (float t = 0.0f; t < duration; t += 1.0f / 30.0f) Step(emitter, 1.0f / 30.0f);
    }
}

void ParticleSystem::Emit(Emitter& emitter, int count, const juce::Matrix3D<float>& world)
{
    const auto& s = emitter.settings;
    const int capacity = std::clamp(s.maxParticles, 0, kMaxParticlesPerEmitter);
    count = std::min(count, capacity - static_cast<int>(emitter.particles.size()));
    const float twoPi = juce::MathConstants<float>::twoPi;
    for (int i = 0; i < count; ++i) {
        Vec position{}, direction{ 0.0f, 1.0f, 0.0f };
        const auto randomUnit = [&] {
            const float z = Uniform(emitter, -1.0f, 1.0f), a = Uniform(emitter, 0.0f, twoPi), r = std::sqrt(std::max(0.0f, 1.0f - z * z));
            return Vec{ r * std::cos(a), z, r * std::sin(a) };
        };
        switch (s.shape) {
        case scene::ParticleEmitter::Shape::point:
            direction = randomUnit();
            break;
        case scene::ParticleEmitter::Shape::sphere:
            direction = randomUnit();
            position = direction * (std::max(0.0f, s.radius) * std::cbrt(Uniform(emitter, 0.0f, 1.0f)));
            break;
        case scene::ParticleEmitter::Shape::box:
            position = { Uniform(emitter, -0.5f, 0.5f) * s.boxSize.x, Uniform(emitter, -0.5f, 0.5f) * s.boxSize.y,
                         Uniform(emitter, -0.5f, 0.5f) * s.boxSize.z };
            break;
        case scene::ParticleEmitter::Shape::cone: {
            const float r = std::max(0.0f, s.radius) * std::sqrt(Uniform(emitter, 0.0f, 1.0f)), a = Uniform(emitter, 0.0f, twoPi);
            position = { r * std::cos(a), 0.0f, r * std::sin(a) };
            const float angle = juce::degreesToRadians(std::clamp(s.coneAngleDegrees, 0.0f, 180.0f));
            const float cosTheta = 1.0f - Uniform(emitter, 0.0f, 1.0f) * (1.0f - std::cos(angle));
            const float sinTheta = std::sqrt(std::max(0.0f, 1.0f - cosTheta * cosTheta)), phi = Uniform(emitter, 0.0f, twoPi);
            direction = { sinTheta * std::cos(phi), cosTheta, sinTheta * std::sin(phi) };
            break;
        }
        }
        Particle particle;
        particle.life = std::max(0.02f, Uniform(emitter, std::min(s.lifetimeMin, s.lifetimeMax), std::max(s.lifetimeMin, s.lifetimeMax)));
        const float speed = Uniform(emitter, std::min(s.speedMin, s.speedMax), std::max(s.speedMin, s.speedMax));
        if (s.worldSpace) {
            particle.position = TransformPoint(world, position);
            auto worldDirection = TransformDirection(world, direction);
            const float length = worldDirection.length();
            particle.velocity = (length > 1e-6f ? worldDirection / length : direction) * speed;
        } else {
            particle.position = position;
            particle.velocity = direction * speed;
        }
        particle.rotation = Uniform(emitter, 0.0f, twoPi);
        particle.spin = juce::degreesToRadians(Uniform(emitter, std::min(s.spinMin, s.spinMax), std::max(s.spinMin, s.spinMax)));
        particle.axis = randomUnit();
        emitter.particles.push_back(particle);
    }
}

void ParticleSystem::Step(Emitter& emitter, float dt)
{
    const auto& s = emitter.settings;
    if (s.playing && !emitter.finished) {
        if (!emitter.emittedLoopBurst) {
            if (s.burst > 0) Emit(emitter, s.burst, emitter.world);
            emitter.emittedLoopBurst = true;
        }
        emitter.emitDebt += std::max(0.0f, s.rate) * dt;
        const int count = static_cast<int>(emitter.emitDebt);
        emitter.emitDebt -= static_cast<float>(count);
        if (count > 0) Emit(emitter, count, emitter.world);
        emitter.time += dt;
        const float duration = std::max(0.05f, s.duration);
        if (emitter.time >= duration) {
            if (s.looping) {
                emitter.time = std::fmod(emitter.time, duration);
                emitter.emittedLoopBurst = false;
            } else {
                emitter.finished = true;
            }
        }
    }

    Vec acceleration = FromEngine(s.force) + Vec{ 0.0f, -9.81f * s.gravityScale, 0.0f };
    if (!s.worldSpace) acceleration = InverseRotate(emitter.world, acceleration);
    const float keep = std::max(0.0f, 1.0f - std::max(0.0f, s.drag) * dt);
    auto& particles = emitter.particles;
    for (std::size_t i = 0; i < particles.size();) {
        auto& p = particles[i];
        p.age += dt;
        if (p.age >= p.life) {
            p = particles.back();
            particles.pop_back();
            continue;
        }
        p.velocity = (p.velocity + acceleration * dt) * keep;
        const Vec previous = p.position;
        p.position += p.velocity * dt;
        p.rotation += p.spin * dt;
        if (s.collide) {
            // The collision plane is in world space: local-space particles are tested where they are drawn.
            const float worldY = s.worldSpace ? p.position.y : TransformPoint(emitter.world, p.position).y;
            if (worldY < s.collisionHeight && s.worldSpace && p.velocity.y < 0.0f) {
                p.position.y = s.collisionHeight;
                p.velocity.y = -p.velocity.y * std::clamp(s.bounce, 0.0f, 1.0f);
                p.velocity.x *= 0.8f;
                p.velocity.z *= 0.8f;
                p.spin *= 0.7f;
            }
            // The scene's collision geometry (world-space particles).
            if (s.worldSpace && !collision_.Empty() && collision_.Resolve(previous, p.position, p.velocity, s.bounce)) p.spin *= 0.7f;
        }
        ++i;
    }
}

void ParticleSystem::Update(const std::vector<render::ParticleEmitterSnapshot>& emitters,
                            const std::vector<render::ParticleColliderSnapshot>& colliders, float deltaSeconds, bool fresh)
{
    if (fresh) collision_.Prepare(colliders);
    const float dt = std::clamp(deltaSeconds, 0.0f, 0.1f);
    for (auto& [id, emitter] : emitters_) emitter.seen = false;
    for (const auto& snapshot : emitters) {
        const bool created = emitters_.find(snapshot.id) == emitters_.end();
        auto& emitter = emitters_[snapshot.id];
        emitter.seen = true;
        emitter.settings = snapshot.settings;
        emitter.world = snapshot.worldTransform;
        emitter.texture = snapshot.texture;
        emitter.mesh = snapshot.mesh;
        emitter.material = snapshot.material;
        // A restart is a rise in the serial. A fall is the component being made again (a game client's keyframe restores
        // the scene, and the serial is not saved), which is not a restart.
        if (created || (fresh && snapshot.restartSerial > emitter.restartSerial)) {
            emitter.restartSerial = snapshot.restartSerial;
            Restart(emitter, snapshot.id);
        } else if (fresh && snapshot.restartSerial < emitter.restartSerial) {
            emitter.restartSerial = snapshot.restartSerial;
        }
        if (!fresh) continue;
        if (snapshot.burst > 0) Emit(emitter, snapshot.burst, emitter.world);
        // One-shot copies: the template's settings and orientation at the requested world position, emitting once.
        for (const auto& spawn : snapshot.spawns) {
            if (static_cast<int>(temporaries_.size()) >= kMaxTemporaryEmitters) break;
            Emitter copy;
            copy.settings = snapshot.settings;
            copy.settings.worldSpace = true;
            copy.world = snapshot.worldTransform;
            copy.world.mat[12] = spawn[0];
            copy.world.mat[13] = spawn[1];
            copy.world.mat[14] = spawn[2];
            copy.texture = snapshot.texture;
            copy.mesh = snapshot.mesh;
            copy.material = snapshot.material;
            copy.temporary = true;
            copy.finished = true;
            copy.random.seed(static_cast<std::uint32_t>(temporaries_.size() * 7919u + snapshot.id) ^ static_cast<std::uint32_t>(spawn[0] * 1000.0f));
            const int count = spawn[3] > 0.0f ? static_cast<int>(spawn[3]) : std::max(1, snapshot.settings.burst);
            Emit(copy, count, copy.world);
            temporaries_.push_back(std::move(copy));
        }
    }
    for (auto it = emitters_.begin(); it != emitters_.end();) {
        if (!it->second.seen) { it = emitters_.erase(it); continue; }
        Step(it->second, dt);
        ++it;
    }
    for (auto& temporary : temporaries_) Step(temporary, dt);
    std::erase_if(temporaries_, [](const Emitter& e) { return e.particles.empty(); });

    particleCount_ = 0;
    for (const auto& [id, emitter] : emitters_) particleCount_ += static_cast<int>(emitter.particles.size());
    for (const auto& emitter : temporaries_) particleCount_ += static_cast<int>(emitter.particles.size());
}

std::vector<ParticleSystem::MeshInstances> ParticleSystem::CollectMeshInstances() const
{
    std::vector<MeshInstances> result;
    const auto collect = [&](const Emitter& emitter) {
        if (emitter.settings.renderMode != scene::ParticleEmitter::RenderMode::mesh || !emitter.mesh || !emitter.material
            || emitter.particles.empty())
            return;
        MeshInstances instances;
        instances.mesh = emitter.mesh;
        instances.material = emitter.material;
        instances.matrices.reserve(emitter.particles.size() * 16);
        const auto& s = emitter.settings;
        for (const auto& p : emitter.particles) {
            const float t = p.age / p.life;
            const float size = std::max(0.0f, s.sizeStart + (s.sizeEnd - s.sizeStart) * t);
            const Vec position = s.worldSpace ? p.position : TransformPoint(emitter.world, p.position);
            // Rotation about the particle's own axis (Rodrigues), scaled by its size.
            const Vec a = p.axis;
            const float c = std::cos(p.rotation), sn = std::sin(p.rotation), k = 1.0f - c;
            const float r[9] = { c + a.x * a.x * k,       a.y * a.x * k + a.z * sn, a.z * a.x * k - a.y * sn,
                                 a.x * a.y * k - a.z * sn, c + a.y * a.y * k,       a.z * a.y * k + a.x * sn,
                                 a.x * a.z * k + a.y * sn, a.y * a.z * k - a.x * sn, c + a.z * a.z * k };
            const float m[16] = { r[0] * size, r[1] * size, r[2] * size, 0.0f, r[3] * size, r[4] * size, r[5] * size, 0.0f,
                                  r[6] * size, r[7] * size, r[8] * size, 0.0f, position.x, position.y, position.z, 1.0f };
            instances.matrices.insert(instances.matrices.end(), m, m + 16);
        }
        instances.count = emitter.particles.size();
        result.push_back(std::move(instances));
    };
    for (const auto& [id, emitter] : emitters_) collect(emitter);
    for (const auto& emitter : temporaries_) collect(emitter);
    return result;
}

void ParticleSystem::DrawSprites(ShaderComposer& composer, const juce::OpenGLContext& context, const DrawContext& draw)
{
    spriteDraws_ = 0;
    std::vector<const Emitter*> visible;
    const auto consider = [&](const Emitter& e) {
        if (!e.particles.empty() && e.settings.renderMode != scene::ParticleEmitter::RenderMode::mesh) visible.push_back(&e);
    };
    for (const auto& [id, emitter] : emitters_) consider(emitter);
    for (const auto& emitter : temporaries_) consider(emitter);
    if (visible.empty()) return;

    const auto eye = draw.eyePosition;
    const auto emitterPosition = [](const Emitter& e) { return Vec{ e.world.mat[12], e.world.mat[13], e.world.mat[14] }; };
    std::sort(visible.begin(), visible.end(), [&](const Emitter* a, const Emitter* b) {
        return (emitterPosition(*a) - eye).lengthSquared() > (emitterPosition(*b) - eye).lengthSquared();
    });

    if (vertexArray_ == 0) {
        glGenVertexArrays(1, &vertexArray_);
        glGenBuffers(1, &instanceBuffer_);
        glBindVertexArray(vertexArray_);
        glBindBuffer(GL_ARRAY_BUFFER, instanceBuffer_);
        for (GLuint attribute = 0; attribute < 4; ++attribute) {
            glEnableVertexAttribArray(attribute);
            glVertexAttribPointer(attribute, 4, GL_FLOAT, GL_FALSE, kFloatsPerParticle * sizeof(float),
                                  reinterpret_cast<const void*>(static_cast<std::uintptr_t>(attribute * 4 * sizeof(float))));
            glVertexAttribDivisor(attribute, 1);
        }
        glBindVertexArray(0);
    }

    const GLboolean culling = glIsEnabled(GL_CULL_FACE);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glEnable(GL_BLEND);
    glBindVertexArray(vertexArray_);
    glBindBuffer(GL_ARRAY_BUFFER, instanceBuffer_);

    for (const auto* emitter : visible) {
        const auto& s = emitter->settings;
        const bool textured = emitter->texture != nullptr && emitter->texture->IsValid();
        auto& program = programs_[textured ? 1 : 0];
        if (program == nullptr) {
            std::vector<juce::String> defines;
            if (textured) defines.push_back("USE_TEXTURE");
            program = composer.GetProgram(context, "programs/particle.vert", "programs/particle.frag", defines);
            if (program == nullptr) continue;
        }
        // Particle order: translucent ones far to near; additive ones in any order.
        std::vector<std::size_t> order(emitter->particles.size());
        for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
        const auto worldPosition = [&](const Particle& p) { return s.worldSpace ? p.position : TransformPoint(emitter->world, p.position); };
        if (s.blend == scene::ParticleEmitter::Blend::translucent)
            std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
                return (worldPosition(emitter->particles[a]) - eye).lengthSquared() > (worldPosition(emitter->particles[b]) - eye).lengthSquared();
            });
        const int frames = std::max(1, s.flipbookColumns) * std::max(1, s.flipbookRows);
        instanceData_.clear();
        instanceData_.reserve(order.size() * kFloatsPerParticle);
        const Vec colourStart = FromEngine(s.colorStart), colourEnd = FromEngine(s.colorEnd);
        for (const auto index : order) {
            const auto& p = emitter->particles[index];
            const float t = std::clamp(p.age / p.life, 0.0f, 1.0f);
            const Vec position = worldPosition(p);
            const Vec velocity = s.worldSpace ? p.velocity : TransformDirection(emitter->world, p.velocity);
            const Vec colour = Mix(colourStart, colourEnd, t) * std::max(0.0f, s.brightness);
            const float alpha = std::clamp(s.alphaStart + (s.alphaEnd - s.alphaStart) * t, 0.0f, 1.0f);
            const float size = std::max(0.0f, s.sizeStart + (s.sizeEnd - s.sizeStart) * t);
            const float frame = std::min(static_cast<float>(frames - 1), std::floor(t * static_cast<float>(frames)));
            const float values[kFloatsPerParticle] = { position.x, position.y, position.z, size, colour.x, colour.y, colour.z, alpha,
                                                       velocity.x, velocity.y, velocity.z, p.rotation, frame, 0.0f, 0.0f, 0.0f };
            instanceData_.insert(instanceData_.end(), values, values + kFloatsPerParticle);
        }
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(instanceData_.size() * sizeof(float)), instanceData_.data(), GL_STREAM_DRAW);

        program->use();
        program->setUniformMat4("uView", draw.camera.ViewMatrix().mat, 1, GL_FALSE);
        program->setUniformMat4("uProjection", draw.camera.ProjectionMatrix().mat, 1, GL_FALSE);
        program->setUniform("uCameraPos", eye.x, eye.y, eye.z);
        program->setUniform("uMode", static_cast<int>(s.renderMode));
        program->setUniform("uStretch", std::max(0.0f, s.stretch));
        program->setUniform("uFlipbook", static_cast<float>(std::max(1, s.flipbookColumns)), static_cast<float>(std::max(1, s.flipbookRows)));
        program->setUniform("uAdditive", s.blend == scene::ParticleEmitter::Blend::additive ? 1 : 0);
        program->setUniform("uHdrOutput", draw.hdrOutput ? 1 : 0);
        program->setUniform("uFogColor", draw.fogColour[0], draw.fogColour[1], draw.fogColour[2]);
        program->setUniform("uFogDensity", draw.fogDensity);
        if (draw.applyMedium) draw.applyMedium(*program);
        if (textured) {
            emitter->texture->Bind(0);
            program->setUniform("uTexture", 0);
        }
        if (s.blend == scene::ParticleEmitter::Blend::additive) glBlendFunc(GL_SRC_ALPHA, GL_ONE);
        else glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, static_cast<GLsizei>(order.size()));
        ++spriteDraws_;
    }

    glBindVertexArray(0);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    if (culling) glEnable(GL_CULL_FACE);
}

void ParticleSystem::Release()
{
    if (instanceBuffer_ != 0) glDeleteBuffers(1, &instanceBuffer_);
    if (vertexArray_ != 0) glDeleteVertexArrays(1, &vertexArray_);
    instanceBuffer_ = vertexArray_ = 0;
    programs_ = {};   // owned by the shader composer
}

} // namespace ce
