#pragma once

#include "Economy/TokenLedger.h"
#include "Items/ItemSystem.h"
#include "WorldSession.h"

#include <deque>

namespace ce::gameplay
{
struct ClientSettings {
    juce::String address = "127.0.0.1";
    int port = 0;
    juce::String world, player, secret;
    Compatibility game;
    // Developer testing only: hold every message from the server this long before handling it, to see the client (and its
    // prediction) under network delay on one machine. 0 handles messages as they arrive.
    int simulatedLatencyMs = 0;
    // How long to wait for admission and synchronization before giving up, in milliseconds. 0 selects the default: 7 s, and 60 s in a
    // Debug build, whose slow scene assembly otherwise misses the deadline. Set from the command line with --connect-timeout MS.
    int connectTimeoutMs = 0;
};

// Client prediction with smooth correction (docs/AUTHORITATIVE_GAMEPLAY.md, "Client prediction"). The server stays
// authoritative; the client moves its own player at once with the inputs the server has not applied yet, and blends away the
// difference when the authoritative pose arrives instead of jumping to it.
struct PredictionStats {
    std::uint64_t corrections = 0, snaps = 0;
    double lastCorrection = 0.0, maxCorrection = 0.0, totalCorrection = 0.0;
    double maxFrameStep = 0.0;         // the largest move of the shown own pose between two frames
    std::int64_t acknowledged = 0;     // the newest input the server reported applying
    double pace = 1.0;                 // server simulation seconds per wall-clock second
    std::size_t unacknowledged = 0;    // inputs sent since then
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
    // For conformance and integrity tests only: sends any message on a lane once admitted, so a test can play a misbehaving
    // client (out-of-range input, floods, unknown messages) against the server's checks.
    bool SendUnchecked(Lane lane, const Message& message) { return state_ == State::active && Send(lane, message); }
    bool SubmitTracking(const engine::vr::Tracking&);
    bool RequestVr(engine::vr::Command,int hand,const engine::vr::Tracking&,const juce::String& name={});
    const Message& VrResult() const { return vrResult_; }
    // Moves, equips, holds or drops an item (docs/EQUIPMENT.md); the server answers with ItemResult.
    bool RequestItem(const items::ItemRequest& request);
    const Message& ItemResult() const { return itemResult_; }
    Message ObservedVrPlayers() const;
    bool RetryLastRequest();
    void Resynchronize() { RequestSynchronization("requested by the game"); }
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
    // InterpolatedPoses with this client's own player predicted from its unacknowledged inputs and corrected smoothly. Call it
    // once per presented frame. Without prediction (disabled, or the server named no movement speed) it is InterpolatedPoses.
    Poses PredictedPoses();
    void SetPrediction(bool enabled) noexcept { predict_ = enabled; }
    [[nodiscard]] bool Predicting() const noexcept { return predict_ && speed_ > 0.0f; }
    [[nodiscard]] const PredictionStats& Prediction() const noexcept { return prediction_; }
    [[nodiscard]] Message Inspect() const;
    [[nodiscard]] Message PublishedApplication() const { return application_; }
    // This player's view of items and inventories: their own containers and those opened for them, kept current by the server
    // (docs/ITEMS_AND_INVENTORY.md). ItemsRevision changes whenever any of it does.
    [[nodiscard]] const items::ItemWorld& Items() const noexcept { return items_; }
    // The server's state of the vegetation copies (felled, harvested...); the viewport skips copies named here.
    [[nodiscard]] const VegetationWorld& Vegetation() const noexcept { return vegetation_; }
    [[nodiscard]] std::uint64_t ItemsRevision() const noexcept { return itemsRevision_; }
    // This player's view of their token accounts (docs/TOKEN_LEDGER.md): read-only, kept current by the server. Totals and
    // the journal are server-side only. LedgerRevision changes whenever any account does.
    [[nodiscard]] const economy::TokenLedger& Ledger() const noexcept { return ledger_; }
    [[nodiscard]] std::uint64_t LedgerRevision() const noexcept { return ledgerRevision_; }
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
    void RequestSynchronization(const char* reason);
    bool Send(Lane lane, const Message& message);
    bool SendRequest(const juce::String& name, const juce::String& target, const Message& arguments);
    void Reject(const juce::String& reason);
    // The own player's position predicted at `now` from the newest authoritative pose and the inputs sent since the one the
    // server acknowledged (horizontal only: falling, jumping and collisions stay the server's).
    [[nodiscard]] std::optional<engine::Vec3> Predict(Clock::time_point now) const;
    void Correct();

    bool ReceiveItems(const Message& message);
    bool ReceiveVegetation(const Message& message);
    bool ReceiveLedger(const Message& message);
    economy::TokenLedger ledger_;
    std::uint64_t ledgerRevision_ = 0;
    items::ItemWorld items_;
    VegetationWorld vegetation_;
    std::uint64_t itemsRevision_ = 0;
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
    Message application_, lastRequest_, vrResult_, vrPlayers_, itemResult_;
    std::int64_t itemSequence_ = 0;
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
    // Prediction: inputs sent and when (bounded), the server's movement speed and acknowledged input, and the correction
    // offset still being blended away.
    struct SentInput { std::int64_t sequence; Input input; Clock::time_point at; };
    static constexpr std::size_t maximumSentInputs = 512;
    std::deque<SentInput> sentInputs_;
    float speed_ = 0.0f, step_ = 0.0f;
    // How fast the server's simulation runs against the wall clock (1 = real time), from the ticks frames carry: a server that
    // falls behind moves its players less per second, and the prediction follows it.
    float pace_ = 1.0f;
    std::int64_t paceTick_ = -1;
    Clock::time_point paceAt_{};
    bool predict_ = true;
    engine::Vec3 correction_{};
    Clock::time_point correctionAt_{};
    std::optional<engine::Vec3> shown_;
    Clock::time_point shownAt_{};
    PredictionStats prediction_;
    // Simulated latency: messages from the server waiting to be handled.
    struct Delayed { Clock::time_point due; Transport::Event::Kind kind; ConnectionId connection; Lane lane; std::string bytes; juce::String detail; };
    std::deque<Delayed> delayed_;
};
} // namespace ce::gameplay
