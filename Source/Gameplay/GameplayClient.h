#pragma once

#include "WorldSession.h"

#include <deque>

namespace ce::gameplay
{
struct ClientSettings {
    juce::String address = "127.0.0.1";
    int port = 0;
    juce::String world, player, secret;
    Compatibility game;
};

class GameplayClient final
{
public:
    enum class State { disconnected, connecting, synchronizing, active, rejected };

    explicit GameplayClient(ClientSettings settings);
    ~GameplayClient();
    bool Connect(juce::String& error);
    void Disconnect();
    void Pump();
    bool Submit(Input input);
    // A scoped request, optionally with a typed argument list. Refused here when the arguments are malformed or beyond the
    // default limits; the server applies its own configured limits again.
    bool Request(const juce::String& name, const juce::String& target, const Arguments& arguments = {});
    // For protocol conformance tests only: sends `arguments` (a wire `args` value) without checking it, so the server's own
    // validation can be exercised.
    bool RequestUnchecked(const juce::String& name, const juce::String& target, const Message& arguments);
    bool SubmitTracking(const engine::vr::Tracking&);
    bool RequestVr(engine::vr::Command,int hand,const engine::vr::Tracking&);
    const Message& VrResult() const { return vrResult_; }
    Message ObservedVrPlayers() const;
    bool RetryLastRequest();
    void Resynchronize() { RequestSynchronization(); }
    [[nodiscard]] State ConnectionState() const noexcept { return state_; }
    [[nodiscard]] const juce::String& Reason() const noexcept { return reason_; }
    [[nodiscard]] const juce::String& Entity() const noexcept { return entity_; }
    [[nodiscard]] const juce::String& Scene() const noexcept { return scene_; }
    [[nodiscard]] const juce::ValueTree& Document() const noexcept { return document_; }
    [[nodiscard]] std::int64_t Baseline() const noexcept { return baseline_; }
    // The absolute position this client's poses and document are relative to; it moves only with a new baseline.
    [[nodiscard]] const engine::DVec3& Origin() const noexcept { return origin_; }
    [[nodiscard]] std::int64_t Tick() const noexcept { return tick_; }
    [[nodiscard]] const Poses& AuthoritativePoses() const noexcept { return poses_; }
    [[nodiscard]] Poses InterpolatedPoses() const;
    [[nodiscard]] Message Inspect() const;
    [[nodiscard]] Message PublishedApplication() const { return application_; }
    // Transient events received since the last call, oldest first (at most maximumPendingTransientEvents are held).
    std::vector<TransientEvent> TakeEvents() { std::vector<TransientEvent> out(events_.begin(), events_.end()); events_.clear(); return out; }
    [[nodiscard]] std::uint64_t EventsReceived() const noexcept { return eventsReceived_; }
    [[nodiscard]] std::uint64_t EventsDropped() const noexcept { return eventsDropped_; }

private:
    using Clock = std::chrono::steady_clock;
    void Event(const Transport::Event& event);
    void Receive(Lane lane, const Message& message);
    bool Synchronize(const Message& message, std::size_t limit = maximumPacketBytes);
    bool ReceiveSpatial(const Message& message);
    bool Update(const Message& message);
    bool ReadApplication(const Message& message);
    void RequestSynchronization();
    bool Send(Lane lane, const Message& message);
    bool SendRequest(const juce::String& name, const juce::String& target, const Message& arguments);
    void Reject(const juce::String& reason);

    ClientSettings settings_;
    std::unique_ptr<Transport> transport_;
    State state_ = State::disconnected;
    juce::String reason_, entity_, scene_;
    juce::ValueTree document_;
    engine::DVec3 origin_{};
    ConnectionId connection_ = 0;
    std::int64_t baseline_ = 0, tick_ = 0, sequence_ = 0, requestSequence_ = 0;
    std::int64_t resultSequence_ = 0;
    std::int64_t eventSequence_ = 0;
    std::uint64_t eventsReceived_ = 0, eventsDropped_ = 0;
    std::deque<TransientEvent> events_;
    bool requestAccepted_ = false;
    Clock::time_point lastFrame_{}, lastResync_{}, connectDeadline_{};
    Poses baselinePoses_, poses_, previous_;
    Message application_, lastRequest_, vrResult_, vrPlayers_;
    std::int64_t vrSequence_{}, trackingSequence_{}, vrTick_{};
    Clock::time_point vrTrackingSent_{}, vrReceived_{};
    bool trackingSent_{};
    struct Assembly {
        std::int64_t base, tick;
        int count, next;
        std::size_t bytes;
        juce::String scene, entity;
        Message origin;
        std::map<juce::String, std::string> cells;
        Clock::time_point deadline;
        std::set<juce::String> kept; // cells taken from the last synchronization
    };
    // The region cells of the last completed synchronization: the server names those a newer one keeps unchanged.
    std::map<juce::String, std::string> cells_;
    int lastKeptCells_ = 0;
    std::optional<Assembly> spatialAssembly_;
    int lastSpatialParts_ = 0;
};
} // namespace ce::gameplay
