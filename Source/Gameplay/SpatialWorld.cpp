#include "SpatialWorld.h"

#include "GameplayStore.h"
#include "Physics/PhysicsWorld.h"
#include "Scene/Components.h"
#include "Scene/EngineSceneSerializer.h"
#include "Scene/GeometryDocument.h"
#include "Scene/ObjectDefinitions.h"

#include <algorithm>
#include <charconv>
#include <limits>

namespace ce::gameplay
{
namespace
{
constexpr persistence::PersistencePolicy checkpointPolicy;
constexpr auto checkpointRecordLimit = std::min(checkpointPolicy.pageEntries, checkpointPolicy.recordsPerTransaction);
constexpr std::size_t reservedCheckpointRows = 2 + 2 * maximumPlayers + keyedRowsPerCheckpoint; // World, scene, players, application and keyed arrays.
static_assert(checkpointRecordLimit > reservedCheckpointRows);
constexpr auto maxRegions = checkpointRecordLimit - reservedCheckpointRows;
constexpr int maxRegionEntities = 1024;
constexpr std::size_t maxOutstandingLoads = 2;
constexpr std::size_t maxRuntimeEntities = 512;
constexpr std::size_t maxResidentEntities = 4096;

juce::ValueTree Scene()
{
    juce::ValueTree state("CreationEngineScene");
    state.appendChild(juce::ValueTree("Entities"), nullptr);
    return state;
}

using Entities = std::map<juce::String, juce::ValueTree>;

juce::ValueTree Compose(const Entities& entities)
{
    auto state = Scene();
    auto root = state.getChildWithName("Entities");
    std::map<juce::String, int> ordinals;
    int ordinal = 0;
    for (const auto& [id, node] : entities) {
        (void)node;
        ordinals[id] = ++ordinal;
    }
    for (const auto& [id, node] : entities) {
        auto copy = node.createCopy();
        copy.setProperty("id", ordinals.at(id), nullptr);
        const auto parent = ordinals.find(copy.getProperty("spatialParent").toString());
        if (parent == ordinals.end()) copy.removeProperty("parentId", nullptr);
        else copy.setProperty("parentId", parent->second, nullptr);
        root.appendChild(copy, nullptr);
    }
    return state;
}

Entities ReadEntities(const juce::ValueTree& document)
{
    Entities entities;
    for (const auto entity : document.getChildWithName("Entities"))
        entities.emplace(entity.getProperty("instanceId").toString(), entity);
    return entities;
}

std::uint64_t Micros(SpatialWorld::Clock::time_point time)
{
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(SpatialWorld::Clock::now() - time).count());
}

std::int64_t Handle(entt::entity entity)
{
    return static_cast<std::int64_t>(entt::to_integral(entity));
}
} // namespace

juce::String RegionName(Region cell)
{
    const auto value = [](std::int64_t axis) { return juce::String(static_cast<juce::int64>(axis)); };
    return value(cell.x) + "," + value(cell.y) + "," + value(cell.z);
}

std::optional<Region> ParseRegion(const juce::String& value)
{
    const auto text = value.toStdString();
    if (text.empty() || text.size() > 54) return {};
    const auto* end = text.data() + text.size();
    const char* start = text.data();
    Region region;
    for (auto* output : {&region.x, &region.y, &region.z}) {
        const auto [next, error] = std::from_chars(start, end, *output);
        if (error != std::errc{} || (output == &region.z ? next != end : next == end || *next != ',')) return {};
        if (output != &region.z) start = next + 1;
    }
    if (!engine::RegionGrid::Contains(region) || RegionName(region) != value) return {};
    return region;
}

