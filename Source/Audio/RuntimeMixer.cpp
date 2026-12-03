#include "RuntimeMixer.h"

#include <algorithm>
#include <cmath>

#include <juce_audio_formats/juce_audio_formats.h>

namespace ce::audio
{
namespace
{
constexpr long long maximumClipSamples = 44100LL * 300;

void Gains(const float* listener, const float* forward, float x, float y, float z, float minDistance, float maxDistance, float& left, float& right)
{
    const float dx = x - listener[0], dy = y - listener[1], dz = z - listener[2];
    const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
    // Inverse-distance rolloff from the reference distance, fading to silence at the maximum so far voices cost nothing audible.
    const float clamped = std::clamp(distance, minDistance, maxDistance);
    float attenuation = minDistance / clamped;
    if (distance >= maxDistance) attenuation = 0.0f;
    else if (maxDistance > minDistance) attenuation *= 1.0f - std::pow((clamped - minDistance) / (maxDistance - minDistance), 4.0f);
    // The listener's right-hand side in the horizontal plane (up is +Y).
    float rx = -forward[2], rz = forward[0];
    const float rl = std::sqrt(rx * rx + rz * rz);
    float pan = 0.0f;
    if (rl > 1.0e-4f && distance > 0.05f) {
        rx /= rl; rz /= rl;
        pan = std::clamp((dx * rx + dz * rz) / distance, -1.0f, 1.0f);
    }
    const float angle = (pan + 1.0f) * juce::MathConstants<float>::pi * 0.25f; // equal power
    left = attenuation * std::cos(angle);
    right = attenuation * std::sin(angle);
}
} // namespace

bool RuntimeMixer::LoadClip(const std::string& name, const void* data, std::size_t size)
{
    if (name.empty() || data == nullptr || size == 0 || size > 128u * 1024u * 1024u) return false;
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(std::make_unique<juce::MemoryInputStream>(data, size, false)));
    if (!reader || reader->lengthInSamples < 1 || reader->numChannels < 1 || reader->sampleRate < 8000.0) return false;
    if (reader->lengthInSamples > maximumClipSamples * static_cast<long long>(std::max(1.0, reader->sampleRate / 44100.0))) return false;
    const auto count = static_cast<int>(reader->lengthInSamples);
    auto samples = std::make_shared<juce::AudioBuffer<float>>(static_cast<int>(std::min<unsigned>(reader->numChannels, 2)), count);
    if (!reader->read(samples.get(), 0, count, 0, true, reader->numChannels > 1)) return false;
    std::lock_guard lock(mutex_);
    if (clips_.size() >= maximumClips && clips_.find(name) == clips_.end()) return false;
    clips_[name] = {std::move(samples), reader->sampleRate};
    return true;
}

bool RuntimeMixer::HasClip(const std::string& name) const
{
    std::lock_guard lock(mutex_);
    return clips_.count(name) != 0;
}

void RuntimeMixer::SetListener(float x, float y, float z, float fx, float fy, float fz)
{
    std::lock_guard lock(mutex_);
    listener_[0] = x; listener_[1] = y; listener_[2] = z;
    forward_[0] = fx; forward_[1] = fy; forward_[2] = fz;
}

void RuntimeMixer::SetMasterGain(float gain) { std::lock_guard lock(mutex_); master_ = std::clamp(gain, 0.0f, 4.0f); }
void RuntimeMixer::SetBusGain(Bus bus, float gain) { std::lock_guard lock(mutex_); bus_[static_cast<int>(bus)] = std::clamp(gain, 0.0f, 4.0f); }

std::int64_t RuntimeMixer::Play(const std::string& clip, float x, float y, float z)
{
    std::lock_guard lock(mutex_);
    const auto found = clips_.find(clip);
    if (found == clips_.end()) return -1;
    if (voices_.size() >= maximumVoices) {
        // Steal the voice that is currently the quietest.
        const auto quietest = std::min_element(voices_.begin(), voices_.end(), [](const Voice& a, const Voice& b) {
            return a.levelLeft + a.levelRight < b.levelLeft + b.levelRight; });
        voices_.erase(quietest);
    }
    Voice voice;
    voice.handle = nextHandle_++;
    voice.samples = found->second.samples;
    voice.clipRate = found->second.sampleRate;
    voice.x = x; voice.y = y; voice.z = z;
    voices_.push_back(std::move(voice));
    return voices_.back().handle;
}

bool RuntimeMixer::Stop(std::int64_t handle)
{
    std::lock_guard lock(mutex_);
    const auto found = std::find_if(voices_.begin(), voices_.end(), [handle](const Voice& v) { return v.handle == handle; });
    if (found == voices_.end()) return false;
    voices_.erase(found);
    return true;
}

bool RuntimeMixer::Move(std::int64_t handle, float x, float y, float z)
{
    std::lock_guard lock(mutex_);
    for (auto& voice : voices_)
        if (voice.handle == handle) { voice.x = x; voice.y = y; voice.z = z; return true; }
    return false;
}

