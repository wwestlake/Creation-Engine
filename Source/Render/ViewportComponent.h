#pragma once

#include "Environment/EnvironmentVolumes.h"
#include "Render/FrameTiming.h"
#include "Diagnostics/Profiler.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>

#include <JuceHeader.h>
#include "Assets/GameResources.h"
#include "Render/TerrainDebug.h"
#include "Render/RuntimeTextureGenerator.h"

#include "engine/world.h"
#include "GameUi/GameUiPlaneRenderer.h"
#include "Render/FrameSnapshot.h"
#include "Character/BodySockets.h"
#include "Render/Scene/Camera.h"
#include "Render/Scene/FreeCamera.h"
#include "Render/Scene/GridRenderer.h"
#include "Render/Scene/Light.h"
#include "Render/ShadowRenderer.h"
#include "Render/PostProcessor.h"
#include "Render/Particles/ParticleSystem.h"
#include "Render/Decals/DecalRenderer.h"
#include "Render/Scene/Environment.h"
#include "Render/Scene/Material.h"
#include "Render/Scene/Mesh.h"
#include "Render/GL/Buffer.h"
#include "Render/GL/VertexArray.h"
#include "Render/Shaders/ShaderComposer.h"
#include "Scene/AssetCatalog.h"
#include "Interaction/EditorInteraction.h"
#include "VR/OpenXRProvider.h"
#include "VR/PresentationState.h"

namespace creation::assets { class ProjectSession; }
namespace creation::suite { struct SuiteSettings; }

namespace ce {

// Owns the OpenGL context bound to the 3D viewport. Per the capabilities
// spec (section 3.1), this renders the actual game scene at interactive
// framerates using the same rendering path the shipped game uses — this
// class is the seed of that path, not a simplified editor-only proxy.
//
// Tooling panels (inspectors, node graph editors) are separate JUCE
// components composited in the same window/process as this viewport
// (section 3.4) — see MainComponent for how they're arranged around it.
//
// Current state (SC2 of the scene-composition plan): a free-fly camera
// (Source/Render/Scene/FreeCamera.h — hold right mouse + WASD/Q/E) over a
// reference ground grid (GridRenderer), replacing the earlier fixed
// SetLookAt. Draws every entity
// in the shared ce::engine::World that has both a scene::Transform and a
// scene::MeshRenderer component, instead of a fixed hardcoded model —
// per spec section 1, placed objects are real entities in the same World
// the game will simulate against, not a separate editor-only scene list.
// AssetCatalog (Source/Scene/AssetCatalog.h) owns the GPU-resident
// Mesh/Material/Texture2D assets those components reference.
//
// juce::OpenGLContext runs renderOpenGL() on its own background thread,
// separate from the message thread mouseDown/mouseDrag/mouseUp arrive on.
// Two locks, two different things:
//   - stateLock_ (juce::CriticalSection) guards sunLight_/pointLights_/
//     lastCameraPosition_/lastCameraForward_ — plain members, nothing to
//     do with the ECS registry.
//   - world_.RegistryMutex() (std::mutex, owned by World itself so every
//     class touching the shared World uses the same lock) guards every
//     access to world_.Registry() — entities, Transforms, and the Mesh/
//     Material each MeshRenderer references.
// Either way: copy in, copy out, never hand back a live reference the UI
// thread could hold onto while the render thread is mid-frame.
//
// Engine Loop Decoupling plan, Phase 2: the continuous mesh-draw pass
// (drawMeshes, inside renderOpenGL()) no longer touches world_.Registry()
// or world_.RegistryMutex() at all -- it reads only the immutable
// FrameSnapshot (Render/FrameSnapshot.h) PublishFrameSnapshot() builds and
// publishes once per update tick, from the message thread
// (MainComponent::timerCallback(), every tick regardless of Play state).
// snapshotMutex_ below guards only a cheap shared_ptr swap, never the
// snapshot's own data (immutable once published, so the render thread
// reads through its copy of the pointer with no lock held at all).
// Desktop picking, selection, and gizmo manipulation are editor operations,
// so they run directly in the JUCE message-thread mouse callbacks. The render
// thread receives a copied gizmo draw state only; it never takes the World
// registry lock for a desktop editor interaction.
class ViewportComponent final : public juce::Component,
                                 private juce::OpenGLRenderer,
                                 public juce::DragAndDropTarget {
public:
    // renderSurfaceHost is where the OpenGLContext actually attaches -- an
    // always-alive component owned outside the dock tree (see
    // MainComponent::viewportRenderHost_), so tab-switching this panel
    // never tears the context down and re-creates it (a real, reproduced
    // crash from stale GPU handles -- see docs/... AGENTS.md Do It Right
    // Rule for why this isn't a smaller per-panel patch instead). This
    // component itself keeps receiving mouse/keyboard input as the actual
    // dock panel; only where the rendered pixels land moves.
    explicit ViewportComponent(engine::World& world, interaction::EditorInteraction& interactions,
                                juce::Component& renderSurfaceHost);
    ~ViewportComponent() override;

    void paint(juce::Graphics&) override {}
    void resized() override {}
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& wheel) override;

    // Message-thread only. Rebuild after a selection or authored transform
    // change; the renderer copies the resulting draw state without reading
    // the live World.
    void RefreshDesktopGizmo();

