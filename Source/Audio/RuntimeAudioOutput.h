#pragma once

#include <juce_audio_devices/juce_audio_devices.h>

#include "RuntimeMixer.h"

namespace ce::audio
{
// Plays a RuntimeMixer through the default output device. The device is opened only once a game has something to play (a game
// with no sound never claims the system's audio output) and a machine with no device simply stays silent: the mixer keeps running.
class RuntimeAudioOutput final : private juce::AudioIODeviceCallback
{
public:
    explicit RuntimeAudioOutput(RuntimeMixer& mixer) : mixer_(mixer) {}
    ~RuntimeAudioOutput() override { Close(); }

    // Opens the device if it is not open. False (and stays closed) when there is no usable output.
    bool Open();
    void Close();
    [[nodiscard]] bool IsOpen() const noexcept { return open_; }

private:
    void audioDeviceIOCallbackWithContext(const float* const*, int, float* const* outputs, int outputCount, int frames,
                                          const juce::AudioIODeviceCallbackContext&) override;
    void audioDeviceAboutToStart(juce::AudioIODevice* device) override;
    void audioDeviceStopped() override {}

    RuntimeMixer& mixer_;
    juce::AudioDeviceManager manager_;
    juce::AudioBuffer<float> scratch_;
    double sampleRate_ = 48000.0;
    bool open_ = false;
    bool attempted_ = false;
};
} // namespace ce::audio