bool RuntimeMixer::Set(std::int64_t handle, const std::string& key, double value)
{
    if (!std::isfinite(value)) return false;
    std::lock_guard lock(mutex_);
    for (auto& voice : voices_) {
        if (voice.handle != handle) continue;
        if (key == "gain") voice.gain = static_cast<float>(std::clamp(value, 0.0, 4.0));
        else if (key == "pitch") voice.pitch = static_cast<float>(std::clamp(value, 0.25, 4.0));
        else if (key == "loop") voice.loop = value != 0.0;
        else if (key == "spatial") voice.spatial = value != 0.0;
        else if (key == "min_distance") voice.minDistance = static_cast<float>(std::clamp(value, 0.1, 1000.0));
        else if (key == "max_distance") voice.maxDistance = static_cast<float>(std::clamp(value, 0.2, 5000.0));
        else if (key == "bus") { if (value < 0 || value >= busCount) return false; voice.bus = static_cast<Bus>(static_cast<int>(value)); }
        else return false;
        if (voice.maxDistance <= voice.minDistance) voice.maxDistance = voice.minDistance + 0.1f;
        return true;
    }
    return false;
}

void RuntimeMixer::Release()
{
    std::lock_guard lock(mutex_);
    for (auto& voice : voices_) voice.held = false;
}

void RuntimeMixer::StopAll()
{
    std::lock_guard lock(mutex_);
    voices_.clear();
}

std::size_t RuntimeMixer::VoiceCount() const
{
    std::lock_guard lock(mutex_);
    return voices_.size();
}

bool RuntimeMixer::VoiceLevels(std::int64_t handle, float& left, float& right) const
{
    std::lock_guard lock(mutex_);
    for (const auto& voice : voices_)
        if (voice.handle == handle) { left = voice.levelLeft; right = voice.levelRight; return true; }
    return false;
}

void RuntimeMixer::Render(juce::AudioBuffer<float>& output, int frames, double sampleRate)
{
    std::lock_guard lock(mutex_);
    frames = std::min(frames, output.getNumSamples());
    if (output.getNumChannels() < 2 || frames <= 0 || sampleRate <= 0.0) return;
    auto* outLeft = output.getWritePointer(0);
    auto* outRight = output.getWritePointer(1);
    for (auto& voice : voices_) {
        voice.levelLeft = voice.levelRight = 0.0f;
        if (voice.held || !voice.samples) continue;
        float left = 1.0f, right = 1.0f;
        if (voice.spatial) Gains(listener_, forward_, voice.x, voice.y, voice.z, voice.minDistance, voice.maxDistance, left, right);
        const float busGain = bus_[static_cast<int>(voice.bus)] * master_ * voice.gain;
        left *= busGain; right *= busGain;
        if (!voice.started) { voice.lastLeft = left; voice.lastRight = right; voice.started = true; }
        const int length = voice.samples->getNumSamples();
        const bool stereoSource = voice.samples->getNumChannels() > 1 && !voice.spatial;
        const auto* a = voice.samples->getReadPointer(0);
        const auto* b = voice.samples->getNumChannels() > 1 ? voice.samples->getReadPointer(1) : a;
        const double step = voice.clipRate / sampleRate * voice.pitch;
        for (int i = 0; i < frames; ++i) {
            auto index = static_cast<int>(voice.position);
            if (index >= length) {
                if (!voice.loop) { voice.position = length; break; }
                voice.position = std::fmod(voice.position, static_cast<double>(length));
                index = static_cast<int>(voice.position);
            }
            const auto next = voice.loop ? (index + 1) % length : std::min(index + 1, length - 1);
            const float fraction = static_cast<float>(voice.position - index);
            const float sa = a[index] + (a[next] - a[index]) * fraction;
            const float sb = b[index] + (b[next] - b[index]) * fraction;
            const float mono = (sa + sb) * 0.5f;
            const float ramp = static_cast<float>(i) / static_cast<float>(frames); // gains glide over the block: no zipper noise
            const float gl = voice.lastLeft + (left - voice.lastLeft) * ramp;
            const float gr = voice.lastRight + (right - voice.lastRight) * ramp;
            const float l = (stereoSource ? sa : mono) * gl, r = (stereoSource ? sb : mono) * gr;
            outLeft[i] += l;
            outRight[i] += r;
            voice.levelLeft = std::max(voice.levelLeft, std::abs(l));
            voice.levelRight = std::max(voice.levelRight, std::abs(r));
            voice.position += step;
        }
        voice.lastLeft = left;
        voice.lastRight = right;
    }
    voices_.erase(std::remove_if(voices_.begin(), voices_.end(), [](const Voice& v) {
        return !v.held && !v.loop && v.samples && v.position >= v.samples->getNumSamples(); }), voices_.end());
    float peak = 0.0f;
    for (int i = 0; i < frames; ++i) {
        outLeft[i] = std::clamp(outLeft[i], -1.0f, 1.0f);
        outRight[i] = std::clamp(outRight[i], -1.0f, 1.0f);
        peak = std::max({peak, std::abs(outLeft[i]), std::abs(outRight[i])});
    }
    lastPeak_ = peak;
}
} // namespace ce::audio