    DirectionalLight GetSunLight() const;
    void SetSunLight(const DirectionalLight& light);
    // The outdoors (Order 005, Phase 5): a time of day drives the sun, the sky drawn behind everything, and distance fog. Disabled
    // (the default), the viewport is unchanged. Safe from any thread.
    void SetEnvironment(const Environment& environment);
    Environment GetEnvironment() const;
    // Shadow quality and reach (ShadowRenderer::Settings).
    void SetShadowSettings(const ShadowRenderer::Settings& settings);
    ShadowRenderer::Settings GetShadowSettings() const;
    // The post-processing stack's settings (PostProcessor::Settings).
    void SetPostSettings(const PostProcessor::Settings& settings);
    PostProcessor::Settings GetPostSettings() const;
    // One named presentation value, as a game's client plugins set them (engine_client_env_set): the environment's
    // enabled, time_of_day, fog_density and overcast; shadows (0 or 1) and shadow_distance (metres); and the
    // post-processing values post, exposure, tonemapper (0 Reinhard, 1 ACES), bloom, bloom_threshold, contrast,
    // saturation, tint_r/g/b, vignette, fxaa, ao, ao_radius and ao_intensity. False for an unknown name.
    bool SetPresentationValue(const std::string& key, double value);

    int GetPointLightCount() const;
    PointLight GetPointLight(int index) const;
    void SetPointLight(int index, const PointLight& light);
    void AddPointLight();
    void RemovePointLight(int index);

    void EnableFirstPersonMode() { freeCamera_.EnableFirstPersonMode(); }

    // Engine Loop Decoupling plan, Phase 2: builds a fresh FrameSnapshot
    // from the live World registry (resolving any not-yet-resolved
    // MeshAssetReference, advancing every Animator by real elapsed time,
    // sampling/blending/skinning each one) and publishes it for the next
    // renderOpenGL() call to read -- see the class comment above and
    // FrameSnapshot.h for why. Called once per update tick from
    // MainComponent::timerCallback(), every tick regardless of Play state
    // (edit-mode changes -- moving an object, reassigning a material --
    // still need to reach the viewport). Message-thread only.
    void PublishFrameSnapshot();
    void SnapshotVegetation(render::FrameSnapshot& snapshot);   // registry locked by the caller
    // The server's state of each vegetation entity's copies (felled, harvested ...), by instance id; replaces the previous set.
    // Safe from any thread. Copies named here are not drawn.
    void SetVegetationStates(std::map<juce::String, std::shared_ptr<const render::VegetationStates>> states);
    void SnapshotWater(render::FrameSnapshot& snapshot);        // registry locked by the caller
    void PublishGameUi(std::vector<gameui::WorldPanel> panels);
    bool GameUiRay(juce::Point<float> position,juce::Vector3D<float>& origin,juce::Vector3D<float>& direction) const
    { return desktopRay(position,origin,direction); }
    int GameUiTextures() const { return gameUiTextureCount_.load(std::memory_order_relaxed); }
    // What the last load of the project's material graph assets found: {"materials", "usable", "failed", "problems"}.
    [[nodiscard]] juce::var MaterialDiagnostics() const
    {
        const std::lock_guard<std::mutex> lock(materialDiagnosticsMutex_);
        return materialDiagnostics_;
    }
    // Reads the project's (or package's) material graph assets and installs each as a named material in the catalog. Message thread.
    void ResolveMaterialAssets(const assets::GameResources& resources);
    [[nodiscard]] int GeneratedMeshCount() const noexcept { return generatedMeshCount_.load(std::memory_order_relaxed); }
    // Terrain tool hooks (Source/Terrain). The tool sees the desktop pointer first: a ray from the camera through the pointer, and
    // whether the button is down. It returns true to consume the event, so the viewport neither selects nor drags a gizmo.
    std::function<bool(const juce::Vector3D<float>& origin, const juce::Vector3D<float>& direction, bool down)> onToolPointer;
    std::function<void(const juce::Vector3D<float>& origin, const juce::Vector3D<float>& direction)> onToolHover;
    // Runs the same path a mouse event does (the pointer ray, the tool hook, selection), for automation and tests.
    void SimulatePointer(juce::Point<float> position, bool down) { handleDesktopPointer(position, down); }
    // How terrain is drawn for inspection (Render/TerrainDebug.h): the view, the collision overlay and the overlay lines.
    void SetTerrainDebug(render::TerrainDebugState state);
    // Reads the next drawn frame back into an image (the colour buffer the user sees), on the render thread. `done` runs there.
    void CaptureFrame(std::function<void(juce::Image)> done);
    void mouseMove(const juce::MouseEvent& event) override;
    // How far the desktop camera sees, in metres (default 100). A terrain larger than that needs more; the terrain tool sets it to fit
    // what it holds and restores the default when it is cleared. Safe from any thread.
    void SetFarPlane(float metres) noexcept { farPlane_.store(metres > 1.0f ? metres : 100.0f, std::memory_order_relaxed); }
    [[nodiscard]] float FarPlane() const noexcept { return farPlane_.load(std::memory_order_relaxed); }
    // The camera's position, safe from any thread.
    [[nodiscard]] juce::Vector3D<float> CameraPosition() const { return SpawnPosition(0.0f); }
    // What the last drawn frame cost: mesh draws issued, how many of them were instanced, the objects they stood for, and the
    // CPU time of the mesh pass in microseconds (command submission, not GPU time).
    struct DrawStats { int drawCalls = 0, instancedDraws = 0, objects = 0, meshPassMicros = 0, blendedDraws = 0, lights = 0, sceneLights = 0;
                       int shadowMicros = 0, shadowCasterDraws = 0, spotShadows = 0, sunShadows = 0;
                       int postMicros = -1, postAmbientOcclusion = 0, postBloomLevels = 0;
                       int particles = 0, particleEmitters = 0, particleColliders = 0, decals = 0;
                       int vegetationNear = 0, vegetationFar = 0, vegetationCulled = 0, vegetationProblems = 0, waterSurfaces = 0; bool underwater = false; };
    [[nodiscard]] DrawStats LastDrawStats() const noexcept
    {
        return {drawCalls_.load(std::memory_order_relaxed), instancedDraws_.load(std::memory_order_relaxed),
                drawnObjects_.load(std::memory_order_relaxed), meshPassMicros_.load(std::memory_order_relaxed),
                translucentDraws_.load(std::memory_order_relaxed), drawnLights_.load(std::memory_order_relaxed),
                sceneLights_.load(std::memory_order_relaxed), shadowMicros_.load(std::memory_order_relaxed),
                shadowCasterDraws_.load(std::memory_order_relaxed), spotShadows_.load(std::memory_order_relaxed),
                sunShadows_.load(std::memory_order_relaxed), postMicros_.load(std::memory_order_relaxed),
                postAmbientOcclusion_.load(std::memory_order_relaxed), postBloomLevels_.load(std::memory_order_relaxed),
                particleCount_.load(std::memory_order_relaxed), particleEmitters_.load(std::memory_order_relaxed),
                particleColliders_.load(std::memory_order_relaxed), decalsDrawn_.load(std::memory_order_relaxed),
                vegetationNear_.load(std::memory_order_relaxed), vegetationFar_.load(std::memory_order_relaxed),
                vegetationCulled_.load(std::memory_order_relaxed), vegetationProblems_.load(std::memory_order_relaxed),
                waterSurfaces_.load(std::memory_order_relaxed), underwater_.load(std::memory_order_relaxed)};
    }

