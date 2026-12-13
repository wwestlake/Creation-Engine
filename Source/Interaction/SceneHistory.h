#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include <juce_core/juce_core.h>
#include <entt/entt.hpp>

#include "engine/world.h"

namespace ce::interaction
{
// The editor's scene undo history (docs/EDITOR_UNDO.md). Every scene edit, whichever panel, gizmo or Developer API command
// made it, is recorded the same way: the history keeps the scene as the last checkpoint left it (each entity exactly as a scene
// save writes it, EngineSceneSerializer::writeEntity), and a checkpoint compares the scene with that baseline and records the
// entities that changed, appeared or went, before and after, as one step. Undo puts those entities back as they were (an
// entity the step removed is created again with its old identity, so references to it hold); redo applies the step again.
// So every persisted property of every entity is covered without each edit path having to describe itself.
//
// Bounded: at most maximumSteps steps and maximumBytes of recorded entity data; the oldest steps go first. Owned and used on
// the message thread; it takes the registry lock itself.
class SceneHistory final
{
public:
    struct Limits
    {
        std::size_t maximumSteps = 200;
        std::size_t maximumBytes = 64u * 1024u * 1024u;
    };

    explicit SceneHistory(engine::World& world, Limits limits = {}) : world_(world), limits_(limits) {}

    // The scene as it stands becomes the baseline and the history is emptied (a scene opened, a project closed).
    void Reset();
    // The scene as it stands becomes the baseline; the history is kept (the scene came back from Play unchanged).
    void Rebase();
    // Records what changed since the baseline as one step labelled `label`. False when nothing changed.
    bool Checkpoint(const juce::String& label);
    // Each returns false when there is nothing to undo or redo, or the step could not be applied (it is then dropped).
    // `touched` is an entity the step changed that exists afterwards (for selection), or entt::null.
    bool Undo(entt::entity& touched);
    bool Redo(entt::entity& touched);

    [[nodiscard]] std::size_t UndoDepth() const noexcept { return undo_.size(); }
    [[nodiscard]] std::size_t RedoDepth() const noexcept { return redo_.size(); }
    [[nodiscard]] std::size_t Bytes() const noexcept { return bytes_; }
    [[nodiscard]] juce::String UndoLabel() const { return undo_.empty() ? juce::String() : undo_.back().label; }
    [[nodiscard]] juce::String RedoLabel() const { return redo_.empty() ? juce::String() : redo_.back().label; }
    [[nodiscard]] juce::var Describe() const;

    // Called (without the registry lock) before an undo or redo destroys an entity, as a hand delete would notify.
    std::function<void(entt::entity)> onDestroying;

private:
    using Snapshot = std::map<std::uint32_t, std::string>;   // live entity id -> its Entity node, binary
    struct Change
    {
        std::uint32_t id = 0;
        std::string before, after;   // empty: absent on that side
    };
    struct Step
    {
        juce::String label;
        std::vector<Change> changes;
        std::size_t bytes = 0;
    };

    [[nodiscard]] Snapshot Capture() const;
    bool Apply(Step& step, bool forward, entt::entity& touched);
    void Remap(std::uint32_t from, std::uint32_t to);
    void Trim();
    static std::size_t SizeOf(const Step& step);

    engine::World& world_;
    Limits limits_;
    Snapshot baseline_;
    std::deque<Step> undo_;
    std::vector<Step> redo_;
    std::size_t bytes_ = 0;
    std::uint64_t checkpoints_ = 0, recorded_ = 0, undone_ = 0, redone_ = 0, dropped_ = 0;
    double lastCaptureMs_ = 0.0;
    std::size_t baselineBytes_ = 0;
};
} // namespace ce::interaction
