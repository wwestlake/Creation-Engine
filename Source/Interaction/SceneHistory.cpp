#include "Interaction/SceneHistory.h"

#include <algorithm>

#include <juce_data_structures/juce_data_structures.h>

#include "Scene/Components.h"
#include "Scene/EngineSceneSerializer.h"
#include "Scene/GeneratedGeometry.h"

namespace ce::interaction
{
namespace
{
std::string Encode(const juce::ValueTree& node)
{
    juce::MemoryOutputStream out;
    node.writeToStream(out);
    return std::string(static_cast<const char*>(out.getData()), out.getDataSize());
}

juce::ValueTree Decode(const std::string& bytes)
{
    return juce::ValueTree::readFromData(bytes.data(), bytes.size());
}

entt::entity EntityOf(std::uint32_t id) { return static_cast<entt::entity>(id); }
} // namespace

SceneHistory::Snapshot SceneHistory::Capture() const
{
    Snapshot snapshot;
    std::lock_guard<std::mutex> lock(world_.RegistryMutex());
    auto& registry = world_.Registry();
    // Exactly what a scene save writes (EngineSceneSerializer::serializeScene): the synthetic root and terrain chunks are not
    // scene content.
    for (const auto entity : registry.storage<entt::entity>()) {
        if (!registry.valid(entity) || registry.all_of<scene::SceneRoot>(entity) || registry.all_of<scene::TerrainChunk>(entity)) continue;
        snapshot.emplace(entt::to_integral(entity), Encode(scene::EngineSceneSerializer::writeEntity(registry, entity)));
    }
    return snapshot;
}

std::size_t SceneHistory::SizeOf(const Step& step)
{
    std::size_t bytes = sizeof(Step) + static_cast<std::size_t>(step.label.getNumBytesAsUTF8());
    for (const auto& change : step.changes) bytes += sizeof(Change) + change.before.size() + change.after.size();
    return bytes;
}

void SceneHistory::Reset()
{
    undo_.clear();
    redo_.clear();
    bytes_ = 0;
    Rebase();
}

void SceneHistory::Rebase()
{
    const auto started = juce::Time::getMillisecondCounterHiRes();
    baseline_ = Capture();
    lastCaptureMs_ = juce::Time::getMillisecondCounterHiRes() - started;
    baselineBytes_ = 0;
    for (const auto& [id, bytes] : baseline_) baselineBytes_ += bytes.size();
}

bool SceneHistory::Checkpoint(const juce::String& label)
{
    ++checkpoints_;
    const auto started = juce::Time::getMillisecondCounterHiRes();
    auto now = Capture();
    lastCaptureMs_ = juce::Time::getMillisecondCounterHiRes() - started;
    Step step;
    step.label = label;
    auto before = baseline_.begin();
    auto after = now.begin();
    while (before != baseline_.end() || after != now.end()) {
        if (after == now.end() || (before != baseline_.end() && before->first < after->first)) {
            step.changes.push_back({ before->first, before->second, {} });
            ++before;
        } else if (before == baseline_.end() || after->first < before->first) {
            step.changes.push_back({ after->first, {}, after->second });
            ++after;
        } else {
            if (before->second != after->second) step.changes.push_back({ before->first, before->second, after->second });
            ++before;
            ++after;
        }
    }
    baseline_ = std::move(now);
    baselineBytes_ = 0;
    for (const auto& [id, bytes] : baseline_) baselineBytes_ += bytes.size();
    if (step.changes.empty()) return false;
    step.bytes = SizeOf(step);
    for (const auto& undone : redo_) bytes_ -= undone.bytes;
    redo_.clear();
    bytes_ += step.bytes;
    undo_.push_back(std::move(step));
    ++recorded_;
    Trim();
    return true;
}

void SceneHistory::Trim()
{
    while (!undo_.empty() && (undo_.size() > limits_.maximumSteps || bytes_ > limits_.maximumBytes)) {
        bytes_ -= undo_.front().bytes;
        undo_.pop_front();
        ++dropped_;
    }
}

bool SceneHistory::Undo(entt::entity& touched)
{
    touched = entt::null;
    if (undo_.empty()) return false;
    const bool applied = Apply(undo_.back(), false, touched);
    auto step = std::move(undo_.back());
    undo_.pop_back();
    if (applied) {
        redo_.push_back(std::move(step));
        ++undone_;
    } else {
        bytes_ -= step.bytes;
        ++dropped_;
    }
    Rebase();
    return applied;
}

bool SceneHistory::Redo(entt::entity& touched)
{
    touched = entt::null;
    if (redo_.empty()) return false;
    const bool applied = Apply(redo_.back(), true, touched);
    auto step = std::move(redo_.back());
    redo_.pop_back();
    if (applied) {
        undo_.push_back(std::move(step));
        ++redone_;
    } else {
        bytes_ -= step.bytes;
        ++dropped_;
    }
    Rebase();
    return applied;
}

void SceneHistory::Remap(std::uint32_t from, std::uint32_t to)
{
    const auto fromId = static_cast<juce::int64>(from);
    const auto rewrite = [&](std::string& bytes) {
        if (bytes.empty()) return;
        auto node = Decode(bytes);
        bool changed = false;
        if (static_cast<juce::int64>(node.getProperty("id", -1)) == fromId) { node.setProperty("id", static_cast<juce::int64>(to), nullptr); changed = true; }
        if (static_cast<juce::int64>(node.getProperty("parentId", -1)) == fromId) { node.setProperty("parentId", static_cast<juce::int64>(to), nullptr); changed = true; }
        if (changed) bytes = Encode(node);
    };
    const auto remapStep = [&](Step& step) {
        for (auto& change : step.changes) {
            if (change.id == from) change.id = to;
            rewrite(change.before);
            rewrite(change.after);
        }
        bytes_ -= step.bytes;
        step.bytes = SizeOf(step);
        bytes_ += step.bytes;
    };
    for (auto& step : undo_) remapStep(step);
    for (auto& step : redo_) remapStep(step);
}

bool SceneHistory::Apply(Step& step, bool forward, entt::entity& touched)
{
    const auto target = [forward](const Change& change) -> const std::string& { return forward ? change.after : change.before; };

    // 1. Entities absent on the target side go, deepest first (a child before its parent).
    std::vector<std::pair<int, entt::entity>> doomed;
    {
        std::lock_guard<std::mutex> lock(world_.RegistryMutex());
        auto& registry = world_.Registry();
        for (const auto& change : step.changes) {
            const auto entity = EntityOf(change.id);
            if (!target(change).empty() || !registry.valid(entity)) continue;
            int depth = 0;
            for (const auto* parent = registry.try_get<scene::Parent>(entity); parent != nullptr && registry.valid(parent->value) && depth < 256;
                 parent = registry.try_get<scene::Parent>(parent->value))
                ++depth;
            doomed.emplace_back(depth, entity);
        }
    }
    std::sort(doomed.begin(), doomed.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    if (onDestroying) for (const auto& [depth, entity] : doomed) onDestroying(entity);

    bool ok = true;
    std::lock_guard<std::mutex> lock(world_.RegistryMutex());
    auto& registry = world_.Registry();
    for (const auto& [depth, entity] : doomed)
        if (registry.valid(entity)) world_.DestroyEntity(entity);

    // 2. Entities present on the target side but not in the world are created again under their old identity; when entt
    // cannot give that identity back (another entity holds it now), the recorded references are moved to the new one.
    for (auto& change : step.changes) {
        if (target(change).empty() || registry.valid(EntityOf(change.id))) continue;
        const auto created = registry.create(EntityOf(change.id));
        if (entt::to_integral(created) != change.id) Remap(change.id, entt::to_integral(created));
    }

    // 3. Every target entity takes its recorded components; parents are set once all of them exist, so a step that swaps
    // two entities' parenting never meets a cycle half-way.
    entt::entity root = entt::null;
    for (const auto entity : registry.view<scene::SceneRoot>()) { root = entity; break; }
    std::vector<std::pair<entt::entity, juce::int64>> parents;
    for (const auto& change : step.changes) {
        if (target(change).empty()) continue;
        const auto entity = EntityOf(change.id);
        auto node = Decode(target(change));
        if (!node.isValid() || !registry.valid(entity)) { ok = false; continue; }
        const auto parentId = static_cast<juce::int64>(node.getProperty("parentId", -1));
        node.removeProperty("parentId", nullptr);
        juce::String error;
        if (!scene::EngineSceneSerializer::applyEntity(registry, entity, node, error)) {
            juce::Logger::writeToLog("Scene history: could not restore an entity: " + error);
            ok = false;
            continue;
        }
        parents.emplace_back(entity, parentId);
        if (touched == entt::null) touched = entity;
    }
    for (const auto& [entity, parentId] : parents) {
        auto parent = parentId >= 0 ? EntityOf(static_cast<std::uint32_t>(parentId)) : root;
        if (parent != entt::null && (!registry.valid(parent) || parent == entity)) parent = root;
        registry.emplace_or_replace<scene::Parent>(entity, scene::Parent{ parent });
    }
    return ok;
}

juce::var SceneHistory::Describe() const
{
    auto* object = new juce::DynamicObject();
    object->setProperty("undo", static_cast<int>(undo_.size()));
    object->setProperty("redo", static_cast<int>(redo_.size()));
    object->setProperty("undoLabel", UndoLabel());
    object->setProperty("redoLabel", RedoLabel());
    object->setProperty("bytes", static_cast<juce::int64>(bytes_));
    object->setProperty("baselineEntities", static_cast<int>(baseline_.size()));
    object->setProperty("baselineBytes", static_cast<juce::int64>(baselineBytes_));
    object->setProperty("checkpoints", static_cast<juce::int64>(checkpoints_));
    object->setProperty("recorded", static_cast<juce::int64>(recorded_));
    object->setProperty("undone", static_cast<juce::int64>(undone_));
    object->setProperty("redone", static_cast<juce::int64>(redone_));
    object->setProperty("dropped", static_cast<juce::int64>(dropped_));
    object->setProperty("lastCaptureMs", lastCaptureMs_);
    object->setProperty("maximumSteps", static_cast<int>(limits_.maximumSteps));
    object->setProperty("maximumBytes", static_cast<juce::int64>(limits_.maximumBytes));
    return juce::var(object);
}
} // namespace ce::interaction
