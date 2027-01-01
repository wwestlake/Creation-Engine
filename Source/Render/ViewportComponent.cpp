#include <thread>
#include "Diagnostics/StartupCost.h"
#include "Diagnostics/StartupStatus.h"
#include "Render/ViewportComponent.h"
#include "Render/GL/Retirement.h"
#include "Render/GL/InstanceRing.h"
#include "Diagnostics/RenderDiagnostics.h"
#include "Character/BodySockets.h"
#include "Scene/GameplayReferenceGrid.h"
#include "Environment/EnvironmentScene.h"
#include "Water/WaterScene.h"

#include <array>
#include <algorithm>
#include <functional>
#include <cmath>
#include <chrono>
#include <iostream>
#include <mutex>
#include <optional>
#include <set>

#include "engine/core_components.h"
#include "engine/gameplay_components.h"
#include "engine/instancing.h"
#include "Assets/EngineAssetPack.h"
#include "Assets/ProjectContentAssetStore.h"
#include "Deployment/Package.h"
#include "Diagnostics/EngineLog.h"
#include "Render/Import/GltfLoader.h"
#include "Render/Scene/Animation.h"
#include "Scene/AnimationSampler.h"
#include "Animation/AnimationRig.h"
#include "Scene/Components.h"
#include "Scene/ParticleControl.h"
#include "Physics/PhysicsComponents.h"
#include "Scene/TransformHierarchy.h"

using namespace juce::gl;

namespace {

void LogGLErrors(const char* where) {
    for (GLenum err = glGetError(); err != GL_NO_ERROR; err = glGetError()) {
        std::cout << "[render] GL error 0x" << std::hex << err << std::dec << " at " << where << std::endl;
    }
}

// Upper-left 3x3 of a 4x4 column-major matrix, as a 9-float column-major
// array for setUniformMat3. Correct as a normal matrix for rotation and
// UNIFORM scale (any uniform scale factor cancels out under the shader's
// normalize() anyway) â€” not for non-uniform scale, which would need a
// proper inverse-transpose. Fine today since nothing sets a non-uniform
// scale yet; revisit if/when Transform editing (SC4) lets a designer do
// that.
std::array<float, 9> ExtractUpperLeft3x3(const juce::Matrix3D<float>& m) {
    return { m.mat[0], m.mat[1], m.mat[2], m.mat[4], m.mat[5], m.mat[6], m.mat[8], m.mat[9], m.mat[10] };
}

juce::Vector3D<float> RotateBy(const ce::engine::vr::Quaternion& q, const juce::Vector3D<float>& v) {
    const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    return { (1.0f - 2.0f * (yy + zz)) * v.x + 2.0f * (xy - wz) * v.y + 2.0f * (xz + wy) * v.z,
             2.0f * (xy + wz) * v.x + (1.0f - 2.0f * (xx + zz)) * v.y + 2.0f * (yz - wx) * v.z,
             2.0f * (xz - wy) * v.x + 2.0f * (yz + wx) * v.y + (1.0f - 2.0f * (xx + yy)) * v.z };
}

juce::Vector3D<float> RotateYaw(const juce::Vector3D<float>& value, float yaw) {
    const float cosine = std::cos(yaw), sine = std::sin(yaw);
    return { value.x * cosine + value.z * sine, value.y, -value.x * sine + value.z * cosine };
}

juce::Vector3D<float> RotateAround(const juce::Vector3D<float>& value, const juce::Vector3D<float>& axis, float radians) {
    const auto unitAxis = axis.normalised();
    const float cosine = std::cos(radians), sine = std::sin(radians);
    return value * cosine + (unitAxis ^ value) * sine + unitAxis * (unitAxis * value) * (1.0f - cosine);
}

float RaySegmentDistance(const juce::Vector3D<float>& rayOrigin, const juce::Vector3D<float>& rayDirection,
                         const juce::Vector3D<float>& segmentStart, const juce::Vector3D<float>& segmentEnd,
                         float& rayDistance)
{
    const auto segment = segmentEnd - segmentStart;
    const auto originOffset = rayOrigin - segmentStart;
    const float a = rayDirection * rayDirection;
    const float b = rayDirection * segment;
    const float c = segment * segment;
    const float d = rayDirection * originOffset;
    const float e = segment * originOffset;
    const float denominator = a * c - b * b;
    float t = 0.0f;
    float s = c > 0.00001f ? juce::jlimit(0.0f, 1.0f, e / c) : 0.0f;
    if (std::abs(denominator) > 0.00001f) {
        t = (b * e - c * d) / denominator;
        s = juce::jlimit(0.0f, 1.0f, (a * e - b * d) / denominator);
        t = juce::jmax(0.0f, (b * s - d) / a);
    }
    rayDistance = t;
    return (rayOrigin + rayDirection * t - (segmentStart + segment * s)).length();
}

bool RayAxisAlignedBoxHit(const juce::Vector3D<float>& rayOrigin, const juce::Vector3D<float>& rayDirection,
                          const juce::Vector3D<float>& center, const juce::Vector3D<float>& halfExtents,
                          float& distance, juce::Vector3D<float>& surfaceNormal, float reach = 8.0f)
{
    const float origin[3]{ rayOrigin.x, rayOrigin.y, rayOrigin.z };
    const float direction[3]{ rayDirection.x, rayDirection.y, rayDirection.z };
    const float minimum[3]{ center.x - halfExtents.x, center.y - halfExtents.y, center.z - halfExtents.z };
    const float maximum[3]{ center.x + halfExtents.x, center.y + halfExtents.y, center.z + halfExtents.z };
    float enter = 0.0f, exit = reach;   // a parallel view's rays start far behind the view (desktopRay), so they reach further
    juce::Vector3D<float> enterNormal{};
    for (int axis = 0; axis < 3; ++axis) {
        if (std::abs(direction[axis]) < 0.00001f) {
            if (origin[axis] < minimum[axis] || origin[axis] > maximum[axis]) return false;
            continue;
        }
        float nearT = (minimum[axis] - origin[axis]) / direction[axis];
        float farT = (maximum[axis] - origin[axis]) / direction[axis];
        const float sign = nearT <= farT ? -1.0f : 1.0f;
        if (nearT > farT) std::swap(nearT, farT);
        if (nearT > enter) {
            enter = nearT;
            enterNormal = {};
            if (axis == 0) enterNormal.x = sign;
            if (axis == 1) enterNormal.y = sign;
            if (axis == 2) enterNormal.z = sign;
        }
        exit = juce::jmin(exit, farT);
        if (enter > exit) return false;
    }
    if (exit <= 0.0f) return false;
    distance = enter > 0.0f ? enter : exit;
    surfaceNormal = enter > 0.0f ? enterNormal : -rayDirection;
    return distance <= reach;
}

constexpr float kPlaneHandleInner = 0.18f;
constexpr float kPlaneHandleOuter = 0.50f;

// The 4 corners of a plane-constraint gizmo handle: an axis-aligned
// square in the (axisA, axisB) plane, offset away from center so it
// doesn't overlap the single-axis arrows or the free-move cube. Shared
// between rendering (uploadVRTransformGizmo) and hit-testing
// (desktopGizmoHandle) so the two can't drift apart from each other.
std::array<juce::Vector3D<float>, 4> PlaneHandleQuad(const juce::Vector3D<float>& center, float scale,
                                                     const juce::Vector3D<float>& axisA,
                                                     const juce::Vector3D<float>& axisB) {
    return { center + (axisA + axisB) * (kPlaneHandleInner * scale),
             center + (axisA * kPlaneHandleOuter + axisB * kPlaneHandleInner) * scale,
             center + (axisA + axisB) * (kPlaneHandleOuter * scale),
             center + (axisA * kPlaneHandleInner + axisB * kPlaneHandleOuter) * scale };
}

// Intersects the ray with the plane the handle quad lies in (normal =
// axisA x axisB), then checks the hit point's local (axisA, axisB)
// coordinates against the same bounds PlaneHandleQuad used to build it â€”
// equivalent to testing against the quad itself, without needing a
// separate triangle/polygon intersection routine.
bool RayPlaneHandleHit(const juce::Vector3D<float>& rayOrigin, const juce::Vector3D<float>& rayDirection,
                       const juce::Vector3D<float>& center, float scale,
                       const juce::Vector3D<float>& axisA, const juce::Vector3D<float>& axisB,
                       float& distance) {
    const auto normal = (axisA ^ axisB).normalised();
    const float denominator = normal * rayDirection;
    if (std::abs(denominator) < 0.0001f) return false;
    const float t = ((center - rayOrigin) * normal) / denominator;
    if (t <= 0.0f) return false;
    const auto local = (rayOrigin + rayDirection * t) - center;
    const float u = (local * axisA) / scale;
    const float v = (local * axisB) / scale;
    if (u < kPlaneHandleInner || u > kPlaneHandleOuter || v < kPlaneHandleInner || v > kPlaneHandleOuter)
        return false;
    distance = t;
    return true;
}

// Intersects the ray with the plane perpendicular to `axis` through
// `center`, and returns the hit point's angle around that plane (via an
// arbitrary but consistent (u, v) basis built from axis). Used both to
// hit-test a rotation ring (paired with a radius check the caller does
// itself) and, during an active rotation drag, to track how far the
// mouse has swept around it since the grab started -- same angle
// definition either way, so a drag's continuous updates line up with
// where it was first grabbed.
bool RingAngle(const juce::Vector3D<float>& rayOrigin, const juce::Vector3D<float>& rayDirection,
              const juce::Vector3D<float>& center, const juce::Vector3D<float>& axis, float& angleOut,
              float& distanceFromCentreOut)
{
    const auto normal = axis.normalised();
    const float denominator = normal * rayDirection;
    if (std::abs(denominator) < 0.0001f) return false;
    const float t = ((center - rayOrigin) * normal) / denominator;
    if (t <= 0.0f) return false;
    const auto local = (rayOrigin + rayDirection * t) - center;
    distanceFromCentreOut = local.length();
    const auto helper = std::abs(normal.y) < 0.9f ? juce::Vector3D<float>{ 0.0f, 1.0f, 0.0f } : juce::Vector3D<float>{ 1.0f, 0.0f, 0.0f };
    const auto u = (normal ^ helper).normalised();
    const auto v = (normal ^ u).normalised();
    angleOut = std::atan2(local * v, local * u);
    return true;
}

// The OpenXR pose is room-scale movement relative to the headset's tracking
// origin.  It is not an editor-world position by itself: placing it directly
// at {0, 0, 0} spawned the user inside the starter scene's center block.  Keep
// a separate editor rig origin, then add real-world head movement on top of
// it.  This is the foundation for the seated flying cart and the later
// standing/walking mode; those modes will move the rig, never reinterpret the
// physical tracking pose.
const juce::Vector3D<float> kInitialVREditorRigPosition{ 0.0f, 0.0f, 5.0f };

void ConfigureVRCamera(ce::Camera& camera, const ce::engine::vr::View& eye,
                       const juce::Vector3D<float>& rigPosition, float rigYaw, float rigPitch) {
    constexpr float nearPlane = 0.1f;
    constexpr float farPlane = 100.0f;
    const auto& frustum = eye.frustumTangents;
    camera.SetFrustum(frustum[0] * nearPlane, frustum[1] * nearPlane,
                      frustum[2] * nearPlane, frustum[3] * nearPlane, nearPlane, farPlane);
    const juce::Vector3D<float> position = rigPosition + RotateYaw({ eye.pose.position.x, eye.pose.position.y, eye.pose.position.z }, rigYaw);
    auto forward = RotateYaw(RotateBy(eye.pose.orientation, { 0.0f, 0.0f, -1.0f }), rigYaw);
    auto up = RotateYaw(RotateBy(eye.pose.orientation, { 0.0f, 1.0f, 0.0f }), rigYaw);
    const auto right = (forward ^ up).normalised();
    forward = RotateAround(forward, right, rigPitch);
    up = (right ^ forward).normalised();
    camera.SetLookAt(position, position + forward, up);
}

} // namespace