SpatialConfigStrings ResolveSpatialConfig(const SpatialConfigStrings& gameConfig,
                                          const SpatialConfigStrings* profileConfig,
                                          const SpatialConfigStrings* envOverride)
{
    const auto firstNonEmpty = [](const juce::String& primary, const juce::String& fallback) {
        return primary.isNotEmpty() ? primary : fallback;
    };

    const bool profileDefinesSpatial = profileConfig != nullptr && profileConfig->regionSize.isNotEmpty();
    SpatialConfigStrings resolved{
        profileDefinesSpatial ? profileConfig->regionSize : gameConfig.regionSize,
        profileDefinesSpatial ? profileConfig->streamRadius : gameConfig.streamRadius,
        profileDefinesSpatial ? profileConfig->neighborhood : gameConfig.neighborhood
    };

    if (profileConfig == nullptr && envOverride != nullptr) {
        if (envOverride->regionSize.equalsIgnoreCase("none") || envOverride->regionSize.equalsIgnoreCase("off"))
            return {};
        resolved.regionSize = firstNonEmpty(envOverride->regionSize, resolved.regionSize);
        resolved.streamRadius = firstNonEmpty(envOverride->streamRadius, resolved.streamRadius);
        resolved.neighborhood = firstNonEmpty(envOverride->neighborhood, resolved.neighborhood);
    }
    return resolved;
}

bool ConfigureSpatialSettings(SpatialSettings& settings, const juce::String& edge,
                              const juce::String& radius, const juce::String& shape)
{
    const auto number = [](const juce::String& source, auto& value) {
        const auto text = source.toStdString();
        const auto end = text.data() + text.size();
        const auto parsed = std::from_chars(text.data(), end, value);
        return parsed.ec == std::errc{} && parsed.ptr == end;
    };
    SpatialSettings candidate;
    if (!number(edge, candidate.edgeMeters) || !engine::RegionGrid(candidate.edgeMeters).Valid()
        || (radius.isNotEmpty() && !number(radius, candidate.radius))
        || candidate.radius < 0 || candidate.radius > engine::RegionGrid::maximumRadius)
        return false;
    if (shape == "face-distance")
        candidate.neighborhood = engine::RegionNeighborhood::faceDistance;
    else if (shape.isNotEmpty() && shape != "cube")
        return false;
    settings = candidate;
    return true;
}

SpatialWorld::SpatialWorld(engine::World& world, physics::PhysicsWorld& physics, engine::ZoneManager& zones, const GameplayStore& store, SpatialSettings settings)
    : world_(world), physics_(physics), zones_(zones), store_(store), grid_(settings.edgeMeters), radius_(settings.radius),
      neighborhood_(settings.neighborhood)
{
}

SpatialWorld::~SpatialWorld() { Reset(); }

void SpatialWorld::Reset()
{
    pending_.clear(); // Futures complete before this scene and its store references are released.
    cells_.clear();
    destruction_.clear();
    managed_.clear();
    scene_.clear();
    error_.clear();
    ++generation_;
}

RegionSet SpatialWorld::Interest(const std::optional<engine::DVec3>& anchor) const
{
    RegionSet results;
    if (const auto region = Locate(anchor.value_or(engine::DVec3{}))) {
        auto neighbors = grid_.Neighbors(*region, radius_, neighborhood_);
        results.insert(neighbors.begin(), neighbors.end());
    }
    return results;
}