    // Rolling frame-time statistics of this view (Render/FrameTiming.h): fps, frame interval average/p99/max, render CPU.
    [[nodiscard]] FrameTiming::Summary FrameTimes() const { return frameTiming_.Summarise(); }
    // Per-pass cost of a drawn frame (docs/PROFILER.md): preparation, shadows, meshes, post-processing, the rest.
    [[nodiscard]] juce::var DescribeRenderProfile() const { return renderProfiler_.Describe(); }

    // Authoring is event-driven. Selection and transform/material changes
    // request one new immutable render snapshot instead of rebuilding the
    // entire scene at the editor timer rate while it is idle.
    void MarkFrameSnapshotDirty() noexcept { frameSnapshotDirty_ = true; }

    // VR is an explicit editor presentation mode. Keeping a headset linked
    // must not make ordinary desktop navigation wait on OpenXR frame pacing.
    void SetVREditorEnabled(bool enabled) noexcept { vrEditorEnabled_.store(enabled, std::memory_order_release); }
    [[nodiscard]] bool IsVREditorEnabled() const noexcept { return vrEditorEnabled_.load(std::memory_order_acquire); }
    void ConfigureGameplayVR(bool requested,bool simulated,const engine::vr::GameplaySettings&);
    // Updates the live settings (player haptic strength, thresholds) without restarting the session.
    void UpdateGameplayVRSettings(const engine::vr::GameplaySettings&);
    void PublishGameplayVR(engine::vr::Origin,const std::array<vr::PointerHint,2>&,float comfort=0.0f);
    void InjectGameplayVR(engine::vr::FrameState);
    vr::GameplayFrame GameplayVRFrame() const;
    // How long the headset may take to answer the OpenXR probe before the game reports "no headset" and carries on on the
    // desktop (the probe itself runs off the render thread, so a slow runtime never freezes the window). 1..120 s.
    void SetHeadsetTimeoutSeconds(float seconds) { headsetTimeoutSeconds_.store(juce::jlimit(1.0f, 120.0f, seconds)); }
    bool QueueGameplayHaptic(int hand,float amplitude,float seconds);
    // Impact marks (engine.decal): a copy of the scene decal `decal` (name or instance id) at `point`, its +Y along `normal`,
    // its size times `size`, for `lifetime` seconds (fading over the last one; 0 = until replaced). Kept here, not in the
    // world, so a resynchronised world keeps them; the oldest go past 256. False when the template is not in this world.
    bool AddImpactMark(std::int64_t id, const juce::String& decal, const std::array<float, 3>& point, const std::array<float, 3>& normal,
                       float size, float lifetime);
    void ClearImpactMarks();
    [[nodiscard]] int ImpactMarkCount() const;
    // Runtime textures (docs/RUNTIME_TEXTURES.md): `runtime:<name>` in a material slot, decal or particle sprite. Pixels
    // replace the image at once; a graph request evaluates an Image Graph asset of this viewport's content on a worker
    // thread. Message thread (a graph request reads the current content source).
    bool SetRuntimeTexturePixels(const std::string& name, int width, int height, const std::vector<float>& linearRgba, bool data,
                                 std::string& error);
    bool RequestRuntimeTexture(const std::string& name, render::TextureGraphRequest request, std::string& error);
    [[nodiscard]] juce::var DescribeRuntimeTextures() const;
    // Texture streaming state (docs/ASSET_PIPELINE.md) and what this view holds in video memory, by asset.
    [[nodiscard]] juce::var DescribeTextureStreaming() const { return assetCatalog_.Streamer().Describe(); }
    [[nodiscard]] juce::var DescribeAssetMemory() const { return assetCatalog_.DescribeMemory(); }
    [[nodiscard]] std::int64_t RuntimeTextureGenerated(const std::string& name) const;   // finished images; -1 when the last failed
    // Connects a client presentation's engine_client_texture_* calls to this viewport.
    template <typename Presentation> void ConnectRuntimeTextures(Presentation& presentation)
    {
        presentation.SetTextureSinks({
            [this](const std::string& name, int width, int height, const std::vector<float>& rgba, bool data) {
                std::string error;
                return SetRuntimeTexturePixels(name, width, height, rgba, data, error);
            },
            [this](const std::string& name, const std::string& graph, const std::string& output, const std::map<std::string, double>& params) {
                std::string error;
                return RequestRuntimeTexture(name, { graph, output, params }, error);
            },
            [this](const std::string& name) { return RuntimeTextureGenerated(name); } });
    }
    // Environmental volumes made by a client's FRust (engine_client_volume_*), drawn with the scene's own.
    template <typename Presentation> void ConnectEnvironment(Presentation& presentation)
    {
        runtimeVolumes_ = [&presentation] { return presentation.RuntimeVolumes(); };
    }
    // Every animation rig in the scene: layers, events, IK results and hit boxes (Animation/AnimationRig.h).
    [[nodiscard]] juce::var DescribeAnimation() const;
    // The volumes the camera is in, entries and exits so far, and whether it is under water: for inspection.
    [[nodiscard]] juce::var DescribeVolumes() const
    {
        const std::lock_guard<std::mutex> lock(volumeStatusMutex_);
        auto* object = new juce::DynamicObject();
        juce::Array<juce::var> names;
        for (const auto& name : cameraVolumeNames_) names.add(juce::String(name));
        object->setProperty("inside", names);
        object->setProperty("enters", static_cast<juce::int64>(cameraEnters_));
        object->setProperty("exits", static_cast<juce::int64>(cameraExits_));
        object->setProperty("underwater", underwater_.load(std::memory_order_relaxed));
        object->setProperty("quality", volumetricSteps_.load(std::memory_order_relaxed));
        object->setProperty("precipitationRate", precipitationRate_.load(std::memory_order_relaxed));
        object->setProperty("clouds", cloudCover_.load(std::memory_order_relaxed));
        return juce::var(object);
    }
    // Gives a client presentation the bounds of the meshes this viewport draws, for its acoustic geometry.
    template <typename Presentation> static void ConnectMeshBounds(Presentation& presentation)
    {
        presentation.SetMeshBounds([](const scene::MeshRenderer& renderer, std::array<float, 3>& low, std::array<float, 3>& high) {
            if (!renderer.mesh) return false;
            const auto& b = renderer.mesh->bounds();
            low = { b.minimum.x, b.minimum.y, b.minimum.z };
            high = { b.maximum.x, b.maximum.y, b.maximum.z };
            return true;
        });
    }