namespace ce {
namespace {
// Uniform names of uLights[i]'s fields, built once.
const std::array<juce::String, 8>& LightUniformNames(int index) {
    static const auto names = [] {
        std::array<std::array<juce::String, 8>, kMaxLocalLights> all;
        static const char* fields[] = { "position", "direction", "color", "intensity", "range", "cosInner", "cosOuter", "shadowIndex" };
        for (int i = 0; i < kMaxLocalLights; ++i)
            for (int f = 0; f < 8; ++f) all[static_cast<std::size_t>(i)][static_cast<std::size_t>(f)] = "uLights[" + juce::String(i) + "]." + fields[f];
        return all;
    }();
    return names[static_cast<std::size_t>(index)];
}

// Drawn in the sorted blended pass: a translucent or additive material, or any object faded below full opacity.
bool IsBlendedDraw(const render::RenderableEntity& renderable) noexcept {
    return renderable.material != nullptr && (renderable.opacity < 1.0f || renderable.material->IsBlended());
}
} // namespace


ViewportComponent::ViewportComponent(engine::World& world, interaction::EditorInteraction& interactions,
                                      juce::Component& renderSurfaceHost)
    : world_(world), interactions_(interactions), renderSurfaceHost_(renderSurfaceHost), freeCamera_(*this) {
    setWantsKeyboardFocus(true);
    openGLContext_.setOpenGLVersionRequired(juce::OpenGLContext::openGL4_1);
    openGLContext_.setRenderer(this);
    // The viewport draws everything itself (scene, Game UI rasters); neither it nor its surface host paints JUCE
    // components into the GL frame. With component painting on, JUCE's single shared render thread takes the message
    // lock before each frame of every context, and the message thread's blocking RunOnGLThread for another context
    // (a game client's asset resolve) then deadlocks against it. Found 2026-12-09: Game > Run in VR hung the editor.
    openGLContext_.setComponentPaintingEnabled(false);
    openGLContext_.attachTo(renderSurfaceHost_);
    openGLContext_.setContinuousRepainting(true);
}

ViewportComponent::~ViewportComponent() {
    {
        const std::lock_guard<std::mutex> lock(assetResolveMutex_);
        assetResolveStop_ = true;
    }
    assetResolveCv_.notify_all();
    if (assetResolveThread_.joinable()) assetResolveThread_.join();   // before the context goes: the worker may be waiting on the GL thread
    openGLContext_.detach();
}

void ViewportComponent::SetEnvironment(const Environment& environment) {
    const juce::ScopedLock lock(stateLock_);
    environment_ = environment;
}

Environment ViewportComponent::GetEnvironment() const {
    const juce::ScopedLock lock(stateLock_);
    return environment_;
}

void ViewportComponent::SetPostSettings(const PostProcessor::Settings& settings) {
    const juce::ScopedLock lock(stateLock_);
    postSettings_ = settings;
}

PostProcessor::Settings ViewportComponent::GetPostSettings() const {
    const juce::ScopedLock lock(stateLock_);
    return postSettings_;
}

void ViewportComponent::SetShadowSettings(const ShadowRenderer::Settings& settings) {
    const juce::ScopedLock lock(stateLock_);
    shadowSettings_ = settings;
}

ShadowRenderer::Settings ViewportComponent::GetShadowSettings() const {
    const juce::ScopedLock lock(stateLock_);
    return shadowSettings_;
}

bool ViewportComponent::SetPresentationValue(const std::string& key, double value) {
    if (!std::isfinite(value)) return false;
    const juce::ScopedLock lock(stateLock_);
    if (key == "enabled") environment_.enabled = value != 0.0;
    else if (key == "time_of_day") environment_.timeOfDay = static_cast<float>(value);
    else if (key == "fog_density") environment_.fogDensity = static_cast<float>(value);
    else if (key == "volumetric_quality") volumetricSteps_.store(std::array<int, 4>{ 0, 8, 16, 32 }[static_cast<std::size_t>(juce::jlimit(0.0, 3.0, value))], std::memory_order_relaxed);
    else if (key == "overcast") environment_.overcast = static_cast<float>(value);
    else if (key == "shadows") shadowSettings_.enabled = value != 0.0;
    else if (key == "shadow_distance") shadowSettings_.sunDistance = static_cast<float>(juce::jlimit(5.0, 1000.0, value));
    else if (key == "post") postSettings_.enabled = value != 0.0;
    else if (key == "exposure") postSettings_.exposure = static_cast<float>(juce::jlimit(-16.0, 16.0, value));
    else if (key == "tonemapper") postSettings_.tonemapper = value >= 0.5 ? PostProcessor::Tonemapper::aces : PostProcessor::Tonemapper::reinhard;
    else if (key == "bloom") postSettings_.bloomIntensity = static_cast<float>(juce::jlimit(0.0, 4.0, value));
    else if (key == "bloom_threshold") postSettings_.bloomThreshold = static_cast<float>(juce::jlimit(0.0, 64.0, value));
    else if (key == "contrast") postSettings_.contrast = static_cast<float>(juce::jlimit(0.0, 4.0, value));
    else if (key == "saturation") postSettings_.saturation = static_cast<float>(juce::jlimit(0.0, 4.0, value));
    else if (key == "tint_r") postSettings_.tint[0] = static_cast<float>(juce::jlimit(0.0, 4.0, value));
    else if (key == "tint_g") postSettings_.tint[1] = static_cast<float>(juce::jlimit(0.0, 4.0, value));
    else if (key == "tint_b") postSettings_.tint[2] = static_cast<float>(juce::jlimit(0.0, 4.0, value));
    else if (key == "vignette") postSettings_.vignette = static_cast<float>(juce::jlimit(0.0, 1.0, value));
    else if (key == "fxaa") postSettings_.fxaa = value != 0.0;
    else if (key == "ao") postSettings_.ambientOcclusion = value != 0.0;
    else if (key == "ao_radius") postSettings_.aoRadius = static_cast<float>(juce::jlimit(0.05, 5.0, value));
    else if (key == "ao_intensity") postSettings_.aoIntensity = static_cast<float>(juce::jlimit(0.0, 1.0, value));
    else if (key == "sky_exposure") skyExposure_.store(static_cast<float>(juce::jlimit(0.0, 1.0, value)), std::memory_order_relaxed);
    else return false;
    return true;
}

DirectionalLight ViewportComponent::GetSunLight() const {
    const juce::ScopedLock lock(stateLock_);
    return sunLight_;
}

void ViewportComponent::SetSunLight(const DirectionalLight& light) {
    const juce::ScopedLock lock(stateLock_);
    sunLight_ = light;
}

int ViewportComponent::GetPointLightCount() const {
    const juce::ScopedLock lock(stateLock_);
    return static_cast<int>(pointLights_.size());
}

PointLight ViewportComponent::GetPointLight(int index) const {
    const juce::ScopedLock lock(stateLock_);
    if (index < 0 || index >= static_cast<int>(pointLights_.size())) {
        return {};
    }
    return pointLights_[static_cast<std::size_t>(index)];
}

void ViewportComponent::SetPointLight(int index, const PointLight& light) {
    const juce::ScopedLock lock(stateLock_);
    if (index < 0 || index >= static_cast<int>(pointLights_.size())) {
        return;
    }
    pointLights_[static_cast<std::size_t>(index)] = light;
}

void ViewportComponent::AddPointLight() {
    const juce::ScopedLock lock(stateLock_);
    if (static_cast<int>(pointLights_.size()) >= kMaxPointLights) {
        return;
    }
    pointLights_.push_back(PointLight{});
}

void ViewportComponent::RemovePointLight(int index) {
    const juce::ScopedLock lock(stateLock_);
    if (index < 0 || index >= static_cast<int>(pointLights_.size())) {
        return;
    }
    pointLights_.erase(pointLights_.begin() + index);
}

juce::Vector3D<float> ViewportComponent::SpawnPosition(float distance) const {
    const juce::ScopedLock lock(stateLock_);
    return lastCameraPosition_ + lastCameraForward_ * distance;
}

bool ViewportComponent::SetRuntimeTexturePixels(const std::string& name, int width, int height, const std::vector<float>& linearRgba,
                                                bool data, std::string& error)
{
    if (!material::IsValidRuntimeTextureName(name)) { error = "\"" + name + "\" is not a valid runtime texture name (1 to 64 letters, digits, '-', '_' or '.')."; return false; }
    if (!runtimeTextures_)
        runtimeTextures_ = std::make_unique<render::RuntimeTextureService>([this](const std::string& n, int w, int h, std::vector<std::uint8_t> rgba) {
            const bool set = assetCatalog_.SetRuntimeTexture(n, w, h, std::move(rgba));
            if (set) MarkFrameSnapshotDirty();
            return set;
        });
    return runtimeTextures_->Pixels(name, width, height, linearRgba, data, error);
}

bool ViewportComponent::RequestRuntimeTexture(const std::string& name, render::TextureGraphRequest request, std::string& error)
{
    if (!material::IsValidRuntimeTextureName(name)) { error = "\"" + name + "\" is not a valid runtime texture name (1 to 64 letters, digits, '-', '_' or '.')."; return false; }
    const auto resources = packageResources_ ? packageResources_
                         : lastProjectSession_ != nullptr ? assets::ProjectResources(*lastProjectSession_) : assets::GameResources{};
    if (!resources) { error = "This view has no game content yet, so it has no Image Graph to evaluate."; return false; }
    if (!runtimeTextures_) { std::string ignored; SetRuntimeTexturePixels(name, 1, 1, { 1.0f, 1.0f, 1.0f, 1.0f }, false, ignored); }
    assetCatalog_.RuntimeTexture(name);   // listed (and sampled as white) from the request on, failed or not
    runtimeTextures_->Request(name, resources, std::move(request));
    return true;
}

std::int64_t ViewportComponent::RuntimeTextureGenerated(const std::string& name) const
{
    if (!runtimeTextures_) return 0;
    const auto statuses = runtimeTextures_->Statuses();
    const auto found = statuses.find(name);
    if (found == statuses.end()) return 0;
    return found->second.state == "failed" ? -1 : found->second.generated;
}

juce::var ViewportComponent::DescribeRuntimeTextures() const
{
    juce::Array<juce::var> list;
    const auto statuses = runtimeTextures_ ? runtimeTextures_->Statuses() : std::map<std::string, render::RuntimeTextureService::Status>{};
    for (const auto& info : assetCatalog_.RuntimeTextures()) {
        auto* entry = new juce::DynamicObject();
        entry->setProperty("name", juce::String(info.name));
        entry->setProperty("reference", "runtime:" + juce::String(info.name));
        entry->setProperty("width", info.width);
        entry->setProperty("height", info.height);
        entry->setProperty("revision", static_cast<juce::int64>(info.revision));
        if (const auto found = statuses.find(info.name); found != statuses.end()) {
            entry->setProperty("source", juce::String(found->second.source));
            entry->setProperty("state", juce::String(found->second.state));
            entry->setProperty("generated", found->second.generated);
            entry->setProperty("milliseconds", found->second.milliseconds);
            if (!found->second.error.empty()) entry->setProperty("error", juce::String(found->second.error));
        } else {
            entry->setProperty("state", "unmade");   // sampled somewhere, never generated: plain white
        }
        list.add(juce::var(entry));
    }
    return list;
}

void ViewportComponent::UsePackageAssets(assets::GameResources resources,juce::File cacheDirectory)
{
    packageResources_=std::move(resources);
    packageCache_=std::move(cacheDirectory);
    packageMaterialsResolved_=false;
}

void ViewportComponent::ResolveProjectAssets(const creation::assets::ProjectSession& session,
                                             const creation::suite::SuiteSettings& settings)
{
    if (!ScheduleProjectAssets(session, settings)) return;
    // Callers that use the Catalog right after this returns (spawning, placing) wait for the worker; the message thread
    // then blocks here exactly as it used to, but only when the caller needs the result.
    std::unique_lock<std::mutex> lock(assetResolveMutex_);
    assetResolveCv_.wait(lock, [this] { return !assetResolveQueued_ && !assetResolveRunning_; });
}

void ViewportComponent::ResolveProjectAssetsAsync(const creation::assets::ProjectSession& session,
                                                  const creation::suite::SuiteSettings& settings)
{
    ScheduleProjectAssets(session, settings);
}

juce::var ViewportComponent::PrepareShaders()
{
    auto result = std::make_unique<juce::DynamicObject>();
    RunOnGLThread([&] {
        if (!shaderComposer_) return;
        const auto before = shaderComposer_->GetStats();
        int materials = 0, failed = 0;
        for (const auto& name : assetCatalog_.MaterialNames()) {
            const auto material = assetCatalog_.FindMaterial(name);
            if (!material) continue;
            ++materials;
            for (const bool skinned : { false, true })
                if (material->Resolve(*shaderComposer_, openGLContext_, skinned) == nullptr) ++failed;
        }
        const auto after = shaderComposer_->GetStats();
        const auto directory = shaderComposer_->BinaryCacheDirectory();
        juce::Array<juce::var> files;
        if (directory.isDirectory())
            for (const auto& file : directory.findChildFiles(juce::File::findFiles, false, "*.glbin")) {
                auto entry = std::make_unique<juce::DynamicObject>();
                entry->setProperty("file", file.getFileName());
                entry->setProperty("bytes", static_cast<juce::int64>(file.getSize()));
                files.add(juce::var(entry.release()));
            }
        const auto* renderer = reinterpret_cast<const char*>(juce::gl::glGetString(juce::gl::GL_RENDERER));
        const auto* version = reinterpret_cast<const char*>(juce::gl::glGetString(juce::gl::GL_VERSION));
        result->setProperty("renderer", juce::String(renderer != nullptr ? renderer : ""));
        result->setProperty("glVersion", juce::String(version != nullptr ? version : ""));
        result->setProperty("materials", materials);
        result->setProperty("programFailures", failed);
        result->setProperty("compiled", static_cast<juce::int64>(after.compiles - before.compiles));
        result->setProperty("loadedFromCache", static_cast<juce::int64>(after.binaryLoads - before.binaryLoads));
        result->setProperty("binaryFiles", files);
        result->setProperty("cacheDirectory", directory.getFullPathName());
        // The manifest names what a package should ship for this GPU; a machine with another GPU or driver misses and compiles.
        if (directory.isDirectory())
            directory.getChildFile("manifest.json").replaceWithText(juce::JSON::toString(juce::var(result.get())));
    }, true);
    return juce::var(result.release());
}

bool ViewportComponent::AssetResolveBusy() const
{
    const std::lock_guard<std::mutex> lock(assetResolveMutex_);
    return assetResolveQueued_ || assetResolveRunning_;
}

void ViewportComponent::AssetResolveLoop()
{
    std::unique_lock<std::mutex> lock(assetResolveMutex_);
    for (;;) {
        assetResolveCv_.wait(lock, [this] { return assetResolveStop_ || assetResolveQueued_; });
        if (assetResolveStop_) return;
        const auto session = assetResolveSession_;
        const auto settings = assetResolveSettings_;
        const auto scene = std::exchange(assetResolveScene_, nullptr);
        assetResolveQueued_ = false;
        assetResolveRunning_ = true;
        lock.unlock();
        try {
            const diagnostics::StartupCost::Scope loadCost("asset load (worker)");
            ResolveProjectAssetsNow(*session, *settings, scene ? *scene : world_);
        }

        catch (const std::exception& error) { diagnostics::EngineLog::Error("Render", juce::String("Asset resolve failed: ") + error.what()); }
        lock.lock();
        if (!assetResolveQueued_) diagnostics::StartupStatus::instance().setActivity("Ready");
        assetResolveRunning_ = false;
        assetResolveCv_.notify_all();
    }
}

void ViewportComponent::PreloadSceneAssets(std::shared_ptr<engine::World> scene, const creation::assets::ProjectSession& session,
                                           const creation::suite::SuiteSettings& settings)
{
    ScheduleProjectAssets(session, settings, std::move(scene));
}

// Returns true when a worker job was queued (the caller may wait for it); false when the work was deferred.
bool ViewportComponent::ScheduleProjectAssets(const creation::assets::ProjectSession& session,
                                              const creation::suite::SuiteSettings& settings,
                                              std::shared_ptr<engine::World> scene)
{
    // Project content is CPU data until Mesh::Upload runs under a current
    // OpenGL context. Startup can deserialize the last scene before JUCE
    // creates that context, so defer instead of issuing a no-op upload and
    // leaving the scene graph populated but the viewport empty.
    if (!glReady_.load(std::memory_order_acquire)) {
        const std::lock_guard<std::mutex> lock(pendingAssetResolveMutex_);
        if (packageResources_) packageResolvePending_=true;
        else {
            pendingProjectSession_=&session;
            pendingSuiteSettings_=&settings;
        }
        MarkFrameSnapshotDirty();
        return false;
    }

    {
        const std::lock_guard<std::mutex> lock(pendingAssetResolveMutex_);
        pendingProjectSession_ = nullptr;
        pendingSuiteSettings_ = nullptr;
    }
    if (!packageResources_) {
        lastProjectSession_ = &session;
        lastSuiteSettings_ = &settings;
    }
    {
        const std::lock_guard<std::mutex> lock(assetResolveMutex_);
        assetResolveSession_ = std::make_shared<const creation::assets::ProjectSession>(session);
        assetResolveSettings_ = std::make_shared<const creation::suite::SuiteSettings>(settings);
        assetResolveScene_ = std::move(scene);
        assetResolveQueued_ = true;
        if (!assetResolveThread_.joinable()) assetResolveThread_ = std::thread([this] { AssetResolveLoop(); });
    }
    assetResolveCv_.notify_all();
    return true;
}

void ViewportComponent::ResolveProjectAssetsNow(const creation::assets::ProjectSession& session,
                                                const creation::suite::SuiteSettings& settings, engine::World& world)
{
    diagnostics::RenderDiagnostics::ScopedBlock diagBlock("ResolveProjectAssets", 0.0);
    // nodeIndex mirrors MeshAssetReference::nodeIndex -- -1 means "whole
    // model / first primitive" (today's exact single-mesh behavior); >= 0
    // addresses one part of a multi-part model (docs/OBJECT_MODEL.md).
    diagnostics::StartupStatus::instance().setActivity("Resolving project assets");
    struct PendingAsset { juce::String id; juce::String versionId; int nodeIndex; };
    struct PendingPack { juce::String id; juce::String version; };
    std::vector<PendingAsset> pending;
    std::vector<PendingPack> packs;
    if (packageResources_) packs.push_back({assets::EngineAssetPack::packId,assets::EngineAssetPack::version});
    {
        const std::lock_guard<std::mutex> lock(world.RegistryMutex());
        const auto references = world.Registry().view<const scene::MeshAssetReference>();
        for (const auto entity : references)
        {
            const auto& reference = references.get<const scene::MeshAssetReference>(entity);
            if (reference.packId.isNotEmpty() && reference.packVersion.isNotEmpty())
            {
                const auto packExists = std::find_if(packs.begin(), packs.end(), [&reference](const PendingPack& item) {
                    return item.id == reference.packId && item.version == reference.packVersion;
                });
                if (packExists == packs.end()) packs.push_back({ reference.packId, reference.packVersion });
            }
            if (reference.packId.isNotEmpty() || reference.versionId.isEmpty()) continue;
            const auto cacheKey = reference.nodeIndex >= 0
                ? scene::AssetCatalog::NodeAssetKey(reference.assetId, reference.versionId, reference.nodeIndex)
                : reference.assetId;
            if (assetCatalog_.Find(cacheKey).mesh != nullptr) continue;
            const auto exists = std::find_if(pending.begin(), pending.end(), [&reference](const PendingAsset& item) {
                return item.id == reference.assetId && item.versionId == reference.versionId &&
                       item.nodeIndex == reference.nodeIndex;
            });
            if (exists == pending.end()) pending.push_back({ reference.assetId, reference.versionId, reference.nodeIndex });
        }
        // Particle emitters' mesh models (RenderMode::mesh), named by asset id or version id, loaded like a placed model.
        const auto resources = packageResources_ ? packageResources_ : assets::ProjectResources(session);
        for (auto [entity, emitter] : world.Registry().view<const scene::ParticleEmitter>().each()) {
            if (emitter.mesh.isEmpty()) continue;
            {
                const std::lock_guard<std::mutex> particleLock(particleAssetMutex_);
                particleAssetsTried_.insert("mesh:" + emitter.mesh);
            }
            const auto* descriptor = resources.find(emitter.mesh);
            if (descriptor == nullptr && resources.catalog) descriptor = resources.catalog->findByVersionId(emitter.mesh);
            if (descriptor == nullptr || descriptor->kind != creation::assets::AssetKind::render) {
                diagnostics::EngineLog::Error("Render", "Particle emitter mesh \"" + emitter.mesh + "\" is not a render asset of this project.");
                continue;
            }
            if (assetCatalog_.Find(descriptor->id).mesh != nullptr) continue;
            const auto exists = std::find_if(pending.begin(), pending.end(), [descriptor](const PendingAsset& item) {
                return item.id == descriptor->id && item.versionId == descriptor->versionId && item.nodeIndex < 0;
            });
            if (exists == pending.end()) pending.push_back({ descriptor->id, descriptor->versionId, -1 });
        }
    }

    for (const auto& pack : packs)
    {
        const diagnostics::StartupCost::Scope packCost("asset packs");
        juce::String error;
        if (packageResources_) {
            if (resolvedPackagePacks_.contains({pack.id,pack.version})) continue;
            // Decoders use filesystem paths. Keep the cache prefix short so
            // Windows has room for the original model and texture paths.
            const auto key=pack.id+"/"+pack.version;
            const auto cacheKey=deployment::Hash({key.toRawUTF8(),key.getNumBytesAsUTF8()}).substring(0,16);
            const auto root=packageCache_.getChildFile("packs").getChildFile(cacheKey);
            juce::MemoryBlock manifestBytes;
            assets::AssetPackStore::Manifest manifest;
            if (deployment::Token(pack.id) && deployment::Token(pack.version) && packageResources_.packEntries &&
                packageResources_.pack(pack.id,pack.version,"pack.json",manifestBytes) &&
                assets::AssetPackStore::decodeManifest(manifestBytes,manifest,error)) {
                bool ok=true;
                for (const auto& relative : packageResources_.packEntries(pack.id,pack.version)) {
                    juce::MemoryBlock data;
                    if (!deployment::PortablePath(relative) || !packageResources_.pack(pack.id,pack.version,relative,data)) {
                        error="Could not read packaged asset "+relative+".";
                        ok=false;
                        break;
                    }
                    const auto file=root.getChildFile(relative);
                    if (!file.getParentDirectory().createDirectory() || !file.replaceWithData(data.getData(),data.getSize())) {
                        error="Could not prepare "+relative+" in the writable asset cache. Check directory permissions and path length.";
                        ok=false;
                        break;
                    }
                }
                if (ok) {
                    bool loaded=false;
                    RunOnGLThread([this,&manifest,&root,&error,&loaded]{
                        loaded=assetCatalog_.LoadAssetPackFiles(manifest,root,error);
                    },true);
                    if (loaded) resolvedPackagePacks_.emplace(pack.id,pack.version);
                }
            }
        } else RunOnGLThread([this,&pack,&error]{assetCatalog_.LoadAssetPack(pack.id,pack.version,error);},true);
        if (error.isNotEmpty())
            juce::Logger::writeToLog("Djehuti Engine pack resolver: " + pack.id + " " + pack.version + ": " + error);
    }

    // Grouped by (id, versionId) BEFORE parsing -- a multi-part model's N
    // pending node-requests must trigger exactly one loadRenderable parse,
    // not N separate re-parses of the same source file.
    struct PendingGroup { juce::String id; juce::String versionId; std::vector<int> nodeIndices; };
    std::vector<PendingGroup> groups;
    for (const auto& item : pending)
    {
        const auto groupIt = std::find_if(groups.begin(), groups.end(), [&item](const PendingGroup& group) {
            return group.id == item.id && group.versionId == item.versionId;
        });
        if (groupIt == groups.end()) groups.push_back({ item.id, item.versionId, { item.nodeIndex } });
        else groupIt->nodeIndices.push_back(item.nodeIndex);
    }

    if (diagnostics::RenderDiagnostics::Enabled())
        diagnostics::RenderDiagnostics::Instance().Event("resolve-groups", { { "groups", static_cast<juce::int64>(groups.size()) }, { "pendingNodes", static_cast<juce::int64>(pending.size()) } });
    int groupNumber = 0;
    for (const auto& group : groups)
    {
        const diagnostics::StartupCost::Scope modelCost("models (decode and upload)");
        diagnostics::StartupStatus::instance().setActivity("Loading model " + std::to_string(++groupNumber) + " of " + std::to_string(groups.size())
                                                           + ": " + group.id.toStdString());
        LoadedModel model;
        creation::assets::MaterializedAssetLease lease;
        juce::String error;
        bool loaded=false;
        if (packageResources_) {
            if (const auto* descriptor=packageResources_.find(group.id,group.versionId)) {
                const auto prefix=descriptor->logicalPath.upToLastOccurrenceOf("/",true,false);
                // Version ids are "asset:<id>@<n>", which is not a file name: the cache folder is named by its hash.
                const auto folderName=deployment::Hash({group.versionId.toRawUTF8(),group.versionId.getNumBytesAsUTF8()}).substring(0,16);
                const auto folder=packageCache_.getChildFile("models").getChildFile(folderName);
                if (group.versionId.isEmpty()) error="Packaged model "+group.id+" has no version.";
                else if (deployment::Materialize(packageResources_,prefix,folder,error))
                    loaded=assets::ProjectContentAssetStore::decodeRenderable(
                        folder.getChildFile(descriptor->logicalPath.substring(prefix.length())),model,error);
                if (!loaded && error.isEmpty()) error="Could not decode packaged model "+descriptor->logicalPath+".";
            } else error="Packaged model is unavailable.";
        } else loaded=assets::ProjectContentAssetStore::loadRenderable(session,settings,group.id,group.versionId,model,lease,error);
        if (!loaded)
        {
            juce::Logger::writeToLog("Djehuti Engine asset resolver: " + group.id + ": " + error);
            continue;
        }
        RunOnGLThread([this, &group, &model] {
            for (const int nodeIndex : group.nodeIndices)
            {
                const bool added = nodeIndex >= 0
                    ? assetCatalog_.AddNodeFromModel(scene::AssetCatalog::NodeAssetKey(group.id, group.versionId, nodeIndex),
                                                     model, nodeIndex)
                    : assetCatalog_.AddFromModel(group.id, model);
                if (!added) {
                    diagnostics::EngineLog::Error(
                        "Render",
                        "Could not create GPU mesh for " + group.id +
                            (nodeIndex >= 0 ? " node " + juce::String(nodeIndex) : "."));
                }
            }
        }, true);
        juce::String releaseError;
        if (!packageResources_) creation::assets::AssetMaterializer::releaseLease(lease,releaseError);
    }

    diagnostics::StartupStatus::instance().setActivity("Resolving materials and particle assets");
    if (!packageResources_) ResolveMaterialAssets(assets::ProjectResources(session));
    else if (!std::exchange(packageMaterialsResolved_, true)) ResolveMaterialAssets(packageResources_);
    resolveParticleAssets(packageResources_ ? packageResources_ : assets::ProjectResources(session), world);

    // A scene load or project-asset resolution changes the set of meshes
    // available to the renderer. In edit mode snapshots are event-driven,
    // so this must explicitly request the first post-load publication.
    MarkFrameSnapshotDirty();
}

void ViewportComponent::ResolveMaterialAssets(const assets::GameResources& resources)
{
    const diagnostics::StartupCost::Scope materialCost("material library");
    if (!resources) return;
    diagnostics::RenderDiagnostics::ScopedBlock diagBlock("ResolveMaterialAssets", 0.0);
    auto library = [&] {
        diagnostics::RenderDiagnostics::ScopedBlock loadBlock("LoadMaterialLibrary (decodes and compiles every material graph in the project)", 0.0);
        const auto compilesBefore = materialLoadCache_.compiles;
        auto loaded = material::LoadMaterialLibrary(resources, &materialLoadCache_);
        loadBlock.Detail(juce::String(static_cast<int>(loaded.materials.size())) + " materials, " + juce::String(static_cast<int>(materialLoadCache_.compiles - compilesBefore))
                         + " compiled, " + juce::String(static_cast<int>(materialLoadCache_.revisionHits)) + " revision hits, " + juce::String(static_cast<int>(materialLoadCache_.contentHits)) + " content hits (running totals for hits)");
        return loaded;
    }();
    std::vector<std::string> problems;
    for (const auto& loaded : library.materials) {
        for (const auto& problem : loaded.problems) problems.push_back("Material \"" + loaded.name.toStdString() + "\": " + problem);
        // Saving a material again keeps its version id and bumps its revision, so both say whether what is installed is current.
        const auto version = (loaded.asset.versionId.isEmpty() ? loaded.asset.id : loaded.asset.versionId) + "#" + juce::String(loaded.asset.revision);
        if (!loaded.compiled.ok) continue;
        if (const auto installed = installedMaterials_.find(loaded.name); installed != installedMaterials_.end() && installed->second == version && loaded.problems.empty())
            continue;
        std::vector<std::string> installProblems;
        bool complete = false;
        RunOnGLThread([&] { complete = assetCatalog_.InstallMaterial(loaded, resources, installProblems); }, true);
        // Problems with a reference were already listed by the library; what installing adds is what could not be read or decoded.
        for (const auto& problem : installProblems)
            if (std::find(problems.begin(), problems.end(), problem) == problems.end() && loaded.problems.empty()) problems.push_back(problem);
        if (complete) installedMaterials_[loaded.name] = version;
        else installedMaterials_.erase(loaded.name);
    }
    for (const auto& problem : library.problems) problems.push_back(problem);
    for (auto it = loggedMaterialProblems_.begin(); it != loggedMaterialProblems_.end();)
        it = std::find(problems.begin(), problems.end(), *it) == problems.end() ? loggedMaterialProblems_.erase(it) : std::next(it);
    for (const auto& problem : problems)
        if (loggedMaterialProblems_.insert(problem).second) diagnostics::EngineLog::Error("Material", juce::String(problem));
    auto description = library.Describe();
    if (auto* object = description.getDynamicObject()) {
        juce::Array<juce::var> messages;
        for (const auto& problem : problems) messages.add(juce::String(problem));
        object->setProperty("problems", messages);
    }
    const std::lock_guard<std::mutex> lock(materialDiagnosticsMutex_);
    materialDiagnostics_ = description;
}

void ViewportComponent::resolveParticleAssets(const assets::GameResources& resources, engine::World& world)
{
    if (!resources) return;
    std::set<juce::String> references;
    {
        const std::lock_guard<std::mutex> lock(world.RegistryMutex());
        for (auto [entity, emitter] : world.Registry().view<const scene::ParticleEmitter>().each())
            if (emitter.texture.isNotEmpty()) references.insert(emitter.texture);
        for (auto [entity, decal] : world.Registry().view<const scene::Decal>().each())
            if (decal.texture.isNotEmpty()) references.insert(decal.texture);
    }
    for (const auto& reference : references) {
        if (!material::RuntimeTextureName(reference.toStdString()).empty()) continue;   // the game makes it; nothing to read
        {
            const std::lock_guard<std::mutex> lock(particleAssetMutex_);
            particleAssetsTried_.insert("texture:" + reference);
            if (particleTextures_.contains(reference)) continue;
        }
        // The same `asset:<id or version id>` image references a material's Texture Sample takes.
        const auto resolved = material::ResolveTextureReference(resources, reference.toStdString());
        juce::MemoryBlock bytes;
        std::string error = resolved.problem;
        // The compressed form when there is one (all of its levels: sprites and decals do not stream).
        if (!resolved.ok() || !material::ReadTextureForGpu(resources, resolved, bytes, error)) {
            diagnostics::EngineLog::Error("Render", "Particle emitter texture \"" + reference + "\": " + juce::String(error));
            continue;
        }
        std::shared_ptr<gl::Texture2D> texture;
        RunOnGLThread([&] {
            auto made = std::make_shared<gl::Texture2D>();
            if (made->LoadFromMemory(bytes.getData(), bytes.getSize(), reference)) texture = std::move(made);
        }, true);
        if (!texture) {
            diagnostics::EngineLog::Error("Render", "Particle emitter texture \"" + reference + "\" could not be decoded.");
            continue;
        }
        const std::lock_guard<std::mutex> lock(particleAssetMutex_);
        particleTextures_[reference] = std::move(texture);
    }
    MarkFrameSnapshotDirty();
}

void ViewportComponent::resolvePendingProjectAssetsOnMessageThread()
{
    const creation::assets::ProjectSession* session = nullptr;
    const creation::suite::SuiteSettings* settings = nullptr;
    bool packaged=false;
    {
        const std::lock_guard<std::mutex> lock(pendingAssetResolveMutex_);
        packaged=std::exchange(packageResolvePending_,false);
        session = pendingProjectSession_;
        settings = pendingSuiteSettings_;
        pendingProjectSession_ = nullptr;
        pendingSuiteSettings_ = nullptr;
    }
    if (packaged) ResolveProjectAssetsAsync({},{});
    else if (session && settings) ResolveProjectAssetsAsync(*session,*settings);   // the editor is responsive while models load
}

bool ViewportComponent::isInterestedInDragSource(const SourceDetails& dragSourceDetails)
{
    return dragSourceDetails.description.toString().startsWith("asset|");
}

void ViewportComponent::itemDropped(const SourceDetails& dragSourceDetails)
{
    if (onAssetDropped)
        onAssetDropped(dragSourceDetails.description.toString(), dragSourceDetails.localPosition);
}

bool ViewportComponent::desktopRay(const juce::Point<float>& screenPosition,
                                   juce::Vector3D<float>& origin,
                                   juce::Vector3D<float>& direction) const
{
    if (getWidth() <= 0 || getHeight() <= 0) return false;
    juce::Vector3D<float> forward;
    EditorView view;
    {
        const juce::ScopedLock lock(stateLock_);
        origin = lastCameraPosition_;
        forward = lastCameraForward_.normalised();
        view = lastDrawnView_;
    }
    if (forward.length() < 0.001f) return false;
    const float x = 2.0f * screenPosition.x / static_cast<float>(getWidth()) - 1.0f;
    const float y = 1.0f - 2.0f * screenPosition.y / static_cast<float>(getHeight());
    if (view.orthographic()) {
        // Parallel rays, starting well behind the view plane so everything the view draws is in front of them.
        const auto right = (forward ^ view.up).normalised();
        const auto up = (right ^ forward).normalised();
        const float aspect = static_cast<float>(getWidth()) / static_cast<float>(getHeight());
        origin = view.position + right * (x * aspect * view.halfHeight) + up * (y * view.halfHeight) - forward * kParallelRayBack;
        direction = forward;
        return true;
    }
    const auto worldUp = juce::Vector3D<float>{ 0.0f, 1.0f, 0.0f };
    const auto right = (forward ^ worldUp).normalised();
    const auto up = (right ^ forward).normalised();
    constexpr float verticalFov = juce::MathConstants<float>::pi / 4.0f;
    const float tangent = std::tan(verticalFov * 0.5f);
    const float aspect = static_cast<float>(getWidth()) / static_cast<float>(getHeight());
    direction = (forward + right * (x * aspect * tangent) + up * (y * tangent)).normalised();
    return true;
}

namespace {
// Clicking any part of a composed object in the viewport must select the
// WHOLE object, never an individual sub-part directly -- a Mesh-kind
// component's own child entity is an implementation detail of how the
// object is built, not something to select/move on its own (the Hierarchy
// panel is where individual parts are visible/inspectable; the viewport
// is not). "The whole object" is the OUTERMOST entity carrying
// ObjectDefinitionRef along the Parent chain from `entity` -- a nested
// composition (a Child-kind component inside another Object Definition,
// e.g. a door housing a handle) carries ObjectDefinitionRef at EVERY
// level, so this must walk past every one of them, not stop at the
// first, to land on the true top-level object rather than an
// intermediate one.
entt::entity ResolveWholeObjectEntity(const entt::registry& registry, entt::entity entity) {
    entt::entity result = entity;
    entt::entity current = entity;
    while (registry.valid(current)) {
        const auto* parent = registry.try_get<const scene::Parent>(current);
        if (parent == nullptr || parent->value == entt::null || !registry.valid(parent->value)) break;
        if (!registry.all_of<const scene::ObjectDefinitionRef>(parent->value)) break;
        result = parent->value;
        current = parent->value;
    }
    return result;
}
} // namespace

entt::entity ViewportComponent::desktopPick(const juce::Vector3D<float>& origin,
                                            const juce::Vector3D<float>& direction,
                                            float& distance) const
{
    distance = 8.0f;
    {
        const juce::ScopedLock stateGuard(stateLock_);
        if (lastDrawnView_.orthographic()) distance = kParallelRayBack * 2.0f;
    }
    entt::entity closest = entt::null;
    const std::lock_guard<std::mutex> lock(world_.RegistryMutex());
    const auto view = world_.Registry().view<const scene::Transform, const scene::MeshAssetReference>();
    for (const auto entity : view) {
        const auto& transform = view.get<const scene::Transform>(entity);
        if (const auto* flags = world_.Registry().try_get<const scene::SceneFlags>(entity);
            flags != nullptr && (!flags->visible || (flags->editorOnly && isPlaying_)))
            continue;
        // transform.position/scale are LOCAL, relative to this entity's
        // Parent (see docs/OBJECT_MODEL.md) -- an entity with a real
        // parent (any Mesh-kind component of an Object Definition, always,
        // per instantiateDefinition) renders wherever WorldModelMatrix
        // composes it to, not at its own raw Transform. Hit-testing
        // against the raw local Transform picked the wrong point in space
        // for any such entity; the world-composed matrix's translation is
        // what actually matches what's on screen. (Scale composition
        // across a rotated/scaled parent chain isn't accounted for here --
        // halfExtents still uses this entity's own local scale only, an
        // accepted simplification for axis-aligned box picking.)
        const auto worldMatrix = scene::WorldModelMatrix(world_.Registry(), entity);
        const auto worldPosition = scene::MatrixTranslation(worldMatrix);
        const auto halfExtents = juce::Vector3D<float>{ std::abs(transform.scale.x) * 0.5f,
                                                          std::abs(transform.scale.y) * 0.5f,
                                                          std::abs(transform.scale.z) * 0.5f };
        float hitDistance = 0.0f;
        juce::Vector3D<float> normal;
        if (RayAxisAlignedBoxHit(origin, direction, worldPosition, halfExtents,
                                 hitDistance, normal, distance) && hitDistance < distance) {
            distance = hitDistance;
            closest = entity;
        }
    }
    return closest == entt::null ? entt::null : ResolveWholeObjectEntity(world_.Registry(), closest);
}

interaction::TranslationConstraint ViewportComponent::constraintFor(TranslationHandle handle) const
{
    switch (handle) {
        case TranslationHandle::xAxis: return { true, false, false };
        case TranslationHandle::yAxis: return { false, true, false };
        case TranslationHandle::zAxis: return { false, false, true };
        case TranslationHandle::xyPlane: return { true, true, false };
        case TranslationHandle::xzPlane: return { true, false, true };
        case TranslationHandle::yzPlane: return { false, true, true };
        default: return {};
    }
}

ViewportComponent::TranslationHandle ViewportComponent::desktopGizmoHandle(
    const juce::Vector3D<float>& origin, const juce::Vector3D<float>& direction) const
{
    VRTransformGizmo gizmo;
    {
        const juce::ScopedLock lock(desktopGizmoLock_);
        gizmo = desktopTransformGizmo_;
    }
    if (gizmo.entity == entt::null) return TranslationHandle::none;
    const auto& center = gizmo.center;
    const float size = gizmo.scale;
    const auto mode = interactions_.gizmoMode();

    // The centre handle: free-move in position mode, uniform scale in
    // scale mode. Meaningless in rotate mode, but harmless to leave
    // testable there too since nothing renders it in that mode.
    const auto toCenter = center - origin;
    const float centerDistance = toCenter * direction;
    if (centerDistance > 0.0f && (toCenter - direction * centerDistance).length() < size * 0.13f)
        return TranslationHandle::free;

    // positionAxes is world-aligned unless GizmoMode::position + local
    // space are both active (see RefreshDesktopGizmo); scale and
    // rotate modes below intentionally don't consult it yet.
    const auto& worldOrLocal = mode == interaction::GizmoMode::position
                                   ? gizmo.positionAxes
                                  : std::array<juce::Vector3D<float>, 3>{{ { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } }};
    const std::array<std::pair<TranslationHandle, juce::Vector3D<float>>, 3> axes{{
        { TranslationHandle::xAxis, worldOrLocal[0] },
        { TranslationHandle::yAxis, worldOrLocal[1] },
        { TranslationHandle::zAxis, worldOrLocal[2] }
    }};

    if (mode == interaction::GizmoMode::rotate) {
        for (const auto& [handle, axis] : axes) {
            float angle = 0.0f, distanceFromCentre = 0.0f;
            if (!RingAngle(origin, direction, center, axis, angle, distanceFromCentre)) continue;
            if (std::abs(distanceFromCentre - size) > size * 0.22f) continue;
            return handle;
        }
        return TranslationHandle::none;
    }

    for (const auto& [handle, axis] : axes) {
        float rayDistance = 0.0f;
        if (RaySegmentDistance(origin, direction, center + axis * (size * 0.18f), center + axis * size, rayDistance) < size * 0.12f)
            return handle;
    }

    if (mode == interaction::GizmoMode::position) {
        const std::array<std::tuple<TranslationHandle, juce::Vector3D<float>, juce::Vector3D<float>>, 3> planes{{
            { TranslationHandle::xyPlane, axes[0].second, axes[1].second },
            { TranslationHandle::xzPlane, axes[0].second, axes[2].second },
            { TranslationHandle::yzPlane, axes[1].second, axes[2].second }
        }};
        for (const auto& [handle, axisA, axisB] : planes) {
            float planeDistance = 0.0f;
            if (RayPlaneHandleHit(origin, direction, center, size, axisA, axisB, planeDistance))
                return handle;
        }
    }
    return TranslationHandle::none;
}

void ViewportComponent::RefreshDesktopGizmo()
{
    VRTransformGizmo gizmo;
    const auto selected = interactions_.selected();
    if (selected == entt::null) {
        const juce::ScopedLock lock(desktopGizmoLock_);
        desktopTransformGizmo_ = {};
        return;
    }
    const std::lock_guard<std::mutex> lock(world_.RegistryMutex());
    auto& registry = world_.Registry();
    if (!registry.valid(selected) || !registry.all_of<scene::Transform>(selected)) {
        const juce::ScopedLock gizmoLock(desktopGizmoLock_);
        desktopTransformGizmo_ = {};
        return;
    }
    const auto& transform = registry.get<scene::Transform>(selected);
    gizmo.entity = selected;
    // transform.position is LOCAL (relative to Parent) -- the gizmo widget
    // has to be drawn at the WORLD position that matches where the
    // selected entity actually renders, same reasoning as desktopPick's
    // fix above.
    gizmo.center = scene::MatrixTranslation(scene::WorldModelMatrix(registry, selected));
    gizmo.scale = 0.8f;
    if (interactions_.gizmoMode() == interaction::GizmoMode::position &&
        interactions_.transformSpace() == interaction::TransformSpace::local) {
        const auto rotation = juce::Matrix3D<float>::rotation(scene::ToJuceVector3D(transform.eulerRotationRadians));
        gizmo.positionAxes = {{ { rotation.mat[0], rotation.mat[1], rotation.mat[2] },
                                { rotation.mat[4], rotation.mat[5], rotation.mat[6] },
                                { rotation.mat[8], rotation.mat[9], rotation.mat[10] } }};
    }
    const juce::ScopedLock gizmoLock(desktopGizmoLock_);
    desktopTransformGizmo_ = gizmo;
}

void ViewportComponent::SetTerrainDebug(render::TerrainDebugState state)
{
    {
        std::lock_guard lock(terrainDebugMutex_);
        terrainDebug_ = std::make_shared<const render::TerrainDebugState>(std::move(state));
    }
    MarkFrameSnapshotDirty();
}

void ViewportComponent::CaptureFrame(std::function<void(juce::Image)> done)
{
    {
        std::lock_guard lock(captureMutex_);
        captureRequest_ = std::move(done);
    }
    MarkFrameSnapshotDirty();
}

void ViewportComponent::mouseMove(const juce::MouseEvent& event)
{
    if (!onToolHover) return;
    juce::Vector3D<float> origin, direction;
    if (desktopRay(event.position, origin, direction)) onToolHover(origin, direction);
}

void ViewportComponent::mouseDown(const juce::MouseEvent& event)
{
    if (!event.mods.isLeftButtonDown() || event.mods.isRightButtonDown()) return;
    grabKeyboardFocus();
    handleDesktopPointer(event.position, true);
}

void ViewportComponent::mouseDrag(const juce::MouseEvent& event)
{
    // Right mouse belongs exclusively to FreeCamera. Without this guard its
    // first movement was treated as a fresh editor pointer press, selecting
    // whatever happened to sit under the fly-navigation cursor.
    if (!event.mods.isLeftButtonDown() || event.mods.isRightButtonDown()) return;
    handleDesktopPointer(event.position, true);
}

void ViewportComponent::mouseUp(const juce::MouseEvent& event)
{
    handleDesktopPointer(event.position, false);
}

// Render-thread-only: called once per frame from renderOpenGL(). Reads the
// atomics mouseDown/mouseDrag/mouseUp write, and does everything that used
// to live directly in those message-thread callbacks -- ray cast, gizmo
// hit test, select, and the begin/update/end EditorInteraction calls.
int ViewportComponent::HandleAxisIndex(TranslationHandle handle) {
    switch (handle) {
        case TranslationHandle::xAxis: return 0;
        case TranslationHandle::yAxis: return 1;
        case TranslationHandle::zAxis: return 2;
        case TranslationHandle::free: return -1;
        default: return -2;
    }
}

void ViewportComponent::handleDesktopPointer(const juce::Point<float>& screenPos, bool isDown)
{
    if (onToolPointer) {
        juce::Vector3D<float> toolOrigin, toolDirection;
        if (desktopRay(screenPos, toolOrigin, toolDirection) && onToolPointer(toolOrigin, toolDirection, isDown)) {
            desktopMouseWasDown_ = isDown;
            return;
        }
    }
    const auto mode = interactions_.gizmoMode();
    VRTransformGizmo gizmo;
    {
        const juce::ScopedLock lock(desktopGizmoLock_);
        gizmo = desktopTransformGizmo_;
    }

    if (isDown && !desktopMouseWasDown_) {
        // Press: hit-test the gizmo handles first; if nothing hit, fall
        // back to plain object selection, same behaviour as before.
        juce::Vector3D<float> origin, direction;
        if (desktopRay(screenPos, origin, direction)) {
            const auto handle = desktopGizmoHandle(origin, direction);
            const auto axisIndex = HandleAxisIndex(handle);
            if (handle != TranslationHandle::none && gizmo.entity != entt::null &&
                mode == interaction::GizmoMode::rotate && axisIndex >= 0) {
                const std::array<juce::Vector3D<float>, 3> rotateAxes{{
                    { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } }};
                float angle = 0.0f, distanceFromCentre = 0.0f;
                if (RingAngle(origin, direction, gizmo.center, rotateAxes[static_cast<std::size_t>(axisIndex)], angle, distanceFromCentre) &&
                    interactions_.beginRotation(gizmo.entity, axisIndex, angle)) {
                    desktopTransformDrag_ = true;
                    desktopRotationAxisIndex_ = axisIndex;
                }
            } else if (handle != TranslationHandle::none && gizmo.entity != entt::null &&
                       mode == interaction::GizmoMode::scale && axisIndex != -2) {
                desktopDragDistance_ = juce::jmax(0.2f, (gizmo.center - origin).length());
                if (interactions_.beginScale(gizmo.entity, axisIndex,
                        scene::ToVec3(origin + direction * desktopDragDistance_)))
                    desktopTransformDrag_ = true;
            } else if (handle != TranslationHandle::none && gizmo.entity != entt::null &&
                       mode == interaction::GizmoMode::position) {
                desktopDragDistance_ = juce::jmax(0.2f, (gizmo.center - origin).length());
                // Single-axis handles only: pass the axis direction actually
                // drawn/hit-tested (world or the entity's local basis vector,
                // per positionAxes -- see RefreshDesktopGizmo) so the
                // drag itself matches what's on screen. Plane/free handles
                // keep the existing world-aligned constraint mask, unaffected
                // by local/world space.
                const std::optional<engine::Vec3> localAxis = axisIndex >= 0 && axisIndex < 3
                    ? std::optional<engine::Vec3>(scene::ToVec3(gizmo.positionAxes[static_cast<std::size_t>(axisIndex)]))
                    : std::nullopt;
                if (interactions_.beginTranslation(gizmo.entity,
                        scene::ToVec3(origin + direction * desktopDragDistance_), constraintFor(handle), localAxis)) {
                    desktopTransformDrag_ = true;
                    desktopDragFree_ = handle == TranslationHandle::free;
                }
            } else {
                float hitDistance = 0.0f;
                interactions_.select(desktopPick(origin, direction, hitDistance));
            }
        }
    } else if (isDown && desktopMouseWasDown_ && desktopTransformDrag_) {
        // Held, and a gizmo drag is active: keep applying it, using
        // whichever mode's update call started this drag.
        juce::Vector3D<float> origin, direction;
        if (!desktopRay(screenPos, origin, direction)) { desktopMouseWasDown_ = isDown; return; }
        if (mode == interaction::GizmoMode::rotate && desktopRotationAxisIndex_ >= 0) {
            const std::array<juce::Vector3D<float>, 3> rotateAxes{{
                { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } }};
            float angle = 0.0f, distanceFromCentre = 0.0f;
            if (RingAngle(origin, direction, vrTransformGizmo_.center,
                          rotateAxes[static_cast<std::size_t>(desktopRotationAxisIndex_)], angle, distanceFromCentre))
                interactions_.updateRotation(angle);
        } else if (mode == interaction::GizmoMode::scale) {
            interactions_.updateScale(scene::ToVec3(origin + direction * desktopDragDistance_));
        } else {
            bool placed = false;
            const auto grabbed = interactions_.grabbedEntity();
            if (desktopDragFree_ && interactions_.snapSettings().surface && grabbed != entt::null) {
                // Surface snap: rest the object's box on the surface under the pointer, centred on the hit point.
                const auto hit = SurfaceUnder(origin, direction, grabbed);
                juce::Vector3D<float> low, high;
                if (hit.hit && EntityBox(grabbed, low, high)) {
                    juce::Vector3D<float> pivot;
                    {
                        const std::lock_guard<std::mutex> lock(world_.RegistryMutex());
                        pivot = scene::MatrixTranslation(scene::WorldModelMatrix(world_.Registry(), grabbed));
                    }
                    const auto centre = (low + high) * 0.5f;
                    const auto half = (high - low) * 0.5f;
                    const auto& n = hit.normal;
                    const float along = std::abs(half.x * n.x) + std::abs(half.y * n.y) + std::abs(half.z * n.z);
                    const auto target = hit.point + n * along + (pivot - centre);
                    placed = interactions_.placeGrabbedAt(scene::ToVec3(target));
                    if (placed) { lastSurfaceSnap_ = hit; ++surfaceSnaps_; }
                }
            }
            if (!placed) interactions_.updateTranslation(scene::ToVec3(origin + direction * desktopDragDistance_));
        }
        RefreshDesktopGizmo();
    } else if (!isDown && desktopMouseWasDown_ && desktopTransformDrag_) {
        // Released: commit the drag to the undo stack.
        desktopTransformDrag_ = false;
        desktopDragFree_ = false;
        desktopRotationAxisIndex_ = -1;
        interactions_.endGrab();
        RefreshDesktopGizmo();
    }

    desktopMouseWasDown_ = isDown;
}

void ViewportComponent::copyDesktopGizmoForRender()
{
    const juce::ScopedLock lock(desktopGizmoLock_);
    vrTransformGizmo_ = desktopTransformGizmo_;
}

void ViewportComponent::RunOnGLThread(std::function<void()> work, bool blockUntilFinished) {
    diagnostics::RenderDiagnostics::ScopedBlock block(blockUntilFinished ? "RunOnGLThread blocking wait" : "RunOnGLThread queue", 5.0);
    openGLContext_.executeOnGLThread([work = std::move(work)](juce::OpenGLContext&) { work(); }, blockUntilFinished);
}

void ViewportComponent::updateVREditorRig(float deltaSeconds)
{
    if (interactions_.locomotionMode() != interaction::LocomotionMode::seatedFly) return;
    const auto deadZone = [](float value) { return std::abs(value) > 0.15f ? value : 0.0f; };
    const auto& move = vrFrame_.leftController.thumbstick;
    const auto& steer = vrFrame_.rightController.thumbstick;
    vrRigYaw_ += deadZone(steer.x) * 1.7f * deltaSeconds;
    // Pushing the right stick forward looks down; pulling it back looks up.
    vrRigPitch_ = juce::jlimit(-1.15f, 1.15f, vrRigPitch_ - deadZone(steer.y) * 1.2f * deltaSeconds);
    // Fly in the direction the headset camera is looking, including pitch.
    // Strafe remains horizontal so left/right stays predictable while seated.
    auto forward = RotateYaw(RotateBy(vrFrame_.leftEye.pose.orientation, { 0.0f, 0.0f, -1.0f }), vrRigYaw_);
    const auto cameraUp = RotateYaw(RotateBy(vrFrame_.leftEye.pose.orientation, { 0.0f, 1.0f, 0.0f }), vrRigYaw_);
    const auto cameraRight = (forward ^ cameraUp).normalised();
    forward = RotateAround(forward, cameraRight, vrRigPitch_).normalised();
    const auto right = juce::Vector3D<float>{ std::cos(vrRigYaw_), 0.0f, std::sin(vrRigYaw_) };
    constexpr float speed = 4.0f;
    vrRigPosition_ += forward * (deadZone(move.y) * speed * deltaSeconds);
    vrRigPosition_ += right * (deadZone(move.x) * speed * deltaSeconds);
    if (vrFrame_.rightController.primaryPressed) vrRigPosition_.y += speed * deltaSeconds;
    if (vrFrame_.leftController.primaryPressed) vrRigPosition_.y -= speed * deltaSeconds;
}

void ViewportComponent::updateVRInteraction()
{
    vrHoverActive_ = false;
    vrTransformGizmo_ = {};
    const auto selected = interactions_.selected();
    if (selected != entt::null) {
        std::lock_guard<std::mutex> lock(world_.RegistryMutex());
        auto& registry = world_.Registry();
        if (registry.valid(selected) && registry.all_of<scene::Transform>(selected)) {
            vrTransformGizmo_.entity = selected;
            // See RefreshDesktopGizmo's identical fix -- Transform
            // is local, the gizmo needs the world-composed position.
            vrTransformGizmo_.center = scene::MatrixTranslation(scene::WorldModelMatrix(registry, selected));
            vrTransformGizmo_.scale = 0.8f;
        }
    }

    const auto constraintFor = [](TranslationHandle handle) {
        switch (handle) {
            case TranslationHandle::xAxis: return interaction::TranslationConstraint{ true, false, false };
            case TranslationHandle::yAxis: return interaction::TranslationConstraint{ false, true, false };
            case TranslationHandle::zAxis: return interaction::TranslationConstraint{ false, false, true };
            case TranslationHandle::xyPlane: return interaction::TranslationConstraint{ true, true, false };
            case TranslationHandle::xzPlane: return interaction::TranslationConstraint{ true, false, true };
            case TranslationHandle::yzPlane: return interaction::TranslationConstraint{ false, true, true };
            default: return interaction::TranslationConstraint{};
        }
    };
    const auto findHandle = [&](const VRWandRay& wand) {
        if (vrTransformGizmo_.entity == entt::null) return TranslationHandle::none;
        const auto& c = vrTransformGizmo_.center;
        const float length = vrTransformGizmo_.scale;
        const std::array<std::pair<TranslationHandle, juce::Vector3D<float>>, 3> axes{{
            { TranslationHandle::xAxis, { 1.0f, 0.0f, 0.0f } },
            { TranslationHandle::yAxis, { 0.0f, 1.0f, 0.0f } },
            { TranslationHandle::zAxis, { 0.0f, 0.0f, 1.0f } }
        }};
        TranslationHandle result = TranslationHandle::none;
        float nearest = 8.1f;
        const auto rayDirection = (wand.end - wand.start).normalised();
        const auto toCenter = c - wand.start;
        const float centerDistance = toCenter * rayDirection;
        if (centerDistance > 0.0f && centerDistance < nearest &&
            (toCenter - rayDirection * centerDistance).length() < 0.12f * length) {
            nearest = centerDistance;
            result = TranslationHandle::free;
        }
        for (const auto& [handle, axis] : axes) {
            float rayDistance = 0.0f;
            if (RaySegmentDistance(wand.start, rayDirection, c, c + axis * length, rayDistance) < 0.10f &&
                rayDistance < nearest) {
                nearest = rayDistance;
                result = handle;
            }
        }
        const auto planeHandle = [&](TranslationHandle handle, int a, int b) {
            const auto direction = rayDirection;
            const float directionComponent[3]{ direction.x, direction.y, direction.z };
            const float originComponent[3]{ wand.start.x, wand.start.y, wand.start.z };
            const float centerComponent[3]{ c.x, c.y, c.z };
            const int normal = 3 - a - b;
            if (std::abs(directionComponent[normal]) < 0.0001f) return;
            const float distance = (centerComponent[normal] - originComponent[normal]) / directionComponent[normal];
            if (distance <= 0.0f || distance >= nearest) return;
            const auto hit = wand.start + direction * distance;
            const float hitComponent[3]{ hit.x, hit.y, hit.z };
            const float low = 0.16f * length, high = 0.48f * length;
            const float da = std::abs(hitComponent[a] - centerComponent[a]);
            const float db = std::abs(hitComponent[b] - centerComponent[b]);
            if (da >= low && da <= high && db >= low && db <= high) { nearest = distance; result = handle; }
        };
        planeHandle(TranslationHandle::xyPlane, 0, 1);
        planeHandle(TranslationHandle::xzPlane, 0, 2);
        planeHandle(TranslationHandle::yzPlane, 1, 2);
        return result;
    };

    const std::array<engine::vr::ControllerState, 2> controllers{ vrFrame_.leftController, vrFrame_.rightController };
    for (std::size_t index = 0; index < controllers.size(); ++index) {
        const auto& controller = controllers[index];
        auto& wand = vrWands_[index];
        wand = {};
        if (!controller.connected) continue;
        wand.active = true;
        const auto origin = vrRigPosition_ + RotateYaw({ controller.pose.position.x, controller.pose.position.y, controller.pose.position.z }, vrRigYaw_);
        const auto direction = RotateYaw(RotateBy(controller.pose.orientation, { 0.0f, 0.0f, -1.0f }), vrRigYaw_).normalised();
        wand.start = origin + direction * 0.08f;
        wand.end = origin + direction * 8.0f;
        float nearest = 8.0f;
        {
            std::lock_guard<std::mutex> lock(world_.RegistryMutex());
            auto& registry = world_.Registry();
            const auto entities = registry.view<const scene::Transform, const scene::MeshRenderer>();
            for (const auto entity : entities) {
                const auto& transform = entities.get<const scene::Transform>(entity);
                const auto center = scene::ToJuceVector3D(transform.position);
                const juce::Vector3D<float> halfExtents{
                    std::abs(transform.scale.x) * 0.5f,
                    std::abs(transform.scale.y) * 0.5f,
                    std::abs(transform.scale.z) * 0.5f
                };
                float hitDistance = 0.0f;
                juce::Vector3D<float> hitNormal;
                if (RayAxisAlignedBoxHit(wand.start, direction, center, halfExtents, hitDistance, hitNormal) && hitDistance < nearest) {
                    nearest = hitDistance;
                    wand.hit = true;
                    wand.entity = entity;
                    wand.surfaceNormal = hitNormal;
                }
            }
        }
        if (wand.hit) wand.end = wand.start + direction * nearest;
        if (wand.hit && !vrHoverActive_) {
            // Mark the exact wand contact point.  Scaling feedback by the
            // selected mesh made a wall produce an absurd room-sized ring.
            vrHoverCenter_ = wand.end;
            vrHoverNormal_ = wand.surfaceNormal;
            vrHoverRadius_ = 0.16f;
            vrHoverActive_ = true;
        }
        vrHoveredHandles_[index] = findHandle(wand);
        if (vrHoveredHandles_[index] != TranslationHandle::none) vrTransformGizmo_.hovered = vrHoveredHandles_[index];
        if (controller.selectPressed && !vrSelectWasPressed_[index] && wand.hit) interactions_.select(wand.entity);
        if (controller.gripPressed && !vrGripWasPressed_[index]) {
            if (vrHoveredHandles_[index] != TranslationHandle::none && vrTransformGizmo_.entity != entt::null) {
                if (interactions_.beginTranslation(vrTransformGizmo_.entity, scene::ToVec3(origin), constraintFor(vrHoveredHandles_[index])))
                    vrTranslationController_ = static_cast<int>(index);
            } else if (wand.hit && interactions_.beginTranslation(wand.entity, scene::ToVec3(origin), {})) {
                vrTranslationController_ = static_cast<int>(index);
            }
        }
        if (controller.gripPressed && vrTranslationController_ == static_cast<int>(index))
            interactions_.updateTranslation(scene::ToVec3(origin));
        if (!controller.gripPressed && vrGripWasPressed_[index] && vrTranslationController_ == static_cast<int>(index)) {
            interactions_.endGrab();
            vrTranslationController_ = -1;
        }
        vrSelectWasPressed_[index] = controller.selectPressed;
        vrGripWasPressed_[index] = controller.gripPressed;
    }
}

void ViewportComponent::uploadVRWands(const std::array<vr::PointerHint,2>* gameplay)
{
    struct WandVertex { float position[3]; };
    std::vector<WandVertex> vertices;
    for (const auto& wand : vrWands_) {
        const auto direction = wand.active ? (wand.end - wand.start).normalised() : juce::Vector3D<float>{};
        // This is deliberately a distinct, substantial handle rather than
        // merely the first few centimetres of the ray.  It keeps the editor
        // tool readable as a wand, even against the bright room/grid.
        const auto handleEnd = gameplay ? wand.start : wand.start + direction * 0.42f;
        for (const auto& point : { wand.start, handleEnd, handleEnd, wand.end })
            vertices.push_back({ { point.x, point.y, point.z } });
        constexpr float endpointRadius=0.012f;
        for (const auto offset : std::array<juce::Vector3D<float>,3>{{{endpointRadius,0,0},{0,endpointRadius,0},{0,0,endpointRadius}}}) {
            const auto point=wand.end-direction*0.008f;
            for (const auto tip : {point-offset,point+offset})
                vertices.push_back({{tip.x,tip.y,tip.z}});
        }
    }
    vrHandRanges_={};
    vrTeleportRanges_={};
    if (gameplay) for (std::size_t hand=0;hand<gameplay->size();++hand) {
        // The teleport arc (line segments) and a ring on the landing point.
        const auto& aiming=(*gameplay)[hand].teleport;
        if (!aiming.active || aiming.count<2) continue;
        const auto first=static_cast<GLint>(vertices.size());
        for (int k=0;k+1<aiming.count;++k) {
            const auto& a=aiming.arc[static_cast<std::size_t>(k)];
            const auto& b=aiming.arc[static_cast<std::size_t>(k+1)];
            vertices.push_back({{a.x,a.y,a.z}});
            vertices.push_back({{b.x,b.y,b.z}});
        }
        constexpr int ringSegments=24;
        constexpr float ringRadius=0.28f;
        const auto& centre=aiming.landing;
        for (int k=0;k<ringSegments;++k) {
            const float t0=2.0f*std::numbers::pi_v<float>*static_cast<float>(k)/ringSegments;
            const float t1=2.0f*std::numbers::pi_v<float>*static_cast<float>(k+1)/ringSegments;
            vertices.push_back({{centre.x+ringRadius*std::cos(t0),centre.y+0.02f,centre.z+ringRadius*std::sin(t0)}});
            vertices.push_back({{centre.x+ringRadius*std::cos(t1),centre.y+0.02f,centre.z+ringRadius*std::sin(t1)}});
        }
        vrTeleportRanges_[hand]={first,static_cast<GLsizei>(vertices.size()-first),aiming.valid};
    }
    if (gameplay) for (std::size_t hand=0;hand<gameplay->size();++hand) {
        const auto& state=(*gameplay)[hand];
        if (!state.hand || bodyHands_) continue;
        const auto pose=*state.hand;
        const auto first=static_cast<GLint>(vertices.size());
        namespace v=engine::vr;
        const auto emit=[&](engine::Vec3 local) {
            const auto world=v::Add(pose.position,v::Rotate(pose.orientation,local));
            vertices.push_back({{world.x,world.y,world.z}});
        };
        // Palm and rounded finger links are small tracked meshes independent of the player model.
        const auto glovePart=[&](engine::Vec3 centre,engine::Vec3 radii,float flex) {
            constexpr int slices=8, bands=4;
            const auto point=[&](int band,int slice) {
                const float phi=std::numbers::pi_v<float>*band/bands;
                const float theta=2.0f*std::numbers::pi_v<float>*slice/slices;
                const float x=radii.x*std::sin(phi)*std::cos(theta);
                const float y=radii.y*std::sin(phi)*std::sin(theta);
                const float z=radii.z*std::cos(phi);
                return v::Add(centre,{x,y*std::cos(flex)+z*std::sin(flex),z*std::cos(flex)-y*std::sin(flex)});
            };
            for (int band=0;band<bands;++band) for (int slice=0;slice<slices;++slice) {
                const auto a=point(band,slice), b=point(band+1,slice);
                const auto c=point(band+1,slice+1), d=point(band,slice+1);
                for (auto vertex : {a,b,c,a,c,d}) emit(vertex);
            }
        };
        const float mirror=hand==0 ? 1.0f : -1.0f;
        glovePart({0,0,0.016f},{0.039f,0.023f,0.052f},0);
        glovePart({0,0,0.059f},{0.034f,0.022f,0.020f},0);
        for (int finger=0;finger<4;++finger) {
            const float curl=(finger==0 ? state.trigger : state.grip)*1.15f;
            const float x=mirror*(0.026f-0.0175f*finger);
            const float length=finger==3 ? 0.020f : 0.026f;
            const float knuckle=-0.027f;
            const auto fingerPoint=[&](float distance,float flex) {
                return engine::Vec3{x,-distance*std::sin(flex),knuckle-distance*std::cos(flex)};
            };
            glovePart(fingerPoint(length*0.56f,curl),{0.009f,0.009f,length*0.62f},curl);
            auto tip=v::Add(fingerPoint(length,curl),{0,-length*0.30f*std::sin(1.45f*curl),
                                                       -length*0.30f*std::cos(1.45f*curl)});
            glovePart(tip,{0.008f,0.008f,length*0.50f},curl*1.45f);
        }
        glovePart({mirror*0.041f,-0.006f-state.grip*0.011f,-0.014f},{0.014f,0.012f,0.029f},state.grip*0.7f);
        vrHandRanges_[hand]={first,static_cast<GLsizei>(vertices.size()-first)};
    }
    vrWandVertexCount_ = static_cast<GLsizei>(vertices.size());
    if (vertices.empty()) return;
    vrWandVertexBuffer_.Upload(GL_ARRAY_BUFFER, vertices.data(), vertices.size() * sizeof(WandVertex), GL_DYNAMIC_DRAW);
    vrWandVertexArray_.Bind();
    vrWandVertexBuffer_.Bind(GL_ARRAY_BUFFER);
    vrWandVertexArray_.SetAttribute(0, 3, sizeof(WandVertex), 0);
    gl::VertexArray::Unbind();
}

void ViewportComponent::uploadVRTransformGizmo()
{
    struct GizmoVertex { float position[3]; };
    // Three arrow groups (6 vertices each, offset 0), plane square
    // outlines (24, offset 18), a central free-move cube (24, offset 42),
    // the plane squares' filled translucent surfaces (18 -- 2 triangles x
    // 3 planes, offset 66), and three rotation rings (96 -- 16 segments x
    // 2 verts x 3 rings, offset 84). Keep these fixed offsets so the draw
    // path can colour/blend the conventional editor handles independently,
    // and so it can pick which groups to draw for the active GizmoMode --
    // all groups are always built regardless of mode (this geometry is
    // tiny; not worth the complexity of only building what's shown) but
    // only the relevant ones are ever issued a draw call.
    std::vector<GizmoVertex> vertices(180);
    const auto writeLine = [&](std::size_t& cursor, const juce::Vector3D<float>& a, const juce::Vector3D<float>& b) {
        vertices[cursor++] = { { a.x, a.y, a.z } };
        vertices[cursor++] = { { b.x, b.y, b.z } };
    };
    const auto addLine = [&](const juce::Vector3D<float>& a, const juce::Vector3D<float>& b) {
        vertices.push_back({ { a.x, a.y, a.z } });
        vertices.push_back({ { b.x, b.y, b.z } });
    };
    if (vrTransformGizmo_.entity != entt::null) {
        const auto c = vrTransformGizmo_.center;
        const float s = vrTransformGizmo_.scale;
        // World-aligned unless position mode + local space are both
        // active (see RefreshDesktopGizmo) -- used for the
        // arrows and plane quads below. Rotation rings, further down,
        // intentionally always use plain world axes instead.
        const auto& axes = vrTransformGizmo_.positionAxes;
        for (std::size_t axis = 0; axis < axes.size(); ++axis) {
            const auto end = c + axes[axis] * s;
            const auto sideA = axis == 0 ? axes[1] : axes[0];
            const auto sideB = axis == 2 ? axes[1] : axes[2];
            std::size_t cursor = axis * 6;
            writeLine(cursor, c, end);
            writeLine(cursor, end, end - axes[axis] * (0.18f * s) + sideA * (0.10f * s));
            writeLine(cursor, end, end - axes[axis] * (0.18f * s) + sideB * (0.10f * s));
        }
        std::size_t planeCursor = 18;
        std::size_t planeFillCursor = 66;
        const auto addPlane = [&](const juce::Vector3D<float>& a, const juce::Vector3D<float>& b) {
            const auto quad = PlaneHandleQuad(c, s, a, b);
            for (const auto& pair : std::array<std::pair<juce::Vector3D<float>, juce::Vector3D<float>>, 4>{{ { quad[0], quad[1] }, { quad[1], quad[2] }, { quad[2], quad[3] }, { quad[3], quad[0] } }})
                writeLine(planeCursor, pair.first, pair.second);
            // Filled translucent surface: two triangles covering the same quad.
            for (const auto index : { 0, 1, 2, 0, 2, 3 })
                vertices[planeFillCursor++] = { { quad[index].x, quad[index].y, quad[index].z } };
        };
        addPlane(axes[0], axes[1]); // XY
        addPlane(axes[0], axes[2]); // XZ
        addPlane(axes[1], axes[2]); // YZ
        const float half = 0.11f * s;
        const std::array<juce::Vector3D<float>, 8> cube{{
            c + juce::Vector3D<float>{ -half, -half, -half }, c + juce::Vector3D<float>{ half, -half, -half },
            c + juce::Vector3D<float>{ half, half, -half }, c + juce::Vector3D<float>{ -half, half, -half },
            c + juce::Vector3D<float>{ -half, -half, half }, c + juce::Vector3D<float>{ half, -half, half },
            c + juce::Vector3D<float>{ half, half, half }, c + juce::Vector3D<float>{ -half, half, half }
        }};
        std::size_t cubeCursor = 42;
        for (const auto& edge : std::array<std::pair<int, int>, 12>{{ { 0, 1 }, { 1, 2 }, { 2, 3 }, { 3, 0 }, { 4, 5 }, { 5, 6 }, { 6, 7 }, { 7, 4 }, { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 } }})
            writeLine(cubeCursor, cube[edge.first], cube[edge.second]);

        constexpr int ringSegments = 16;
        std::size_t ringCursor = 84;
        for (const auto& axis : axes) {
            const auto helper = std::abs(axis.y) < 0.9f ? juce::Vector3D<float>{ 0.0f, 1.0f, 0.0f } : juce::Vector3D<float>{ 1.0f, 0.0f, 0.0f };
            const auto ringU = (axis ^ helper).normalised();
            const auto ringV = (axis ^ ringU).normalised();
            for (int segment = 0; segment < ringSegments; ++segment) {
                const float a = juce::MathConstants<float>::twoPi * static_cast<float>(segment) / ringSegments;
                const float b = juce::MathConstants<float>::twoPi * static_cast<float>(segment + 1) / ringSegments;
                writeLine(ringCursor, c + ringU * (std::cos(a) * s) + ringV * (std::sin(a) * s),
                                     c + ringU * (std::cos(b) * s) + ringV * (std::sin(b) * s));
            }
        }
    }
    if (vrHoverActive_) {
        constexpr int segments = 24;
        const auto helper = std::abs(vrHoverNormal_.y) < 0.9f ? juce::Vector3D<float>{ 0.0f, 1.0f, 0.0f } : juce::Vector3D<float>{ 1.0f, 0.0f, 0.0f };
        const auto ringU = (vrHoverNormal_ ^ helper).normalised();
        const auto ringV = (vrHoverNormal_ ^ ringU).normalised();
        for (int segment = 0; segment < segments; ++segment) {
            const float a = juce::MathConstants<float>::twoPi * static_cast<float>(segment) / segments;
            const float b = juce::MathConstants<float>::twoPi * static_cast<float>(segment + 1) / segments;
            addLine(vrHoverCenter_ + ringU * (std::cos(a) * vrHoverRadius_) + ringV * (std::sin(a) * vrHoverRadius_),
                    vrHoverCenter_ + ringU * (std::cos(b) * vrHoverRadius_) + ringV * (std::sin(b) * vrHoverRadius_));
        }
    }
    vrGizmoVertexCount_ = static_cast<GLsizei>(vertices.size());
    vrGizmoVertexBuffer_.Upload(GL_ARRAY_BUFFER, vertices.data(), vertices.size() * sizeof(GizmoVertex), GL_DYNAMIC_DRAW);
    vrGizmoVertexArray_.Bind();
    vrGizmoVertexBuffer_.Bind(GL_ARRAY_BUFFER);
    vrGizmoVertexArray_.SetAttribute(0, 3, sizeof(GizmoVertex), 0);
    gl::VertexArray::Unbind();
}

void ViewportComponent::uploadVREditorCart()
{
    struct CartVertex { float position[3]; };
    std::vector<CartVertex> vertices;
    const auto addLine = [&](const juce::Vector3D<float>& a, const juce::Vector3D<float>& b) {
        vertices.push_back({ { a.x, a.y, a.z } });
        vertices.push_back({ { b.x, b.y, b.z } });
    };
    // The cart is authored in world space beneath the tracked player root;
    // it travels with the flying rig and is not a static room prop.
    const float deckY = vrRigPosition_.y - 0.18f;
    const float left = vrRigPosition_.x - 1.25f, right = vrRigPosition_.x + 1.25f;
    const float front = vrRigPosition_.z - 1.10f, back = vrRigPosition_.z + 1.10f;
    const juce::Vector3D<float> fl{ left, deckY, front }, fr{ right, deckY, front };
    const juce::Vector3D<float> bl{ left, deckY, back }, br{ right, deckY, back };
    // Opaque top deck. The rails below are only the cart's outline.
    for (const auto& point : std::array<juce::Vector3D<float>, 6>{{ fl, br, fr, fl, bl, br }})
        vertices.push_back({ { point.x, point.y, point.z } });
    vrCartDeckVertexCount_ = static_cast<GLsizei>(vertices.size());
    addLine(fl, fr); addLine(fr, br); addLine(br, bl); addLine(bl, fl);
    // Low open rails establish a stable frame of reference without turning
    // the cart into a box around the user.
    const float railY = deckY + 0.26f;
    addLine(fl, { left, railY, front }); addLine(fr, { right, railY, front });
    addLine({ left, railY, front }, { right, railY, front });
    addLine(bl, { left, railY, back }); addLine(br, { right, railY, back });
    // Simple seat back: an explicit visual cue that the seated mode belongs
    // in a vehicle, not as an invisible flying camera.
    const float seatY = deckY + 0.72f;
    addLine({ -0.72f + vrRigPosition_.x, deckY, back - 0.22f }, { -0.72f + vrRigPosition_.x, seatY, back - 0.22f });
    addLine({ 0.72f + vrRigPosition_.x, deckY, back - 0.22f }, { 0.72f + vrRigPosition_.x, seatY, back - 0.22f });
    addLine({ -0.72f + vrRigPosition_.x, seatY, back - 0.22f }, { 0.72f + vrRigPosition_.x, seatY, back - 0.22f });
    vrCartVertexCount_ = static_cast<GLsizei>(vertices.size());
    vrCartVertexBuffer_.Upload(GL_ARRAY_BUFFER, vertices.data(), vertices.size() * sizeof(CartVertex), GL_DYNAMIC_DRAW);
    vrCartVertexArray_.Bind();
    vrCartVertexBuffer_.Bind(GL_ARRAY_BUFFER);
    vrCartVertexArray_.SetAttribute(0, 3, sizeof(CartVertex), 0);
    gl::VertexArray::Unbind();
}

void ViewportComponent::newOpenGLContextCreated() {
    gl::RegisterContext(&openGLContext_);
    juce::Logger::writeToLog("[render] GL context created: viewport " + juce::String::toHexString((juce::int64) this) + ", context " + juce::String::toHexString((juce::int64) &openGLContext_) + (glReady_.load() ? ", REUSED viewport" : "") + (gridRenderer_.IsBuilt() ? ", GRID ALREADY BUILT" : "") + ".");
    diagnostics::RenderDiagnostics::Instance().OnContextCreated();
    std::cout << "[render] newOpenGLContextCreated: GL_VERSION="
              << reinterpret_cast<const char*>(glGetString(GL_VERSION)) << std::endl;

    juce::Logger::writeToLog("[render] GL " + juce::String(reinterpret_cast<const char*>(glGetString(GL_VERSION))) + ", renderer '"
        + juce::String(reinterpret_cast<const char*>(glGetString(GL_RENDERER))) + "', vendor '"
        + juce::String(reinterpret_cast<const char*>(glGetString(GL_VENDOR))) + "'.");
    // Driver diagnostics (KHR_debug) go to the log: a bad GL call or shader shows up here before a driver crash. Errors
    // and high-severity messages only, and at most 200 lines per session.
    if (glDebugMessageCallback != nullptr) {
        glEnable(GL_DEBUG_OUTPUT);
        glDebugMessageCallback([](GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length, const GLchar* message, const void*) {
            static std::atomic<int> reported{0};
            if (!(type == GL_DEBUG_TYPE_ERROR || severity == GL_DEBUG_SEVERITY_HIGH) || reported.fetch_add(1) >= 200) return;
            juce::String frames;
            if (type == GL_DEBUG_TYPE_ERROR && reported.load() <= 40) {
                frames = " | " + juce::SystemStats::getStackBacktrace().replaceCharacters("\r\n", "  ");
            }
            juce::Logger::writeToLog("[gl] " + juce::String(type == GL_DEBUG_TYPE_ERROR ? "error" : "high severity") + " id=" + juce::String((int) id)
                + " source=0x" + juce::String::toHexString((int) source) + " ctx=" + juce::String::toHexString((juce::int64) juce::OpenGLContext::getCurrentContext()) + " after=" + diagnostics::RenderDiagnostics::LastSection() + ": " + juce::String(message, (size_t) length) + frames);
        }, nullptr);
    } else {
        juce::Logger::writeToLog("[render] The driver exposes no KHR_debug callback; GL errors are not logged.");
    }

    // Continuous repainting is needed for camera and VR motion, but it must
    // pace against presentation. Without a swap interval the desktop editor
    // spins this render thread as fast as the driver permits, consuming a
    // core while idle and starving the message thread that owns the tools.
    if (!openGLContext_.setSwapInterval(1))
        std::cout << "[render] warning: driver rejected the requested swap interval; desktop frame pacing is unavailable."
                  << std::endl;

    // OpenXR is created only after JUCE has made this OpenGL context current
    // and only when the author explicitly enters VR editor mode. A connected
    // headset must not turn normal desktop rendering into a blocking stereo
    // presentation loop.

#if CE_STANDALONE_RUNTIME
    const auto shaderDirectory=juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("shaders");
#else
    const auto shaderDirectory=juce::File(CE_SHADER_SOURCE_DIR);
#endif
    shaderComposer_=std::make_unique<ShaderComposer>(shaderDirectory);
    // Linked programs persist between sessions beside the executable (like logs/ and world-cache/), keyed by sources and driver.
    // DJEHUTI_SHADER_CACHE=0 turns it off.
    {
        const auto* setting = std::getenv("DJEHUTI_SHADER_CACHE");
        if (setting == nullptr || std::strcmp(setting, "0") != 0)
            shaderComposer_->SetBinaryCacheDirectory(juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory().getChildFile("shader-cache"));
    }

    // Proves the composer handles more than one program/variant: the
    // unlit debug program is compiled and cached here even though the
    // demo scene below only draws through PBR materials.
    shaderComposer_->GetProgram(openGLContext_, "programs/unlit.vert", "programs/unlit.frag");

    #if !CE_STANDALONE_RUNTIME
    juce::String assetPackError;
    if (! assets::EngineAssetPack::ensureInstalled(assetPackError) ||
        ! assetCatalog_.LoadAssetPack(assets::EngineAssetPack::packId, assets::EngineAssetPack::version, assetPackError)) {
        std::cout << "[render] could not load the Djehuti Engine Pack: " << assetPackError << std::endl;
        return;
    }

    #endif
    gridRenderer_.Build(10.0f, 1.0f);
    gridProgram_ = shaderComposer_->GetProgram(openGLContext_, "programs/grid.vert", "programs/grid.frag");
    terrainDebugProgram_ = shaderComposer_->GetProgram(openGLContext_, "programs/terrain_debug.vert", "programs/terrain_debug.frag");
    skyProgram_ = shaderComposer_->GetProgram(openGLContext_, "programs/sky.vert", "programs/sky.frag");
    if (skyVertexArray_ == 0) glGenVertexArrays(1, &skyVertexArray_);

    LogGLErrors("catalog load + grid");

    lastFrameTimeSeconds_ = juce::Time::getMillisecondCounterHiRes() / 1000.0;
    glReady_.store(true, std::memory_order_release);
    juce::Component::SafePointer<ViewportComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis] {
        if (safeThis != nullptr)
            safeThis->resolvePendingProjectAssetsOnMessageThread();
    });
    std::cout << "[render] newOpenGLContextCreated: done" << std::endl;
}

