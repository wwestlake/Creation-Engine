#include "Frust/EngineFrustHost.h"
#include "Items/ItemSystem.h"
#include "Items/Equipment.h"
#include "Animation/AnimationRig.h"
#include "Character/CharacterAppearance.h"
#include "Character/MorphCatalogueBody.h"
#include "Character/MorphCatalogueIo.h"
#include "Scene/ParticleControl.h"
#include "Frust/HostBuffers.h"
#include "Frust/SteamBridge.h"
#include "engine/deterministic_math.h"
#include "engine/terrain_lod.h"
#include "Render/Scene/Vertex.h"
#include <creation/frust/NodeLibraryLoader.h>

#include <algorithm>
#include <array>
#include <deque>
#include <thread>
#include <cstdio>
#include <mutex>
#include <string_view>
#include <type_traits>

#include "node_system/core_control_flow.h"

#include <juce_core/juce_core.h>

#include "engine/core_components.h"
#include "engine/world.h"
#include "Input/InputActionSystem.h"
#include "Physics/PhysicsComponents.h"
#include "Physics/PhysicsWorld.h"
#include "Scene/AnimatorControl.h"
#include "Scene/Components.h"

namespace ce::frust
{
namespace
{
using ObjectLifecycleHook = std::int64_t (*)(std::int64_t);
}

// The FRust host ABI has no userdata parameter. Set the context only while
// executing JIT code. A nested invocation restores its caller's world and entity.
class EngineFrustHost::CallbackScope final
{
public:
    explicit CallbackScope(EngineFrustHost& owner, std::int64_t entityId = -1)
        : host(owner), entity(entityId), previous(current) { current = this; }
    ~CallbackScope() {
        if (isDraftOwner && host.spatial_.finish) host.spatial_.finish(false);
        current = previous;
        // Data handles and uncommitted transactions never outlive the outermost script callback.
        if (previous == nullptr && host.data_) host.data_->EndScope();
    }
    CallbackScope(const CallbackScope&) = delete;
    CallbackScope& operator=(const CallbackScope&) = delete;

