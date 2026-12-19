#pragma once

// The Engine's desktop inventory view (docs/EQUIPMENT.md "Inventory view"): everything the player carries, with each
// item's icon, name and place, and buttons to wear, hold, stow or drop it. It is an ordinary Game UI screen canvas added
// to every game's interface definition, so it draws and takes pointer input like a game's own panels. A game supplies
// its own look by defining a canvas with this id and the same component ids. Its handlers are "engine.inventory.*".
// Nothing here changes items: actions become item requests that the server validates like any other.
#include <optional>
#include <vector>

#include "GameUi/GameUi.h"
#include "Items/Equipment.h"

namespace ce::character
{
class InventoryView final {
public:
    static constexpr const char* instance = "engine-inventory";
    static constexpr const char* handlerPrefix = "engine.inventory.";
    static constexpr int rows = 10;

    static void AddTo(gameui::Definition& definition);

    [[nodiscard]] bool isOpen(const gameui::Runtime& runtime) const;
    void toggle(gameui::Runtime& runtime, const items::ItemWorld& items, const juce::String& container);
    void close(gameui::Runtime& runtime);
    // Each frame while open: rewrites the rows when what the player carries changed.
    void refresh(gameui::Runtime& runtime, const items::ItemWorld& items, const juce::String& container);
    // One button press: the item request it asks for, if any.
    std::optional<items::ItemRequest> handle(gameui::Runtime& runtime, const juce::String& handler,
                                             const items::ItemWorld& items, const juce::String& container);
    // For game.client.inspect: open, and the rows shown (item, name, icon, place, actions).
    [[nodiscard]] juce::var describe(const gameui::Runtime& runtime) const;

private:
    struct Row {
        items::ItemId item = 0;
        juce::String name, icon, place, primary, primaryAction;
        bool canDrop = false;
    };
    std::vector<Row> shown_;
    int first_ = 0;   // first row shown (paging)
    juce::String signature_;
};
} // namespace ce::character