// Each water body's surface: a fine grid, level, scaled to the body's extent, drawn blended with waves (pbr_lit.vert uWave).
void ViewportComponent::SnapshotWater(render::FrameSnapshot& snapshot)
{
    static const scene::Geometry grid = [] {
        auto data = std::make_shared<scene::GeometryData>();
        constexpr int cells = 96;
        for (int z = 0; z <= cells; ++z)
            for (int x = 0; x <= cells; ++x) {
                Vertex v{};
                v.position[0] = static_cast<float>(x) / cells - 0.5f;
                v.position[2] = static_cast<float>(z) / cells - 0.5f;
                v.normal[1] = 1.0f;
                v.uv[0] = static_cast<float>(x) / cells;
                v.uv[1] = static_cast<float>(z) / cells;
                data->vertices.push_back(v);
            }
        for (int z = 0; z < cells; ++z)
            for (int x = 0; x < cells; ++x) {
                const auto i = static_cast<std::uint32_t>(z * (cells + 1) + x);
                data->indices.insert(data->indices.end(), { i, i + cells + 1, i + 1, i + 1, i + cells + 1, i + cells + 2 });
            }
        data->minimum = { -0.5f, 0.0f, -0.5f };
        data->maximum = { 0.5f, 0.0f, 0.5f };
        return scene::Geometry(std::move(data));
    }();
    water::WaterSampler sampler;
    sampler.SetBodies(water::CollectWaterBodies(world_.Registry()));
    for (const auto& body : sampler.Bodies()) {
        if (!body.ocean && !(body.level > body.bottom)) continue;   // an empty lake
        render::RenderableEntity surface;
        const float values[16] = { body.halfX * 2.0f, 0, 0, 0, 0, 1, 0, 0, 0, 0, body.halfZ * 2.0f, 0, body.centreX, body.level, body.centreZ, 1 };
        surface.worldTransform = juce::Matrix3D<float>(values);
        surface.generated = grid;
        auto material = std::make_shared<Material>();
        material->albedo = { body.colour[0], body.colour[1], body.colour[2] };
        material->metallic = 0.0f;
        material->roughness = 0.06f;
        material->blendMode = BlendMode::translucent;
        material->opacity = juce::jlimit(0.05f, 1.0f, body.opacity);
        surface.material = std::move(material);
        surface.wave = { std::max(0.0f, body.waveHeight), std::max(0.5f, body.waveLength), body.waveSpeed };
        surface.twoSided = true;
        snapshot.renderables.push_back(std::move(surface));
    }
    snapshot.water = sampler.Bodies();
}