    EngineFrustHost& host;
    const std::int64_t entity;
    std::string variableValue, animationClip, gameId, sceneId, animationText;
    std::array<std::string, 5> gameplayText;
    std::string address, membership, newEntity, instance, playerText, definitionText, dataText, sessionText;
    std::deque<std::string> keyedIds; // every keyed id returned in this callback stays valid until it returns
    std::vector<engine::Vec3> navigationPath; // the last engine_nav_find_path / engine_nav_nearest result
    bool navigationComplete = false;
    float navigationLength = 0.0f;
    bool isDraftOwner = false;
    std::string module; // the plugin key of the code this callback runs (empty: inherited from the enclosing callback)
    [[nodiscard]] const std::string& Module() const { return module.empty() && previous != nullptr ? previous->Module() : module; }
    const char* hook = nullptr; // the hook this callback runs (null: inherited)
    [[nodiscard]] const char* Hook() const { return hook == nullptr && previous != nullptr ? previous->Hook() : hook; }
    static thread_local CallbackScope* current;

private:
    CallbackScope* const previous;
};

thread_local EngineFrustHost::CallbackScope* EngineFrustHost::CallbackScope::current = nullptr;
namespace
{
// The background job this worker thread is running (engine_job_input / engine_job_output_*); null elsewhere.
thread_local struct RunningJob { std::int64_t id; const std::vector<double>* input; std::vector<float>* floats; std::vector<std::int64_t>* ints; }* runningJob = nullptr;
} // namespace

namespace
{
// Graph trace: a host function wrapped so each call is recorded (RecordHostEffect) before it runs.
std::string TraceArgument(const char* text) { std::string s = text != nullptr ? text : ""; return s.size() > 48 ? s.substr(0, 48) + "..." : "\"" + s + "\""; }
std::string TraceArgument(bool value) { return value ? "true" : "false"; }
template <typename T> std::string TraceArgument(T value)
{
    if constexpr (std::is_floating_point_v<T>) { char text[32]; std::snprintf(text, sizeof text, "%.3g", static_cast<double>(value)); return text; }
    else if constexpr (std::is_integral_v<T>) return std::to_string(value);
    else return "?";
}
template <typename... A> std::string TraceArguments(A... arguments)
{
    std::string text;
    int index = 0;
    ((text += (index++ == 0 ? "" : ", ") + TraceArgument(arguments)), ...);
    return text;
}
template <auto Fn, typename = decltype(Fn)> struct Traced;
template <auto Fn, typename R, typename... A> struct Traced<Fn, R (*)(A...)> {
    static inline const char* name = "";
    static R Call(A... arguments) { EngineFrustHost::RecordHostEffect(name, TraceArguments(arguments...)); return Fn(arguments...); }
    static void* Register(const char* functionName) { name = functionName; return reinterpret_cast<void*>(&Call); }
};
template <auto Fn, typename R, typename... A> struct Traced<Fn, R (*)(A...) noexcept> {
    static inline const char* name = "";
    static R Call(A... arguments) { EngineFrustHost::RecordHostEffect(name, TraceArguments(arguments...)); return Fn(arguments...); }
    static void* Register(const char* functionName) { name = functionName; return reinterpret_cast<void*>(&Call); }
};
// "pod:Door#3" -> "pod Door", "game-plugin:rules" -> "plugin rules" (the logical module a runtime key belongs to).
std::string LogicalModule(const std::string& key)
{
    auto logical = key.substr(0, key.find('#'));
    if (logical.rfind("game-plugin:", 0) == 0) return "plugin " + logical.substr(12);
    if (logical.rfind("object-behavior:", 0) == 0) return "pod " + logical.substr(16);
    if (const auto colon = logical.find(':'); colon != std::string::npos) return logical.substr(0, colon) + " " + logical.substr(colon + 1);
    return logical.empty() ? std::string("default") : logical;
}
}

void EngineFrustHost::RecordHostEffect(const char* function, std::string detail)
{
    auto* scope = CallbackScope::current;
    if (scope == nullptr) return;
    auto& host = scope->host;
    TracedEffect effect;
    effect.tick = static_cast<std::int64_t>(host.world.CurrentTick());
    effect.entity = scope->entity;
    const auto& key = scope->Module();
    effect.module = LogicalModule(key);
    effect.hook = scope->Hook() != nullptr ? scope->Hook() : "";
    effect.function = function;
    effect.detail = std::move(detail);
    effect.sequence = host.effectSequence_.fetch_add(1, std::memory_order_relaxed) + 1;
    std::lock_guard lock(host.traceMutex_);
    // A behaviour Pod's node for this call: its key is "object-behavior:<pod id>" (possibly patched, "#n").
    static constexpr std::string_view behaviorPrefix = "object-behavior:";
    if (key.rfind(behaviorPrefix, 0) == 0) {
        const auto end = key.find('#');
        const auto pod = key.substr(behaviorPrefix.size(), end == std::string::npos ? std::string::npos : end - behaviorPrefix.size());
        if (const auto found = host.moduleNodes_.find(pod); found != host.moduleNodes_.end())
            if (const auto nodes = found->second.find(function); nodes != found->second.end()) effect.nodes = nodes->second;
    }
    host.traced_.push_back(std::move(effect));
    while (host.traced_.size() > kTracedEffects) host.traced_.pop_front();
}

void EngineFrustHost::setModuleNodes(const std::string& podId, std::map<std::string, std::vector<std::pair<std::int64_t, std::string>>> nodes)
{
    std::lock_guard lock(traceMutex_);
    if (nodes.empty()) moduleNodes_.erase(podId);
    else moduleNodes_[podId] = std::move(nodes);
}

std::vector<EngineFrustHost::TracedEffect> EngineFrustHost::recentEffects(std::size_t limit, const std::string& function, std::int64_t entity) const
{
    std::vector<TracedEffect> result;
    std::lock_guard lock(traceMutex_);
    for (auto it = traced_.rbegin(); it != traced_.rend() && result.size() < limit; ++it) {
        if (!function.empty() && it->function.find(function) == std::string::npos) continue;
        if (entity >= 0 && it->entity != entity) continue;
        result.push_back(*it);
    }
    return result;
}

int EngineFrustHost::profileSection(const std::string& key)
{
    if (profiler_ == nullptr) return -1;
    if (const auto found = profileSections_.find(key); found != profileSections_.end()) return found->second;
    const int section = profiler_->Section("FRust " + LogicalModule(key), "scripts");
    if (profileSections_.size() < 4096) profileSections_.emplace(key, section);
    return section;
}

EngineFrustHost* EngineFrustHost::callbackHost() noexcept
{
    return CallbackScope::current != nullptr ? &CallbackScope::current->host : nullptr;
}

EngineFrustHost::EngineFrustHost(engine::World& worldToHost, bool isServerHost)
    : world(worldToHost), serverMode(isServerHost)
{
    runtime.registerHostFunction("engine_gameplay_world_id", reinterpret_cast<void*>(&EngineFrustHost::gameplayWorld));
    runtime.registerHostFunction("engine_gameplay_player_id", reinterpret_cast<void*>(&EngineFrustHost::gameplayPlayer));
    runtime.registerHostFunction("engine_gameplay_request_name", reinterpret_cast<void*>(&EngineFrustHost::gameplayRequest));
    runtime.registerHostFunction("engine_gameplay_target_id", reinterpret_cast<void*>(&EngineFrustHost::gameplayTarget));
    runtime.registerHostFunction("engine_gameplay_read_int", reinterpret_cast<void*>(&EngineFrustHost::gameplayRead));
    runtime.registerHostFunction("engine_gameplay_write_int", Traced<&EngineFrustHost::gameplayWrite>::Register("engine_gameplay_write_int"));
    runtime.registerHostFunction("engine_gameplay_publish_int", Traced<&EngineFrustHost::gameplayPublish>::Register("engine_gameplay_publish_int"));
    runtime.registerHostFunction("engine_gameplay_submit", Traced<&EngineFrustHost::gameplaySubmit>::Register("engine_gameplay_submit"));
    runtime.registerHostFunction("engine_gameplay_write_floats", Traced<&EngineFrustHost::keyedWriteFloats>::Register("engine_gameplay_write_floats"));
    runtime.registerHostFunction("engine_gameplay_write_ints", Traced<&EngineFrustHost::keyedWriteInts>::Register("engine_gameplay_write_ints"));
    runtime.registerHostFunction("engine_gameplay_write_text", Traced<&EngineFrustHost::keyedWriteText>::Register("engine_gameplay_write_text"));
    runtime.registerHostFunction("engine_gameplay_publish_floats", Traced<&EngineFrustHost::keyedPublishFloats>::Register("engine_gameplay_publish_floats"));
    runtime.registerHostFunction("engine_gameplay_publish_ints", Traced<&EngineFrustHost::keyedPublishInts>::Register("engine_gameplay_publish_ints"));
    runtime.registerHostFunction("engine_gameplay_publish_text", Traced<&EngineFrustHost::keyedPublishText>::Register("engine_gameplay_publish_text"));
    runtime.registerHostFunction("engine_gameplay_read_floats", reinterpret_cast<void*>(&EngineFrustHost::keyedReadFloats));
    runtime.registerHostFunction("engine_gameplay_read_ints", reinterpret_cast<void*>(&EngineFrustHost::keyedReadInts));
    runtime.registerHostFunction("engine_gameplay_read_text", reinterpret_cast<void*>(&EngineFrustHost::keyedReadText));
    runtime.registerHostFunction("engine_text_byte", reinterpret_cast<void*>(&EngineFrustHost::textByte));
    runtime.registerHostFunction("engine_json_text", reinterpret_cast<void*>(&EngineFrustHost::jsonText));
    runtime.registerHostFunction("engine_json_number", reinterpret_cast<void*>(&EngineFrustHost::jsonNumber));
    runtime.registerHostFunction("engine_json_count", reinterpret_cast<void*>(&EngineFrustHost::jsonCount));
    runtime.registerHostFunction("engine_json_key", reinterpret_cast<void*>(&EngineFrustHost::jsonKey));
    runtime.registerHostFunction("engine_json_has", reinterpret_cast<void*>(&EngineFrustHost::jsonHas));
    runtime.registerHostFunction("engine_gameplay_length", reinterpret_cast<void*>(&EngineFrustHost::keyedLength));
    runtime.registerHostFunction("engine_gameplay_erase", Traced<&EngineFrustHost::keyedErase>::Register("engine_gameplay_erase"));
    registerDataFunctions();
    registerSteamFunctions();
    registerEventFunctions();
    registerItemFunctions();
    registerLedgerFunctions();
    registerNavigationFunctions();
    {
        std::size_t count = 0;
        const auto* functions = engine::dm::HostFunctions(count);
        for (std::size_t i = 0; i < count; ++i) runtime.registerHostFunction(functions[i].name, functions[i].function);
    }
    runtime.registerHostFunction("engine_gameplay_arg_count", reinterpret_cast<void*>(&EngineFrustHost::argumentCount));
    runtime.registerHostFunction("engine_gameplay_arg_kind", reinterpret_cast<void*>(&EngineFrustHost::argumentKind));
    runtime.registerHostFunction("engine_gameplay_arg_int", reinterpret_cast<void*>(&EngineFrustHost::argumentInteger));
    runtime.registerHostFunction("engine_gameplay_arg_float", reinterpret_cast<void*>(&EngineFrustHost::argumentNumber));
    runtime.registerHostFunction("engine_gameplay_arg_bool", reinterpret_cast<void*>(&EngineFrustHost::argumentBoolean));
    runtime.registerHostFunction("engine_gameplay_arg_text", reinterpret_cast<void*>(&EngineFrustHost::argumentText));
    runtime.registerHostFunction("engine_gameplay_arg_length", reinterpret_cast<void*>(&EngineFrustHost::argumentLength));
    runtime.registerHostFunction("engine_gameplay_arg_read_floats", reinterpret_cast<void*>(&EngineFrustHost::argumentReadFloats));
    runtime.registerHostFunction("engine_gameplay_arg_read_ints", reinterpret_cast<void*>(&EngineFrustHost::argumentReadInts));
    runtime.registerHostFunction("engine_session_parameters", reinterpret_cast<void*>(&EngineFrustHost::sessionParametersText));
    runtime.registerHostFunction("engine_session_parameter", reinterpret_cast<void*>(&EngineFrustHost::sessionParameter));
    runtime.registerHostFunction("engine_session_has_parameter", reinterpret_cast<void*>(&EngineFrustHost::sessionHasParameter));
    runtime.registerHostFunction("engine_spatial_address", reinterpret_cast<void*>(&EngineFrustHost::regionAt));
    runtime.registerHostFunction("engine_spatial_entity_region", reinterpret_cast<void*>(&EngineFrustHost::entityRegion));
    runtime.registerHostFunction("engine_runtime_entity_create", Traced<&EngineFrustHost::createRuntimeEntity>::Register("engine_runtime_entity_create"));
    runtime.registerHostFunction("engine_runtime_entity_create_keyed", Traced<&EngineFrustHost::createKeyedRuntimeEntity>::Register("engine_runtime_entity_create_keyed"));
    runtime.registerHostFunction("engine_runtime_keyed_id", reinterpret_cast<void*>(&EngineFrustHost::runtimeKeyedId));
    runtime.registerHostFunction("engine_runtime_entity_destroy", Traced<&EngineFrustHost::destroyRuntimeEntity>::Register("engine_runtime_entity_destroy"));
    runtime.registerHostFunction("engine_runtime_entity_set_reconstructible", reinterpret_cast<void*>(&EngineFrustHost::setRuntimeReconstructible));
    runtime.registerHostFunction("engine_runtime_entity_set_client_reconstructed", reinterpret_cast<void*>(&EngineFrustHost::setRuntimeClientReconstructed));
    runtime.registerHostFunction("engine_runtime_entity_key", reinterpret_cast<void*>(&EngineFrustHost::runtimeEntityKey));
    runtime.registerHostFunction("engine_job_submit", Traced<&EngineFrustHost::jobSubmit>::Register("engine_job_submit"));
    runtime.registerHostFunction("engine_job_id", reinterpret_cast<void*>(&EngineFrustHost::jobId));
    runtime.registerHostFunction("engine_job_input_count", reinterpret_cast<void*>(&EngineFrustHost::jobInputCount));
    runtime.registerHostFunction("engine_job_input", reinterpret_cast<void*>(&EngineFrustHost::jobInput));
    runtime.registerHostFunction("engine_job_output_floats", reinterpret_cast<void*>(&EngineFrustHost::jobOutputFloats));
    runtime.registerHostFunction("engine_job_output_ints", reinterpret_cast<void*>(&EngineFrustHost::jobOutputInts));
    runtime.registerHostFunction("engine_job_done_id", reinterpret_cast<void*>(&EngineFrustHost::jobDoneId));
    runtime.registerHostFunction("engine_job_done_tag", reinterpret_cast<void*>(&EngineFrustHost::jobDoneTag));
    runtime.registerHostFunction("engine_job_done_status", reinterpret_cast<void*>(&EngineFrustHost::jobDoneStatus));
    runtime.registerHostFunction("engine_job_read_floats", reinterpret_cast<void*>(&EngineFrustHost::jobReadFloats));
    runtime.registerHostFunction("engine_job_read_ints", reinterpret_cast<void*>(&EngineFrustHost::jobReadInts));
    runtime.registerHostFunction("engine_job_field_mesh", reinterpret_cast<void*>(&EngineFrustHost::jobFieldMesh));
    runtime.registerHostFunction("engine_runtime_entity_move", Traced<&EngineFrustHost::moveRuntimeEntity>::Register("engine_runtime_entity_move"));
    runtime.registerHostFunction("engine_runtime_entity_position", reinterpret_cast<void*>(&EngineFrustHost::entityPosition));
    runtime.registerHostFunction("engine_body_define", reinterpret_cast<void*>(&EngineFrustHost::defineBody));
    runtime.registerHostFunction("engine_body_at", reinterpret_cast<void*>(&EngineFrustHost::bodyAt));
    runtime.registerHostFunction("engine_geometry_begin", reinterpret_cast<void*>(&EngineFrustHost::geometryBegin));
    runtime.registerHostFunction("engine_geometry_vertex", reinterpret_cast<void*>(&EngineFrustHost::geometryVertex));
    runtime.registerHostFunction("engine_geometry_index", reinterpret_cast<void*>(&EngineFrustHost::geometryIndex));
    runtime.registerHostFunction("engine_geometry_finish", reinterpret_cast<void*>(&EngineFrustHost::geometryFinish));
    runtime.registerHostFunction("engine_geometry_remove", reinterpret_cast<void*>(&EngineFrustHost::geometryRemove));
    runtime.registerHostFunction("engine_geometry_submit", reinterpret_cast<void*>(&EngineFrustHost::geometrySubmit));
    runtime.registerHostFunction("engine_geometry_submit_blended", reinterpret_cast<void*>(&EngineFrustHost::geometrySubmitBlended));
    runtime.registerHostFunction("engine_geometry_submit_colored", reinterpret_cast<void*>(&EngineFrustHost::geometrySubmitColored));
    runtime.registerHostFunction("engine_field_mesh", reinterpret_cast<void*>(&EngineFrustHost::fieldMesh));
    runtime.registerHostFunction("engine_terrain_edit", Traced<&EngineFrustHost::terrainEdit>::Register("engine_terrain_edit"));
    runtime.registerHostFunction("engine_terrain_raycast", reinterpret_cast<void*>(&EngineFrustHost::terrainRaycast));
    runtime.registerHostFunction("engine_terrain_height", reinterpret_cast<void*>(&EngineFrustHost::terrainHeight));
    runtime.registerHostFunction("engine_terrain_load", reinterpret_cast<void*>(&EngineFrustHost::terrainLoad));
    runtime.registerHostFunction("engine_vegetation_count", reinterpret_cast<void*>(&EngineFrustHost::vegetationCount));
    runtime.registerHostFunction("engine_vegetation_nearest", reinterpret_cast<void*>(&EngineFrustHost::vegetationNearest));
    runtime.registerHostFunction("engine_vegetation_position", reinterpret_cast<void*>(&EngineFrustHost::vegetationPosition));
    runtime.registerHostFunction("engine_vegetation_state", reinterpret_cast<void*>(&EngineFrustHost::vegetationState));
    runtime.registerHostFunction("engine_vegetation_set_state", Traced<&EngineFrustHost::vegetationSetState>::Register("engine_vegetation_set_state"));
    runtime.registerHostFunction("engine_vegetation_modified", reinterpret_cast<void*>(&EngineFrustHost::vegetationModified));
    runtime.registerHostFunction("engine_lod_level", reinterpret_cast<void*>(&EngineFrustHost::lodLevel));
    runtime.registerHostFunction("engine_lod_seams", reinterpret_cast<void*>(&EngineFrustHost::lodSeams));
    runtime.registerHostFunction("engine_current_tick", reinterpret_cast<void*>(&EngineFrustHost::currentTick));
    runtime.registerHostFunction("engine_runtime_is_server", reinterpret_cast<void*>(&EngineFrustHost::runtimeIsServer));
    runtime.registerHostFunction("engine_first_transform_entity", reinterpret_cast<void*>(&EngineFrustHost::firstTransformEntity));
    runtime.registerHostFunction("engine_current_object_entity", reinterpret_cast<void*>(&EngineFrustHost::currentObjectEntity));
    runtime.registerHostFunction("engine_entity_find_by_name", reinterpret_cast<void*>(&EngineFrustHost::entityFindByName));
    runtime.registerHostFunction("engine_entity_find_by_instance_id", reinterpret_cast<void*>(&EngineFrustHost::entityFindByInstanceId));
    runtime.registerHostFunction("engine_set_position_x", Traced<&EngineFrustHost::setPositionX>::Register("engine_set_position_x"));
    runtime.registerHostFunction("engine_set_material_color_parameter", Traced<&EngineFrustHost::setMaterialColorParameter>::Register("engine_set_material_color_parameter"));
    runtime.registerHostFunction("engine_set_material_scalar_parameter", Traced<&EngineFrustHost::setMaterialScalarParameter>::Register("engine_set_material_scalar_parameter"));
    runtime.registerHostFunction("engine_set_material_opacity", Traced<&EngineFrustHost::setMaterialOpacity>::Register("engine_set_material_opacity"));
    runtime.registerHostFunction("engine_client_light_set", Traced<&EngineFrustHost::clientLightSet>::Register("engine_client_light_set"));
    runtime.registerHostFunction("engine_client_light_color", reinterpret_cast<void*>(&EngineFrustHost::clientLightColor));
    runtime.registerHostFunction("engine_client_particles_play", Traced<&EngineFrustHost::clientParticlesPlay>::Register("engine_client_particles_play"));
    runtime.registerHostFunction("engine_client_particles_burst", Traced<&EngineFrustHost::clientParticlesBurst>::Register("engine_client_particles_burst"));
    runtime.registerHostFunction("engine_client_particles_restart", Traced<&EngineFrustHost::clientParticlesRestart>::Register("engine_client_particles_restart"));
    runtime.registerHostFunction("engine_client_particles_rate", Traced<&EngineFrustHost::clientParticlesRate>::Register("engine_client_particles_rate"));
    runtime.registerHostFunction("engine_client_decal_opacity", Traced<&EngineFrustHost::clientDecalOpacity>::Register("engine_client_decal_opacity"));
    runtime.registerHostFunction("engine_client_decal_frame", Traced<&EngineFrustHost::clientDecalFrame>::Register("engine_client_decal_frame"));
    runtime.registerHostFunction("engine_client_particles_spawn", Traced<&EngineFrustHost::clientParticlesSpawn>::Register("engine_client_particles_spawn"));
    runtime.registerHostFunction("engine_request_scene_transition", Traced<&EngineFrustHost::requestSceneTransition>::Register("engine_request_scene_transition"));
    runtime.registerHostFunction("engine_active_game_id", reinterpret_cast<void*>(&EngineFrustHost::activeGameId));
    runtime.registerHostFunction("engine_active_scene_id", reinterpret_cast<void*>(&EngineFrustHost::activeSceneId));
    runtime.registerHostFunction("pod_get_variable_bool", reinterpret_cast<void*>(&EngineFrustHost::podGetVariableBool));
    runtime.registerHostFunction("pod_set_variable_bool", reinterpret_cast<void*>(&EngineFrustHost::podSetVariableBool));
    runtime.registerHostFunction("pod_get_variable_int", reinterpret_cast<void*>(&EngineFrustHost::podGetVariableInt));
    runtime.registerHostFunction("pod_set_variable_int", reinterpret_cast<void*>(&EngineFrustHost::podSetVariableInt));
    runtime.registerHostFunction("pod_get_variable_string", reinterpret_cast<void*>(&EngineFrustHost::podGetVariableString));
    runtime.registerHostFunction("pod_set_variable_string", reinterpret_cast<void*>(&EngineFrustHost::podSetVariableString));
    runtime.registerHostFunction("engine_asset_exists", reinterpret_cast<void*>(&EngineFrustHost::assetExists));
    runtime.registerHostFunction("engine_content_text", reinterpret_cast<void*>(&EngineFrustHost::contentText));
    runtime.registerHostFunction("engine_text_lookup", reinterpret_cast<void*>(&EngineFrustHost::textLookup));
    runtime.registerHostFunction("engine_anim_set_active_clip", Traced<&EngineFrustHost::animSetActiveClip>::Register("engine_anim_set_active_clip"));
    runtime.registerHostFunction("engine_anim_crossfade_to", Traced<&EngineFrustHost::animCrossfadeTo>::Register("engine_anim_crossfade_to"));
    runtime.registerHostFunction("engine_anim_set_playback_speed_permille", reinterpret_cast<void*>(&EngineFrustHost::animSetPlaybackSpeedPerMille));
    runtime.registerHostFunction("engine_anim_get_active_clip_name", reinterpret_cast<void*>(&EngineFrustHost::animGetActiveClipName));
    runtime.registerHostFunction("engine_anim_get_clip_duration_millis", reinterpret_cast<void*>(&EngineFrustHost::animGetClipDurationMillis));
    runtime.registerHostFunction("engine_anim_is_blending", reinterpret_cast<void*>(&EngineFrustHost::animIsBlending));
    runtime.registerHostFunction("engine_input_is_action_active", reinterpret_cast<void*>(&EngineFrustHost::inputIsActionActive));
    runtime.registerHostFunction("engine_input_was_action_pressed", reinterpret_cast<void*>(&EngineFrustHost::inputWasActionPressed));
    runtime.registerHostFunction("engine_input_was_action_released", reinterpret_cast<void*>(&EngineFrustHost::inputWasActionReleased));
    runtime.registerHostFunction("engine_input_get_action_value_permille", reinterpret_cast<void*>(&EngineFrustHost::inputGetActionValuePerMille));
    runtime.registerHostFunction("engine_physics_set_rigid_body", reinterpret_cast<void*>(&EngineFrustHost::physicsSetRigidBody));
    runtime.registerHostFunction("engine_physics_set_collider_shape", reinterpret_cast<void*>(&EngineFrustHost::physicsSetColliderShape));
    runtime.registerHostFunction("engine_physics_apply_force", Traced<&EngineFrustHost::physicsApplyForce>::Register("engine_physics_apply_force"));
    runtime.registerHostFunction("engine_physics_apply_impulse", Traced<&EngineFrustHost::physicsApplyImpulse>::Register("engine_physics_apply_impulse"));
    runtime.registerHostFunction("engine_physics_set_linear_velocity", Traced<&EngineFrustHost::physicsSetLinearVelocity>::Register("engine_physics_set_linear_velocity"));
    runtime.registerHostFunction("engine_physics_get_linear_velocity_x", reinterpret_cast<void*>(&EngineFrustHost::physicsGetLinearVelocityX));
    runtime.registerHostFunction("engine_physics_get_linear_velocity_y", reinterpret_cast<void*>(&EngineFrustHost::physicsGetLinearVelocityY));
    runtime.registerHostFunction("engine_physics_get_linear_velocity_z", reinterpret_cast<void*>(&EngineFrustHost::physicsGetLinearVelocityZ));
    runtime.registerHostFunction("engine_physics_raycast", reinterpret_cast<void*>(&EngineFrustHost::physicsRaycast));
    runtime.registerHostFunction("engine_physics_raycast_hit_entity", reinterpret_cast<void*>(&EngineFrustHost::physicsRaycastHitEntity));
    runtime.registerHostFunction("engine_physics_raycast_hit_distance", reinterpret_cast<void*>(&EngineFrustHost::physicsRaycastHitDistance));
    runtime.registerHostFunction("engine_physics_raycast_normal_x", reinterpret_cast<void*>(&EngineFrustHost::physicsRaycastNormalX));
    runtime.registerHostFunction("engine_physics_raycast_normal_y", reinterpret_cast<void*>(&EngineFrustHost::physicsRaycastNormalY));
    runtime.registerHostFunction("engine_physics_raycast_normal_z", reinterpret_cast<void*>(&EngineFrustHost::physicsRaycastNormalZ));
    runtime.registerHostFunction("engine_client_app_length", reinterpret_cast<void*>(&EngineFrustHost::clientAppLength));
    runtime.registerHostFunction("engine_client_app_value", reinterpret_cast<void*>(&EngineFrustHost::clientAppValue));
    runtime.registerHostFunction("engine_client_app_int", reinterpret_cast<void*>(&EngineFrustHost::clientAppInt));
    runtime.registerHostFunction("engine_client_app_text", reinterpret_cast<void*>(&EngineFrustHost::clientAppText));
    runtime.registerHostFunction("engine_client_app_read_ints", reinterpret_cast<void*>(&EngineFrustHost::clientAppReadInts));
    runtime.registerHostFunction("engine_client_field_mesh", reinterpret_cast<void*>(&EngineFrustHost::clientFieldMesh));
    runtime.registerHostFunction("engine_client_job_field_mesh", reinterpret_cast<void*>(&EngineFrustHost::clientJobFieldMesh));
    runtime.registerHostFunction("engine_client_field_remove", reinterpret_cast<void*>(&EngineFrustHost::clientFieldRemove));
    runtime.registerHostFunction("engine_client_field_count", reinterpret_cast<void*>(&EngineFrustHost::clientFieldCount));
    runtime.registerHostFunction("engine_client_cache_write", reinterpret_cast<void*>(&EngineFrustHost::clientCacheWrite));
    runtime.registerHostFunction("engine_client_cache_read", reinterpret_cast<void*>(&EngineFrustHost::clientCacheRead));
    runtime.registerHostFunction("engine_client_cache_delete", reinterpret_cast<void*>(&EngineFrustHost::clientCacheDelete));
    runtime.registerHostFunction("engine_client_leave_game", reinterpret_cast<void*>(&EngineFrustHost::clientLeaveGame));
    runtime.registerHostFunction("engine_client_decor_spawn", Traced<&EngineFrustHost::clientDecorSpawn>::Register("engine_client_decor_spawn"));
    runtime.registerHostFunction("engine_client_decor_move", reinterpret_cast<void*>(&EngineFrustHost::clientDecorMove));
    runtime.registerHostFunction("engine_client_decor_destroy", Traced<&EngineFrustHost::clientDecorDestroy>::Register("engine_client_decor_destroy"));
    runtime.registerHostFunction("engine_client_decor_count", reinterpret_cast<void*>(&EngineFrustHost::clientDecorCount));
    runtime.registerHostFunction("engine_client_player_position", reinterpret_cast<void*>(&EngineFrustHost::clientPlayerPosition));
    runtime.registerHostFunction("engine_client_env_set", Traced<&EngineFrustHost::clientEnvironmentSet>::Register("engine_client_env_set"));
    runtime.registerHostFunction("engine_client_audio_play", Traced<&EngineFrustHost::clientAudioPlay>::Register("engine_client_audio_play"));
    runtime.registerHostFunction("engine_client_audio_stop", Traced<&EngineFrustHost::clientAudioStop>::Register("engine_client_audio_stop"));
    runtime.registerHostFunction("engine_client_audio_move", reinterpret_cast<void*>(&EngineFrustHost::clientAudioMove));
    runtime.registerHostFunction("engine_client_audio_set", reinterpret_cast<void*>(&EngineFrustHost::clientAudioSet));
    runtime.registerHostFunction("engine_client_audio_bus", reinterpret_cast<void*>(&EngineFrustHost::clientAudioBus));
    runtime.registerHostFunction("engine_client_audio_voices", reinterpret_cast<void*>(&EngineFrustHost::clientAudioVoices));
    runtime.registerHostFunction("engine_client_sequence_play", Traced<&EngineFrustHost::clientSequencePlay>::Register("engine_client_sequence_play"));
    runtime.registerHostFunction("engine_client_sequence_stop", reinterpret_cast<void*>(&EngineFrustHost::clientSequenceStop));
    runtime.registerHostFunction("engine_client_sequence_playing", reinterpret_cast<void*>(&EngineFrustHost::clientSequencePlaying));
    runtime.registerHostFunction("engine_client_sequence_poll", reinterpret_cast<void*>(&EngineFrustHost::clientSequencePoll));
    runtime.registerHostFunction("engine_object_spawn", Traced<&EngineFrustHost::spawnObject>::Register("engine_object_spawn"));
    runtime.registerHostFunction("engine_object_definition_count", reinterpret_cast<void*>(&EngineFrustHost::objectDefinitionCount));
    runtime.registerHostFunction("engine_object_definition_id", reinterpret_cast<void*>(&EngineFrustHost::objectDefinitionId));
    runtime.registerHostFunction("engine_player_count", reinterpret_cast<void*>(&EngineFrustHost::playerCount));
    runtime.registerHostFunction("engine_player_id", reinterpret_cast<void*>(&EngineFrustHost::playerId));
    runtime.registerHostFunction("engine_player_entity", reinterpret_cast<void*>(&EngineFrustHost::playerEntity));
    runtime.registerHostFunction("engine_player_online", reinterpret_cast<void*>(&EngineFrustHost::playerOnline));
    runtime.registerHostFunction("engine_player_place", Traced<&EngineFrustHost::playerPlace>::Register("engine_player_place"));
    runtime.registerHostFunction("engine_player_permissions", reinterpret_cast<void*>(&EngineFrustHost::playerPermissions));
    runtime.registerHostFunction("engine_player_flag", Traced<&EngineFrustHost::playerFlag>::Register("engine_player_flag"));
    runtime.registerHostFunction("engine_player_suspicion", reinterpret_cast<void*>(&EngineFrustHost::playerSuspicion));
    runtime.registerHostFunction("engine_player_remove", Traced<&EngineFrustHost::playerRemove>::Register("engine_player_remove"));
    runtime.registerHostFunction("engine_gameplay_scope_player", reinterpret_cast<void*>(&EngineFrustHost::scopePlayer));
    runtime.registerHostFunction("engine_entity_list", reinterpret_cast<void*>(&EngineFrustHost::entityList));
    runtime.registerHostFunction("engine_entity_set_transform", Traced<&EngineFrustHost::entitySetTransform>::Register("engine_entity_set_transform"));
    runtime.registerHostFunction("engine_entity_transform", reinterpret_cast<void*>(&EngineFrustHost::entityTransform));
    runtime.registerHostFunction("engine_entity_instance_id", reinterpret_cast<void*>(&EngineFrustHost::entityInstanceId));
    runtime.registerHostFunction("engine_physics_overlap", reinterpret_cast<void*>(&EngineFrustHost::physicsOverlap));
    runtime.registerHostFunction("engine_physics_contents", reinterpret_cast<void*>(&EngineFrustHost::physicsContents));
    runtime.registerHostFunction("engine_physics_contains", reinterpret_cast<void*>(&EngineFrustHost::physicsContains));
    runtime.registerHostFunction("engine_entity_attach", Traced<&EngineFrustHost::entityAttach>::Register("engine_entity_attach"));
    runtime.registerHostFunction("engine_entity_detach", Traced<&EngineFrustHost::entityDetach>::Register("engine_entity_detach"));
    runtime.registerHostFunction("engine_joint_create", Traced<&EngineFrustHost::jointCreate>::Register("engine_joint_create"));
    runtime.registerHostFunction("engine_joint_destroy", Traced<&EngineFrustHost::jointDestroy>::Register("engine_joint_destroy"));
    runtime.registerHostFunction("engine_joint_motor", reinterpret_cast<void*>(&EngineFrustHost::jointMotor));
    runtime.registerHostFunction("engine_joint_servo", reinterpret_cast<void*>(&EngineFrustHost::jointServo));
    runtime.registerHostFunction("engine_joint_at_goal", reinterpret_cast<void*>(&EngineFrustHost::jointAtGoal));
    runtime.registerHostFunction("engine_joint_position", reinterpret_cast<void*>(&EngineFrustHost::jointPosition));
    runtime.registerHostFunction("engine_joint_live", reinterpret_cast<void*>(&EngineFrustHost::jointLive));

    // Real, pre-existing gap fixed here: control-flow/Event/Variable node
    // types were only ever registered into PodEditorPanel's own palette
    // registry (a throwaway NodeTypeRegistry built fresh each time,
    // CopyRegistry()), never into nodeLibraries_ -- the registry
    // CompileBehaviorGraphToFrust actually receives. lowerExecChain()
    // requires libraries.FindNodeType() to succeed for every node it
    // walks, including the entry node itself, so a graph using ANY of
    // these node types could never actually compile in the running app,
    // only in NodeSystemSmoke.cpp's own separately-constructed test
    // registry. Found while wiring up Phase 4/5 of the Node/Behavior
    // Graph Foundations plan.
    {
        node_system::NodeTypeRegistry structuralTypes;
        node_system::RegisterCoreControlFlowNodes(structuralTypes);
        node_system::RegisterCoreEventNodes(structuralTypes);
        node_system::RegisterCoreVariableNodes(structuralTypes);
        node_system::RegisterCoreCapabilityNodes(structuralTypes);
        node_system::RegisterCoreAnimationNodes(structuralTypes);
        node_system::RegisterCoreInputNodes(structuralTypes);
        node_system::RegisterCorePhysicsNodes(structuralTypes);

        node_system::NodeLibraryDescriptor library;
        library.id = "core-structural";
        library.displayName = "Core Structural Nodes";
        library.description = "Control-flow, Event, and Variable nodes native to NodeSystem itself -- not FRust-reflected.";
        library.target = node_system::GraphTarget::Behavior;
        for (const auto& [name, descriptor] : structuralTypes.Types())
            library.nodeTypes.push_back(descriptor);

        std::string libraryError;
        nodeLibraries_.Register(std::move(library), &libraryError);
    }
}

EngineFrustHost::~EngineFrustHost()
{
    const CallbackScope scope(*this);
    releaseModuleJobs({});
    runtime.unloadAll();
}

bool EngineFrustHost::load(const std::string& pluginPath, std::string& error)
{
    const CallbackScope scope(*this);
    if (!runtime.load(pluginPath, error)) {
        return false;
    }
    if (registerNodeLibraries(creation::frust::PluginRuntime::defaultPluginKey, error)) {
        return true;
    }
    runtime.unload();
    return false;
}

bool EngineFrustHost::loadBundled(std::string& error)
{
    const CallbackScope scope(*this);
    const auto executable = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
    const auto plugins = executable.getParentDirectory().getChildFile("plugins");
    const auto pluginFile = plugins.getChildFile("EngineLifecycle.frust");
    const auto coreNodesFile = plugins.getChildFile("CoreNodes.frust");
    if (!pluginFile.existsAsFile() || !coreNodesFile.existsAsFile()) {
        error = "Bundled EngineLifecycle.frust plugin was not found beside the executable.";
        return false;
    }
    if (!load(pluginFile.getFullPathName().toStdString(), error)) return false;
    constexpr const char* coreNodesKey = "built-in:core-nodes";
    if (!runtime.load(coreNodesKey, coreNodesFile.getFullPathName().toStdString(), error)) return false;
    if (registerNodeLibraries(coreNodesKey, error)) return true;
    runtime.unload(coreNodesKey);
    return false;
}

bool EngineFrustHost::loadObjectBehavior(const std::string& podId, const std::string& pluginPath, std::string& error)
{
    const CallbackScope scope(*this);
    if (podId.empty()) {
        error = "An object behavior needs a non-empty pod identifier.";
        return false;
    }
    const auto key = behaviorKey(podId);
    if (!runtime.load(key, pluginPath, error)) {
        return false;
    }
    if (registerNodeLibraries(key, error)) {
        return true;
    }
    runtime.unload(key);
    return false;
}

namespace
{
using SiblingRecord = std::shared_ptr<std::map<std::string, std::string>>;

// The compile request for a behavior Pod's generated source. Every sibling module the compiler reads is recorded, so a live
// patch can tell whether anything the running build was made from has changed.
::frust::CompileRequest BehaviorRequest(const std::string& podId, const std::string& source,
                                        const EngineFrustHost::ReadModule& readModule, const SiblingRecord& record)
{
    ::frust::CompileRequest request;
    request.sources.push_back({ podId + ".frust", source });
    request.siblingFiles = [readModule, record](const std::string& name, std::string& contents) {
        const auto module = juce::String(name).replaceCharacter('\\', '/').fromLastOccurrenceOf("/", false, false);
        if (!module.endsWith(".frust") || module.containsAnyOf(":") || module.startsWith("."))
            return false;
        bool found = false;
        // The built-in library is the same module used by the graph editor.
        if (module != "CoreNodesLibrary.frust") {
            found = readModule && readModule(module.toStdString(), contents);
        } else {
            const auto executable = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
            const auto file = executable.getSiblingFile("plugins").getChildFile(module);
            found = file.existsAsFile();
            if (found) contents = file.loadFileAsString().toStdString();
        }
        if (found && record) (*record)[name] = contents;
        return found;
    };
    return request;
}

::frust::CompileRequest PluginRequest(const std::string& name, const std::string& source,
                                      const EngineFrustHost::ReadModule& readModule, const SiblingRecord& record)
{
    ::frust::CompileRequest request;
    // Every FRust plugin carries a manifest; a game plugin's is its descriptor, so a module need not repeat it.
    const auto manifest = source.find("manifest \"") == std::string::npos
        ? "manifest \"{\\\"name\\\":\\\"" + name + "\\\",\\\"version\\\":\\\"1.0.0\\\",\\\"intendedApplications\\\":[\\\"creation-engine\\\"]}\";\n"
        : std::string{};
    request.sources.push_back({ name + ".frust", manifest + source });
    request.siblingFiles = [readModule, record](const std::string& file, std::string& contents) {
        const auto module = juce::String(file).replaceCharacter('\\', '/').fromLastOccurrenceOf("/", false, false);
        const bool found = module.endsWith(".frust") && !module.containsAnyOf(":") && !module.startsWith(".") && readModule
                           && readModule(module.toStdString(), contents);
        if (found && record) (*record)[file] = contents;
        return found;
    };
    return request;
}
} // namespace

bool EngineFrustHost::loadObjectBehaviorSource(const std::string& podId, const std::string& source,
                                                const ReadModule& readModule, std::string& error)
{
    const CallbackScope scope(*this);
    const auto record = std::make_shared<std::map<std::string, std::string>>();
    const auto logical = "object-behavior:" + podId;
    if (!runtime.loadSource(runtimeKey(logical), BehaviorRequest(podId, source, readModule, record), error)) return false;
    moduleBuilds_[logical] = ModuleBuild{ source, *record };
    return true;
}

bool EngineFrustHost::loadGamePlugin(const std::string& name, const std::string& source, const ReadModule& readModule, std::string& error)
{
    const CallbackScope scope(*this);
    const auto record = std::make_shared<std::map<std::string, std::string>>();
    const auto logical = "game-plugin:" + name;
    if (!runtime.loadSource(runtimeKey(logical), PluginRequest(name, source, readModule, record), error)) return false;
    moduleBuilds_[logical] = ModuleBuild{ source, *record };
    gamePlugins_.push_back(name);
    return true;
}

bool EngineFrustHost::cacheGamePlugin(const std::string& name, const std::string& source,
                                      const ReadModule& readModule, std::string& error)
{
    auto plugin = frust_plugin_host::loadFromSource(PluginRequest(name, source, readModule, {}));
    if (plugin == nullptr) {
        error = frust_plugin_last_error();
        return false;
    }
    // Leave the native object in the cache without running any gameplay hooks.
    frust_plugin_unload(plugin);
    return true;
}

std::string EngineFrustHost::runtimeKey(const std::string& logical) const
{
    const auto found = activeKeys_.find(logical);
    return found != activeKeys_.end() ? found->second : logical;
}

EngineFrustHost::PatchOutcome EngineFrustHost::patchModule(const std::string& logical, const std::string& source,
                                                           ::frust::CompileRequest request,
                                                           const std::shared_ptr<std::map<std::string, std::string>>& record,
                                                           std::string& error)
{
    const auto found = moduleBuilds_.find(logical);
    if (found == moduleBuilds_.end()) return PatchOutcome::notLoaded;
    const auto oldKey = runtimeKey(logical);
    // Unchanged: the same source, and every sibling module the running build read still reads the same. A module a panic
    // disabled is rebuilt even from the same source.
    bool same = found->second.source == source && runtime.isLoaded(oldKey);
    for (auto sibling = found->second.siblings.begin(); same && sibling != found->second.siblings.end(); ++sibling) {
        std::string now;
        same = request.siblingFiles && request.siblingFiles(sibling->first, now) && now == sibling->second;
    }
    if (same) return PatchOutcome::unchanged;

    // The new build loads beside the old one; only when it compiled and loaded does it replace it.
    record->clear();
    const auto newKey = logical + "#" + std::to_string(++patchGeneration_);
    if (!runtime.loadSource(newKey, request, error)) return PatchOutcome::failed;
    unloadModule(oldKey);
    activeKeys_[logical] = newKey;
    found->second = ModuleBuild{ source, *record };
    ++patchCount_;
    return PatchOutcome::patched;
}

EngineFrustHost::PatchOutcome EngineFrustHost::patchObjectBehaviorSource(const std::string& podId, const std::string& source,
                                                                         const ReadModule& readModule, std::int64_t tick,
                                                                         std::string& error)
{
    const CallbackScope scope(*this);
    const auto record = std::make_shared<std::map<std::string, std::string>>();
    const auto outcome = patchModule("object-behavior:" + podId, source, BehaviorRequest(podId, source, readModule, record), record, error);
    if (outcome != PatchOutcome::patched) return outcome;
    const auto key = behaviorKey(podId);
    const auto hook = reinterpret_cast<ObjectLifecycleHook>(runtime.getFunction(key, "on_reload"));
    if (hook == nullptr) return outcome;
    for (const auto& [entityId, pod] : attachedObjectBehaviors()) {
        if (pod != podId || !runtime.isLoaded(key)) continue;
        CallbackScope objectScope(*this, entityId);
        objectScope.module = key;
        if (const auto fault = creation::frust::RunGuarded(key, [&] { (void)hook(tick); })) disableFaultedModule(key, *fault);
    }
    return outcome;
}

EngineFrustHost::PatchOutcome EngineFrustHost::patchGamePlugin(const std::string& name, const std::string& source,
                                                               const ReadModule& readModule, std::int64_t tick, std::string& error)
{
    const CallbackScope scope(*this);
    const auto record = std::make_shared<std::map<std::string, std::string>>();
    const auto outcome = patchModule("game-plugin:" + name, source, PluginRequest(name, source, readModule, record), record, error);
    if (outcome != PatchOutcome::patched) return outcome;
    const auto key = runtimeKey("game-plugin:" + name);
    if (const auto hook = reinterpret_cast<ObjectLifecycleHook>(runtime.getFunction(key, "on_reload"))) {
        CallbackScope pluginScope(*this);
        pluginScope.module = key;
        if (const auto fault = creation::frust::RunGuarded(key, [&] { (void)hook(tick); })) disableFaultedModule(key, *fault);
    }
    return outcome;
}

void EngineFrustHost::unloadGamePlugin(const std::string& name)
{
    const CallbackScope scope(*this);
    const auto logical = "game-plugin:" + name;
    unloadModule(runtimeKey(logical));
    activeKeys_.erase(logical);
    moduleBuilds_.erase(logical);
    gamePlugins_.erase(std::remove(gamePlugins_.begin(), gamePlugins_.end(), name), gamePlugins_.end());
}

void EngineFrustHost::callPluginHook(const char* hook, std::int64_t recipient, std::int64_t tick)
{
    for (const auto& name : gamePlugins_) {
        const auto key = runtimeKey("game-plugin:" + name);
        const auto fn = reinterpret_cast<ObjectLifecycleHook>(runtime.getFunction(key, hook));
        if (fn == nullptr) continue;
        CallbackScope scope(*this, recipient);
        scope.module = key;
        scope.hook = hook;
        const auto started = diagnostics::Profiler::Clock::now();
        const auto fault = creation::frust::RunGuarded(key, [&] { (void)fn(tick); });
        if (profiler_ != nullptr)
            profiler_->Add(profileSection(key), std::chrono::duration<double, std::milli>(diagnostics::Profiler::Clock::now() - started).count());
        if (fault) disableFaultedModule(key, *fault);
    }
}

std::int64_t EngineFrustHost::dispatch(EngineFrustEvent event, std::int64_t argument)
{
    const CallbackScope scope(*this);
    std::int64_t result = 0;
    if (const auto fault = creation::frust::RunGuarded("default", [&] { result = runtime.callEvent(static_cast<std::int64_t>(event), argument); })) {
        disableFaultedModule("", *fault);
        return 0;
    }
    return result;
}

void EngineFrustHost::disableFaultedModule(const std::string& key, const creation::frust::InvocationFault& fault)
{
    moduleFaults_.push_back((key.empty() ? std::string("default") : key) + ": " + fault.message);
    juce::Logger::writeToLog("FRust module '" + juce::String(key.empty() ? "default" : key) + "' disabled after a panic: " + juce::String(fault.message));
    releaseModuleJobs(key);
    if (key.empty()) runtime.unload();
    else runtime.unload(key);
}

void EngineFrustHost::prepareLevel(std::int64_t tick)
{
    for (const auto& [entityId, podId] : attachedObjectBehaviors()) {
        ensureObjectLifecycle(entityId, podId, tick);
    }
}

void EngineFrustHost::beginPlay(std::int64_t tick)
{
    if (playActive) {
        return;
    }

    playActive = true;
    dispatch(EngineFrustEvent::simulationStarted, tick);
    prepareLevel(tick);
}

void EngineFrustHost::tick(std::int64_t tick)
{
    prePhysicsTick(tick);
    postPhysicsTick(tick);
}

void EngineFrustHost::prePhysicsTick(std::int64_t tick)
{
    if (!playActive) {
        return;
    }

    dispatch(EngineFrustEvent::simulationTick, tick);
    callPluginHook("on_tick", -1, tick);
    // Input Combo Events plan: fetched once per tick() call, not once per
    // (entity, pod) pair below -- InputActionSystem::PollOncePerFrame()
    // already ran this same tick (MainComponent::timerCallback, before
    // Simulation::Step/FoundationGameplay::Step/this call), so this is
    // exactly "collected and held until start of the frame, available to
    // everything that runs before OpenGL."
    const auto firedCombos = inputActionSystem_ != nullptr ? inputActionSystem_->FiredCombos() : juce::StringArray{};
    for (const auto& [entityId, podId] : attachedObjectBehaviors())
    {
        ensureObjectLifecycle(entityId, podId, tick);
        if (!objectLifecycles[entityId].playingPods.contains(podId)) {
            continue;
        }
        // Animation Control plan Phase 3: BehaviorPaused freezes just this
        // entity's on_tick -- lifecycle hooks above (on_spawn/on_begin_play)
        // still ran normally, so a later un-pause doesn't need to re-fire
        // one-time setup. The rest of the world (and this entity's own
        // already-commanded animation, sampled independently in
        // ViewportComponent) keeps running.
        if (isBehaviorPaused(entityId)) {
            continue;
        }
        invokeObjectHook(entityId, podId, "on_tick", EngineFrustEvent::simulationTick, tick);
        for (const auto& comboName : firedCombos) {
            // Same derivation PodEditorPanel.cpp's compile pass uses (via
            // this identical function) -- a hand-rolled "on_action_" +
            // name here would silently diverge from the compiled hook
            // name the moment a combo's display name needs sanitizing
            // (spaces, punctuation) for FRust identifier rules.
            const auto hookName = node_system::EventNodeFrustFunctionName("core.input.combo." + comboName.toStdString());
            if (!hookName.empty()) {
                invokeObjectHook(entityId, podId, hookName.c_str(), EngineFrustEvent::simulationTick, tick);
            }
        }
    }
}

void EngineFrustHost::postPhysicsTick(std::int64_t tick)
{
    if (physicsWorld_ == nullptr)
        return;
    // New contacts are drained even when nothing plays, so a later play does not answer stale ones.
    const auto impacts = physicsWorld_->DrainImpactEvents();
    if (!playActive)
        return;

    // Each new contact with the physical materials of both bodies (the Collider's material; empty is "default").
    std::vector<ContactInfo> contacts;
    contacts.reserve(impacts.size());
    {
        std::lock_guard<std::mutex> lock(world.RegistryMutex());
        auto& registry = world.Registry();
        const auto materialOf = [&](std::int64_t id) -> std::string {
            const auto entity = static_cast<entt::entity>(id);
            const auto* collider = id >= 0 && registry.valid(entity) ? registry.try_get<physics::ColliderComponent>(entity) : nullptr;
            return collider != nullptr && !collider->material.empty() ? collider->material : std::string("default");
        };
        for (const auto& impact : impacts) {
            ContactInfo contact;
            contact.valid = true;
            contact.entityA = impact.entityA;
            contact.entityB = impact.entityB;
            contact.point = { impact.pointX, impact.pointY, impact.pointZ };
            contact.normal = { impact.normalX, impact.normalY, impact.normalZ };
            contact.speed = impact.speed;
            contact.impulse = impact.impulse;
            contact.materialA = materialOf(impact.entityA);
            contact.materialB = materialOf(impact.entityB);
            contacts.push_back(std::move(contact));
        }
    }
    const auto contactFor = [&](std::int64_t a, std::int64_t b) -> const ContactInfo* {
        for (const auto& contact : contacts)
            if ((contact.entityA == a && contact.entityB == b) || (contact.entityA == b && contact.entityB == a)) return &contact;
        return nullptr;
    };

    const auto collisionEvents = physicsWorld_->DrainCollisionEvents();
    for (const auto& [entityId, podId] : attachedObjectBehaviors())
    {
        if (!objectLifecycles[entityId].playingPods.contains(podId) || isBehaviorPaused(entityId))
            continue;
        for (const auto& collisionEvent : collisionEvents) {
            if (collisionEvent.entityA != entityId && collisionEvent.entityB != entityId) {
                continue;
            }
            const char* typeName = collisionEvent.kind == physics::CollisionEvent::Kind::Begin ? "core.physics.onCollisionEnter"
                                  : collisionEvent.kind == physics::CollisionEvent::Kind::Persist ? "core.physics.onCollisionStay"
                                                                                                   : "core.physics.onCollisionExit";
            const auto hookName = node_system::EventNodeFrustFunctionName(typeName);
            if (!hookName.empty()) {
                // A new contact carries its point, normal, speed and materials (engine_contact_*).
                const auto* contact = collisionEvent.kind == physics::CollisionEvent::Kind::Begin
                    ? contactFor(collisionEvent.entityA, collisionEvent.entityB) : nullptr;
                currentContact_ = contact != nullptr ? *contact : ContactInfo{};
                invokeObjectHook(entityId, podId, hookName.c_str(), EngineFrustEvent::simulationTick, tick);
                currentContact_ = {};
            }
        }
    }

    // Game plugins hear every new contact that moved at all: on_impact(tick), the contact read with engine_contact_*.
    for (const auto& contact : contacts) {
        if (contact.speed < 0.05f) continue;
        currentContact_ = contact;
        callPluginHook("on_impact", contact.entityA, tick);
    }
    currentContact_ = {};
    respondToImpacts(contacts, tick);
}

namespace
{
// Builds an engine-owned transient event through the session's event bindings.
struct EngineEvent {
    const EngineFrustHost::EventBindings& e;
    bool ok;
    EngineEvent(const EngineFrustHost::EventBindings& bindings, const char* name)
        : e(bindings), ok(bindings.begin && bindings.add && bindings.send && bindings.begin(name)) {}
    EngineEvent& integer(std::int64_t v) { ok = ok && e.add(0, v, 0.0, {}, {}); return *this; }
    EngineEvent& number(double v) { ok = ok && std::isfinite(v) && e.add(1, 0, v, {}, {}); return *this; }
    EngineEvent& text(const std::string& v) { ok = ok && e.add(3, 0, 0.0, v, {}); return *this; }
    EngineEvent& floats(const std::array<float, 3>& v) { return floatList(v.data(), 3); }
    EngineEvent& floatList(const float* values, std::size_t count)
    {
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(values);
        ok = ok && count > 0 && e.add(4, 0, 0.0, {}, std::vector<std::uint8_t>(bytes, bytes + sizeof(float) * count));
        return *this;
    }
    EngineEvent& integerList(const std::vector<std::int64_t>& values)
    {
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(values.data());
        ok = ok && !values.empty() && e.add(5, 0, 0.0, {}, std::vector<std::uint8_t>(bytes, bytes + sizeof(std::int64_t) * values.size()));
        return *this;
    }
    bool send(const std::string& audience) { return ok && e.send(audience); }
    bool sendNear(const std::array<float, 3>& p, double radius) { return ok && e.sendNear && e.sendNear(p[0], p[1], p[2], radius); }
};

double NowSeconds() { return juce::Time::getMillisecondCounterHiRes() / 1000.0; }
} // namespace

// The synchronized impact response (scene::ImpactResponse): for each new contact, each side whose physical material has a
// response and was hit at or above its minSpeed plays it. The server decides, so every player sees the same thing: the
// particles and sound go to the players near the point (engine.impact), the mark is placed here and sent to every player
// (engine.decal, kept for players who join later), and a haptic pulse goes to a player whose own body, or an object held
// by it, made the contact (engine.haptic).
void EngineFrustHost::respondToImpacts(const std::vector<ContactInfo>& contacts, std::int64_t tick)
{
    if (contacts.empty() || !events_.begin) return;
    struct Planned {
        const ContactInfo* contact;
        scene::ImpactResponse response;
        bool sideB;   // the response of B's material (the surface B was struck); else A's
        float strength;
    };
    std::vector<Planned> planned;
    std::map<std::int64_t, std::string> instanceOf;   // entity -> instance id, for the haptic owner search
    std::map<std::string, std::int64_t> parentOf;      // instance id -> the entity it is attached to
    {
        std::lock_guard<std::mutex> lock(world.RegistryMutex());
        auto& registry = world.Registry();
        std::map<std::string, scene::ImpactResponse> responses;
        for (auto [entity, response] : registry.view<const scene::ImpactResponse>().each()) {
            if (response.material.isEmpty()) continue;
            responses.emplace(response.material.toStdString(), response);
        }
        if (responses.empty()) return;
        constexpr std::size_t perTickLimit = 16;
        for (const auto& contact : contacts) {
            if (planned.size() >= perTickLimit) break;
            const auto key = std::minmax(contact.entityA, contact.entityB);
            if (const auto last = impactCooldown_.find(key); last != impactCooldown_.end() && tick - last->second < 6) continue;
            bool any = false;
            for (const bool sideB : { true, false }) {
                const auto& material = sideB ? contact.materialB : contact.materialA;
                if (!sideB && material == contact.materialB) continue;   // one response for a pair of the same material
                const auto found = responses.find(material);
                if (found == responses.end() || found->second.minSpeed <= 0.0f || contact.speed < found->second.minSpeed) continue;
                planned.push_back({ &contact, found->second, sideB, contact.speed / found->second.minSpeed });
                any = true;
            }
            if (any) impactCooldown_[key] = tick;
            for (const auto id : { contact.entityA, contact.entityB }) {
                const auto entity = static_cast<entt::entity>(id);
                if (id < 0 || !registry.valid(entity)) continue;
                if (const auto* instance = registry.try_get<scene::InstanceId>(entity)) instanceOf[id] = instance->value.toStdString();
            }
        }
        if (planned.empty()) return;
        // Who holds what: attachments name their parent by instance id.
        for (auto [entity, attached, instance] : registry.view<const physics::AttachedComponent, const scene::InstanceId>().each()) {
            const auto parent = scene::FindEntityByNameOrInstanceId(registry, juce::String(attached.parentInstanceId));
            if (parent != entt::null) parentOf[instance.value.toStdString()] = static_cast<std::int64_t>(entt::to_integral(parent));
        }
        for (auto [entity, instance] : registry.view<const scene::InstanceId>().each())
            instanceOf.emplace(static_cast<std::int64_t>(entt::to_integral(entity)), instance.value.toStdString());
    }
    // Drop cooldown entries that can no longer matter.
    for (auto it = impactCooldown_.begin(); it != impactCooldown_.end();) it = tick - it->second > 600 ? impactCooldown_.erase(it) : std::next(it);

    // The player whose body is this entity, or holds it (through up to four attachments); "" when none.
    std::map<std::int64_t, std::string> playerOfBody;
    if (players_.list && players_.entity)
        for (const auto& player : players_.list())
            if (const auto body = players_.entity(player); body >= 0) playerOfBody[body] = player;
    const auto ownerOf = [&](std::int64_t entity) -> std::string {
        for (int depth = 0; depth < 5 && entity >= 0; ++depth) {
            if (const auto player = playerOfBody.find(entity); player != playerOfBody.end()) return player->second;
            const auto instance = instanceOf.find(entity);
            if (instance == instanceOf.end()) return {};
            const auto parent = parentOf.find(instance->second);
            if (parent == parentOf.end()) return {};
            entity = parent->second;
        }
        return {};
    };

    for (const auto& plan : planned) {
        const auto& contact = *plan.contact;
        const auto& r = plan.response;
        const float s = plan.strength;
        // The surface the response belongs to faces out along +normal for B, -normal for A.
        const std::array<float, 3> facing = plan.sideB ? contact.normal
                                                       : std::array<float, 3>{ -contact.normal[0], -contact.normal[1], -contact.normal[2] };
        const auto count = r.effect.isNotEmpty() ? static_cast<std::int64_t>(std::lround(r.effectCount * std::clamp(s / 2.0f, 0.25f, 2.0f))) : 0;
        const double volume = r.volume * std::clamp(s / 4.0f, 0.2f, 1.0f);
        EngineEvent(events_, "engine.impact")
            .text(contact.materialA).text(contact.materialB).floats(contact.point).floats(facing)
            .number(contact.speed).number(contact.impulse)
            .text(r.effect.toStdString()).integer(count).text(r.sound.toStdString()).number(volume)
            .sendNear(contact.point, 60.0);
        if (r.decal.isNotEmpty()) placeImpactMark(r.decal.toStdString(), contact.point, facing, r.decalSize * std::clamp(0.6f + 0.2f * s, 0.6f, 1.4f));
        if (r.hapticAmplitude > 0.0f && r.hapticSeconds > 0.0f) {
            const double amplitude = std::clamp(r.hapticAmplitude * std::clamp(s / 4.0f, 0.2f, 1.0f), 0.0f, 1.0f);
            std::set<std::string> felt;
            for (const auto id : { contact.entityA, contact.entityB })
                if (const auto player = ownerOf(id); !player.empty() && felt.insert(player).second)
                    EngineEvent(events_, "engine.haptic").integer(-1).number(amplitude).number(r.hapticSeconds).send(player);
        }
    }
}

std::int64_t EngineFrustHost::placeImpactMark(const std::string& decal, const std::array<float, 3>& point,
                                              const std::array<float, 3>& normal, float size)
{
    if (decal.empty() || !events_.begin) return 0;
    for (const float v : point) if (!std::isfinite(v)) return 0;
    for (const float v : normal) if (!std::isfinite(v)) return 0;
    float lifetime = 0.0f;
    {
        std::lock_guard<std::mutex> lock(world.RegistryMutex());
        auto& registry = world.Registry();
        const auto entity = scene::FindEntityByNameOrInstanceId(registry, juce::String(decal));
        const auto* source = entity != entt::null ? registry.try_get<scene::Decal>(entity) : nullptr;
        if (source == nullptr) return 0;
        lifetime = std::max(0.0f, source->lifetime);
    }
    ImpactMark mark;
    mark.id = nextImpactMark_++;
    mark.decal = decal;
    mark.point = point;
    mark.normal = normal;
    mark.size = std::clamp(std::isfinite(size) ? size : 1.0f, 0.01f, 100.0f);
    mark.expires = lifetime > 0.0f ? NowSeconds() + lifetime : 0.0;
    // Expired marks leave; past the limit the oldest go (each client keeps its own limit too).
    const auto now = NowSeconds();
    impactMarks_.erase(std::remove_if(impactMarks_.begin(), impactMarks_.end(),
                                      [now](const ImpactMark& m) { return m.expires > 0.0 && m.expires <= now; }), impactMarks_.end());
    while (impactMarks_.size() >= impactMarkLimit) impactMarks_.pop_front();
    impactMarks_.push_back(mark);
    EngineEvent(events_, "engine.decal").integer(mark.id).text(mark.decal).floats(mark.point).floats(mark.normal)
        .number(mark.size).number(lifetime).send("");
    return mark.id;
}

bool EngineFrustHost::clearImpactMarks()
{
    impactMarks_.clear();
    return events_.begin && EngineEvent(events_, "engine.decal.clear").send("");
}

void EngineFrustHost::sendImpactMarks(const std::string& audience)
{
    if (audience.empty() || !events_.begin) return;
    // One engine.decal.batch per template: its marks' ids, then 8 floats each (point, normal, size, lifetime left), so a full
    // backlog stays inside the per-tick event limit.
    const auto now = NowSeconds();
    std::map<std::string, std::pair<std::vector<std::int64_t>, std::vector<float>>> byTemplate;
    for (const auto& mark : impactMarks_) {
        const double remaining = mark.expires > 0.0 ? mark.expires - now : 0.0;
        if (mark.expires > 0.0 && remaining <= 0.0) continue;
        auto& [ids, values] = byTemplate[mark.decal];
        ids.push_back(mark.id);
        values.insert(values.end(), { mark.point[0], mark.point[1], mark.point[2], mark.normal[0], mark.normal[1], mark.normal[2],
                                      mark.size, static_cast<float>(remaining) });
    }
    for (const auto& [decal, marks] : byTemplate)
        EngineEvent(events_, "engine.decal.batch").text(decal).integerList(marks.first).floatList(marks.second.data(), marks.second.size())
            .send(audience);
}

void EngineFrustHost::endPlay(std::int64_t tick)
{
    if (!playActive) {
        return;
    }

    for (const auto& [entityId, podId] : attachedObjectBehaviors())
    {
        const auto found = objectLifecycles.find(entityId);
        if (found != objectLifecycles.end() && found->second.playingPods.erase(podId) != 0) {
            invokeObjectHook(entityId, podId, "on_end_play", EngineFrustEvent::simulationPaused, tick);
        }
    }
    playActive = false;
    dispatch(EngineFrustEvent::simulationPaused, tick);
}

void EngineFrustHost::notifyObjectDestroyed(entt::entity entity, std::int64_t tick)
{
    const auto entityId = static_cast<std::int64_t>(entt::to_integral(entity));
    const auto found = objectLifecycles.find(entityId);
    if (found == objectLifecycles.end()) {
        return;
    }

    for (const auto& podId : found->second.playingPods) {
        invokeObjectHook(entityId, podId, "on_end_play", EngineFrustEvent::simulationPaused, tick);
    }
    for (const auto& podId : found->second.spawnedPods) {
        invokeObjectHook(entityId, podId, "on_destroy", EngineFrustEvent::simulationPaused, tick);
    }
    objectLifecycles.erase(found);
}

void EngineFrustHost::releaseLevel(std::int64_t tick)
{
    endPlay(tick);
    for (const auto& [entityId, podId] : attachedObjectBehaviors()) {
        (void)podId;
        notifyObjectDestroyed(static_cast<entt::entity>(entityId), tick);
    }
    objectLifecycles.clear();
    lastRaycastHit_ = {};
    navigation_.Clear();   // the next level builds its own
    impactMarks_.clear();   // marks belong to the scene being left; clients clear theirs with the new scene
    impactCooldown_.clear();
}

void EngineFrustHost::unloadObjectBehaviors()
{
    const CallbackScope scope(*this);
    for (const auto& key : runtime.loadedPluginKeys()) {
        if (key.starts_with("object-behavior:") || key.starts_with("game-plugin:"))
            unloadModule(key);
    }
    gamePlugins_.clear();
    activeKeys_.clear();
    moduleBuilds_.clear();
}

std::vector<std::string> EngineFrustHost::behaviorIds() const
{
    std::vector<std::string> result;
    for (const auto& [entityId, podId] : attachedObjectBehaviors()) {
        (void)entityId;
        result.push_back(podId);
    }
    std::sort(result.begin(), result.end());
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

void EngineFrustHost::setSceneTransitionRequestHandler(std::function<void(const std::string&)> handler)
{
    sceneTransitionRequestHandler = std::move(handler);
}

bool EngineFrustHost::setSessionParameters(const std::string& jsonObject)
{
    sessionParameters_ = "{}";
    sessionParameterValues_.clear();
    if (jsonObject.empty()) return true;
    if (jsonObject.size() > 64 * 1024) return false;
    const auto parsed = juce::JSON::parse(juce::String::fromUTF8(jsonObject.data(), static_cast<int>(jsonObject.size())));
    const auto* object = parsed.getDynamicObject();
    if (object == nullptr) return false;
    for (const auto& property : object->getProperties()) {
        const auto& value = property.value;
        // Scalars read as their text; objects and arrays as compact JSON.
        const auto text = value.isString() || value.isBool() || value.isInt() || value.isInt64() || value.isDouble()
            ? value.toString() : juce::JSON::toString(value, true);
        sessionParameterValues_[property.name.toString().toStdString()] = text.toStdString();
    }
    sessionParameters_ = juce::JSON::toString(parsed, true).toStdString();
    return true;
}

const char* EngineFrustHost::sessionParametersText()
{
    auto* host = callbackHost();
    return host != nullptr ? host->sessionParameters_.c_str() : "{}";
}

const char* EngineFrustHost::sessionParameter(const char* key)
{
    auto* host = callbackHost();
    if (host == nullptr || key == nullptr) return "";
    const auto found = host->sessionParameterValues_.find(key);
    if (found == host->sessionParameterValues_.end()) return "";
    auto& value = CallbackScope::current->sessionText;
    value = found->second;
    return value.c_str();
}

bool EngineFrustHost::sessionHasParameter(const char* key)
{
    auto* host = callbackHost();
    return host != nullptr && key != nullptr && host->sessionParameterValues_.contains(key);
}

void EngineFrustHost::setActiveGameIdProvider(std::function<std::string()> provider)
{
    activeGameIdProvider = std::move(provider);
}

void EngineFrustHost::setActiveSceneIdProvider(std::function<std::string()> provider)
{
    activeSceneIdProvider = std::move(provider);
}

void EngineFrustHost::setAssetExistsProvider(std::function<bool(const std::string&)> provider)
{
    assetExistsProvider = std::move(provider);
}

void EngineFrustHost::setContentTextProvider(std::function<bool(const std::string&, std::string&)> provider)
{
    contentTextProvider = std::move(provider);
}

void EngineFrustHost::setTextLookupProvider(std::function<bool(const std::string&, const std::string&, std::string&)> provider)
{
    textLookupProvider = std::move(provider);
}

bool EngineFrustHost::RefreshComboEventNodes(const std::vector<std::string>& comboNames, std::string& error)
{
    return nodeLibraries_.ReplaceLibrary(node_system::BuildInputComboEventLibrary(comboNames), &error);
}

bool EngineFrustHost::isLoaded() const noexcept
{
    return runtime.isLoaded();
}

bool EngineFrustHost::isObjectBehaviorLoaded(const std::string& podId) const noexcept
{
    return runtime.isLoaded(behaviorKey(podId));
}

bool EngineFrustHost::registerNodeLibraries(const std::string& key, std::string& error)
{
    // The capabilities this host actually provides, checked against every
    // loaded library's requiredCapabilities (Phase 8 of the Node/
    // Behavior Graph Foundations plan). engine.entity.query backs
    // core.entity.self (Phase 5); engine.asset.query backs the new
    // core.asset.exists node below.
    static const std::set<std::string, std::less<>> kSupportedCapabilities {
        "engine.entity.query",
        "engine.asset.query",
    };
    return creation::frust::RegisterPluginNodeLibraries(runtime.nodeLibraries(key), nodeLibraries_, kSupportedCapabilities, error);
}

const char* EngineFrustHost::gameplayText(std::size_t field)
{
    auto* host = callbackHost();
    if (host == nullptr) return "";
    const std::array sources{&host->gameplay_.world, &host->gameplay_.player, &host->gameplay_.request, &host->gameplay_.target};
    auto& value = CallbackScope::current->gameplayText[field];
    value = *sources[field] ? (*sources[field])() : std::string{};
    return value.c_str();
}
const char* EngineFrustHost::gameplayWorld() { return gameplayText(0); }
const char* EngineFrustHost::gameplayPlayer() { return gameplayText(1); }
const char* EngineFrustHost::gameplayRequest() { return gameplayText(2); }
const char* EngineFrustHost::gameplayTarget() { return gameplayText(3); }

std::int64_t EngineFrustHost::gameplayRead(const char* key)
{
    const auto* host = callbackHost();
    return host != nullptr && key != nullptr && host->gameplay_.read ? host->gameplay_.read(key) : 0;
}
bool EngineFrustHost::gameplayWrite(const char* key, std::int64_t value)
{
    const auto* host = callbackHost();
    return host != nullptr && key != nullptr && host->gameplay_.write && host->gameplay_.write(key, value, false);
}
bool EngineFrustHost::gameplayPublish(const char* key, std::int64_t value)
{
    const auto* host = callbackHost();
    return host != nullptr && key != nullptr && host->gameplay_.write && host->gameplay_.write(key, value, true);
}
bool EngineFrustHost::gameplaySubmit(const char* name, const char* target)
{
    const auto* host = callbackHost();
    return host != nullptr && name != nullptr && target != nullptr && host->gameplay_.submit && host->gameplay_.submit(name, target);
}

namespace
{
constexpr std::int64_t keyedElementLimit = std::int64_t{1} << 20; // the session enforces its own, stricter, limits

template <typename T>
bool WriteKeyed(const EngineFrustHost::KeyedBindings& keyed, const char* key, std::int64_t kind, const void* values, bool publish)
{
    if (key == nullptr || !keyed.write) return false;
    const auto elements = ReadVector<T>(values, keyedElementLimit);
    if (!elements || elements->empty()) return false;
    const auto* first = reinterpret_cast<const std::uint8_t*>(elements->data());
    return keyed.write(key, kind, std::vector<std::uint8_t>(first, first + elements->size_bytes()), publish);
}

template <typename T>
std::int64_t ReadKeyed(const EngineFrustHost::KeyedBindings& keyed, const char* key, std::int64_t kind, void* destination, std::int64_t count)
{
    if (key == nullptr || !keyed.read) return -1;
    if (count == 0) return keyed.read(key, kind, nullptr, 0);
    const auto target = WriteArray<T>(destination, count, keyedElementLimit);
    return target ? keyed.read(key, kind, reinterpret_cast<std::uint8_t*>(target->data()), count) : -1;
}
} // namespace

bool EngineFrustHost::keyedWriteFloats(const char* key, const void* values)
{
    const auto* host = callbackHost();
    return host != nullptr && WriteKeyed<float>(host->keyed_, key, 0, values, false);
}
bool EngineFrustHost::keyedWriteInts(const char* key, const void* values)
{
    const auto* host = callbackHost();
    return host != nullptr && WriteKeyed<std::int64_t>(host->keyed_, key, 1, values, false);
}
bool EngineFrustHost::keyedWriteText(const char* key, const char* value)
{
    const auto* host = callbackHost();
    if (host == nullptr || key == nullptr || value == nullptr || !host->keyed_.write) return false;
    const std::string_view sv(value);
    if (sv.size() > 4096) return false;
    std::vector<std::uint8_t> bytes(sv.begin(), sv.end());
    return host->keyed_.write(key, 2, std::move(bytes), false);
}
bool EngineFrustHost::keyedPublishFloats(const char* key, const void* values)
{
    const auto* host = callbackHost();
    return host != nullptr && WriteKeyed<float>(host->keyed_, key, 0, values, true);
}
bool EngineFrustHost::keyedPublishInts(const char* key, const void* values)
{
    const auto* host = callbackHost();
    return host != nullptr && WriteKeyed<std::int64_t>(host->keyed_, key, 1, values, true);
}
bool EngineFrustHost::keyedPublishText(const char* key, const char* value)
{
    const auto* host = callbackHost();
    if (host == nullptr || key == nullptr || value == nullptr || !host->keyed_.write) return false;
    const std::string_view sv(value);
    if (sv.size() > 512) return false;
    std::vector<std::uint8_t> bytes(sv.begin(), sv.end());
    return host->keyed_.write(key, 2, std::move(bytes), true);
}
std::int64_t EngineFrustHost::keyedReadFloats(const char* key, void* destination, std::int64_t count)
{
    const auto* host = callbackHost();
    return host != nullptr ? ReadKeyed<float>(host->keyed_, key, 0, destination, count) : -1;
}
std::int64_t EngineFrustHost::keyedReadInts(const char* key, void* destination, std::int64_t count)
{
    const auto* host = callbackHost();
    return host != nullptr ? ReadKeyed<std::int64_t>(host->keyed_, key, 1, destination, count) : -1;
}
const char* EngineFrustHost::keyedReadText(const char* key)
{
    const auto* host = callbackHost();
    if (host == nullptr || CallbackScope::current == nullptr || key == nullptr || !host->keyed_.read) return "";
    const auto len = host->keyed_.read(key, 2, nullptr, 0);
    if (len <= 0 || len > 4096) return "";
    std::string text(static_cast<std::size_t>(len), '\0');
    if (host->keyed_.read(key, 2, reinterpret_cast<std::uint8_t*>(text.data()), len) < 0) return "";
    return CallbackScope::current->keyedIds.emplace_back(std::move(text)).c_str();
}
std::int64_t EngineFrustHost::textByte(const char* value, std::int64_t index)
{
    if (value == nullptr || index < 0) return -1;
    const std::string_view sv(value);
    return static_cast<std::size_t>(index) < sv.size() ? static_cast<std::int64_t>(static_cast<unsigned char>(sv[static_cast<std::size_t>(index)])) : -1;
}

namespace {
// The value at `path` in `json`, or void. The last document parsed is kept, so a script reading many fields of one
// configuration parses it once.
juce::var JsonAt(const char* json, const char* path, bool& found)
{
    thread_local std::string lastText;
    thread_local juce::var lastValue;
    found = false;
    if (json == nullptr) return {};
    if (lastText != json) {
        lastText = json;
        lastValue = juce::JSON::parse(juce::String::fromUTF8(json));
    }
    juce::var value = lastValue;
    if (value.isVoid()) return {};
    const auto pathText = juce::String::fromUTF8(path == nullptr ? "" : path);
    for (const auto& segment : juce::StringArray::fromTokens(pathText, ".", "")) {
        if (segment.isEmpty()) continue;
        if (const auto* array = value.getArray()) {
            if (!segment.containsOnly("0123456789")) return {};
            const int index = segment.getIntValue();
            if (index < 0 || index >= array->size()) return {};
            value = array->getReference(index);
        } else if (auto* object = value.getDynamicObject()) {
            if (!object->hasProperty(segment)) return {};
            value = object->getProperty(segment);
        } else {
            return {};
        }
    }
    found = true;
    return value;
}

} // namespace

const char* EngineFrustHost::keepCallbackText(std::string text)
{
    // Valid until the callback returns (or, outside one, until the next call on this thread).
    if (CallbackScope::current != nullptr) return CallbackScope::current->keyedIds.emplace_back(std::move(text)).c_str();
    thread_local std::string fallback;
    fallback = std::move(text);
    return fallback.c_str();
}

const char* EngineFrustHost::jsonText(const char* json, const char* path)
{
    bool found = false;
    const auto value = JsonAt(json, path, found);
    if (!found || value.isVoid() || value.isUndefined()) return "";
    if (value.isObject() || value.isArray()) return keepCallbackText(juce::JSON::toString(value, true).toStdString());
    if (value.isBool()) return static_cast<bool>(value) ? "true" : "false";
    return keepCallbackText(value.toString().toStdString());
}

double EngineFrustHost::jsonNumber(const char* json, const char* path)
{
    bool found = false;
    const auto value = JsonAt(json, path, found);
    if (!found) return 0.0;
    if (value.isBool()) return static_cast<bool>(value) ? 1.0 : 0.0;
    if (value.isInt() || value.isInt64() || value.isDouble()) return static_cast<double>(value);
    if (value.isString()) return value.toString().getDoubleValue();
    return 0.0;
}

std::int64_t EngineFrustHost::jsonCount(const char* json, const char* path)
{
    bool found = false;
    const auto value = JsonAt(json, path, found);
    if (!found) return -1;
    if (const auto* array = value.getArray()) return array->size();
    if (const auto* object = value.getDynamicObject()) return object->getProperties().size();
    return -1;
}

const char* EngineFrustHost::jsonKey(const char* json, const char* path, std::int64_t index)
{
    bool found = false;
    const auto value = JsonAt(json, path, found);
    const auto* object = found ? value.getDynamicObject() : nullptr;
    if (object == nullptr || index < 0 || index >= object->getProperties().size()) return "";
    return keepCallbackText(object->getProperties().getName(static_cast<int>(index)).toString().toStdString());
}

bool EngineFrustHost::jsonHas(const char* json, const char* path)
{
    bool found = false;
    JsonAt(json, path, found);
    return found;
}
std::int64_t EngineFrustHost::keyedLength(const char* key)
{
    const auto* host = callbackHost();
    return host != nullptr && key != nullptr && host->keyed_.length ? host->keyed_.length(key) : -1;
}
bool EngineFrustHost::keyedErase(const char* key)
{
    const auto* host = callbackHost();
    return host != nullptr && key != nullptr && host->keyed_.erase && host->keyed_.erase(key);
}

// Game-defined databases. Every function is a plain C function (the host ABI has no userdata); the bridge comes from the
// callback scope's host. Text results live in the scope until the callback returns. Failures set the bridge status,
// readable through engine_data_status; with no bridge installed (a presentation client) calls fail quietly.
void EngineFrustHost::registerDataFunctions()
{
    static const auto bridge = []() -> DataBridge* {
        const auto* host = callbackHost();
        return host != nullptr ? host->data_.get() : nullptr;
    };
    static const auto text = [](const std::string& value) -> const char* {
        // Each returned string stays valid until the callback returns (they used to share one buffer, so a second call overwrote the first).
        return EngineFrustHost::ReturnCallbackText(value);
    };
    static const auto str = [](const char* value) { return std::string(value != nullptr ? value : ""); };
    using S = const char*;
    using I = std::int64_t;
    const auto add = [this](const char* name, auto fn) { runtime.registerHostFunction(name, reinterpret_cast<void*>(fn)); };

    add("engine_data_databases", +[]() -> S { auto* b = bridge(); return text(b ? b->Databases() : "[]"); });
    add("engine_data_schema", +[](S db) -> S { auto* b = bridge(); return text(b ? b->Schema(str(db)) : ""); });
    add("engine_data_define", +[](S schema) -> bool { auto* b = bridge(); return b && b->Define(str(schema)); });
    add("engine_data_tx_begin", +[](S db) -> I { auto* b = bridge(); return b ? b->Begin(str(db)) : 0; });
    add("engine_data_tx_commit", +[](S db, I tx) -> bool { auto* b = bridge(); return b && b->Commit(str(db), tx); });
    add("engine_data_tx_rollback", +[](S db, I tx) -> bool { auto* b = bridge(); return b && b->Rollback(str(db), tx); });
    add("engine_data_new", +[]() -> I { auto* b = bridge(); return b ? b->NewRecord() : 0; });
    add("engine_data_set_int", +[](I r, S f, I v) -> bool { auto* b = bridge(); return b && b->SetInt(r, str(f), v); });
    add("engine_data_set_real", +[](I r, S f, double v) -> bool { auto* b = bridge(); return b && b->SetReal(r, str(f), v); });
    add("engine_data_set_bool", +[](I r, S f, bool v) -> bool { auto* b = bridge(); return b && b->SetBool(r, str(f), v); });
    add("engine_data_set_text", +[](I r, S f, S v) -> bool { auto* b = bridge(); return b && b->SetText(r, str(f), str(v)); });
    add("engine_data_set_null", +[](I r, S f) -> bool { auto* b = bridge(); return b && b->SetNull(r, str(f)); });
    add("engine_data_put", +[](S db, S coll, S id, I r, I mode, I tx) -> bool {
        auto* b = bridge();
        return b && b->Put(str(db), str(coll), str(id), r, mode, tx);
    });
    add("engine_data_get", +[](S db, S coll, S id, I tx) -> I { auto* b = bridge(); return b ? b->Get(str(db), str(coll), str(id), tx) : 0; });
    add("engine_data_erase", +[](S db, S coll, S id, I tx) -> bool { auto* b = bridge(); return b && b->Erase(str(db), str(coll), str(id), tx); });
    add("engine_data_has", +[](I r, S f) -> bool { auto* b = bridge(); return b && b->Has(r, str(f)); });
    add("engine_data_is_null", +[](I r, S f) -> bool { auto* b = bridge(); return b && b->IsNull(r, str(f)); });
    add("engine_data_int", +[](I r, S f) -> I { auto* b = bridge(); return b ? b->Int(r, str(f)) : 0; });
    add("engine_data_real", +[](I r, S f) -> double { auto* b = bridge(); return b ? b->Real(r, str(f)) : 0.0; });
    add("engine_data_bool", +[](I r, S f) -> bool { auto* b = bridge(); return b && b->Bool(r, str(f)); });
    add("engine_data_text", +[](I r, S f) -> S { auto* b = bridge(); return text(b ? b->Text(r, str(f)) : ""); });
    add("engine_data_id", +[](I r) -> S { auto* b = bridge(); return text(b ? b->Id(r) : ""); });
    add("engine_data_version", +[](I r) -> I { auto* b = bridge(); return b ? b->Version(r) : 0; });
    add("engine_data_query", +[](S db, S coll, S where, S index, I limit) -> I {
        auto* b = bridge();
        return b ? b->Query(str(db), str(coll), str(where), str(index), limit) : 0;
    });
    add("engine_data_count", +[](I c) -> I { auto* b = bridge(); return b ? b->Count(c) : 0; });
    add("engine_data_item", +[](I c, I i) -> I { auto* b = bridge(); return b ? b->Item(c, i) : 0; });
    add("engine_data_more", +[](I c) -> bool { auto* b = bridge(); return b && b->More(c); });
    add("engine_data_advance", +[](I c) -> bool { auto* b = bridge(); return b && b->Advance(c); });
    add("engine_data_close", +[](I h) -> bool { auto* b = bridge(); if (b) b->Close(h); return b != nullptr; });
    add("engine_data_status", +[]() -> S {
        auto* b = bridge();
        return text(b ? b->Status() : std::string("unsupported: game data is not available to this script"));
    });
}

// engine_steam_*: see docs/STEAM_INTEGRATION.md. A thin layer over the host's SteamBridge; the integration logic is the FRust
// steam plugin. A host with no bridge (a game that does not use Steam) answers every call with "unavailable".
void EngineFrustHost::registerSteamFunctions()
{
    static const auto bridge = []() -> SteamBridge* {
        const auto* host = callbackHost();
        return host != nullptr ? host->steam_.get() : nullptr;
    };
    static const auto text = [](const std::string& value) -> const char* {
        // Each returned string stays valid until the callback returns (they used to share one buffer, so a second call overwrote the first).
        return EngineFrustHost::ReturnCallbackText(value);
    };
    static const auto str = [](const char* value) { return std::string(value != nullptr ? value : ""); };
    using S = const char*;
    using I = std::int64_t;
    const auto add = [this](const char* name, auto fn) { runtime.registerHostFunction(name, reinterpret_cast<void*>(fn)); };

    add("engine_steam_mode", +[]() -> S { auto* b = bridge(); return text(b ? b->Mode() : std::string("development")); });
    add("engine_steam_configured_app_id", +[]() -> I { auto* b = bridge(); return b ? b->ConfiguredAppId() : 0; });
    add("engine_steam_status", +[]() -> S { auto* b = bridge(); return text(b ? b->Status() : std::string("{\"state\":\"unavailable\"}")); });
    add("engine_steam_init", +[]() -> bool { auto* b = bridge(); return b && b->Init(); });
    add("engine_steam_pump", +[]() -> I { if (auto* b = bridge()) b->Pump(); return 0; });
    add("engine_steam_shutdown", +[]() -> I { if (auto* b = bridge()) b->Shutdown(); return 0; });
    add("engine_steam_state", +[]() -> S { auto* b = bridge(); return text(b ? b->State() : std::string("unavailable")); });
    add("engine_steam_error", +[]() -> S { auto* b = bridge(); return text(b ? b->Error() : std::string("Steam is not available to this game.")); });
    add("engine_steam_app_id", +[]() -> I { auto* b = bridge(); return b ? b->AppId() : 0; });
    add("engine_steam_user_id", +[]() -> S { auto* b = bridge(); return text(b ? b->UserId() : std::string()); });
    add("engine_steam_user_name", +[]() -> S { auto* b = bridge(); return text(b ? b->UserName() : std::string()); });
    add("engine_steam_logged_on", +[]() -> bool { auto* b = bridge(); return b && b->LoggedOn(); });
    add("engine_steam_owns_app", +[](I app) -> bool { auto* b = bridge(); return b && b->OwnsApp(app); });
    add("engine_steam_ticket_create", +[]() -> S { auto* b = bridge(); return text(b ? b->TicketCreate() : std::string()); });
    add("engine_steam_ticket_cancel", +[]() -> I { if (auto* b = bridge()) b->TicketCancel(); return 0; });
    add("engine_steam_events", +[]() -> S { auto* b = bridge(); return text(b ? b->Events() : std::string("[]")); });

    add("engine_steam_server_init", +[]() -> bool { auto* b = bridge(); return b && b->ServerInit(); });
    add("engine_steam_server_ready", +[]() -> bool { auto* b = bridge(); return b && b->ServerReady(); });
    add("engine_steam_server_validate", +[](S id, S ticket) -> I { auto* b = bridge(); return b ? b->ServerValidate(str(id), str(ticket)) : 99; });
    add("engine_steam_server_end", +[](S id) -> I { if (auto* b = bridge()) b->ServerEnd(str(id)); return 0; });
    add("engine_steam_server_pump", +[]() -> I { if (auto* b = bridge()) b->Pump(); return 0; });
    add("engine_steam_server_events", +[]() -> S { auto* b = bridge(); return text(b ? b->Events() : std::string("[]")); });
    add("engine_steam_server_error", +[]() -> S { auto* b = bridge(); return text(b ? b->Error() : std::string("Steam is not available to this game.")); });
    add("engine_steam_server_shutdown", +[]() -> I { if (auto* b = bridge()) b->ServerShutdown(); return 0; });
}

bool EngineFrustHost::navigationBuild()
{
    auto* host = callbackHost();
    if (host == nullptr) return false;
    const auto report = host->navigation_.BuildFromWorld(host->world, host->navigationAgent_);
    if (!report.ok) juce::Logger::writeToLog("Navigation build failed: " + report.error);
    return report.ok;
}

void EngineFrustHost::registerNavigationFunctions()
{
    const auto add = [this](const char* name, auto fn) { runtime.registerHostFunction(name, reinterpret_cast<void*>(fn)); };
    runtime.registerHostFunction("engine_nav_build", Traced<&EngineFrustHost::navigationBuild>::Register("engine_nav_build"));
    add("engine_nav_set_agent", +[](double radius, double height, double maxClimb, double maxSlopeDegrees) -> bool {
        auto* host = callbackHost();
        if (host == nullptr || !(radius > 0.0 && radius <= 10.0 && height > 0.0 && height <= 20.0 && maxClimb >= 0.0 && maxClimb <= 5.0
                                 && maxSlopeDegrees >= 0.0 && maxSlopeDegrees < 90.0)) return false;
        host->navigationAgent_.radius = static_cast<float>(radius);
        host->navigationAgent_.height = static_cast<float>(height);
        host->navigationAgent_.maxClimb = static_cast<float>(maxClimb);
        host->navigationAgent_.maxSlopeDegrees = static_cast<float>(maxSlopeDegrees);
        return true;   // used by the next engine_nav_build
    });
    // Streamed navigation for worlds too large for one mesh (docs/NAVIGATION.md "Streamed tiles").
    add("engine_nav_stream_config", +[](double tileSize, std::int64_t maxTiles) -> bool {
        auto* host = callbackHost();
        return host != nullptr && host->navigation_.ConfigureStreaming(static_cast<float>(tileSize), static_cast<int>(std::clamp<std::int64_t>(maxTiles, -1, 100000)));
    });
    add("engine_nav_stream", +[](double x, double y, double z, double radius, std::int64_t maxNew) -> std::int64_t {
        auto* host = callbackHost();
        if (host == nullptr) return -1;
        const auto report = host->navigation_.StreamAround(host->world, { static_cast<float>(x), static_cast<float>(y), static_cast<float>(z) },
                                                           static_cast<float>(radius), host->navigationAgent_, static_cast<int>(std::clamp<std::int64_t>(maxNew, 0, 64)));
        if (!report.ok && report.error.isNotEmpty()) juce::Logger::writeToLog("Navigation stream failed: " + report.error);
        return report.ok ? report.built : -1;
    });
    add("engine_nav_invalidate", +[](double x, double y, double z, double radius) -> std::int64_t {
        auto* host = callbackHost();
        return host != nullptr ? host->navigation_.Invalidate({ static_cast<float>(x), static_cast<float>(y), static_cast<float>(z) }, static_cast<float>(radius)) : 0;
    });
    add("engine_nav_tile_count", +[]() -> std::int64_t { auto* host = callbackHost(); return host != nullptr ? host->navigation_.ResidentTiles() : 0; });
    add("engine_nav_crowd_config", +[](std::int64_t maxAgents, double maxRadius) -> bool {
        auto* host = callbackHost();
        return host != nullptr && host->navigation_.CrowdConfigure(static_cast<int>(std::clamp<std::int64_t>(maxAgents, 1, 512)), static_cast<float>(maxRadius));
    });
    add("engine_nav_crowd_add", +[](double x, double y, double z, double radius, double speed) -> std::int64_t {
        auto* host = callbackHost();
        return host != nullptr ? host->navigation_.CrowdAdd({ static_cast<float>(x), static_cast<float>(y), static_cast<float>(z) },
                                                            static_cast<float>(radius), static_cast<float>(radius) * 4.0f, static_cast<float>(speed), static_cast<float>(speed) * 4.0f) : -1;
    });
    add("engine_nav_crowd_remove", +[](std::int64_t agent) -> bool { auto* host = callbackHost(); return host != nullptr && host->navigation_.CrowdRemove(static_cast<int>(agent)); });
    add("engine_nav_crowd_target", +[](std::int64_t agent, double x, double y, double z) -> bool {
        auto* host = callbackHost();
        return host != nullptr && host->navigation_.CrowdTarget(static_cast<int>(agent), { static_cast<float>(x), static_cast<float>(y), static_cast<float>(z) });
    });
    add("engine_nav_crowd_stop", +[](std::int64_t agent) -> bool { auto* host = callbackHost(); return host != nullptr && host->navigation_.CrowdStop(static_cast<int>(agent)); });
    add("engine_nav_crowd_step", +[](double seconds) -> std::int64_t { auto* host = callbackHost(); return host != nullptr ? host->navigation_.CrowdUpdate(static_cast<float>(seconds)) : 0; });
    add("engine_nav_crowd_active", +[]() -> std::int64_t { auto* host = callbackHost(); return host != nullptr ? host->navigation_.CrowdActive() : 0; });
    add("engine_nav_crowd_arrived", +[](std::int64_t agent) -> bool { auto* host = callbackHost(); if (host == nullptr) return false; const auto s = host->navigation_.CrowdAgentAt(static_cast<int>(agent)); return s.valid && s.arrived; });
    add("engine_nav_crowd_pos", +[](std::int64_t agent, std::int64_t axis) -> double {
        auto* host = callbackHost();
        if (host == nullptr) return 0.0;
        const auto s = host->navigation_.CrowdAgentAt(static_cast<int>(agent));
        return !s.valid ? 0.0 : axis == 0 ? s.position.x : axis == 1 ? s.position.y : axis == 2 ? s.position.z : 0.0;
    });
    add("engine_nav_crowd_vel", +[](std::int64_t agent, std::int64_t axis) -> double {
        auto* host = callbackHost();
        if (host == nullptr) return 0.0;
        const auto s = host->navigation_.CrowdAgentAt(static_cast<int>(agent));
        return !s.valid ? 0.0 : axis == 0 ? s.velocity.x : axis == 1 ? s.velocity.y : axis == 2 ? s.velocity.z : 0.0;
    });
    add("engine_nav_ready", +[]() -> bool { auto* host = callbackHost(); return host != nullptr && host->navigation_.Ready(); });
    add("engine_nav_find_path", +[](double sx, double sy, double sz, double ex, double ey, double ez) -> std::int64_t {
        auto* host = callbackHost();
        if (host == nullptr || CallbackScope::current == nullptr) return 0;
        if (!host->navigation_.Ready() && !navigationBuild()) return 0;
        auto path = host->navigation_.FindPath({ static_cast<float>(sx), static_cast<float>(sy), static_cast<float>(sz) },
                                               { static_cast<float>(ex), static_cast<float>(ey), static_cast<float>(ez) });
        auto& scope = *CallbackScope::current;
        scope.navigationPath = std::move(path.points);
        scope.navigationComplete = path.complete;
        scope.navigationLength = path.length;
        return static_cast<std::int64_t>(scope.navigationPath.size());
    });
    add("engine_nav_nearest", +[](double x, double y, double z, double reach) -> bool {
        auto* host = callbackHost();
        if (host == nullptr || CallbackScope::current == nullptr) return false;
        if (!host->navigation_.Ready() && !navigationBuild()) return false;
        engine::Vec3 nearest;
        auto& scope = *CallbackScope::current;
        scope.navigationPath.clear();
        scope.navigationComplete = host->navigation_.Nearest({ static_cast<float>(x), static_cast<float>(y), static_cast<float>(z) },
                                                             static_cast<float>(reach), nearest);
        if (scope.navigationComplete) scope.navigationPath.push_back(nearest);
        scope.navigationLength = 0.0f;
        return scope.navigationComplete;
    });
    add("engine_nav_path_complete", +[]() -> bool { return CallbackScope::current != nullptr && CallbackScope::current->navigationComplete; });
    add("engine_nav_path_length", +[]() -> double { return CallbackScope::current != nullptr ? CallbackScope::current->navigationLength : 0.0; });
    add("engine_nav_point", +[](std::int64_t index, std::int64_t axis) -> double {
        if (CallbackScope::current == nullptr) return 0.0;
        const auto& path = CallbackScope::current->navigationPath;
        if (index < 0 || index >= static_cast<std::int64_t>(path.size())) return 0.0;
        const auto& point = path[static_cast<std::size_t>(index)];
        return axis == 0 ? point.x : axis == 1 ? point.y : axis == 2 ? point.z : 0.0;
    });
}

void EngineFrustHost::registerEventFunctions()
{
    static const auto events = []() -> const EventBindings* {
        const auto* host = callbackHost();
        return host != nullptr ? &host->events_ : nullptr;
    };
    static const auto str = [](const char* value) { return std::string(value != nullptr ? value : ""); };
    const auto add = [this](const char* name, auto fn) { runtime.registerHostFunction(name, reinterpret_cast<void*>(fn)); };

    add("engine_gameplay_event_begin", +[](const char* name) -> bool { auto* e = events(); return e && e->begin && e->begin(str(name)); });
    add("engine_gameplay_event_int", +[](std::int64_t value) -> bool { auto* e = events(); return e && e->add && e->add(0, value, 0.0, {}, {}); });
    add("engine_gameplay_event_float", +[](double value) -> bool { auto* e = events(); return e && e->add && e->add(1, 0, value, {}, {}); });
    add("engine_gameplay_event_bool", +[](bool value) -> bool { auto* e = events(); return e && e->add && e->add(2, value ? 1 : 0, 0.0, {}, {}); });
    add("engine_gameplay_event_text", +[](const char* value) -> bool { auto* e = events(); return e && e->add && e->add(3, 0, 0.0, str(value), {}); });
    add("engine_gameplay_event_floats", +[](const void* values) -> bool {
        auto* e = events();
        const auto elements = ReadVector<float>(values, keyedElementLimit);
        if (!e || !e->add || !elements || elements->empty()) return false;
        const auto* first = reinterpret_cast<const std::uint8_t*>(elements->data());
        return e->add(4, 0, 0.0, {}, std::vector<std::uint8_t>(first, first + elements->size_bytes()));
    });
    add("engine_gameplay_event_ints", +[](const void* values) -> bool {
        auto* e = events();
        const auto elements = ReadVector<std::int64_t>(values, keyedElementLimit);
        if (!e || !e->add || !elements || elements->empty()) return false;
        const auto* first = reinterpret_cast<const std::uint8_t*>(elements->data());
        return e->add(5, 0, 0.0, {}, std::vector<std::uint8_t>(first, first + elements->size_bytes()));
    });
    add("engine_gameplay_event_send", +[](const char* audience) -> bool { auto* e = events(); return e && e->send && e->send(str(audience)); });
    add("engine_gameplay_event_send_near", +[](double x, double y, double z, double radius) -> bool {
        auto* e = events();
        return e && e->sendNear && e->sendNear(x, y, z, radius);
    });

    // Server-triggered particle effects: the built-in engine.vfx event (action, emitter name or instance id, count, world
    // position), sent to every player. Each game client applies it to its own copy of the emitter (scene::ControlParticles).
    // Play, stop and rate are state, not moments: they are also set on the server's own emitter, which the replicated scene
    // carries, so a player who joins later (or reconnects) sees the emitter as it is now. Bursts, restarts and spawns are
    // moments and go only to the players present.
    static const auto setServerEmitter = [](const char* emitter, scene::ParticleAction action, double value) -> bool {
        auto* const host = callbackHost();
        if (host == nullptr || emitter == nullptr) return false;
        std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
        auto& registry = host->world.Registry();
        const auto entity = scene::FindEntityByNameOrInstanceId(registry, juce::String(emitter));
        return entity != entt::null && scene::ControlParticles(registry, entity, action, 0, {}, value);
    };
    static const auto sendVfx = [](const char* action, const char* emitter, std::int64_t count, double x, double y, double z) -> bool {
        auto* e = events();
        if (!e || !e->begin || !e->add || !e->send || emitter == nullptr || *emitter == '\0') return false;
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
        const float position[3] = { static_cast<float>(x), static_cast<float>(y), static_cast<float>(z) };
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(position);
        return e->begin("engine.vfx") && e->add(3, 0, 0.0, action, {}) && e->add(3, 0, 0.0, str(emitter), {})
            && e->add(0, std::clamp<std::int64_t>(count, 0, 10000), 0.0, {}, {})
            && e->add(4, 0, 0.0, {}, std::vector<std::uint8_t>(bytes, bytes + sizeof(position))) && e->send("");
    };
    add("engine_gameplay_vfx_play", +[](const char* emitter, bool playing) -> bool {
        // True when the state is set: with no player present there is no one to send the event to, and the state still
        // reaches every player who joins.
        if (!setServerEmitter(emitter, playing ? scene::ParticleAction::play : scene::ParticleAction::stop, 0.0)) return false;
        sendVfx(playing ? "play" : "stop", emitter, 0, 0, 0, 0);
        return true;
    });
    add("engine_gameplay_vfx_rate", +[](const char* emitter, double rate) -> bool {
        // The rate travels in the event's position slot (x), so the event keeps one shape.
        if (!std::isfinite(rate) || !setServerEmitter(emitter, scene::ParticleAction::rate, rate)) return false;
        sendVfx("rate", emitter, 0, rate, 0, 0);
        return true;
    });
    add("engine_gameplay_vfx_burst", +[](const char* emitter, std::int64_t count) -> bool { return sendVfx("burst", emitter, count, 0, 0, 0); });
    add("engine_gameplay_vfx_restart", +[](const char* emitter) -> bool { return sendVfx("restart", emitter, 0, 0, 0, 0); });
    add("engine_gameplay_vfx_spawn", +[](const char* emitter, double x, double y, double z, std::int64_t count) -> bool {
        return sendVfx("spawn", emitter, count, x, y, z);
    });

    // The contact an on_collision* (object behaviour) or on_impact (game plugin) hook is answering. "Self" is the entity
    // the hook runs for (for on_impact, the contact's first body); the normal pushes self away from the other body.
    static const auto contact = []() -> const ContactInfo* {
        auto* host = callbackHost();
        return host != nullptr && host->currentContact_.valid ? &host->currentContact_ : nullptr;
    };
    static const auto selfIsB = [](const ContactInfo& c) { return CallbackScope::current->entity >= 0 && CallbackScope::current->entity == c.entityB; };
    add("engine_contact_other", +[]() -> std::int64_t { const auto* c = contact(); return c ? (selfIsB(*c) ? c->entityA : c->entityB) : -1; });
    add("engine_contact_point", +[](std::int64_t axis) -> double {
        const auto* c = contact();
        return c && axis >= 0 && axis < 3 ? c->point[static_cast<std::size_t>(axis)] : 0.0;
    });
    add("engine_contact_normal", +[](std::int64_t axis) -> double {
        const auto* c = contact();
        if (!c || axis < 0 || axis > 2) return 0.0;
        const double n = c->normal[static_cast<std::size_t>(axis)];
        return selfIsB(*c) ? -n : n;
    });
    add("engine_contact_speed", +[]() -> double { const auto* c = contact(); return c ? c->speed : 0.0; });
    add("engine_contact_impulse", +[]() -> double { const auto* c = contact(); return c ? c->impulse : 0.0; });
    add("engine_contact_material", +[]() -> const char* {
        const auto* c = contact();
        if (!c) return "";
        return (CallbackScope::current->gameplayText[3] = selfIsB(*c) ? c->materialB : c->materialA).c_str();
    });
    add("engine_contact_other_material", +[]() -> const char* {
        const auto* c = contact();
        if (!c) return "";
        return (CallbackScope::current->gameplayText[4] = selfIsB(*c) ? c->materialA : c->materialB).c_str();
    });

    // Server: a haptic pulse on one player's controllers (engine.haptic). hand 0 left, 1 right, -1 both; amplitude 0..1.
    add("engine_gameplay_haptic", +[](const char* player, std::int64_t hand, double amplitude, double seconds) -> bool {
        auto* host = callbackHost();
        if (host == nullptr || player == nullptr || *player == '\0' || hand < -1 || hand > 1) return false;
        if (!std::isfinite(amplitude) || !std::isfinite(seconds) || seconds <= 0.0) return false;
        return EngineEvent(host->events_, "engine.haptic").integer(hand).number(std::clamp(amplitude, 0.0, 1.0))
            .number(std::min(seconds, 2.0)).send(str(player));
    });
    // Server: an impact mark, a copy of the scene decal `decal` (name or instance id) at a point, facing along the normal;
    // every player sees it, players who join later too. Returns the mark id, or 0.
    add("engine_gameplay_decal_spawn", +[](const char* decal, double x, double y, double z, double nx, double ny, double nz, double size) -> std::int64_t {
        auto* host = callbackHost();
        if (host == nullptr) return 0;
        const double length = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (!(length > 1e-6)) return 0;
        return host->placeImpactMark(str(decal), { static_cast<float>(x), static_cast<float>(y), static_cast<float>(z) },
                                     { static_cast<float>(nx / length), static_cast<float>(ny / length), static_cast<float>(nz / length) },
                                     static_cast<float>(size));
    });
    add("engine_gameplay_decal_clear", +[]() -> bool { auto* host = callbackHost(); return host != nullptr && host->clearImpactMarks(); });
    // Client: a haptic pulse on this player's own controllers.
    add("engine_client_haptic", +[](std::int64_t hand, double amplitude, double seconds) -> bool {
        auto* host = callbackHost();
        if (host == nullptr || !host->client_.haptic || hand < -1 || hand > 1 || !std::isfinite(amplitude) || !std::isfinite(seconds)) return false;
        return host->client_.haptic(hand, std::clamp(amplitude, 0.0, 1.0), std::clamp(seconds, 0.0, 2.0));
    });

    // Client: runtime textures, sampled wherever a texture reference reads runtime:<name>.
    add("engine_client_texture_pixels", +[](const char* name, std::int64_t width, std::int64_t height, const void* values, bool data) -> bool {
        auto* host = callbackHost();
        if (host == nullptr || !host->client_.texturePixels || width < 1 || height < 1 || width > 512 || height > 512) return false;
        const auto elements = ReadVector<float>(values, keyedElementLimit);
        if (!elements || static_cast<std::int64_t>(elements->size()) != width * height * 4) return false;
        return host->client_.texturePixels(str(name), width, height, std::vector<float>(elements->begin(), elements->end()), data);
    });
    add("engine_client_texture_param", +[](const char* name, const char* key, double value) -> bool {
        auto* host = callbackHost();
        return host != nullptr && host->client_.textureParam && std::isfinite(value) && host->client_.textureParam(str(name), str(key), value);
    });
    add("engine_client_texture_graph", +[](const char* name, const char* graph, const char* output) -> bool {
        auto* host = callbackHost();
        return host != nullptr && host->client_.textureGraph && host->client_.textureGraph(str(name), str(graph), str(output));
    });
    add("engine_client_texture_generated", +[](const char* name) -> std::int64_t {
        auto* host = callbackHost();
        return host != nullptr && host->client_.textureGenerated ? host->client_.textureGenerated(str(name)) : -1;
    });

    add("engine_client_volume_set", +[](const char* name, const char* key, double value) -> bool {
        auto* host = callbackHost();
        return host != nullptr && host->client_.volumeSet && std::isfinite(value) && host->client_.volumeSet(str(name), str(key), value);
    });
    add("engine_client_volume_remove", +[](const char* name) -> bool {
        auto* host = callbackHost();
        return host != nullptr && host->client_.volumeRemove && host->client_.volumeRemove(str(name));
    });
    add("engine_client_volume_inside", +[](const char* name) -> std::int64_t {
        auto* host = callbackHost();
        return host != nullptr && host->client_.volumeInside ? host->client_.volumeInside(str(name)) : 0;
    });

    // Animation rigs (docs/ANIMATION_RIG.md): what a FRust state machine changes on an entity's AnimationRig. The entity may be
    // a placed object's root: its animated mesh part is used. Where the rig is drawn (every game client, the editor).
    static const auto withRig = [](std::int64_t entityId, auto&& fn) -> bool {
        auto* host = callbackHost();
        if (host == nullptr || entityId < 0) return false;
        std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
        auto& registry = host->world.Registry();
        const auto entity = animation::AnimatedEntity(registry, static_cast<entt::entity>(entityId));
        auto* rig = entity != entt::null ? registry.try_get<scene::AnimationRig>(entity) : nullptr;
        return rig != nullptr && fn(*rig, registry, entity);
    };
    add("engine_anim_layer_weight", +[](std::int64_t entity, const char* layer, double weight, double seconds) -> bool {
        return withRig(entity, [&](scene::AnimationRig& rig, auto&, auto) {
            return animation::SetLayerWeight(rig, juce::String(str(layer)), static_cast<float>(weight), static_cast<float>(seconds));
        });
    });
    add("engine_anim_layer_param", +[](std::int64_t entity, const char* layer, double value) -> bool {
        return withRig(entity, [&](scene::AnimationRig& rig, auto&, auto) {
            return animation::SetLayerParameter(rig, juce::String(str(layer)), static_cast<float>(value));
        });
    });
    add("engine_anim_layer_get", +[](std::int64_t entity, const char* layer) -> double {
        double value = -1.0;
        withRig(entity, [&](scene::AnimationRig& rig, auto&, auto) { value = animation::LayerWeight(rig, juce::String(str(layer))); return true; });
        return value;
    });
    add("engine_anim_ik_weight", +[](std::int64_t entity, const char* ik, double weight, double seconds) -> bool {
        return withRig(entity, [&](scene::AnimationRig& rig, auto&, auto) {
            return animation::SetIkWeight(rig, juce::String(str(ik)), static_cast<float>(weight), static_cast<float>(seconds));
        });
    });
    add("engine_anim_ik_target", +[](std::int64_t entity, const char* ik, double x, double y, double z) -> bool {
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
        return withRig(entity, [&](scene::AnimationRig& rig, auto&, auto) {
            return animation::SetIkTarget(rig, juce::String(str(ik)), engine::Vec3{ static_cast<float>(x), static_cast<float>(y), static_cast<float>(z) });
        });
    });
    add("engine_anim_ik_target_clear", +[](std::int64_t entity, const char* ik) -> bool {
        return withRig(entity, [&](scene::AnimationRig& rig, auto&, auto) { return animation::SetIkTarget(rig, juce::String(str(ik)), std::nullopt); });
    });
    add("engine_anim_event_next", +[](std::int64_t entity) -> const char* {
        if (CallbackScope::current == nullptr) return "";
        auto& text = CallbackScope::current->animationText;
        text.clear();
        withRig(entity, [&](scene::AnimationRig& rig, auto&, auto) { text = animation::TakeEvent(rig); return true; });
        return text.c_str();
    });
    add("engine_anim_event_take", +[](std::int64_t entity, const char* name) -> std::int64_t {
        int count = 0;
        withRig(entity, [&](scene::AnimationRig& rig, auto&, auto) { count = animation::TakeEvents(rig, str(name)); return true; });
        return count;
    });
    add("engine_anim_set_loop", +[](std::int64_t entityId, bool loop) -> bool {
        auto* host = callbackHost();
        if (host == nullptr || entityId < 0) return false;
        std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
        auto& registry = host->world.Registry();
        const auto entity = animation::AnimatedEntity(registry, static_cast<entt::entity>(entityId));
        auto* animator = entity != entt::null ? registry.try_get<scene::Animator>(entity) : nullptr;
        if (animator == nullptr) return false;
        animator->loop = loop;
        if (loop) animator->playing = true;
        return true;
    });
    add("engine_anim_play", +[](std::int64_t entityId, const char* clip, double blendSeconds, bool loop) -> bool {
        // Crossfades the base clip and restarts it (playing, looping or once): the state machine's "enter state".
        auto* host = callbackHost();
        if (host == nullptr || entityId < 0 || clip == nullptr) return false;
        std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
        auto& registry = host->world.Registry();
        const auto entity = animation::AnimatedEntity(registry, static_cast<entt::entity>(entityId));
        auto* animator = entity != entt::null ? registry.try_get<scene::Animator>(entity) : nullptr;
        if (animator == nullptr || animator->clips == nullptr) return false;
        // Already in it (playing, or crossfading into it): calling this every frame must not restart the clip or the fade.
        if (animator->activeClip >= 0 && static_cast<std::size_t>(animator->activeClip) < animator->clips->size()
            && (*animator->clips)[static_cast<std::size_t>(animator->activeClip)].name == juce::String(clip) && animator->playing)
            return true;
        if (!scene::CrossfadeAnimatorTo(*animator, clip, static_cast<int>(std::clamp(blendSeconds, 0.0, 10.0) * 1000.0))) return false;
        animator->time = 0.0f;
        animator->loop = loop;
        animator->playing = true;
        return true;
    });
    add("engine_anim_hit_ray", +[](double ox, double oy, double oz, double dx, double dy, double dz, double maxDistance) -> const char* {
        auto* host = callbackHost();
        if (host == nullptr || CallbackScope::current == nullptr) return "";
        auto& text = CallbackScope::current->animationText;
        std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
        text = animation::HitRay(host->world.Registry(), { static_cast<float>(ox), static_cast<float>(oy), static_cast<float>(oz) },
                                 { static_cast<float>(dx), static_cast<float>(dy), static_cast<float>(dz) }, static_cast<float>(maxDistance));
        return text.c_str();
    });

    // The client side reads the event being handled with the same accessors a request handler uses for its arguments.
    add("engine_client_event_name", +[]() -> const char* {
        auto* host = callbackHost();
        if (host == nullptr) return "";
        auto& value = CallbackScope::current->gameplayText[2];
        value = host->clientEventName_ ? host->clientEventName_() : std::string{};
        return value.c_str();
    });
    add("engine_client_event_arg_count", &EngineFrustHost::argumentCount);
    add("engine_client_event_arg_kind", &EngineFrustHost::argumentKind);
    add("engine_client_event_arg_int", &EngineFrustHost::argumentInteger);
    add("engine_client_event_arg_float", &EngineFrustHost::argumentNumber);
    add("engine_client_event_arg_bool", &EngineFrustHost::argumentBoolean);
    add("engine_client_event_arg_text", &EngineFrustHost::argumentText);
    add("engine_client_event_arg_length", &EngineFrustHost::argumentLength);
    add("engine_client_event_arg_read_floats", &EngineFrustHost::argumentReadFloats);
    add("engine_client_event_arg_read_ints", &EngineFrustHost::argumentReadInts);

    // Character appearance (docs/PLAYER_BODY.md): server-authoritative appearance on spawned player characters.
    add("engine_character_set_body", +[](std::int64_t entityId, const char* assetId) -> bool {
        auto* host = callbackHost();
        if (host == nullptr || entityId < 0 || assetId == nullptr) return false;
        std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
        // A character placed in a scene with no definition (a pooled body) has nothing drawn until a script dresses it. Treat it as
        // a spawned character from then on, or the setter refuses it and no body is ever built. The slot keeps it across a restore.
        auto& registry = host->world.Registry();
        const auto root = static_cast<entt::entity>(entityId);
        if (registry.valid(root)) {
            if (auto* instance = registry.try_get<scene::CharacterInstanceRef>(root);
                instance != nullptr && instance->definitionAssetId.isEmpty()
                && !static_cast<bool>(instance->state.getWithDefault(character::kRuntimeSpawned, false))) {
                const auto slot = "placed." + juce::Uuid().toString();
                instance->state.set("playerSlotId", slot);
                instance->state.set(character::kRuntimeSpawned, true);
                registry.emplace_or_replace<scene::RuntimeSpawnedCharacter>(root, scene::RuntimeSpawnedCharacter{ slot });
            }
        }
        return character::SetCharacterBody(host->world.Registry(), static_cast<entt::entity>(entityId), juce::String::fromUTF8(assetId));
    });
    add("engine_character_set_scale", +[](std::int64_t entityId, double height, double width) -> bool {
        auto* host = callbackHost();
        if (host == nullptr || entityId < 0) return false;
        std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
        return character::SetCharacterScale(host->world.Registry(), static_cast<entt::entity>(entityId),
                                            static_cast<float>(height), static_cast<float>(width));
    });
    add("engine_character_set_human_morphs", +[](std::int64_t entityId, std::int64_t mass, std::int64_t muscle,
        std::int64_t legs, std::int64_t jaw, std::int64_t nose, std::int64_t chin, std::int64_t frame,
        std::int64_t head, std::int64_t hair) -> bool {
        auto* host = callbackHost();
        if (host == nullptr || entityId < 0) return false;
        std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
        return character::SetCharacterHumanMorphs(host->world.Registry(), static_cast<entt::entity>(entityId),
            { mass, muscle, legs, jaw, nose, chin, frame, head, hair });
    });
    add("engine_character_set_part_visible", +[](std::int64_t entityId, const char* pattern, bool visible) -> bool {
        auto* host = callbackHost();
        if (host == nullptr || entityId < 0 || pattern == nullptr) return false;
        std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
        return character::SetCharacterPartVisible(host->world.Registry(), static_cast<entt::entity>(entityId),
                                                  juce::String::fromUTF8(pattern), visible);
    });
    add("engine_character_set_part_tint", +[](std::int64_t entityId, const char* pattern, double r, double g, double b) -> bool {
        auto* host = callbackHost();
        if (host == nullptr || entityId < 0 || pattern == nullptr) return false;
        std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
        return character::SetCharacterPartTint(host->world.Registry(), static_cast<entt::entity>(entityId),
                                               juce::String::fromUTF8(pattern), static_cast<float>(r), static_cast<float>(g), static_cast<float>(b));
    });
    add("engine_character_clear_appearance", +[](std::int64_t entityId) -> bool {
        auto* host = callbackHost();
        if (host == nullptr || entityId < 0) return false;
        std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
        return character::ClearCharacterAppearance(host->world.Registry(), static_cast<entt::entity>(entityId));
    });
    // Morph catalogue (docs/PLAYER_BODY.md 4a/4c): profile text is "id=value,id=value" (validated, small); catalogues and proxy
    // garments are game content documents loaded by name before they are used.
    add("engine_character_set_morph_profile", +[](std::int64_t entityId, const char* profile) -> bool {
        auto* host = callbackHost();
        if (host == nullptr || entityId < 0 || profile == nullptr) return false;
        std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
        return character::SetCharacterMorphProfile(host->world.Registry(), static_cast<entt::entity>(entityId), juce::String::fromUTF8(profile));
    });
    add("engine_content_load_morph_catalogue", +[](const char* name) -> bool {
        auto* host = callbackHost();
        std::string text;
        if (host == nullptr || !host->contentTextProvider || name == nullptr || !host->contentTextProvider(name, text) || text.size() > 4u * 1024 * 1024) return false;
        juce::var document;
        if (!juce::JSON::parse(juce::String::fromUTF8(text.c_str()), document).wasOk()) return false;
        auto catalogue = std::make_shared<character::MorphCatalogue>();
        juce::String error;
        if (!character::ParseMorphCatalogue(document, *catalogue, error)) return false;
        std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
        return character::InstallMorphCatalogue(host->world.Registry(), std::move(catalogue));
    });
    add("engine_content_load_proxy_garment", +[](const char* name) -> bool {
        auto* host = callbackHost();
        std::string text;
        if (host == nullptr || !host->contentTextProvider || name == nullptr || !host->contentTextProvider(name, text) || text.size() > 4u * 1024 * 1024) return false;
        juce::var document;
        character::ProxyGarmentDocument parsed;
        juce::String error;
        if (!juce::JSON::parse(juce::String::fromUTF8(text.c_str()), document).wasOk() || !character::ParseProxyGarment(document, parsed, error)) return false;
        std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
        return character::InstallProxyGarment(host->world.Registry(), name, document);
    });
    add("engine_character_part_names", +[](std::int64_t entityId) -> const char* {
        auto* host = callbackHost();
        if (host == nullptr || CallbackScope::current == nullptr || entityId < 0) return "";
        std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
        auto& value = CallbackScope::current->gameplayText[3];
        value = character::CharacterPartNames(host->world.Registry(), static_cast<entt::entity>(entityId)).toStdString();
        return value.c_str();
    });
}

std::int64_t EngineFrustHost::argumentCount()
{
    const auto* host = callbackHost();
    return host != nullptr && host->arguments_.count ? host->arguments_.count() : 0;
}
std::int64_t EngineFrustHost::argumentKind(std::int64_t index)
{
    const auto* host = callbackHost();
    return host != nullptr && host->arguments_.kind ? host->arguments_.kind(index) : -1;
}
std::int64_t EngineFrustHost::argumentInteger(std::int64_t index)
{
    const auto* host = callbackHost();
    return host != nullptr && host->arguments_.integer ? host->arguments_.integer(index) : 0;
}
double EngineFrustHost::argumentNumber(std::int64_t index)
{
    const auto* host = callbackHost();
    return host != nullptr && host->arguments_.number ? host->arguments_.number(index) : 0.0;
}
bool EngineFrustHost::argumentBoolean(std::int64_t index)
{
    const auto* host = callbackHost();
    return host != nullptr && host->arguments_.boolean && host->arguments_.boolean(index);
}
const char* EngineFrustHost::argumentText(std::int64_t index)
{
    auto* host = callbackHost();
    if (host == nullptr) return "";
    auto& value = CallbackScope::current->gameplayText[4];
    value = host->arguments_.text ? host->arguments_.text(index) : std::string{};
    return value.c_str();
}
std::int64_t EngineFrustHost::argumentLength(std::int64_t index)
{
    const auto* host = callbackHost();
    return host != nullptr && host->arguments_.length ? host->arguments_.length(index) : -1;
}
std::int64_t EngineFrustHost::argumentReadFloats(std::int64_t index, void* destination, std::int64_t count)
{
    const auto* host = callbackHost();
    if (host == nullptr || !host->arguments_.read) return -1;
    if (count == 0) return host->arguments_.read(index, 4, nullptr, 0);
    const auto target = WriteArray<float>(destination, count, keyedElementLimit);
    return target ? host->arguments_.read(index, 4, reinterpret_cast<std::uint8_t*>(target->data()), count) : -1;
}
std::int64_t EngineFrustHost::argumentReadInts(std::int64_t index, void* destination, std::int64_t count)
{
    const auto* host = callbackHost();
    if (host == nullptr || !host->arguments_.read) return -1;
    if (count == 0) return host->arguments_.read(index, 5, nullptr, 0);
    const auto target = WriteArray<std::int64_t>(destination, count, keyedElementLimit);
    return target ? host->arguments_.read(index, 5, reinterpret_cast<std::uint8_t*>(target->data()), count) : -1;
}

void EngineFrustHost::gameplayEvent(std::int64_t recipient, const char* name, std::int64_t tick)
{
    // A player who joins is sent the impact marks still showing, so every player sees the same marks.
    if (name != nullptr && std::string_view(name) == "on_player_joined" && gameplay_.player) sendImpactMarks(gameplay_.player());
    callPluginHook(name, recipient, tick);
    for (const auto& [entityId, pod] : attachedObjectBehaviors()) {
        if (recipient != -1 && recipient != entityId) continue;
        const auto key = behaviorKey(pod);
        const auto hook = reinterpret_cast<ObjectLifecycleHook>(runtime.getFunction(key, name));
        if (hook == nullptr || isBehaviorPaused(entityId)) continue;
        CallbackScope scope(*this, entityId);
        scope.module = key;
        if (const auto fault = creation::frust::RunGuarded(key, [&] { (void)hook(tick); })) disableFaultedModule(key, *fault);
    }
}

const char* EngineFrustHost::regionAt(double x, double y, double z)
{
    auto* host = callbackHost();
    if (host == nullptr || !host->spatial_.address) return "";
    return (CallbackScope::current->address = host->spatial_.address(x, y, z)).c_str();
}
const char* EngineFrustHost::entityRegion(const char* id)
{
    auto* host = callbackHost();
    if (host == nullptr || id == nullptr || !host->spatial_.membership) return "";
    return (CallbackScope::current->membership = host->spatial_.membership(id)).c_str();
}
const char* EngineFrustHost::createRuntimeEntity(const char* name, double x, double y, double z, const char* behavior)
{
    auto* host = callbackHost();
    if (host == nullptr || name == nullptr || behavior == nullptr || !host->spatial_.create) return "";
    return (CallbackScope::current->newEntity = host->spatial_.create(name, x, y, z, behavior, {})).c_str();
}
std::string EngineFrustHost::keyedId(const char* name, std::int64_t key)
{
    if (name == nullptr) return {};
    const std::string base(name);
    if (base.empty() || base.size() > 80) return {};
    for (const char c : base)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) return {};
    return base + "." + std::to_string(key);
}
const char* EngineFrustHost::runtimeKeyedId(const char* name, std::int64_t key)
{
    if (CallbackScope::current == nullptr) return "";
    return CallbackScope::current->keyedIds.emplace_back(keyedId(name, key)).c_str();
}
const char* EngineFrustHost::createKeyedRuntimeEntity(const char* name, std::int64_t key, double x, double y, double z, const char* behavior)
{
    auto* host = callbackHost();
    const auto id = keyedId(name, key);
    if (host == nullptr || id.empty() || behavior == nullptr || !host->spatial_.create) return "";
    return CallbackScope::current->keyedIds.emplace_back(host->spatial_.create(name, x, y, z, behavior, id)).c_str();
}
bool EngineFrustHost::setRuntimeReconstructible(const char* id, bool reconstructible)
{
    auto* host = callbackHost();
    return host && id && host->spatial_.reconstructible && host->spatial_.reconstructible(id, reconstructible);
}
bool EngineFrustHost::setRuntimeClientReconstructed(const char* id, bool clientReconstructed)
{
    auto* host = callbackHost();
    return host && id && host->spatial_.clientReconstructed && host->spatial_.clientReconstructed(id, clientReconstructed);
}
std::int64_t EngineFrustHost::runtimeEntityKey(const char* id)
{
    if (id == nullptr) return -1;
    const std::string text(id);
    const auto dot = text.rfind('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 >= text.size() || text.size() - dot > 21) return -1;
    std::size_t at = dot + 1;
    const bool negative = text[at] == '-';
    if (negative && ++at >= text.size()) return -1;
    std::int64_t value = 0;
    for (; at < text.size(); ++at) {
        const char c = text[at];
        if (c < '0' || c > '9' || value > (INT64_MAX - (c - '0')) / 10) return -1;
        value = value * 10 + (c - '0');
    }
    if (keyedId(text.substr(0, dot).c_str(), negative ? -value : value) != text) return -1;
    return negative ? -value : value;
}
bool EngineFrustHost::destroyRuntimeEntity(const char* id)
{
    auto* host = callbackHost();
    return host && id && host->spatial_.destroy && host->spatial_.destroy(id);
}
bool EngineFrustHost::moveRuntimeEntity(const char* id, double x, double y, double z)
{
    auto* host = callbackHost();
    return host && id && host->spatial_.transform && host->spatial_.transform(id, x, y, z);
}
double EngineFrustHost::entityPosition(const char* id, std::int64_t axis)
{
    auto* host = callbackHost();
    return host && id && axis >= 0 && axis <= 2 && host->zones_.entityPosition ? host->zones_.entityPosition(id, axis) : 0.0;
}
bool EngineFrustHost::defineBody(std::int64_t id, double x, double y, double z, double extent, double gravity)
{
    auto* host = callbackHost();
    return host && host->zones_.defineBody && host->zones_.defineBody(id, x, y, z, extent, gravity);
}
std::int64_t EngineFrustHost::bodyAt(double x, double y, double z)
{
    auto* host = callbackHost();
    return host && host->zones_.bodyAt ? host->zones_.bodyAt(x, y, z) : -1;
}
bool EngineFrustHost::geometryBegin(const char* id, std::int64_t kind, const char* material)
{
    auto* host = callbackHost();
    if (!host || !id || !material || !host->spatial_.begin || !host->spatial_.begin(id, kind, material)) return false;
    CallbackScope::current->isDraftOwner = true;
    return true;
}
bool EngineFrustHost::geometryVertex(double x, double y, double z, double nx, double ny, double nz, double u, double v)
{
    auto* host = callbackHost();
    return host && CallbackScope::current->isDraftOwner && host->spatial_.vertex && host->spatial_.vertex({
        {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)},
        {static_cast<float>(nx), static_cast<float>(ny), static_cast<float>(nz)},
        {static_cast<float>(u), static_cast<float>(v)}});
}
bool EngineFrustHost::geometryIndex(std::int64_t index)
{
    auto* host = callbackHost();
    return host && CallbackScope::current->isDraftOwner && host->spatial_.index && host->spatial_.index(index);
}
bool EngineFrustHost::geometryFinish(bool commit)
{
    auto* host = callbackHost();
    if (!host || !CallbackScope::current->isDraftOwner || !host->spatial_.finish) return false;
    CallbackScope::current->isDraftOwner = false;
    return host->spatial_.finish(commit);
}
bool EngineFrustHost::geometrySubmit(const char* id, std::int64_t kind, const char* material, const void* vertices, const void* indices)
{
    return submitGeometry(id, kind, material, vertices, indices, nullptr, nullptr);
}
bool EngineFrustHost::geometrySubmitColored(const char* id, std::int64_t kind, const char* material, const void* vertices,
                                            const void* indices, const void* colors)
{
    return colors != nullptr && submitGeometry(id, kind, material, vertices, indices, nullptr, colors);
}
bool EngineFrustHost::geometrySubmitBlended(const char* id, std::int64_t kind, const char* material, const void* vertices,
                                            const void* indices, const void* blends)
{
    return blends != nullptr && submitGeometry(id, kind, material, vertices, indices, blends, nullptr);
}
bool EngineFrustHost::submitGeometry(const char* id, std::int64_t kind, const char* material, const void* vertices, const void* indices,
                                     const void* blends, const void* colors)
{
    constexpr std::int64_t floatsPerVertex = 8, blendFloatsPerVertex = 8;
    auto* host = callbackHost();
    if (!host || !id || !material || !host->spatial_.submit) return false;
    const auto floats = ReadVector<float>(vertices);
    const auto triangles = ReadVector<std::int64_t>(indices);
    if (!floats || !triangles || floats->size() % floatsPerVertex != 0) return false;
    std::optional<std::span<const float>> blendFloats;
    if (blends != nullptr) {
        blendFloats = ReadVector<float>(blends);
        if (!blendFloats || blendFloats->size() != floats->size() / floatsPerVertex * blendFloatsPerVertex) return false;
    }
    std::optional<std::span<const float>> colorFloats;   // RGBA per vertex, linear 0-1
    if (colors != nullptr) {
        colorFloats = ReadVector<float>(colors);
        if (!colorFloats || colorFloats->size() != floats->size() / floatsPerVertex * 4) return false;
    }
    std::vector<Vertex> copiedVertices(floats->size() / floatsPerVertex);
    for (std::size_t i = 0; i < copiedVertices.size(); ++i) {
        const float* source = floats->data() + i * floatsPerVertex;
        copiedVertices[i] = Vertex{{source[0], source[1], source[2]}, {source[3], source[4], source[5]}, {source[6], source[7]}};
        if (blendFloats) {
            const float* blend = blendFloats->data() + i * blendFloatsPerVertex;
            for (int slot = 0; slot < 4; ++slot) {
                copiedVertices[i].materialIds[slot] = blend[slot];
                copiedVertices[i].materialWeights[slot] = blend[4 + slot];
            }
        }
        if (colorFloats)
            for (int c = 0; c < 4; ++c) copiedVertices[i].color[c] = (*colorFloats)[i * 4 + c];
    }
    std::vector<std::uint32_t> copiedIndices;
    copiedIndices.reserve(triangles->size());
    for (const auto index : *triangles) {
        if (index < 0 || index >= static_cast<std::int64_t>(copiedVertices.size())) return false;
        copiedIndices.push_back(static_cast<std::uint32_t>(index));
    }
    return host->spatial_.submit(id, kind, material, std::move(copiedVertices), std::move(copiedIndices));
}
bool EngineFrustHost::fieldMesh(const char* id, const char* material, const void* field, const void* materials, std::int64_t cellsX,
                                std::int64_t cellsY, std::int64_t cellsZ, double spacing, double originX, double originY, double originZ,
                                std::int64_t seams)
{
    auto* host = callbackHost();
    if (!host) return false;
    const auto samples = ReadVector<float>(field);
    const auto ids = ReadVector<std::int64_t>(materials);
    if (!samples || !ids) return false;
    return host->submitFieldMesh(id, material, *samples, *ids, cellsX, cellsY, cellsZ, spacing, originX, originY, originZ, seams);
}
bool EngineFrustHost::submitFieldMesh(const char* id, const char* material, std::span<const float> samples, std::span<const std::int64_t> ids,
                                      std::int64_t cellsX, std::int64_t cellsY, std::int64_t cellsZ, double spacing, double originX,
                                      double originY, double originZ, std::int64_t seams)
{
    if (!id || !material || !spatial_.fieldMesh || (!ids.empty() && ids.size() != samples.size())) return false;
    std::vector<std::uint16_t> copiedIds;
    copiedIds.reserve(ids.size());
    for (const auto value : ids) {
        if (value < 0 || value > 65535) return false;
        copiedIds.push_back(static_cast<std::uint16_t>(value));
    }
    const auto axis = [](std::int64_t cells) { return cells >= 1 && cells <= 64 ? static_cast<int>(cells) : 0; };
    const std::array<int, 3> cells{axis(cellsX), axis(cellsY), axis(cellsZ)};
    if (cells[0] == 0 || cells[1] == 0 || cells[2] == 0) return false;
    if (seams < 0 || seams >= (std::int64_t{1} << 54)) return false;
    return spatial_.fieldMesh(id, material, std::vector<float>(samples.begin(), samples.end()), std::move(copiedIds), cells,
                              spacing, {originX, originY, originZ}, engine::LodSeams::Unpack(seams));
}

// Background jobs ------------------------------------------------------------------------------------------------------
std::int64_t EngineFrustHost::jobSubmit(const char* function, const void* input, std::int64_t tag)
{
    auto* host = callbackHost();
    if (host == nullptr || function == nullptr) return -1;
    const auto& module = CallbackScope::current->Module();
    const auto values = ReadVector<double>(input, host->jobLimits_.inputElements);
    const auto fn = module.empty() ? nullptr : reinterpret_cast<ObjectLifecycleHook>(host->runtime.getFunction(module, function));
    std::size_t ofModule = 0;
    for (const auto& [id, job] : host->gameJobs_) { (void)id; if (job->module == module) ++ofModule; }
    if (!host->jobs_.submit || fn == nullptr || !values || ofModule >= host->jobLimits_.perModule
        || host->gameJobs_.size() >= host->jobLimits_.total) {
        ++host->jobCounts_.refused;
        return -1;
    }
    auto job = std::make_shared<GameJob>();
    job->id = host->nextJobId_++;
    job->tag = tag;
    job->recipient = CallbackScope::current->entity;
    job->module = module;
    job->function = fn;
    job->input.assign(values->begin(), values->end());
    const auto run = [job] {
        // A job cancelled before it starts never runs; one that starts finishes (FRust code cannot be interrupted), and
        // releaseModuleJobs waits for it.
        if (job->cancelled.load()) return;
        job->phase.store(1);
        if (job->cancelled.load()) { job->phase.store(2); return; }
        RunningJob running{job->id, &job->input, &job->floats, &job->ints};
        runningJob = &running;
        auto* const target = job.get();
        auto fault = creation::frust::RunGuarded(target->module, [target] { target->status = target->function(target->id); });
        runningJob = nullptr;
        if (fault) job->fault = std::move(*fault);
        job->phase.store(2);
    };
    host->gameJobs_.emplace(job->id, job);
    if (!host->jobs_.submit(run, [host, job] { host->finishJob(job); })) {
        host->gameJobs_.erase(job->id);
        ++host->jobCounts_.refused;
        return -1;
    }
    ++host->jobCounts_.submitted;
    return job->id;
}
void EngineFrustHost::finishJob(const std::shared_ptr<GameJob>& job)
{
    gameJobs_.erase(job->id);
    if (job->cancelled.load()) return;
    if (job->fault) {
        ++jobCounts_.faulted;
        disableFaultedModule(job->module, *job->fault);
        return;
    }
    if (!runtime.isLoaded(job->module)) return;
    const auto hook = reinterpret_cast<ObjectLifecycleHook>(runtime.getFunction(job->module, "on_job_done"));
    ++jobCounts_.delivered;
    if (hook == nullptr) return;
    std::int64_t recipient = -1;
    {
        // The submitting entity may have been unloaded meanwhile; the hook then runs without one.
        std::lock_guard lock(world.RegistryMutex());
        const auto entity = static_cast<entt::entity>(static_cast<std::uint32_t>(job->recipient));
        if (job->recipient >= 0 && world.Registry().valid(entity)) recipient = job->recipient;
    }
    CallbackScope scope(*this, recipient);
    scope.module = job->module;
    doneJob_ = job;
    const auto tick = static_cast<std::int64_t>(world.CurrentTick());
    const auto fault = creation::frust::RunGuarded(job->module, [&] { (void)hook(tick); });
    doneJob_.reset();
    if (fault) disableFaultedModule(job->module, *fault);
}
void EngineFrustHost::releaseModuleJobs(const std::string& key)
{
    for (auto it = gameJobs_.begin(); it != gameJobs_.end();) {
        if (!key.empty() && it->second->module != key) { ++it; continue; }
        it->second->cancelled.store(true);
        while (it->second->phase.load() == 1) std::this_thread::yield();
        ++jobCounts_.cancelled;
        it = gameJobs_.erase(it);
    }
}
void EngineFrustHost::unloadModule(const std::string& key)
{
    releaseModuleJobs(key);
    runtime.unload(key);
}
EngineFrustHost::JobStats EngineFrustHost::jobStats() const
{
    auto stats = jobCounts_;
    stats.outstanding = gameJobs_.size();
    return stats;
}
std::int64_t EngineFrustHost::jobId() { return runningJob != nullptr ? runningJob->id : -1; }
std::int64_t EngineFrustHost::jobInputCount() { return runningJob != nullptr ? static_cast<std::int64_t>(runningJob->input->size()) : -1; }
double EngineFrustHost::jobInput(std::int64_t index)
{
    return runningJob != nullptr && index >= 0 && index < static_cast<std::int64_t>(runningJob->input->size())
        ? (*runningJob->input)[static_cast<std::size_t>(index)] : 0.0;
}
bool EngineFrustHost::jobOutputFloats(const void* values)
{
    const auto read = runningJob != nullptr ? ReadVector<float>(values) : std::nullopt;
    if (!read) return false;
    runningJob->floats->assign(read->begin(), read->end());
    return true;
}
bool EngineFrustHost::jobOutputInts(const void* values)
{
    const auto read = runningJob != nullptr ? ReadVector<std::int64_t>(values) : std::nullopt;
    if (!read) return false;
    runningJob->ints->assign(read->begin(), read->end());
    return true;
}
std::int64_t EngineFrustHost::jobDoneId() { auto* host = callbackHost(); return host && host->doneJob_ ? host->doneJob_->id : -1; }
std::int64_t EngineFrustHost::jobDoneTag() { auto* host = callbackHost(); return host && host->doneJob_ ? host->doneJob_->tag : 0; }
std::int64_t EngineFrustHost::jobDoneStatus() { auto* host = callbackHost(); return host && host->doneJob_ ? host->doneJob_->status : 0; }
std::int64_t EngineFrustHost::jobReadFloats(void* destination, std::int64_t count)
{
    auto* host = callbackHost();
    if (!host || !host->doneJob_) return -1;
    const auto& values = host->doneJob_->floats;
    if (count == 0) return static_cast<std::int64_t>(values.size());
    const auto target = WriteArray<float>(destination, count);
    if (!target) return -1;
    const auto n = std::min(target->size(), values.size());
    std::copy_n(values.begin(), n, target->begin());
    return static_cast<std::int64_t>(values.size());
}
std::int64_t EngineFrustHost::jobReadInts(void* destination, std::int64_t count)
{
    auto* host = callbackHost();
    if (!host || !host->doneJob_) return -1;
    const auto& values = host->doneJob_->ints;
    if (count == 0) return static_cast<std::int64_t>(values.size());
    const auto target = WriteArray<std::int64_t>(destination, count);
    if (!target) return -1;
    const auto n = std::min(target->size(), values.size());
    std::copy_n(values.begin(), n, target->begin());
    return static_cast<std::int64_t>(values.size());
}
bool EngineFrustHost::jobFieldMesh(const char* id, const char* material, std::int64_t cellsX, std::int64_t cellsY, std::int64_t cellsZ,
                                   double spacing, double originX, double originY, double originZ, std::int64_t seams)
{
    auto* host = callbackHost();
    if (!host || !host->doneJob_) return false;
    return host->submitFieldMesh(id, material, host->doneJob_->floats, host->doneJob_->ints, cellsX, cellsY, cellsZ, spacing,
                                 originX, originY, originZ, seams);
}
bool EngineFrustHost::terrainEdit(std::int64_t op, double x, double y, double z, double radius, double strength, std::int64_t material)
{
    auto* host = callbackHost();
    return host && host->terrain_.edit && host->terrain_.edit(op, x, y, z, radius, strength, material);
}
double EngineFrustHost::terrainRaycast(double ox, double oy, double oz, double dx, double dy, double dz, double maxDistance)
{
    auto* host = callbackHost();
    return host && host->terrain_.raycast ? host->terrain_.raycast(ox, oy, oz, dx, dy, dz, maxDistance) : -1.0;
}
double EngineFrustHost::terrainHeight(double x, double z)
{
    auto* host = callbackHost();
    return host && host->terrain_.height ? host->terrain_.height(x, z) : terrainNoHeight;
}
bool EngineFrustHost::terrainLoad(const char* name, const char* material)
{
    auto* host = callbackHost();
    return host && name != nullptr && material != nullptr && host->terrain_.load && host->terrain_.load(name, material);
}
std::int64_t EngineFrustHost::vegetationCount(const char* entity)
{
    auto* host = callbackHost();
    return host && entity != nullptr && host->vegetation_.count ? host->vegetation_.count(entity) : -1;
}
std::int64_t EngineFrustHost::vegetationNearest(const char* entity, double x, double y, double z, double radius)
{
    auto* host = callbackHost();
    return host && entity != nullptr && host->vegetation_.nearest ? host->vegetation_.nearest(entity, x, y, z, radius) : -1;
}
double EngineFrustHost::vegetationPosition(const char* entity, std::int64_t index, std::int64_t what)
{
    auto* host = callbackHost();
    return host && entity != nullptr && host->vegetation_.position ? host->vegetation_.position(entity, index, what) : std::nan("");
}
std::int64_t EngineFrustHost::vegetationState(const char* entity, std::int64_t index)
{
    auto* host = callbackHost();
    return host && entity != nullptr && host->vegetation_.state ? host->vegetation_.state(entity, index) : -1;
}
std::int64_t EngineFrustHost::vegetationSetState(const char* entity, std::int64_t index, std::int64_t state)
{
    auto* host = callbackHost();
    return host && entity != nullptr && host->vegetation_.setState ? host->vegetation_.setState(entity, index, state) : -1;
}
std::int64_t EngineFrustHost::vegetationModified(const char* entity)
{
    auto* host = callbackHost();
    return host && entity != nullptr && host->vegetation_.modified ? host->vegetation_.modified(entity) : -1;
}
std::int64_t EngineFrustHost::lodLevel(double distance, double baseDistance, std::int64_t levels, double hysteresis, std::int64_t current)
{
    engine::LodPolicy policy;
    policy.baseDistance = baseDistance;
    policy.levels = static_cast<int>(std::clamp<std::int64_t>(levels, 1, 16));
    policy.hysteresis = hysteresis;
    return engine::SelectLodLevel(policy, std::isfinite(distance) ? std::max(distance, 0.0) : 0.0, static_cast<int>(std::clamp<std::int64_t>(current, -1, 16)));
}
std::int64_t EngineFrustHost::lodSeams(std::int64_t level, const void* neighbours)
{
    const auto levels = ReadVector<std::int64_t>(neighbours);
    if (!levels || levels->size() != 18) return -1;
    const auto clampLevel = [](std::int64_t v) { return v < 0 ? -1 : static_cast<int>(std::min<std::int64_t>(v, 16)); };
    engine::LodNeighbours faces;
    engine::LodEdgeNeighbours edges;
    for (int i = 0; i < 6; ++i) faces[i] = clampLevel((*levels)[i]);
    for (int i = 0; i < 12; ++i) edges[i] = clampLevel((*levels)[6 + i]);
    return engine::LodSeamsFor(static_cast<int>(std::clamp<std::int64_t>(level, 0, 16)), faces, edges).Pack();
}
bool EngineFrustHost::geometryRemove(const char* id, bool collision)
{
    auto* host = callbackHost();
    return host && id && host->spatial_.remove && host->spatial_.remove(id, collision);
}

std::int64_t EngineFrustHost::currentTick()
{
    auto* const host = callbackHost();
    return host != nullptr ? static_cast<std::int64_t>(host->world.CurrentTick()) : 0;
}

std::int64_t EngineFrustHost::runtimeIsServer()
{
    auto* const host = callbackHost();
    return host != nullptr && host->isServer() ? 1 : 0;
}

std::int64_t EngineFrustHost::firstTransformEntity()
{
    auto* const host = callbackHost();
    if (host == nullptr) {
        return -1;
    }

    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    const auto view = host->world.Registry().view<engine::Transform>();
    const auto first = view.begin();
    if (first == view.end()) {
        return -1;
    }
    return static_cast<std::int64_t>(entt::to_integral(*first));
}

std::int64_t EngineFrustHost::currentObjectEntity()
{
    return CallbackScope::current != nullptr ? CallbackScope::current->entity : -1;
}

std::int64_t EngineFrustHost::entityFindByName(const char* name)
{
    auto* const host = callbackHost();
    if (host == nullptr || name == nullptr) return -1;
    const juce::String target(name);
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    const auto view = host->world.Registry().view<scene::Name>();
    for (const auto entity : view)
        if (view.get<scene::Name>(entity).value == target)
            return static_cast<std::int64_t>(entt::to_integral(entity));
    return -1;
}

std::int64_t EngineFrustHost::entityFindByInstanceId(const char* instanceId)
{
    auto* const host = callbackHost();
    if (host == nullptr || instanceId == nullptr) return -1;
    const juce::String target(instanceId);
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    const auto view = host->world.Registry().view<scene::InstanceId>();
    for (const auto entity : view)
        if (view.get<scene::InstanceId>(entity).value == target)
            return static_cast<std::int64_t>(entt::to_integral(entity));
    return -1;
}

namespace {
juce::Identifier PodVariableKey(const char* podId, const char* name) {
    return juce::Identifier(juce::String(podId != nullptr ? podId : "") + "." + juce::String(name != nullptr ? name : ""));
}
}

bool EngineFrustHost::podGetVariableBool(std::int64_t entityId, const char* podId, const char* name)
{
    auto* const host = callbackHost();
    if (host == nullptr || entityId < 0) return false;
    const auto entity = static_cast<entt::entity>(entityId);
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    auto& registry = host->world.Registry();
    const auto* state = registry.valid(entity) ? registry.try_get<scene::ObjectState>(entity) : nullptr;
    return state != nullptr && static_cast<bool>(state->values[PodVariableKey(podId, name)]);
}

std::int64_t EngineFrustHost::podSetVariableBool(std::int64_t entityId, const char* podId, const char* name, bool value)
{
    auto* const host = callbackHost();
    if (host == nullptr || entityId < 0) return 0;
    const auto entity = static_cast<entt::entity>(entityId);
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    auto& registry = host->world.Registry();
    if (!registry.valid(entity)) return 0;
    registry.get_or_emplace<scene::ObjectState>(entity).values.set(PodVariableKey(podId, name), value);
    return 1;
}

std::int64_t EngineFrustHost::podGetVariableInt(std::int64_t entityId, const char* podId, const char* name)
{
    auto* const host = callbackHost();
    if (host == nullptr || entityId < 0) return 0;
    const auto entity = static_cast<entt::entity>(entityId);
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    auto& registry = host->world.Registry();
    const auto* state = registry.valid(entity) ? registry.try_get<scene::ObjectState>(entity) : nullptr;
    return state != nullptr ? static_cast<std::int64_t>(state->values[PodVariableKey(podId, name)]) : 0;
}

std::int64_t EngineFrustHost::podSetVariableInt(std::int64_t entityId, const char* podId, const char* name, std::int64_t value)
{
    auto* const host = callbackHost();
    if (host == nullptr || entityId < 0) return 0;
    const auto entity = static_cast<entt::entity>(entityId);
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    auto& registry = host->world.Registry();
    if (!registry.valid(entity)) return 0;
    registry.get_or_emplace<scene::ObjectState>(entity).values.set(PodVariableKey(podId, name), value);
    return 1;
}

const char* EngineFrustHost::podGetVariableString(std::int64_t entityId, const char* podId, const char* name)
{
    auto* const host = callbackHost();
    if (CallbackScope::current == nullptr) return "";
    auto& value = CallbackScope::current->variableValue;
    value.clear();
    if (host == nullptr || entityId < 0) return value.c_str();
    const auto entity = static_cast<entt::entity>(entityId);
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    auto& registry = host->world.Registry();
    if (const auto* state = registry.valid(entity) ? registry.try_get<scene::ObjectState>(entity) : nullptr) {
        value = state->values[PodVariableKey(podId, name)].toString().toStdString();
    }
    return value.c_str();
}

const char* EngineFrustHost::contentText(const char* name)
{
    auto* const host = callbackHost();
    std::string text;
    if (host == nullptr || !host->contentTextProvider || name == nullptr || !host->contentTextProvider(name, text)) return "";
    return ReturnCallbackText(std::move(text));
}

const char* EngineFrustHost::textLookup(const char* key, const char* language)
{
    auto* const host = callbackHost();
    std::string text;
    if (host == nullptr || !host->textLookupProvider || key == nullptr || !host->textLookupProvider(key, language != nullptr ? language : "", text)) return "";
    return ReturnCallbackText(std::move(text));
}

bool EngineFrustHost::assetExists(const char* assetDisplayName)
{
    auto* const host = callbackHost();
    if (host == nullptr || !host->assetExistsProvider || assetDisplayName == nullptr) return false;
    return host->assetExistsProvider(assetDisplayName);
}

std::int64_t EngineFrustHost::animSetActiveClip(std::int64_t entityId, const char* clipName)
{
    auto* const host = callbackHost();
    if (host == nullptr || entityId < 0 || clipName == nullptr || *clipName == '\0') return 0;
    const auto entity = static_cast<entt::entity>(entityId);
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    auto& registry = host->world.Registry();
    auto* animator = registry.valid(entity) ? registry.try_get<scene::Animator>(entity) : nullptr;
    if (animator == nullptr || animator->clips == nullptr) return 0;

    const auto& clips = *animator->clips;
    for (std::size_t i = 0; i < clips.size(); ++i) {
        if (clips[i].name == clipName) {
            animator->activeClip = static_cast<int>(i);
            animator->time = 0.0f;
            animator->blendFromClip = -1;
            animator->blendFromTime = 0.0f;
            animator->blendTime = 0.0f;
            animator->blendDuration = 0.0f;
            return 1;
        }
    }
    return 0;
}

std::int64_t EngineFrustHost::animCrossfadeTo(std::int64_t entityId, const char* clipName, std::int64_t blendMillis)
{
    auto* const host = callbackHost();
    if (host == nullptr || entityId < 0) return 0;
    const auto entity = static_cast<entt::entity>(entityId);
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    auto& registry = host->world.Registry();
    auto* animator = registry.valid(entity) ? registry.try_get<scene::Animator>(entity) : nullptr;
    if (animator == nullptr) return 0;
    return scene::CrossfadeAnimatorTo(*animator, clipName, static_cast<int>(blendMillis)) ? 1 : 0;
}

std::int64_t EngineFrustHost::animSetPlaybackSpeedPerMille(std::int64_t entityId, std::int64_t speedPerMille)
{
    auto* const host = callbackHost();
    if (host == nullptr || entityId < 0) return 0;
    const auto entity = static_cast<entt::entity>(entityId);
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    auto& registry = host->world.Registry();
    auto* animator = registry.valid(entity) ? registry.try_get<scene::Animator>(entity) : nullptr;
    if (animator == nullptr) return 0;
    animator->playbackSpeed = static_cast<float>(speedPerMille) / 1000.0f;
    return 1;
}

const char* EngineFrustHost::animGetActiveClipName(std::int64_t entityId)
{
    auto* const host = callbackHost();
    if (CallbackScope::current == nullptr) return "";
    auto& value = CallbackScope::current->animationClip;
    value.clear();
    if (host == nullptr || entityId < 0) return value.c_str();
    const auto entity = static_cast<entt::entity>(entityId);
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    auto& registry = host->world.Registry();
    const auto* animator = registry.valid(entity) ? registry.try_get<const scene::Animator>(entity) : nullptr;
    if (animator != nullptr && animator->clips != nullptr && animator->activeClip >= 0 &&
        static_cast<std::size_t>(animator->activeClip) < animator->clips->size()) {
        value = (*animator->clips)[static_cast<std::size_t>(animator->activeClip)].name.toStdString();
    }
    return value.c_str();
}

std::int64_t EngineFrustHost::animGetClipDurationMillis(std::int64_t entityId, const char* clipName)
{
    auto* const host = callbackHost();
    if (host == nullptr || entityId < 0 || clipName == nullptr) return 0;
    const auto entity = static_cast<entt::entity>(entityId);
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    auto& registry = host->world.Registry();
    const auto* animator = registry.valid(entity) ? registry.try_get<const scene::Animator>(entity) : nullptr;
    if (animator == nullptr || animator->clips == nullptr) return 0;
    for (const auto& clip : *animator->clips) {
        if (clip.name == clipName) {
            return static_cast<std::int64_t>(clip.duration * 1000.0f);
        }
    }
    return 0;
}

bool EngineFrustHost::animIsBlending(std::int64_t entityId)
{
    auto* const host = callbackHost();
    if (host == nullptr || entityId < 0) return false;
    const auto entity = static_cast<entt::entity>(entityId);
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    auto& registry = host->world.Registry();
    const auto* animator = registry.valid(entity) ? registry.try_get<const scene::Animator>(entity) : nullptr;
    return animator != nullptr && animator->blendFromClip >= 0;
}

bool EngineFrustHost::inputIsActionActive(const char* actionName)
{
    auto* const host = callbackHost();
    if (host == nullptr || host->inputActionSystem_ == nullptr || actionName == nullptr) return false;
    return host->inputActionSystem_->IsActionActive(actionName);
}

bool EngineFrustHost::inputWasActionPressed(const char* actionName)
{
    auto* const host = callbackHost();
    if (host == nullptr || host->inputActionSystem_ == nullptr || actionName == nullptr) return false;
    return host->inputActionSystem_->WasActionPressed(actionName);
}

bool EngineFrustHost::inputWasActionReleased(const char* actionName)
{
    auto* const host = callbackHost();
    if (host == nullptr || host->inputActionSystem_ == nullptr || actionName == nullptr) return false;
    return host->inputActionSystem_->WasActionReleased(actionName);
}

std::int64_t EngineFrustHost::inputGetActionValuePerMille(const char* actionName)
{
    auto* const host = callbackHost();
    if (host == nullptr || host->inputActionSystem_ == nullptr || actionName == nullptr) return 0;
    return host->inputActionSystem_->GetActionValuePerMille(actionName);
}

std::int64_t EngineFrustHost::physicsSetRigidBody(std::int64_t entityId, std::int64_t motionType, double mass,
                                                  double friction, double restitution,
                                                  double linearDamping, double angularDamping)
{
    auto* const host = callbackHost();
    if (host == nullptr || entityId < 0) return 0;
    const auto entity = static_cast<entt::entity>(entityId);
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    auto& registry = host->world.Registry();
    if (!registry.valid(entity)) return 0;

    auto& rigidBody = registry.get_or_emplace<physics::RigidBodyComponent>(entity);
    rigidBody.motionType = motionType == 0 ? physics::MotionType::Static
                          : motionType == 1 ? physics::MotionType::Kinematic
                                            : physics::MotionType::Dynamic;
    rigidBody.mass = static_cast<float>(mass);
    rigidBody.friction = static_cast<float>(friction);
    rigidBody.restitution = static_cast<float>(restitution);
    rigidBody.linearDamping = static_cast<float>(linearDamping);
    rigidBody.angularDamping = static_cast<float>(angularDamping);
    // Deliberately does NOT create the Jolt body itself -- PhysicsWorld's
    // own reconciliation pass in Advance() does that once both this and
    // ColliderComponent are present, so a Pod can set the two config
    // nodes in either order (Jolt vendoring plan, Decision 3).
    return 1;
}

std::int64_t EngineFrustHost::physicsSetColliderShape(std::int64_t entityId, std::int64_t shapeKind,
                                                      double halfExtentX, double halfExtentY, double halfExtentZ,
                                                      double radius, double halfHeight, std::int64_t collisionLayer,
                                                      bool isSensor)
{
    auto* const host = callbackHost();
    if (host == nullptr || entityId < 0) return 0;
    const auto entity = static_cast<entt::entity>(entityId);
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    auto& registry = host->world.Registry();
    if (!registry.valid(entity)) return 0;

    auto& collider = registry.get_or_emplace<physics::ColliderComponent>(entity);
    collider.shape = shapeKind == 1 ? physics::ColliderShapeKind::Sphere
                    : shapeKind == 2 ? physics::ColliderShapeKind::Capsule
                                     : physics::ColliderShapeKind::Box;
    collider.halfExtentX = static_cast<float>(halfExtentX);
    collider.halfExtentY = static_cast<float>(halfExtentY);
    collider.halfExtentZ = static_cast<float>(halfExtentZ);
    collider.radius = static_cast<float>(radius);
    collider.halfHeight = static_cast<float>(halfHeight);
    collider.collisionLayer = static_cast<std::uint16_t>(collisionLayer);
    collider.isSensor = isSensor;
    return 1;
}

std::int64_t EngineFrustHost::physicsApplyForce(std::int64_t entityId, double x, double y, double z)
{
    auto* const host = callbackHost();
    if (host == nullptr || host->physicsWorld_ == nullptr || entityId < 0) return 0;
    host->physicsWorld_->ApplyForce(host->world, entityId,
                                          static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));
    return 1;
}

