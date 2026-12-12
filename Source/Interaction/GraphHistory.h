#pragma once

#include <cstddef>
#include <deque>
#include <string>
#include <vector>

#include <juce_core/juce_core.h>

#include "node_system/graph.h"

namespace ce::interaction
{
// Undo history for a node-graph editor (the material graph and Behavior Pod graph panels; docs/EDITOR_UNDO.md). The graph is
// kept as its .frgraph text (node_system::SerializeGraph, which preserves node, pin and connection ids), so whatever changed it
// (a wire, a dropped node, a moved node, an inspector value) is recorded the same way: a checkpoint compares the graph with
// the text the last checkpoint left and, if it differs, pushes the old text as one step. Undo and redo put a recorded text
// back with node_system::DeserializeGraph. Bounded by step count and bytes; the oldest steps go first.
class GraphHistory final
{
public:
    struct Limits
    {
        std::size_t maximumSteps = 100;
        std::size_t maximumBytes = 16u * 1024u * 1024u;
    };

    explicit GraphHistory(Limits limits = {}) : limits_(limits) {}

    // `graph` becomes the baseline and the history is emptied (a graph opened or created).
    void Reset(const node_system::Graph& graph);
    // Records the change since the last checkpoint as one step. False when the graph is unchanged.
    bool Checkpoint(const node_system::Graph& graph);
    // Replace `graph` with the previous (next) recorded state. False when there is none or it does not parse.
    bool Undo(node_system::Graph& graph);
    bool Redo(node_system::Graph& graph);

    [[nodiscard]] std::size_t UndoDepth() const noexcept { return undo_.size(); }
    [[nodiscard]] std::size_t RedoDepth() const noexcept { return redo_.size(); }
    [[nodiscard]] std::size_t Bytes() const noexcept { return bytes_; }
    [[nodiscard]] juce::var Describe() const;

private:
    bool Restore(const std::string& text, node_system::Graph& graph);
    void Trim();

    Limits limits_;
    std::string current_;
    std::deque<std::string> undo_;
    std::vector<std::string> redo_;
    std::size_t bytes_ = 0;
    std::size_t recorded_ = 0, dropped_ = 0;
};

// A panel that edits a node graph and takes Undo/Redo while it has the keyboard focus (Edit > Undo routes to the focused one).
class GraphUndoTarget
{
public:
    virtual ~GraphUndoTarget() = default;
    virtual bool UndoGraphEdit() = 0;
    virtual bool RedoGraphEdit() = 0;
    // Developer API view of the panel's graph: {graph (frgraph text), history}.
    virtual juce::var DescribeGraph() const = 0;
    // Developer API edit: replaces the graph with `frgraph` text, recorded as one undoable step. False with a reason.
    virtual bool ReplaceGraph(const std::string& frgraph, juce::String& error) = 0;
};
} // namespace ce::interaction