// Each vegetation entity with its template models: the template entity and every mesh below it, placed relative to the
// template, with the height the wind sways over.
void ViewportComponent::SetVegetationStates(std::map<juce::String, std::shared_ptr<const render::VegetationStates>> states)
{
    const std::lock_guard<std::mutex> lock(vegetationStatesMutex_);
    vegetationStates_ = std::move(states);
    frameSnapshotDirty_ = true;
}

void ViewportComponent::SnapshotVegetation(render::FrameSnapshot& snapshot)
{
    auto& registry = world_.Registry();
    const auto toMatrix = [](const juce::Matrix3D<float>& m) { render::Matrix r{}; std::copy(m.mat, m.mat + 16, r.begin()); return r; };
    const auto findTemplate = [&registry](const juce::String& reference) -> entt::entity {
        if (reference.isEmpty()) return entt::null;
        for (const auto [entity, instance] : registry.view<const scene::InstanceId>().each())
            if (instance.value == reference) return entity;
        for (const auto [entity, name] : registry.view<const scene::Name>().each())
            if (name.value == reference) return entity;
        return entt::null;
    };
    const auto model = [&](entt::entity root, render::VegetationModel& out) {
        const auto rootInverse = render::AffineInverse(toMatrix(scene::WorldModelMatrix(registry, root)));
        float low = 1e30f, high = -1e30f;
        for (const auto [entity, renderer] : registry.view<const scene::MeshRenderer>().each()) {
            if (!renderer.mesh || !renderer.material) continue;
            bool below = entity == root;
            auto walk = entity;
            for (int depth = 0; !below && depth < 16; ++depth) {
                const auto* parent = registry.try_get<const scene::Parent>(walk);
                if (parent == nullptr || parent->value == entt::null) break;
                walk = parent->value;
                below = walk == root;
            }
            if (!below) continue;
            auto world = scene::WorldModelMatrix(registry, entity);
            if (const auto* imported = registry.try_get<const scene::ImportedModelSpace>(entity)) world = world * imported->basis;
            render::VegetationPart part{ renderer.mesh, renderer.material, render::Multiply(rootInverse, toMatrix(world)) };
            const auto& b = renderer.mesh->bounds();
            for (int corner = 0; corner < 8; ++corner) {
                const float x = corner & 1 ? b.maximum.x : b.minimum.x, y = corner & 2 ? b.maximum.y : b.minimum.y,
                            z = corner & 4 ? b.maximum.z : b.minimum.z;
                const float ly = part.local[1] * x + part.local[5] * y + part.local[9] * z + part.local[13];
                low = std::min(low, ly);
                high = std::max(high, ly);
            }
            out.parts.push_back(std::move(part));
        }
        if (!out.parts.empty()) { out.baseY = low; out.height = std::max(0.01f, high - low); }
    };
    for (const auto [entity, source] : registry.view<const scene::Vegetation>().each()) {
        if (const auto* flags = registry.try_get<const scene::SceneFlags>(entity); flags && !flags->visible) continue;
        render::VegetationSnapshot item;
        if (const auto* instance = registry.try_get<const scene::InstanceId>(entity); instance && instance->value.isNotEmpty()) {
            item.id = static_cast<std::uint64_t>(instance->value.hashCode64());
            item.entity = instance->value.toStdString();
            const std::lock_guard<std::mutex> lock(vegetationStatesMutex_);
            if (const auto found = vegetationStates_.find(instance->value); found != vegetationStates_.end()) item.states = found->second;
        } else
            item.id = static_cast<std::uint64_t>(entity);
        item.world = toMatrix(scene::WorldModelMatrix(registry, entity));
        item.settings = { source.size.x, source.size.z, source.count, source.seed, source.minScale, source.maxScale, source.randomYaw,
                          source.lodDistance, source.maxDistance, source.windStrength, source.windSpeed, source.windDirection };
        item.castShadows = source.castShadows;
        const auto nearRoot = findTemplate(source.model);
        if (nearRoot == entt::null) item.problem = "no template entity \"" + source.model.toStdString() + "\"";
        else model(nearRoot, item.near);
        if (item.problem.empty() && item.near.parts.empty()) item.problem = "template \"" + source.model.toStdString() + "\" has no mesh";
        if (const auto farRoot = findTemplate(source.farModel); farRoot != entt::null) model(farRoot, item.far);
        snapshot.vegetation.push_back(std::move(item));
    }
}

void ViewportComponent::PublishFrameSnapshot() {
    // Nothing in the stopped editor animates or changes its render state on
    // a timer. Rebuilding the complete snapshot here anyway held the World
    // registry lock for every mesh/skeleton thirty times a second and made
    // ordinary selection and dragging feel sticky.
    if (!isPlaying_ && !frameSnapshotDirty_)
        return;

    diagnostics::RenderDiagnostics::ScopedBlock diagBlock("PublishFrameSnapshot (message thread; copies every RenderableEntity)", 2.0);
    const double nowSeconds = juce::Time::getMillisecondCounterHiRes() / 1000.0;
    const float deltaSeconds = lastSnapshotTimeSeconds_ > 0.0
        ? static_cast<float>(nowSeconds - lastSnapshotTimeSeconds_) : 0.0f;
    lastSnapshotTimeSeconds_ = nowSeconds;

    auto snapshot = std::make_shared<render::FrameSnapshot>();
    // Sized from the last frame: growing this list moves every entry, and an entry's maps allocate when moved.
    {
        const std::lock_guard<std::mutex> previousLock(snapshotMutex_);
        if (currentSnapshot_) snapshot->renderables.reserve(currentSnapshot_->renderables.size() + 32);
    }
    {
        std::lock_guard lock(terrainDebugMutex_);
        snapshot->terrainDebug = terrainDebug_;
    }
    const bool terrainCollisionOverlay = snapshot->terrainDebug && snapshot->terrainDebug->collisionOverlay;

    // Everything below touches the World's registry â€” entities, their
    // Transforms, and the Mesh/Material each MeshRenderer points at â€” so
    // it all runs under one RegistryMutex lock for the rest of this
    // function, same as renderOpenGL()'s draw pass used to do directly.
    // entt::registry isn't internally thread-safe: authoring panels on the
    // message thread genuinely touch the same registry concurrently with
    // this call (also message-thread, from MainComponent::timerCallback(),
    // but a different call site/time than an inspector edit).
    // EditorInteraction acquires its state mutex before the World registry
    // mutex while a gizmo drag is active. Capture selection first so this
    // message-thread snapshot never reverses that order and deadlocks the
    // render thread when a transform edit is released.
    const auto selectedEntity = interactions_.selected();
    const std::lock_guard<std::mutex> registryLock(world_.RegistryMutex());
    snapshot->gameplayReferenceGrid = scene::GameplayReferenceGrid(world_.Registry()).value_or(false);

    // Object definitions persist an asset identifier rather than a GPU
    // pointer. Resolve mesh only once the viewport owns a live GL context
    // (Mesh::Upload already happened; re-fetching it every tick would be
    // pure waste). Material is re-synced from the catalog every tick,
    // unconditionally -- cheap (a mutex + hash lookup + a couple of
    // shared_ptr copies) and it's what makes AssetCatalog::AssignMaterial
    // (the Materials panel's "Assign to mesh" action) actually live: an
    // already-placed entity picks up a reassigned material slot on the
    // very next tick, no scene reload needed, because it's reading the
    // catalog's current slot value instead of a value cached once at
    // first resolve and never touched again. Moved here from
    // renderOpenGL() (Phase 2): a pure catalog lookup + registry write, no
    // GL call, so it belongs on the update tick like every other registry
    // mutation, not the render thread.
    auto unresolvedAssets = world_.Registry().view<const scene::MeshAssetReference>();
    for (const auto entity : unresolvedAssets) {
        const auto* existingConst = world_.Registry().try_get<const scene::MeshRenderer>(entity);
        const bool meshAlreadyResolved = existingConst != nullptr && existingConst->mesh != nullptr;

        const auto& reference = unresolvedAssets.get<const scene::MeshAssetReference>(entity);
        // Try the exact pack-qualified identity first. A reference saved
        // against an older pack version (packId set, but that exact
        // version's manifest is no longer materialized on this machine --
        // EngineAssetPack::version bumps over time) would otherwise never
        // resolve even though the currently-installed pack registers the
        // same asset under its plain engine name as an alias (see
        // AssetCatalog::LoadAssetPack's AddAlias call). Fall back to that
        // plain name so a stale pack-version reference still renders.
        // A multi-part reference (reference.nodeIndex >= 0) was registered
        // under AssetCatalog::NodeAssetKey, not the bare assetId -- see
        // ResolveProjectAssets and docs/OBJECT_MODEL.md's "Multi-part
        // import decomposes into components".
        const auto sourceAssetKey = reference.packId.isNotEmpty()
            ? scene::AssetCatalog::PackAssetKey(reference.packId, reference.packVersion, reference.assetId)
            : reference.assetId;
        const auto resolvedAssetKey = reference.nodeIndex >= 0
            ? scene::AssetCatalog::NodeAssetKey(sourceAssetKey,
                                                reference.packId.isNotEmpty() ? juce::String{} : reference.versionId,
                                                reference.nodeIndex)
            : sourceAssetKey;
        const auto plainAssetKey = reference.nodeIndex >= 0
            ? scene::AssetCatalog::NodeAssetKey(reference.assetId, reference.versionId, reference.nodeIndex)
            : reference.assetId;
        auto asset = assetCatalog_.Find(resolvedAssetKey);
        if (asset.mesh == nullptr && reference.packId.isNotEmpty()) {
            asset = assetCatalog_.Find(plainAssetKey);
        }
        // A reference the last resolve never saw (an object spawned during play): load it once, after this snapshot.
        if (asset.mesh == nullptr && (reference.packId.isNotEmpty() || reference.versionId.isNotEmpty())
            && meshAssetsTried_.insert(resolvedAssetKey).second && !meshResolveQueued_
            && (packageResources_ || (lastProjectSession_ && lastSuiteSettings_))) {
            meshResolveQueued_ = true;
            juce::MessageManager::callAsync([safe = juce::Component::SafePointer<ViewportComponent>(this)] {
                if (safe == nullptr) return;
                safe->meshResolveQueued_ = false;
                if (safe->packageResources_) safe->ResolveProjectAssetsAsync({}, {});
                else if (safe->lastProjectSession_ && safe->lastSuiteSettings_) safe->ResolveProjectAssetsAsync(*safe->lastProjectSession_, *safe->lastSuiteSettings_);
            });
        }
        if (asset.mesh != nullptr && asset.material != nullptr) {
            // A part that names a material draws with it once that material is installed, else with its asset's own.
            // A surface named in surfaceMaterials draws with that material; a multi-surface part draws every surface.
            const auto materialFor = [&](const juce::String& surfaceId, const std::shared_ptr<Material>& own) {
                const auto name = scene::MaterialForSurface(reference.surfaceMaterials, reference.materialName, surfaceId);
                if (name.isNotEmpty())
                    if (auto named = assetCatalog_.FindMaterial(name)) return named;
                return own;
            };
            auto material = materialFor(asset.surfaces.empty() ? juce::String() : asset.surfaces.front().id, asset.material);
            std::vector<scene::MeshRenderer::Section> sections;
            const auto addSurface = [&](std::size_t s) {
                if (auto surfaceMesh = asset.surfaces[s].GetMesh(); surfaceMesh != nullptr && asset.surfaces[s].material != nullptr)
                    sections.push_back({ std::move(surfaceMesh), materialFor(asset.surfaces[s].id, asset.surfaces[s].material) });
            };
            if (!asset.merged.empty()) {
                // Surfaces drawn alike are drawn as one mesh; a surface this part gives its own material is drawn alone.
                for (const auto& group : asset.merged) {
                    const bool overridden = std::any_of(group.surfaceIndices.begin(), group.surfaceIndices.end(), [&](std::size_t s) {
                        return scene::MaterialForSurface(reference.surfaceMaterials, reference.materialName, asset.surfaces[s].id).isNotEmpty();
                    });
                    if (overridden) for (const auto s : group.surfaceIndices) addSurface(s);
                    else sections.push_back({ group.mesh, group.material });
                }
            } else {
                for (std::size_t s = 1; s < asset.surfaces.size(); ++s) addSurface(s);
            }
            if (auto* existing = world_.Registry().try_get<scene::MeshRenderer>(entity)) {
                if (!meshAlreadyResolved) existing->mesh = asset.mesh;
                existing->material = material;
                existing->sections = std::move(sections);
            } else {
                world_.Registry().emplace<scene::MeshRenderer>(entity, scene::MeshRenderer{ asset.mesh, material, std::move(sections) });
            }
            // A skinned model loaded with a scene (or into a game client) gets its own joint hierarchy and clips here, as
            // placing it in the editor does (Scene/AssetPlacement.cpp); without them it would never animate.
            if (asset.skeleton != nullptr && !world_.Registry().all_of<scene::Skeleton>(entity))
                world_.Registry().emplace<scene::Skeleton>(entity, *asset.skeleton);
            if (asset.animationClips != nullptr && !asset.animationClips->empty() && !world_.Registry().all_of<scene::Animator>(entity))
                world_.Registry().emplace<scene::Animator>(entity, scene::Animator{ asset.animationClips, 0, 0.0f, false, true });

            if (reference.nodeIndex >= 0) {
                auto hierarchy = assetCatalog_.FindModelHierarchy(sourceAssetKey);
                if (!hierarchy.has_value() && reference.packId.isNotEmpty()) {
                    hierarchy = assetCatalog_.FindModelHierarchy(reference.assetId);
                }
                // A character's body part owns its model space: RefreshCharacterBodies folds the body's height and width
                // scale into it (docs/PLAYER_BODY.md), and resetting it here every tick would undo that.
                if (hierarchy.has_value() && !world_.Registry().all_of<scene::CharacterBodyPart>(entity)) {
                    world_.Registry().emplace_or_replace<scene::ImportedModelSpace>(
                        entity, scene::ImportedModelSpace{ hierarchy->modelSpaceBasis });
                }
            }
        }
    }

    const auto generated = world_.Registry().view<const scene::Transform, const scene::GeneratedSurface>();
    for (const auto entity : generated) {
        const auto* flags = world_.Registry().try_get<const scene::SceneFlags>(entity);
        if (flags && (!flags->visible || (flags->editorOnly && isPlaying_))) continue;
        const auto& surface = generated.get<const scene::GeneratedSurface>(entity);
        if (!surface.data) continue;
        render::RenderableEntity renderable;
        renderable.worldTransform = scene::WorldModelMatrix(world_.Registry(), entity);
        renderable.generated = surface.data;
        renderable.material = assetCatalog_.FindMaterial(juce::String(surface.data->material));
        if (!renderable.material) renderable.material = generatedMaterial_;
        if (const auto* tint = world_.Registry().try_get<const engine::Tint>(entity)) {
            renderable.tint = scene::ToJuceVector3D(tint->color);
            renderable.opacity = juce::jlimit(0.0f, 1.0f, tint->opacity);
        }
        if (const auto* chunk = world_.Registry().try_get<const scene::TerrainChunk>(entity)) {
            renderable.terrainLevel = chunk->level;
            renderable.terrainId = static_cast<std::uint32_t>(chunk->x * 73856093) ^ static_cast<std::uint32_t>(chunk->y * 19349663) ^ static_cast<std::uint32_t>(chunk->z * 83492791);
            // The geometry physics was given, drawn over the surface when the collision view is on.
            if (const auto* collider = world_.Registry().try_get<const scene::GeneratedCollider>(entity); collider && collider->data && terrainCollisionOverlay) {
                render::RenderableEntity overlay;
                overlay.worldTransform = renderable.worldTransform;
                overlay.generated = collider->data;
                overlay.material = generatedMaterial_;
                overlay.terrainLevel = chunk->level;
                overlay.terrainId = renderable.terrainId;
                overlay.overlay = true;
                snapshot->renderables.push_back(std::move(overlay));
            }
        }
        snapshot->renderables.push_back(std::move(renderable));
    }

    const auto self = selfEntity_.load();
    const auto underSelf = [&](entt::entity entity) {
        if (self < 0) return false;
        for (int depth = 0; depth < 32 && entity != entt::null && world_.Registry().valid(entity); ++depth) {
            if (static_cast<std::int64_t>(entt::to_integral(entity)) == self) return true;
            const auto* parent = world_.Registry().try_get<const scene::Parent>(entity);
            entity = parent != nullptr ? parent->value : entt::null;
        }
        return false;
    };
    // Which entity each renderable below draws, for placing equipment once every body is posed (docs/EQUIPMENT.md).
    std::vector<std::pair<std::size_t, entt::entity>> drawnEntities;
    auto drawView = world_.Registry().view<const scene::Transform, const scene::MeshRenderer>();
    for (auto entity : drawView) {
        if (world_.Registry().all_of<scene::GeneratedSurface>(entity)) continue;
        if (underSelf(entity)) continue;
        const auto& renderer = drawView.get<const scene::MeshRenderer>(entity);
        if (!renderer.mesh || !renderer.material) {
            continue;
        }
        if (const auto* sceneFlags = world_.Registry().try_get<const scene::SceneFlags>(entity)) {
            if (!sceneFlags->visible || (sceneFlags->editorOnly && isPlaying_)) {
                continue;
            }
        }

        render::RenderableEntity renderable;
        // Transform is local to the entity's parent. Folders are
        // transparent and parent objects establish the coordinate space
        // for descendants.
        renderable.worldTransform = scene::WorldModelMatrix(world_.Registry(), entity);
        if (const auto* imported = world_.Registry().try_get<const scene::ImportedModelSpace>(entity)) {
            renderable.worldTransform = renderable.worldTransform * imported->basis;
        }
        renderable.mesh = renderer.mesh;
        renderable.material = renderer.material;
        if (const auto* morph = world_.Registry().try_get<const character::HumanMorph>(entity))
            renderable.humanMorph = *morph;

        // Runtime tint overrides leave the shared material unchanged;
        // selection highlight wins over a Pod-driven tint, same precedence
        // renderOpenGL()'s draw loop used before this moved here.
        if (const auto* runtimeTint = world_.Registry().try_get<const engine::Tint>(entity)) {
            renderable.tint = scene::ToJuceVector3D(runtimeTint->color);
            renderable.opacity = juce::jlimit(0.0f, 1.0f, runtimeTint->opacity);
        }
        if (entity == selectedEntity) {
            renderable.tint = { 1.0f, 0.62f, 0.12f };
        }

        // Compiled material graph parameter overrides (Scalar/Vector
        // Parameter nodes) -- an entity's own MaterialParameterOverrides
        // wins over the Material's shared current value, same shared-vs-
        // per-instance split as tint above.
        if (const auto* parameterOverrides = world_.Registry().try_get<const engine::MaterialParameterOverrides>(entity)) {
            for (const auto& [name, value] : parameterOverrides->scalars) {
                renderable.parameterScalarOverrides.emplace(name, value);
            }
            for (const auto& [name, value] : parameterOverrides->colors) {
                renderable.parameterColorOverrides.emplace(name, scene::ToJuceVector3D(value));
            }
        }

        // AI5/AI7: advance this entity's Animator by this tick's real
        // elapsed time and bake the resulting bone matrix palette into the
        // snapshot -- moved here from renderOpenGL() (Phase 2), so
        // playback speed is tied to the fixed update-tick cadence
        // (matching physics' own fixed-tick-not-render-tick cadence), not
        // however often the display happens to repaint.
        if (const auto* skeleton = world_.Registry().try_get<const scene::Skeleton>(entity)) {
            if (!skeleton->joints.empty()) {
                // The base clip and its crossfade, then the entity's AnimationRig, if any: layers, events, IK, hit boxes
                // (Animation/AnimationRig.h, docs/ANIMATION_RIG.md).
                auto* animator = world_.Registry().try_get<scene::Animator>(entity);
                auto* rig = world_.Registry().try_get<scene::AnimationRig>(entity);
                const auto localTransforms = animation::EvaluateEntityAnimation(
                    world_.Registry(), entity, *skeleton, animator, rig, deltaSeconds, renderable.worldTransform,
                    scene::WorldModelMatrix(world_.Registry(), entity));
                renderable.boneMatrices = scene::ComputeSkinningMatrices(*skeleton, localTransforms);
                auto model = character::JointModelFromLocal(*skeleton, localTransforms);
                for (auto& joint : model) joint = renderable.worldTransform * joint;
                world_.Registry().emplace_or_replace<character::EvaluatedJoints>(entity, character::EvaluatedJoints{ std::move(model) });
            }
        }

        // The part's further surfaces: same transform, pose and overrides, their own mesh and material.
        for (const auto& section : renderer.sections) {
            if (!section.mesh || !section.material) continue;
            auto extra = renderable;
            extra.mesh = section.mesh;
            extra.material = section.material;
            drawnEntities.emplace_back(snapshot->renderables.size(), entity);
            snapshot->renderables.push_back(std::move(extra));
        }
        drawnEntities.emplace_back(snapshot->renderables.size(), entity);
        snapshot->renderables.push_back(std::move(renderable));
    }

    // Equipment follows the posed bodies: each equipment entity, and its parts, move from where the server estimated
    // the socket to where the posed joint puts it.
    {
        character::SocketTable sockets;
        {
            const std::lock_guard<std::mutex> socketLock(equipmentSocketsMutex_);
            sockets = equipmentSockets_;
        }
        std::vector<entt::entity> hidden;
        const auto placements = character::EquipmentPlacements(world_.Registry(), sockets, hidden);
        if (!placements.empty() || !hidden.empty()) {
            std::map<entt::entity, juce::Matrix3D<float>> corrections;
            for (const auto& [entity, desired] : placements)
                corrections[entity] = desired * character::Inverse(scene::WorldModelMatrix(world_.Registry(), entity));
            std::vector<std::size_t> drop;
            for (const auto& [index, drawn] : drawnEntities) {
                auto current = drawn;
                for (int depth = 0; depth < 16 && current != entt::null && world_.Registry().valid(current); ++depth) {
                    if (const auto found = corrections.find(current); found != corrections.end()) {
                        snapshot->renderables[index].worldTransform = found->second * snapshot->renderables[index].worldTransform;
                        break;
                    }
                    if (std::find(hidden.begin(), hidden.end(), current) != hidden.end()) { drop.push_back(index); break; }
                    const auto* parent = world_.Registry().try_get<const scene::Parent>(current);
                    current = parent != nullptr ? parent->value : entt::null;
                }
            }
            for (auto it = drop.rbegin(); it != drop.rend(); ++it)
                snapshot->renderables.erase(snapshot->renderables.begin() + static_cast<std::ptrdiff_t>(*it));
        }
    }

    // Scene light entities, placed by their world transforms; a spot shines along the entity's -Z.
    auto lightView = world_.Registry().view<const scene::Transform, const scene::LightSource>();
    for (auto entity : lightView) {
        const auto& source = lightView.get<const scene::LightSource>(entity);
        if (!source.enabled || source.intensity <= 0.0f) continue;
        // Hidden lights are off. Editor-only does not switch a light off: like a spawner, a light built-in's marker is the
        // editor-only part, and the light itself works in play.
        if (const auto* sceneFlags = world_.Registry().try_get<const scene::SceneFlags>(entity))
            if (!sceneFlags->visible) continue;
        const auto world = scene::WorldModelMatrix(world_.Registry(), entity);
        LocalLight light;
        light.position = { world.mat[12], world.mat[13], world.mat[14] };
        light.direction = juce::Vector3D<float>{ -world.mat[8], -world.mat[9], -world.mat[10] }.normalised();
        light.color = scene::ToJuceVector3D(source.color);
        light.intensity = source.intensity;
        light.range = std::max(0.0f, source.range);
        if (source.kind == scene::LightSource::Kind::spot) {
            const float outer = juce::jlimit(1.0f, 89.0f, source.outerConeDegrees);
            const float inner = juce::jlimit(0.0f, outer, source.innerConeDegrees);
            light.cosOuter = std::cos(juce::degreesToRadians(outer));
            light.cosInner = std::cos(juce::degreesToRadians(inner));
        }
        light.castsShadows = source.castsShadows;
        snapshot->lights.push_back(light);
    }

    // Particle emitters, with this tick's requests taken off the component. Hidden emitters stop (their particles go);
    // editor-only does not stop one, as for lights.
    auto emitterView = world_.Registry().view<const scene::Transform, scene::ParticleEmitter>();
    for (auto entity : emitterView) {
        if (const auto* sceneFlags = world_.Registry().try_get<const scene::SceneFlags>(entity))
            if (!sceneFlags->visible) continue;
        auto& source = emitterView.get<scene::ParticleEmitter>(entity);
        render::ParticleEmitterSnapshot emitter;
        // Keyed by the entity's instance id where it has one: a game client restores the whole scene at every replication
        // keyframe, which makes new entities, and its particles must carry on through that.
        if (const auto* instance = world_.Registry().try_get<const scene::InstanceId>(entity); instance && instance->value.isNotEmpty())
            emitter.id = static_cast<std::uint32_t>(instance->value.hashCode64() ^ (instance->value.hashCode64() >> 32));
        else
            emitter.id = static_cast<std::uint32_t>(entity);
        emitter.worldTransform = scene::WorldModelMatrix(world_.Registry(), entity);
        emitter.burst = std::exchange(source.pendingBurst, 0);
        emitter.restartSerial = source.restartSerial;
        emitter.spawns = std::exchange(source.pendingSpawns, {});
        emitter.settings = source;
        emitter.settings.pendingBurst = 0;
        emitter.settings.pendingSpawns.clear();
        bool missing = false;
        if (const auto runtimeName = material::RuntimeTextureName(source.texture.toStdString()); !runtimeName.empty()) {
            emitter.texture = assetCatalog_.RuntimeTexture(runtimeName).get();
        } else if (source.texture.isNotEmpty()) {
            const std::lock_guard<std::mutex> particleLock(particleAssetMutex_);
            if (const auto found = particleTextures_.find(source.texture); found != particleTextures_.end()) emitter.texture = found->second.get();
            else missing = missing || !particleAssetsTried_.contains("texture:" + source.texture);
        }
        if (source.renderMode == scene::ParticleEmitter::RenderMode::mesh && source.mesh.isNotEmpty()) {
            // Named by asset id or version id ("<id>@<n>"); the catalog holds it by asset id.
            const auto asset = assetCatalog_.Find(source.mesh.contains("@") ? source.mesh.upToLastOccurrenceOf("@", false, false) : source.mesh);
            emitter.mesh = asset.mesh;
            emitter.material = asset.material;
            if (!asset.mesh) {
                const std::lock_guard<std::mutex> particleLock(particleAssetMutex_);
                missing = missing || !particleAssetsTried_.contains("mesh:" + source.mesh);
            }
        }
        // An emitter edited to name an asset not loaded yet: resolve once, after this snapshot (the registry is locked here).
        if (missing && !particleResolveQueued_ && (packageResources_ || (lastProjectSession_ && lastSuiteSettings_))) {
            particleResolveQueued_ = true;
            juce::MessageManager::callAsync([safe = juce::Component::SafePointer<ViewportComponent>(this)] {
                if (safe == nullptr) return;
                safe->particleResolveQueued_ = false;
                if (safe->packageResources_) safe->ResolveProjectAssetsAsync({}, {});
                else if (safe->lastProjectSession_ && safe->lastSuiteSettings_) safe->ResolveProjectAssetsAsync(*safe->lastProjectSession_, *safe->lastSuiteSettings_);
            });
        }
        snapshot->emitters.push_back(std::move(emitter));
    }
    SnapshotVegetation(*snapshot);
    SnapshotWater(*snapshot);
    snapshot->volumes = environment::CollectVolumes(world_.Registry());
    // A decal's texture by asset reference; an unknown one queues the asset resolution (and draws untextured until then).
    const auto decalTexture = [this](const juce::String& reference) -> const gl::Texture2D* {
        if (reference.isEmpty()) return nullptr;
        if (const auto runtimeName = material::RuntimeTextureName(reference.toStdString()); !runtimeName.empty())
            return assetCatalog_.RuntimeTexture(runtimeName).get();
        const std::lock_guard<std::mutex> particleLock(particleAssetMutex_);
        if (const auto found = particleTextures_.find(reference); found != particleTextures_.end()) return found->second.get();
        if (!particleAssetsTried_.contains("texture:" + reference) && !particleResolveQueued_
            && (packageResources_ || (lastProjectSession_ && lastSuiteSettings_))) {
            particleResolveQueued_ = true;
            juce::MessageManager::callAsync([safe = juce::Component::SafePointer<ViewportComponent>(this)] {
                if (safe == nullptr) return;
                safe->particleResolveQueued_ = false;
                if (safe->packageResources_) safe->ResolveProjectAssetsAsync({}, {});
                else if (safe->lastProjectSession_ && safe->lastSuiteSettings_) safe->ResolveProjectAssetsAsync(*safe->lastProjectSession_, *safe->lastSuiteSettings_);
            });
        }
        return nullptr;
    };
    // Decals: the box is the entity's world transform with the decal's size on its axes.
    for (auto [entity, transform, source] : world_.Registry().view<const scene::Transform, const scene::Decal>().each()) {
        (void)transform;
        if (const auto* sceneFlags = world_.Registry().try_get<const scene::SceneFlags>(entity))
            if (!sceneFlags->visible) continue;
        render::DecalSnapshot decal;
        decal.settings = source;
        decal.worldTransform = scene::WorldModelMatrix(world_.Registry(), entity);
        const float size[3] = { std::max(0.001f, source.size.x), std::max(0.001f, source.size.y), std::max(0.001f, source.size.z) };
        for (int column = 0; column < 3; ++column)
            for (int row = 0; row < 3; ++row) decal.worldTransform.mat[column * 4 + row] *= size[column];
        decal.texture = decalTexture(source.texture);
        snapshot->decals.push_back(std::move(decal));
    }
    // Impact marks: alive ones join the decals, fading over their last second.
    {
        const std::lock_guard<std::mutex> markLock(impactMarkMutex_);
        const double now = juce::Time::getMillisecondCounterHiRes() / 1000.0;
        impactMarks_.erase(std::remove_if(impactMarks_.begin(), impactMarks_.end(),
                                          [now](const ImpactMark& m) { return m.lifetime > 0.0f && now - m.born >= m.lifetime; }),
                           impactMarks_.end());
        for (const auto& mark : impactMarks_) {
            render::DecalSnapshot decal;
            decal.settings = mark.settings;
            if (mark.lifetime > 0.0f)
                decal.settings.opacity *= static_cast<float>(std::clamp(mark.lifetime - (now - mark.born), 0.0, 1.0));
            decal.worldTransform = mark.world;
            decal.texture = decalTexture(mark.settings.texture);
            snapshot->decals.push_back(std::move(decal));
        }
    }
    // The collision geometry particles bounce off, only while an emitter collides: the same colliders physics uses.
    if (std::any_of(snapshot->emitters.begin(), snapshot->emitters.end(), [](const auto& e) { return e.settings.collide && e.settings.worldSpace; })) {
        for (auto [entity, collider] : world_.Registry().view<const physics::ColliderComponent>().each()) {
            if (collider.isSensor || !world_.Registry().all_of<scene::Transform>(entity)) continue;
            render::ParticleColliderSnapshot shape;
            shape.kind = collider.shape == physics::ColliderShapeKind::Sphere ? render::ParticleColliderSnapshot::Kind::sphere
                       : collider.shape == physics::ColliderShapeKind::Capsule ? render::ParticleColliderSnapshot::Kind::capsule
                                                                                : render::ParticleColliderSnapshot::Kind::box;
            shape.world = scene::WorldModelMatrix(world_.Registry(), entity);
            shape.halfExtents = { collider.halfExtentX, collider.halfExtentY, collider.halfExtentZ };
            shape.radius = collider.radius;
            shape.halfHeight = collider.halfHeight;
            snapshot->particleColliders.push_back(std::move(shape));
        }
        for (auto [entity, collider] : world_.Registry().view<const scene::GeneratedCollider>().each()) {
            if (collider.kind != scene::GeneratedCollisionKind::staticTriangles || !collider.data || !world_.Registry().all_of<scene::Transform>(entity)) continue;
            render::ParticleColliderSnapshot shape;
            shape.kind = render::ParticleColliderSnapshot::Kind::triangles;
            shape.world = scene::WorldModelMatrix(world_.Registry(), entity);
            shape.geometry = collider.data;
            snapshot->particleColliders.push_back(std::move(shape));
        }
    }

    const std::lock_guard<std::mutex> snapshotLock(snapshotMutex_);
    currentSnapshot_ = std::move(snapshot);
    frameSnapshotDirty_ = false;
}

