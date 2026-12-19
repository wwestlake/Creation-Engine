#pragma once

// A player's own equipment controls on a client (docs/EQUIPMENT.md): VR hands reaching for body slots, and desktop
// input actions (EquipSlot1-9, Holster, Drop). Both produce the same item requests; the caller sends them to the server
// (remote) or the in-process session (local). The game decides the arrangement: slots, sockets, quick keys.
#include <array>
#include <functional>
#include <vector>

#include <entt/entt.hpp>

#include "Character/BodySockets.h"
#include "engine/vr_gameplay.h"

namespace ce::character
{
class EquipmentClient {
public:
    // VR, each frame: `root` is the player's own character (posed this frame), `items` the player's view of their
    // inventory, `tracking` the world-space controllers and `curls` the {trigger, grip} of each hand.
    std::vector<items::ItemRequest> UpdateVr(const entt::registry& registry, entt::entity root, const juce::String& rootInstance,
                                             const items::ItemWorld& items, const engine::vr::Tracking& tracking,
                                             const std::array<std::array<float, 2>, 2>& curls);
    // Desktop, each frame: `pressed(action)` tells whether an input action (EquipSlot1-9, Holster, Drop) was pressed this
    // frame. The right hand draws and holsters.
    std::vector<items::ItemRequest> UpdateDesktop(const juce::String& rootInstance, const items::ItemWorld& items,
                                                  const std::function<bool(const juce::String&)>& pressed);
    [[nodiscard]] bool Claims(int hand) const { return hands_.Claims(hand); }
    [[nodiscard]] bool TakePulse(int hand) { return hands_.TakePulse(hand); }

private:
    items::HandEquipment hands_;
};
} // namespace ce::character