    // Possessable Designer Character plan, Phase 4 -- thin pass-throughs to
    // freeCamera_'s new possessed mode (see FreeCamera.h). SetPossessedFeetPosition
    // is safe to call from any thread (freeCamera_ locks it internally); the
    // enter/exit calls are a plain atomic flip, same as EnableFirstPersonMode above.
    void EnterPossessedMode() { freeCamera_.EnterPossessedMode(); }
    void ExitPossessedMode() { freeCamera_.ExitPossessedMode(); }
    void SetPossessedFeetPosition(juce::Vector3D<float> feetPosition) { freeCamera_.SetPossessedFeetPosition(feetPosition); }
    void SetDirectedCameraPose(juce::Vector3D<float> position, juce::Vector3D<float> target, bool orient = true) { freeCamera_.SetDirectedPose(position, target, orient); }
    void ClearDirectedCameraPose() { freeCamera_.ClearDirectedPose(); }
    void SetGameLook(bool enabled, float degreesPerCount = 0.15f) { freeCamera_.SetGameLook(enabled, degreesPerCount); }
    void InjectLook(float countsX, float countsY) { freeCamera_.InjectLook(countsX, countsY); }

    // The free camera's current look direction (Target() - Position(), unit
    // length), snapshotted under stateLock_ the same way SpawnPosition()
    // reads lastCameraPosition_ -- safe to call from any thread. Used to
    // derive the possessing camera's yaw for PossessedCharacter::Update
    // (forwardYawRadians = atan2(forward.x, -forward.z), independent of
    // pitch since cos(pitch) cancels in that ratio).
    juce::Vector3D<float> CameraForward() const { const juce::ScopedLock lock(stateLock_); return lastCameraForward_; }

    // Editor views (O-3.1-b, docs/EDITOR_VIEWS.md): the fly camera or a parallel view (top, front, right), and Frame
    // Selected. The view applies from the next drawn frame.
    void SetEditorViewMode(EditorViewMode mode) { freeCamera_.SetViewMode(mode); }
    [[nodiscard]] EditorViewMode GetEditorViewMode() const { return freeCamera_.ViewMode(); }
    [[nodiscard]] EditorView CurrentEditorView() const { return freeCamera_.LastView(); }
    void PlaceEditorView(juce::Vector3D<float> position, std::optional<juce::Vector3D<float>> target, std::optional<float> halfHeight)
    { freeCamera_.SetView(position, target, halfHeight); }
    [[nodiscard]] bool IsEditorViewMoving() const { return freeCamera_.IsFocusing(); }
    // The world bounding sphere of what an entity draws, itself and everything under it (its position, radius 0.5, when it
    // draws nothing). False when the entity is not in the world.
    bool EntityBounds(entt::entity entity, juce::Vector3D<float>& centre, float& radius) const;
    // Frame Selected: glides the view to frame `entity` (the selection when null). False when there is nothing to frame.
    bool FrameEntity(entt::entity entity = entt::null);
    // The world axis-aligned box of what an entity draws, itself and everything under it.
    bool EntityBox(entt::entity entity, juce::Vector3D<float>& low, juce::Vector3D<float>& high) const;
    // Surface snap: the nearest surface along a ray -- the terrain (surfaceRaycast) or a drawn mesh's oriented bounding box --
    // skipping `exclude` and everything under it.
    struct SurfaceHit { bool hit = false; juce::Vector3D<float> point, normal{ 0.0f, 1.0f, 0.0f }; float distance = 0.0f; entt::entity entity = entt::null; };
    SurfaceHit SurfaceUnder(juce::Vector3D<float> origin, juce::Vector3D<float> direction, entt::entity exclude) const;
    // Set by the editor: distance along a ray to the terrain, if it hits within maxDistance.
    std::function<std::optional<float>(juce::Vector3D<float> origin, juce::Vector3D<float> direction, float maxDistance)> surfaceRaycast;
    // Developer automation: a desktop mouse press, drag or release at a point in the view, through the same handling as
    // the mouse (selection, gizmo handles, snapping). Message thread.
    void InjectPointer(juce::Point<float> position, bool down) { handleDesktopPointer(position, down); }
    // What a click at `position` would pick (the whole object), and the ray it casts; false when no ray can be made.
    bool PickAt(juce::Point<float> position, entt::entity& picked, juce::Vector3D<float>& origin, juce::Vector3D<float>& direction) const {
        float distance = 0.0f;
        if (!desktopRay(position, origin, direction)) return false;
        picked = desktopPick(origin, direction, distance);
        return true;
    }
    [[nodiscard]] bool HasToolPointer() const { return static_cast<bool>(onToolPointer); }
    // Where a world point is drawn in this view, in component pixels (false when behind the camera).
    bool ProjectToView(juce::Vector3D<float> world, juce::Point<float>& screen) const;
    [[nodiscard]] juce::var DescribeLastSurfaceSnap() const;