void ViewportComponent::ConfigureGameplayVR(bool requested,bool simulated,const engine::vr::GameplaySettings& settings)
{
    std::lock_guard lock(vrGameplayMutex_);
    vrGameplay_.requested=requested;
    vrGameplay_.simulated=requested && simulated;
    vrGameplay_.settings=settings;
    vrGameplay_.latest={};
    vrGameplay_.simulatedFrame={};
    vrGameplay_.haptics.clear();
    vrGameplay_.pointers={};
}
void ViewportComponent::PublishGameplayVR(engine::vr::Origin origin,const std::array<vr::PointerHint,2>& pointers,float comfort)
{
    std::lock_guard lock(vrGameplayMutex_);
    vrGameplay_.comfort=comfort;
    vrGameplay_.origin=origin;
    vrGameplay_.pointers=pointers;
}
vr::GameplayFrame ViewportComponent::GameplayVRFrame() const
{
    std::lock_guard lock(vrGameplayMutex_);
    return vrGameplay_.latest;
}
void ViewportComponent::InjectGameplayVR(engine::vr::FrameState frame)
{
    std::lock_guard lock(vrGameplayMutex_);
    if (vrGameplay_.simulated) vrGameplay_.simulatedFrame=std::move(frame);
}
bool ViewportComponent::AddImpactMark(std::int64_t id, const juce::String& decal, const std::array<float, 3>& point,
                                      const std::array<float, 3>& normal, float size, float lifetime)
{
    ImpactMark mark;
    {
        std::lock_guard<std::mutex> lock(world_.RegistryMutex());
        auto& registry = world_.Registry();
        const auto entity = scene::FindEntityByNameOrInstanceId(registry, decal);
        const auto* source = entity != entt::null ? registry.try_get<scene::Decal>(entity) : nullptr;
        if (source == nullptr) return false;
        mark.settings = *source;
    }
    juce::Vector3D<float> up(normal[0], normal[1], normal[2]);
    if (!(up.length() > 1e-6f) || !std::isfinite(point[0]) || !std::isfinite(point[1]) || !std::isfinite(point[2])) return false;
    up = up.normalised();
    // A turn about the normal from the mark's id (golden angle), so repeated marks do not all line up.
    const juce::Vector3D<float> reference = std::abs(up.y) < 0.9f ? juce::Vector3D<float>(0.0f, 1.0f, 0.0f) : juce::Vector3D<float>(1.0f, 0.0f, 0.0f);
    auto x = (reference ^ up).normalised();
    auto z = (x ^ up).normalised();
    const float angle = static_cast<float>(id % 1000) * 2.39996323f;
    const auto turned = x * std::cos(angle) + z * std::sin(angle);
    x = turned;
    z = (x ^ up).normalised();
    const float factor = std::clamp(std::isfinite(size) ? size : 1.0f, 0.01f, 100.0f);
    const juce::Vector3D<float> axes[3] = { x * std::max(0.001f, mark.settings.size.x * factor), up * std::max(0.001f, mark.settings.size.y * factor),
                                            z * std::max(0.001f, mark.settings.size.z * factor) };
    for (int column = 0; column < 3; ++column) {
        mark.world.mat[column * 4 + 0] = axes[column].x;
        mark.world.mat[column * 4 + 1] = axes[column].y;
        mark.world.mat[column * 4 + 2] = axes[column].z;
        mark.world.mat[column * 4 + 3] = 0.0f;
    }
    mark.world.mat[12] = point[0];
    mark.world.mat[13] = point[1];
    mark.world.mat[14] = point[2];
    mark.world.mat[15] = 1.0f;
    mark.id = id;
    mark.born = juce::Time::getMillisecondCounterHiRes() / 1000.0;
    mark.lifetime = std::max(0.0f, std::isfinite(lifetime) ? lifetime : 0.0f);
    const std::lock_guard<std::mutex> lock(impactMarkMutex_);
    // A mark sent again (a backlog after a reconnect) replaces its earlier copy.
    impactMarks_.erase(std::remove_if(impactMarks_.begin(), impactMarks_.end(), [id](const ImpactMark& m) { return m.id == id; }), impactMarks_.end());
    while (impactMarks_.size() >= 256) impactMarks_.pop_front();
    impactMarks_.push_back(std::move(mark));
    return true;
}

void ViewportComponent::ClearImpactMarks()
{
    const std::lock_guard<std::mutex> lock(impactMarkMutex_);
    impactMarks_.clear();
}

int ViewportComponent::ImpactMarkCount() const
{
    const std::lock_guard<std::mutex> lock(impactMarkMutex_);
    return static_cast<int>(impactMarks_.size());
}

void ViewportComponent::UpdateGameplayVRSettings(const engine::vr::GameplaySettings& settings)
{
    std::lock_guard lock(vrGameplayMutex_);
    vrGameplay_.settings=settings;
}

bool ViewportComponent::QueueGameplayHaptic(int hand,float amplitude,float seconds)
{
    // hand -1 is both hands (an impact on something the player holds, when which hand is not known).
    std::lock_guard lock(vrGameplayMutex_);
    if (!vrGameplay_.requested || !vrGameplay_.settings.haptics || vrGameplay_.settings.hapticStrength<=0.0f || hand<-1 || hand>1 ||
        vrGameplay_.latest.state!=engine::vr::SessionState::running || vrGameplay_.haptics.size()+(hand<0?2u:1u)>8) return false;
    amplitude=std::clamp(amplitude*vrGameplay_.settings.hapticStrength,0.0f,1.0f);   // the player's intensity setting
    if (hand<0) { vrGameplay_.haptics.push_back({0,amplitude,seconds}); vrGameplay_.haptics.push_back({1,amplitude,seconds}); }
    else vrGameplay_.haptics.push_back({hand,amplitude,seconds});
    return true;
}

bool ViewportComponent::prepareSimulatedEyes(engine::vr::FrameState& frame)
{
    constexpr int pixels=512;
    for (std::size_t i=0;i<2;++i) {
        auto& buffer=simulationEyes_[i];
        if (!buffer.getFrameBufferID()) {
            if (!buffer.initialise(openGLContext_,pixels,pixels)) return false;
            glGenRenderbuffers(1,&simulationDepth_[i]);
            glBindRenderbuffer(GL_RENDERBUFFER,simulationDepth_[i]);
            glRenderbufferStorage(GL_RENDERBUFFER,GL_DEPTH_COMPONENT24,pixels,pixels);
            glBindRenderbuffer(GL_RENDERBUFFER,0);
            glBindFramebuffer(GL_FRAMEBUFFER,buffer.getFrameBufferID());
            glFramebufferRenderbuffer(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_RENDERBUFFER,simulationDepth_[i]);
            const bool complete=glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE;
            glBindFramebuffer(GL_FRAMEBUFFER,openGLContext_.getFrameBufferID());
            if (!complete) { releaseGameplayVRGraphics(); return false; }
        }
        auto& eye=i==0 ? frame.leftEye : frame.rightEye;
        eye.renderTarget=buffer.getFrameBufferID();
        eye.renderWidth=eye.renderHeight=pixels;
    }
    return true;
}

void ViewportComponent::releaseGameplayVRGraphics()
{
    for (std::size_t i=0;i<simulationEyes_.size();++i) {
        simulationEyes_[i].release();
        if (simulationDepth_[i]) glDeleteRenderbuffers(1,&simulationDepth_[i]);
    }
    simulationDepth_={};
    if (vrGpuQuery_) glDeleteQueries(1,&vrGpuQuery_);
    vrGpuQuery_=0;
    vrGpuPending_=false;
}