std::int64_t EngineFrustHost::physicsApplyImpulse(std::int64_t entityId, double x, double y, double z)
{
    auto* const host = callbackHost();
    if (host == nullptr || host->physicsWorld_ == nullptr || entityId < 0) return 0;
    host->physicsWorld_->ApplyImpulse(host->world, entityId,
                                            static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));
    return 1;
}

std::int64_t EngineFrustHost::physicsSetLinearVelocity(std::int64_t entityId, double x, double y, double z)
{
    auto* const host = callbackHost();
    if (host == nullptr || host->physicsWorld_ == nullptr || entityId < 0) return 0;
    host->physicsWorld_->SetLinearVelocity(host->world, entityId,
                                                 static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));
    return 1;
}

double EngineFrustHost::physicsGetLinearVelocityX(std::int64_t entityId)
{
    auto* const host = callbackHost();
    if (host == nullptr || host->physicsWorld_ == nullptr || entityId < 0) return 0.0;
    float x = 0, y = 0, z = 0;
    host->physicsWorld_->GetLinearVelocity(host->world, entityId, x, y, z);
    return static_cast<double>(x);
}

double EngineFrustHost::physicsGetLinearVelocityY(std::int64_t entityId)
{
    auto* const host = callbackHost();
    if (host == nullptr || host->physicsWorld_ == nullptr || entityId < 0) return 0.0;
    float x = 0, y = 0, z = 0;
    host->physicsWorld_->GetLinearVelocity(host->world, entityId, x, y, z);
    return static_cast<double>(y);
}