    // Mirrors MainComponent::isPlaying_ -- editor-only entities
    // (SceneFlags::editorOnly, e.g. the VR edit-mode cart) are skipped by
    // both rendering and picking while true, hidden rather than
    // destroyed/despawned. VR Editor Cart plan Phase 2.
    void SetPlaying(bool playing) { isPlaying_ = playing; MarkFrameSnapshotDirty(); }
    // The entity whose eyes the camera is (a first-person or VR player): it and everything parented under it are not
    // drawn, so the player does not see the inside of their own head. -1 draws everything.
    void SetSelfEntity(std::int64_t entity) { selfEntity_ = entity; MarkFrameSnapshotDirty(); }
    // True while the local player's body reaches with its own arms: gameplay VR then draws no stand-in gloves.
    void SetBodyHands(bool bodyHands) { bodyHands_ = bodyHands; }
    // The game's body sockets (docs/EQUIPMENT.md), for drawing equipment where the posed bodies put it.
    void SetEquipmentSockets(character::SocketTable sockets)
    {
        const std::lock_guard<std::mutex> lock(equipmentSocketsMutex_);
        equipmentSockets_ = std::move(sockets);
    }

    // Catalog access for SC5's "+ Add" menu (HierarchyPanel) to list/look
    // up placeable assets, and for Source/Import's importers to register
    // newly-imported ones. Safe to call from any thread without an
    // external lock -- AssetCatalog guards its own state internally (see
    // its own header comment) precisely because it's no longer just
    // populated once at startup.
    const scene::AssetCatalog& Catalog() const { return assetCatalog_; }
    scene::AssetCatalog& Catalog() { return assetCatalog_; }

    // A point `distance` units in front of the free camera, for SC5's
    // "place a new entity where I'm looking" — reads the snapshot taken
    // under stateLock_ each frame (see stateLock_ doc above), not
    // freeCamera_ directly, since freeCamera_'s position is only safe to
    // touch from the render thread.
    juce::Vector3D<float> SpawnPosition(float distance = 4.0f) const;

    // Runs work that needs a current GL context (Mesh::Upload,
    // Texture2D::Load*, ...) on the render thread, regardless of which
    // thread calls RunOnGLThread itself. For the asset importers
    // (Source/Import): a drag-and-drop lands on the message thread, but
    // building GPU resources for the imported asset can't happen there.
    void RunOnGLThread(std::function<void()> work, bool blockUntilFinished);

    // Resolves durable project asset references into this viewport's GPU
    // cache after a game scene opens. It does not author or rewrite content.
    // A scene can deserialize before JUCE has created a current GL context;
    // in that case the latest request is retained and completed once the
    // context reports ready instead of silently producing an empty viewport.
    void UsePackageAssets(assets::GameResources,juce::File cacheDirectory);
    void ResolveProjectAssets(const creation::assets::ProjectSession& session,
                              const creation::suite::SuiteSettings& settings);
    // The same resolve without waiting: the work runs on a worker thread (model decode off the message thread, GPU creation
    // handed to the GL thread one model at a time), so the editor stays responsive and shows Loading progress. Use it where
    // nothing needs the Catalog immediately (opening a scene).
    void ResolveProjectAssetsAsync(const creation::assets::ProjectSession& session,
                                   const creation::suite::SuiteSettings& settings);
    [[nodiscard]] bool AssetResolveBusy() const;
    // Loads on the worker what a scene that is not installed yet will need, so a host can show its loading screen and keep
    // its window answering, then install the scene once AssetResolveBusy() is false. Needs IsGlReady().
    void PreloadSceneAssets(std::shared_ptr<engine::World> scene, const creation::assets::ProjectSession& session,
                            const creation::suite::SuiteSettings& settings);

    // Build-time shader preparation: links every program the installed materials need (skinned and static) so the persistent
    // binary cache holds them, then writes shader-cache/manifest.json. Returns what was prepared. Blocks on the GL thread.
    [[nodiscard]] juce::var PrepareShaders();
    // True once the GL context exists, so project assets resolve immediately instead of being deferred. A host that needs
    // the Catalog populated at a given moment (spawning a character) waits for this first.
    [[nodiscard]] bool IsGlReady() const noexcept { return glReady_.load(std::memory_order_acquire); }

    // Content Browser's rows are the only drag source that produces this
    // description shape ("asset|<kind-token>|<id>|<versionId>|<displayName>",
    // see ContentBrowserPanel::AssetRow) -- accept only that, so an
    // unrelated drag (e.g. OS file icons, which JUCE surfaces through a
    // different interface entirely) never matches here by accident.
    bool isInterestedInDragSource(const SourceDetails& dragSourceDetails) override;
    void itemDropped(const SourceDetails& dragSourceDetails) override;

    // Fired on a successful drop -- MainComponent owns the actual
    // materialize-and-place logic (it already holds ProjectSession,
    // ObjectDefinitionCatalog, and SuiteSettings; this class doesn't and
    // shouldn't need to). Passed the same description string itemDropped
    // received, plus where in this viewport it landed.
    std::function<void(const juce::String& description, juce::Point<int> localPosition)> onAssetDropped;