void ViewportComponent::renderOpenGL() {
    gl::Drain(&openGLContext_);
    const auto frameStart=frameTiming_.Begin();
    const juce::ScopeGuard frameEnd{[this,frameStart]{ frameTiming_.End(frameStart); }};
    diagnostics::RenderDiagnostics::Instance().FrameBegin();
    if (shaderComposer_) {
        shaderComposer_->BeginFrame();
        if (++shaderTrimCounter_ % 300 == 0) shaderComposer_->TrimUnused();   // bounded growth: unused material programs are released
        if (diagnostics::RenderDiagnostics::Enabled() && shaderTrimCounter_ % 60 == 0) {
            const auto& stats = shaderComposer_->GetStats();
            diagnostics::RenderDiagnostics::Instance().Event("shader-cache", {
                { "hits", static_cast<juce::int64>(stats.hits) }, { "misses", static_cast<juce::int64>(stats.misses) }, { "compiles", static_cast<juce::int64>(stats.compiles) },
                { "failures", static_cast<juce::int64>(stats.failures) }, { "evictions", static_cast<juce::int64>(stats.evictions) }, { "compileMs", stats.compileMs }, { "binaryLoads", static_cast<juce::int64>(stats.binaryLoads) }, { "binaryLoadFailures", static_cast<juce::int64>(stats.binaryLoadFailures) }, { "binaryWrites", static_cast<juce::int64>(stats.binaryWrites) }, { "binaryLoadMs", stats.binaryLoadMs },
                { "programs", static_cast<juce::int64>(shaderComposer_->ProgramCount()) }, { "graphCompiles", static_cast<juce::int64>(material::MaterialGraphCompileCount()) },
                { "meshUploads", static_cast<juce::int64>(assetCatalog_.MeshUploadCount()) }, { "meshShares", static_cast<juce::int64>(assetCatalog_.MeshShareCount()) } });
        }
    }
    diagnostics::Profiler::Laps renderLaps(renderProfiler_);
    const juce::ScopeGuard profileEnd{[this,&renderLaps]{
        renderLaps.Lap("overlays, UI, capture and submit", "render"); diagnostics::RenderDiagnostics::Instance().Lap("overlays, UI, capture and submit");
        renderProfiler_.EndUnit(renderLaps.Elapsed());
    }};
    using Clock=std::chrono::steady_clock;
    const auto us=[](Clock::time_point from) {
        return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-from).count();
    };
    bool gameplay=false, simulated=false;
    engine::vr::GameplaySettings settings;
    engine::vr::Origin rig;
    std::array<vr::PointerHint,2> pointers;
    float comfort=0.0f;
    std::vector<VRGameplayExchange::Haptic> haptics;
    {
        std::lock_guard lock(vrGameplayMutex_);
        gameplay=vrGameplay_.requested;
        simulated=vrGameplay_.simulated;
        settings=vrGameplay_.settings;
        rig=vrGameplay_.origin;
        pointers=vrGameplay_.pointers;
        comfort=vrGameplay_.comfort;
        haptics=std::exchange(vrGameplay_.haptics,{});
        if (simulated) vrFrame_=vrGameplay_.simulatedFrame;
    }
    const bool editorVr=vrEditorEnabled_.load(std::memory_order_acquire) && !gameplay;
    const bool realVr=(gameplay && !simulated) || editorVr;
    if (!realVr && openXRProvider_) {
        openXRProvider_->shutdown();
        openXRProvider_.reset();
        nextOpenXRRetrySeconds_=0;
    }
    if (!simulated && simulationEyes_[0].getFrameBufferID()) releaseGameplayVRGraphics();
    if (!gameplay && vrGpuQuery_) releaseGameplayVRGraphics();
    if (realVr) tryInitializeOpenXR();
    const bool compositorPacing=gameplay && !simulated && openXRProvider_;
    if (compositorPacing!=vrCompositorPacing_) {
        openGLContext_.setSwapInterval(compositorPacing ? 0 : 1);
        vrCompositorPacing_=compositorPacing;
    }
    if (openXRProvider_ && gameplay) openXRProvider_->setAnalogThresholds(settings.pressThreshold,settings.releaseThreshold);
    const bool vrBegun=openXRProvider_ && realVr && openXRProvider_->beginFrame(vrFrame_);
    const auto begun=Clock::now();
    auto state=openXRProvider_ ? openXRProvider_->sessionState() : engine::vr::SessionState::unavailable;
    if (simulated) {
        state=vrFrame_.headTracked ? engine::vr::SessionState::running : engine::vr::SessionState::ready;
        if (vrFrame_.headTracked && vrFrame_.shouldRender && !prepareSimulatedEyes(vrFrame_)) vrFrame_.shouldRender=false;
    }
    const bool vrFrameActive=(vrBegun || simulated) && vrFrame_.shouldRender && vrFrame_.leftEye.renderTarget && vrFrame_.rightEye.renderTarget;
    for (const auto& request : haptics)
        if (openXRProvider_) openXRProvider_->vibrate(request.hand,request.amplitude,request.seconds);
    const auto publish=[&](std::int64_t submission,std::int64_t gpu,bool rendered) {
        if (!gameplay) return;
        std::lock_guard lock(vrGameplayMutex_);
        if (!vrGameplay_.requested || simulated!=vrGameplay_.simulated) return;
        auto& latest=vrGameplay_.latest;
        if (vrBegun || simulated) latest.tracking=vrFrame_;
        else latest.tracking=engine::vr::FrameState{};
        latest.state=state;
        latest.simulated=simulated;
        if (simulated) { latest.runtime="software fixture"; latest.referenceSpace=vrFrame_.floorOrigin ? "stage" : "local"; }
        else if (openXRProvider_) {
            latest.runtime=openXRProvider_->runtimeName();
            latest.referenceSpace=openXRProvider_->referenceSpace();
            latest.error=openXRProvider_->diagnostic();
        }
        ++latest.samples;
        if (rendered) { ++latest.frames; latest.eyePasses+=2; }
        latest.preparationUs=us(begun)-submission;
        latest.submissionUs=submission;
        if (gpu>=0) latest.gpuUs=gpu;
        if (rendered && vrFrame_.displayPeriodSeconds>0 &&
            static_cast<double>(std::max(gpu,latest.preparationUs+submission))*0.000001>vrFrame_.displayPeriodSeconds) ++latest.missed;
    };
    const auto rigPosition=gameplay ? juce::Vector3D<float>{rig.position.x,rig.position.y,rig.position.z} : vrRigPosition_;
    const auto rigYaw=gameplay ? rig.yaw : vrRigYaw_;
    // Must be set every frame, not once at context creation: JUCE's own
    // OpenGLGraphicsContext composites this component's 2D paint() on the
    // same context immediately after this callback returns each frame,
    // and it unconditionally calls glDisable(GL_DEPTH_TEST) as part of
    // its own setup (juce_OpenGLGraphicsContext.cpp). Enabling depth
    // testing once at startup meant frame 1 was correct and every frame
    // after it silently rendered with no depth test at all â€” triangles
    // compositing in raw index-buffer order instead of front-to-back, so
    // back faces of a rotating mesh would intermittently paint over
    // front ones. Culling is enabled alongside it for the same reason:
    // both are baseline state for opaque closed meshes, and leaving
    // either unset invites this class of bug back.
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glFrontFace(GL_CCW);

    const auto scale = static_cast<float>(openGLContext_.getRenderingScale());
    if (vrFrameActive && vrFrame_.leftEye.renderTarget != 0) {
        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(vrFrame_.leftEye.renderTarget));
        glViewport(0, 0, static_cast<GLsizei>(vrFrame_.leftEye.renderWidth),
                   static_cast<GLsizei>(vrFrame_.leftEye.renderHeight));
    } else {
        glBindFramebuffer(GL_FRAMEBUFFER, openGLContext_.getFrameBufferID());
        glViewport(0, 0, juce::roundToInt(scale * static_cast<float>(renderSurfaceHost_.getWidth())),
                   juce::roundToInt(scale * static_cast<float>(renderSurfaceHost_.getHeight())));
    }

    Environment environmentSnapshot;
    {
        const juce::ScopedLock lock(stateLock_);
        environmentSnapshot = environment_;
    }
    // Weather: the cloud cover of the camera's volumes (last frame's) greys the sky and dims the sun like overcast.
    environmentSnapshot.overcast = std::max(environmentSnapshot.overcast, cloudCover_.load(std::memory_order_relaxed) * 0.85f);
    const auto look = EvaluateEnvironment(environmentSnapshot);
    if (environmentSnapshot.enabled) glClearColor(look.horizon[0], look.horizon[1], look.horizon[2], 1.0f);
    else glClearColor(0.05f, 0.05f, 0.07f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    if (shaderComposer_ == nullptr) {
        if (vrBegun) {
            auto blank=vrFrame_; blank.shouldRender=false;
            openXRProvider_->submitFrame(blank);
        }
        glBindFramebuffer(GL_FRAMEBUFFER,openGLContext_.getFrameBufferID());
        publish(0,-1,false);
        return;
    }

    const double nowSeconds = juce::Time::getMillisecondCounterHiRes() / 1000.0;
    const float deltaSeconds = static_cast<float>(nowSeconds - lastFrameTimeSeconds_);
    lastFrameTimeSeconds_ = nowSeconds;
    freeCamera_.Update(deltaSeconds);
    if (vrFrameActive && editorVr) {
        updateVREditorRig(deltaSeconds);
        updateVRInteraction();
        uploadVRWands();
        uploadVRTransformGizmo();
        uploadVREditorCart();
    } else if (vrFrameActive && gameplay) {
        for (std::size_t hand=0;hand<vrWands_.size();++hand) {
            const auto& aim=pointers[hand];
            vrWands_[hand]={};
            vrWands_[hand].active=aim.visible;
            vrWands_[hand].hit=aim.hit;
            vrWands_[hand].target=aim.target;
            vrWands_[hand].pressed=aim.pressed;
            vrWands_[hand].start={aim.from.x,aim.from.y,aim.from.z};
            vrWands_[hand].end={aim.to.x,aim.to.y,aim.to.z};
        }
        vrHoverActive_=false;
        uploadVRWands(&pointers);
    } else {
        copyDesktopGizmoForRender();
        uploadVRTransformGizmo();
    }

    const float aspect = renderSurfaceHost_.getHeight() > 0
        ? static_cast<float>(renderSurfaceHost_.getWidth()) / static_cast<float>(renderSurfaceHost_.getHeight())
        : 1.0f;
    // Editor views: a parallel view draws from its centre with depth reaching kParallelDepth both ways. Shadows are fitted,
    // and fog and highlights measured, from a perspective eye that would see the same area (shadowFitCamera).
    const auto editorView = freeCamera_.CurrentView();
    const bool parallelView = editorView.orthographic() && !vrFrameActive;
    auto cameraPos = freeCamera_.Position();
    auto cameraTarget = freeCamera_.Target();
    Camera shadowFitCamera;
    auto shadingEye = cameraPos;
    if (parallelView) {
        cameraPos = editorView.position;
        cameraTarget = editorView.position + editorView.forward;
        camera_.SetOrthographic(editorView.halfHeight, aspect, -kParallelDepth, kParallelDepth);
        camera_.SetLookAt(cameraPos, cameraTarget, editorView.up);
        shadingEye = editorView.position - editorView.forward * (editorView.halfHeight / std::tan(juce::MathConstants<float>::pi / 8.0f));
        shadowFitCamera.SetPerspective(juce::MathConstants<float>::pi / 4.0f, aspect, 0.1f, farPlane_.load(std::memory_order_relaxed));
        shadowFitCamera.SetLookAt(shadingEye, editorView.position, editorView.up);
    } else {
        camera_.SetPerspective(juce::MathConstants<float>::pi / 4.0f, aspect, 0.1f, farPlane_.load(std::memory_order_relaxed));
        camera_.SetLookAt(cameraPos, cameraTarget);
    }
    if (vrFrameActive) {
        ConfigureVRCamera(camera_, vrFrame_.leftEye, gameplay ? rigPosition : vrRigPosition_, gameplay ? rigYaw : vrRigYaw_, gameplay ? 0.0f : vrRigPitch_);
    }

    {
        const juce::ScopedLock lock(stateLock_);
        lastCameraPosition_ = cameraPos;
        lastCameraForward_ = cameraTarget - cameraPos; // Target() = Position() + Forward(), already unit length.
        lastDrawnView_ = parallelView ? editorView : EditorView{};
        if (!parallelView) { lastDrawnView_.position = cameraPos; lastDrawnView_.forward = lastCameraForward_; }
    }
    renderLaps.Lap("frame setup (VR, camera, gizmos)", "render"); diagnostics::RenderDiagnostics::Instance().Lap("frame setup (VR, camera, gizmos)");

    std::int64_t gpuMicros=-1;
    bool measureGpu=false;
    if (gameplay && vrFrameActive) {
        if (!vrGpuQuery_) glGenQueries(1,&vrGpuQuery_);
        if (vrGpuPending_) {
            GLuint available{};
            glGetQueryObjectuiv(vrGpuQuery_,GL_QUERY_RESULT_AVAILABLE,&available);
            if (available) {
                GLuint64 nanoseconds{};
                glGetQueryObjectui64v(vrGpuQuery_,GL_QUERY_RESULT,&nanoseconds);
                gpuMicros=static_cast<std::int64_t>(nanoseconds/1000);
                vrGpuPending_=false;
            }
        }
        if (vrGpuQuery_ && !vrGpuPending_) {
            glBeginQuery(GL_TIME_ELAPSED,vrGpuQuery_);
            measureGpu=true;
        }
    }
    // Post-processing: each eye (or the window's view) is drawn into the stack's HDR target and finished into its own
    // framebuffer after the scene, before the overlays.
    PostProcessor::Settings postSettings;
    {
        const juce::ScopedLock lock(stateLock_);
        postSettings = postSettings_;
    }
    // Comfort vignette while the player is moved artificially: darken the edges of each eye through the post stack, which
    // is switched on (set to change nothing else) when the scene has it off.
    if (gameplay && comfort>0.005f) {
        if (!postSettings.enabled) postSettings = PostProcessor::Neutral();
        postSettings.vignette = std::max(postSettings.vignette, std::clamp(comfort * 0.9f, 0.0f, 0.9f));
    }
    // Decals read the scene's depth, which only the post-processing target keeps: with post-processing off, a frame with
    // decals still goes through the stack, set to change nothing.
    if (!postSettings.enabled) {
        std::lock_guard<std::mutex> lock(snapshotMutex_);
        if (currentSnapshot_ && !currentSnapshot_->decals.empty()) postSettings = PostProcessor::Neutral();
    }
    int decalsDrawn = 0;
    const std::array<float, 3> displayClear = environmentSnapshot.enabled
        ? std::array<float, 3>{ look.horizon[0], look.horizon[1], look.horizon[2] } : std::array<float, 3>{ 0.05f, 0.05f, 0.07f };
    bool postActive = false;
    float postMilliseconds = 0.0f;
    const auto beginPost = [&](int slot, unsigned int target, int width, int height) {
        postActive = postProcessor_.Begin(*shaderComposer_, openGLContext_, postSettings, slot, width, height,
                                          PostProcessor::DisplayToScene(displayClear));
        if (!postActive) glBindFramebuffer(GL_FRAMEBUFFER, target);
        return postActive;
    };
    const auto endPost = [&](unsigned int target) {
        if (!postActive) return;
        postProcessor_.End(target, camera_);
        postMilliseconds += postProcessor_.LastMilliseconds();
    };
    // Engine Loop Decoupling plan, Phase 2: the draw pass below reads only
    // the immutable snapshot PublishFrameSnapshot() built this update tick
    // -- world_.Registry()/world_.RegistryMutex() are never touched here.
    // snapshotMutex_ guards only this pointer copy, not the snapshot's own
    // data (see ViewportComponent.h's class comment).
    std::shared_ptr<const render::FrameSnapshot> frameSnapshot;
    {
        const std::lock_guard<std::mutex> lock(snapshotMutex_);
        frameSnapshot = currentSnapshot_;
    }

    const auto bindHumanMorph = [](juce::OpenGLShaderProgram& program, const render::RenderableEntity& entity) {
        const auto set = [&](const char* name, const std::array<float, 4>& values) {
            program.setUniform(name, values[0], values[1], values[2], values[3]);
        };
        set("uHumanMorphBasis", entity.humanMorph.basis);
        set("uHumanMorphBody", entity.humanMorph.body);
        set("uHumanMorphFace", entity.humanMorph.face);
    };
    const auto drawGrid = [&] {
        if (gridProgram_ == nullptr || ((isPlaying_ || gameplay) && (!frameSnapshot || !frameSnapshot->gameplayReferenceGrid))) return;
        gridProgram_->use();
        gridProgram_->setUniformMat4("uView", camera_.ViewMatrix().mat, 1, GL_FALSE);
        gridProgram_->setUniformMat4("uProjection", camera_.ProjectionMatrix().mat, 1, GL_FALSE);
        const auto colour = postActive ? PostProcessor::DisplayToScene({ 0.2f, 0.24f, 0.32f }) : std::array<float, 3>{ 0.2f, 0.24f, 0.32f };
        gridProgram_->setUniform("uColor", colour[0], colour[1], colour[2]);
        gridRenderer_.Draw();
    };
    const unsigned int mainTarget = vrFrameActive && vrFrame_.leftEye.renderTarget != 0
        ? static_cast<unsigned int>(vrFrame_.leftEye.renderTarget) : static_cast<unsigned int>(openGLContext_.getFrameBufferID());
    {
        GLint viewport[4] = {};
        glGetIntegerv(GL_VIEWPORT, viewport);
        beginPost(0, mainTarget, viewport[2], viewport[3]);
    }
    drawGrid();
    auto drawVRWands = [&](const Camera& eyeCamera) {
        if (!vrFrameActive || vrWandVertexCount_ == 0 || gridProgram_ == nullptr) return;
        if (!gameplay) glDisable(GL_DEPTH_TEST);
        gridProgram_->use();
        gridProgram_->setUniformMat4("uView", eyeCamera.ViewMatrix().mat, 1, GL_FALSE);
        gridProgram_->setUniformMat4("uProjection", eyeCamera.ProjectionMatrix().mat, 1, GL_FALSE);
        vrWandVertexArray_.Bind();
        if (gameplay) {
            const auto culled=glIsEnabled(GL_CULL_FACE);
            glDisable(GL_CULL_FACE);
            gridProgram_->setUniform("uColor",0.92f,0.95f,0.98f);
            for (const auto [first,count] : vrHandRanges_)
                if (count>0) glDrawArrays(GL_TRIANGLES,first,count);
            if (culled) glEnable(GL_CULL_FACE);
        }
        if (gameplay) {
            // Teleport aiming: a green arc and ring where the landing is allowed, red where it is not.
            glLineWidth(5.0f);
            for (const auto& range : vrTeleportRanges_) {
                if (range.count<=0) continue;
                if (range.valid) gridProgram_->setUniform("uColor",0.25f,0.95f,0.45f);
                else gridProgram_->setUniform("uColor",0.95f,0.28f,0.25f);
                glDrawArrays(GL_LINES,range.first,range.count);
            }
        }
        for (std::size_t index = 0; index < vrWands_.size(); ++index) {
            const auto& wand = vrWands_[index];
            if (!wand.active) continue;
            // A bright, thick handle makes the tool itself visible; the
            // thinner coloured line is the interaction ray from its tip.
            glLineWidth(12.0f);
            gridProgram_->setUniform("uColor", 0.92f, 0.94f, 1.0f);
            if (!gameplay) glDrawArrays(GL_LINES, static_cast<GLint>(index * 10), 2);
            glLineWidth(3.0f);
            if (gameplay)
                gridProgram_->setUniform("uColor",wand.pressed ? 1.0f : 0.35f,
                    wand.target ? 0.88f : 0.67f,wand.pressed ? 0.26f : 1.0f);
            else
                gridProgram_->setUniform("uColor", wand.hit ? 1.0f : 0.25f, wand.hit ? 0.8f : 0.75f, 0.15f);
            glDrawArrays(GL_LINES, static_cast<GLint>(index * 10 + 2), 2);
            if (gameplay && wand.hit) glDrawArrays(GL_LINES,static_cast<GLint>(index*10+4),6);
        }
        gl::VertexArray::Unbind();
        glLineWidth(1.0f);
        glEnable(GL_DEPTH_TEST);
    };
    auto drawVRTransformGizmo = [&](const Camera& eyeCamera) {
        if (vrGizmoVertexCount_ == 0 || gridProgram_ == nullptr) return;
        glDisable(GL_DEPTH_TEST);
        gridProgram_->use();
        gridProgram_->setUniformMat4("uView", eyeCamera.ViewMatrix().mat, 1, GL_FALSE);
        gridProgram_->setUniformMat4("uProjection", eyeCamera.ProjectionMatrix().mat, 1, GL_FALSE);
        vrGizmoVertexArray_.Bind();
        if (vrTransformGizmo_.entity != entt::null) {
            const auto mode = interactions_.gizmoMode();
            if (mode == interaction::GizmoMode::position || mode == interaction::GizmoMode::scale) {
                glLineWidth(7.0f);
                gridProgram_->setUniform("uColor", 0.95f, 0.16f, 0.14f); glDrawArrays(GL_LINES, 0, 6);
                gridProgram_->setUniform("uColor", 0.16f, 0.92f, 0.22f); glDrawArrays(GL_LINES, 6, 6);
                gridProgram_->setUniform("uColor", 0.18f, 0.42f, 1.0f); glDrawArrays(GL_LINES, 12, 6);
                glLineWidth(3.0f);
                gridProgram_->setUniform("uColor", 1.0f, 0.82f, 0.18f); glDrawArrays(GL_LINES, 42, 24);
            }
            if (mode == interaction::GizmoMode::position) {
                glLineWidth(3.0f);
                gridProgram_->setUniform("uColor", 0.92f, 0.92f, 0.95f); glDrawArrays(GL_LINES, 18, 24);
                // Filled, translucent plane-handle surfaces -- self-contained
                // blend state, nothing else drawn this frame reads uAlpha
                // meaningfully since every other draw leaves blending off.
                glEnable(GL_BLEND);
                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                gridProgram_->setUniform("uAlpha", 0.28f);
                gridProgram_->setUniform("uColor", 0.92f, 0.92f, 0.95f);
                glDrawArrays(GL_TRIANGLES, 66, 18);
                gridProgram_->setUniform("uAlpha", 1.0f);
                glDisable(GL_BLEND);
            }
            if (mode == interaction::GizmoMode::rotate) {
                glLineWidth(4.0f);
                gridProgram_->setUniform("uColor", 0.95f, 0.16f, 0.14f); glDrawArrays(GL_LINES, 84, 32);
                gridProgram_->setUniform("uColor", 0.16f, 0.92f, 0.22f); glDrawArrays(GL_LINES, 116, 32);
                gridProgram_->setUniform("uColor", 0.18f, 0.42f, 1.0f); glDrawArrays(GL_LINES, 148, 32);
            }
        }
        if (vrHoverActive_) {
            glLineWidth(5.0f);
            gridProgram_->setUniform("uColor", 1.0f, 0.76f, 0.10f);
            glDrawArrays(GL_LINES, 180, vrGizmoVertexCount_ - 180);
        }
        gl::VertexArray::Unbind();
        glLineWidth(1.0f);
        glEnable(GL_DEPTH_TEST);
    };
    auto drawVREditorCart = [&](const Camera& eyeCamera) {
        if (!vrFrameActive || vrCartVertexCount_ == 0 || gridProgram_ == nullptr) return;
        glEnable(GL_DEPTH_TEST);
        gridProgram_->use();
        gridProgram_->setUniformMat4("uView", eyeCamera.ViewMatrix().mat, 1, GL_FALSE);
        gridProgram_->setUniformMat4("uProjection", eyeCamera.ProjectionMatrix().mat, 1, GL_FALSE);
        vrCartVertexArray_.Bind();
        gridProgram_->setUniform("uColor", 0.05f, 0.30f, 0.38f);
        glDrawArrays(GL_TRIANGLES, 0, vrCartDeckVertexCount_);
        gridProgram_->setUniform("uColor", 0.08f, 0.82f, 0.95f);
        glLineWidth(5.0f);
        glDrawArrays(GL_LINES, vrCartDeckVertexCount_, vrCartVertexCount_ - vrCartDeckVertexCount_);
        gl::VertexArray::Unbind();
        glLineWidth(1.0f);
    };

    // Snapshot the UI-editable light state once per frame under the lock,
    // then do all the (fast, non-blocking) GL uniform work below without
    // holding it â€” keeps message-thread edits from ever blocking on a
    // render that's mid-frame, and vice versa.
    DirectionalLight sunLightSnapshot;
    std::vector<PointLight> pointLightsSnapshot;
    {
        const juce::ScopedLock lock(stateLock_);
        sunLightSnapshot = sunLight_;
        pointLightsSnapshot = pointLights_;
    }
    // An enabled environment owns the sun: its direction, colour and strength follow the time of day.
    if (environmentSnapshot.enabled) {
        sunLightSnapshot.direction = {look.sunDirection[0], look.sunDirection[1], look.sunDirection[2]};
        sunLightSnapshot.color = {look.sunColor[0], look.sunColor[1], look.sunColor[2]};
        sunLightSnapshot.intensity = look.sunIntensity;
    }
    float fogDensity = environmentSnapshot.enabled ? std::max(0.0f, environmentSnapshot.fogDensity) : 0.0f;
    std::array<float, 3> fogColour{ look.fogColor[0], look.fogColor[1], look.fogColor[2] };
    const float environmentAmbient = environmentSnapshot.enabled ? look.ambient : 0.0f;

    // Environmental volumes (docs/ENVIRONMENT_VOLUMES.md): the atmosphere the camera is in (blended, eased over the volumes'
    // transitions) and the water bodies nearest the camera, for library/medium.glsl.
    std::vector<environment::Volume> volumes = frameSnapshot ? frameSnapshot->volumes : std::vector<environment::Volume>{};
    if (runtimeVolumes_) {
        auto extra = runtimeVolumes_();
        volumes.erase(std::remove_if(volumes.begin(), volumes.end(), [&extra](const environment::Volume& v) {
            return !v.water && std::any_of(extra.begin(), extra.end(), [&v](const environment::Volume& e) { return e.name == v.name; });
        }), volumes.end());
        volumes.insert(volumes.end(), std::make_move_iterator(extra.begin()), std::make_move_iterator(extra.end()));
    }
    std::vector<environment::Volume> atmosphere, waters;
    for (auto& v : volumes) (v.water ? waters : atmosphere).push_back(v);
    const auto eyeNow = camera_.Position();
    auto cameraEvaluation = environment::Evaluate(atmosphere, { eyeNow.x, eyeNow.y, eyeNow.z });
    {
        // Entering and leaving water counts like any volume (the look under water comes from the water boxes below).
        const auto inWater = environment::Evaluate(waters, { eyeNow.x, eyeNow.y, eyeNow.z });
        auto counted = cameraEvaluation;
        counted.volumes.insert(counted.volumes.end(), inWater.volumes.begin(), inWater.volumes.end());
        cameraMedium_.Update(counted, static_cast<float>(deltaSeconds));
    }
    const bool atmosphereActive = cameraEvaluation.inside || cameraMedium_.Current().extinction[0] + cameraMedium_.Current().extinction[1] + cameraMedium_.Current().extinction[2] > 1e-5f;
    // Nearest water first (the shader takes four).
    std::sort(waters.begin(), waters.end(), [&eyeNow](const environment::Volume& a, const environment::Volume& b) {
        const auto distance = [&eyeNow](const environment::Volume& v) {
            float d = 0.0f;
            const float p[3] = { eyeNow.x, eyeNow.y, eyeNow.z };
            for (int i = 0; i < 3; ++i) d += std::pow(std::max({ v.minimum[i] - p[i], 0.0f, p[i] - v.maximum[i] }), 2.0f);
            return d;
        };
        return distance(a) < distance(b);
    });
    if (waters.size() > 4) waters.resize(4);
    {
        const auto underwater = environment::Evaluate(waters, { eyeNow.x, eyeNow.y, eyeNow.z });
        underwater_.store(underwater.underwater, std::memory_order_relaxed);
        std::vector<std::string> names = cameraEvaluation.names;
        names.insert(names.end(), underwater.names.begin(), underwater.names.end());
        const std::lock_guard<std::mutex> volumeLock(volumeStatusMutex_);
        cameraVolumeNames_ = std::move(names);
        cameraEnters_ = cameraMedium_.Enters();
        cameraExits_ = cameraMedium_.Exits();
    }
    const int mediumSteps = volumetricSteps_.load(std::memory_order_relaxed);
    const auto applyMedium = [&, medium = cameraMedium_.Current()](juce::OpenGLShaderProgram& program) {
        program.setUniform("uMediumActive", atmosphereActive ? 1 : 0);
        program.setUniform("uMediumExtinction", medium.extinction[0], medium.extinction[1], medium.extinction[2]);
        program.setUniform("uMediumScatter", medium.scatter[0], medium.scatter[1], medium.scatter[2]);
        program.setUniform("uMediumAnisotropy", medium.anisotropy);
        program.setUniform("uMediumHeightFalloff", medium.heightFalloff);
        program.setUniform("uMediumHeightBase", medium.heightBase);
        program.setUniform("uMediumNoise", medium.noise);
        program.setUniform("uMediumNoiseScale", medium.noiseScale);
        program.setUniform("uMediumWind", medium.wind[0], medium.wind[1], medium.wind[2]);
        program.setUniform("uMediumAmbient", atmosphereActive ? medium.ambient : 0.0f);
        program.setUniform("uMediumShafts", medium.shafts);
        program.setUniform("uWaterCount", static_cast<int>(waters.size()));
        for (std::size_t i = 0; i < waters.size(); ++i) {
            const auto& w = waters[i];
            const auto at = [i](const char* name) { return juce::String(name) + "[" + juce::String(static_cast<int>(i)) + "]"; };
            program.setUniform(at("uWaterMin").toRawUTF8(), w.minimum[0], w.minimum[1], w.minimum[2]);
            program.setUniform(at("uWaterMax").toRawUTF8(), w.maximum[0], w.maximum[1], w.maximum[2]);
            program.setUniform(at("uWaterExtinction").toRawUTF8(), w.medium.extinction[0], w.medium.extinction[1], w.medium.extinction[2]);
            program.setUniform(at("uWaterScatter").toRawUTF8(), w.medium.scatter[0], w.medium.scatter[1], w.medium.scatter[2]);
            program.setUniform(at("uWaterShafts").toRawUTF8(), w.medium.shafts);
            program.setUniform(at("uWaterCaustics").toRawUTF8(), w.medium.caustics);
        }
        program.setUniform("uMediumSunDirection", look.sunDirection[0], look.sunDirection[1], look.sunDirection[2]);
        program.setUniform("uMediumSunColour", look.sunColor[0] * look.sunIntensity, look.sunColor[1] * look.sunIntensity, look.sunColor[2] * look.sunIntensity);
        program.setUniform("uMediumAmbientLight", environmentAmbient);
        program.setUniform("uMediumTime", static_cast<float>(std::fmod(lastFrameTimeSeconds_, 3600.0)));
        program.setUniform("uMediumSteps", mediumSteps);
    };
    waterSurfaces_.store(frameSnapshot ? static_cast<int>(frameSnapshot->water.size()) : 0, std::memory_order_relaxed);

    // Particles: advanced once per frame (both VR eyes draw the same particles). A snapshot's requests (bursts, restarts,
    // one-shot spawns) apply only the first frame it is seen; the stopped editor keeps drawing one snapshot for many frames.
    {
        static const std::vector<render::ParticleEmitterSnapshot> noEmitters;
        const bool freshSnapshot = frameSnapshot != particleSnapshot_;
        particleSnapshot_ = frameSnapshot;
        static const std::vector<render::ParticleColliderSnapshot> noColliders;
        // Weather: rain or snow falls in a box over the camera while its medium has precipitation (docs/WEATHER.md).
        const auto& weather = cameraMedium_.Current();
        const auto& authored = frameSnapshot ? frameSnapshot->emitters : noEmitters;
        const auto* emitters = &authored;
        std::vector<render::ParticleEmitterSnapshot> withWeather;
        precipitationRate_.store(0.0f, std::memory_order_relaxed);
        if (weather.precipitation > 0.01f && !underwater_.load(std::memory_order_relaxed)) {
            withWeather = authored;
            render::ParticleEmitterSnapshot fall;
            fall.id = 0xFFFFFF01u;
            auto& s = fall.settings;
            const bool snow = weather.snow >= 0.5f;
            s.looping = true;
            s.duration = 1.0f;
            s.shape = scene::ParticleEmitter::Shape::box;
            s.boxSize = { 24.0f, 0.5f, 24.0f };
            s.coneAngleDegrees = 0.0f;
            s.rate = weather.precipitation * (snow ? 900.0f : 2600.0f);
            s.maxParticles = 6000;
            s.lifetimeMin = snow ? 5.0f : 0.9f;
            s.lifetimeMax = snow ? 6.0f : 1.1f;
            s.speedMin = snow ? 1.0f : 9.0f;
            s.speedMax = snow ? 1.4f : 11.0f;
            s.force = { weather.wind[0] * (snow ? 0.6f : 0.3f), 0.0f, weather.wind[2] * (snow ? 0.6f : 0.3f) };
            s.sizeStart = snow ? 0.05f : 0.012f;
            s.sizeEnd = s.sizeStart;
            s.colorStart = snow ? engine::Vec3{ 1.0f, 1.0f, 1.0f } : engine::Vec3{ 0.75f, 0.8f, 0.9f };
            s.colorEnd = s.colorStart;
            s.alphaStart = snow ? 0.9f : 0.45f;
            s.alphaEnd = snow ? 0.9f : 0.3f;
            s.brightness = 1.0f;
            s.blend = scene::ParticleEmitter::Blend::translucent;
            s.renderMode = snow ? scene::ParticleEmitter::RenderMode::billboard : scene::ParticleEmitter::RenderMode::stretched;
            s.stretch = 0.035f;
            s.spinMin = snow ? -40.0f : 0.0f;
            s.spinMax = snow ? 40.0f : 0.0f;
            s.worldSpace = true;
            s.collide = true;             // stops on the ground plane rather than falling through it
            s.collisionHeight = eyeNow.y - 30.0f;
            s.bounce = 0.0f;
            // Emit along local +Y: turn it upside down, 8 m over the eye.
            const float flip[16] = { 1, 0, 0, 0, 0, -1, 0, 0, 0, 0, -1, 0, eyeNow.x, eyeNow.y + 8.0f, eyeNow.z, 1 };
            fall.worldTransform = juce::Matrix3D<float>(flip);
            withWeather.push_back(std::move(fall));
            emitters = &withWeather;
            precipitationRate_.store(s.rate, std::memory_order_relaxed);
        }
        cloudCover_.store(std::max(0.0f, weather.clouds), std::memory_order_relaxed);
        particleSystem_.Update(*emitters, frameSnapshot ? frameSnapshot->particleColliders : noColliders,
                               deltaSeconds, freshSnapshot);
        particleCount_.store(particleSystem_.ParticleCount(), std::memory_order_relaxed);
        particleEmitters_.store(particleSystem_.EmitterCount(), std::memory_order_relaxed);
        particleColliders_.store(particleSystem_.CollisionShapes(), std::memory_order_relaxed);
    }
    auto particleMeshes = particleSystem_.CollectMeshInstances();
    // Vegetation: this frame's copies, as more instanced meshes beside the mesh particles. Those that cast shadows come first.
    std::size_t shadowMeshCount = particleMeshes.size();
    {
        std::vector<render::VegetationDraw> draws;
        render::VegetationFrameStats stats;
        int problems = 0;
        const auto eye = camera_.Position();
        if (frameSnapshot) {
            for (const auto& item : frameSnapshot->vegetation) {
                if (!item.problem.empty()) { ++problems; continue; }
                const auto& s = item.settings;
                std::uint64_t key = static_cast<std::uint64_t>(s.count) * 1000003ull ^ static_cast<std::uint64_t>(static_cast<std::uint32_t>(s.seed)) * 7919ull;
                for (const float value : { s.sizeX, s.sizeZ, s.minScale, s.maxScale, s.randomYaw ? 1.0f : 0.0f })
                    key = key * 1099511628211ull ^ static_cast<std::uint64_t>(std::hash<float>{}(value));
                auto& scatter = vegetationScatter_[item.id];
                if (scatter.key != key || scatter.instances.empty()) { scatter.key = key; scatter.instances = render::ScatterVegetation(s); }
                render::BuildVegetationFrame(s, scatter.instances, item.world, item.near, item.far, { eye.x, eye.y, eye.z },
                                             lastFrameTimeSeconds_, item.castShadows, draws, stats, item.states.get());
            }
        }
        std::stable_partition(draws.begin(), draws.end(), [](const render::VegetationDraw& d) { return d.castShadows; });
        for (auto& draw : draws) {
            if (draw.castShadows) ++shadowMeshCount;
            particleMeshes.push_back({ std::move(draw.mesh), std::move(draw.material), std::move(draw.matrices), draw.count });
        }
        vegetationNear_.store(stats.near, std::memory_order_relaxed);
        vegetationFar_.store(stats.far, std::memory_order_relaxed);
        vegetationCulled_.store(stats.culled, std::memory_order_relaxed);
        vegetationProblems_.store(problems, std::memory_order_relaxed);
    }
    std::vector<render::RenderableEntity> particleMeshRenderables(particleMeshes.size());
    for (std::size_t i = 0; i < particleMeshes.size(); ++i) {
        particleMeshRenderables[i].mesh = particleMeshes[i].mesh;
        particleMeshRenderables[i].material = particleMeshes[i].material;
    }

    std::set<scene::Geometry, std::owner_less<scene::Geometry>> usedGeometry;
    if (frameSnapshot) {
        for (const auto& renderable : frameSnapshot->renderables) {
            if (!renderable.generated || !usedGeometry.insert(renderable.generated).second) continue;
            auto [slot, created] = generatedMeshes_.try_emplace(renderable.generated);
            if (created) {
                const auto& geometry = *renderable.generated;
                slot->second = assetCatalog_.GetOrUploadMesh(geometry.vertices, std::vector<GLuint>(geometry.indices.begin(), geometry.indices.end()));
            }
        }
    }
    std::erase_if(generatedMeshes_, [&](const auto& entry) { return !usedGeometry.contains(entry.first); });
    generatedMeshCount_.store(static_cast<int>(generatedMeshes_.size()), std::memory_order_relaxed);

    // Objects that share a mesh, a material and a tint and need no per-object draw state are drawn together, once, with a list of
    // transforms. Their transforms are the snapshot's world transforms, which already carry the zone view, so a repeated object
    // is placed the same whether it is instanced or not. The grouping does not depend on the eye, so it is made once per frame.
    std::vector<engine::InstanceBatch> batches;
    std::vector<std::vector<float>> batchMatrices;
    if (frameSnapshot != nullptr) {
        std::vector<engine::InstanceCandidate> candidates;
        candidates.reserve(frameSnapshot->renderables.size());
        const auto channel = [](float value) { return static_cast<std::uint32_t>(juce::jlimit(0.0f, 1.0f, value) * 255.0f + 0.5f); };
        for (const auto& renderable : frameSnapshot->renderables) {
            engine::InstanceCandidate candidate;
            candidate.key.mesh = renderable.mesh.get();
            candidate.key.material = renderable.material.get();
            candidate.key.tint = (channel(renderable.tint.x) << 16) | (channel(renderable.tint.y) << 8) | channel(renderable.tint.z);
            // Blended objects are drawn one by one, sorted by distance, so they are never grouped.
            candidate.eligible = !renderable.generated && renderable.mesh && renderable.material && !IsBlendedDraw(renderable)
                && renderable.boneMatrices.empty()
                && renderable.parameterScalarOverrides.empty() && renderable.parameterColorOverrides.empty();
            candidates.push_back(candidate);
        }
        batches = engine::BuildInstanceBatches(candidates);
        batchMatrices.resize(batches.size());
        for (std::size_t b = 0; b < batches.size(); ++b) {
            if (!batches[b].instanced) continue;
            batchMatrices[b].reserve(batches[b].members.size() * 16);
            for (const auto member : batches[b].members) {
                const auto& matrix = frameSnapshot->renderables[member].worldTransform.mat;
                batchMatrices[b].insert(batchMatrices[b].end(), matrix, matrix + 16);
            }
        }
    }

    const auto levelColour = [](int level) {
        static const float colours[5][3] = {{0.20f, 0.80f, 0.30f}, {0.90f, 0.85f, 0.20f}, {0.95f, 0.50f, 0.15f}, {0.85f, 0.20f, 0.20f}, {0.70f, 0.30f, 0.85f}};
        return colours[juce::jlimit(0, 4, level)];
    };
    const auto chunkColour = [](std::uint32_t id) {
        const auto hue = static_cast<float>((id * 2654435761u) % 997u) / 997.0f;
        const auto c = juce::Colour::fromHSV(hue, 0.65f, 0.95f, 1.0f);
        return std::array<float, 3>{c.getFloatRed(), c.getFloatGreen(), c.getFloatBlue()};
    };
    // Draws one terrain mesh through the debug program for `mode`; returns false when the view is the ordinary material.
    const auto drawTerrainDebugMesh = [&](const Camera& eyeCamera, Mesh& mesh, const render::RenderableEntity& renderable,
                                          const render::TerrainDebugState& state) {
        using Mode = render::TerrainDebugMode;
        if (terrainDebugProgram_ == nullptr || state.mode == Mode::shaded) return false;
        const auto model = renderable.worldTransform;
        const auto normalMatrix = ExtractUpperLeft3x3(model);
        terrainDebugProgram_->use();
        terrainDebugProgram_->setUniformMat4("uModel", model.mat, 1, GL_FALSE);
        terrainDebugProgram_->setUniformMat4("uView", eyeCamera.ViewMatrix().mat, 1, GL_FALSE);
        terrainDebugProgram_->setUniformMat4("uProjection", eyeCamera.ProjectionMatrix().mat, 1, GL_FALSE);
        terrainDebugProgram_->setUniformMat3("uNormalMatrix", normalMatrix.data(), 1, GL_FALSE);
        terrainDebugProgram_->setUniform("uLightDirection", sunLightSnapshot.direction.x, sunLightSnapshot.direction.y, sunLightSnapshot.direction.z);
        int shaderMode = 2;
        float colour[3] = {0.7f, 0.7f, 0.7f};
        switch (state.mode) {
            case Mode::normals: shaderMode = 0; break;
            case Mode::materials: shaderMode = 1; break;
            case Mode::chunks: { const auto c = chunkColour(renderable.terrainId); colour[0] = c[0]; colour[1] = c[1]; colour[2] = c[2]; break; }
            case Mode::levelOfDetail: { const auto* c = levelColour(renderable.terrainLevel); colour[0] = c[0]; colour[1] = c[1]; colour[2] = c[2]; break; }
            case Mode::wireframe: { shaderMode = 3; const auto* c = levelColour(renderable.terrainLevel); colour[0] = c[0]; colour[1] = c[1]; colour[2] = c[2]; break; }
            case Mode::collision: colour[0] = colour[1] = colour[2] = 0.42f; break;
            default: break;
        }
        terrainDebugProgram_->setUniform("uMode", shaderMode);
        terrainDebugProgram_->setUniform("uColor", colour[0], colour[1], colour[2]);
        if (state.mode == Mode::wireframe) glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
        mesh.Draw();
        if (state.mode == Mode::wireframe) glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        return true;
    };

    // The lights this frame draws with: the editor's point lights and the scene's light entities, ranked by how much light
    // each can bring to the camera's surroundings (intensity over squared distance, zero once beyond its range), best first.
    std::vector<LocalLight> frameLights;
    {
        for (const auto& point : pointLightsSnapshot) {
            LocalLight light;
            light.position = point.position;
            light.color = point.color;
            light.intensity = point.intensity;
            frameLights.push_back(light);
        }
        if (frameSnapshot != nullptr)
            frameLights.insert(frameLights.end(), frameSnapshot->lights.begin(), frameSnapshot->lights.end());
        const auto eye = camera_.Position();
        const auto score = [&](const LocalLight& light) {
            const auto offset = light.position - eye;
            const float distance = offset.length();
            if (light.range > 0.0f && distance > light.range * 2.0f) return 0.0f;   // its light cannot reach anything near the camera
            return light.intensity / std::max(1.0f, distance * distance);
        };
        std::stable_sort(frameLights.begin(), frameLights.end(), [&](const LocalLight& a, const LocalLight& b) { return score(a) > score(b); });
        while (!frameLights.empty() && score(frameLights.back()) <= 0.0f) frameLights.pop_back();
        if (frameLights.size() > static_cast<std::size_t>(kMaxLocalLights)) frameLights.resize(kMaxLocalLights);
        drawnLights_.store(static_cast<int>(frameLights.size()), std::memory_order_relaxed);
        sceneLights_.store(frameSnapshot != nullptr ? static_cast<int>(frameSnapshot->lights.size()) : 0, std::memory_order_relaxed);
    }

    // Shadow casters: every opaque or masked object, drawn as depth from a light. Masked ones cut their holes in the shadow.
    ShadowRenderer::Frame shadowFrame;
    int shadowCastersCulled = 0;
    // Everything the casters' depth depends on besides the light (which objects, where, with which cutout), so a shadow map whose
    // light matrix and casters are unchanged is kept from the last frame (ShadowRenderer). Includes bones and particle meshes.
    std::uint64_t casterSignature = 0;
    if (frameSnapshot != nullptr) {
        std::uint64_t h = 1469598103934665603ull;
        bool animated = false;
        const auto mix = [&h](const void* data, std::size_t size) {
            const auto* bytes = static_cast<const unsigned char*>(data);
            std::size_t i = 0;
            for (; i + 8 <= size; i += 8) { std::uint64_t word; std::memcpy(&word, bytes + i, 8); h = (h ^ word) * 1099511628211ull; h ^= h >> 29; }
            for (; i < size; ++i) h = (h ^ bytes[i]) * 1099511628211ull;
        };
        for (const auto& batch : batches) {
            for (const auto member : batch.members) {
                const auto& renderable = frameSnapshot->renderables[member];
                if (!renderable.material || renderable.overlay || IsBlendedDraw(renderable)) continue;
                const void* meshKey = renderable.generated ? static_cast<const void*>(generatedMeshes_.at(renderable.generated).get()) : static_cast<const void*>(renderable.mesh.get());
                const void* materialKey = renderable.material.get();
                mix(&meshKey, sizeof(meshKey));
                mix(&materialKey, sizeof(materialKey));
                const auto cutoff = renderable.material->alphaCutoff;
                const auto blend = static_cast<int>(renderable.material->blendMode);
                mix(&cutoff, sizeof(cutoff));
                mix(&blend, sizeof(blend));
                mix(renderable.worldTransform.mat, sizeof(float) * 16);
                if (!renderable.boneMatrices.empty()) animated = true;   // skinned casters (bones, body morph) change per frame: never reuse
            }
        }
        for (std::size_t m = 0; m < shadowMeshCount; ++m) {
            const auto& instances = particleMeshes[m];
            mix(&instances.count, sizeof(instances.count));
            if (instances.count > 0) mix(instances.matrices.data(), instances.matrices.size() * sizeof(float));
        }
        casterSignature = animated ? 0 : (h == 0 ? 1 : h);
    }
    const auto drawCasters = [&](const ShadowRenderer::DepthPass& pass) {
        int draws = 0;
        if (frameSnapshot == nullptr) return draws;
        // The light's frustum: a caster wholly outside it cannot put depth in this map (the same test the clip stage would make).
        std::array<std::array<float, 4>, 6> planes{};
        {
            const auto& m = pass.viewProjection;
            const auto row = [&](int i) { return std::array<float, 4>{ m[static_cast<std::size_t>(i)], m[static_cast<std::size_t>(4 + i)], m[static_cast<std::size_t>(8 + i)], m[static_cast<std::size_t>(12 + i)] }; };
            const auto r0 = row(0), r1 = row(1), r2 = row(2), r3 = row(3);
            for (int k = 0; k < 4; ++k) {
                planes[0][static_cast<std::size_t>(k)] = r3[static_cast<std::size_t>(k)] + r0[static_cast<std::size_t>(k)];
                planes[1][static_cast<std::size_t>(k)] = r3[static_cast<std::size_t>(k)] - r0[static_cast<std::size_t>(k)];
                planes[2][static_cast<std::size_t>(k)] = r3[static_cast<std::size_t>(k)] + r1[static_cast<std::size_t>(k)];
                planes[3][static_cast<std::size_t>(k)] = r3[static_cast<std::size_t>(k)] - r1[static_cast<std::size_t>(k)];
                planes[4][static_cast<std::size_t>(k)] = r3[static_cast<std::size_t>(k)] + r2[static_cast<std::size_t>(k)];
                planes[5][static_cast<std::size_t>(k)] = r3[static_cast<std::size_t>(k)] - r2[static_cast<std::size_t>(k)];
            }
            for (auto& plane : planes) {
                const float length = std::sqrt(plane[0] * plane[0] + plane[1] * plane[1] + plane[2] * plane[2]);
                if (length > 0.0f) for (auto& v : plane) v /= length;
            }
        }
        const auto castsIntoView = [&](const auto& renderable, const Mesh& mesh) {
            if (!renderable.boneMatrices.empty() || mesh.VertexCount() == 0) return true;   // animated bounds are not known
            const auto& bounds = mesh.bounds();
            const float cx = 0.5f * (bounds.minimum.x + bounds.maximum.x), cy = 0.5f * (bounds.minimum.y + bounds.maximum.y), cz = 0.5f * (bounds.minimum.z + bounds.maximum.z);
            const float dx = bounds.maximum.x - bounds.minimum.x, dy = bounds.maximum.y - bounds.minimum.y, dz = bounds.maximum.z - bounds.minimum.z;
            const auto* t = renderable.worldTransform.mat;
            const float wx = t[0] * cx + t[4] * cy + t[8] * cz + t[12], wy = t[1] * cx + t[5] * cy + t[9] * cz + t[13], wz = t[2] * cx + t[6] * cy + t[10] * cz + t[14];
            const auto axis = [&](int c) { return std::sqrt(t[c] * t[c] + t[c + 1] * t[c + 1] + t[c + 2] * t[c + 2]); };
            const float radius = 0.5f * std::sqrt(dx * dx + dy * dy + dz * dz) * std::max({ axis(0), axis(4), axis(8) });
            for (const auto& plane : planes)
                if (plane[0] * wx + plane[1] * wy + plane[2] * wz + plane[3] < -radius) return false;
            return true;
        };
        std::vector<float> visibleMatrices;
        for (std::size_t batchIndex = 0; batchIndex < batches.size(); ++batchIndex) {
            const auto& batch = batches[batchIndex];
            const auto& renderable = frameSnapshot->renderables[batch.members.front()];
            if (!renderable.material || renderable.overlay || IsBlendedDraw(renderable)) continue;
            auto* mesh = renderable.generated ? generatedMeshes_.at(renderable.generated).get() : renderable.mesh.get();
            if (mesh == nullptr) continue;
            const float* drawMatrices = batch.instanced ? batchMatrices[batchIndex].data() : nullptr;
            std::size_t drawCount = batch.members.size();
            if (batch.instanced) {
                visibleMatrices.clear();
                for (std::size_t i = 0; i < batch.members.size(); ++i)
                    if (castsIntoView(frameSnapshot->renderables[batch.members[i]], *mesh))
                        visibleMatrices.insert(visibleMatrices.end(), batchMatrices[batchIndex].begin() + static_cast<std::ptrdiff_t>(i * 16), batchMatrices[batchIndex].begin() + static_cast<std::ptrdiff_t>(i * 16 + 16));
                drawCount = visibleMatrices.size() / 16;
                if (drawCount == 0) { ++shadowCastersCulled; continue; }
                if (drawCount != batch.members.size()) drawMatrices = visibleMatrices.data();
            } else if (!castsIntoView(renderable, *mesh)) { ++shadowCastersCulled; continue; }
            const auto& material = *renderable.material;
            const bool masked = material.blendMode == BlendMode::masked;
            const bool textured = masked && material.albedoTexture != nullptr && material.albedoTexture->IsValid();
            const bool skinned = !renderable.boneMatrices.empty();
            auto* program = pass.program(skinned, masked, textured);
            if (program == nullptr) return draws;
            program->use();
            program->setUniformMat4("uLightViewProjection", pass.viewProjection.data(), 1, GL_FALSE);
            if (pass.isPoint) {
                program->setUniform("uLightPos", pass.lightPos.x, pass.lightPos.y, pass.lightPos.z);
                program->setUniform("uLightFar", pass.lightFar);
            }
            program->setUniformMat4("uModel", renderable.worldTransform.mat, 1, GL_FALSE);
            program->setUniform("uInstanced", batch.instanced ? 1 : 0);
            if (masked) program->setUniform("uAlphaCutoff", juce::jlimit(0.0f, 1.0f, material.alphaCutoff));
            if (textured) {
                material.albedoTexture->Bind(0);
                program->setUniform("uAlbedoTexture", 0);
            }
            if (skinned) {
                bindHumanMorph(*program, renderable);
                const int boneCount = juce::jmin(static_cast<int>(renderable.boneMatrices.size()), kMaxBones);
                for (int b = 0; b < boneCount; ++b)
                    program->setUniformMat4(("uBoneMatrices[" + juce::String(b) + "]").toRawUTF8(),
                                            renderable.boneMatrices[static_cast<std::size_t>(b)].mat, 1, GL_FALSE);
            }
            if (batch.instanced) mesh->DrawInstanced(drawMatrices, drawCount);
            else mesh->Draw();
            ++draws;
        }
        // Mesh particles cast like the rest (opaque materials only).
        for (std::size_t m = 0; m < shadowMeshCount; ++m) {
            const auto& instances = particleMeshes[m];
            if (!instances.material || !instances.mesh || instances.material->IsBlended()) continue;
            auto* program = pass.program(false, false, false);
            if (program == nullptr) return draws;
            program->use();
            program->setUniformMat4("uLightViewProjection", pass.viewProjection.data(), 1, GL_FALSE);
            if (pass.isPoint) {
                program->setUniform("uLightPos", pass.lightPos.x, pass.lightPos.y, pass.lightPos.z);
                program->setUniform("uLightFar", pass.lightFar);
            }
            program->setUniform("uInstanced", 1);
            instances.mesh->DrawInstanced(instances.matrices.data(), instances.count);
            ++draws;
        }
        return draws;
    };

    auto drawMeshes = [&](const Camera& eyeCamera, const juce::Vector3D<float>& eyePosition) {
    if (frameSnapshot == nullptr) return; // Nothing published yet (first frame at startup).
    // Texture streaming: half the target's height in pixels times the projection's focal scale turns an object's size over its
    // distance into the pixels it covers.
    GLint viewportBox[4] = { 0, 0, 0, 0 };
    glGetIntegerv(GL_VIEWPORT, viewportBox);
    const float pixelsPerUnitAtOne = 0.5f * static_cast<float>(viewportBox[3]) * eyeCamera.ProjectionMatrix().mat[5];
    const auto passStart = std::chrono::steady_clock::now();
    int drawCalls = 0, instancedDraws = 0, drawnObjects = 0;
    // One draw of a renderable, alone or instanced over `matrices` (16 floats each): shared by the opaque and blended passes
    // and by mesh particles.
    // The lighting, shadow, fog and output uniforms every lit shader takes: the mesh pass and decals.
    const auto applyLighting = [&](juce::OpenGLShaderProgram& program) {
        program.setUniform("uFogColor", fogColour[0], fogColour[1], fogColour[2]);
        program.setUniform("uFogDensity", fogDensity);
        applyMedium(program);
        program.setUniform("uEnvironmentAmbient", environmentAmbient);
        program.setUniform("uSunLight.direction", sunLightSnapshot.direction.x, sunLightSnapshot.direction.y,
                           sunLightSnapshot.direction.z);
        program.setUniform("uSunLight.color", sunLightSnapshot.color.x, sunLightSnapshot.color.y, sunLightSnapshot.color.z);
        program.setUniform("uSunLight.intensity", sunLightSnapshot.intensity);
        const int lightCount = static_cast<int>(frameLights.size());
        for (int lightIndex = 0; lightIndex < lightCount; ++lightIndex) {
            const auto& light = frameLights[static_cast<std::size_t>(lightIndex)];
            const auto& names = LightUniformNames(lightIndex);
            program.setUniform(names[0].toRawUTF8(), light.position.x, light.position.y, light.position.z);
            program.setUniform(names[1].toRawUTF8(), light.direction.x, light.direction.y, light.direction.z);
            program.setUniform(names[2].toRawUTF8(), light.color.x, light.color.y, light.color.z);
            program.setUniform(names[3].toRawUTF8(), light.intensity);
            program.setUniform(names[4].toRawUTF8(), light.range);
            program.setUniform(names[5].toRawUTF8(), light.cosInner);
            program.setUniform(names[6].toRawUTF8(), light.cosOuter);
            program.setUniform(names[7].toRawUTF8(), light.shadowIndex);
        }
        shadowRenderer_.Bind(program, shadowFrame, eyeCamera);
        const float skyExp = skyExposure_.load(std::memory_order_relaxed);
        program.setUniform("uSkyExposure", skyExp);
        program.setUniform("uSkyExposureActive", skyExp < 0.999f ? 1 : 0);
        program.setUniform("uHdrOutput", postActive ? 1 : 0);
        program.setUniform("uLightCount", lightCount);
    };
    const auto drawRenderable = [&](const render::RenderableEntity& renderable, bool instanced, const float* matrices, std::size_t count) {
        auto* mesh = renderable.generated ? generatedMeshes_.at(renderable.generated).get() : renderable.mesh.get();
        if (!mesh || !renderable.material) return;
        if (renderable.overlay) return;   // collision overlays are drawn after the pass, over the surfaces
        if (renderable.terrainLevel >= 0 && frameSnapshot->terrainDebug && drawTerrainDebugMesh(eyeCamera, *mesh, renderable, *frameSnapshot->terrainDebug)) {
            ++drawCalls;
            ++drawnObjects;
            return;
        }

        auto* program = renderable.material->Resolve(*shaderComposer_, openGLContext_, !renderable.boneMatrices.empty());
        if (program == nullptr) {
            return;
        }

        const auto& model = renderable.worldTransform;
        const auto normalMatrix = ExtractUpperLeft3x3(model);

        program->use();
        mesh->BindLayerPalette(*program);
        const bool terrainSkyAlpha = renderable.generated
            && renderable.material->blendMode == BlendMode::opaque
            && renderable.opacity >= 1.0f;
        program->setUniform("uSkyOcclusionFromAlpha", terrainSkyAlpha ? 1 : 0);
        program->setUniformMat4("uModel", model.mat, 1, GL_FALSE);
        program->setUniform("uInstanced", instanced ? 1 : 0);
        program->setUniformMat4("uView", eyeCamera.ViewMatrix().mat, 1, GL_FALSE);
        program->setUniformMat4("uProjection", eyeCamera.ProjectionMatrix().mat, 1, GL_FALSE);
        program->setUniformMat3("uNormalMatrix", normalMatrix.data(), 1, GL_FALSE);
        program->setUniform("uCameraPos", eyePosition.x, eyePosition.y, eyePosition.z);
        // Backs the compiled-material path's Time node and Panner/Rotator's
        // animation (material_host.frag's uTime) -- a host/lighting-level
        // uniform set unconditionally here, the same way uCameraPos is,
        // rather than something ApplyUniforms() deals with (that's skipped
        // entirely for the compiled path, see Material.h).
        program->setUniform("uTime", static_cast<float>(lastFrameTimeSeconds_));
        program->setUniform("uWave", renderable.wave[0], renderable.wave[1], renderable.wave[2],
                            static_cast<float>(std::fmod(lastFrameTimeSeconds_, 3600.0)));

        // Selection highlight and any runtime Tint were already resolved
        // into renderable.tint at snapshot-build time.
        renderable.material->ApplyUniforms(*program, renderable.tint);
        if (renderable.opacity < 1.0f)   // an instance fade multiplies the material's own opacity
            program->setUniform("uOpacity", (renderable.material->IsBlended() ? juce::jlimit(0.0f, 1.0f, renderable.material->opacity) : 1.0f) * renderable.opacity);

        // Compiled material graph parameters (Scalar/Vector Parameter
        // nodes) -- renderable.parameter*Overrides (baked from this
        // entity's MaterialParameterOverrides at snapshot-build time) win
        // over the Material's shared current value, same shared-vs-per-
        // instance split as tint above. Harmless no-op for the fixed
        // pbr_lit path or any material with no parameters: an empty map
        // just skips the loop, and setUniform on a name the active
        // program doesn't declare is a silent no-op (GL ignores uniform
        // location -1), same as uTime already relies on.
        for (const auto& [name, value] : renderable.material->parameterFloatValues) {
            float resolved = value;
            if (const auto it = renderable.parameterScalarOverrides.find(name);
                it != renderable.parameterScalarOverrides.end())
                resolved = it->second;
            program->setUniform(("uMaterial_" + name).c_str(), resolved);
        }
        for (const auto& [name, value] : renderable.material->parameterColorValues) {
            auto resolved = value;
            if (const auto it = renderable.parameterColorOverrides.find(name);
                it != renderable.parameterColorOverrides.end())
                resolved = it->second;
            program->setUniform(("uMaterial_" + name).c_str(), resolved.x, resolved.y, resolved.z);
        }

        // Compiled material graph textures (Texture Sample nodes) -- bound
        // fresh every frame, same "just push it, GL ignores an unused
        // uniform location" tolerance as the parameter loops above.
        // Starts at texture unit 0: ApplyUniforms() above only ever binds
        // a texture (unit 0) for the FIXED path, returning early as a
        // no-op for a compiled material, so this never collides with it.
        int materialTextureUnit = 0;
        float screenPixels = 0.0f;
        if (!renderable.material->textureBindings.empty()) {
            const float* m = instanced && matrices != nullptr ? matrices : model.mat;
            const auto& b = mesh->bounds();
            const juce::Vector3D<float> c = (b.minimum + b.maximum) * 0.5f;
            const juce::Vector3D<float> centre(m[0] * c.x + m[4] * c.y + m[8] * c.z + m[12], m[1] * c.x + m[5] * c.y + m[9] * c.z + m[13],
                                               m[2] * c.x + m[6] * c.y + m[10] * c.z + m[14]);
            const float scaleOf = std::max({ juce::Vector3D<float>(m[0], m[1], m[2]).length(), juce::Vector3D<float>(m[4], m[5], m[6]).length(),
                                             juce::Vector3D<float>(m[8], m[9], m[10]).length() });
            const float extent = (b.maximum - b.minimum).length() * scaleOf;
            const float distance = std::max(0.05f, (centre - eyePosition).length() - extent * 0.5f);
            screenPixels = extent / distance * pixelsPerUnitAtOne;
        }
        for (const auto& [uniformName, texture] : renderable.material->textureBindings) {
            if (texture == nullptr) continue;
            texture->RequestScreenSize(screenPixels);
            texture->Bind(static_cast<unsigned int>(materialTextureUnit));
            program->setUniform(uniformName.c_str(), materialTextureUnit);
            ++materialTextureUnit;
        }
        for (const auto& [uniformName, layerSet] : renderable.material->layerBindings) {
            if (layerSet == nullptr || !layerSet->IsValid()) continue;
            layerSet->Bind(static_cast<unsigned int>(materialTextureUnit));
            program->setUniform(uniformName.c_str(), materialTextureUnit);
            ++materialTextureUnit;
        }

        applyLighting(*program);

        // AI5/AI7: bone matrix palette was already sampled/blended/skinned
        // this update tick by PublishFrameSnapshot() -- just upload it.
        if (!renderable.boneMatrices.empty()) bindHumanMorph(*program, renderable);
        const int boneCount = juce::jmin(static_cast<int>(renderable.boneMatrices.size()), kMaxBones);
        for (int b = 0; b < boneCount; ++b) {
            const juce::String uniformName = "uBoneMatrices[" + juce::String(b) + "]";
            program->setUniformMat4(uniformName.toRawUTF8(), renderable.boneMatrices[static_cast<std::size_t>(b)].mat,
                                     1, GL_FALSE);
        }

        if (instanced) {
            mesh->DrawInstanced(matrices, count);
            ++instancedDraws;
            drawnObjects += static_cast<int>(count);
        } else {
            if (renderable.twoSided) glDisable(GL_CULL_FACE);
            mesh->Draw();
            if (renderable.twoSided) glEnable(GL_CULL_FACE);
            ++drawnObjects;
        }
        ++drawCalls;
    };
    const auto drawBatch = [&](std::size_t batchIndex) {
        const auto& batch = batches[batchIndex];
        drawRenderable(frameSnapshot->renderables[batch.members.front()], batch.instanced,
                       batch.instanced ? batchMatrices[batchIndex].data() : nullptr, batch.members.size());
    };

    // Opaque and masked surfaces first, with depth writes; masked ones cut their holes in the shader.
    std::vector<std::pair<float, std::size_t>> blended;
    for (std::size_t batchIndex = 0; batchIndex < batches.size(); ++batchIndex) {
        const auto& renderable = frameSnapshot->renderables[batches[batchIndex].members.front()];
        if (IsBlendedDraw(renderable)) {
            const auto* m = renderable.worldTransform.mat;
            const float dx = m[12] - eyePosition.x, dy = m[13] - eyePosition.y, dz = m[14] - eyePosition.z;
            blended.emplace_back(dx * dx + dy * dy + dz * dz, batchIndex);
            continue;
        }
        drawBatch(batchIndex);
    }
    // Mesh particles: lit and shadowed like any instanced object.
    for (std::size_t i = 0; i < particleMeshes.size(); ++i)
        drawRenderable(particleMeshRenderables[i], true, particleMeshes[i].matrices.data(), particleMeshes[i].count);
    // Decals, on the opaque surfaces (they read a copy of the depth so far), before anything blended.
    if (postActive && !frameSnapshot->decals.empty()) {
        GLint viewportBox[4] = {};
        glGetIntegerv(GL_VIEWPORT, viewportBox);
        const auto sceneDepth = postProcessor_.CopyDepth();
        decalsDrawn += decalRenderer_.Draw(*shaderComposer_, openGLContext_, frameSnapshot->decals,
                                           DecalRenderer::DrawContext{ eyeCamera, eyePosition, sceneDepth, viewportBox[2], viewportBox[3], applyLighting });
    }
    // Then translucent and additive surfaces, farthest first, tested against the opaque depth but not writing it, so nearer
    // glass never hides farther glass. A blended object is never instanced (see the batch grouping), so each sorts on its own.
    if (!blended.empty()) {
        std::sort(blended.begin(), blended.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        glEnable(GL_BLEND);
        glDepthMask(GL_FALSE);
        for (const auto& [distance, batchIndex] : blended) {
            const auto mode = frameSnapshot->renderables[batches[batchIndex].members.front()].material->blendMode;
            if (mode == BlendMode::additive) glBlendFunc(GL_SRC_ALPHA, GL_ONE);
            else glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            drawBatch(batchIndex);
        }
        glDepthMask(GL_TRUE);
        glDisable(GL_BLEND);
        translucentDraws_.store(static_cast<int>(blended.size()), std::memory_order_relaxed);
    } else {
        translucentDraws_.store(0, std::memory_order_relaxed);
    }
    // Particle sprites last: blended over everything, tested against depth.
    particleSystem_.DrawSprites(*shaderComposer_, openGLContext_,
                                ParticleSystem::DrawContext{ eyeCamera, eyePosition, postActive,
                                                             { fogColour[0], fogColour[1], fogColour[2] }, fogDensity, applyMedium });
    drawCalls_.store(drawCalls, std::memory_order_relaxed);
    instancedDraws_.store(instancedDraws, std::memory_order_relaxed);
    drawnObjects_.store(drawnObjects, std::memory_order_relaxed);
    meshPassMicros_.store(static_cast<int>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - passStart).count()),
                          std::memory_order_relaxed);
    };

    std::shared_ptr<const std::vector<gameui::WorldPanel>> uiPanels;
    {
        std::lock_guard lock(snapshotMutex_);
        uiPanels=gameUiPanels_;
    }
    const auto drawUi=[&] {
        if (uiPanels) gameUiRenderer_.draw(openGLContext_,camera_,*uiPanels);
        gameUiTextureCount_.store(gameUiRenderer_.worldTextures(),std::memory_order_relaxed);
    };
    // The sky is drawn first, behind everything, from the view ray of each pixel.
    const auto drawSky = [&](const Camera& eyeCamera) {
        if (!environmentSnapshot.enabled || skyProgram_ == nullptr || skyVertexArray_ == 0) return;
        const auto view = eyeCamera.ViewMatrix(), projection = eyeCamera.ProjectionMatrix();
        glDisable(GL_DEPTH_TEST);
        skyProgram_->use();
        skyProgram_->setUniformMat4("uView", view.mat, 1, GL_FALSE);
        skyProgram_->setUniformMat4("uProjection", projection.mat, 1, GL_FALSE);
        const auto position = eyeCamera.Position();
        skyProgram_->setUniform("uCameraPos", position.x, position.y, position.z);
        skyProgram_->setUniform("uZenith", look.zenith[0], look.zenith[1], look.zenith[2]);
        skyProgram_->setUniform("uHorizon", look.horizon[0], look.horizon[1], look.horizon[2]);
        skyProgram_->setUniform("uSunDirection", look.sunDirection[0], look.sunDirection[1], look.sunDirection[2]);
        skyProgram_->setUniform("uSunColor", look.sunColor[0], look.sunColor[1], look.sunColor[2]);
        skyProgram_->setUniform("uSunIntensity", look.sunIntensity);
        skyProgram_->setUniform("uHdrOutput", postActive ? 1 : 0);
        applyMedium(*skyProgram_);
        skyProgram_->setUniform("uCloudCover", cloudCover_.load(std::memory_order_relaxed));
        glBindVertexArray(skyVertexArray_);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindVertexArray(0);
        glEnable(GL_DEPTH_TEST);
    };
    renderLaps.Lap("scene preparation (snapshot, lights, particles, decals)", "render"); diagnostics::RenderDiagnostics::Instance().Lap("scene preparation (snapshot, lights, particles, decals)");
    {
        ShadowRenderer::Settings shadowSettings;
        {
            const juce::ScopedLock lock(stateLock_);
            shadowSettings = shadowSettings_;
        }
        shadowFrame = shadowRenderer_.Render(*shaderComposer_, openGLContext_, shadowSettings, parallelView ? shadowFitCamera : camera_, sunLightSnapshot.direction,
                                             sunLightSnapshot.intensity, frameLights, drawCasters, casterSignature);
        if (diagnostics::RenderDiagnostics::Enabled()) {
            static int shadowEventCounter = 0;
            // Every redraw is recorded (that is what an invalidation test looks for); reuse frames only 1 in 60.
            if (shadowFrame.layersDrawn > 0 || ++shadowEventCounter % 60 == 0)
                diagnostics::RenderDiagnostics::Instance().Event("shadow-cache", { { "layersDrawn", shadowFrame.layersDrawn }, { "layersReused", shadowFrame.layersReused },
                                                                                  { "casterDraws", shadowFrame.casterDraws }, { "castersCulled", shadowCastersCulled } });
        }
        shadowMicros_.store(static_cast<int>(shadowFrame.milliseconds * 1000.0f), std::memory_order_relaxed);
        shadowCasterDraws_.store(shadowFrame.casterDraws, std::memory_order_relaxed);
        spotShadows_.store(shadowFrame.spotCount, std::memory_order_relaxed);
        sunShadows_.store(shadowFrame.sun ? 1 : 0, std::memory_order_relaxed);
    }
    renderLaps.Lap("shadows", "render"); diagnostics::RenderDiagnostics::Instance().Lap("shadows");
    if (!parallelView) drawSky(camera_);   // a parallel view has no sky: every pixel would look the same way
    drawMeshes(camera_, parallelView ? shadingEye : camera_.Position());
    renderLaps.Lap("sky and meshes (animation, skinning, draws)", "render"); diagnostics::RenderDiagnostics::Instance().Lap("sky and meshes (animation, skinning, draws)");
    endPost(mainTarget);
    renderLaps.Lap("post-processing", "render"); diagnostics::RenderDiagnostics::Instance().Lap("post-processing");
    // Terrain inspection overlays: collision geometry over the surface, then chunk bounds and the brush cursor as lines.
    if (frameSnapshot != nullptr && frameSnapshot->terrainDebug && terrainDebugProgram_ != nullptr) {
        const auto& debug = *frameSnapshot->terrainDebug;
        terrainDebugProgram_->use();
        terrainDebugProgram_->setUniformMat4("uView", camera_.ViewMatrix().mat, 1, GL_FALSE);
        terrainDebugProgram_->setUniformMat4("uProjection", camera_.ProjectionMatrix().mat, 1, GL_FALSE);
        terrainDebugProgram_->setUniform("uMode", 3);
        terrainDebugProgram_->setUniform("uColor", 0.15f, 0.95f, 0.45f);
        glEnable(GL_POLYGON_OFFSET_LINE);
        glPolygonOffset(-1.0f, -1.0f);
        glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
        for (const auto& renderable : frameSnapshot->renderables) {
            if (!renderable.overlay || !renderable.generated) continue;
            const auto found = generatedMeshes_.find(renderable.generated);
            if (found == generatedMeshes_.end()) continue;
            const auto model = renderable.worldTransform;
            const auto normalMatrix = ExtractUpperLeft3x3(model);
            terrainDebugProgram_->setUniformMat4("uModel", model.mat, 1, GL_FALSE);
            terrainDebugProgram_->setUniformMat3("uNormalMatrix", normalMatrix.data(), 1, GL_FALSE);
            found->second->Draw();
        }
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        glDisable(GL_POLYGON_OFFSET_LINE);
        if (!debug.lines.empty() && gridProgram_ != nullptr) {
            std::map<std::array<float, 3>, std::vector<float>> byColour;
            for (const auto& line : debug.lines) {
                auto& vertices = byColour[{line.rgb[0], line.rgb[1], line.rgb[2]}];
                vertices.insert(vertices.end(), {line.a[0], line.a[1], line.a[2], line.b[0], line.b[1], line.b[2]});
            }
            gridProgram_->use();
            gridProgram_->setUniformMat4("uView", camera_.ViewMatrix().mat, 1, GL_FALSE);
            gridProgram_->setUniformMat4("uProjection", camera_.ProjectionMatrix().mat, 1, GL_FALSE);
            gridProgram_->setUniform("uAlpha", 1.0f);
            for (const auto& [colour, vertices] : byColour) {
                terrainLineBuffer_.Upload(GL_ARRAY_BUFFER, vertices.data(), vertices.size() * sizeof(float), GL_DYNAMIC_DRAW);
                terrainLineArray_.Bind();
                terrainLineBuffer_.Bind(GL_ARRAY_BUFFER);
                terrainLineArray_.SetAttribute(0, 3, 3 * sizeof(float), 0);
                gridProgram_->setUniform("uColor", colour[0], colour[1], colour[2]);
                glDrawArrays(GL_LINES, 0, static_cast<GLsizei>(vertices.size() / 3));
                gl::VertexArray::Unbind();
            }
        }
    }
    drawUi();
    if (!gameplay) drawVREditorCart(camera_);
    drawVRWands(camera_);
    if (!gameplay || !vrFrameActive) drawVRTransformGizmo(camera_);

    if (vrFrameActive) {
        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(vrFrame_.rightEye.renderTarget));
        glViewport(0, 0, static_cast<GLsizei>(vrFrame_.rightEye.renderWidth),
                   static_cast<GLsizei>(vrFrame_.rightEye.renderHeight));
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        ConfigureVRCamera(camera_, vrFrame_.rightEye, gameplay ? rigPosition : vrRigPosition_, gameplay ? rigYaw : vrRigYaw_, gameplay ? 0.0f : vrRigPitch_);
        const auto rightTarget = static_cast<unsigned int>(vrFrame_.rightEye.renderTarget);
        beginPost(1, rightTarget, static_cast<int>(vrFrame_.rightEye.renderWidth), static_cast<int>(vrFrame_.rightEye.renderHeight));
        drawGrid();
        drawSky(camera_);
        drawMeshes(camera_, camera_.Position());
        endPost(rightTarget);
        drawUi();
        if (!gameplay) drawVREditorCart(camera_);
        drawVRWands(camera_);
        if (!gameplay) drawVRTransformGizmo(camera_);
    }

    if (measureGpu) { glEndQuery(GL_TIME_ELAPSED); vrGpuPending_=true; }
    postMicros_.store(postActive ? static_cast<int>(postMilliseconds * 1000.0f) : -1, std::memory_order_relaxed);
    postAmbientOcclusion_.store(postActive && postProcessor_.LastAmbientOcclusion() ? 1 : 0, std::memory_order_relaxed);
    postBloomLevels_.store(postActive ? postProcessor_.LastBloomLevels() : 0, std::memory_order_relaxed);
    decalsDrawn_.store(decalsDrawn, std::memory_order_relaxed);
    if (vrFrameActive && gameplay && settings.mirror!=engine::vr::Mirror::off) {
        const auto& eye=settings.mirror==engine::vr::Mirror::left ? vrFrame_.leftEye : vrFrame_.rightEye;
        const auto width=juce::roundToInt(scale*renderSurfaceHost_.getWidth());
        const auto height=juce::roundToInt(scale*renderSurfaceHost_.getHeight());
        glBindFramebuffer(GL_READ_FRAMEBUFFER,static_cast<GLuint>(eye.renderTarget));
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER,openGLContext_.getFrameBufferID());
        glBlitFramebuffer(0,0,eye.renderWidth,eye.renderHeight,0,0,width,height,GL_COLOR_BUFFER_BIT,GL_LINEAR);
    }
    glBindFramebuffer(GL_FRAMEBUFFER,openGLContext_.getFrameBufferID());
    if (vrFrameActive && gameplay && settings.mirror==engine::vr::Mirror::off) glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    LogGLErrors("draw");
    {
        std::function<void(juce::Image)> capture;
        {
            std::lock_guard lock(captureMutex_);
            capture = std::move(captureRequest_);
            captureRequest_ = nullptr;
        }
        if (capture) {
            const auto width = juce::roundToInt(scale * renderSurfaceHost_.getWidth());
            const auto height = juce::roundToInt(scale * renderSurfaceHost_.getHeight());
            std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            {
                diagnostics::RenderDiagnostics::ScopedBlock block("glReadPixels (frame capture, synchronous)", 0.0);
                glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            }
            juce::Image image(juce::Image::ARGB, width, height, false);
            juce::Image::BitmapData data(image, juce::Image::BitmapData::writeOnly);
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x) {
                    const auto* p = &pixels[(static_cast<std::size_t>(height - 1 - y) * width + x) * 4];
                    data.setPixelColour(x, y, juce::Colour(p[0], p[1], p[2], static_cast<std::uint8_t>(255)));
                }
            capture(std::move(image));
        }
    }
    std::int64_t submitTime=0;
    if (vrBegun) {
        const auto submitStart=Clock::now();
        openXRProvider_->submitFrame(vrFrame_);
        submitTime=us(submitStart);
    }
    publish(submitTime,gpuMicros,vrFrameActive);
    assetCatalog_.Streamer().Update();   // texture streaming: what this frame's draws asked for
    if (openXRProvider_ && state==engine::vr::SessionState::lost) {
        openXRProvider_->shutdown();
        openXRProvider_.reset();
        nextOpenXRRetrySeconds_=nowSeconds+2.0;
    }
}