bool SpatialWorld::Partition(const juce::ValueTree& document, Grouped& output, juce::String& error) const
{
    std::map<std::int64_t, juce::String> rawIds;
    Entities entities;
    for (const auto& original : document.getChildWithName("Entities")) {
        auto entity = original.createCopy();
        auto id = entity.getProperty("instanceId").toString();
        if (!Identifier(id, 128)) {
            id = juce::Uuid().toString();
            entity.setProperty("instanceId", id, nullptr);
        }
        const auto raw = static_cast<juce::int64>(entity.getProperty("id", -1));
        if (!entities.emplace(id, entity).second || (raw >= 0 && !rawIds.emplace(raw, id).second)) {
            error = "Spatial source contains duplicate entity identities.";
            return false;
        }
    }

    for (auto& [id, entity] : entities) {
        (void)id;
        const auto parent = rawIds.find(static_cast<juce::int64>(entity.getProperty("parentId", -1)));
        if (parent != rawIds.end()) entity.setProperty("spatialParent", parent->second, nullptr);
    }
    std::map<juce::String, juce::String> rootIds;
    std::set<juce::String> pinned;
    for (const auto& [id, entity] : entities) {
        auto root = id;
        std::set<juce::String> path;
        for (;;) {
            if (!path.insert(root).second || path.size() > 64) {
                error = "Spatial entity hierarchy is cyclic or too deep.";
                return false;
            }
            const auto parent = entities.at(root).getProperty("spatialParent").toString();
            if (!entities.contains(parent)) break;
            root = parent;
        }
        rootIds.emplace(id, root);
        if (entity.hasProperty("possessionPlayerSlotId") || entity.getChildWithName("CharacterInstance").isValid())
            pinned.insert(root);
    }

    Entities common;
    std::map<Region, Entities> grouped;
    for (const auto& [id, entry] : entities) {
        const auto& root = rootIds.at(id);
        const auto transform = entities.at(root).getChildWithName("Transform");
        if (!transform.isValid() || pinned.contains(root)) {
            common.emplace(id, entry);
            continue;
        }
        const auto coordinate = [&](const char* axis) { return static_cast<double>(transform.getProperty(axis, 0.0)); };
        const auto region = grid_.Locate(coordinate("posX"), coordinate("posY"), coordinate("posZ"));
        if (!region) { error = "Entity is outside the configured spatial address range."; return false; }
        grouped[*region].emplace(id, entry);
    }
    if (grouped.size() > maxRegions || common.size() > maxResidentEntities) {
        error = "Spatial source exceeds its region or pinned-entity limit.";
        return false;
    }
    for (const auto& [region, contents] : grouped) {
        if (contents.size() > maxRegionEntities) { error = "Spatial region has too many entities."; return false; }
        output.cells.emplace(region, Compose(contents));
    }
    output.pinned = Compose(common);
    return true;
}

bool SpatialWorld::PrepareScene(const juce::String& scene, juce::ValueTree& source, juce::String& error)
{
    if (!grid_.Valid() || radius_ < 0 || radius_ > engine::RegionGrid::maximumRadius) {
        error = "Invalid region edge or streaming radius.";
        return false;
    }
    const auto directory = source.getChildWithName("SpatialDirectory");
    if (directory.isValid()) {
        if (static_cast<int>(directory.getProperty("version", 0)) != 1
            || static_cast<double>(directory.getProperty("edge", 0.0)) != grid_.Edge()
            || directory.getNumChildren() > static_cast<int>(maxRegions)) {
            error = "Spatial checkpoint uses an incompatible addressing policy.";
            return false;
        }
        std::map<Region, Cell> next;
        for (const auto item : directory) {
            const auto address = ParseRegion(item.getProperty("address").toString());
            if (!address || !next.emplace(*address, Cell{{}, true}).second) {
                error = "Spatial checkpoint has an invalid region directory.";
                return false;
            }
        }
        Reset();
        scene_ = scene;
        cells_ = std::move(next);
        return true;
    }

    Grouped grouped;
    if (!Partition(source, grouped, error)) return false;
    Reset();
    scene_ = scene;
    for (auto& [region, document] : grouped.cells) cells_.emplace(region, Cell{std::move(document), false, false, true});
    source = std::move(grouped.pinned);
    return true;
}

std::map<juce::String, Region> SpatialWorld::ResidentMembership() const
{
    std::lock_guard lock(world_.RegistryMutex());
    const auto& registry = world_.Registry();
    const auto view = registry.view<const scene::InstanceId>();
    std::map<juce::String, Region> result;
    for (auto entity : view) {
        const auto id = view.get<const scene::InstanceId>(entity).value;
        for (int depth = 0; depth < 64; ++depth) {
            const auto* parent = registry.try_get<scene::Parent>(entity);
            if (!parent || !registry.valid(parent->value) || registry.all_of<scene::SceneRoot>(parent->value)) break;
            entity = parent->value;
        }
        if (registry.all_of<engine::Transform>(entity)) {
            if (const auto region = Locate(engine::ZoneManager::PositionOf(zones_, registry, entity))) result.emplace(id, *region);
        }
    }
    return result;
}

