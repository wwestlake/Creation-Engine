#pragma once

#include "Gameplay/WorldSession.h"
#include "PresentationState.h"
#include "SystemMenu.h"
#include "Character/TrackedBody.h"

namespace ce { class ViewportComponent; }
namespace ce::gameui { class Session; }
namespace ce::vr
{
bool SimulationEnabled();

class GameplayVr final {
public:
    struct SurfaceHit { float distance{}; bool actionable{}, grabbable{}; float normalY{1.0f}; bool movable{}; };
    struct Hooks {
        std::function<void(const engine::vr::Tracking&)> tracking;
        std::function<bool(engine::vr::Command,int,const engine::vr::Tracking&)> request;
        std::function<juce::var()> receipt;
        // A game-declared action went down (vr.action.<name>): name, hand and the tracking sample. Optional.
        std::function<bool(const juce::String&,int,const engine::vr::Tracking&)> action;
        std::function<std::optional<SurfaceHit>(engine::Vec3,engine::Vec3,float)> surface;
    };

    GameplayVr(ViewportComponent&,gameui::Session&);
    void start(engine::vr::GameplaySettings,bool requested,bool simulated);
    void stop();
    // Re-reads the player's facing and position on the next frame (after a scene change or a server-placed spawn).
    void recenter() { rig_.recenter(); }
    void setEyeAhead(float metres) { rig_.setEyeAhead(metres); }
    [[nodiscard]] const engine::vr::Tracking& tracking() const noexcept { return controls_.tracking; }
    // The tracking the player's own body is posed from: tracking() with glitch jumps and short losses held (docs/PLAYER_BODY.md §5).
    [[nodiscard]] const engine::vr::Tracking& bodyTracking() const noexcept { return bodyTracking_; }
    // Physical-height calibration for the body: the player's standing eye height from the configured height.
    [[nodiscard]] character::BodyCalibration bodyCalibration(float feetY, float avatarEye) const noexcept
    {
        return { std::max(0.5f, rig_.settings().height - 0.1f), avatarEye, feetY };
    }
    [[nodiscard]] bool isDisplayed() const noexcept { return display_; }
    // An immersive-only game with no headset to be found lets the desktop controls drive the player instead of ignoring them.
    void setDesktopFallback(bool on) noexcept { desktopFallback_ = on; }
    // { trigger, grip } of the left and right controllers this frame, 0..1: how far the body's fingers curl.
    [[nodiscard]] std::array<std::array<float,2>,2> handCurls() const noexcept
    {
        return {{ { pointers_[0].trigger, pointers_[0].grip }, { pointers_[1].trigger, pointers_[1].grip } }};
    }
    // A hand busy with body equipment (docs/EQUIPMENT.md): its grip does not also grab world objects.
    void setHandClaimed(int hand,bool claimed) { if (hand>=0 && hand<2) claimed_[static_cast<std::size_t>(hand)]=claimed; }
    std::optional<gameplay::Input> update(engine::Vec3 anchor,float yaw,const Hooks& hooks={});
    juce::var inspect(bool includeUi=false) const;
    juce::var inspectSummary() const;
    bool isSimulated() const { return simulated_; }
    bool inject(const juce::var&);
    // The player's own control choices, kept apart from the game's defaults. load returns saved text (empty when none);
    // save stores text, and an empty text forgets the player's choices.
    struct Preferences {
        std::function<juce::String()> load;
        std::function<void(const juce::String&)> save;
    };
    void setPreferences(Preferences preferences) { preferences_=std::move(preferences); }
    [[nodiscard]] bool wantsSystemMenu() const { return requested_; }

private:
    juce::var command(const juce::String&,const juce::var&);
    void systemEvent(const juce::String& handler,const gameui::Event& event);
    void toggleSystemMenu(engine::Vec3 anchor);
    void applyPreferences(engine::vr::GameplaySettings& settings) const;
    void savePreferences();
    ViewportComponent& viewport_;
    gameui::Session& ui_;
    engine::vr::Rig rig_;
    engine::vr::GameplaySettings defaults_;
    SystemMenu menu_;
    Preferences preferences_;
    GameplayFrame frame_;
    engine::vr::Controls controls_;
    engine::vr::Tracking bodyTracking_;
    character::TrackingGuard guard_;
    engine::vr::FrameState fixture_;
    std::array<PointerHint,2> pointers_;
    juce::var receipt_;
    std::chrono::steady_clock::time_point lastUpdate_;
    std::int64_t processingUs_{};
    bool requested_{}, simulated_{}, display_{}, desktopFallback_{};
    std::array<bool,2> claimed_{}, hovering_{}, teleportValid_{};
};
}
