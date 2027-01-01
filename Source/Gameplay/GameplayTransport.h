#pragma once

#include "GameplayProtocol.h"
#include <functional>
#include <memory>

namespace ce::gameplay
{
using ConnectionId = std::uint64_t;
enum class Lane { control, state };
// How long either end keeps a silent peer in ordinary play.
constexpr std::uint32_t defaultSilenceLimitMs = 6000;
// Carried to the other end with a deliberate disconnect, so that a connection which ends without one is known to have timed out.
enum class CloseReason : std::uint32_t { leaving = 1, worldClosing, denied, clientRejected, unspecified };

class Transport final
{
public:
    struct Event {
        enum class Kind { connected, disconnected, message };
        Kind kind;
        ConnectionId connection;
        Lane lane = Lane::control;
        std::string_view bytes;
        juce::String detail{}; // disconnected only: who ended the connection, or the link's state when it timed out
    };
    struct Metrics {
        std::uint64_t receivedPackets = 0, sentPackets = 0, receivedBytes = 0, sentBytes = 0;
        std::uint64_t droppedPackets = 0, cappedPumps = 0;
    };
    using Handler = std::function<void(const Event&)>;

    Transport();
    ~Transport();
    bool Listen(const juce::String& address, int port, int peers, juce::String& error);
    bool Connect(const juce::String& address, int port, juce::String& error);
    void Pump(const Handler& handler);
    bool Send(ConnectionId connection, Lane lane, std::string_view wire);
    void Disconnect(ConnectionId connection, bool drain = true, CloseReason reason = CloseReason::unspecified);
    // How long a silent peer is kept before it is dropped. A client loading a large scene on its message thread cannot service the
    // transport for that long, so the server lengthens it across a scene change and restores the default afterwards.
    void SetSilenceLimit(ConnectionId connection, std::uint32_t maximumMs);
    void Flush();
    [[nodiscard]] int Port() const;
    [[nodiscard]] Metrics GetMetrics() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace ce::gameplay