std::optional<Region> SpatialWorld::EntityRegion(const juce::String& id) const
{
    const auto members = ResidentMembership();
    const auto found = members.find(id);
    return found == members.end() ? std::optional<Region>{} : found->second;
}

bool SpatialWorld::Capture(juce::ValueTree& document, juce::String& error)
{
    Grouped grouped;
    if (!Partition(document, grouped, error)) return false;
    std::map<Region, juce::ValueTree> changes;
    for (const auto& [region, cell] : cells_)
        if (cell.resident && !grouped.cells.contains(region)) changes.emplace(region, Scene());
    for (auto& [region, live] : grouped.cells) {
        const auto found = cells_.find(region);
        if (found != cells_.end() && !found->second.resident) {
            auto cold = found->second.cached;
            if (!cold.isValid() && found->second.durable && !store_.ReadRegion(scene_, region, cold, error)) return false;
            auto merged = ReadEntities(cold);
            for (const auto& [id, entity] : ReadEntities(live)) merged.insert_or_assign(id, entity);
            if (merged.size() > maxRegionEntities) { error = "Migrated region exceeds its entity limit."; return false; }
            live = Compose(merged);
        }
        changes.insert_or_assign(region, std::move(live));
    }
    std::size_t newCells = 0;
    for (const auto& [region, state] : changes) {
        (void)state;
        if (!cells_.contains(region)) ++newCells;
    }
    if (cells_.size() + newCells > maxRegions) { error = "The spatial region directory is full."; return false; }
    for (auto& [region, state] : changes) {
        auto& cell = cells_[region];
        if (!cell.durable || !cell.cached.isEquivalentTo(state)) {
            cell.cached = std::move(state);
            cell.dirty = true;
        }
    }
    document = std::move(grouped.pinned);
    return true;
}

bool SpatialWorld::PrepareCheckpoint(juce::ValueTree& state, RegionDocuments& records, juce::String& error)
{
    if (!Capture(state, error)) return false;
    juce::ValueTree directory("SpatialDirectory");
    directory.setProperty("version", 1, nullptr);
    directory.setProperty("edge", grid_.Edge(), nullptr);
    for (const auto& [region, cell] : cells_) {
        juce::ValueTree entry("Region");
        entry.setProperty("address", RegionName(region), nullptr);
        directory.appendChild(entry, nullptr);
        if (cell.dirty) records.emplace(region, cell.cached);
    }
    state.appendChild(directory, nullptr);
    return true;
}

void SpatialWorld::CheckpointCommitted(const RegionDocuments& documents)
{
    for (const auto& [region, document] : documents) {
        (void)document;
        auto& cell = cells_.at(region);
        cell.dirty = false;
        cell.durable = true;
        if (!cell.resident && !pending_.contains(region)) cell.cached = {};
    }
}

void SpatialWorld::Activate(Region region, const juce::ValueTree& document, Clock::time_point time, const Hooks& hooks)
{
    auto entries = ReadEntities(document);
    {
        std::lock_guard lock(world_.RegistryMutex());
        const auto& registry = world_.Registry();
        const auto view = registry.view<const scene::InstanceId>();
        for (const auto entity : view) entries.erase(view.get<const scene::InstanceId>(entity).value);
        if (view.size() + entries.size() > maxResidentEntities) {
            error_ = "The resident world entity limit was reached.";
            return;
        }
    }
    const auto prepared = Compose(entries);
    if (!scene::EngineSceneSerializer::appendScene(world_, prepared, &zones_)) {
        error_ = "Could not materialize region " + RegionName(region);
        return;
    }
    auto& cell = cells_.at(region);
    cell.resident = true;
    cell.cached = document;
    for (const auto& [id, entry] : entries) { (void)entry; managed_.insert(id); }
    ++generation_;
    ++loads_;
    loadMicros_ += Micros(time);
    if (hooks.added) hooks.added(prepared);
    if (hooks.regionLoaded) hooks.regionLoaded(region);
}

