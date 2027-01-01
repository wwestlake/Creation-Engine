#include "GameplayClient.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace ce::gameplay
{
namespace
{
constexpr auto maximumValue = std::numeric_limits<std::int64_t>::max();

Message Wire(std::int64_t value) { return Message(static_cast<juce::int64>(value)); }

engine::Vec3 Blend(const engine::Vec3& before, const engine::Vec3& after, float amount)
{
    return {std::lerp(before.x, after.x, amount), std::lerp(before.y, after.y, amount), std::lerp(before.z, after.z, amount)};
}
}

GameplayClient::GameplayClient(ClientSettings settings) : settings_(std::move(settings)) {}
GameplayClient::~GameplayClient() { Disconnect(); }

bool GameplayClient::Connect(juce::String& error)
{
    if (!Identifier(settings_.world) || !Identifier(settings_.player) || settings_.secret.getNumBytesAsUTF8() < 24
        || settings_.secret.getNumBytesAsUTF8() > 128) {
        error = "A world, player and valid gameplay credential are required.";
        return false;
    }
    Disconnect();
    transport_ = std::make_unique<Transport>();
    if (!transport_->Connect(settings_.address, settings_.port, error)) {
        transport_.reset();
        return false;
    }
    reason_.clear();
    entity_.clear();
    scene_.clear();
    document_ = {};
    application_ = Object();
    lastRequest_ = Message{};
    vrResult_=Message{}; vrPlayers_=Message{}; vrSequence_=trackingSequence_=vrTick_=0;
    vrTrackingSent_=vrReceived_={}; trackingSent_=false;
    spatialAssembly_.reset();
    cells_.clear();
    lastSpatialParts_ = 0;
    lastKeptCells_ = 0;
    baselinePoses_.clear();
    poses_.clear();
    previous_.clear();
    baseline_ = tick_ = sequence_ = requestSequence_ = resultSequence_ = 0;
    requestAccepted_ = false;
    state_ = State::connecting;
    juce::Logger::writeToLog("[net] connecting to " + settings_.address + ":" + juce::String(settings_.port) + " as " + settings_.player);
#ifdef NDEBUG
    constexpr int kDefaultConnectTimeoutMs = 7000;
#else
    constexpr int kDefaultConnectTimeoutMs = 60000;
#endif
    connectDeadline_ = Clock::now() + std::chrono::milliseconds(settings_.connectTimeoutMs > 0 ? settings_.connectTimeoutMs : kDefaultConnectTimeoutMs);
    return true;
}

void GameplayClient::Disconnect()
{
    if (transport_ && connection_ != 0) {
        if (state_ == State::active || state_ == State::synchronizing)
            Send(Lane::control, Object({{"type", "leave"}}));
        transport_->Flush();
        transport_->Disconnect(connection_, true, CloseReason::leaving);
        transport_->Flush();
    }
    transport_.reset();
    connection_ = 0;
    state_ = State::disconnected;
}

void GameplayClient::Pump()
{
    if (!transport_) return;
    if (settings_.simulatedLatencyMs <= 0) transport_->Pump([this](const auto& event) { Event(event); });
    else {
        const auto due = Clock::now() + std::chrono::milliseconds(settings_.simulatedLatencyMs);
        // The transport's bytes are only valid during its callback: a held message keeps its own copy.
        transport_->Pump([&](const auto& event) {
            if (delayed_.size() < 4096) delayed_.push_back({due, event.kind, event.connection, event.lane, std::string(event.bytes), event.detail});
        });
        while (!delayed_.empty() && delayed_.front().due <= Clock::now()) {
            const auto held = std::move(delayed_.front());
            delayed_.pop_front();
            Event(Transport::Event{held.kind, held.connection, held.lane, held.bytes, held.detail});
        }
    }
    const auto now = Clock::now();
    if (now >= connectDeadline_ && (state_ == State::connecting || state_ == State::synchronizing))
        Reject("The server did not complete admission and synchronization.");
    if (spatialAssembly_ && now >= spatialAssembly_->deadline) {
        spatialAssembly_.reset();
        RequestSynchronization("spatial assembly deadline");
    }
    if (state_ == State::active && !spatialAssembly_ && now - lastFrame_ >= std::chrono::seconds(2))
        RequestSynchronization("no frame for 2 s");
    transport_->Flush();
}

void GameplayClient::Event(const Transport::Event& event)
{
    if (event.kind == Transport::Event::Kind::connected) { connection_ = event.connection; return; }
    if (event.kind == Transport::Event::Kind::disconnected) {
        connection_ = 0;
        juce::Logger::writeToLog("[net] connection closed" + juce::String(state_ == State::rejected ? " after rejection" : "") + "; " + event.detail);
        if (state_ != State::rejected) {
            state_ = State::disconnected;
            if (reason_.isEmpty()) reason_ = "The gameplay connection closed.";
        }
        return;
    }
    if (state_ == State::rejected) return;
    const auto decoded = Decode(event.bytes);
    if (!decoded) { Reject("Invalid server message."); return; }
    Receive(event.lane, *decoded);
}

void GameplayClient::Receive(Lane lane, const Message& message)
{
    const auto type = Get(message, "type").toString();
    if (lane == Lane::control) {
        if (type == "rejected") { Reject(Get(message, "reason").toString()); return; }
        if (type == "closing") { reason_ = "The world shut down."; return; }
        if (type == "challenge" && state_ == State::connecting) {
            const auto challenge = Text(Get(message, "challenge"), 64);
            if (!challenge || !Identifier(*challenge) || Get(message, "world").toString() != settings_.world
                || !Integer(Get(message, "version"), protocolVersion, protocolVersion)) {
                Reject("The server world or protocol did not match.");
                return;
            }
            if (settings_.game && !settings_.game.Matches(Get(message,"game"))) {
                // Names the patch or mod that differs (missing here = the server has it), before anything is exchanged.
                Reject("The server's game content does not match this client. "+settings_.game.Mismatch(Get(message,"game")));
                return;
            }
            juce::Logger::writeToLog("[net] challenge received; proving identity as " + settings_.player);
            auto hello=Object({{"type","hello"},{"version",protocolVersion},{"player",settings_.player},
                {"proof",MakeProof(settings_.secret,*challenge,settings_.world,settings_.player)}});
            if (settings_.game) Put(hello,"game",settings_.game.Encode());
            Send(Lane::control,hello);
            return;
        }
        if (type == "welcome" && state_ == State::connecting) {
            if (Get(message, "player").toString() != settings_.player || Get(message, "world").toString() != settings_.world
                || !Integer(Get(message, "version"), protocolVersion, protocolVersion)) {
                Reject("The server confirmed an unexpected identity.");
                return;
            }
            // The server names how fast its players walk, which is what the client needs to predict its own movement.
            const auto speed = Number(Get(message, "speed"), 1000.0);
            speed_ = speed && *speed > 0.0 ? static_cast<float>(*speed) : 0.0f;
            const auto step = Number(Get(message, "step"), 1.0);
            step_ = step && *step > 0.0 ? static_cast<float>(*step) : 0.0f;
            state_ = State::synchronizing;
            juce::Logger::writeToLog("[net] authenticated: server welcomed player " + settings_.player + " in world " + settings_.world);
            return;
        }
        if (type.startsWith("spatial_") && (state_ == State::synchronizing || state_ == State::active)) {
            if (!ReceiveSpatial(message)) Reject("Invalid spatial gameplay synchronization.");
            return;
        }
        if (type == "keyframe" && (state_ == State::synchronizing || state_ == State::active)) {
            if (!Synchronize(message)) Reject("Invalid authoritative world snapshot.");
            return;
        }
        if (type=="vr_result" && state_==State::active) {
            if (ExactFields(message,{"type","seq","ok","target","action","hand"}) ||
                ExactFields(message,{"type","seq","ok","target"})) {
                const auto seq=Integer(Get(message,"seq"),1,vrSequence_);
                if (seq && Get(message,"ok").isBool()) vrResult_=message;
            }
            return;
        }
        if (type == "result" && state_ == State::active) {
            const auto seq = Integer(Get(message, "seq"), 1, requestSequence_);
            const auto ok = Get(message, "ok");
            if (seq && *seq > resultSequence_ && ok.isBool()) {
                resultSequence_ = *seq;
                requestAccepted_ = static_cast<bool>(ok);
            }
            return;
        }
        if (type == "event" && (state_ == State::synchronizing || state_ == State::active)) {
            auto event = DecodeTransientEvent(message);
            if (!event || event->sequence <= eventSequence_) { Reject("Malformed transient event."); return; }
            eventSequence_ = event->sequence;
            ++eventsReceived_;
            if (events_.size() >= maximumPendingTransientEvents) { events_.pop_front(); ++eventsDropped_; }
            events_.push_back(std::move(*event));
            return;
        }
        if (type == "item_result" && state_ == State::active) {
            if (ExactFields(message, {"type", "seq", "ok", "item", "error"}) && Get(message, "ok").isBool()
                && Integer(Get(message, "seq"), 1, itemSequence_))
                itemResult_ = message;
            return;
        }
        if (type == "vegetation" && (state_ == State::synchronizing || state_ == State::active)) {
            if (!ReceiveVegetation(message)) Reject("Malformed vegetation message.");
            return;
        }
        if (type == "items" && (state_ == State::synchronizing || state_ == State::active)) {
            if (!ReceiveItems(message)) Reject("Malformed items message.");
            return;
        }
        if (type == "ledger" && (state_ == State::synchronizing || state_ == State::active)) {
            if (!ReceiveLedger(message)) Reject("Malformed ledger message.");
            return;
        }
        Reject("Unexpected reliable gameplay message.");
        return;
    }
    if (type=="vr_players" && state_==State::active && ExactFields(message,{"type","tick","players"})) {
        const auto tick=Integer(Get(message,"tick"),vrTick_+1,maximumValue);
        const auto rows=Get(message,"players");
        if (tick && rows.isArray() && rows.getArray()->size()<=maximumConnections) {
            juce::Array<Message> completed;
            for (const auto& row : *rows.getArray()) {
                const auto entity=Get(row,"entity").toString();
                engine::vr::Tracking tracking;
                if (Identifier(entity,128) && poses_.contains(entity) && DecodeTracking(Get(row,"tracking"),tracking))
                    completed.add(row);
            }
            vrPlayers_=Message(completed);
            vrTick_=*tick;
            vrReceived_=Clock::now();
        }
        return;
    }
    if (type == "frame" && state_ == State::active && !Update(message))
        RequestSynchronization("frame update refused");
}

bool GameplayClient::Synchronize(const Message& message, std::size_t limit)
{
    // A conventional keyframe also carries `ack` (the newest input applied); a spatial synchronization does not.
    const bool acknowledges = ExactFields(message, {"type", "base", "tick", "scene", "entity", "origin", "document", "poses", "application", "ack"});
    if (!acknowledges && !ExactFields(message, {"type", "base", "tick", "scene", "entity", "origin", "document", "poses", "application"}))
        return false;
    const auto acknowledged = acknowledges ? Integer(Get(message, "ack"), 0, maximumValue) : std::optional<std::int64_t>(0);
    if (!acknowledged) return false;
    engine::DVec3 origin;
    if (!DecodeOrigin(Get(message, "origin"), origin)) return false;
    const auto base = Integer(Get(message, "base"), 1, maximumValue);
    const auto tick = Integer(Get(message, "tick"), 0, maximumValue);
    const auto entity = Text(Get(message, "entity"), 128, true), scene = Text(Get(message, "scene"), 128, true);
    const auto xml = Text(Get(message, "document"), static_cast<int>(limit));
    if (!base || !tick || !entity || !scene || !xml || (*entity != "" && !Identifier(*entity, 128))) return false;
    if (*base <= baseline_) return true;
    Poses observed;
    if (!DecodePoses(Get(message, "poses"), observed) || (entity->isNotEmpty() && !observed.contains(*entity))) return false;
    // The gameplay serializer emits shallow XML with bounded object counts.
    // Reject doctypes and excessively large tag counts before parsing it.
    if (xml->containsIgnoreCase("<!DOCTYPE") || xml->containsIgnoreCase("<!ENTITY")
        || xml->retainCharacters("<").length() > 64000) return false;
    const auto document = juce::ValueTree::fromXml(*xml);
    if (!document.hasType("CreationEngineScene") || !ReadApplication(Get(message, "application"))) return false;
    const auto previousScene = scene_;
    scene_ = *scene;
    entity_ = *entity;
    origin_ = origin;
    document_ = document;
    baseline_ = *base;
    tick_ = *tick;
    baselinePoses_ = observed;
    previous_ = observed;
    poses_ = std::move(observed);
    lastFrame_ = Clock::now();
    if (state_ != State::active || scene_ != previousScene)
        juce::Logger::writeToLog("[net] authoritative world state received: scene " + scene_ + ", controlled entity "
            + (entity_.isEmpty() ? juce::String("(pending)") : entity_) + ", " + juce::String(static_cast<int>(poses_.size())) + " poses");
    state_ = State::active;
    if (*acknowledged > prediction_.acknowledged) prediction_.acknowledged = *acknowledged;
    while (!sentInputs_.empty() && sentInputs_.front().sequence < prediction_.acknowledged) sentInputs_.pop_front();
    if (entity_.isEmpty() || *entity != entity_) shown_.reset();
    Correct();
    return true;
}

bool GameplayClient::Update(const Message& message)
{
    if (!ExactFields(message, {"type", "base", "tick", "poses", "application", "ack"})) return false;
    const auto acknowledged = Integer(Get(message, "ack"), 0, maximumValue);
    if (!acknowledged) return false;
    const auto base = Integer(Get(message, "base"), 1, maximumValue);
    const auto tick = Integer(Get(message, "tick"), 0, maximumValue);
    if (!base || !tick) return false;
    if (*base != baseline_ || *tick <= tick_) return *base <= baseline_;
    Poses changed;
    if (!DecodePoses(Get(message, "poses"), changed)) return false;
    auto latest = baselinePoses_;
    for (const auto& [entity, pose] : changed) {
        const auto found = latest.find(entity);
        if (found == latest.end()) return false;
        found->second = pose;
    }
    if (!ReadApplication(Get(message, "application"))) return false;
    previous_ = InterpolatedPoses();
    poses_ = std::move(latest);
    tick_ = *tick;
    lastFrame_ = Clock::now();
    if (*acknowledged > prediction_.acknowledged) prediction_.acknowledged = *acknowledged;
    while (!sentInputs_.empty() && sentInputs_.front().sequence < prediction_.acknowledged) sentInputs_.pop_front();
    if (step_ > 0.0f) {
        if (paceTick_ < 0 || *tick < paceTick_) { paceTick_ = *tick; paceAt_ = lastFrame_; }
        const auto wall = std::chrono::duration<float>(lastFrame_ - paceAt_).count();
        if (wall >= 0.5f) {
            const auto measured = std::clamp(static_cast<float>(*tick - paceTick_) * step_ / wall, 0.0f, 1.25f);
            pace_ += 0.5f * (measured - pace_);
            prediction_.pace = pace_;
            paceTick_ = *tick;
            paceAt_ = lastFrame_;
        }
    }
    Correct();
    return true;
}

std::optional<engine::Vec3> GameplayClient::Predict(Clock::time_point now) const
{
    const auto own = poses_.find(entity_);
    if (own == poses_.end()) return std::nullopt;
    auto position = own->second.position;
    // Inputs the server has not applied yet, each held from when it was sent until the next one (or now), at the server's
    // speed, normalised the way the server normalises them.
    for (std::size_t i = 0; i < sentInputs_.size(); ++i) {
        const auto& sent = sentInputs_[i];
        if (sent.sequence <= prediction_.acknowledged) continue;
        const auto until = i + 1 < sentInputs_.size() ? sentInputs_[i + 1].at : now;
        const auto held = std::chrono::duration<float>(until - sent.at).count();
        if (held <= 0.0f) continue;
        const float length = std::max(1000.0f, std::hypot(static_cast<float>(sent.input.x), static_cast<float>(sent.input.z)));
        position.x += speed_ * pace_ * static_cast<float>(sent.input.x) / length * held;
        position.z += speed_ * pace_ * static_cast<float>(sent.input.z) / length * held;
    }
    return position;
}

void GameplayClient::Correct()
{
    if (!Predicting() || !shown_) return;
    const auto now = Clock::now();
    // Measured where the new authoritative pose puts the player at the moment the shown pose was drawn.
    const auto predicted = Predict(shownAt_);
    if (!predicted) return;
    // What was on screen minus where the new authoritative pose puts the player: blended away over a few frames, unless it is
    // so large (a teleport, a respawn) that blending would look worse than a cut.
    const engine::Vec3 error{shown_->x - predicted->x, shown_->y - predicted->y, shown_->z - predicted->z};
    const double size = std::sqrt(static_cast<double>(error.x * error.x + error.y * error.y + error.z * error.z));
    ++prediction_.corrections;
    prediction_.lastCorrection = size;
    prediction_.maxCorrection = std::max(prediction_.maxCorrection, size);
    prediction_.totalCorrection += size;
    if (size > 3.0) { ++prediction_.snaps; correction_ = {}; shown_.reset(); }
    else correction_ = error;
    correctionAt_ = now;
}

Poses GameplayClient::PredictedPoses()
{
    auto poses = InterpolatedPoses();
    prediction_.unacknowledged = static_cast<std::size_t>(std::count_if(sentInputs_.begin(), sentInputs_.end(),
        [&](const auto& sent) { return sent.sequence > prediction_.acknowledged; }));
    const auto own = poses.find(entity_);
    if (!Predicting() || own == poses.end()) { shown_.reset(); return poses; }
    const auto now = Clock::now();
    const auto predicted = Predict(now);
    if (!predicted) return poses;
    // The correction decays with a 0.1 s time constant: most of an error is gone within a quarter of a second.
    const auto fade = std::exp(-10.0f * std::chrono::duration<float>(now - correctionAt_).count());
    engine::Vec3 shown{predicted->x + correction_.x * fade, own->second.position.y, predicted->z + correction_.z * fade};
    if (shown_) {
        const double dx = shown.x - shown_->x, dy = shown.y - shown_->y, dz = shown.z - shown_->z;
        prediction_.maxFrameStep = std::max(prediction_.maxFrameStep, std::sqrt(dx * dx + dy * dy + dz * dz));
    }
    shown_ = shown;
    shownAt_ = now;
    own->second.position = shown;
    return poses;
}

bool GameplayClient::ReadApplication(const Message& value)
{
    const auto* object = value.getDynamicObject();
    if (object == nullptr || object->getProperties().size() > 128) return false;
    for (const auto& field : object->getProperties()) {
        if (!Identifier(field.name.toString())) return false;
        if (field.value.isInt() || field.value.isInt64()) continue;
        if (field.value.isString()) {
            if (field.value.toString().getNumBytesAsUTF8() > 512) return false;
            continue;
        }
        // A published float or exact 64-bit integer array: a few hundred finite numbers or i64 values.
        const auto* list = field.value.getArray();
        if (list == nullptr || list->size() > 256) return false;
        for (const auto& element : *list) {
            if (element.isInt() || element.isInt64()) continue;
            if (!element.isDouble() || !std::isfinite(static_cast<double>(element))) return false;
        }
    }
    application_ = value;
    return true;
}

void GameplayClient::RequestSynchronization(const char* reason)
{
    const auto now = Clock::now();
    if (now - lastResync_ < std::chrono::seconds(2)) return;
    lastResync_ = now;
    juce::Logger::writeToLog(juce::String("[net] requesting a full synchronization: ") + reason);
    Send(Lane::control, Object({{"type", "resync"}}));
}

bool GameplayClient::Submit(Input input)
{
    if (state_ != State::active || sequence_ >= std::numeric_limits<std::int32_t>::max()) return false;
    if (!Send(Lane::state, Object({{"type", "input"}, {"seq", Wire(++sequence_)}, {"base", Wire(baseline_)}, {"x", input.x}, {"z", input.z}, {"jump", input.jump}})))
        return false;
    sentInputs_.push_back({sequence_, input, Clock::now()});
    while (sentInputs_.size() > maximumSentInputs) sentInputs_.pop_front();
    return true;
}

bool GameplayClient::Request(const juce::String& name, const juce::String& target, const Arguments& arguments)
{
    if (state_ != State::active || requestSequence_ >= std::numeric_limits<std::int32_t>::max()
        || !Identifier(name) || !Identifier(target, 128)) return false;
    Message encoded;
    if (!arguments.empty()) {
        // Refuse here what the server would refuse. The server's own limits may be tighter and remain authoritative.
        encoded = EncodeArguments(arguments);
        if (!DecodeArguments(encoded, ArgumentLimits{})) return false;
    }
    return SendRequest(name, target, encoded);
}

bool GameplayClient::RequestUnchecked(const juce::String& name, const juce::String& target, const Message& arguments)
{
    return state_ == State::active && requestSequence_ < std::numeric_limits<std::int32_t>::max()
        && SendRequest(name, target, arguments);
}

bool GameplayClient::SendRequest(const juce::String& name, const juce::String& target, const Message& arguments)
{
    lastRequest_ = Object({{"type", "request"}, {"seq", Wire(++requestSequence_)}, {"name", name}, {"target", target}});
    if (!arguments.isVoid()) Put(lastRequest_, "args", arguments);
    return Send(Lane::control, lastRequest_);
}

bool GameplayClient::SubmitTracking(const engine::vr::Tracking& tracking)
{
    const auto now=Clock::now();
    if (state_!=State::active || (!tracking.headValid && !trackingSent_)
        || (tracking.headValid && now-vrTrackingSent_<std::chrono::milliseconds(62))) return false;
    vrTrackingSent_=now;
    trackingSent_=tracking.headValid;
    return Send(Lane::state,Object({{"type","vr_pose"},{"seq",Wire(++trackingSequence_)},{"tracking",EncodeTracking(tracking)}}));
}
bool GameplayClient::RequestVr(engine::vr::Command command,int hand,const engine::vr::Tracking& pose,const juce::String& name)
{
    return state_==State::active && hand>=0 && hand<=1
        && Send(Lane::control,Object({{"type","vr_request"},{"seq",Wire(++vrSequence_)},
            {"action",CommandName(command)},{"hand",hand},{"name",name},{"tracking",EncodeTracking(pose)}}));
}
bool GameplayClient::RequestItem(const items::ItemRequest& request)
{
    return state_ == State::active && request.item > 0 && itemSequence_ < std::numeric_limits<std::int32_t>::max()
        && Send(Lane::control, Object({{"type", "item_request"}, {"seq", Wire(++itemSequence_)},
            {"action", request.kind == items::ItemRequest::Kind::drop ? "drop" : "move"}, {"item", juce::String(request.item)},
            {"qty", request.quantity}, {"container", request.to.container}, {"slot", request.to.slot}, {"hand", request.hand}}));
}

Message GameplayClient::ObservedVrPlayers() const
{
    return Clock::now()-vrReceived_<std::chrono::milliseconds(500) ? vrPlayers_ : Message(juce::Array<Message>{});
}

bool GameplayClient::RetryLastRequest()
{
    return state_ == State::active && !lastRequest_.isVoid() && Send(Lane::control, lastRequest_);
}

bool GameplayClient::Send(Lane lane, const Message& message)
{
    return transport_ && connection_ != 0 && transport_->Send(connection_, lane, Encode(message));
}

void GameplayClient::Reject(const juce::String& reason)
{
    reason_ = reason;
    juce::Logger::writeToLog("[net] rejected or protocol error: " + reason);
    state_ = State::rejected;
    if (transport_ && connection_ != 0) transport_->Disconnect(connection_, true, CloseReason::clientRejected);
}

Poses GameplayClient::InterpolatedPoses() const
{
    const auto elapsed = std::chrono::duration<float>(Clock::now() - lastFrame_).count();
    const auto amount = std::clamp(elapsed * 15.0f, 0.0f, 1.0f);
    auto result = poses_;
    for (auto& [id, pose] : result) {
        const auto before = previous_.find(id);
        if (before == previous_.end()) continue;
        pose.position = Blend(before->second.position, pose.position, amount);
        pose.rotation = Blend(before->second.rotation, pose.rotation, amount);
    }
    return result;
}

Message GameplayClient::Inspect() const
{
    juce::Array<Message> surfaces;
    for (const auto entity : document_.getChildWithName("Entities")) {
        if (const auto geometry = entity.getChildWithName("GeneratedSurface"); geometry.isValid())
            surfaces.add(Object({{"entity", entity.getProperty("instanceId")}, {"name", entity.getProperty("name")},
                {"bytes", static_cast<juce::int64>(geometry.getProperty("bytes").toString().getNumBytesAsUTF8())}}));
    }
    static constexpr const char* states[]{"disconnected", "connecting", "synchronizing", "active", "rejected"};
    return Object({{"state", states[static_cast<int>(state_)]}, {"reason", reason_}, {"player", settings_.player},
        {"world", settings_.world}, {"scene", scene_}, {"entity", entity_}, {"base", Wire(baseline_)},
        {"tick", Wire(tick_)}, {"origin", EncodeOrigin(origin_)}, {"poses", EncodePoses(poses_)}, {"application", application_}, {"resultSeq", Wire(resultSequence_)},
        {"resultOk", requestAccepted_},{"vrResult",vrResult_},{"vrPlayers",ObservedVrPlayers()}, {"eventsReceived", Wire(static_cast<std::int64_t>(eventsReceived_))}, {"eventsDropped", Wire(static_cast<std::int64_t>(eventsDropped_))}, {"spatialParts", lastSpatialParts_}, {"keptCells", lastKeptCells_}, {"surfaces", Message(std::move(surfaces))},
        {"prediction", Object({{"enabled", Predicting()}, {"speed", static_cast<double>(speed_)}, {"pace", prediction_.pace},
            {"latencyMs", settings_.simulatedLatencyMs}, {"corrections", Wire(static_cast<std::int64_t>(prediction_.corrections))},
            {"snaps", Wire(static_cast<std::int64_t>(prediction_.snaps))}, {"lastCorrection", prediction_.lastCorrection},
            {"maxCorrection", prediction_.maxCorrection},
            {"meanCorrection", prediction_.corrections == 0 ? 0.0 : prediction_.totalCorrection / static_cast<double>(prediction_.corrections)},
            {"maxFrameStep", prediction_.maxFrameStep}, {"acknowledged", Wire(prediction_.acknowledged)},
            {"unacknowledged", static_cast<int>(prediction_.unacknowledged)}, {"sentInputs", static_cast<int>(sentInputs_.size())}})}});
}
bool GameplayClient::ReceiveVegetation(const Message& message)
{
    if (!ExactFields(message, {"type", "entity", "fingerprint", "count", "revision", "full", "changes"})) return false;
    const auto delta = VegetationWorld::FromWire(message);
    return delta && vegetation_.Apply(*delta);
}

bool GameplayClient::ReceiveItems(const Message& message)
{
    if (!ExactFields(message, {"type", "containers", "removed", "definitions", "sockets"})) return false;
    const auto* containers = Get(message, "containers").getArray();
    const auto* removed = Get(message, "removed").getArray();
    const auto* definitions = Get(message, "definitions").getArray();
    const auto* sockets = Get(message, "sockets").getArray();
    if (!containers || !removed || !definitions || !sockets || containers->size() > 4096 || removed->size() > 4096
        || definitions->size() > 4096 || sockets->size() > 128) return false;
    juce::String error;
    for (const auto& socket : *sockets)
        if (!items_.DefineSocket(socket, error)) return false;
    for (const auto& definition : *definitions)
        if (!items_.Define(definition, error)) return false;
    for (const auto& container : *removed) items_.RemoveContainer(container.toString());
    for (const auto& entry : *containers) {
        const auto id = Get(entry, "id").toString();
        if (id.isEmpty() || id.length() > 200 || !id.containsOnly("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.:{}")) return false;
        if (!items_.ApplyContainerDocument(id, Get(entry, "doc"), error)) return false;
    }
    items_.TakeDirty();
    ++itemsRevision_;
    return true;
}

bool GameplayClient::ReceiveLedger(const Message& message)
{
    if (!ExactFields(message, {"type", "accounts", "removed"})) return false;
    const auto* accounts = Get(message, "accounts").getArray();
    const auto* removed = Get(message, "removed").getArray();
    if (!accounts || !removed || accounts->size() > 4096 || removed->size() > 4096) return false;
    juce::String error;
    for (const auto& account : *removed) ledger_.RemoveAccount(account.toString().toStdString());
    for (const auto& entry : *accounts) {
        const auto id = Get(entry, "id").toString().toStdString();
        if (!economy::TokenLedger::ValidId(id) || !ledger_.ApplyAccountDocument(id, Get(entry, "doc"), error)) return false;
    }
    (void)ledger_.TakeDirty();
    ++ledgerRevision_;
    return true;
}
} // namespace ce::gameplay