double EngineFrustHost::physicsGetLinearVelocityZ(std::int64_t entityId)
{
    auto* const host = callbackHost();
    if (host == nullptr || host->physicsWorld_ == nullptr || entityId < 0) return 0.0;
    float x = 0, y = 0, z = 0;
    host->physicsWorld_->GetLinearVelocity(host->world, entityId, x, y, z);
    return static_cast<double>(z);
}

bool EngineFrustHost::physicsRaycast(double originX, double originY, double originZ,
                                     double dirX, double dirY, double dirZ, double maxDistance)
{
    auto* const host = callbackHost();
    if (host == nullptr || host->physicsWorld_ == nullptr) return false;
    const auto hit = host->physicsWorld_->CastRay(
        static_cast<float>(originX), static_cast<float>(originY), static_cast<float>(originZ),
        static_cast<float>(dirX), static_cast<float>(dirY), static_cast<float>(dirZ),
        static_cast<float>(maxDistance));
    host->lastRaycastHit_.hit = hit.hit;
    host->lastRaycastHit_.hitEntity = hit.hitEntity;
    host->lastRaycastHit_.distance = static_cast<double>(hit.distance);
    host->lastRaycastHit_.normalX = static_cast<double>(hit.normalX);
    host->lastRaycastHit_.normalY = static_cast<double>(hit.normalY);
    host->lastRaycastHit_.normalZ = static_cast<double>(hit.normalZ);
    return hit.hit;
}

