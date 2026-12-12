#include "Scene/SceneAuthoring.h"

#include "Scene/EngineSceneSerializer.h"
#include "Scene/GeneratedGeometry.h"
#include "Physics/PhysicsComponents.h"
#include "Render/Scene/Material.h"

#include <juce_data_structures/juce_data_structures.h>

#include <map>

namespace ce::scene::authoring
{
namespace
{
const juce::Identifier kItems("items"), kType("type");

juce::var Properties(const juce::ValueTree& node, std::initializer_list<const char*> skip = {})
{
    auto object = juce::DynamicObject::Ptr(new juce::DynamicObject());
    for (int i = 0; i < node.getNumProperties(); ++i) {
        const auto name = node.getPropertyName(i);
        if (std::any_of(skip.begin(), skip.end(), [&](const char* s) { return name.toString() == s; })) continue;
        object->setProperty(name, node.getProperty(name));
    }
    return juce::var(object.get());
}

juce::var ComponentJson(const juce::ValueTree& node)
{
    auto value = Properties(node);
    if (node.getNumChildren() > 0) {
        juce::Array<juce::var> items;
        for (const auto child : node) {
            auto item = Properties(child);
            item.getDynamicObject()->setProperty(kType, child.getType().toString());
            items.add(item);
        }
        value.getDynamicObject()->setProperty(kItems, items);
    }
    return value;
}

// Node types a scene save writes as an entity's children. Generated geometry is produced by tools, never typed in.
bool KnownComponent(const juce::String& name)
{
    static const juce::StringArray known{ "Transform", "Material", "Tint", "Light", "ParticleEmitter", "Decal", "ImpactResponse", "AudioEmitter", "AudioZone", "Vegetation", "WaterBody", "EnvironmentVolume", "AnimationRig", "CharacterInstance", "Spawner", "RigidBody", "Collider",
                                          "Attached", "Joints", "Behaviors", "ObjectState" };
    return known.contains(name);
}

bool SetProperties(juce::ValueTree& node, const juce::var& values, std::initializer_list<const char*> reserved, juce::String& error)
{
    const auto* object = values.getDynamicObject();
    if (object == nullptr) { error = "Expected an object of values for " + node.getType().toString() + "."; return false; }
    for (const auto& property : object->getProperties()) {
        const auto name = property.name.toString();
        if (std::any_of(reserved.begin(), reserved.end(), [&](const char* r) { return name == r; })) continue;
        if (property.value.isObject() || property.value.isArray()) {
            error = "\"" + name + "\" in " + node.getType().toString() + " must be a plain value.";
            return false;
        }
        if (property.value.isVoid() || property.value.isUndefined()) node.removeProperty(property.name, nullptr);
        else node.setProperty(property.name, property.value, nullptr);
    }
    return true;
}

std::map<entt::entity, std::vector<entt::entity>> Children(entt::registry& registry)
{
    std::map<entt::entity, std::vector<entt::entity>> children;
    for (const auto [entity, parent] : registry.view<Parent>().each())
        if (parent.value != entt::null) children[parent.value].push_back(entity);
    return children;
}
} // namespace

juce::String Reference(entt::registry& registry, entt::entity entity)
{
    if (const auto* id = registry.try_get<InstanceId>(entity); id != nullptr && id->value.isNotEmpty()) return id->value;
    return "#" + juce::String(static_cast<juce::int64>(static_cast<std::uint32_t>(entity)));
}

entt::entity Find(entt::registry& registry, const juce::String& reference)
{
    if (reference.startsWithChar('#')) {
        const auto digits = reference.substring(1);
        if (digits.isEmpty() || !digits.containsOnly("0123456789")) return entt::null;
        const auto entity = static_cast<entt::entity>(static_cast<std::uint32_t>(digits.getLargeIntValue()));
        return registry.valid(entity) && Authorable(registry, entity) ? entity : entt::null;
    }
    for (const auto [entity, id] : registry.view<InstanceId>().each())
        if (id.value == reference && Authorable(registry, entity)) return entity;
    return entt::null;
}

bool Authorable(entt::registry& registry, entt::entity entity)
{
    return registry.valid(entity) && !registry.all_of<SceneRoot>(entity) && !registry.all_of<TerrainChunk>(entity);
}

juce::var ToJson(entt::registry& registry, entt::entity entity)
{
    const auto node = EngineSceneSerializer::writeEntity(registry, entity);
    auto components = juce::DynamicObject::Ptr(new juce::DynamicObject());
    for (const auto child : node) {
        // Generated geometry is large binary data; report that it is there, not its bytes.
        if (child.hasType("GeneratedSurface") || child.hasType("GeneratedCollider"))
            components->setProperty(child.getType(), juce::var(new juce::DynamicObject()));
        else
            components->setProperty(child.getType(), ComponentJson(child));
    }
    juce::var parent;
    if (const auto* p = registry.try_get<Parent>(entity); p != nullptr && p->value != entt::null && Authorable(registry, p->value))
        parent = Reference(registry, p->value);
    auto result = juce::DynamicObject::Ptr(new juce::DynamicObject());
    result->setProperty("entity", Reference(registry, entity));
    result->setProperty("parent", parent);
    result->setProperty("attributes", Properties(node, { "id", "parentId" }));
    result->setProperty("components", juce::var(components.get()));
    return juce::var(result.get());
}

juce::var Summary(entt::registry& registry, entt::entity entity)
{
    auto row = juce::DynamicObject::Ptr(new juce::DynamicObject());
    row->setProperty("entity", Reference(registry, entity));
    if (const auto* name = registry.try_get<Name>(entity)) row->setProperty("name", name->value);
    juce::var parent;
    if (const auto* p = registry.try_get<Parent>(entity); p != nullptr && p->value != entt::null && Authorable(registry, p->value))
        parent = Reference(registry, p->value);
    row->setProperty("parent", parent);
    static const char* builtIns[] = { "spawner", "playerStart", "cameraMarker", "triggerVolume", "waypoint", "audioEmitter", "pointLight", "spotLight", "particleEmitter", "decal", "impactResponse", "audioZone" };
    constexpr int builtInCount = static_cast<int>(sizeof(builtIns) / sizeof(builtIns[0]));
    if (const auto* builtIn = registry.try_get<SceneBuiltIn>(entity)) row->setProperty("builtIn", builtIns[static_cast<int>(builtIn->kind) % builtInCount]);
    if (registry.all_of<Folder>(entity)) row->setProperty("folder", true);
    if (const auto* mesh = registry.try_get<MeshAssetReference>(entity)) row->setProperty("meshAssetId", mesh->assetId);
    if (const auto* definition = registry.try_get<ObjectDefinitionRef>(entity)) row->setProperty("objectDefinitionId", definition->definitionId);
    if (const auto* transform = registry.try_get<Transform>(entity))
        row->setProperty("position", juce::Array<juce::var>{ transform->position.x, transform->position.y, transform->position.z });
    return juce::var(row.get());
}

namespace { juce::StringArray UnknownFields(const juce::var& patch, const juce::ValueTree& written); }

bool Apply(entt::registry& registry, entt::entity entity, const juce::var& patch, juce::String& error)
{
    if (!Authorable(registry, entity)) { error = "No such scene entity."; return false; }
    if (registry.all_of<GeneratedSurface>(entity) || registry.all_of<GeneratedCollider>(entity)) {
        // Generated geometry round-trips exactly, but re-decoding it on every edit is wasteful; still correct, so allow it.
    }
    auto node = EngineSceneSerializer::writeEntity(registry, entity);
    if (const auto attributes = patch.getProperty("attributes", {}); !attributes.isVoid()) {
        if (const auto* object = attributes.getDynamicObject();
            object != nullptr && (object->hasProperty("id") || object->hasProperty("parentId"))) {
            error = "\"id\" and \"parentId\" are not attributes to set; use \"parent\".";
            return false;
        }
        if (!SetProperties(node, attributes, {}, error)) return false;
    }
    if (const auto components = patch.getProperty("components", {}); !components.isVoid()) {
        const auto* object = components.getDynamicObject();
        if (object == nullptr) { error = "\"components\" must be an object of component names."; return false; }
        for (const auto& component : object->getProperties()) {
            const auto name = component.name.toString();
            if (!KnownComponent(name)) { error = "Unknown component \"" + name + "\". scene.components lists them."; return false; }
            auto child = node.getChildWithName(component.name);
            if (component.value.isVoid() || component.value.isUndefined()) {
                if (child.isValid()) node.removeChild(child, nullptr);
                continue;
            }
            if (!child.isValid()) { child = juce::ValueTree(component.name); node.addChild(child, -1, nullptr); }
            if (!SetProperties(child, component.value, { "items" }, error)) return false;
            if (const auto items = component.value.getProperty(kItems, {}); !items.isVoid()) {
                if (!items.isArray()) { error = "\"items\" of " + name + " must be an array."; return false; }
                child.removeAllChildren(nullptr);
                for (const auto& item : *items.getArray()) {
                    const auto type = item.getProperty(kType, {}).toString();
                    if (type.isEmpty() || !juce::Identifier::isValidIdentifier(type)) {
                        error = "Every item of " + name + " needs its node \"type\".";
                        return false;
                    }
                    juce::ValueTree itemNode(type);
                    if (!SetProperties(itemNode, item, { "type" }, error)) return false;
                    child.addChild(itemNode, -1, nullptr);
                }
            }
        }
    }
    if (auto* object = patch.getDynamicObject(); object != nullptr && object->hasProperty("parent")) {
        const auto parent = patch.getProperty("parent", {});
        if (parent.isVoid() || parent.toString().isEmpty()) node.removeProperty("parentId", nullptr);
        else {
            const auto found = Find(registry, parent.toString());
            if (found == entt::null) { error = "No parent entity \"" + parent.toString() + "\"."; return false; }
            node.setProperty("parentId", static_cast<juce::int64>(static_cast<std::uint32_t>(found)), nullptr);
        }
    }
    const auto before = EngineSceneSerializer::writeEntity(registry, entity);
    if (!EngineSceneSerializer::applyEntity(registry, entity, node, error)) return false;
    if (const auto unknown = UnknownFields(patch, EngineSceneSerializer::writeEntity(registry, entity)); !unknown.isEmpty()) {
        juce::String restoreError;
        EngineSceneSerializer::applyEntity(registry, entity, before, restoreError);
        error = "Unknown field" + juce::String(unknown.size() == 1 ? " " : "s ") + unknown.joinIntoString(", ")
                + "; nothing was changed. scene.components lists the fields.";
        return false;
    }
    return true;
}

std::vector<entt::entity> Subtree(entt::registry& registry, entt::entity root)
{
    std::vector<entt::entity> order;
    if (!registry.valid(root)) return order;
    const auto children = Children(registry);
    order.push_back(root);
    for (std::size_t i = 0; i < order.size(); ++i)
        if (const auto found = children.find(order[i]); found != children.end())
            for (const auto child : found->second)
                if (std::find(order.begin(), order.end(), child) == order.end()) order.push_back(child);
    return order;
}

std::vector<entt::entity> Destroy(entt::registry& registry, entt::entity root)
{
    auto doomed = Subtree(registry, root);
    for (auto it = doomed.rbegin(); it != doomed.rend(); ++it)
        if (registry.valid(*it)) registry.destroy(*it);
    return doomed;
}

entt::entity Duplicate(engine::World& world, entt::entity root, juce::String& error)
{
    std::lock_guard<std::mutex> lock(world.RegistryMutex());
    auto& registry = world.Registry();
    if (!Authorable(registry, root)) { error = "No such scene entity."; return entt::null; }
    const auto originals = Subtree(registry, root);
    std::map<entt::entity, entt::entity> copies;
    std::map<juce::String, juce::String> instanceIds;
    std::vector<juce::ValueTree> nodes;
    for (const auto original : originals) {
        nodes.push_back(EngineSceneSerializer::writeEntity(registry, original));
        if (const auto* id = registry.try_get<InstanceId>(original); id != nullptr && id->value.isNotEmpty())
            instanceIds[id->value] = juce::Uuid().toString();
    }
    for (const auto original : originals) copies[original] = registry.create();
    const auto remap = [&](juce::ValueTree node, const char* property) {
        if (const auto found = instanceIds.find(node.getProperty(property).toString()); found != instanceIds.end())
            node.setProperty(property, found->second, nullptr);
    };
    for (std::size_t i = 0; i < originals.size(); ++i) {
        auto& node = nodes[i];
        remap(node, "instanceId");
        if (auto spawner = node.getChildWithName("Spawner"); spawner.isValid()) spawner.setProperty("spawnId", juce::Uuid().toString(), nullptr);
        if (auto character = node.getChildWithName("CharacterInstance"); character.isValid())
            character.setProperty("instanceId", juce::Uuid().toString(), nullptr);
        if (auto attached = node.getChildWithName("Attached"); attached.isValid()) remap(attached, "parent");
        if (auto joints = node.getChildWithName("Joints"); joints.isValid())
            for (auto joint : joints) remap(joint, "other");
        if (const auto parentId = static_cast<juce::int64>(node.getProperty("parentId", -1)); parentId >= 0) {
            const auto parent = static_cast<entt::entity>(static_cast<std::uint32_t>(parentId));
            if (const auto copied = copies.find(parent); copied != copies.end() && i > 0)
                node.setProperty("parentId", static_cast<juce::int64>(static_cast<std::uint32_t>(copied->second)), nullptr);
        }
        const auto copy = copies[originals[i]];
        if (!EngineSceneSerializer::applyEntity(registry, copy, node, error)) {
            for (const auto& [o, c] : copies) if (registry.valid(c)) registry.destroy(c);
            return entt::null;
        }
        // Resolved runtime state the save does not hold: the drawn mesh and the per-instance skeleton.
        if (const auto* renderer = registry.try_get<MeshRenderer>(originals[i]); renderer != nullptr && !registry.all_of<MeshRenderer>(copy)) {
            const auto value = *renderer;
            registry.emplace<MeshRenderer>(copy, value);
        }
        if (const auto* skeleton = registry.try_get<Skeleton>(originals[i])) { const auto value = *skeleton; registry.emplace_or_replace<Skeleton>(copy, value); }
        if (const auto* animator = registry.try_get<Animator>(originals[i])) { const auto value = *animator; registry.emplace_or_replace<Animator>(copy, value); }
    }
    return copies[root];
}

entt::entity CreateEmpty(engine::World& world, const juce::String& name, bool folder, engine::Vec3 position, entt::entity parent)
{
    std::lock_guard<std::mutex> lock(world.RegistryMutex());
    auto& registry = world.Registry();
    const auto entity = world.CreateEntity();
    registry.emplace<InstanceId>(entity, InstanceId{ juce::Uuid().toString() });
    registry.emplace<Name>(entity, Name{ name });
    registry.emplace<Parent>(entity, Parent{ parent });
    registry.emplace<SceneFlags>(entity, SceneFlags{});
    if (folder) registry.emplace<Folder>(entity);
    else {
        Transform transform;
        transform.position = position;
        registry.emplace<Transform>(entity, transform);
    }
    return entity;
}

namespace
{
// An entity holding every authorable component with its defaults: the catalog, and the field names scene.entity.set
// accepts.
void EmplaceEveryComponent(entt::registry& registry, entt::entity entity)
{
    registry.emplace<Name>(entity, Name{ "" });
    registry.emplace<InstanceId>(entity, InstanceId{ "" });
    registry.emplace<SceneFlags>(entity);
    registry.emplace<Transform>(entity);
    registry.emplace<MeshRenderer>(entity, MeshRenderer{ nullptr, std::make_shared<Material>() });
    registry.emplace<MeshAssetReference>(entity);
    registry.emplace<engine::Tint>(entity);
    registry.emplace<ObjectDefinitionRef>(entity);
    registry.emplace<CharacterInstanceRef>(entity);
    registry.emplace<PossessionSpawn>(entity);
    registry.emplace<SceneBuiltIn>(entity);
    registry.emplace<Spawner>(entity);
    registry.emplace<LightSource>(entity);
    registry.emplace<ParticleEmitter>(entity);
    registry.emplace<Decal>(entity);
    registry.emplace<ImpactResponse>(entity);
    registry.emplace<AudioEmitter>(entity);
    registry.emplace<AudioZone>(entity);
    registry.emplace<Vegetation>(entity);
    registry.emplace<WaterBody>(entity);
    registry.emplace<EnvironmentVolume>(entity);
    AnimationRig rig;
    rig.layers.emplace_back();
    rig.events.emplace_back();
    rig.iks.emplace_back();
    rig.hitBoxes.emplace_back();
    registry.emplace<AnimationRig>(entity, std::move(rig));
    registry.emplace<PlayerSpawn>(entity);
    registry.emplace<physics::RigidBodyComponent>(entity);
    registry.emplace<physics::ColliderComponent>(entity);
    registry.emplace<physics::AttachedComponent>(entity);
    physics::JointComponent joints;
    joints.joints.push_back(physics::JointSpec{});
    registry.emplace<physics::JointComponent>(entity, std::move(joints));
    registry.emplace<BehaviorAttachments>(entity, BehaviorAttachments{ { "" } });
    registry.emplace<ObjectState>(entity);
    registry.emplace<Folder>(entity);
}

// The full template as a scene node, made once.
const juce::ValueTree& TemplateNode()
{
    static const juce::ValueTree node = [] {
        entt::registry registry;
        const auto entity = registry.create();
        EmplaceEveryComponent(registry, entity);
        return EngineSceneSerializer::writeEntity(registry, entity);
    }();
    return node;
}

// Names the patch sets (non-null) that the entity's node, as written after the change, does not carry and that the
// template does not know either: misspelt or invented fields, which loading would silently drop.
juce::StringArray UnknownFields(const juce::var& patch, const juce::ValueTree& written)
{
    juce::StringArray unknown;
    const auto& known = TemplateNode();
    const auto check = [&](const juce::String& where, const juce::var& values, const juce::ValueTree& now, const juce::ValueTree& model,
                           std::initializer_list<const char*> reserved) {
        const auto* object = values.getDynamicObject();
        if (object == nullptr) return;
        for (const auto& property : object->getProperties()) {
            const auto name = property.name.toString();
            if (std::any_of(reserved.begin(), reserved.end(), [&](const char* r) { return name == r; })) continue;
            if (property.value.isVoid() || property.value.isUndefined()) continue;
            if ((now.isValid() && now.hasProperty(property.name)) || (model.isValid() && model.hasProperty(property.name))) continue;
            unknown.add(where.isEmpty() ? name : where + "." + name);
        }
    };
    check("", patch.getProperty("attributes", {}), written, known, {});
    if (const auto* components = patch.getProperty("components", {}).getDynamicObject()) {
        for (const auto& component : components->getProperties()) {
            const auto name = component.name.toString();
            if (name == "ObjectState" || name == "CharacterInstance") continue;   // these take any named values
            check(name, component.value, written.getChildWithName(component.name), known.getChildWithName(component.name), { "items" });
        }
    }
    return unknown;
}
} // namespace

juce::var Catalog()
{
    entt::registry registry;
    const auto entity = registry.create();
    EmplaceEveryComponent(registry, entity);
    auto json = ToJson(registry, entity);
    auto* object = json.getDynamicObject();
    object->removeProperty("entity");
    object->removeProperty("parent");
    auto enums = juce::DynamicObject::Ptr(new juce::DynamicObject());
    enums->setProperty("attributes.builtInKind", juce::Array<juce::var>{ "spawner", "playerStart", "cameraMarker", "triggerVolume", "waypoint", "audioEmitter", "pointLight", "spotLight", "particleEmitter", "decal", "impactResponse", "audioZone" });
    enums->setProperty("Light.kind", juce::Array<juce::var>{ "Point", "Spot" });
    enums->setProperty("ParticleEmitter.shape", juce::Array<juce::var>{ "Point", "Sphere", "Box", "Cone" });
    enums->setProperty("ParticleEmitter.blend", juce::Array<juce::var>{ "Additive", "Translucent" });
    enums->setProperty("ParticleEmitter.renderMode", juce::Array<juce::var>{ "Billboard", "Stretched", "Horizontal", "Mesh" });
    enums->setProperty("Decal.blend", juce::Array<juce::var>{ "Lit", "Multiply", "Additive" });
    enums->setProperty("RigidBody.motionType", juce::Array<juce::var>{ "Static", "Kinematic", "Dynamic" });
    enums->setProperty("Collider.shape", juce::Array<juce::var>{ "Box", "Sphere", "Capsule" });
    enums->setProperty("Joint.kind", juce::Array<juce::var>{ "Fixed", "Hinge", "Slider", "Distance", "Point" });
    enums->setProperty("Joint.motor", juce::Array<juce::var>{ "Off", "Velocity", "Position" });
    enums->setProperty("Attached.restore", juce::Array<juce::var>{ "Static", "Kinematic", "Dynamic" });
    object->setProperty("enumerations", juce::var(enums.get()));
    object->setProperty("notes", juce::Array<juce::var>{
        "Enumerations are written as the index of the value in its list.",
        "Transform rotations are radians (rotX, rotY, rotZ, Euler); positions are metres, local to the parent.",
        "Material applies to an entity without a mesh asset; an entity with meshAssetId draws its asset's shared material, or the installed material graph named by its materialName attribute.",
        "Behaviors items are { type: \"Behavior\", podId }, Joints items are { type: \"Joint\", ... }; ObjectState and CharacterInstance take any further named values.",
        "AnimationRig items are { type: \"Layer\" | \"Event\" | \"Ik\" | \"HitBox\", ... } (docs/ANIMATION_RIG.md).",
        "Generated geometry (GeneratedSurface, GeneratedCollider) is produced by tools and is read-only here." });
    return json;
}
} // namespace ce::scene::authoring