void SpatialWorld::Unload(const RegionSet& scope, const Hooks& hooks)
{
    if (scope.empty()) return;
    const auto time = Clock::now();
    const auto members = ResidentMembership();
    std::set<juce::String> removed;
    auto document = hooks.snapshot();
    Grouped grouped;
    if (!Partition(document, grouped, error_)) return;
    // Only spatial content is deactivated. Controlled and nonspatial groups stay pinned.
    for (const auto& cell : scope) {
        const auto contents = grouped.cells.find(cell);
        if (contents != grouped.cells.end())
            for (const auto& [id, entity] : ReadEntities(contents->second)) {
                (void)entity;
                if (members.contains(id)) removed.insert(id);
            }
    }
    for (const auto& id : removed) {
        const auto entity = Find(id);
        if (entity != entt::null && hooks.removing) hooks.removing(Handle(entity));
    }
    document = hooks.snapshot();
    if (!Capture(document, error_)) return;
    {
        std::lock_guard lock(world_.RegistryMutex());
        auto& registry = world_.Registry();
        for (const auto& id : removed) {
            const auto entity = Find(id);
            if (entity != entt::null) registry.destroy(entity);
            managed_.erase(id);
        }
    }
    for (auto region : scope) {
        auto& cell = cells_.at(region);
        cell.resident = false;
        if (cell.durable && !cell.dirty) cell.cached = {};
    }
    unloads_ += scope.size();
    unloadMicros_ += Micros(time);
    ++generation_;
    if (hooks.regionUnloaded) for (const auto region : scope) hooks.regionUnloaded(region);
}

void SpatialWorld::Update(const std::vector<engine::DVec3>& anchors, const Hooks& hooks, bool waitForPreparation)
{
    DestroyQueued(hooks);
    RegionSet desired;
    for (const auto& anchor : anchors) {
        auto wanted = Interest(anchor);
        desired.insert(wanted.begin(), wanted.end());
    }
    if (anchors.empty()) desired = Interest({});
    for (auto it = pending_.begin(); it != pending_.end();) {
        if (!waitForPreparation && it->second.result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) { ++it; continue; }
        const auto region = it->first;
        auto prepared = it->second.result.get();
        if (desired.contains(region)) {
            const auto& latest = cells_.at(region).cached;
            if (latest.isValid() || prepared.document.isValid())
                Activate(region, latest.isValid() ? latest : prepared.document, it->second.start, hooks);
            else
                error_ = prepared.error;
        }
        it = pending_.erase(it);
    }

    RegionSet removed;
    for (const auto& [region, cell] : cells_)
        if (cell.resident && !desired.contains(region)) removed.insert(region);

    const auto membership = ResidentMembership();
    for (const auto& id : managed_) {
        const auto member = membership.find(id);
        if (member == membership.end() || desired.contains(member->second)) continue;
        if (cells_.size() >= maxRegions && !cells_.contains(member->second)) continue;
        cells_.try_emplace(member->second);
        removed.insert(member->second);
    }
    Unload(removed, hooks);

    int immediate = 0;
    for (const auto& region : desired) {
        const auto found = cells_.find(region);
        if (found == cells_.end() || found->second.resident || pending_.contains(region)) continue;
        if (found->second.cached.isValid() && immediate < 2) {
            Activate(region, found->second.cached, Clock::now(), hooks);
            ++immediate;
            continue;
        }
        if (pending_.size() >= maxOutstandingLoads || !found->second.durable || found->second.cached.isValid()) continue;
        if (waitForPreparation) {
            const auto start = Clock::now();
            juce::ValueTree document;
            if (store_.ReadRegion(scene_, region, document, error_)) Activate(region, document, start, hooks);
            continue;
        }
        const auto scene = scene_;
        pending_.emplace(region, Load{std::async(std::launch::async, [this, scene, region] {
            Prepared result;
            if (!store_.ReadRegion(scene, region, result.document, result.error)) result.document = {};
            return result;
        }), Clock::now()});
    }
}