std::int64_t EngineFrustHost::physicsRaycastHitEntity()
{
    auto* const host = callbackHost();
    return host != nullptr ? host->lastRaycastHit_.hitEntity : -1;
}

double EngineFrustHost::physicsRaycastHitDistance()
{
    auto* const host = callbackHost();
    return host != nullptr ? host->lastRaycastHit_.distance : 0.0;
}

double EngineFrustHost::physicsRaycastNormalX()
{
    auto* const host = callbackHost();
    return host != nullptr ? host->lastRaycastHit_.normalX : 0.0;
}

double EngineFrustHost::physicsRaycastNormalY()
{
    auto* const host = callbackHost();
    return host != nullptr ? host->lastRaycastHit_.normalY : 0.0;
}

const char* EngineFrustHost::spawnObject(const char* definition, double x, double y, double z)
{
    auto* const host = callbackHost();
    if (host == nullptr || definition == nullptr || !host->objects_.spawn) return "";
    return (CallbackScope::current->newEntity = host->objects_.spawn(definition, x, y, z)).c_str();
}

std::int64_t EngineFrustHost::clientAppLength(const char* key)
{
    auto* const host = callbackHost();
    return host && key && host->client_.appLength ? host->client_.appLength(key) : -1;
}
double EngineFrustHost::clientAppValue(const char* key, std::int64_t index)
{
    auto* const host = callbackHost();
    return host && key && host->client_.appValue ? host->client_.appValue(key, index) : 0.0;
}
std::int64_t EngineFrustHost::clientAppInt(const char* key, std::int64_t index)
{
    auto* const host = callbackHost();
    return host && key && host->client_.appInt ? host->client_.appInt(key, index) : 0;
}
const char* EngineFrustHost::clientAppText(const char* key)
{
    auto* const host = callbackHost();
    if (!host || !CallbackScope::current || !key || !host->client_.appText) return "";
    return CallbackScope::current->keyedIds.emplace_back(host->client_.appText(key)).c_str();
}
std::int64_t EngineFrustHost::clientAppReadInts(const char* key, void* destination, std::int64_t count)
{
    auto* const host = callbackHost();
    if (!host || !key || !host->client_.appLength || !host->client_.appInt) return -1;
    const auto len = host->client_.appLength(key);
    if (len < 0) return -1;
    if (count == 0) return len;
    const auto target = WriteArray<std::int64_t>(destination, count, keyedElementLimit);
    if (!target) return -1;
    const auto n = std::min(len, count);
    for (std::int64_t i = 0; i < n; ++i) (*target)[static_cast<std::size_t>(i)] = host->client_.appInt(key, i);
    return len;
}
bool EngineFrustHost::submitClientFieldMesh(const char* chunkKey, const char* material, std::span<const float> samples,
                                            std::span<const std::int64_t> ids, std::int64_t cellsX, std::int64_t cellsY,
                                            std::int64_t cellsZ, double spacing, double originX, double originY, double originZ,
                                            std::int64_t seams)
{
    if (!chunkKey || !material || !client_.fieldMesh || (!ids.empty() && ids.size() != samples.size())) return false;
    std::vector<std::uint16_t> copiedIds;
    copiedIds.reserve(ids.size());
    for (const auto value : ids) {
        if (value < 0 || value > 65535) return false;
        copiedIds.push_back(static_cast<std::uint16_t>(value));
    }
    const auto axis = [](std::int64_t cells) { return cells >= 1 && cells <= 64 ? static_cast<int>(cells) : 0; };
    const std::array<int, 3> cells{axis(cellsX), axis(cellsY), axis(cellsZ)};
    if (cells[0] == 0 || cells[1] == 0 || cells[2] == 0) return false;
    if (seams < 0 || seams >= (std::int64_t{1} << 54)) return false;
    return client_.fieldMesh(chunkKey, material, std::vector<float>(samples.begin(), samples.end()), std::move(copiedIds), cells,
                             spacing, {originX, originY, originZ}, engine::LodSeams::Unpack(seams));
}
bool EngineFrustHost::clientFieldMesh(const char* chunkKey, const char* material, const void* field, const void* materials,
                                      std::int64_t cellsX, std::int64_t cellsY, std::int64_t cellsZ, double spacing,
                                      double originX, double originY, double originZ, std::int64_t seams)
{
    auto* const host = callbackHost();
    if (!host) return false;
    const auto samples = ReadVector<float>(field);
    const auto ids = ReadVector<std::int64_t>(materials);
    if (!samples || !ids) return false;
    return host->submitClientFieldMesh(chunkKey, material, *samples, *ids, cellsX, cellsY, cellsZ, spacing, originX, originY, originZ, seams);
}
bool EngineFrustHost::clientJobFieldMesh(const char* chunkKey, const char* material, std::int64_t cellsX, std::int64_t cellsY,
                                         std::int64_t cellsZ, double spacing, double originX, double originY, double originZ,
                                         std::int64_t seams)
{
    auto* const host = callbackHost();
    if (!host || !host->doneJob_) return false;
    return host->submitClientFieldMesh(chunkKey, material, host->doneJob_->floats, host->doneJob_->ints, cellsX, cellsY, cellsZ, spacing,
                                       originX, originY, originZ, seams);
}
bool EngineFrustHost::clientFieldRemove(const char* chunkKey)
{
    auto* const host = callbackHost();
    return host && chunkKey && host->client_.fieldRemove && host->client_.fieldRemove(chunkKey);
}
std::int64_t EngineFrustHost::clientFieldCount()
{
    auto* const host = callbackHost();
    return host && host->client_.fieldCount ? host->client_.fieldCount() : 0;
}
bool EngineFrustHost::clientCacheWrite(const char* key, const void* ints)
{
    auto* const host = callbackHost();
    if (!host || !key || !host->client_.cacheWrite) return false;
    const auto values = ReadVector<std::int64_t>(ints, 524288);
    if (!values) return false;
    return host->client_.cacheWrite(key, std::vector<std::int64_t>(values->begin(), values->end()));
}
std::int64_t EngineFrustHost::clientCacheRead(const char* key, void* destination, std::int64_t count)
{
    auto* const host = callbackHost();
    if (!host || !key || !host->client_.cacheRead || count < 0 || count > 524288) return -1;
    if (count == 0) return host->client_.cacheRead(key, nullptr, 0);
    const auto target = WriteArray<std::int64_t>(destination, count, 524288);
    if (!target) return -1;
    return host->client_.cacheRead(key, target->data(), count);
}
bool EngineFrustHost::clientCacheDelete(const char* key)
{
    auto* const host = callbackHost();
    return host && key && host->client_.cacheDelete && host->client_.cacheDelete(key);
}
std::int64_t EngineFrustHost::clientDecorSpawn(const char* definition, double x, double y, double z)
{
    auto* const host = callbackHost();
    return host && definition && host->client_.decorSpawn ? host->client_.decorSpawn(definition, x, y, z) : -1;
}
bool EngineFrustHost::clientDecorMove(std::int64_t handle, double x, double y, double z)
{
    auto* const host = callbackHost();
    return host && host->client_.decorMove && host->client_.decorMove(handle, x, y, z);
}
bool EngineFrustHost::clientDecorDestroy(std::int64_t handle)
{
    auto* const host = callbackHost();
    return host && host->client_.decorDestroy && host->client_.decorDestroy(handle);
}
std::int64_t EngineFrustHost::clientDecorCount()
{
    auto* const host = callbackHost();
    return host && host->client_.decorCount ? host->client_.decorCount() : 0;
}
bool EngineFrustHost::clientEnvironmentSet(const char* key, double value)
{
    auto* const host = callbackHost();
    return host && key && host->client_.environment && host->client_.environment(key, value);
}
std::int64_t EngineFrustHost::clientAudioPlay(const char* clip, double x, double y, double z)
{
    auto* const host = callbackHost();
    return host && clip && host->client_.audioPlay ? host->client_.audioPlay(clip, x, y, z) : -1;
}
bool EngineFrustHost::clientAudioStop(std::int64_t handle)
{
    auto* const host = callbackHost();
    return host && host->client_.audioStop && host->client_.audioStop(handle);
}
bool EngineFrustHost::clientAudioMove(std::int64_t handle, double x, double y, double z)
{
    auto* const host = callbackHost();
    return host && host->client_.audioMove && host->client_.audioMove(handle, x, y, z);
}
bool EngineFrustHost::clientAudioSet(std::int64_t handle, const char* key, double value)
{
    auto* const host = callbackHost();
    return host && key && host->client_.audioSet && host->client_.audioSet(handle, key, value);
}
bool EngineFrustHost::clientAudioBus(const char* bus, double gain)
{
    auto* const host = callbackHost();
    return host && bus && host->client_.audioBus && host->client_.audioBus(bus, gain);
}
bool EngineFrustHost::clientSequencePlay(const char* name, std::int64_t policy)
{
    auto* const host = callbackHost();
    return host && name && policy >= 0 && policy <= 2 && host->client_.sequencePlay && host->client_.sequencePlay(name, policy);
}
bool EngineFrustHost::clientSequenceStop()
{
    auto* const host = callbackHost();
    return host && host->client_.sequenceStop && host->client_.sequenceStop();
}
bool EngineFrustHost::clientSequencePlaying()
{
    auto* const host = callbackHost();
    return host && host->client_.sequencePlaying && host->client_.sequencePlaying();
}
const char* EngineFrustHost::clientSequencePoll()
{
    auto* const host = callbackHost();
    if (host == nullptr || !host->client_.sequencePoll) return "";
    return (CallbackScope::current->definitionText = host->client_.sequencePoll()).c_str();
}
std::int64_t EngineFrustHost::clientAudioVoices()
{
    auto* const host = callbackHost();
    return host && host->client_.audioVoices ? host->client_.audioVoices() : 0;
}
double EngineFrustHost::clientPlayerPosition(std::int64_t axis)
{
    auto* const host = callbackHost();
    return host && host->client_.playerPosition ? host->client_.playerPosition(axis) : 0.0;
}
bool EngineFrustHost::clientLeaveGame()
{
    auto* const host = callbackHost();
    return host && host->client_.leaveGame && host->client_.leaveGame();
}