    // Public (moved up from the picking-only section below) so
    // onAssetDropped's handler can turn a drop point into a real world
    // position -- the same screen-to-ray math desktopPick already uses for
    // clicking, not a second implementation of it.
    [[nodiscard]] bool desktopRay(const juce::Point<float>& screenPosition,
                                  juce::Vector3D<float>& origin,
                                  juce::Vector3D<float>& direction) const;

private:
    enum class TranslationHandle { none, xAxis, yAxis, zAxis, xyPlane, xzPlane, yzPlane, free };

    void newOpenGLContextCreated() override;
    void renderOpenGL() override;
    void openGLContextClosing() override;

    // Called only on the render thread, where JUCE has made the OpenGL
    // context current. A headset may become available after the editor
    // launches, so OpenXR discovery is retried instead of being startup-only.
    void tryInitializeOpenXR();
    void resolvePendingProjectAssetsOnMessageThread();

    bool prepareSimulatedEyes(engine::vr::FrameState&);
    void releaseGameplayVRGraphics();
    void updateVREditorRig(float deltaSeconds);
    void updateVRInteraction();
    void handleDesktopPointer(const juce::Point<float>& screenPosition, bool buttonDown);
    void copyDesktopGizmoForRender();
    void uploadVRWands(const std::array<vr::PointerHint,2>* gameplay = nullptr);
    void uploadVRTransformGizmo();
    void uploadVREditorCart();
    [[nodiscard]] entt::entity desktopPick(const juce::Vector3D<float>& origin,
                                           const juce::Vector3D<float>& direction,
                                           float& distance) const;
    [[nodiscard]] TranslationHandle desktopGizmoHandle(const juce::Vector3D<float>& origin,
                                                        const juce::Vector3D<float>& direction) const;
    [[nodiscard]] interaction::TranslationConstraint constraintFor(TranslationHandle handle) const;
    // xAxis/yAxis/zAxis -> 0/1/2, free -> -1 (uniform scale / free-move),
    // anything else (the position-only plane handles) -> -2, not
    // meaningful outside position mode.
    [[nodiscard]] static int HandleAxisIndex(TranslationHandle handle);

    engine::World& world_;
    interaction::EditorInteraction& interactions_;
    juce::Component& renderSurfaceHost_;
    // Set via SetPlaying() above; read from both the message thread
    // (desktopPick, on mouseDown) and the render thread (drawMeshes) --
    // a plain bool is fine here, same tolerance every other simple
    // editor-state flag in this class already relies on.
    bool isPlaying_ = false;

