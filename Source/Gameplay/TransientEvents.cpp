#include "WorldSession.h"

#include "Frust/EngineFrustHost.h"

#include <cmath>
#include <cstring>

namespace ce::gameplay
{
namespace
{
const ArgumentLimits eventLimits; // events meet the default request-argument limits
}

// Transient server-to-client events. A server plugin builds one with engine_gameplay_event_begin and the typed add functions,
// then sends it to every player, one player, or the players near a point. The draft is checked against the same limits as a
// request's arguments; delivery is the control lane (reliable, ordered), at most maximumTransientEventsPerTick per client per
// tick. The in-process player's events queue here for its window (TakeLocalEvents).
void WorldSession::BindEvents()
{
    frust_.setEventBindings({
        [this](const std::string& name) {
            if (!Identifier(juce::String(name))) { ++eventsRefused_; eventDraft_.reset(); return false; }
            eventDraft_ = EventDraft{name, {}};
            return true;
        },
        [this](std::int64_t kind, std::int64_t integer, double number, const std::string& text, std::vector<std::uint8_t>&& bytes) {
            if (!eventDraft_ || eventDraft_->arguments.size() >= eventLimits.count) return false;
            auto& arguments = eventDraft_->arguments;
            switch (kind) {
            case 0: arguments.push_back(Argument::Integer(integer)); return true;
            case 1: if (!std::isfinite(number)) return false; arguments.push_back(Argument::Number(number)); return true;
            case 2: arguments.push_back(Argument::Boolean(integer != 0)); return true;
            case 3: arguments.push_back(Argument::Text(text)); return true;
            case 4: {
                std::vector<float> values(bytes.size() / sizeof(float));
                if (!values.empty()) std::memcpy(values.data(), bytes.data(), values.size() * sizeof(float));
                for (const auto v : values) if (!std::isfinite(v)) return false;
                arguments.push_back(Argument::Floats(std::move(values)));
                return true;
            }
            case 5: {
                std::vector<std::int64_t> values(bytes.size() / sizeof(std::int64_t));
                if (!values.empty()) std::memcpy(values.data(), bytes.data(), values.size() * sizeof(std::int64_t));
                arguments.push_back(Argument::Integers(std::move(values)));
                return true;
            }
            default: return false;
            }
        },
        [this](const std::string& audience) {
            const juce::String player(audience);
            return SendEvent([&](const Client& client) { return player.isEmpty() || client.identity.playerId == player; });
        },
        [this](double x, double y, double z, double radius) {
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || !std::isfinite(radius) || radius < 0.0) {
                eventDraft_.reset();
                ++eventsRefused_;
                return false;
            }
            return SendEvent([&](const Client& client) {
                // A player is placed by its body's entity, not by its player id.
                const auto player = players_.find(client.identity.playerId);
                if (player == players_.end()) return false;
                const auto anchor = PlayerAnchor(player->second.entityId);
                if (!anchor) return false;
                const double dx = anchor->x - x, dy = anchor->y - y, dz = anchor->z - z;
                return dx * dx + dy * dy + dz * dz <= radius * radius;
            });
        }
    });
}

bool WorldSession::SendEvent(const std::function<bool(const Client&)>& addressed)
{
    if (!eventDraft_) { ++eventsRefused_; return false; }
    TransientEvent event{0, static_cast<std::int64_t>(world_.CurrentTick()), std::move(eventDraft_->name), std::move(eventDraft_->arguments)};
    eventDraft_.reset();
    // The same structural and size limits a request's arguments meet, checked on the encoded form the client will decode.
    if (!DecodeArguments(EncodeArguments(event.arguments), eventLimits)) { ++eventsRefused_; return false; }
    event.sequence = ++eventSequence_;
    const auto wire = EncodeTransientEvent(event);
    const auto tick = static_cast<std::uint64_t>(world_.CurrentTick());
    bool any = false;
    for (auto& [id, client] : clients_) {
        if (client.identity.playerId.isEmpty() || !addressed(client)) continue;
        if (client.eventTick != tick) { client.eventTick = tick; client.eventsThisTick = 0; }
        if (client.eventsThisTick >= maximumTransientEventsPerTick) { ++eventsDropped_; continue; }
        ++client.eventsThisTick;
        if (id == 0) {
            if (localEvents_.size() >= maximumPendingTransientEvents) { localEvents_.pop_front(); ++eventsDropped_; }
            localEvents_.push_back(event);
        } else if (!Send(id, Lane::control, wire)) {
            ++eventsDropped_;
            continue;
        }
        ++eventsSent_;
        any = true;
    }
    return any;
}

std::vector<TransientEvent> WorldSession::TakeLocalEvents()
{
    std::vector<TransientEvent> out(std::make_move_iterator(localEvents_.begin()), std::make_move_iterator(localEvents_.end()));
    localEvents_.clear();
    return out;
}
} // namespace ce::gameplay