std::int64_t EngineFrustHost::objectDefinitionCount()
{
    auto* const host = callbackHost();
    return host && host->objects_.definitions ? static_cast<std::int64_t>(host->objects_.definitions().size()) : 0;
}

const char* EngineFrustHost::objectDefinitionId(std::int64_t index)
{
    auto* const host = callbackHost();
    if (host == nullptr || index < 0 || !host->objects_.definitions) return "";
    const auto ids = host->objects_.definitions();
    return (CallbackScope::current->definitionText = index < static_cast<std::int64_t>(ids.size()) ? ids[static_cast<std::size_t>(index)] : std::string{}).c_str();
}

std::int64_t EngineFrustHost::playerCount()
{
    auto* const host = callbackHost();
    return host && host->players_.list ? static_cast<std::int64_t>(host->players_.list().size()) : 0;
}

std::int64_t EngineFrustHost::playerPermissions(const char* player)
{
    auto* const host = callbackHost();
    return host && player && host->players_.permissions ? host->players_.permissions(player) : 0;
}

const char* EngineFrustHost::playerId(std::int64_t index)
{
    auto* const host = callbackHost();
    if (host == nullptr || index < 0 || !host->players_.list) return "";
    const auto ids = host->players_.list();
    return (CallbackScope::current->playerText = index < static_cast<std::int64_t>(ids.size()) ? ids[static_cast<std::size_t>(index)] : std::string{}).c_str();
}

