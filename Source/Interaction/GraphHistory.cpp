#include "Interaction/GraphHistory.h"

#include "node_system/frgraph_serialization.h"

namespace ce::interaction
{
void GraphHistory::Reset(const node_system::Graph& graph)
{
    undo_.clear();
    redo_.clear();
    bytes_ = 0;
    current_ = node_system::SerializeGraph(graph);
}

bool GraphHistory::Checkpoint(const node_system::Graph& graph)
{
    auto now = node_system::SerializeGraph(graph);
    if (now == current_) return false;
    for (const auto& text : redo_) bytes_ -= text.size();
    redo_.clear();
    bytes_ += current_.size();
    undo_.push_back(std::move(current_));
    current_ = std::move(now);
    ++recorded_;
    Trim();
    return true;
}

void GraphHistory::Trim()
{
    while (!undo_.empty() && (undo_.size() > limits_.maximumSteps || bytes_ > limits_.maximumBytes)) {
        bytes_ -= undo_.front().size();
        undo_.pop_front();
        ++dropped_;
    }
}

bool GraphHistory::Restore(const std::string& text, node_system::Graph& graph)
{
    std::string error;
    auto restored = node_system::DeserializeGraph(text, error);
    if (!restored) {
        juce::Logger::writeToLog("Graph history: could not restore a graph: " + juce::String(error));
        return false;
    }
    const auto target = graph.Target();
    graph = std::move(*restored);
    graph.SetTarget(target);
    return true;
}

bool GraphHistory::Undo(node_system::Graph& graph)
{
    (void)Checkpoint(graph);   // an edit not yet recorded becomes its own step first
    if (undo_.empty()) return false;
    auto previous = std::move(undo_.back());
    undo_.pop_back();
    bytes_ -= previous.size();
    if (!Restore(previous, graph)) return false;
    bytes_ += current_.size();
    redo_.push_back(std::move(current_));
    current_ = std::move(previous);
    return true;
}

bool GraphHistory::Redo(node_system::Graph& graph)
{
    if (Checkpoint(graph)) return false;   // a new edit since the undo: there is nothing to redo any more
    if (redo_.empty()) return false;
    auto next = std::move(redo_.back());
    redo_.pop_back();
    bytes_ -= next.size();
    if (!Restore(next, graph)) return false;
    bytes_ += current_.size();
    undo_.push_back(std::move(current_));
    current_ = std::move(next);
    return true;
}

juce::var GraphHistory::Describe() const
{
    auto* object = new juce::DynamicObject();
    object->setProperty("undo", static_cast<int>(undo_.size()));
    object->setProperty("redo", static_cast<int>(redo_.size()));
    object->setProperty("bytes", static_cast<juce::int64>(bytes_));
    object->setProperty("recorded", static_cast<juce::int64>(recorded_));
    object->setProperty("dropped", static_cast<juce::int64>(dropped_));
    object->setProperty("maximumSteps", static_cast<int>(limits_.maximumSteps));
    object->setProperty("maximumBytes", static_cast<juce::int64>(limits_.maximumBytes));
    return juce::var(object);
}
} // namespace ce::interaction
