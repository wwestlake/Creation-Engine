#include "Character/EquipmentClient.h"

#include <JuceHeader.h>

#include <cmath>

#include "Scene/Components.h"
#include "Scene/TransformHierarchy.h"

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

items::ItemId EquipmentClient::PickCandidate(const entt::registry& registry, const items::ItemWorld& items,
                                             const engine::Vec3& eye, const engine::Vec3& forward, float reach)
{
    const float length = std::sqrt(forward.x * forward.x + forward.y * forward.y + forward.z * forward.z);
    if (length < 1e-4f) return 0;
    const engine::Vec3 f{ forward.x / length, forward.y / length, forward.z / length };
    items::ItemId best = 0;
    float bestCos = std::cos(12.0f * 3.14159265f / 180.0f);
    for (const auto [entity, id] : registry.view<const scene::InstanceId>().each()) {
        const auto inside = items.Contents(items::ItemWorld::WorldPlace(id.value));
        if (inside.empty()) continue;
        const auto m = scene::WorldModelMatrix(registry, entity);
        const engine::Vec3 d{ m.mat[12] - eye.x, m.mat[13] - eye.y, m.mat[14] - eye.z };
        const float distance = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        if (distance > reach || distance < 1e-3f) continue;
        // A small item close by subtends a wider angle: allow up to 0.25 m off the line of sight as well.
        const float along = (d.x * f.x + d.y * f.y + d.z * f.z);
        const float cosine = along / distance;
        const float off = std::sqrt(std::max(0.0f, distance * distance - along * along));
        if (along > 0.0f && (cosine > bestCos || (off < 0.25f && cosine > 0.5f && best == 0))) {
            best = inside.front();
            bestCos = std::max(bestCos, cosine);
        }
    }
    return best;
}

std::optional<items::ItemRequest> EquipmentClient::DesktopPickUp(const juce::String& rootInstance, const items::ItemWorld& items,
                                                                 items::ItemId candidate)
{
    if (candidate == 0) return std::nullopt;
    return items::PickUp(items, items::ItemWorld::EntityContainer(rootInstance), candidate);
}

std::vector<items::ItemRequest> EquipmentClient::UpdateDesktop(const juce::String& rootInstance, const items::ItemWorld& items,
                                                               const std::function<bool(const juce::String&)>& pressed)
{
    std::vector<items::ItemRequest> out;
    const auto container = items::ItemWorld::EntityContainer(rootInstance);
    if (!pressed || !items.IsContainer(container)) return out;
    // EquipSlot1..9, then Holster and Drop (the game's input mapping binds them; the Engine pack uses 1-9, H and G).
    for (int k = 0; k < 11; ++k) {
        const juce::String action = k < 9 ? "EquipSlot" + juce::String(k + 1) : k == 9 ? "Holster" : "Drop";
        if (!pressed(action)) continue;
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
