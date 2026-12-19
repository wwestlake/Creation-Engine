#include "Character/InventoryView.h"

#include <algorithm>

namespace ce::character
{
using namespace gameui;
namespace
{
constexpr int kTop = 96, kRowHeight = 50;

String Definition()
{
    String nodes;
    const auto node = [&](const String& json) { nodes << (nodes.isEmpty() ? "" : ",\n") << json; };
    node(R"({ "id": "frame", "kind": "dialog", "style": "engine-inventory-frame", "properties": { "x": 0, "y": 0, "width": 900, "height": 660, "modal": true, "text": "" } })");
    node(R"({ "id": "title", "kind": "label", "parent": "frame", "style": "engine-inventory-title", "properties": { "x": 28, "y": 16, "width": 300, "height": 48, "text": "Inventory" } })");
    node(R"({ "id": "carrying", "kind": "label", "parent": "frame", "style": "engine-inventory-note", "properties": { "x": 340, "y": 24, "width": 380, "height": 36, "text": "" } })");
    node(R"({ "id": "close", "kind": "button", "parent": "frame", "style": "engine-inventory-button", "properties": { "x": 752, "y": 16, "width": 124, "height": 48, "text": "Close" }, "events": { "activate": "engine.inventory.close" } })");
    for (int i = 0; i < InventoryView::rows; ++i) {
        const auto n = String(i), y = String(kTop + i * kRowHeight);
        node(R"({ "id": "row-)" + n + R"(", "kind": "panel", "parent": "frame", "style": "engine-inventory-row", "properties": { "x": 20, "y": )" + y + R"(, "width": 860, "height": 46, "visible": false } })");
        node(R"({ "id": "icon-)" + n + R"(", "kind": "image", "parent": "row-)" + n + R"(", "properties": { "x": 4, "y": 1, "width": 44, "height": 44 } })");
        node(R"({ "id": "name-)" + n + R"(", "kind": "label", "parent": "row-)" + n + R"(", "style": "engine-inventory-line", "properties": { "x": 60, "y": 4, "width": 330, "height": 38, "text": "" } })");
        node(R"({ "id": "place-)" + n + R"(", "kind": "label", "parent": "row-)" + n + R"(", "style": "engine-inventory-note", "properties": { "x": 396, "y": 4, "width": 210, "height": 38, "text": "" } })");
        node(R"({ "id": "act-)" + n + R"(", "kind": "button", "parent": "row-)" + n + R"(", "style": "engine-inventory-button", "properties": { "x": 612, "y": 3, "width": 130, "height": 40, "text": "" }, "events": { "activate": "engine.inventory.act-)" + n + R"(" } })");
        node(R"({ "id": "drop-)" + n + R"(", "kind": "button", "parent": "row-)" + n + R"(", "style": "engine-inventory-button", "properties": { "x": 750, "y": 3, "width": 100, "height": 40, "text": "Drop" }, "events": { "activate": "engine.inventory.drop-)" + n + R"(" } })");
    }
    node(R"({ "id": "empty", "kind": "label", "parent": "frame", "style": "engine-inventory-note", "properties": { "x": 28, "y": 100, "width": 840, "height": 40, "text": "You are not carrying anything." } })");
    node(R"({ "id": "previous", "kind": "button", "parent": "frame", "style": "engine-inventory-button", "properties": { "x": 28, "y": 600, "width": 150, "height": 44, "text": "Previous", "visible": false }, "events": { "activate": "engine.inventory.previous" } })");
    node(R"({ "id": "next", "kind": "button", "parent": "frame", "style": "engine-inventory-button", "properties": { "x": 722, "y": 600, "width": 150, "height": 44, "text": "Next", "visible": false }, "events": { "activate": "engine.inventory.next" } })");
    return R"JSON({
  "version": 1,
  "styles": {
    "engine-inventory-frame": { "background": "141a1f", "border": "8fa9b8", "borderWidth": 3, "radii": 16 },
    "engine-inventory-title": { "fontSize": 36, "foreground": "eef4f7" },
    "engine-inventory-line": { "fontSize": 26, "foreground": "eef4f7" },
    "engine-inventory-note": { "fontSize": 22, "foreground": "b9c8cf" },
    "engine-inventory-row": { "background": "1c252b", "radii": 8 },
    "engine-inventory-button": {
      "fontSize": 22, "foreground": "eef4f7", "background": "2d4654", "border": "6f93a6", "borderWidth": 2, "radii": 8,
      "hovered": { "background": "3b5b6d" }, "pressed": { "background": "223743" }
    }
  },
  "interfaces": [ { "id": "engine-inventory", "mode": "screen", "extent": [900, 660], "automatic": false, "layer": 90,
    "nodes": [ )JSON" + nodes + R"JSON( ] } ]
})JSON";
}