void ViewportComponent::tryInitializeOpenXR()
{
    bool seated=false;
    {
        std::lock_guard lock(vrGameplayMutex_);
        seated=vrGameplay_.requested && vrGameplay_.settings.seated;
    }
    if (openXRProvider_ != nullptr)
        return;

    const double nowSeconds = juce::Time::getMillisecondCounterHiRes() / 1000.0;
    if (nowSeconds < nextOpenXRRetrySeconds_)
        return;

    const auto timeout = static_cast<double>(headsetTimeoutSeconds_.load());
    const auto setError = [this](const std::string& runtime, const std::string& error) {
        std::lock_guard lock(vrGameplayMutex_);
        if (!runtime.empty()) vrGameplay_.latest.runtime = runtime;
        vrGameplay_.latest.error = error;
    };
    if (!openXRProbe_) {
        // A failed system lookup is normal while a Quest headset or Link is asleep. Limit retries to one deliberate
        // attempt every five seconds, and never wait for the answer on this thread.
        nextOpenXRRetrySeconds_ = nowSeconds + 5.0;
        openXRProbe_ = std::make_shared<OpenXRProbe>();
        openXRProbe_->provider = std::make_unique<vr::OpenXRProvider>();
        openXRProbeStartedSeconds_ = nowSeconds;
        openXRProbeTimedOut_ = false;
        juce::Logger::writeToLog("[vr] Looking for an OpenXR headset (timeout " + juce::String(timeout, 0) + " s, off the render thread).");
        std::thread([probe = openXRProbe_] {
            probe->ok = probe->provider->initialize();
            probe->done.store(true, std::memory_order_release);
        }).detach();
        return;
    }
    if (!openXRProbe_->done.load(std::memory_order_acquire)) {
        if (!openXRProbeTimedOut_ && nowSeconds - openXRProbeStartedSeconds_ >= timeout) {
            openXRProbeTimedOut_ = true;
            setError({}, "No headset answered within " + std::to_string(static_cast<int>(timeout))
                + " seconds. Continuing on the desktop; the headset will be used if it appears.");
            juce::Logger::writeToLog("[vr] No answer from the OpenXR runtime after " + juce::String(timeout, 0)
                + " s; continuing on the desktop while the lookup is still pending.");
        }
        return;
    }
    auto probe = std::move(openXRProbe_);
    openXRProbe_.reset();
    const auto lookupSeconds = nowSeconds - openXRProbeStartedSeconds_;
    auto provider = std::move(probe->provider);
    if (!probe->ok) {
        setError(provider->runtimeName(), provider->diagnostic());
        juce::Logger::writeToLog("[vr] OpenXR lookup finished in " + juce::String(lookupSeconds, 1) + " s without a headset: "
            + juce::String(provider->diagnostic()) + " Will retry automatically.");
        provider->shutdown();
        return;
    }
    juce::Logger::writeToLog("[vr] OpenXR runtime '" + juce::String(provider->runtimeName()) + "' found a headset system in "
        + juce::String(lookupSeconds, 1) + " s; creating the graphics session.");
    const auto sessionStart = juce::Time::getMillisecondCounterHiRes();
    if (!provider->initializeOpenGL(openGLContext_.getRawContext(), seated)) {
        setError(provider->runtimeName(), provider->diagnostic());
        juce::Logger::writeToLog("[vr] OpenXR graphics session failed after "
            + juce::String((juce::Time::getMillisecondCounterHiRes() - sessionStart) / 1000.0, 1) + " s: "
            + juce::String(provider->diagnostic()) + " Will retry automatically.");
        provider->shutdown();
        return;
    }
    openXRProvider_ = std::move(provider);
    openXRProbeTimedOut_ = false;
    setError({}, {});
    juce::Logger::writeToLog("[vr] OpenXR graphics session initialized ("
        + juce::String((juce::Time::getMillisecondCounterHiRes() - sessionStart) / 1000.0, 1) + " s).");
}