    juce::OpenGLContext openGLContext_;
    std::unique_ptr<vr::OpenXRProvider> openXRProvider_;
    std::atomic<bool> vrEditorEnabled_{ false };
    struct VRGameplayExchange {
        bool requested{}, simulated{};
        engine::vr::GameplaySettings settings;
        engine::vr::Origin origin;
        std::array<vr::PointerHint,2> pointers{};
        float comfort{};   // comfort vignette strength, 0..1
        struct Haptic { int hand{}; float amplitude{},seconds{}; };
        std::vector<Haptic> haptics;
        engine::vr::FrameState simulatedFrame;
        vr::GameplayFrame latest;
    };
    mutable std::mutex vrGameplayMutex_;
    VRGameplayExchange vrGameplay_;
    std::array<juce::OpenGLFrameBuffer,2> simulationEyes_;
    std::array<GLuint,2> simulationDepth_{};
    GLuint vrGpuQuery_{};
    bool vrGpuPending_{}, vrCompositorPacing_{};
    double nextOpenXRRetrySeconds_ = 0.0;
    // The OpenXR runtime lookup (xrCreateInstance + xrGetSystem) can block for a long time with no headset streaming, so it
    // runs on a worker thread; the render thread only ever polls it.
    struct OpenXRProbe { std::unique_ptr<vr::OpenXRProvider> provider; std::atomic<bool> done{false}; bool ok{false}; };
    std::shared_ptr<OpenXRProbe> openXRProbe_;
    double openXRProbeStartedSeconds_ = 0.0;
    bool openXRProbeTimedOut_ = false;
    std::atomic<float> headsetTimeoutSeconds_{8.0f};
    engine::vr::FrameState vrFrame_{};
    // The OpenXR eye pose already contains physical headset height.  This
    // rig is the world-space floor anchor, so adding another 1.6 m here
    // would make the editor float above its own scene.
    juce::Vector3D<float> vrRigPosition_{ 0.0f, 0.0f, 5.0f };
    float vrRigYaw_ = 0.0f;
    float vrRigPitch_ = 0.0f;
    struct VRWandRay {
        juce::Vector3D<float> start, end, surfaceNormal;
        bool active = false;
        bool hit = false;
        bool target = false, pressed = false;
        entt::entity entity = entt::null;
    };
    struct VRTransformGizmo {
        entt::entity entity = entt::null;
        juce::Vector3D<float> center;
        float scale = 1.0f;
        TranslationHandle hovered = TranslationHandle::none;
        // World unit axes by default; recomputed each frame from the
        // selected entity's own rotation when GizmoMode::position and
        // TransformSpace::local are both active -- position mode only,
        // see EditorInteraction.h's beginTranslation comment for why
        // scale/rotate aren't included here yet.
        std::array<juce::Vector3D<float>, 3> positionAxes{{ { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } }};
    };
    std::array<VRWandRay, 2> vrWands_{};
    std::array<std::pair<GLint,GLsizei>,2> vrHandRanges_{};
    // The teleport arc and landing ring per hand (line vertices): first vertex, count, and whether the landing is allowed.
    struct TeleportRange { GLint first{}; GLsizei count{}; bool valid{}; };
    std::array<TeleportRange,2> vrTeleportRanges_{};
    std::array<TranslationHandle, 2> vrHoveredHandles_{};
    VRTransformGizmo vrTransformGizmo_{};
    juce::Vector3D<float> vrHoverCenter_{};
    juce::Vector3D<float> vrHoverNormal_{ 0.0f, 0.0f, 1.0f };
    float vrHoverRadius_ = 0.0f;
    bool vrHoverActive_ = false;
    int vrTranslationController_ = -1;
    std::array<bool, 2> vrGripWasPressed_{};
    std::array<bool, 2> vrSelectWasPressed_{};
    gl::Buffer vrWandVertexBuffer_;
    gl::VertexArray vrWandVertexArray_;
    GLsizei vrWandVertexCount_ = 0;
    gl::Buffer vrGizmoVertexBuffer_;
    gl::VertexArray vrGizmoVertexArray_;
    GLsizei vrGizmoVertexCount_ = 0;
    gl::Buffer vrCartVertexBuffer_;
    gl::VertexArray vrCartVertexArray_;
    GLsizei vrCartDeckVertexCount_ = 0;
    GLsizei vrCartVertexCount_ = 0;
    std::unique_ptr<ShaderComposer> shaderComposer_;
    scene::AssetCatalog assetCatalog_;
    // After the catalog: stopped before it goes.
    std::unique_ptr<render::RuntimeTextureService> runtimeTextures_;
    std::atomic<bool> glReady_{ false };
    // Both pointers refer to MainComponent-owned members. They are only
    // consumed on the message thread and exist for the Viewport's lifetime.
    std::mutex pendingAssetResolveMutex_;
    assets::GameResources packageResources_;
    juce::File packageCache_;
    std::atomic<float> farPlane_{100.0f};
    std::mutex terrainDebugMutex_;
    std::shared_ptr<const render::TerrainDebugState> terrainDebug_;
    juce::OpenGLShaderProgram* terrainDebugProgram_ = nullptr;
    gl::Buffer terrainLineBuffer_;
    gl::VertexArray terrainLineArray_;
    std::mutex captureMutex_;
    std::function<void(juce::Image)> captureRequest_;
    bool packageResolvePending_{};
    // Material graph assets installed into the catalog, by name -> asset version, so a scene reopen does not rebuild what is
    // already there; and what loading them found, for diagnostics.
    std::map<juce::String, juce::String> installedMaterials_;
    // Decoded and compiled material graphs, kept so a project change re-reads only the materials that changed.
    material::MaterialLoadCache materialLoadCache_;
    std::uint64_t shaderTrimCounter_ = 0;
    // Material problems already written to the log, so an unchanged invalid material is reported once, not on every resolve.
    std::set<std::string> loggedMaterialProblems_;
    mutable std::mutex materialDiagnosticsMutex_;
    juce::var materialDiagnostics_;
    std::set<std::pair<juce::String,juce::String>> resolvedPackagePacks_;
    const creation::assets::ProjectSession* pendingProjectSession_ = nullptr;
    const creation::suite::SuiteSettings* pendingSuiteSettings_ = nullptr;
    // Particle emitter assets: textures by the emitter's reference, the references already tried (loaded or not, so a bad
    // one is not retried every frame), and the project the last resolve used, so an emitter edited to name a new asset can
    // have it loaded.
    void resolveParticleAssets(const assets::GameResources& resources, engine::World& world);
    std::mutex particleAssetMutex_;
    std::map<juce::String, std::shared_ptr<gl::Texture2D>> particleTextures_;
    std::set<juce::String> particleAssetsTried_;
    bool ScheduleProjectAssets(const creation::assets::ProjectSession& session, const creation::suite::SuiteSettings& settings,
                               std::shared_ptr<engine::World> scene = {});
    void ResolveProjectAssetsNow(const creation::assets::ProjectSession& session, const creation::suite::SuiteSettings& settings,
                                 engine::World& world);
    void AssetResolveLoop();
    mutable std::mutex assetResolveMutex_;
    std::condition_variable assetResolveCv_;
    std::thread assetResolveThread_;
    // The worker reads copies taken on the message thread when the job was queued: a scene save or load changes the live
    // session (manifest, write errors) while a resolve can run for tens of seconds, and nothing may wait for it.
    std::shared_ptr<const creation::assets::ProjectSession> assetResolveSession_;
    std::shared_ptr<const creation::suite::SuiteSettings> assetResolveSettings_;
    std::shared_ptr<engine::World> assetResolveScene_;   // set for a preload; empty resolves the live world
    bool packageMaterialsResolved_ = false;              // a package never changes, so its materials are installed once
    bool assetResolveQueued_ = false, assetResolveRunning_ = false, assetResolveStop_ = false;
    const creation::assets::ProjectSession* lastProjectSession_ = nullptr;
    const creation::suite::SuiteSettings* lastSuiteSettings_ = nullptr;
    bool particleResolveQueued_ = false;
    // Mesh references that appeared after the last resolve (objects spawned during play): each key is tried once, then a
    // resolve is queued so the new model loads instead of the object staying invisible.
    std::set<juce::String> meshAssetsTried_;
    bool meshResolveQueued_ = false;

    // Message-thread-only desktop interaction lifecycle. Renderer access is
    // limited to a separately copied draw description below.
    bool desktopMouseWasDown_ = false;
    bool desktopTransformDrag_ = false;
    float desktopDragDistance_ = 0.0f;
    bool desktopDragFree_ = false;   // the drag started on the free-move handle (surface snap applies)
    SurfaceHit lastSurfaceSnap_;     // message thread
    int surfaceSnaps_ = 0;
    int desktopRotationAxisIndex_ = -1;
    juce::CriticalSection desktopGizmoLock_;
    VRTransformGizmo desktopTransformGizmo_{};

