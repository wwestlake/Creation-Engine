#include "SystemMenu.h"

namespace ce::vr
{
namespace v=engine::vr;
using namespace gameui;
namespace
{
// 900 x 640 canvas. Two pages share the body: the controls guide and the settings.
constexpr const char* kDefinition = R"JSON({
  "version": 1,
  "styles": {
    "engine-system-frame": { "background": "141a1f", "border": "8fa9b8", "borderWidth": 3, "radii": 16 },
    "engine-system-title": { "fontSize": 40, "foreground": "eef4f7" },
    "engine-system-line": { "fontSize": 27, "foreground": "dfe8ec" },
    "engine-system-label": { "fontSize": 27, "foreground": "b9c8cf" },
    "engine-system-tab": {
      "fontSize": 28, "foreground": "eef4f7", "background": "26323a", "border": "5c7482", "borderWidth": 2, "radii": 10,
      "hovered": { "background": "34454f" }, "pressed": { "background": "1d272d" },
      "selected": { "background": "3f6273", "border": "bfe2f2" }
    },
    "engine-system-button": {
      "fontSize": 27, "foreground": "eef4f7", "background": "2d4654", "border": "6f93a6", "borderWidth": 2, "radii": 10,
      "hovered": { "background": "3b5b6d" }, "pressed": { "background": "223743" }
    },
    "engine-system-control": {
      "fontSize": 27, "foreground": "eef4f7", "background": "222c33", "border": "5c7482", "borderWidth": 2, "radii": 8,
      "hovered": { "border": "bfe2f2" }
    }
  },
  "interfaces": [
    {
      "id": "engine-system-menu",
      "mode": "world",
      "extent": [900, 640],
      "automatic": false,
      "layer": 100,
      "vrAttachment": "player",
      "origin": [-0.5, 1.6, -1.0],
      "across": [1.0, 0, 0],
      "down": [0, -0.778, 0],
      "nodes": [
        { "id": "frame", "kind": "dialog", "style": "engine-system-frame", "properties": { "x": 0, "y": 0, "width": 900, "height": 700, "modal": true, "text": "" } },
        { "id": "title", "kind": "label", "parent": "frame", "style": "engine-system-title", "properties": { "x": 32, "y": 18, "width": 500, "height": 52, "text": "Menu" } },
        { "id": "tab-controls", "kind": "button", "parent": "frame", "style": "engine-system-tab", "properties": { "x": 32, "y": 82, "width": 200, "height": 56, "text": "Controls" }, "events": { "activate": "engine.system.page-controls" } },
        { "id": "tab-settings", "kind": "button", "parent": "frame", "style": "engine-system-tab", "properties": { "x": 248, "y": 82, "width": 200, "height": 56, "text": "Settings" }, "events": { "activate": "engine.system.page-settings" } },
        { "id": "close", "kind": "button", "parent": "frame", "style": "engine-system-button", "properties": { "x": 708, "y": 18, "width": 160, "height": 56, "text": "Close" }, "events": { "activate": "engine.system.close" } },

        { "id": "controls", "kind": "panel", "parent": "frame", "properties": { "x": 32, "y": 156, "width": 836, "height": 460 } },
        { "id": "line-0", "kind": "label", "parent": "controls", "style": "engine-system-line", "properties": { "x": 0, "y": 0, "width": 836, "height": 50, "text": "" } },
        { "id": "line-1", "kind": "label", "parent": "controls", "style": "engine-system-line", "properties": { "x": 0, "y": 56, "width": 836, "height": 50, "text": "" } },
        { "id": "line-2", "kind": "label", "parent": "controls", "style": "engine-system-line", "properties": { "x": 0, "y": 112, "width": 836, "height": 50, "text": "" } },
        { "id": "line-3", "kind": "label", "parent": "controls", "style": "engine-system-line", "properties": { "x": 0, "y": 168, "width": 836, "height": 50, "text": "" } },
        { "id": "line-4", "kind": "label", "parent": "controls", "style": "engine-system-line", "properties": { "x": 0, "y": 224, "width": 836, "height": 50, "text": "" } },
        { "id": "line-5", "kind": "label", "parent": "controls", "style": "engine-system-line", "properties": { "x": 0, "y": 280, "width": 836, "height": 50, "text": "" } },
        { "id": "line-6", "kind": "label", "parent": "controls", "style": "engine-system-line", "properties": { "x": 0, "y": 336, "width": 836, "height": 50, "text": "" } },
        { "id": "recenter", "kind": "button", "parent": "controls", "style": "engine-system-button", "properties": { "x": 0, "y": 398, "width": 260, "height": 56, "text": "Recenter view" }, "events": { "activate": "engine.system.recenter" } },

        { "id": "settings", "kind": "panel", "parent": "frame", "properties": { "x": 32, "y": 156, "width": 836, "height": 520, "visible": false } },
        { "id": "move-hand-label", "kind": "label", "parent": "settings", "style": "engine-system-label", "properties": { "x": 0, "y": 6, "width": 250, "height": 44, "text": "Movement stick" } },
        { "id": "move-hand", "kind": "dropdown", "parent": "settings", "style": "engine-system-control", "properties": { "x": 260, "y": 0, "width": 300, "height": 52, "items": ["Left stick", "Right stick"], "selectedIndex": 0 }, "events": { "change": "engine.system.move-hand" } },
        { "id": "move-style-label", "kind": "label", "parent": "settings", "style": "engine-system-label", "properties": { "x": 0, "y": 68, "width": 250, "height": 44, "text": "Stick sideways" } },
        { "id": "move-style", "kind": "dropdown", "parent": "settings", "style": "engine-system-control", "properties": { "x": 260, "y": 62, "width": 300, "height": 52, "items": ["Turns", "Steps sideways"], "selectedIndex": 0 }, "events": { "change": "engine.system.move-style" } },
        { "id": "turn-mode-label", "kind": "label", "parent": "settings", "style": "engine-system-label", "properties": { "x": 0, "y": 130, "width": 250, "height": 44, "text": "Turning" } },
        { "id": "turn-mode", "kind": "dropdown", "parent": "settings", "style": "engine-system-control", "properties": { "x": 260, "y": 124, "width": 300, "height": 52, "items": ["Smooth", "Snap"], "selectedIndex": 0 }, "events": { "change": "engine.system.turn-mode" } },
        { "id": "pointer-label", "kind": "label", "parent": "settings", "style": "engine-system-label", "properties": { "x": 0, "y": 192, "width": 250, "height": 44, "text": "Pointer" } },
        { "id": "pointer-hand", "kind": "dropdown", "parent": "settings", "style": "engine-system-control", "properties": { "x": 260, "y": 186, "width": 300, "height": 52, "items": ["Left hand", "Right hand", "Both hands"], "selectedIndex": 0 }, "events": { "change": "engine.system.pointer-hand" } },
        { "id": "move-speed-label", "kind": "label", "parent": "settings", "style": "engine-system-label", "properties": { "x": 0, "y": 254, "width": 250, "height": 44, "text": "Walk speed" } },
        { "id": "move-speed", "kind": "slider", "parent": "settings", "style": "engine-system-control", "properties": { "x": 260, "y": 252, "width": 400, "height": 48, "minimum": 0.25, "maximum": 3.0, "value": 1.4 }, "events": { "change": "engine.system.move-speed" } },
        { "id": "move-speed-value", "kind": "label", "parent": "settings", "style": "engine-system-line", "properties": { "x": 676, "y": 254, "width": 160, "height": 44, "text": "" } },
        { "id": "turn-speed-label", "kind": "label", "parent": "settings", "style": "engine-system-label", "properties": { "x": 0, "y": 316, "width": 250, "height": 44, "text": "Turn speed" } },
        { "id": "turn-speed", "kind": "slider", "parent": "settings", "style": "engine-system-control", "properties": { "x": 260, "y": 314, "width": 400, "height": 48, "minimum": 15, "maximum": 180, "value": 45 }, "events": { "change": "engine.system.turn-speed" } },
        { "id": "turn-speed-value", "kind": "label", "parent": "settings", "style": "engine-system-line", "properties": { "x": 676, "y": 316, "width": 160, "height": 44, "text": "" } },
        { "id": "haptic-label", "kind": "label", "parent": "settings", "style": "engine-system-label", "properties": { "x": 0, "y": 378, "width": 250, "height": 44, "text": "Vibration" } },
        { "id": "haptic-strength", "kind": "slider", "parent": "settings", "style": "engine-system-control", "properties": { "x": 260, "y": 376, "width": 400, "height": 48, "minimum": 0.0, "maximum": 1.0, "value": 1.0 }, "events": { "change": "engine.system.haptic-strength" } },
        { "id": "haptic-value", "kind": "label", "parent": "settings", "style": "engine-system-line", "properties": { "x": 676, "y": 378, "width": 160, "height": 44, "text": "" } },
        { "id": "restore", "kind": "button", "parent": "settings", "style": "engine-system-button", "properties": { "x": 0, "y": 458, "width": 300, "height": 56, "text": "Game defaults" }, "events": { "activate": "engine.system.restore" } }
      ]
    }
  ]
})JSON";