String Title(const String& slot)
{
    if (slot.isEmpty()) return slot;
    return slot.substring(0, 1).toUpperCase() + slot.substring(1).replaceCharacter('_', ' ');
}
} // namespace

void InventoryView::AddTo(gameui::Definition& definition)
{
    gameui::Definition view;
    String error;
    if (!decode(Definition(), view, error)) { jassertfalse; return; }
    if (!definition.styles.isObject()) definition.styles = object();
    if (const auto* styles = view.styles.getDynamicObject())
        for (const auto& style : styles->getProperties())
            if (!get(definition.styles, style.name.toString().toRawUTF8()).isObject())
                put(definition.styles, style.name.toString(), style.value);
    const bool supplied = std::any_of(definition.interfaces.begin(), definition.interfaces.end(),
                                      [](const auto& item) { return item.id == instance; });
    if (!supplied && definition.interfaces.size() < 32)
        for (auto& item : view.interfaces) definition.interfaces.push_back(std::move(item));
}

bool InventoryView::isOpen(const gameui::Runtime& runtime) const
{
    const auto* view = runtime.find(instance);
    return view && view->shown();
}

void InventoryView::toggle(gameui::Runtime& runtime, const items::ItemWorld& items, const juce::String& container)
{
    if (isOpen(runtime)) { close(runtime); return; }
    if (!runtime.find(instance) && runtime.instantiate(instance, instance).isEmpty()) return;
    runtime.find(instance)->show(true);
    signature_.clear();
    first_ = 0;
    refresh(runtime, items, container);
}

void InventoryView::close(gameui::Runtime& runtime)
{
    if (auto* view = runtime.find(instance)) view->show(false);
}

void InventoryView::refresh(gameui::Runtime& runtime, const items::ItemWorld& items, const juce::String& container)
{
    auto* view = runtime.find(instance);
    if (!view || !view->shown()) return;
    std::vector<Row> all;
    double mass = 0.0;
    for (const auto& carried : items::Carried(items, container)) {
        const auto* item = items.Find(carried.item);
        const auto* definition = item ? items.FindDefinition(item->definition) : nullptr;
        if (definition == nullptr) continue;
        Row row;
        row.item = carried.item;
        row.name = (definition->name.isNotEmpty() ? definition->name : definition->id) + (item->quantity > 1 ? " x" + String(item->quantity) : String{});
        row.icon = definition->icon;
        if (carried.role == "held") row.place = "In your " + (carried.at.slot == items::HandSlot(items, container, 0) ? String("left") : String("right")) + " hand";
        else if (carried.role == "equipped") row.place = "Worn: " + Title(carried.at.slot);
        else if (carried.at.container.startsWith("item:")) {
            const auto* holder = items.Find(carried.at.container.substring(5).getLargeIntValue());
            const auto* holderDefinition = holder ? items.FindDefinition(holder->definition) : nullptr;
            row.place = "In the " + (holderDefinition ? holderDefinition->name.toLowerCase() : String("pack"));
        } else row.place = carried.at.slot.isNotEmpty() ? "In your " + carried.at.slot.replaceCharacter('_', ' ').toLowerCase() : String("Carried");
        if (carried.at.container == container || carried.role != "stored") mass += items.Mass(carried.item);
        if (carried.role == "held") {
            if (items::Wear(items, container, carried.item) || items::Stow(items, container, carried.item)) { row.primary = "Put away"; row.primaryAction = "away"; }
        } else if (carried.role == "equipped") {
            if (items::Stow(items, container, carried.item) || items::Hold(items, container, carried.item)) { row.primary = "Take off"; row.primaryAction = "off"; }
        } else if (items::Wear(items, container, carried.item)) { row.primary = "Wear"; row.primaryAction = "wear"; }
        else if (items::Hold(items, container, carried.item)) { row.primary = "Hold"; row.primaryAction = "hold"; }
        row.canDrop = definition->object.isNotEmpty();
        all.push_back(row);
    }
    String signature(first_);
    for (const auto& row : all) signature << "|" << String(row.item) << row.place << row.primary << row.name;
    if (signature == signature_) return;
    signature_ = signature;
    first_ = std::clamp(first_, 0, std::max(0, static_cast<int>(all.size()) - 1) / rows * rows);
    shown_.assign(all.begin() + std::min<std::size_t>(all.size(), static_cast<std::size_t>(first_)),
                  all.begin() + std::min<std::size_t>(all.size(), static_cast<std::size_t>(first_ + rows)));
    for (int i = 0; i < rows; ++i) {
        const auto n = String(i);
        const bool used = i < static_cast<int>(shown_.size());
        view->set("row-" + n, "visible", used);
        if (!used) continue;
        const auto& row = shown_[static_cast<std::size_t>(i)];
        view->set("icon-" + n, "image", row.icon);
        view->set("name-" + n, "text", row.name);
        view->set("place-" + n, "text", row.place);
        view->set("act-" + n, "text", row.primary);
        view->set("act-" + n, "visible", row.primary.isNotEmpty());
        view->set("drop-" + n, "visible", row.canDrop);
    }
    view->set("empty", "visible", all.empty());
    view->set("previous", "visible", first_ > 0);
    view->set("next", "visible", first_ + rows < static_cast<int>(all.size()));
    view->set("carrying", "text", all.empty() ? String{} : String(all.size()) + (all.size() == 1 ? " item, " : " items, ") + String(mass, 1) + " kg");
}

