#pragma once

#include "Gameplay/WorldSession.h"
#include "PresentationState.h"

namespace ce { class ViewportComponent; }
namespace ce::gameui { class Session; }
namespace ce::vr
{
bool SimulationEnabled();

class GameplayVr final {
public:
    struct Hooks {
        std::function<void(const engine::vr::Tracking&)> tracking;
        std::function<bool(engine::vr::Command,int,const engine::vr::Tracking&)> request;
        std::function<juce::var()> receipt;
    };

    GameplayVr(ViewportComponent&,gameui::Session&);
    void start(engine::vr::GameplaySettings,bool requested,bool simulated);
    void stop();
    std::optional<gameplay::Input> update(engine::Vec3 anchor,float yaw,const Hooks& hooks={});
    juce::var inspect() const;
    bool isSimulated() const { return simulated_; }
    bool inject(const juce::var&);

private:
    juce::var command(const juce::String&,const juce::var&);
    ViewportComponent& viewport_;
    gameui::Session& ui_;
    engine::vr::Rig rig_;
    GameplayFrame frame_;
    engine::vr::Controls controls_;
    engine::vr::FrameState fixture_;
    std::array<PointerHint,2> pointers_;
    juce::var receipt_;
    std::chrono::steady_clock::time_point lastUpdate_;
    std::int64_t processingUs_{};
    bool requested_{}, simulated_{}, display_{};
};
}