String ButtonName(v::Button button)
{
    switch (button) {
        case v::Button::trigger: return "trigger";
        case v::Button::grip: return "grip";
        case v::Button::primary: return "X / A button";
        case v::Button::secondary: return "Y / B button";
        case v::Button::menu: return "menu button";
    }
    return "trigger";
}
String HandsName(v::Hands hands)
{
    return hands==v::Hands::left ? "Left" : hands==v::Hands::right ? "Right" : "Either";
}
String StickName(std::size_t index) { return index==0 ? "Left stick" : "Right stick"; }
}

void SystemMenu::AddTo(Definition& definition)
{
    Definition menu;
    String error;
    if (!decode(kDefinition,menu,error)) { jassertfalse; return; }
    // A game supplies its own look by defining a canvas with this id (a scroll in the hand, a carved tablet, ...) and
    // the same component ids; the Engine then drives the game's canvas. Styles the game already names are kept.
    if (!definition.styles.isObject()) definition.styles=object();
    if (const auto* styles=menu.styles.getDynamicObject())
        for (const auto& style : styles->getProperties())
            if (!get(definition.styles,style.name.toString().toRawUTF8()).isObject())
                put(definition.styles,style.name.toString(),style.value);
    const bool supplied=std::any_of(definition.interfaces.begin(),definition.interfaces.end(),
        [](const auto& item){return item.id==instance;});
    if (!supplied) for (auto& item : menu.interfaces) definition.interfaces.push_back(std::move(item));
}