std::int64_t EngineFrustHost::playerEntity(const char* player)
{
    auto* const host = callbackHost();
    return host && player && host->players_.entity ? host->players_.entity(player) : -1;
}

bool EngineFrustHost::playerOnline(const char* player)
{
    auto* const host = callbackHost();
    return host && player && host->players_.online && host->players_.online(player);
}

bool EngineFrustHost::playerFlag(const char* player, const char* kind, std::int64_t weight, const char* detail)
{
    auto* const host = callbackHost();
    return host && player && kind && host->players_.flag && host->players_.flag(player, kind, weight, detail ? detail : "");
}

std::int64_t EngineFrustHost::playerSuspicion(const char* player)
{
    auto* const host = callbackHost();
    return host && player && host->players_.suspicion ? host->players_.suspicion(player) : 0;
}

bool EngineFrustHost::playerRemove(const char* player, const char* reason)
{
    auto* const host = callbackHost();
    return host && player && host->players_.remove && host->players_.remove(player, reason ? reason : "");
}

bool EngineFrustHost::playerPlace(const char* player, double x, double y, double z)
{
    auto* const host = callbackHost();
    return host && player && std::isfinite(x) && std::isfinite(y) && std::isfinite(z) && host->players_.place
        && host->players_.place(player, x, y, z);
}

bool EngineFrustHost::scopePlayer(const char* player)
{
    auto* const host = callbackHost();
    return host && player && host->players_.scope && host->players_.scope(player);
}

std::int64_t EngineFrustHost::entityList(std::int64_t offset, void* destination, std::int64_t capacity)
{
    auto* const host = callbackHost();
    if (host == nullptr || offset < 0 || capacity < 0) return -1;
    const auto target = WriteArray<std::int64_t>(destination, capacity, keyedElementLimit);
    if (!target) return -1;
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    const auto view = host->world.Registry().view<const engine::Transform>();
    std::int64_t index = 0, written = 0;
    for (const auto entity : view) {
        if (index++ < offset || written >= static_cast<std::int64_t>(target->size())) continue;
        (*target)[static_cast<std::size_t>(written++)] = static_cast<std::int64_t>(entt::to_integral(entity));
    }
    return index;
}

bool EngineFrustHost::entitySetTransform(std::int64_t entityId, double px, double py, double pz, double rx, double ry, double rz,
                                         double sx, double sy, double sz)
{
    auto* const host = callbackHost();
    if (host == nullptr || entityId < 0) return false;
    for (const double v : {px, py, pz, rx, ry, rz, sx, sy, sz}) if (!std::isfinite(v)) return false;
    const auto entity = static_cast<entt::entity>(static_cast<std::uint32_t>(entityId));
    {
        std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
        auto& registry = host->world.Registry();
        if (!registry.valid(entity) || !registry.all_of<engine::Transform>(entity)) return false;
        auto& transform = registry.get<engine::Transform>(entity);
        transform.eulerRotationRadians = {static_cast<float>(rx), static_cast<float>(ry), static_cast<float>(rz)};
        transform.scale = {static_cast<float>(sx), static_cast<float>(sy), static_cast<float>(sz)};
        transform.position = {static_cast<float>(px), static_cast<float>(py), static_cast<float>(pz)};
    }
    // A body follows: PhysicsWorld moves it (and its zone bookkeeping) to the new position.
    if (host->physicsWorld_ != nullptr)
        host->physicsWorld_->SetPosition(host->world, entityId, static_cast<float>(px), static_cast<float>(py), static_cast<float>(pz));
    return true;
}

double EngineFrustHost::entityTransform(std::int64_t entityId, std::int64_t component)
{
    auto* const host = callbackHost();
    if (host == nullptr || entityId < 0 || component < 0 || component > 8) return 0.0;
    const auto entity = static_cast<entt::entity>(static_cast<std::uint32_t>(entityId));
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    auto& registry = host->world.Registry();
    if (!registry.valid(entity) || !registry.all_of<engine::Transform>(entity)) return 0.0;
    const auto& t = registry.get<engine::Transform>(entity);
    const float values[9] = {t.position.x, t.position.y, t.position.z, t.eulerRotationRadians.x, t.eulerRotationRadians.y,
                             t.eulerRotationRadians.z, t.scale.x, t.scale.y, t.scale.z};
    return values[component];
}

const char* EngineFrustHost::entityInstanceId(std::int64_t entity)
{
    auto* const host = callbackHost();
    if (host == nullptr || entity < 0) return "";
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    const auto handle = static_cast<entt::entity>(static_cast<std::uint32_t>(entity));
    auto& registry = host->world.Registry();
    const auto* id = registry.valid(handle) ? registry.try_get<scene::InstanceId>(handle) : nullptr;
    return (CallbackScope::current->instance = id ? id->value.toStdString() : std::string{}).c_str();
}

std::int64_t EngineFrustHost::physicsOverlap(std::int64_t shape, double cx, double cy, double cz, double a, double b, double c,
                                             double yaw, std::int64_t zone, bool includeSensors, void* destination, std::int64_t capacity)
{
    auto* const host = callbackHost();
    if (host == nullptr || host->physicsWorld_ == nullptr || shape < 0 || shape > 2 || zone < 0 || capacity < 0) return -1;
    const auto target = WriteArray<std::int64_t>(destination, capacity, keyedElementLimit);
    if (!target) return -1;
    const auto found = host->physicsWorld_->Overlap(host->world, static_cast<physics::PhysicsWorld::QueryShape>(shape),
        {static_cast<float>(cx), static_cast<float>(cy), static_cast<float>(cz)}, static_cast<float>(a), static_cast<float>(b),
        static_cast<float>(c), static_cast<float>(yaw), static_cast<std::uint32_t>(zone), includeSensors, target->size());
    std::copy(found.begin(), found.end(), target->begin());
    return static_cast<std::int64_t>(found.size());
}

std::int64_t EngineFrustHost::physicsContents(std::int64_t volume, bool includeSensors, void* destination, std::int64_t capacity)
{
    auto* const host = callbackHost();
    if (host == nullptr || host->physicsWorld_ == nullptr || volume < 0 || capacity < 0) return -1;
    const auto target = WriteArray<std::int64_t>(destination, capacity, keyedElementLimit);
    if (!target) return -1;
    const auto found = host->physicsWorld_->Contents(host->world, volume, includeSensors, target->size());
    std::copy(found.begin(), found.end(), target->begin());
    return static_cast<std::int64_t>(found.size());
}

bool EngineFrustHost::physicsContains(std::int64_t container, std::int64_t inner)
{
    auto* const host = callbackHost();
    return host && host->physicsWorld_ && container >= 0 && inner >= 0 && host->physicsWorld_->Contains(host->world, container, inner);
}

bool EngineFrustHost::entityAttach(std::int64_t child, std::int64_t parent, double x, double y, double z, double rx, double ry, double rz)
{
    auto* const host = callbackHost();
    return host && host->physicsWorld_ && child >= 0 && parent >= 0
        && host->physicsWorld_->Attach(host->world, child, parent,
            {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)},
            {static_cast<float>(rx), static_cast<float>(ry), static_cast<float>(rz)});
}

bool EngineFrustHost::entityDetach(std::int64_t child)
{
    auto* const host = callbackHost();
    return host && host->physicsWorld_ && child >= 0 && host->physicsWorld_->Detach(host->world, child);
}

std::int64_t EngineFrustHost::jointCreate(std::int64_t a, std::int64_t b, std::int64_t kind, double ax, double ay, double az, double dx,
                                          double dy, double dz, double limitMin, double limitMax)
{
    auto* const host = callbackHost();
    if (host == nullptr || host->physicsWorld_ == nullptr || a < 0 || b < 0 || kind < 0 || kind > 4) return -1;
    return host->physicsWorld_->CreateJoint(host->world, a, b, static_cast<physics::JointKind>(kind),
        {static_cast<float>(ax), static_cast<float>(ay), static_cast<float>(az)},
        {static_cast<float>(dx), static_cast<float>(dy), static_cast<float>(dz)}, static_cast<float>(limitMin), static_cast<float>(limitMax));
}

bool EngineFrustHost::jointDestroy(std::int64_t a, std::int64_t id)
{
    auto* const host = callbackHost();
    return host && host->physicsWorld_ && a >= 0 && id > 0 && host->physicsWorld_->DestroyJoint(host->world, a, static_cast<int>(id));
}

bool EngineFrustHost::jointMotor(std::int64_t a, std::int64_t id, std::int64_t mode, double target, double force)
{
    auto* const host = callbackHost();
    return host && host->physicsWorld_ && a >= 0 && id > 0 && mode >= 0 && mode <= 2
        && host->physicsWorld_->SetJointMotor(host->world, a, static_cast<int>(id), static_cast<physics::JointMotorMode>(mode),
                                              static_cast<float>(target), static_cast<float>(force));
}

bool EngineFrustHost::jointServo(std::int64_t a, std::int64_t id, double goal, double speed, double force)
{
    auto* const host = callbackHost();
    return host && host->physicsWorld_ && a >= 0 && id > 0 &&
           host->physicsWorld_->SetJointServo(host->world, a, static_cast<int>(id), static_cast<float>(goal), static_cast<float>(speed), static_cast<float>(force));
}

bool EngineFrustHost::jointAtGoal(std::int64_t a, std::int64_t id, double tolerance)
{
    auto* const host = callbackHost();
    return host && host->physicsWorld_ && a >= 0 && id > 0 && host->physicsWorld_->JointAtGoal(host->world, a, static_cast<int>(id), static_cast<float>(tolerance));
}

double EngineFrustHost::jointPosition(std::int64_t a, std::int64_t id)
{
    auto* const host = callbackHost();
    return host && host->physicsWorld_ && a >= 0 && id > 0 ? host->physicsWorld_->JointPosition(a, static_cast<int>(id)) : 0.0;
}

bool EngineFrustHost::jointLive(std::int64_t a, std::int64_t id)
{
    auto* const host = callbackHost();
    return host && host->physicsWorld_ && a >= 0 && id > 0 && host->physicsWorld_->JointLive(a, static_cast<int>(id));
}

double EngineFrustHost::physicsRaycastNormalZ()
{
    auto* const host = callbackHost();
    return host != nullptr ? host->lastRaycastHit_.normalZ : 0.0;
}

std::int64_t EngineFrustHost::podSetVariableString(std::int64_t entityId, const char* podId, const char* name, const char* value)
{
    auto* const host = callbackHost();
    if (host == nullptr || entityId < 0) return 0;
    const auto entity = static_cast<entt::entity>(entityId);
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    auto& registry = host->world.Registry();
    if (!registry.valid(entity)) return 0;
    registry.get_or_emplace<scene::ObjectState>(entity).values.set(PodVariableKey(podId, name), juce::String(value != nullptr ? value : ""));
    return 1;
}

std::int64_t EngineFrustHost::setPositionX(std::int64_t entityId, std::int64_t positionX)
{
    auto* const host = callbackHost();
    if (host == nullptr || entityId < 0) {
        return 0;
    }

    const auto entity = static_cast<entt::entity>(entityId);
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    auto& registry = host->world.Registry();
    if (!registry.valid(entity) || !registry.all_of<engine::Transform>(entity)) {
        return 0;
    }

    registry.get<engine::Transform>(entity).position.x = static_cast<float>(positionX);
    return 1;
}

std::int64_t EngineFrustHost::setMaterialColorParameter(std::int64_t entityId, const char* parameterName,
                                                          std::int64_t r255, std::int64_t g255, std::int64_t b255)
{
    auto* const host = callbackHost();
    if (host == nullptr || entityId < 0 || parameterName == nullptr || *parameterName == '\0') return 0;

    const auto entity = static_cast<entt::entity>(entityId);
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    auto& registry = host->world.Registry();
    if (!registry.valid(entity)) return 0;

    auto& overrides = registry.get_or_emplace<engine::MaterialParameterOverrides>(entity);
    overrides.colors[parameterName] = engine::Vec3{
        juce::jlimit<float>(0.0f, 255.0f, static_cast<float>(r255)) / 255.0f,
        juce::jlimit<float>(0.0f, 255.0f, static_cast<float>(g255)) / 255.0f,
        juce::jlimit<float>(0.0f, 255.0f, static_cast<float>(b255)) / 255.0f,
    };
    return 1;
}

std::int64_t EngineFrustHost::setMaterialScalarParameter(std::int64_t entityId, const char* parameterName, std::int64_t valuePerMille)
{
    auto* const host = callbackHost();
    if (host == nullptr || entityId < 0 || parameterName == nullptr || *parameterName == '\0') return 0;

    const auto entity = static_cast<entt::entity>(entityId);
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    auto& registry = host->world.Registry();
    if (!registry.valid(entity)) return 0;

    auto& overrides = registry.get_or_emplace<engine::MaterialParameterOverrides>(entity);
    overrides.scalars[parameterName] = static_cast<float>(valuePerMille) / 1000.0f;
    return 1;
}

std::int64_t EngineFrustHost::setMaterialOpacity(std::int64_t entityId, double opacity)
{
    auto* const host = callbackHost();
    if (host == nullptr || entityId < 0 || !std::isfinite(opacity)) return 0;

    const auto entity = static_cast<entt::entity>(entityId);
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    auto& registry = host->world.Registry();
    if (!registry.valid(entity)) return 0;

    registry.get_or_emplace<engine::Tint>(entity).opacity = static_cast<float>(juce::jlimit(0.0, 1.0, opacity));
    return 1;
}

std::int64_t EngineFrustHost::clientLightSet(std::int64_t entityId, bool enabled, double intensity)
{
    auto* const host = callbackHost();
    if (host == nullptr || entityId < 0 || !std::isfinite(intensity) || intensity < 0.0) return 0;
    const auto entity = static_cast<entt::entity>(entityId);
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    auto& registry = host->world.Registry();
    auto* light = registry.valid(entity) ? registry.try_get<scene::LightSource>(entity) : nullptr;
    if (light == nullptr) return 0;
    light->enabled = enabled;
    light->intensity = static_cast<float>(intensity);
    return 1;
}

std::int64_t EngineFrustHost::clientLightColor(std::int64_t entityId, double r, double g, double b)
{
    auto* const host = callbackHost();
    if (host == nullptr || entityId < 0 || !std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b)) return 0;
    const auto entity = static_cast<entt::entity>(entityId);
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    auto& registry = host->world.Registry();
    auto* light = registry.valid(entity) ? registry.try_get<scene::LightSource>(entity) : nullptr;
    if (light == nullptr) return 0;
    light->color = { static_cast<float>(std::max(0.0, r)), static_cast<float>(std::max(0.0, g)), static_cast<float>(std::max(0.0, b)) };
    return 1;
}

std::int64_t EngineFrustHost::controlParticles(std::int64_t entityId, int action, int count, std::array<float, 3> position, double value)
{
    auto* const host = callbackHost();
    if (host == nullptr || entityId < 0) return 0;
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    return scene::ControlParticles(host->world.Registry(), static_cast<entt::entity>(entityId), static_cast<scene::ParticleAction>(action),
                                   count, position, value) ? 1 : 0;
}

std::int64_t EngineFrustHost::clientParticlesPlay(std::int64_t entityId, bool playing)
{
    return controlParticles(entityId, static_cast<int>(playing ? scene::ParticleAction::play : scene::ParticleAction::stop), 0, {}, 0.0);
}

std::int64_t EngineFrustHost::clientParticlesBurst(std::int64_t entityId, std::int64_t count)
{
    return controlParticles(entityId, static_cast<int>(scene::ParticleAction::burst), static_cast<int>(std::clamp<std::int64_t>(count, 0, 10000)), {}, 0.0);
}

std::int64_t EngineFrustHost::clientParticlesRestart(std::int64_t entityId)
{
    return controlParticles(entityId, static_cast<int>(scene::ParticleAction::restart), 0, {}, 0.0);
}

std::int64_t EngineFrustHost::clientDecalOpacity(std::int64_t entityId, double opacity)
{
    auto* const host = callbackHost();
    if (host == nullptr || entityId < 0 || !std::isfinite(opacity)) return 0;
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    auto& registry = host->world.Registry();
    const auto entity = static_cast<entt::entity>(entityId);
    auto* decal = registry.valid(entity) ? registry.try_get<scene::Decal>(entity) : nullptr;
    if (decal == nullptr) return 0;
    decal->opacity = static_cast<float>(std::clamp(opacity, 0.0, 1.0));
    return 1;
}

std::int64_t EngineFrustHost::clientDecalFrame(std::int64_t entityId, std::int64_t frame)
{
    auto* const host = callbackHost();
    if (host == nullptr || entityId < 0 || frame < 0) return 0;
    std::lock_guard<std::mutex> lock(host->world.RegistryMutex());
    auto& registry = host->world.Registry();
    const auto entity = static_cast<entt::entity>(entityId);
    auto* decal = registry.valid(entity) ? registry.try_get<scene::Decal>(entity) : nullptr;
    if (decal == nullptr) return 0;
    decal->frame = static_cast<int>(std::min<std::int64_t>(frame, 1 << 20));
    return 1;
}

std::int64_t EngineFrustHost::clientParticlesRate(std::int64_t entityId, double rate)
{
    return controlParticles(entityId, static_cast<int>(scene::ParticleAction::rate), 0, {}, rate);
}

std::int64_t EngineFrustHost::clientParticlesSpawn(std::int64_t entityId, double x, double y, double z, std::int64_t count)
{
    return controlParticles(entityId, static_cast<int>(scene::ParticleAction::spawn), static_cast<int>(std::clamp<std::int64_t>(count, 0, 10000)),
                            { static_cast<float>(x), static_cast<float>(y), static_cast<float>(z) }, 0.0);
}

std::int64_t EngineFrustHost::requestSceneTransition(const char* sceneReference)
{
    auto* const host = callbackHost();
    if (host == nullptr || !host->sceneTransitionRequestHandler || sceneReference == nullptr || *sceneReference == '\0') return 0;
    host->sceneTransitionRequestHandler(sceneReference);
    return 1;
}

const char* EngineFrustHost::activeGameId()
{
    auto* const host = callbackHost();
    if (CallbackScope::current == nullptr) return "";
    auto& value = CallbackScope::current->gameId;
    value = (host != nullptr && host->activeGameIdProvider) ? host->activeGameIdProvider() : std::string{};
    return value.c_str();
}

const char* EngineFrustHost::activeSceneId()
{
    auto* const host = callbackHost();
    if (CallbackScope::current == nullptr) return "";
    auto& value = CallbackScope::current->sceneId;
    value = (host != nullptr && host->activeSceneIdProvider) ? host->activeSceneIdProvider() : std::string{};
    return value.c_str();
}

std::string EngineFrustHost::behaviorKey(const std::string& podId) const
{
    return runtimeKey("object-behavior:" + podId);
}

bool EngineFrustHost::isBehaviorPaused(std::int64_t entityId) const
{
    if (entityId < 0) {
        return false;
    }
    const auto entity = static_cast<entt::entity>(entityId);
    std::lock_guard<std::mutex> lock(world.RegistryMutex());
    const auto& registry = world.Registry();
    return registry.valid(entity) && registry.all_of<scene::BehaviorPaused>(entity);
}

std::vector<std::pair<std::int64_t, std::string>> EngineFrustHost::attachedObjectBehaviors() const
{
    std::vector<std::pair<std::int64_t, std::string>> attachments;
    std::lock_guard<std::mutex> lock(world.RegistryMutex());
    const auto objects = world.Registry().view<const scene::BehaviorAttachments>();
    for (const auto entity : objects)
    {
        const auto& behaviorAttachments = objects.get<const scene::BehaviorAttachments>(entity);
        for (const auto& podId : behaviorAttachments.podIds) {
            attachments.emplace_back(static_cast<std::int64_t>(entt::to_integral(entity)), podId.toStdString());
        }
    }
    std::sort(attachments.begin(), attachments.end());
    return attachments;
}