std::optional<items::ItemRequest> InventoryView::handle(gameui::Runtime& runtime, const juce::String& handler,
                                                        const items::ItemWorld& items, const juce::String& container)
{
    const auto name = handler.fromFirstOccurrenceOf(handlerPrefix, false, false);
    if (name == "close") { close(runtime); return std::nullopt; }
    if (name == "next" || name == "previous") {
        first_ += name == "next" ? rows : -rows;
        first_ = std::max(0, first_);
        signature_.clear();
        refresh(runtime, items, container);
        return std::nullopt;
    }
    const auto index = name.fromFirstOccurrenceOf("-", false, false).getIntValue();
    if (index < 0 || index >= static_cast<int>(shown_.size())) return std::nullopt;
    const auto& row = shown_[static_cast<std::size_t>(index)];
    signature_.clear();   // the next refresh redraws even if the server refuses
    if (name.startsWith("drop-")) {
        if (!row.canDrop) return std::nullopt;
        return items::ItemRequest{ items::ItemRequest::Kind::drop, row.item, 0, {}, -1 };
    }
    if (!name.startsWith("act-")) return std::nullopt;
    if (row.primaryAction == "away") {
        if (auto worn = items::Wear(items, container, row.item)) return worn;
        return items::Stow(items, container, row.item);
    }
    if (row.primaryAction == "off") {
        if (auto stowed = items::Stow(items, container, row.item)) return stowed;
        return items::Hold(items, container, row.item);
    }
    if (row.primaryAction == "wear") return items::Wear(items, container, row.item);
    if (row.primaryAction == "hold") return items::Hold(items, container, row.item);
    return std::nullopt;
}

juce::var InventoryView::describe(const gameui::Runtime& runtime) const
{
    auto result = object();
    put(result, "open", isOpen(runtime));
    juce::Array<juce::var> list;
    if (isOpen(runtime))
        for (const auto& row : shown_) {
            auto entry = object();
            put(entry, "item", String(row.item));
            put(entry, "name", row.name);
            put(entry, "icon", row.icon);
            put(entry, "place", row.place);
            put(entry, "action", row.primary);
            put(entry, "drop", row.canDrop);
            list.add(entry);
        }
    put(result, "rows", juce::var(list));
    put(result, "first", first_);
    return result;
}
} // namespace ce::character
