#pragma once

#include <array>
#include <memory>

#include <juce_core/juce_core.h>

#include "Input/InputActionSystem.h"

namespace ce::input
{
// Gamepads through XInput (Xbox-layout controllers; most PC gamepads offer this mode). docs/GAMEPAD.md.
// The first connected controller (slots 0-3) drives the bindings. State is read once per poll; a missing controller is
// looked for again every 2 seconds (XInput is slow to answer for an empty slot).
//
// ControllerButton codes: 0 A, 1 B, 2 X, 3 Y, 4 left bumper, 5 right bumper, 6 Back/View, 7 Start/Menu, 8 left stick press,
// 9 right stick press, 10 d-pad up, 11 d-pad down, 12 d-pad left, 13 d-pad right.
// ControllerAxis codes are half-axes, each 0..1000 past its dead zone: 0 left stick right, 1 left stick left, 2 left stick up,
// 3 left stick down, 4 right stick right, 5 right stick left, 6 right stick up, 7 right stick down, 8 left trigger,
// 9 right trigger. ("Move Left" and "Move Right" are two actions; a script subtracts them.)
class XInputControllerBackend final : public InputControllerBackend
{
public:
    static constexpr int kButtons = 14;
    static constexpr int kAxes = 10;

    void Poll() override;
    bool IsConnected() const override { return slot_ >= 0; }
    bool Button(int index) const override { return index >= 0 && index < kButtons && buttons_[static_cast<std::size_t>(index)]; }
    int AxisPerMille(int index) const override { return index >= 0 && index < kAxes ? axes_[static_cast<std::size_t>(index)] : 0; }
    [[nodiscard]] int Slot() const { return slot_; }

private:
    int slot_ = -1;
    double nextSearchMs_ = 0.0;
    std::array<bool, kButtons> buttons_{};
    std::array<int, kAxes> axes_{};
};

// The controller backend for this platform: XInput on Windows, none elsewhere.
std::unique_ptr<InputControllerBackend> MakePlatformControllerBackend();

// "A", "Left stick left", ... for the bindings window; empty for an unknown code.
juce::String ControllerButtonName(int code);
juce::String ControllerAxisName(int code);
} // namespace ce::input