void EngineFrustHost::ensureObjectLifecycle(std::int64_t entityId, const std::string& podId, std::int64_t tick)
{
    if (!runtime.isLoaded(behaviorKey(podId))) {
        return;
    }

    auto& lifecycle = objectLifecycles[entityId];
    if (lifecycle.spawnedPods.insert(podId).second) {
        invokeObjectHook(entityId, podId, "on_spawn", EngineFrustEvent::simulationStarted, tick);
    }
    if (playActive && lifecycle.playingPods.insert(podId).second) {
        invokeObjectHook(entityId, podId, "on_begin_play", EngineFrustEvent::simulationStarted, tick);
    }
}

void EngineFrustHost::invokeObjectHook(std::int64_t entityId, const std::string& podId, const char* hookName,
                                       EngineFrustEvent fallbackEvent, std::int64_t tick)
{
    const auto key = behaviorKey(podId);
    if (!runtime.isLoaded(key)) {
        return;
    }

    CallbackScope scope(*this, entityId);
    scope.module = key;
    scope.hook = hookName;
    const auto started = diagnostics::Profiler::Clock::now();
    const auto hook = reinterpret_cast<ObjectLifecycleHook>(runtime.getFunction(key, hookName));
    const auto fault = hook != nullptr
        ? creation::frust::RunGuarded(key, [&] { (void)hook(tick); })
        : creation::frust::RunGuarded(key, [&] { (void)runtime.callEvent(key, static_cast<std::int64_t>(fallbackEvent), tick); });
    if (profiler_ != nullptr)
        profiler_->Add(profileSection(key), std::chrono::duration<double, std::milli>(diagnostics::Profiler::Clock::now() - started).count());
    if (fault) disableFaultedModule(key, *fault);
}

// ---- engine_item_*: generic items and inventories (docs/ITEMS_AND_INVENTORY.md) -----------------------------------

namespace
{
thread_local std::string lastItemError;
juce::String Utf8(const char* text) { return text == nullptr ? juce::String() : juce::String::fromUTF8(text); }
} // namespace

void EngineFrustHost::registerItemFunctions()
{
    runtime.registerHostFunction("engine_item_define", Traced<&EngineFrustHost::itemDefine>::Register("engine_item_define"));
    runtime.registerHostFunction("engine_item_socket_define", Traced<&EngineFrustHost::itemSocketDefine>::Register("engine_item_socket_define"));
    runtime.registerHostFunction("engine_item_hand_slot", reinterpret_cast<void*>(&EngineFrustHost::itemHandSlot));
    runtime.registerHostFunction("engine_item_container_attach", Traced<&EngineFrustHost::itemContainerAttach>::Register("engine_item_container_attach"));
    runtime.registerHostFunction("engine_item_container_detach", Traced<&EngineFrustHost::itemContainerDetach>::Register("engine_item_container_detach"));
    runtime.registerHostFunction("engine_item_entity_container", reinterpret_cast<void*>(&EngineFrustHost::itemEntityContainer));
    runtime.registerHostFunction("engine_item_inside", reinterpret_cast<void*>(&EngineFrustHost::itemInside));
    runtime.registerHostFunction("engine_item_create", Traced<&EngineFrustHost::itemCreate>::Register("engine_item_create"));
    runtime.registerHostFunction("engine_item_move", Traced<&EngineFrustHost::itemMove>::Register("engine_item_move"));
    runtime.registerHostFunction("engine_item_can_move", reinterpret_cast<void*>(&EngineFrustHost::itemCanMove));
    runtime.registerHostFunction("engine_item_destroy", Traced<&EngineFrustHost::itemDestroy>::Register("engine_item_destroy"));
    runtime.registerHostFunction("engine_item_drop", Traced<&EngineFrustHost::itemDrop>::Register("engine_item_drop"));
    runtime.registerHostFunction("engine_item_pick_up", Traced<&EngineFrustHost::itemPickUp>::Register("engine_item_pick_up"));
    runtime.registerHostFunction("engine_item_quantity", reinterpret_cast<void*>(&EngineFrustHost::itemQuantity));
    runtime.registerHostFunction("engine_item_set_quantity", Traced<&EngineFrustHost::itemSetQuantity>::Register("engine_item_set_quantity"));
    runtime.registerHostFunction("engine_item_definition", reinterpret_cast<void*>(&EngineFrustHost::itemDefinition));
    runtime.registerHostFunction("engine_item_container", reinterpret_cast<void*>(&EngineFrustHost::itemContainer));
    runtime.registerHostFunction("engine_item_slot", reinterpret_cast<void*>(&EngineFrustHost::itemSlot));
    runtime.registerHostFunction("engine_item_state", reinterpret_cast<void*>(&EngineFrustHost::itemState));
    runtime.registerHostFunction("engine_item_condition", reinterpret_cast<void*>(&EngineFrustHost::itemCondition));
    runtime.registerHostFunction("engine_item_set_condition", Traced<&EngineFrustHost::itemSetCondition>::Register("engine_item_set_condition"));
    runtime.registerHostFunction("engine_item_property_number", reinterpret_cast<void*>(&EngineFrustHost::itemPropertyNumber));
    runtime.registerHostFunction("engine_item_property_json", reinterpret_cast<void*>(&EngineFrustHost::itemPropertyJson));
    runtime.registerHostFunction("engine_item_set_property_json", Traced<&EngineFrustHost::itemSetPropertyJson>::Register("engine_item_set_property_json"));
    runtime.registerHostFunction("engine_item_definition_json", reinterpret_cast<void*>(&EngineFrustHost::itemDefinitionJson));
    runtime.registerHostFunction("engine_item_contents_count", reinterpret_cast<void*>(&EngineFrustHost::itemContentsCount));
    runtime.registerHostFunction("engine_item_contents_at", reinterpret_cast<void*>(&EngineFrustHost::itemContentsAt));
    runtime.registerHostFunction("engine_item_in_slot", reinterpret_cast<void*>(&EngineFrustHost::itemInSlot));
    runtime.registerHostFunction("engine_item_count", reinterpret_cast<void*>(&EngineFrustHost::itemCount));
    runtime.registerHostFunction("engine_item_mass", reinterpret_cast<void*>(&EngineFrustHost::itemMass));
    runtime.registerHostFunction("engine_item_contents_mass", reinterpret_cast<void*>(&EngineFrustHost::itemContentsMass));
    runtime.registerHostFunction("engine_item_access", Traced<&EngineFrustHost::itemAccess>::Register("engine_item_access"));
    runtime.registerHostFunction("engine_item_last_error", reinterpret_cast<void*>(&EngineFrustHost::itemLastError));
}

namespace
{
items::ItemWorld* Items(EngineFrustHost* host)
{
    return host == nullptr ? nullptr : host->ItemWorldBinding();
}
} // namespace

#define CE_ITEMS(fail) \
    auto* const world = Items(callbackHost()); \
    if (world == nullptr) { lastItemError = "no item world here"; return fail; }

const char* EngineFrustHost::ReturnCallbackText(std::string text)
{
    return CallbackScope::current ? CallbackScope::current->keyedIds.emplace_back(std::move(text)).c_str() : "";
}

const char* EngineFrustHost::itemLastError()
{
    return CallbackScope::current ? CallbackScope::current->keyedIds.emplace_back(lastItemError).c_str() : "";
}

// ---- engine_ledger_* / engine_currency_*: the integer token ledger (docs/TOKEN_LEDGER.md) -------------------------------

namespace
{
thread_local std::string lastLedgerError;
thread_local bool lastLedgerReplayed = false;
std::int64_t LedgerCode(economy::Result result)
{
    lastLedgerError = economy::ResultName(result);
    return static_cast<std::int64_t>(result); // 0 is ok
}
std::int64_t LedgerCode(const economy::Outcome& outcome)
{
    lastLedgerReplayed = outcome.replayed;
    return LedgerCode(outcome.result);
}
economy::TokenLedger* Ledger(EngineFrustHost* host)
{
    return host == nullptr ? nullptr : host->LedgerBinding().ledger;
}
const economy::Currency* FindCurrency(EngineFrustHost* host, const char* name)
{
    if (host == nullptr || host->LedgerBinding().currencies == nullptr || name == nullptr) return nullptr;
    return host->LedgerBinding().currencies->Find(name);
}
} // namespace

static const char* ReturnText(const juce::String& text);

#define CE_LEDGER(fail) \
    auto* const ledger = Ledger(callbackHost()); \
    if (ledger == nullptr) { lastLedgerError = "no ledger here"; return fail; }

void EngineFrustHost::registerLedgerFunctions()
{
    runtime.registerHostFunction("engine_ledger_open", Traced<&EngineFrustHost::ledgerOpen>::Register("engine_ledger_open"));
    runtime.registerHostFunction("engine_ledger_close", Traced<&EngineFrustHost::ledgerClose>::Register("engine_ledger_close"));
    runtime.registerHostFunction("engine_ledger_freeze", Traced<&EngineFrustHost::ledgerFreeze>::Register("engine_ledger_freeze"));
    runtime.registerHostFunction("engine_ledger_exists", reinterpret_cast<void*>(&EngineFrustHost::ledgerExists));
    runtime.registerHostFunction("engine_ledger_balance", reinterpret_cast<void*>(&EngineFrustHost::ledgerBalance));
    runtime.registerHostFunction("engine_ledger_owner", reinterpret_cast<void*>(&EngineFrustHost::ledgerOwner));
    runtime.registerHostFunction("engine_ledger_accounts_of", reinterpret_cast<void*>(&EngineFrustHost::ledgerAccountsOf));
    runtime.registerHostFunction("engine_ledger_transfer", Traced<&EngineFrustHost::ledgerTransfer>::Register("engine_ledger_transfer"));
    runtime.registerHostFunction("engine_ledger_transfer_json", Traced<&EngineFrustHost::ledgerTransferJson>::Register("engine_ledger_transfer_json"));
    runtime.registerHostFunction("engine_ledger_mint", Traced<&EngineFrustHost::ledgerMint>::Register("engine_ledger_mint"));
    runtime.registerHostFunction("engine_ledger_burn", Traced<&EngineFrustHost::ledgerBurn>::Register("engine_ledger_burn"));
    runtime.registerHostFunction("engine_ledger_replayed", reinterpret_cast<void*>(&EngineFrustHost::ledgerReplayed));
    runtime.registerHostFunction("engine_ledger_minted", reinterpret_cast<void*>(&EngineFrustHost::ledgerMinted));
    runtime.registerHostFunction("engine_ledger_burned", reinterpret_cast<void*>(&EngineFrustHost::ledgerBurned));
    runtime.registerHostFunction("engine_ledger_supply", reinterpret_cast<void*>(&EngineFrustHost::ledgerSupply));
    runtime.registerHostFunction("engine_ledger_audit", reinterpret_cast<void*>(&EngineFrustHost::ledgerAudit));
    runtime.registerHostFunction("engine_ledger_consistent", reinterpret_cast<void*>(&EngineFrustHost::ledgerConsistent));
    runtime.registerHostFunction("engine_ledger_journal", reinterpret_cast<void*>(&EngineFrustHost::ledgerJournal));
    runtime.registerHostFunction("engine_ledger_access", Traced<&EngineFrustHost::ledgerAccess>::Register("engine_ledger_access"));
    runtime.registerHostFunction("engine_ledger_last_error", reinterpret_cast<void*>(&EngineFrustHost::ledgerLastError));
    runtime.registerHostFunction("engine_currency_define", Traced<&EngineFrustHost::currencyDefine>::Register("engine_currency_define"));
    runtime.registerHostFunction("engine_currency_format", reinterpret_cast<void*>(&EngineFrustHost::currencyFormat));
    runtime.registerHostFunction("engine_currency_format_decimal", reinterpret_cast<void*>(&EngineFrustHost::currencyFormatDecimal));
    runtime.registerHostFunction("engine_currency_parse", reinterpret_cast<void*>(&EngineFrustHost::currencyParse));
    runtime.registerHostFunction("engine_currency_parse_decimal", reinterpret_cast<void*>(&EngineFrustHost::currencyParseDecimal));
    runtime.registerHostFunction("engine_currency_break", reinterpret_cast<void*>(&EngineFrustHost::currencyBreak));
}

std::int64_t EngineFrustHost::ledgerOpen(const char* account, const char* owner)
{
    CE_LEDGER(-1)
    return LedgerCode(ledger->Open(account ? account : "", owner ? owner : ""));
}
std::int64_t EngineFrustHost::ledgerClose(const char* account)
{
    CE_LEDGER(-1)
    return LedgerCode(ledger->Close(account ? account : ""));
}
std::int64_t EngineFrustHost::ledgerFreeze(const char* account, bool frozen)
{
    CE_LEDGER(-1)
    return LedgerCode(ledger->SetFrozen(account ? account : "", frozen));
}
bool EngineFrustHost::ledgerExists(const char* account)
{
    CE_LEDGER(false)
    return ledger->Exists(account ? account : "");
}
std::int64_t EngineFrustHost::ledgerBalance(const char* account)
{
    CE_LEDGER(-1)
    return ledger->BalanceOr(account ? account : "", -1);
}
const char* EngineFrustHost::ledgerOwner(const char* account)
{
    CE_LEDGER("")
    return ReturnText(juce::String(ledger->Owner(account ? account : "")));
}
const char* EngineFrustHost::ledgerAccountsOf(const char* owner)
{
    CE_LEDGER("[]")
    juce::Array<juce::var> list;
    for (const auto& id : ledger->AccountsOf(owner ? owner : "")) list.add(juce::String(id));
    return ReturnText(juce::JSON::toString(juce::var(list), true));
}
std::int64_t EngineFrustHost::ledgerTransfer(const char* from, const char* to, std::int64_t amount, const char* transaction, const char* reason)
{
    CE_LEDGER(-1)
    return LedgerCode(ledger->Transfer(from ? from : "", to ? to : "", amount, transaction ? transaction : "", reason ? reason : ""));
}
std::int64_t EngineFrustHost::ledgerTransferJson(const char* legsJson, const char* transaction, const char* reason)
{
    CE_LEDGER(-1)
    const auto parsed = juce::JSON::parse(Utf8(legsJson));
    const auto* array = parsed.getArray();
    if (array == nullptr) return LedgerCode(economy::Result::limit);
    std::vector<economy::Leg> legs;
    for (const auto& entry : *array) {
        const auto amount = entry.getProperty("amount", {});
        if (!amount.isInt() && !amount.isInt64()) return LedgerCode(economy::Result::invalidAmount);
        legs.push_back({entry.getProperty("from", {}).toString().toStdString(), entry.getProperty("to", {}).toString().toStdString(),
                        static_cast<economy::Tokens>(static_cast<juce::int64>(amount))});
    }
    return LedgerCode(ledger->TransferMany(legs, transaction ? transaction : "", reason ? reason : ""));
}
std::int64_t EngineFrustHost::ledgerMint(const char* to, std::int64_t amount, const char* transaction, const char* reason)
{
    CE_LEDGER(-1)
    return LedgerCode(ledger->Mint(to ? to : "", amount, transaction ? transaction : "", reason ? reason : ""));
}
std::int64_t EngineFrustHost::ledgerBurn(const char* from, std::int64_t amount, const char* transaction, const char* reason)
{
    CE_LEDGER(-1)
    return LedgerCode(ledger->Burn(from ? from : "", amount, transaction ? transaction : "", reason ? reason : ""));
}
bool EngineFrustHost::ledgerReplayed() { return lastLedgerReplayed; }
std::int64_t EngineFrustHost::ledgerMinted() { CE_LEDGER(-1) return ledger->Minted(); }
std::int64_t EngineFrustHost::ledgerBurned() { CE_LEDGER(-1) return ledger->Burned(); }
std::int64_t EngineFrustHost::ledgerSupply() { CE_LEDGER(-1) return ledger->Supply(); }
bool EngineFrustHost::ledgerAudit() { CE_LEDGER(false) return ledger->Audit(); }
bool EngineFrustHost::ledgerConsistent() { CE_LEDGER(false) return ledger->Consistent(); }
const char* EngineFrustHost::ledgerJournal(std::int64_t count)
{
    CE_LEDGER("[]")
    return ReturnText(juce::JSON::toString(economy::TokenLedger::JournalJson(ledger->Recent(static_cast<std::size_t>(std::clamp<std::int64_t>(count, 0, 1024)))), true));
}
bool EngineFrustHost::ledgerAccess(const char* player, const char* account, bool open)
{
    auto* host = callbackHost();
    if (host == nullptr || !host->LedgerBinding().access) { lastLedgerError = "no ledger here"; return false; }
    return host->LedgerBinding().access(player ? player : "", account ? account : "", open);
}
const char* EngineFrustHost::ledgerLastError()
{
    return CallbackScope::current ? CallbackScope::current->keyedIds.emplace_back(lastLedgerError).c_str() : "";
}
bool EngineFrustHost::currencyDefine(const char* json)
{
    auto* host = callbackHost();
    if (host == nullptr || host->LedgerBinding().currencies == nullptr) { lastLedgerError = "no ledger here"; return false; }
    juce::String error;
    const bool ok = host->LedgerBinding().currencies->Define(juce::JSON::parse(Utf8(json)), error);
    lastLedgerError = ok ? "ok" : error.toStdString();
    return ok;
}
const char* EngineFrustHost::currencyFormat(const char* currency, std::int64_t tokens)
{
    const auto* found = FindCurrency(callbackHost(), currency);
    juce::String text;
    return found != nullptr && found->Format(tokens, text) ? ReturnText(text) : "";
}
const char* EngineFrustHost::currencyFormatDecimal(const char* currency, std::int64_t tokens)
{
    const auto* found = FindCurrency(callbackHost(), currency);
    juce::String text;
    return found != nullptr && found->FormatDecimal(tokens, text) ? ReturnText(text) : "";
}
std::int64_t EngineFrustHost::currencyParse(const char* currency, const char* text)
{
    const auto* found = FindCurrency(callbackHost(), currency);
    economy::Tokens value = 0;
    return found != nullptr && found->ParseText(Utf8(text), value) ? value : -1;
}
std::int64_t EngineFrustHost::currencyParseDecimal(const char* currency, const char* text)
{
    const auto* found = FindCurrency(callbackHost(), currency);
    economy::Tokens value = 0;
    return found != nullptr && found->ParseDecimal(Utf8(text), value) ? value : -1;
}
const char* EngineFrustHost::currencyBreak(const char* currency, std::int64_t tokens)
{
    const auto* found = FindCurrency(callbackHost(), currency);
    std::vector<std::pair<std::string, economy::Tokens>> parts;
    if (found == nullptr || !found->Break(tokens, parts)) return "";
    auto* object = new juce::DynamicObject();
    for (const auto& [name, count] : parts) object->setProperty(juce::Identifier(juce::String(name)), static_cast<juce::int64>(count));
    return ReturnText(juce::JSON::toString(juce::var(object), true));
}

static const char* ReturnText(const juce::String& text)
{
    return EngineFrustHost::ReturnCallbackText(text.toStdString());
}

bool EngineFrustHost::itemDefine(const char* json)
{
    CE_ITEMS(false)
    juce::String error;
    const auto parsed = juce::JSON::parse(Utf8(json));
    const bool ok = parsed.isArray() || parsed.hasProperty("items") ? world->DefineCatalog(parsed, error) : world->Define(parsed, error);
    lastItemError = error.toStdString();
    return ok;
}

bool EngineFrustHost::itemSocketDefine(const char* json)
{
    CE_ITEMS(false)
    juce::String error;
    const bool ok = world->DefineSocket(juce::JSON::parse(Utf8(json)), error);
    lastItemError = error.toStdString();
    return ok;
}

const char* EngineFrustHost::itemHandSlot(const char* container, std::int64_t hand)
{
    CE_ITEMS("")
    return ReturnText(items::HandSlot(*world, Utf8(container), static_cast<int>(hand)));
}

bool EngineFrustHost::itemContainerAttach(const char* entity, const char* specJson)
{
    CE_ITEMS(false)
    juce::String error;
    const auto spec = items::ItemWorld::ParseSpec(juce::JSON::parse(Utf8(specJson)), error);
    const bool ok = spec && world->AttachContainer(Utf8(entity), *spec, error);
    lastItemError = error.toStdString();
    return ok;
}

bool EngineFrustHost::itemContainerDetach(const char* entity)
{
    CE_ITEMS(false)
    juce::String error;
    const bool ok = world->DetachContainer(Utf8(entity), error);
    lastItemError = error.toStdString();
    return ok;
}

const char* EngineFrustHost::itemEntityContainer(const char* entity) { return ReturnText(items::ItemWorld::EntityContainer(Utf8(entity))); }
const char* EngineFrustHost::itemInside(std::int64_t item) { return ReturnText(items::ItemWorld::ItemContainer(item)); }

std::int64_t EngineFrustHost::itemCreate(const char* definition, std::int64_t quantity, const char* container, const char* slot)
{
    CE_ITEMS(0)
    juce::String error;
    const auto id = world->Create(Utf8(definition), static_cast<int>(std::clamp<std::int64_t>(quantity, 0, 1 << 30)), {Utf8(container), Utf8(slot)}, error);
    lastItemError = error.toStdString();
    return id;
}

std::int64_t EngineFrustHost::itemMove(std::int64_t item, std::int64_t quantity, const char* container, const char* slot)
{
    CE_ITEMS(0)
    juce::String error;
    const auto id = world->Move(item, static_cast<int>(std::clamp<std::int64_t>(quantity, 0, 1 << 30)), {Utf8(container), Utf8(slot)}, error);
    lastItemError = error.toStdString();
    return id;
}

bool EngineFrustHost::itemCanMove(std::int64_t item, std::int64_t quantity, const char* container, const char* slot)
{
    CE_ITEMS(false)
    juce::String error;
    const bool ok = world->CanPlace(item, static_cast<int>(std::clamp<std::int64_t>(quantity, 0, 1 << 30)), {Utf8(container), Utf8(slot)}, error);
    lastItemError = error.toStdString();
    return ok;
}

bool EngineFrustHost::itemDestroy(std::int64_t item)
{
    CE_ITEMS(false)
    return world->Destroy(item);
}

const char* EngineFrustHost::itemDrop(std::int64_t item, double x, double y, double z)
{
    CE_ITEMS("")
    const auto* instance = world->Find(item);
    const auto* definition = instance ? world->FindDefinition(instance->definition) : nullptr;
    if (definition == nullptr || definition->object.isEmpty()) { lastItemError = "the item has no object to place"; return ""; }
    juce::String error;
    if (!world->CanPlace(item, 0, {items::ItemWorld::WorldPlace("probe"), {}}, error)) { lastItemError = error.toStdString(); return ""; }
    const std::string entity = spawnObject(definition->object.toRawUTF8(), x, y, z);
    if (entity.empty()) { lastItemError = "the item's object could not be spawned"; return ""; }
    if (world->Move(item, 0, {items::ItemWorld::WorldPlace(juce::String::fromUTF8(entity.c_str())), {}}, error) == 0) {
        destroyRuntimeEntity(entity.c_str());
        lastItemError = error.toStdString();
        return "";
    }
    lastItemError.clear();
    return ReturnText(juce::String::fromUTF8(entity.c_str()));
}

std::int64_t EngineFrustHost::itemPickUp(std::int64_t item, const char* container, const char* slot)
{
    CE_ITEMS(0)
    const auto* instance = world->Find(item);
    if (instance == nullptr || !instance->at.container.startsWith("world:")) { lastItemError = "the item is not in the world"; return 0; }
    const auto entity = instance->at.container.substring(6).toStdString();
    juce::String error;
    const auto id = world->Move(item, 0, {Utf8(container), Utf8(slot)}, error);
    lastItemError = error.toStdString();
    if (id != 0) destroyRuntimeEntity(entity.c_str());
    return id;
}

std::int64_t EngineFrustHost::itemQuantity(std::int64_t item)
{
    CE_ITEMS(-1)
    const auto* instance = world->Find(item);
    return instance ? instance->quantity : -1;
}

bool EngineFrustHost::itemSetQuantity(std::int64_t item, std::int64_t quantity)
{
    CE_ITEMS(false)
    return quantity >= 0 && quantity <= (1 << 30) && world->SetQuantity(item, static_cast<int>(quantity));
}

const char* EngineFrustHost::itemDefinition(std::int64_t item)
{
    CE_ITEMS("")
    const auto* instance = world->Find(item);
    return instance ? ReturnText(instance->definition) : "";
}

const char* EngineFrustHost::itemContainer(std::int64_t item)
{
    CE_ITEMS("")
    const auto* instance = world->Find(item);
    return instance ? ReturnText(instance->at.container) : "";
}

const char* EngineFrustHost::itemSlot(std::int64_t item)
{
    CE_ITEMS("")
    const auto* instance = world->Find(item);
    return instance ? ReturnText(instance->at.slot) : "";
}

std::int64_t EngineFrustHost::itemState(std::int64_t item)
{
    CE_ITEMS(0)
    return static_cast<std::int64_t>(world->StateOf(item));
}

double EngineFrustHost::itemCondition(std::int64_t item)
{
    CE_ITEMS(0.0)
    const auto* instance = world->Find(item);
    return instance ? instance->condition : 0.0;
}

bool EngineFrustHost::itemSetCondition(std::int64_t item, double condition)
{
    CE_ITEMS(false)
    return world->SetCondition(item, condition);
}

double EngineFrustHost::itemPropertyNumber(std::int64_t item, const char* name)
{
    CE_ITEMS(0.0)
    const auto value = world->Property(item, Utf8(name));
    return value.isDouble() || value.isInt() || value.isInt64() || value.isBool() ? static_cast<double>(value) : 0.0;
}

const char* EngineFrustHost::itemPropertyJson(std::int64_t item, const char* name)
{
    CE_ITEMS("")
    const auto value = world->Property(item, Utf8(name));
    return value.isVoid() ? "" : ReturnText(juce::JSON::toString(value, true));
}

bool EngineFrustHost::itemSetPropertyJson(std::int64_t item, const char* name, const char* json)
{
    CE_ITEMS(false)
    const auto text = Utf8(json);
    return world->SetProperty(item, Utf8(name), text.isEmpty() ? juce::var() : juce::JSON::parse(text));
}

const char* EngineFrustHost::itemDefinitionJson(const char* definition)
{
    CE_ITEMS("")
    const auto* found = world->FindDefinition(Utf8(definition));
    return found ? ReturnText(juce::JSON::toString(items::ItemWorld::DefinitionJson(*found), true)) : "";
}

std::int64_t EngineFrustHost::itemContentsCount(const char* container)
{
    CE_ITEMS(-1)
    return static_cast<std::int64_t>(world->Contents(Utf8(container)).size());
}

std::int64_t EngineFrustHost::itemContentsAt(const char* container, std::int64_t index)
{
    CE_ITEMS(0)
    const auto contents = world->Contents(Utf8(container));
    return index >= 0 && static_cast<std::size_t>(index) < contents.size() ? contents[static_cast<std::size_t>(index)] : 0;
}

std::int64_t EngineFrustHost::itemInSlot(const char* container, const char* slot)
{
    CE_ITEMS(0)
    const auto found = world->InSlot(Utf8(container), Utf8(slot));
    return found.empty() ? 0 : found.front();
}

std::int64_t EngineFrustHost::itemCount(const char* container, const char* definition, bool nested)
{
    CE_ITEMS(0)
    return world->Count(Utf8(container), Utf8(definition), nested);
}

double EngineFrustHost::itemMass(std::int64_t item)
{
    CE_ITEMS(0.0)
    return world->Mass(item);
}

double EngineFrustHost::itemContentsMass(const char* container)
{
    CE_ITEMS(0.0)
    return world->ContentsMass(Utf8(container));
}

bool EngineFrustHost::itemAccess(const char* player, const char* container, bool open)
{
    auto* const host = callbackHost();
    if (host == nullptr || !host->items_.access || player == nullptr || container == nullptr) return false;
    return host->items_.access(player, container, open);
}

#undef CE_ITEMS

} // namespace ce::frust
