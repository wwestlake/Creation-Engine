#include "Character/EquipmentClient.h"

#include <JuceHeader.h>

namespace ce::character
{
std::vector<items::ItemRequest> EquipmentClient::UpdateVr(const entt::registry& registry, entt::entity root, const juce::String& rootInstance,
                                                          const items::ItemWorld& items, const engine::vr::Tracking& tracking,
                                                          const std::array<std::array<float, 2>, 2>& curls)
{
    const auto container = items::ItemWorld::EntityContainer(rootInstance);
    if (!items.IsContainer(container) || !registry.valid(root)) return {};
    const auto slots = items::ReachableSlots(items, container, [&](const items::Socket& socket) {
        return SocketWorld(registry, root, socket);
    });
    std::array<items::HandEquipment::HandInput, 2> hands{};
    std::array<items::ItemId, 2> held{};
    std::array<items::Location, 2> handSlots{};
    for (int h = 0; h < 2; ++h) {
        const auto i = static_cast<std::size_t>(h);
        if (const auto& grip = tracking.grip[i]; grip && tracking.headValid)
            hands[i] = { true, { grip->position.x, grip->position.y, grip->position.z }, curls[i][1] };
        const auto slot = items::HandSlot(items, container, h);
        if (slot.isNotEmpty()) handSlots[i] = { container, slot };
        held[i] = items::HeldItem(items, container, h);
    }
    return hands_.Update(hands, slots, held, handSlots, [&](items::ItemId item, const items::Location& at) {
        juce::String reason;
        return items.CanPlace(item, 0, at, reason);
    });
}

std::vector<items::ItemRequest> EquipmentClient::UpdateDesktop(const juce::String& rootInstance, const items::ItemWorld& items, bool focused)
{
    std::vector<items::ItemRequest> out;
    const auto container = items::ItemWorld::EntityContainer(rootInstance);
    // Keys 1..9, then H (holster) and G (drop).
    for (int k = 0; k < 11; ++k) {
        const int code = k < 9 ? '1' + k : k == 9 ? 'H' : 'G';
        const bool down = focused && juce::KeyPress::isKeyCurrentlyDown(code);
        const bool pressed = down && !keysDown_[static_cast<std::size_t>(k)];
        keysDown_[static_cast<std::size_t>(k)] = down;
        if (!pressed || !items.IsContainer(container)) continue;
        std::optional<items::ItemRequest> request;
        if (k < 9) request = items::QuickSlot(items, container, k + 1, 1);
        else if (k == 9) request = items::Holster(items, container, 1);
        else if (const auto holding = items::HeldItem(items, container, 1); holding != 0)
            request = items::ItemRequest{ items::ItemRequest::Kind::drop, holding, 0, {}, 1 };
        if (request) out.push_back(*request);
    }
    return out;
}
} // namespace ce::character
