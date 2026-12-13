#include "RuntimeAudioOutput.h"

#include <algorithm>

namespace ce::audio
{
bool RuntimeAudioOutput::Open()
{
    if (open_) return true;
    if (attempted_) return false; // one attempt: a machine without audio is not retried every frame
    attempted_ = true;
    const auto error = manager_.initialiseWithDefaultDevices(0, 2);
    if (error.isNotEmpty()) return false;
    manager_.addAudioCallback(this);
    open_ = manager_.getCurrentAudioDevice() != nullptr;
    return open_;
}

void RuntimeAudioOutput::Close()
{
    if (!open_) return;
    manager_.removeAudioCallback(this);
    manager_.closeAudioDevice();
    open_ = false;
}

void RuntimeAudioOutput::audioDeviceAboutToStart(juce::AudioIODevice* device)
{
    sampleRate_ = device->getCurrentSampleRate();
    mixer_.SetDeviceRate(sampleRate_);   // streamed voices started from now on are prepared for this rate
    scratch_.setSize(2, std::max(512, device->getCurrentBufferSizeSamples() * 2));
}

void RuntimeAudioOutput::audioDeviceIOCallbackWithContext(const float* const*, int, float* const* outputs, int outputCount, int frames,
                                                          const juce::AudioIODeviceCallbackContext&)
{
    frames = std::min(frames, scratch_.getNumSamples());
    scratch_.clear();
    mixer_.Render(scratch_, frames, sampleRate_);
    for (int channel = 0; channel < outputCount; ++channel) {
        if (outputs[channel] == nullptr) continue;
        // Stereo goes to the first two channels; further channels stay silent.
        if (channel < 2) juce::FloatVectorOperations::copy(outputs[channel], scratch_.getReadPointer(channel), frames);
        else juce::FloatVectorOperations::clear(outputs[channel], frames);
    }
}
} // namespace ce::audio