juce::StringArray SystemMenu::Describe(const v::GameplaySettings& s)
{
    juce::StringArray lines;
    const auto move=v::Index(s.moveHand);
    const auto turn=s.moveTurns ? move : 1-move;
    const auto turning=s.snap ? "snap turns " + String(juce::roundToInt(s.turnDegrees)) + " degrees"
        : "turns " + String(juce::roundToInt(s.turnRate)) + " degrees a second";
    if (s.continuous) {
        if (s.moveTurns) lines.add(StickName(move)+": forward and back to walk, left and right to turn");
        else lines.add(StickName(move)+": walk in any direction");
    } else lines.add("Stick walking is off in this game");
    lines.add(StickName(turn)+" left and right: "+turning);
    const auto hands=HandsName(s.pointerHand);
    lines.add(hands+" "+ButtonName(s.select)+": select what you point at");
    lines.add(hands+" "+ButtonName(s.grab)+": grab and hold");
    lines.add(s.teleportEnabled ? hands+" "+ButtonName(s.teleport)+": teleport where you point" : "Teleport is off in this game");
    lines.add("Left "+ButtonName(s.systemMenu)+": open or close this menu");
    lines.add("Settings change these for you; Game defaults puts them back");
    return lines;
}

bool SystemMenu::isOpen(const Runtime& runtime) const
{
    const auto* menu=runtime.find(instance);
    return menu && menu->shown();
}