entt::entity SpatialWorld::Find(const juce::String& id) const
{
    const auto& registry = world_.Registry();
    const auto view = registry.view<const scene::InstanceId>();
    for (const auto entity : view)
        if (view.get<const scene::InstanceId>(entity).value == id) return entity;
    return entt::null;
}

juce::String SpatialWorld::Create(const juce::String& name, engine::DVec3 position, const juce::String& behavior, const juce::String& wanted)
{
    const auto time = Clock::now();
    const auto region = Locate(position);
    if (!region || !Identifier(name, 80) || (behavior.isNotEmpty() && !Identifier(behavior, 128))) return {};
    std::lock_guard lock(world_.RegistryMutex());
    auto& registry = world_.Registry();
    if (registry.view<const scene::RuntimeCreated>().size() >= maxRuntimeEntities
        || registry.view<const scene::InstanceId>().size() >= maxResidentEntities
        || (!cells_.contains(*region) && cells_.size() >= maxRegions)) return {};
    if (wanted.isNotEmpty() && (!Identifier(wanted, 128) || managed_.contains(wanted) || Find(wanted) != entt::null)) return {};
    const auto id = wanted.isNotEmpty() ? wanted : juce::Uuid().toString();
    const auto entity = registry.create();
    registry.emplace<scene::RuntimeCreated>(entity);
    registry.emplace<scene::InstanceId>(entity, id);
    registry.emplace<scene::Name>(entity, name);
    if (!zones_.PlaceLocked(registry, entity, position)) { registry.destroy(entity); return {}; }
    if (behavior.isNotEmpty()) registry.emplace<scene::BehaviorAttachments>(entity, scene::BehaviorAttachments{{behavior}});
    cells_.try_emplace(*region, Cell{Scene(), false, true});
    managed_.insert(id);
    ++created_;
    createMicros_ += Micros(time);
    ++generation_;
    return id;
}

juce::String SpatialWorld::Spawn(const scene::ObjectDefinitionCatalog& catalog, const juce::String& definitionId,
                                 engine::DVec3 position, juce::String& error)
{
    const auto time = Clock::now();
    const auto region = Locate(position);
    if (!region) { error = "The position is outside the world."; return {}; }
    {
        std::lock_guard lock(world_.RegistryMutex());
        if (world_.Registry().view<const scene::RuntimeCreated>().size() >= maxRuntimeEntities
            || (!cells_.contains(*region) && cells_.size() >= maxRegions)) {
            error = "The world has reached its runtime object limit.";
            return {};
        }
    }
    auto made = scene::ObjectFactory::instantiate(world_, catalog, definitionId, engine::Vec3{}, error);
    if (made.root == entt::null) return {};
    std::lock_guard lock(world_.RegistryMutex());
    auto& registry = world_.Registry();
    const auto fail = [&](const char* why) {
        error = why;
        for (const auto entity : made.entities) if (registry.valid(entity)) world_.DestroyEntity(entity);
        return juce::String{};
    };
    if (registry.view<const scene::RuntimeCreated>().size() + made.entities.size() > maxRuntimeEntities
        || registry.view<const scene::InstanceId>().size() > maxResidentEntities)
        return fail("The world has reached its runtime object limit.");
    for (const auto entity : made.entities) registry.emplace_or_replace<scene::RuntimeCreated>(entity);
    if (!zones_.PlaceLocked(registry, made.root, position)) return fail("The position is not inside a simulation zone.");
    const auto id = registry.get<scene::InstanceId>(made.root).value;
    for (const auto entity : made.entities) managed_.insert(registry.get<scene::InstanceId>(entity).value);
    cells_.try_emplace(*region, Cell{Scene(), false, true});
    created_ += made.entities.size();
    createMicros_ += Micros(time);
    ++generation_;
    return id;
}

bool SpatialWorld::QueueDestroy(const juce::String& id)
{
    std::lock_guard lock(world_.RegistryMutex());
    const auto entity = Find(id);
    return entity != entt::null && world_.Registry().all_of<scene::RuntimeCreated>(entity) && destruction_.insert(id).second;
}

