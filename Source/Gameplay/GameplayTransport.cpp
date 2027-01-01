#include "GameplayTransport.h"
#include "Diagnostics/StartupCost.h"

#include <enet/enet.h>
#if defined(_WIN32)
#include <mswsock.h>
#endif
#include <map>

namespace ce::gameplay
{
namespace
{
bool Initialize()
{
    const diagnostics::StartupCost::Scope startupCost("network setup");
    struct Library {
        bool ok = enet_initialize() == 0;
        ~Library() { if (ok) enet_deinitialize(); }
    };
    static Library library;
    return library.ok;
}

bool Resolve(ENetAddress& address, const juce::String& host, int port)
{
    if (port < 0 || port > 65535 || host.isEmpty()) return false;
    address.port = static_cast<enet_uint16>(port);
    if (host == "*") {
        address.host = ENET_HOST_ANY;
        return true;
    }
    return enet_address_set_host(&address, host.toRawUTF8()) == 0;
}

constexpr enet_uint32 reportedServiceGapMs = 500;

// ENet drops a peer when the oldest unacknowledged packet is older than the maximum, or older than the minimum once its
// retransmission timeout has backed off past limit times the original. On a fast link that second rule fires after about two
// seconds, so it is taken out: a peer is kept for the whole allowance and no longer.
void AllowSilence(ENetPeer* peer, enet_uint32 maximumMs) { enet_peer_timeout(peer, 1u << 20, maximumMs, maximumMs); }

const char* Describe(enet_uint32 reason)
{
    switch (static_cast<CloseReason>(reason)) {
        case CloseReason::leaving: return "leaving";
        case CloseReason::worldClosing: return "world closing";
        case CloseReason::denied: return "denied";
        case CloseReason::clientRejected: return "client rejected the server";
        default: return "unspecified";
    }
}

// ENet resets a peer before it reports the disconnect, so what the link looked like is copied out before each service.
struct Link {
    enet_uint32 lastReceive = 0, oldestUnanswered = 0, roundTrip = 0, variance = 0, maximum = 0, minimum = 0, limit = 0;
    std::size_t inFlight = 0;
};
} // namespace

struct Transport::State {
    ~State() { if (host != nullptr) enet_host_destroy(host); }

    ENetHost* host = nullptr;
    std::map<ENetPeer*, ConnectionId> connections;
    std::map<ENetPeer*, Link> links;
    enet_uint32 lastPump = 0, lastGap = 0, longestGap = 0;
    ConnectionId next = 1;
    Metrics metrics;