void SystemMenu::toggle(Runtime& runtime,const v::GameplaySettings& settings)
{
    if (isOpen(runtime)) { close(runtime); return; }
    if (!runtime.find(instance) && runtime.instantiate(instance,instance).isEmpty()) return;
    runtime.find(instance)->show(true);
    page(runtime,false);
    refresh(runtime,settings);
}

void SystemMenu::close(Runtime& runtime)
{
    if (auto* menu=runtime.find(instance)) menu->show(false);
}

void SystemMenu::page(Runtime& runtime,bool settingsPage)
{
    auto* menu=runtime.find(instance);
    if (!menu) return;
    menu->set("controls","visible",!settingsPage);
    menu->set("settings","visible",settingsPage);
    menu->set("tab-controls","checked",!settingsPage);
    menu->set("tab-settings","checked",settingsPage);
    menu->set("title","text",settingsPage ? "Settings" : "Controls");
}

void SystemMenu::refresh(Runtime& runtime,const v::GameplaySettings& s)
{
    auto* menu=runtime.find(instance);
    if (!menu) return;
    const auto lines=Describe(s);
    for (int i=0;i<7;++i) menu->set("line-"+String(i),"text",i<lines.size() ? lines[i] : String{});
    menu->set("move-hand","selectedIndex",s.moveHand==v::Hand::left ? 0 : 1);
    menu->set("move-style","selectedIndex",s.moveTurns ? 0 : 1);
    menu->set("turn-mode","selectedIndex",s.snap ? 1 : 0);
    menu->set("pointer-hand","selectedIndex",s.pointerHand==v::Hands::left ? 0 : s.pointerHand==v::Hands::right ? 1 : 2);
    menu->set("move-speed","value",static_cast<double>(s.moveSpeed));
    menu->set("move-speed-value","text",String(s.moveSpeed,1)+" m/s");
    menu->set("haptic-strength","value",static_cast<double>(s.hapticStrength));
    menu->set("haptic-value","text",s.hapticStrength<=0.0f ? String("Off") : String(juce::roundToInt(s.hapticStrength*100))+"%");
    const auto turnValue=s.snap ? s.turnDegrees : s.turnRate;
    menu->set("turn-speed-label","text",s.snap ? "Snap angle" : "Turn speed");
    menu->set("turn-speed","minimum",s.snap ? 10.0 : 15.0);
    menu->set("turn-speed","maximum",s.snap ? 90.0 : 180.0);
    menu->set("turn-speed","value",static_cast<double>(turnValue));
    menu->set("turn-speed-value","text",String(juce::roundToInt(turnValue))+(s.snap ? " deg" : " deg/s"));
}

SystemMenu::Action SystemMenu::handle(Runtime& runtime,const String& handler,const Event& event,v::GameplaySettings& s)
{
    const auto name=handler.fromFirstOccurrenceOf(handlerPrefix,false,false);
    const auto index=static_cast<int>(event.value);
    auto result=Action::changed;
    if (name=="close") { close(runtime); return Action::none; }
    if (name=="page-controls" || name=="page-settings") { page(runtime,name=="page-settings"); refresh(runtime,s); return Action::none; }
    if (name=="recenter") { close(runtime); return Action::recenter; }
    if (name=="restore") result=Action::restore;
    else if (name=="move-hand") s.moveHand=index==1 ? v::Hand::right : v::Hand::left;
    else if (name=="move-style") s.moveTurns=index==0;
    else if (name=="turn-mode") s.snap=index==1;
    else if (name=="pointer-hand") s.pointerHand=index==0 ? v::Hands::left : index==1 ? v::Hands::right : v::Hands::both;
    else if (name=="haptic-strength") s.hapticStrength=std::clamp(static_cast<float>(static_cast<double>(event.value)),0.0f,1.0f);
    else if (name=="move-speed") s.moveSpeed=std::clamp(static_cast<float>(static_cast<double>(event.value)),0.25f,3.0f);
    else if (name=="turn-speed") {
        const auto value=static_cast<float>(static_cast<double>(event.value));
        if (s.snap) s.turnDegrees=std::clamp(value,10.0f,90.0f);
        else s.turnRate=std::clamp(value,15.0f,180.0f);
    } else return Action::none;
    return result;
}
}