void SpatialWorld::DestroyQueued(const Hooks& hooks)
{
    auto destruction = std::exchange(destruction_, {});
    for (const auto& id : destruction) {
        entt::entity entity;
        {
            std::lock_guard lock(world_.RegistryMutex());
            entity = Find(id);
        }
        if (entity == entt::null) continue;
        // The object and every part parented under it (a spawned definition is a small hierarchy).
        std::vector<entt::entity> doomed{entity};
        {
            std::lock_guard lock(world_.RegistryMutex());
            const auto& registry = world_.Registry();
            const auto parents = registry.view<const scene::Parent>();
            for (std::size_t next = 0; next < doomed.size(); ++next)
                for (const auto child : parents)
                    if (parents.get<const scene::Parent>(child).value == doomed[next]
                        && std::find(doomed.begin(), doomed.end(), child) == doomed.end())
                        doomed.push_back(child);
        }
        for (const auto part : doomed) if (hooks.removing) hooks.removing(Handle(part));
        std::lock_guard lock(world_.RegistryMutex());
        for (auto it = doomed.rbegin(); it != doomed.rend(); ++it) {
            if (!world_.Registry().valid(*it)) continue;
            if (const auto* partId = world_.Registry().try_get<scene::InstanceId>(*it)) managed_.erase(partId->value);
            world_.Registry().destroy(*it);
            ++destroyed_;
            ++generation_;
        }
        managed_.erase(id);
    }
}

bool SpatialWorld::Transform(const juce::String& id, engine::DVec3 position)
{
    if (!Locate(position)) return false;
    entt::entity entity;
    {
        std::lock_guard lock(world_.RegistryMutex());
        entity = Find(id);
        if (entity == entt::null || !world_.Registry().all_of<scene::RuntimeCreated>(entity)) return false;
    }
    // The destination may belong to another zone; the entity follows it there, then is set in that zone's local coordinates.
    const auto zone = zones_.ZoneFor(position);
    if (!zone || !zones_.Reassign(world_, entity, *zone)) return false;
    const auto local = zones_.FrameOf(*zone).ToLocalPoint(position);
    if (!physics_.SetPosition(world_, Handle(entity), local.x, local.y, local.z)) return false;
    std::lock_guard lock(world_.RegistryMutex());
    world_.Registry().get_or_emplace<engine::WorldPosition>(entity).position = position;
    return true;
}

bool SpatialWorld::SubmitSurface(const juce::String& id, scene::GeometryData* data)
{
    const auto time = Clock::now();
    scene::Geometry validated;
    if (data && !(validated = scene::ValidateGeometry(std::move(*data), error_))) return false;
    std::lock_guard lock(world_.RegistryMutex());
    auto& registry = world_.Registry();
    const auto entity = Find(id);
    if (entity == entt::null || !registry.all_of<scene::RuntimeCreated>(entity)) return false;
    if (data) registry.emplace_or_replace<scene::GeneratedSurface>(entity, std::move(validated));
    else registry.remove<scene::GeneratedSurface>(entity);
    ++generation_;
    ++submissions_;
    geometryMicros_ += Micros(time);
    return true;
}

bool SpatialWorld::SetReconstructible(const juce::String& id, bool reconstructible)
{
    std::lock_guard lock(world_.RegistryMutex());
    auto& registry = world_.Registry();
    const auto entity = Find(id);
    if (entity == entt::null || !registry.all_of<scene::RuntimeCreated>(entity)) return false;
    if (!reconstructible) registry.remove<scene::ReconstructibleGeometry>(entity);
    else if (!registry.all_of<scene::ReconstructibleGeometry>(entity))
        registry.emplace<scene::ReconstructibleGeometry>(entity, scene::ReconstructibleGeometry{registry.all_of<scene::GeneratedCollider>(entity)});
    return true;
}

bool SpatialWorld::SetClientReconstructed(const juce::String& id, bool clientReconstructed)
{
    std::lock_guard lock(world_.RegistryMutex());
    auto& registry = world_.Registry();
    const auto entity = Find(id);
    if (entity == entt::null || !registry.all_of<scene::RuntimeCreated>(entity)) return false;
    if (!clientReconstructed) registry.remove<scene::ClientReconstructedGeometry>(entity);
    else if (!registry.all_of<scene::ClientReconstructedGeometry>(entity))
        registry.emplace<scene::ClientReconstructedGeometry>(entity);
    return true;
}

