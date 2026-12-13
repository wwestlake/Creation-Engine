#include "Input/XInputControllerBackend.h"

#if JUCE_WINDOWS
 #define WIN32_LEAN_AND_MEAN
 #define NOMINMAX
 #include <windows.h>
 #include <Xinput.h>
 #pragma comment(lib, "Xinput.lib")
#endif

namespace ce::input
{
namespace
{
#if JUCE_WINDOWS
constexpr WORD kButtonMasks[XInputControllerBackend::kButtons] = {
    XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_Y, XINPUT_GAMEPAD_LEFT_SHOULDER,
    XINPUT_GAMEPAD_RIGHT_SHOULDER, XINPUT_GAMEPAD_BACK, XINPUT_GAMEPAD_START, XINPUT_GAMEPAD_LEFT_THUMB,
    XINPUT_GAMEPAD_RIGHT_THUMB, XINPUT_GAMEPAD_DPAD_UP, XINPUT_GAMEPAD_DPAD_DOWN, XINPUT_GAMEPAD_DPAD_LEFT,
    XINPUT_GAMEPAD_DPAD_RIGHT };

// A stick component past its dead zone, rescaled so the edge of the dead zone is 0 and full deflection is 1000.
int StickPerMille(SHORT value, int deadZone)
{
    const int magnitude = std::abs(static_cast<int>(value));
    if (magnitude <= deadZone) return 0;
    return juce::jlimit(0, 1000, (magnitude - deadZone) * 1000 / (32767 - deadZone)) * (value < 0 ? -1 : 1);
}

int TriggerPerMille(BYTE value)
{
    if (value <= XINPUT_GAMEPAD_TRIGGER_THRESHOLD) return 0;
    return (static_cast<int>(value) - XINPUT_GAMEPAD_TRIGGER_THRESHOLD) * 1000 / (255 - XINPUT_GAMEPAD_TRIGGER_THRESHOLD);
}
#endif
}

void XInputControllerBackend::Poll()
{
    buttons_.fill(false);
    axes_.fill(0);
#if JUCE_WINDOWS
    XINPUT_STATE state{};
    if (slot_ >= 0 && XInputGetState(static_cast<DWORD>(slot_), &state) != ERROR_SUCCESS) slot_ = -1;
    if (slot_ < 0) {
        const double now = juce::Time::getMillisecondCounterHiRes();
        if (now < nextSearchMs_) return;
        nextSearchMs_ = now + 2000.0;
        for (DWORD slot = 0; slot < XUSER_MAX_COUNT; ++slot)
            if (XInputGetState(slot, &state) == ERROR_SUCCESS) { slot_ = static_cast<int>(slot); break; }
        if (slot_ < 0) return;
    }
    const auto& pad = state.Gamepad;
    for (int i = 0; i < kButtons; ++i) buttons_[static_cast<std::size_t>(i)] = (pad.wButtons & kButtonMasks[i]) != 0;
    const auto half = [this](int index, int value) {
        axes_[static_cast<std::size_t>(index)] = juce::jmax(0, value);
        axes_[static_cast<std::size_t>(index + 1)] = juce::jmax(0, -value);
    };
    half(0, StickPerMille(pad.sThumbLX, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE));
    half(2, StickPerMille(pad.sThumbLY, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE));
    half(4, StickPerMille(pad.sThumbRX, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE));
    half(6, StickPerMille(pad.sThumbRY, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE));
    axes_[8] = TriggerPerMille(pad.bLeftTrigger);
    axes_[9] = TriggerPerMille(pad.bRightTrigger);
#endif
}

std::unique_ptr<InputControllerBackend> MakePlatformControllerBackend()
{
#if JUCE_WINDOWS
    return std::make_unique<XInputControllerBackend>();
#else
    return std::make_unique<NullControllerBackend>();
#endif
}

juce::String ControllerButtonName(int code)
{
    static const char* names[] = { "A", "B", "X", "Y", "Left bumper", "Right bumper", "Back", "Start", "Left stick press",
                                   "Right stick press", "D-pad up", "D-pad down", "D-pad left", "D-pad right" };
    return code >= 0 && code < XInputControllerBackend::kButtons ? juce::String(names[code]) : juce::String();
}

juce::String ControllerAxisName(int code)
{
    static const char* names[] = { "Left stick right", "Left stick left", "Left stick up", "Left stick down", "Right stick right",
                                   "Right stick left", "Right stick up", "Right stick down", "Left trigger", "Right trigger" };
    return code >= 0 && code < XInputControllerBackend::kAxes ? juce::String(names[code]) : juce::String();
}
} // namespace ce::input
