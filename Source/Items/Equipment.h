#pragma once
// Equipment on the body (docs/EQUIPMENT.md): where a worn or held item sits, and how hands and keys move items between
// the body's slots, the hands and the world. Pure logic over ItemWorld (juce_core only): the server places equipment
// from socket estimates, viewers from the posed joints, and VR and desktop clients turn hand motion and keys into the
// same item requests the server validates.
#include "Items/ItemSystem.h"

#include <array>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

namespace ce::items
{
using V3 = std::array<float, 3>;
struct Quat { float x = 0, y = 0, z = 0, w = 1; };

// Rotation helpers. Euler angles are radians in the physics/scene convention (X first, then Y, then Z).
[[nodiscard]] Quat FromEuler(V3 radians);
[[nodiscard]] V3 ToEuler(Quat q);
[[nodiscard]] Quat Multiply(Quat a, Quat b);
[[nodiscard]] V3 Rotate(Quat q, V3 v);
[[nodiscard]] Quat FromAxes(V3 x, V3 y, V3 z); // orthonormal columns
[[nodiscard]] Quat FromDegrees(const std::array<float, 3>& degrees);

// A pose in the world: where and which way.
struct Pose {
    V3 position{};
    Quat rotation{};
};
[[nodiscard]] Pose Compose(const Pose& parent, const Pose& local);
[[nodiscard]] Pose Local(const Offset& offset);

// The socket's pose given the pose of its frame at the joint (the body frame or the hand frame there).
[[nodiscard]] Pose SocketPose(const Socket& socket, const Pose& jointFrame);
// Where a hand reaches for the socket.
[[nodiscard]] V3 ReachPoint(const Socket& socket, const Pose& socketPose);
// The server's estimate: the socket in the character root's space at body height scale `height`.
[[nodiscard]] Pose EstimatedLocalPose(const Socket& socket, float height);
// How an item sits in its socket: grip when held, stow when worn.
[[nodiscard]] Offset ItemOffset(const Definition& definition, bool held);

// The held slot of a hand (0 left, 1 right): the held slot whose socket is hand_l / hand_r, else the hand's held slot
// in order (the first is the right hand, the second the left). Empty when the container has none.
[[nodiscard]] juce::String HandSlot(const ItemWorld& world, const juce::String& container, int hand);
[[nodiscard]] ItemId HeldItem(const ItemWorld& world, const juce::String& container, int hand);

// One request to the server: move an item (whole stack) to a container and slot, or drop it from a hand.
struct ItemRequest {
    enum class Kind { move, drop };
    Kind kind = Kind::move;
    ItemId item = 0;
    int quantity = 0;
    Location to;
    int hand = -1;
};

// A slot a hand can reach this frame.
struct ReachableSlot {
    Location at;
    V3 point{};          // world point the hand reaches for
    float radius = 0.15f;
    int hand = -1;       // -1 either hand
    ItemId occupant = 0; // 0 = empty
};

// The body slots of a character a hand can reach, with their world reach points, given a function that places a socket
// in the world (from the posed body on a viewer, or the estimate on the server).
[[nodiscard]] std::vector<ReachableSlot> ReachableSlots(const ItemWorld& world, const juce::String& container,
                                                        const std::function<std::optional<Pose>(const Socket&)>& place);

// VR hands drawing from and returning to body slots (research VR-Body-Relative-Inventory §5). Grip uses separate press
// and release thresholds; a slot is taken as the candidate when the hand is within its radius, kept until the hand
// leaves the radius plus a margin, and the nearest wins. A press with an empty hand at an occupied slot draws its item
// into that hand; a release while holding returns the item to an empty slot that takes it, else drops it. Nothing
// starts or completes while the hand is not tracked, so lost tracking never moves an item.
class HandEquipment {
public:
    struct Settings { float press = 0.7f, release = 0.35f, margin = 0.04f; };
    struct HandInput { bool tracked = false; V3 position{}; float grip = 0.0f; };
    HandEquipment() = default;
    explicit HandEquipment(Settings settings) : settings_(settings) {}

    // `held` is the item in each hand's held slot (0 none), `handSlots` each hand's held slot, `accepts` whether an item
    // may go into a slot. Returns the requests to send this frame.
    std::vector<ItemRequest> Update(const std::array<HandInput, 2>& hands, const std::vector<ReachableSlot>& slots,
                                    const std::array<ItemId, 2>& held, const std::array<Location, 2>& handSlots,
                                    const std::function<bool(ItemId, const Location&)>& accepts);
    // Whether a hand is busy with equipment this frame (a candidate slot, or an item in it): its grip should not also
    // grab world objects.
    [[nodiscard]] bool Claims(int hand) const { return hand >= 0 && hand < 2 && (state_[hand].candidate.container.isNotEmpty() || state_[hand].holding); }
    [[nodiscard]] Location Candidate(int hand) const { return hand >= 0 && hand < 2 ? state_[hand].candidate : Location{}; }
    // A hand acquired a new candidate this frame: a short haptic pulse.
    [[nodiscard]] bool TakePulse(int hand) { return hand >= 0 && hand < 2 && std::exchange(state_[hand].pulse, false); }

private:
    struct HandState {
        bool gripped = false, holding = false, pulse = false;
        Location candidate;
    };
    Settings settings_;
    std::array<HandState, 2> state_{};
};

// Desktop: number key `key` (1..9) acts on the slot whose `quick` is that key. An empty hand draws the slot's item;
// a hand holding an item returns it there when the slot is empty and takes it. `Holster` returns the hand's item to the
// first empty worn slot that takes it (quick slots first). Nothing when there is nothing to do.
[[nodiscard]] std::optional<ItemRequest> QuickSlot(const ItemWorld& world, const juce::String& container, int key, int hand);
[[nodiscard]] std::optional<ItemRequest> Holster(const ItemWorld& world, const juce::String& container, int hand);

// Inventory actions for one character (`container`), shared by desktop pickup and the inventory view.
// `PickUp`: an item lying in the world goes to the first empty hand that takes it (right first), else the first empty
// worn slot, else storage. `Wear`: to the first empty worn slot that takes it. `Stow`: into storage, the character's
// worn containers (a pack) first, then the body's own storage. Nothing when no place takes the item.
[[nodiscard]] std::optional<ItemRequest> PickUp(const ItemWorld& world, const juce::String& container, ItemId item);
[[nodiscard]] std::optional<ItemRequest> Wear(const ItemWorld& world, const juce::String& container, ItemId item);
[[nodiscard]] std::optional<ItemRequest> Stow(const ItemWorld& world, const juce::String& container, ItemId item);
// `Hold`: into the first empty hand that takes it, right first.
[[nodiscard]] std::optional<ItemRequest> Hold(const ItemWorld& world, const juce::String& container, ItemId item);

// Everything a character carries, in a stable order: hands, then worn slots, then storage (nested containers after the
// item that holds them).
struct CarriedItem {
    ItemId item = 0;
    Location at;
    juce::String role; // "held", "equipped" or "stored"
};
[[nodiscard]] std::vector<CarriedItem> Carried(const ItemWorld& world, const juce::String& container);
} // namespace ce::items