bool SpatialWorld::SubmitCollider(const juce::String& id, scene::GeometryData* data, scene::GeneratedCollisionKind kind,
                                  physics::PhysicsWorld::CookedCollisionPtr cooked)
{
    const auto time = Clock::now();
    scene::GeneratedCollider collider{{}, kind};
    if (data && !(collider.data = scene::ValidateGeometry(std::move(*data), error_))) return false;
    entt::entity entity;
    {
        std::lock_guard lock(world_.RegistryMutex());
        entity = Find(id);
        if (entity == entt::null || !world_.Registry().all_of<scene::RuntimeCreated>(entity)) return false;
    }
    if (!physics_.ReplaceGeneratedCollision(world_, Handle(entity), data ? &collider : nullptr, std::move(cooked))) {
        error_ = "Jolt rejected generated collision geometry.";
        return false;
    }
    {
        // The collider is installed after the surface, so it completes the entity's geometry.
        std::lock_guard lock(world_.RegistryMutex());
        if (auto* rebuilt = world_.Registry().try_get<scene::ReconstructibleGeometry>(entity)) rebuilt->ready = true;
    }
    ++generation_;
    ++submissions_;
    geometryMicros_ += Micros(time);
    return true;
}

Message SpatialWorld::Inspect() const
{
    const auto metric = [](std::uint64_t value) { return juce::String(static_cast<juce::uint64>(value)); };
    juce::Array<Message> resident;
    for (const auto& [region, cell] : cells_)
        if (cell.resident) resident.add(RegionName(region));
    const auto membership = ResidentMembership();
    juce::Array<Message> entities;
    for (const auto& [id, address] : membership)
        entities.add(Object({{"entity", id}, {"region", RegionName(address)}}));

    std::lock_guard lock(world_.RegistryMutex());
    const auto& registry = world_.Registry();
    std::uint64_t surfaceTriangles = 0, colliderTriangles = 0;
    for (const auto entity : registry.view<const scene::GeneratedSurface>())
        if (const auto& data = registry.get<const scene::GeneratedSurface>(entity).data) surfaceTriangles += data->indices.size() / 3;
    for (const auto entity : registry.view<const scene::GeneratedCollider>())
        if (const auto& data = registry.get<const scene::GeneratedCollider>(entity).data) colliderTriangles += data->indices.size() / 3;
    return Object({{"edgeMeters", grid_.Edge()}, {"radius", radius_},
        {"surfaceTriangles", metric(surfaceTriangles)}, {"colliderTriangles", metric(colliderTriangles)}, {"directoryCount", static_cast<int>(cells_.size())},
        {"shape", neighborhood_ == engine::RegionNeighborhood::cube ? "cube" : "face-distance"},
        {"resident", Message(std::move(resident))}, {"membership", Message(std::move(entities))},
        {"pending", static_cast<int>(pending_.size())}, {"loads", metric(loads_)}, {"unloads", metric(unloads_)},
        {"created", metric(created_)}, {"destroyed", metric(destroyed_)},
        {"runtimeEntities", static_cast<int>(registry.view<const scene::RuntimeCreated>().size())},
        {"surfaces", static_cast<int>(registry.view<const scene::GeneratedSurface>().size())},
        {"colliders", static_cast<int>(registry.view<const scene::GeneratedCollider>().size())},
        {"meanLoadMicros", metric(loads_ ? loadMicros_ / loads_ : 0)},
        {"meanUnloadMicros", metric(unloads_ ? unloadMicros_ / unloads_ : 0)},
        {"meanCreateMicros", metric(created_ ? createMicros_ / created_ : 0)},
        {"meanGeometryMicros", metric(submissions_ ? geometryMicros_ / submissions_ : 0)}, {"error", error_}});
}
} // namespace ce::gameplay
