#include "Items/Equipment.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <utility>

namespace ce::items
{
namespace
{
V3 Add(V3 a, V3 b) { return { a[0] + b[0], a[1] + b[1], a[2] + b[2] }; }
V3 Sub(V3 a, V3 b) { return { a[0] - b[0], a[1] - b[1], a[2] - b[2] }; }
V3 Scale(V3 a, float s) { return { a[0] * s, a[1] * s, a[2] * s }; }
float Length(V3 a) { return std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); }
Quat Conjugate(Quat q) { return { -q.x, -q.y, -q.z, q.w }; }
Quat Normalise(Quat q)
{
    const float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    return n > 1e-8f ? Quat{ q.x / n, q.y / n, q.z / n, q.w / n } : Quat{};
}
constexpr float degrees = 3.14159265358979f / 180.0f;
} // namespace

Quat Multiply(Quat a, Quat b)
{
    return { a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
             a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
             a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
             a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
}

V3 Rotate(Quat q, V3 v)
{
    const Quat p{ v[0], v[1], v[2], 0.0f };
    const auto r = Multiply(Multiply(q, p), Conjugate(q));
    return { r.x, r.y, r.z };
}

Quat FromEuler(V3 r)
{
    // X first, then Y, then Z: q = qz * qy * qx (the physics engine's convention).
    const Quat qx{ std::sin(r[0] * 0.5f), 0, 0, std::cos(r[0] * 0.5f) };
    const Quat qy{ 0, std::sin(r[1] * 0.5f), 0, std::cos(r[1] * 0.5f) };
    const Quat qz{ 0, 0, std::sin(r[2] * 0.5f), std::cos(r[2] * 0.5f) };
    return Normalise(Multiply(qz, Multiply(qy, qx)));
}

V3 ToEuler(Quat q)
{
    q = Normalise(q);
    const float sinrCosp = 2.0f * (q.w * q.x + q.y * q.z);
    const float cosrCosp = 1.0f - 2.0f * (q.x * q.x + q.y * q.y);
    const float sinp = std::clamp(2.0f * (q.w * q.y - q.z * q.x), -1.0f, 1.0f);
    const float sinyCosp = 2.0f * (q.w * q.z + q.x * q.y);
    const float cosyCosp = 1.0f - 2.0f * (q.y * q.y + q.z * q.z);
    return { std::atan2(sinrCosp, cosrCosp), std::asin(sinp), std::atan2(sinyCosp, cosyCosp) };
}

Quat FromAxes(V3 x, V3 y, V3 z)
{
    // Rotation matrix with columns x, y, z.
    const float m00 = x[0], m10 = x[1], m20 = x[2], m01 = y[0], m11 = y[1], m21 = y[2], m02 = z[0], m12 = z[1], m22 = z[2];
    const float trace = m00 + m11 + m22;
    Quat q;
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q = { (m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s, 0.25f * s };
    } else if (m00 > m11 && m00 > m22) {
        const float s = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
        q = { 0.25f * s, (m01 + m10) / s, (m02 + m20) / s, (m21 - m12) / s };
    } else if (m11 > m22) {
        const float s = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
        q = { (m01 + m10) / s, 0.25f * s, (m12 + m21) / s, (m02 - m20) / s };
    } else {
        const float s = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
        q = { (m02 + m20) / s, (m12 + m21) / s, 0.25f * s, (m10 - m01) / s };
    }
    return Normalise(q);
}

Quat FromDegrees(const std::array<float, 3>& d) { return FromEuler({ d[0] * degrees, d[1] * degrees, d[2] * degrees }); }

Pose Compose(const Pose& parent, const Pose& local)
{
    return { Add(parent.position, Rotate(parent.rotation, local.position)), Normalise(Multiply(parent.rotation, local.rotation)) };
}

Pose Local(const Offset& offset) { return { offset.position, FromDegrees(offset.rotation) }; }

Pose SocketPose(const Socket& socket, const Pose& jointFrame)
{
    return Compose(jointFrame, { socket.offset, FromDegrees(socket.rotation) });
}

V3 ReachPoint(const Socket& socket, const Pose& socketPose)
{
    // The reach offset is in the frame the socket was placed in, without the socket's own rotation.
    const auto unrotate = Conjugate(FromDegrees(socket.rotation));
    return Add(socketPose.position, Rotate(Multiply(socketPose.rotation, unrotate), socket.reachOffset));
}

Pose EstimatedLocalPose(const Socket& socket, float height)
{
    // The body frame is the root's own frame. A hand socket's estimate assumes the hand hangs ahead, palm down.
    return { Scale(socket.estimate, height), FromDegrees(socket.rotation) };
}

Offset ItemOffset(const Definition& definition, bool held) { return ParseOffset(held ? definition.grip : definition.stow); }

juce::String HandSlot(const ItemWorld& world, const juce::String& container, int hand)
{
    const auto* spec = world.Spec(container);
    if (spec == nullptr || hand < 0 || hand > 1) return {};
    const juce::String wanted = hand == 0 ? "hand_l" : "hand_r";
    std::vector<const Slot*> heldSlots;
    for (const auto& slot : spec->slots) {
        if (slot.role != "held") continue;
        if (slot.socket == wanted) return slot.name;
        if (slot.socket != "hand_l" && slot.socket != "hand_r") heldSlots.push_back(&slot);
    }
    const std::size_t index = hand == 1 ? 0 : 1;
    return index < heldSlots.size() ? heldSlots[index]->name : juce::String{};
}

ItemId HeldItem(const ItemWorld& world, const juce::String& container, int hand)
{
    const auto slot = HandSlot(world, container, hand);
    if (slot.isEmpty()) return 0;
    const auto in = world.InSlot(container, slot);
    return in.empty() ? 0 : in.front();
}

std::vector<ReachableSlot> ReachableSlots(const ItemWorld& world, const juce::String& container,
                                          const std::function<std::optional<Pose>(const Socket&)>& place)
{
    std::vector<ReachableSlot> out;
    // The character's own worn slots, then the worn slots of the items it wears (a sheath on a belt), breadth first.
    std::vector<juce::String> containers{ container };
    for (std::size_t c = 0; c < containers.size() && c < 32; ++c) {
        const auto* spec = world.Spec(containers[c]);
        if (spec == nullptr) continue;
        for (const auto& slot : spec->slots) {
            if (slot.role != "equipped") continue;
            const auto inSlot = world.InSlot(containers[c], slot.name);
            const ItemId occupant = inSlot.empty() ? 0 : inSlot.front();
            if (occupant != 0)
                if (const auto* item = world.Find(occupant); item != nullptr)
                    if (const auto* d = world.FindDefinition(item->definition); d != nullptr && d->container)
                        containers.push_back(ItemWorld::ItemContainer(occupant));
            juce::String socketName = slot.socket;
            if (socketName.isEmpty() && occupant != 0)
                if (const auto* item = world.Find(occupant))
                    if (const auto* d = world.FindDefinition(item->definition)) socketName = d->socket;
            const auto* socket = world.FindSocket(socketName);
            if (socket == nullptr || socket->reach <= 0.0f) continue;
            const auto pose = place(*socket);
            if (!pose) continue;
            out.push_back({ { containers[c], slot.name }, ReachPoint(*socket, *pose), socket->reach, socket->hand, occupant });
        }
    }
    return out;
}

std::vector<ItemRequest> HandEquipment::Update(const std::array<HandInput, 2>& hands, const std::vector<ReachableSlot>& slots,
                                               const std::array<ItemId, 2>& held, const std::array<Location, 2>& handSlots,
                                               const std::function<bool(ItemId, const Location&)>& accepts)
{
    std::vector<ItemRequest> requests;
    for (int h = 0; h < 2; ++h) {
        auto& state = state_[static_cast<std::size_t>(h)];
        const auto& input = hands[static_cast<std::size_t>(h)];
        const ItemId holding = held[static_cast<std::size_t>(h)];
        state.holding = holding != 0;
        const bool wasGripped = state.gripped;
        if (!state.gripped && input.grip >= settings_.press) state.gripped = true;
        else if (state.gripped && input.grip <= settings_.release) state.gripped = false;
        if (!input.tracked) {
            // Keep the grip state, never start or finish a transfer, and drop the candidate.
            state.candidate = {};
            continue;
        }

        // Candidate: an occupied slot for an empty hand, an empty slot that takes the item for a full one.
        const ReachableSlot* best = nullptr;
        float bestDistance = std::numeric_limits<float>::max();
        for (const auto& slot : slots) {
            if (slot.hand >= 0 && slot.hand != h) continue;
            if (holding == 0 ? slot.occupant == 0 : (slot.occupant != 0 || !accepts(holding, slot.at))) continue;
            const float distance = Length(Sub(input.position, slot.point));
            const float limit = slot.radius + (slot.at == state.candidate ? settings_.margin : 0.0f);
            if (distance > limit) continue;
            // The current candidate wins ties, so overlapping slots do not flicker.
            const float score = distance - (slot.at == state.candidate ? settings_.margin : 0.0f);
            if (score < bestDistance) { bestDistance = score; best = &slot; }
        }
        const Location candidate = best != nullptr ? best->at : Location{};
        if (candidate.container.isNotEmpty() && !(candidate == state.candidate)) state.pulse = true;
        state.candidate = candidate;

        const auto& hand = handSlots[static_cast<std::size_t>(h)];
        if (!wasGripped && state.gripped && holding == 0 && best != nullptr && hand.container.isNotEmpty()) {
            requests.push_back({ ItemRequest::Kind::move, best->occupant, 0, hand, h });
            state.candidate = {};
        } else if (wasGripped && !state.gripped && holding != 0) {
            if (best != nullptr) requests.push_back({ ItemRequest::Kind::move, holding, 0, best->at, h });
            else requests.push_back({ ItemRequest::Kind::drop, holding, 0, {}, h });
            state.candidate = {};
        }
    }
    return requests;
}

namespace
{
// The character's own worn slots, then the worn slots of the items it wears (a sheath on a belt), breadth first: the same
// walk as ReachableSlots, without the reach. Hand (held) slots are not worn slots.
std::vector<std::pair<Location, const Slot*>> WornSlots(const ItemWorld& world, const juce::String& container)
{
    std::vector<std::pair<Location, const Slot*>> out;
    std::vector<juce::String> containers{ container };
    for (std::size_t c = 0; c < containers.size() && c < 32; ++c) {
        const auto* spec = world.Spec(containers[c]);
        if (spec == nullptr) continue;
        for (const auto& slot : spec->slots) {
            if (slot.role != "equipped") continue;
            out.push_back({ { containers[c], slot.name }, &slot });
            const auto inSlot = world.InSlot(containers[c], slot.name);
            if (inSlot.empty()) continue;
            if (const auto* item = world.Find(inSlot.front()); item != nullptr)
                if (const auto* d = world.FindDefinition(item->definition); d != nullptr && d->container)
                    containers.push_back(ItemWorld::ItemContainer(inSlot.front()));
        }
    }
    return out;
}
} // namespace

std::optional<ItemRequest> QuickSlot(const ItemWorld& world, const juce::String& container, int key, int hand)
{
    const auto handSlot = HandSlot(world, container, hand);
    if (world.Spec(container) == nullptr || handSlot.isEmpty() || key < 1 || key > 9) return std::nullopt;
    const auto worn = WornSlots(world, container);
    const auto found = std::find_if(worn.begin(), worn.end(), [&](const auto& entry) { return entry.second->quick == key; });
    if (found == worn.end()) return std::nullopt;
    const Location quick = found->first;
    const auto inQuick = world.InSlot(quick.container, quick.slot);
    const ItemId holding = HeldItem(world, container, hand);
    juce::String reason;
    if (holding == 0) {
        if (inQuick.empty()) return std::nullopt;
        return ItemRequest{ ItemRequest::Kind::move, inQuick.front(), 0, { container, handSlot }, hand };
    }
    if (!inQuick.empty() || !world.CanPlace(holding, 0, quick, reason)) return std::nullopt;
    return ItemRequest{ ItemRequest::Kind::move, holding, 0, quick, hand };
}

std::optional<ItemRequest> Holster(const ItemWorld& world, const juce::String& container, int hand)
{
    const ItemId holding = HeldItem(world, container, hand);
    if (world.Spec(container) == nullptr || holding == 0) return std::nullopt;
    const auto worn = WornSlots(world, container);
    std::vector<Location> order;
    for (const auto& [at, slot] : worn) if (slot->quick > 0) order.push_back(at);
    for (const auto& [at, slot] : worn) if (slot->quick == 0) order.push_back(at);
    juce::String reason;
    for (const auto& at : order)
        if (world.InSlot(at.container, at.slot).empty() && world.CanPlace(holding, 0, at, reason))
            return ItemRequest{ ItemRequest::Kind::move, holding, 0, at, hand };
    return std::nullopt;
}

namespace
{
bool Empty(const ItemWorld& world, const Location& at) { return world.InSlot(at.container, at.slot).empty(); }
// Storage places, worn containers (breadth first from the character) before the character's own: each container's
// general storage, and its "stored" slots (pockets).
std::vector<Location> StoragePlaces(const ItemWorld& world, const juce::String& container, ItemId except)
{
    std::vector<Location> out;
    std::vector<juce::String> containers{ container };
    for (std::size_t c = 0; c < containers.size() && c < 64; ++c)
        for (const auto id : world.Contents(containers[c])) {
            const auto inner = ItemWorld::ItemContainer(id);
            if (id != except && world.Spec(inner) != nullptr) containers.push_back(inner);
        }
    const auto add = [&](const juce::String& c) {
        const auto* spec = world.Spec(c);
        if (spec == nullptr) return;
        if (spec->storage) out.push_back({ c, {} });
        for (const auto& slot : spec->slots)
            if (slot.role == "stored") out.push_back({ c, slot.name });
    };
    for (std::size_t c = 1; c < containers.size(); ++c) add(containers[c]);
    add(container);
    return out;
}
} // namespace

std::optional<ItemRequest> Wear(const ItemWorld& world, const juce::String& container, ItemId item)
{
    juce::String reason;
    for (const auto& [at, slot] : WornSlots(world, container)) {
        (void)slot;
        if (at.container != ItemWorld::ItemContainer(item) && Empty(world, at) && world.CanPlace(item, 0, at, reason))
            return ItemRequest{ ItemRequest::Kind::move, item, 0, at, -1 };
    }
    return std::nullopt;
}

std::optional<ItemRequest> Stow(const ItemWorld& world, const juce::String& container, ItemId item)
{
    juce::String reason;
    const auto* instance = world.Find(item);
    for (const auto& at : StoragePlaces(world, container, item))
        if (instance == nullptr || instance->at != at)
            if (world.CanPlace(item, 0, at, reason)) return ItemRequest{ ItemRequest::Kind::move, item, 0, at, -1 };
    return std::nullopt;
}

std::optional<ItemRequest> Hold(const ItemWorld& world, const juce::String& container, ItemId item)
{
    juce::String reason;
    for (const int hand : { 1, 0 }) {
        const auto slot = HandSlot(world, container, hand);
        const Location at{ container, slot };
        if (slot.isNotEmpty() && Empty(world, at) && world.CanPlace(item, 0, at, reason))
            return ItemRequest{ ItemRequest::Kind::move, item, 0, at, hand };
    }
    return std::nullopt;
}

std::optional<ItemRequest> PickUp(const ItemWorld& world, const juce::String& container, ItemId item)
{
    const auto* instance = world.Find(item);
    if (instance == nullptr || !instance->at.container.startsWith("world:") || world.Spec(container) == nullptr) return std::nullopt;
    if (auto held = Hold(world, container, item)) return held;
    if (auto worn = Wear(world, container, item)) return worn;
    return Stow(world, container, item);
}

std::vector<CarriedItem> Carried(const ItemWorld& world, const juce::String& container)
{
    std::vector<CarriedItem> out;
    const auto* spec = world.Spec(container);
    if (spec == nullptr) return out;
    std::set<ItemId> seen;
    const auto add = [&](ItemId id, const Location& at, const juce::String& role) {
        if (seen.insert(id).second) out.push_back({ id, at, role });
    };
    for (const auto& slot : spec->slots)
        if (slot.role == "held") for (const auto id : world.InSlot(container, slot.name)) add(id, { container, slot.name }, "held");
    for (const auto& [at, slot] : WornSlots(world, container)) {
        (void)slot;
        for (const auto id : world.InSlot(at.container, at.slot)) add(id, at, "equipped");
    }
    // Storage: walk every container reachable from the character, nested ones after their holder.
    std::vector<juce::String> containers{ container };
    for (std::size_t c = 0; c < containers.size() && c < 64; ++c)
        for (const auto id : world.Contents(containers[c])) {
            const auto* item = world.Find(id);
            if (item == nullptr) continue;
            if (item->at.slot.isEmpty()) add(id, item->at, "stored");
            else if (!seen.contains(id)) add(id, item->at, world.FindSlot(item->at.container, item->at.slot) != nullptr
                                                              ? world.FindSlot(item->at.container, item->at.slot)->role : juce::String("stored"));
            if (world.Spec(ItemWorld::ItemContainer(id)) != nullptr) containers.push_back(ItemWorld::ItemContainer(id));
        }
    return out;
}
} // namespace ce::items