void ViewportComponent::PublishGameUi(std::vector<gameui::WorldPanel> panels)
{
    std::lock_guard lock(snapshotMutex_);
    if (panels.empty() && (!gameUiPanels_ || gameUiPanels_->empty())) return;
    gameUiPanels_=std::make_shared<const std::vector<gameui::WorldPanel>>(std::move(panels));
}

void ViewportComponent::openGLContextClosing() {
    juce::Logger::writeToLog("[render] GL context closing: viewport " + juce::String::toHexString((juce::int64) this) + ".");
    gl::InstanceRing::ReleaseCurrentContext();
    gl::ForgetContext(&openGLContext_);   // while this context is still current: deletes what other threads queued for it
    releaseGameplayVRGraphics();
    gameUiRenderer_.release();
    gameUiTextureCount_.store(0,std::memory_order_relaxed);
    generatedMeshes_.clear();
    generatedMeshCount_.store(0, std::memory_order_relaxed);
    generatedMaterial_->InvalidateCache();
    glReady_.store(false, std::memory_order_release);
    if (openXRProvider_ != nullptr) {
        openXRProvider_->shutdown();
        openXRProvider_.reset();
    }
    nextOpenXRRetrySeconds_ = 0.0;
    openXRProbe_.reset();
    {
        const std::lock_guard<std::mutex> lock(world_.RegistryMutex());
        auto view = world_.Registry().view<scene::MeshRenderer>();
        for (auto entity : view) {
            if (auto& material = view.get<scene::MeshRenderer>(entity).material) {
                material->InvalidateCache();
            }
        }
    }
    gridProgram_ = nullptr;
    terrainDebugProgram_ = nullptr;
    skyProgram_ = nullptr;
    if (skyVertexArray_ != 0) { glDeleteVertexArrays(1, &skyVertexArray_); skyVertexArray_ = 0; }
    diagnostics::RenderDiagnostics::Instance().Release();
    shadowRenderer_.Release();
    postProcessor_.Release();
    particleSystem_.Release();
    decalRenderer_.Release();
    particleSnapshot_.reset();
    shaderComposer_.reset();
}

bool ViewportComponent::EntityBounds(entt::entity entity, juce::Vector3D<float>& centre, float& radius) const
{
    juce::Vector3D<float> low, high;
    if (!EntityBox(entity, low, high)) return false;
    centre = (low + high) * 0.5f;
    radius = juce::jmax(0.05f, (high - low).length() * 0.5f);
    return true;
}

bool ViewportComponent::EntityBox(entt::entity entity, juce::Vector3D<float>& lowOut, juce::Vector3D<float>& highOut) const
{
    const std::lock_guard<std::mutex> lock(world_.RegistryMutex());
    const auto& registry = world_.Registry();
    if (entity == entt::null || !registry.valid(entity)) return false;
    juce::Vector3D<float> low{ 1.0e30f, 1.0e30f, 1.0e30f }, high{ -1.0e30f, -1.0e30f, -1.0e30f };
    bool any = false;
    // The entity and every descendant (folders are transparent; at most 4096 entities, 32 levels deep).
    std::vector<entt::entity> pending{ entity };
    std::size_t visited = 0;
    std::unordered_map<entt::entity, std::vector<entt::entity>> children;
    for (const auto [child, parent] : registry.view<const scene::Parent>().each())
        if (parent.value != entt::null) children[parent.value].push_back(child);
    while (!pending.empty() && visited < 4096) {
        const auto current = pending.back();
        pending.pop_back();
        ++visited;
        if (const auto found = children.find(current); found != children.end())
            pending.insert(pending.end(), found->second.begin(), found->second.end());
        const auto* renderer = registry.try_get<const scene::MeshRenderer>(current);
        if (renderer == nullptr || renderer->mesh == nullptr) continue;
        auto world = scene::WorldModelMatrix(registry, current);
        if (const auto* imported = registry.try_get<const scene::ImportedModelSpace>(current)) world = world * imported->basis;
        const auto& b = renderer->mesh->bounds();
        const auto& m = world.mat;
        for (int corner = 0; corner < 8; ++corner) {
            const float x = corner & 1 ? b.maximum.x : b.minimum.x, y = corner & 2 ? b.maximum.y : b.minimum.y,
                        z = corner & 4 ? b.maximum.z : b.minimum.z;
            const juce::Vector3D<float> p{ m[0] * x + m[4] * y + m[8] * z + m[12], m[1] * x + m[5] * y + m[9] * z + m[13],
                                           m[2] * x + m[6] * y + m[10] * z + m[14] };
            low = { std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z) };
            high = { std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z) };
            any = true;
        }
    }
    if (!any) {
        const auto at = scene::MatrixTranslation(scene::WorldModelMatrix(registry, entity));
        lowOut = at - juce::Vector3D<float>{ 0.29f, 0.29f, 0.29f };
        highOut = at + juce::Vector3D<float>{ 0.29f, 0.29f, 0.29f };
        return true;
    }
    lowOut = low;
    highOut = high;
    return true;
}

namespace {
// Inverse of an affine model matrix (column-major, last row 0 0 0 1). False when it is singular.
bool InverseAffine(const float* m, float* out)
{
    const float a = m[0], b = m[4], c = m[8], d = m[1], e = m[5], f = m[9], g = m[2], h = m[6], i = m[10];
    const float det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    if (std::abs(det) < 1.0e-12f) return false;
    const float s = 1.0f / det;
    const float r[9] = { (e * i - f * h) * s, (c * h - b * i) * s, (b * f - c * e) * s,
                         (f * g - d * i) * s, (a * i - c * g) * s, (c * d - a * f) * s,
                         (d * h - e * g) * s, (b * g - a * h) * s, (a * e - b * d) * s };
    // out as column-major: out[col*4+row] = r[row*3+col]
    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 3; ++col) out[col * 4 + row] = r[row * 3 + col];
    for (int row = 0; row < 3; ++row)
        out[12 + row] = -(out[row] * m[12] + out[4 + row] * m[13] + out[8 + row] * m[14]);
    out[3] = out[7] = out[11] = 0.0f;
    out[15] = 1.0f;
    return true;
}
}

ViewportComponent::SurfaceHit ViewportComponent::SurfaceUnder(juce::Vector3D<float> origin, juce::Vector3D<float> direction,
                                                              entt::entity exclude) const
{
    SurfaceHit best;
    constexpr float maxDistance = 20000.0f;
    best.distance = maxDistance;
    if (surfaceRaycast) {
        if (const auto distance = surfaceRaycast(origin, direction, maxDistance); distance && *distance >= 0.0f && *distance < best.distance) {
            best.hit = true;
            best.distance = *distance;
            best.point = origin + direction * *distance;
            best.normal = { 0.0f, 1.0f, 0.0f };
        }
    }
    const std::lock_guard<std::mutex> lock(world_.RegistryMutex());
    const auto& registry = world_.Registry();
    const auto excluded = [&](entt::entity entity) {
        for (int depth = 0; entity != entt::null && depth < 32; ++depth) {
            if (entity == exclude) return true;
            const auto* parent = registry.try_get<const scene::Parent>(entity);
            entity = parent != nullptr ? parent->value : entt::null;
        }
        return false;
    };
    for (const auto [entity, renderer] : registry.view<const scene::MeshRenderer>().each()) {
        if (renderer.mesh == nullptr || excluded(entity)) continue;
        if (const auto* flags = registry.try_get<const scene::SceneFlags>(entity);
            flags != nullptr && (!flags->visible || (flags->editorOnly && isPlaying_))) continue;
        auto world = scene::WorldModelMatrix(registry, entity);
        if (const auto* imported = registry.try_get<const scene::ImportedModelSpace>(entity)) world = world * imported->basis;
        float inverse[16];
        if (!InverseAffine(world.mat, inverse)) continue;
        // The ray in the mesh's own space (not normalised, so t stays in world metres along `direction`).
        const auto toLocalPoint = [&](juce::Vector3D<float> p) {
            return juce::Vector3D<float>{ inverse[0] * p.x + inverse[4] * p.y + inverse[8] * p.z + inverse[12],
                                          inverse[1] * p.x + inverse[5] * p.y + inverse[9] * p.z + inverse[13],
                                          inverse[2] * p.x + inverse[6] * p.y + inverse[10] * p.z + inverse[14] };
        };
        const auto o = toLocalPoint(origin);
        const auto d = toLocalPoint(origin + direction) - o;
        const auto& b = renderer.mesh->bounds();
        float tNear = 0.0f, tFar = best.distance;
        int axis = -1;
        float sign = 1.0f;
        bool miss = false;
        const float os[3] = { o.x, o.y, o.z }, ds[3] = { d.x, d.y, d.z };
        const float lo[3] = { b.minimum.x, b.minimum.y, b.minimum.z }, hi[3] = { b.maximum.x, b.maximum.y, b.maximum.z };
        for (int k = 0; k < 3 && !miss; ++k) {
            if (std::abs(ds[k]) < 1.0e-9f) {
                if (os[k] < lo[k] || os[k] > hi[k]) miss = true;
                continue;
            }
            float t0 = (lo[k] - os[k]) / ds[k], t1 = (hi[k] - os[k]) / ds[k];
            float faceSign = -1.0f;
            if (t0 > t1) { std::swap(t0, t1); faceSign = 1.0f; }
            if (t0 > tNear) { tNear = t0; axis = k; sign = faceSign; }
            tFar = std::min(tFar, t1);
            if (tNear > tFar) miss = true;
        }
        if (miss || axis < 0 || tNear >= best.distance) continue;
        // The face normal back in world space: the inverse-transpose of the model matrix.
        const float ln[3] = { axis == 0 ? sign : 0.0f, axis == 1 ? sign : 0.0f, axis == 2 ? sign : 0.0f };
        juce::Vector3D<float> normal{ inverse[0] * ln[0] + inverse[1] * ln[1] + inverse[2] * ln[2],
                                      inverse[4] * ln[0] + inverse[5] * ln[1] + inverse[6] * ln[2],
                                      inverse[8] * ln[0] + inverse[9] * ln[1] + inverse[10] * ln[2] };
        if (normal.length() < 1.0e-6f) continue;
        best.hit = true;
        best.distance = tNear;
        best.point = origin + direction * tNear;
        best.normal = normal.normalised();
        best.entity = entity;
    }
    return best;
}

bool ViewportComponent::ProjectToView(juce::Vector3D<float> world, juce::Point<float>& screen) const
{
    if (getWidth() <= 0 || getHeight() <= 0) return false;
    EditorView view;
    juce::Vector3D<float> eye, forward;
    {
        const juce::ScopedLock lock(stateLock_);
        view = lastDrawnView_;
        eye = lastCameraPosition_;
        forward = lastCameraForward_.normalised();
    }
    const float aspect = static_cast<float>(getWidth()) / static_cast<float>(getHeight());
    const auto upHint = view.orthographic() ? view.up : juce::Vector3D<float>{ 0.0f, 1.0f, 0.0f };
    const auto right = (forward ^ upHint).normalised();
    const auto up = (right ^ forward).normalised();
    const auto relative = world - (view.orthographic() ? view.position : eye);
    float x = 0.0f, y = 0.0f;
    if (view.orthographic()) {
        x = (relative * right) / (aspect * view.halfHeight);
        y = (relative * up) / view.halfHeight;
    } else {
        const float depth = relative * forward;
        if (depth <= 0.01f) return false;
        const float tangent = std::tan(juce::MathConstants<float>::pi / 8.0f);
        x = (relative * right) / (depth * tangent * aspect);
        y = (relative * up) / (depth * tangent);
    }
    screen = { (x + 1.0f) * 0.5f * static_cast<float>(getWidth()), (1.0f - y) * 0.5f * static_cast<float>(getHeight()) };
    return true;
}

juce::var ViewportComponent::DescribeLastSurfaceSnap() const
{
    auto* object = new juce::DynamicObject();
    object->setProperty("snaps", surfaceSnaps_);
    if (lastSurfaceSnap_.hit) {
        const auto& h = lastSurfaceSnap_;
        object->setProperty("point", juce::Array<juce::var>{ h.point.x, h.point.y, h.point.z });
        object->setProperty("normal", juce::Array<juce::var>{ h.normal.x, h.normal.y, h.normal.z });
        object->setProperty("onTerrain", h.entity == entt::null);
        if (h.entity != entt::null) {
            const std::lock_guard<std::mutex> lock(world_.RegistryMutex());
            if (const auto* name = world_.Registry().try_get<const scene::Name>(h.entity)) object->setProperty("surfaceEntity", name->value);
        }
    }
    return juce::var(object);
}

bool ViewportComponent::FrameEntity(entt::entity entity)
{
    if (entity == entt::null) entity = interactions_.selected();
    juce::Vector3D<float> centre;
    float radius = 0.0f;
    if (!EntityBounds(entity, centre, radius)) return false;
    freeCamera_.FocusOn(centre, radius);
    return true;
}

void ViewportComponent::mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& wheel) {
    freeCamera_.AdjustSpeed(wheel.deltaY);
}

} // namespace ce

#if JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
 #include <psapi.h>
#endif

ce::ProcessMemory ce::ReadProcessMemory()
{
    ProcessMemory result;
#if JUCE_WINDOWS
    PROCESS_MEMORY_COUNTERS_EX counters{};
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) {
        result.workingSetBytes = counters.WorkingSetSize;
        result.peakWorkingSetBytes = counters.PeakWorkingSetSize;
        result.privateBytes = counters.PrivateUsage;
    }
#endif
    return result;
}

juce::var ce::ViewportComponent::DescribeAnimation() const
{
    const std::lock_guard<std::mutex> lock(world_.RegistryMutex());
    return ce::animation::Describe(world_.Registry());
}