    void Configure()
    {
        host->maximumPacketSize = maximumPacketBytes;
        host->maximumWaitingData = maximumPendingBytes;
        host->checksum = enet_crc32;
    }
};

Transport::Transport() : state_(std::make_unique<State>()) {}
Transport::~Transport() = default;

bool Transport::Listen(const juce::String& address, int port, int peers, juce::String& error)
{
    const diagnostics::StartupCost::Scope startupCost("network listen");
    ENetAddress endpoint{};
    if (state_->host != nullptr || !Initialize() || peers < 1 || peers > maximumConnections
        || !Resolve(endpoint, address, port)) {
        error = "Invalid gameplay listener settings.";
        return false;
    }
    state_->host = enet_host_create(&endpoint, static_cast<std::size_t>(peers), 2, 0, 0);
    if (state_->host == nullptr) {
        error = "Could not bind the gameplay UDP listener.";
        return false;
    }
#if defined(_WIN32)
    // One UDP listener serves every peer. Let ENet time out the departing peer
    // without surfacing its ICMP port reset through the shared Winsock socket.
    BOOL reportPortUnreachable = FALSE;
    DWORD bytesReturned = 0;
    if (WSAIoctl(state_->host->socket, SIO_UDP_CONNRESET, &reportPortUnreachable, sizeof(reportPortUnreachable),
                 nullptr, 0, &bytesReturned, nullptr, nullptr) == SOCKET_ERROR) {
        error = "Could not configure gameplay UDP peer isolation (" + juce::String(WSAGetLastError()) + ").";
        enet_host_destroy(state_->host);
        state_->host = nullptr;
        return false;
    }
#endif
    state_->Configure();
    return true;
}

bool Transport::Connect(const juce::String& address, int port, juce::String& error)
{
    const diagnostics::StartupCost::Scope startupCost("network connect");
    ENetAddress endpoint{};
    if (state_->host != nullptr || !Initialize() || port == 0 || address == "*" || !Resolve(endpoint, address, port)) {
        error = "Invalid gameplay destination.";
        return false;
    }
    state_->host = enet_host_create(nullptr, 1, 2, 0, 0);
    if (state_->host != nullptr) {
        state_->Configure();
        if (auto* peer = enet_host_connect(state_->host, &endpoint, 2, 0); peer != nullptr) {
            AllowSilence(peer, defaultSilenceLimitMs);
            return true;
        }
    }
    error = "Could not create a gameplay connection.";
    return false;
}

void Transport::Pump(const Handler& handler)
{
    if (state_->host == nullptr) return;
    const auto started = enet_time_get();
    state_->lastGap = state_->lastPump == 0 ? 0 : started - state_->lastPump;
    state_->lastPump = started;
    if (!state_->connections.empty() && state_->lastGap >= reportedServiceGapMs) {
        state_->longestGap = juce::jmax(state_->longestGap, state_->lastGap);
        juce::Logger::writeToLog("[net] transport was not serviced for " + juce::String(state_->lastGap) + " ms");
    }
    for (int i = 0; i < maximumEventsPerPump; ++i) {
        for (const auto& [peer, id] : state_->connections)
            state_->links[peer] = {peer->lastReceiveTime, peer->earliestTimeout, peer->roundTripTime, peer->roundTripTimeVariance,
                                   peer->timeoutMaximum, peer->timeoutMinimum, peer->timeoutLimit, peer->reliableDataInTransit};
        ENetEvent event{};
        if (enet_host_service(state_->host, &event, 0) <= 0) return;
        switch (event.type) {
            case ENET_EVENT_TYPE_CONNECT: {
                const auto id = state_->next++;
                state_->connections.insert_or_assign(event.peer, id);
                enet_peer_ping_interval(event.peer, 500);
                AllowSilence(event.peer, defaultSilenceLimitMs);
                handler({Event::Kind::connected, id, Lane::control, {}});
                break;
            }
            case ENET_EVENT_TYPE_DISCONNECT: {
                const auto found = state_->connections.find(event.peer);
                if (found != state_->connections.end()) {
                    const auto id = found->second;
                    state_->connections.erase(found);
                    juce::String detail;
                    if (event.data != 0) detail = "closed by the other end: " + juce::String(Describe(event.data));
                    else {
                        const auto link = state_->links[event.peer];
                        const auto now = enet_time_get();
                        detail = "timed out or disconnect acknowledged: silent " + juce::String(now - link.lastReceive)
                            + " ms, unanswered " + juce::String(link.oldestUnanswered == 0 ? 0u : now - link.oldestUnanswered)
                            + " ms, limit " + juce::String(link.maximum) + "/" + juce::String(link.minimum) + "x" + juce::String(link.limit)
                            + ", round trip " + juce::String(link.roundTrip) + "+-" + juce::String(link.variance)
                            + " ms, " + juce::String(static_cast<juce::int64>(link.inFlight)) + " bytes in flight, this end last serviced "
                            + juce::String(state_->lastGap) + " ms before, longest gap " + juce::String(state_->longestGap) + " ms";
                    }
                    state_->links.erase(event.peer);
                    handler({Event::Kind::disconnected, id, Lane::control, {}, detail});
                }
                break;
            }
            case ENET_EVENT_TYPE_RECEIVE: {
                std::unique_ptr<ENetPacket, decltype(&enet_packet_destroy)> packet(event.packet, enet_packet_destroy);
                const auto found = state_->connections.find(event.peer);
                if (found == state_->connections.end() || packet->dataLength > maximumPacketBytes || event.channelID > 1) {
                    ++state_->metrics.droppedPackets;
                    break;
                }
                ++state_->metrics.receivedPackets;
                state_->metrics.receivedBytes += packet->dataLength;
                handler({Event::Kind::message, found->second, event.channelID == 0 ? Lane::control : Lane::state,
                         {reinterpret_cast<const char*>(packet->data), packet->dataLength}});
                break;
            }
            default: break;
        }
    }
    ++state_->metrics.cappedPumps;
}

bool Transport::Send(ConnectionId connection, Lane lane, std::string_view wire)
{
    if (wire.empty() || wire.size() > maximumPacketBytes) return false;
    for (const auto& [peer, id] : state_->connections) {
        if (id != connection) continue;
        if (peer->reliableDataInTransit > maximumPendingBytes) break;
        const auto flags = lane == Lane::control ? ENET_PACKET_FLAG_RELIABLE : ENET_PACKET_FLAG_UNRELIABLE_FRAGMENT;
        auto* packet = enet_packet_create(wire.data(), wire.size(), static_cast<enet_uint32>(flags));
        if (packet == nullptr) break;
        if (enet_peer_send(peer, lane == Lane::control ? 0 : 1, packet) != 0) {
            enet_packet_destroy(packet);
            break;
        }
        ++state_->metrics.sentPackets;
        state_->metrics.sentBytes += wire.size();
        return true;
    }
    ++state_->metrics.droppedPackets;
    return false;
}

void Transport::Disconnect(ConnectionId connection, bool drain, CloseReason reason)
{
    for (auto iter = state_->connections.begin(); iter != state_->connections.end(); ++iter) {
        if (iter->second != connection) continue;
        const auto data = static_cast<enet_uint32>(reason);
        juce::Logger::writeToLog("[net] closing connection " + juce::String(static_cast<juce::int64>(connection)) + ": " + Describe(data));
        if (drain) {
            enet_peer_disconnect_later(iter->first, data);
        } else {
            enet_peer_disconnect_now(iter->first, data);
            state_->connections.erase(iter);
        }
        return;
    }
}

void Transport::SetSilenceLimit(ConnectionId connection, std::uint32_t maximumMs)
{
    for (const auto& [peer, id] : state_->connections)
        if (id == connection) {
            AllowSilence(peer, maximumMs);
            juce::Logger::writeToLog("[net] connection " + juce::String(static_cast<juce::int64>(connection))
                + " silence limit " + juce::String(maximumMs) + " ms");
            return;
        }
}

void Transport::Flush() { if (state_->host != nullptr) enet_host_flush(state_->host); }
int Transport::Port() const { return state_->host == nullptr ? 0 : state_->host->address.port; }
Transport::Metrics Transport::GetMetrics() const { return state_->metrics; }
} // namespace ce::gameplay
