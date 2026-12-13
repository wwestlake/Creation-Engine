#pragma once

#include "GameUi/GameUi.h"
#include "engine/vr_gameplay.h"

namespace ce::vr
{
// The Engine's VR system menu: a controls guide generated from the live bindings, and a settings page for movement,
// turning and pointer hands. It is an ordinary Game UI canvas (head-attached, modal) added to every VR game's
// interface definition, so it draws and takes pointer input exactly like a game's own panels. Its event handlers are
// named "engine.system.*", which FRust function names cannot be, and the Game UI session hands them to native code.
class SystemMenu final {
public:
    static constexpr const char* instance = "engine-system-menu";
    static constexpr const char* handlerPrefix = "engine.system.";
    enum class Action { none, changed, recenter, restore };

    // Adds the menu canvas and its styles to a game's definition. A game without Game UI starts from an empty one.
    static void AddTo(gameui::Definition& definition);
    // Turns the controls guide's bindings into lines of text, one per control.
    static juce::StringArray Describe(const engine::vr::GameplaySettings& settings);

    [[nodiscard]] bool isOpen(const gameui::Runtime& runtime) const;
    void toggle(gameui::Runtime& runtime, const engine::vr::GameplaySettings& settings);
    void close(gameui::Runtime& runtime);
    // Applies one menu event to `settings`. Returns what the caller must do next.
    Action handle(gameui::Runtime& runtime, const juce::String& handler, const gameui::Event& event,
                  engine::vr::GameplaySettings& settings);
    // Writes the current settings into the menu's controls and the guide's text.
    void refresh(gameui::Runtime& runtime, const engine::vr::GameplaySettings& settings);

private:
    void page(gameui::Runtime& runtime, bool settingsPage);
};
}