    mutable juce::CriticalSection stateLock_;
    DirectionalLight sunLight_;
    Environment environment_;
    std::vector<PointLight> pointLights_{ PointLight{} };
    juce::Vector3D<float> lastCameraPosition_;
    juce::Vector3D<float> lastCameraForward_{ 0.0f, 0.0f, -1.0f };
    EditorView lastDrawnView_;   // under stateLock_: what desktopRay casts through (parallel or perspective)
    static constexpr float kParallelDepth = 5000.0f;     // a parallel view draws this far in front of and behind its centre
    static constexpr float kParallelRayBack = 5000.0f;   // where its picking rays start, behind the centre

    Camera camera_;
    FreeCamera freeCamera_;
    std::atomic<std::int64_t> selfEntity_{ -1 };
    std::atomic<bool> bodyHands_{ false };
    character::SocketTable equipmentSockets_;
    std::mutex equipmentSocketsMutex_;
    GridRenderer gridRenderer_;
    juce::OpenGLShaderProgram* gridProgram_ = nullptr;
    juce::OpenGLShaderProgram* skyProgram_ = nullptr;
    unsigned int skyVertexArray_ = 0;
    double lastFrameTimeSeconds_ = 0.0;

    // Engine Loop Decoupling plan, Phase 2. Written by PublishFrameSnapshot()
    // (message thread), read by renderOpenGL() (render thread) -- the lock
    // guards only the shared_ptr copy itself, never the pointed-to data
    // (immutable once published). Starts null; renderOpenGL() treats null
    // as "nothing published yet" (draws nothing) rather than a crash, since
    // the first snapshot publish and the first render can race harmlessly
    // at startup.
    std::mutex snapshotMutex_;
    // Context-owned GPU resources. Snapshot descriptors are CPU-only and can outlive a context.
    std::map<scene::Geometry, std::shared_ptr<Mesh>, std::owner_less<scene::Geometry>> generatedMeshes_;   // identical geometry shares one GPU mesh (AssetCatalog::GetOrUploadMesh)
    std::atomic<int> generatedMeshCount_{0};
    std::atomic<int> drawCalls_{0}, instancedDraws_{0}, drawnObjects_{0}, meshPassMicros_{0};
    std::atomic<int> translucentDraws_{0};
    std::atomic<int> drawnLights_{0}, sceneLights_{0};
    std::atomic<int> shadowMicros_{0}, shadowCasterDraws_{0}, spotShadows_{0}, sunShadows_{0};
    ShadowRenderer shadowRenderer_;           // render thread only
    ShadowRenderer::Settings shadowSettings_; // guarded by stateLock_
    PostProcessor postProcessor_;             // render thread only
    PostProcessor::Settings postSettings_;    // guarded by stateLock_
    std::atomic<int> postMicros_{-1}, postAmbientOcclusion_{0}, postBloomLevels_{0};
    DecalRenderer decalRenderer_;                                    // render thread only
    struct ImpactMark { std::int64_t id = 0; scene::Decal settings; juce::Matrix3D<float> world; double born = 0.0; float lifetime = 0.0f; };
    mutable std::mutex impactMarkMutex_;
    std::deque<ImpactMark> impactMarks_;
    std::atomic<int> decalsDrawn_{0};
    ParticleSystem particleSystem_;                                  // render thread only
    std::shared_ptr<const render::FrameSnapshot> particleSnapshot_;  // the snapshot the particles last took requests from
    std::atomic<int> vegetationNear_{0}, vegetationFar_{0}, vegetationCulled_{0}, vegetationProblems_{0}, waterSurfaces_{0};
    std::atomic<bool> underwater_{false};
    std::function<std::vector<environment::Volume>()> runtimeVolumes_;
    environment::Transition cameraMedium_;                 // render thread
    mutable std::mutex volumeStatusMutex_;
    std::vector<std::string> cameraVolumeNames_;
    long long cameraEnters_ = 0, cameraExits_ = 0;
    std::atomic<int> volumetricSteps_{16};
    std::atomic<float> skyExposure_{1.0f};
    std::atomic<float> precipitationRate_{0.0f}, cloudCover_{0.0f};                 // presentation key volumetric_quality 0..3 -> 0, 8, 16, 32
    // Each vegetation entity's scattered copies, kept until its scatter settings change (render thread only).
    struct VegetationScatter { std::uint64_t key = 0; std::vector<render::VegetationInstance> instances; };
    std::unordered_map<std::uint64_t, VegetationScatter> vegetationScatter_;
    std::mutex vegetationStatesMutex_;
    std::map<juce::String, std::shared_ptr<const render::VegetationStates>> vegetationStates_;
    std::atomic<int> particleCount_{0}, particleEmitters_{0}, particleColliders_{0};   // lights used by the last frame, and the scene light entities it had   // blended objects drawn in the last sorted pass
    FrameTiming frameTiming_;
    diagnostics::Profiler renderProfiler_{ "frame" };
    std::shared_ptr<const std::vector<gameui::WorldPanel>> gameUiPanels_;
    gameui::PlaneRenderer gameUiRenderer_;
    std::atomic<int> gameUiTextureCount_{0};
    std::shared_ptr<Material> generatedMaterial_ = std::make_shared<Material>();
    std::shared_ptr<const render::FrameSnapshot> currentSnapshot_;
    // Real elapsed time since the last PublishFrameSnapshot() call, for
    // Animator playback -- deliberately separate from lastFrameTimeSeconds_
    // above (that one still measures real render-frame delta, still used
    // for freeCamera_/VR rig movement, which stays render-thread work).
    double lastSnapshotTimeSeconds_ = 0.0;
    // Message-thread-owned alongside PublishFrameSnapshot(). Dynamic Play
    // frames bypass this gate; an idle editor does not.
    bool frameSnapshotDirty_ = true;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ViewportComponent)
};

} // namespace ce
