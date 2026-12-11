#include "RuntimeMixer.h"

#include <algorithm>
#include <cmath>

#include <juce_audio_formats/juce_audio_formats.h>

namespace ce::audio
{
namespace
{
constexpr long long maximumClipSamples = 44100LL * 300;
constexpr double streamAboveSeconds = 20.0;     // longer clips are streamed rather than decoded whole
constexpr float filterOpen = 19500.0f;          // a low-pass at or above this is off
constexpr float highpassOff = 12.0f;            // a high-pass at or below this is off
constexpr float occludedCutoff = 600.0f;        // full occlusion's low-pass
constexpr double velocityWindow = 0.004;        // seconds between velocity samples (several moves in one frame count as one)
constexpr double velocityStale = 0.25;          // a voice that has not moved for this long is standing still
constexpr float teleportSpeed = 250.0f;         // faster than this is a jump (respawn, new origin), not movement

// Distance attenuation (inverse from the reference distance, fading to silence at the maximum so far voices cost nothing
// audible) and an equal-power pan from the listener's right-hand side in the horizontal plane (up is +Y).
void Gains(const float* listener, const float* forward, float x, float y, float z, float minDistance, float maxDistance,
           float& left, float& right, float& attenuation)
{
    const float dx = x - listener[0], dy = y - listener[1], dz = z - listener[2];
    const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
    const float clamped = std::clamp(distance, minDistance, maxDistance);
    attenuation = minDistance / clamped;
    if (distance >= maxDistance) attenuation = 0.0f;
    else if (maxDistance > minDistance) attenuation *= 1.0f - std::pow((clamped - minDistance) / (maxDistance - minDistance), 4.0f);
    float rx = -forward[2], rz = forward[0];
    const float rl = std::sqrt(rx * rx + rz * rz);
    float pan = 0.0f;
    if (rl > 1.0e-4f && distance > 0.05f) {
        rx /= rl; rz /= rl;
        pan = std::clamp((dx * rx + dz * rz) / distance, -1.0f, 1.0f);
    }
    const float angle = (pan + 1.0f) * juce::MathConstants<float>::pi * 0.25f;
    left = attenuation * std::cos(angle);
    right = attenuation * std::sin(angle);
}

float Glide(float value, float target, float amount) { return value + (target - value) * std::clamp(amount, 0.0f, 1.0f); }
} // namespace

// The decoder chain of one streamed voice: the encoded clip in memory, a reader, a buffer filled ahead on the mixer's
// background thread, and a resampler for the device rate, pitch and Doppler. Members are destroyed in reverse order.
struct RuntimeMixer::Stream
{
    std::shared_ptr<juce::MemoryBlock> encoded;
    std::unique_ptr<juce::AudioFormatReaderSource> reader;
    std::unique_ptr<juce::BufferingAudioSource> buffered;
    std::unique_ptr<juce::ResamplingAudioSource> resampler;
};

void RuntimeMixer::Biquad::Design(bool lowPass, double sampleRate, double frequency)
{
    const double w = juce::MathConstants<double>::twoPi * std::clamp(frequency, 10.0, sampleRate * 0.45) / sampleRate;
    const double cosw = std::cos(w), alpha = std::sin(w) / (2.0 * 0.7071067811865476);
    const double a0 = 1.0 + alpha;
    const double b1v = lowPass ? 1.0 - cosw : -(1.0 + cosw);
    const double b0v = lowPass ? (1.0 - cosw) * 0.5 : (1.0 + cosw) * 0.5;
    b0 = static_cast<float>(b0v / a0);
    b1 = static_cast<float>(b1v / a0);
    b2 = b0;
    a1 = static_cast<float>(-2.0 * cosw / a0);
    a2 = static_cast<float>((1.0 - alpha) / a0);
}

void RuntimeMixer::Biquad::Process(float& left, float& right)
{
    // Transposed direct form II.
    const float yl = b0 * left + l1;
    l1 = b1 * left - a1 * yl + l2;
    l2 = b2 * left - a2 * yl;
    const float yr = b0 * right + r1;
    r1 = b1 * right - a1 * yr + r2;
    r2 = b2 * right - a2 * yr;
    left = yl;
    right = yr;
}

RuntimeMixer::RuntimeMixer() : streamThread_(std::make_unique<juce::TimeSliceThread>("Runtime audio streaming"))
{
    streamThread_->startThread();
    juce::Reverb::Parameters dry;   // silent until a zone sets a space (juce::Reverb starts at its own defaults otherwise)
    dry.wetLevel = 0.0f;
    dry.dryLevel = 0.0f;
    reverb_.setParameters(dry);
    reverb_.setSampleRate(deviceRate_);
    reverbRate_ = deviceRate_;
}

RuntimeMixer::~RuntimeMixer()
{
    {
        std::lock_guard lock(mutex_);
        voices_.clear();   // streamed voices leave the thread before it stops
    }
    streamThread_->stopThread(2000);
}

double RuntimeMixer::Now() { return juce::Time::getMillisecondCounterHiRes() / 1000.0; }

bool RuntimeMixer::LoadClip(const std::string& name, const void* data, std::size_t size, bool stream)
{
    if (name.empty() || data == nullptr || size == 0 || size > 128u * 1024u * 1024u) return false;
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(std::make_unique<juce::MemoryInputStream>(data, size, false)));
    if (!reader || reader->lengthInSamples < 1 || reader->numChannels < 1 || reader->sampleRate < 8000.0) return false;
    Clip clip;
    clip.sampleRate = reader->sampleRate;
    if (stream || static_cast<double>(reader->lengthInSamples) / reader->sampleRate > streamAboveSeconds) {
        clip.encoded = std::make_shared<juce::MemoryBlock>(data, size);
    } else {
        if (reader->lengthInSamples > maximumClipSamples * static_cast<long long>(std::max(1.0, reader->sampleRate / 44100.0))) return false;
        const auto count = static_cast<int>(reader->lengthInSamples);
        clip.samples = std::make_shared<juce::AudioBuffer<float>>(static_cast<int>(std::min<unsigned>(reader->numChannels, 2)), count);
        if (!reader->read(clip.samples.get(), 0, count, 0, true, reader->numChannels > 1)) return false;
    }
    std::lock_guard lock(mutex_);
    if (clips_.size() >= maximumClips && clips_.find(name) == clips_.end()) return false;
    clips_[name] = std::move(clip);
    return true;
}

bool RuntimeMixer::HasClip(const std::string& name) const
{
    std::lock_guard lock(mutex_);
    return clips_.count(name) != 0;
}

bool RuntimeMixer::IsStreamed(const std::string& name) const
{
    std::lock_guard lock(mutex_);
    const auto found = clips_.find(name);
    return found != clips_.end() && found->second.encoded != nullptr;
}

void RuntimeMixer::Sample(float* velocity, float* sample, double& sampledAt, const float* position)
{
    const double now = Now();
    const double dt = now - sampledAt;
    if (sampledAt > 0.0 && dt < velocityWindow) return;   // several moves inside one frame: measure across them
    float measured[3]{};
    if (sampledAt > 0.0 && dt < 0.5) {
        for (int i = 0; i < 3; ++i) measured[i] = static_cast<float>((position[i] - sample[i]) / dt);
        const float speed = std::sqrt(measured[0] * measured[0] + measured[1] * measured[1] + measured[2] * measured[2]);
        if (speed > teleportSpeed) measured[0] = measured[1] = measured[2] = 0.0f;
    }
    for (int i = 0; i < 3; ++i) {
        velocity[i] = sampledAt > 0.0 ? Glide(velocity[i], measured[i], 0.5f) : 0.0f;   // light smoothing against frame jitter
        sample[i] = position[i];
    }
    sampledAt = now;
}

void RuntimeMixer::SetListener(float x, float y, float z, float fx, float fy, float fz)
{
    std::lock_guard lock(mutex_);
    listener_[0] = x; listener_[1] = y; listener_[2] = z;
    forward_[0] = fx; forward_[1] = fy; forward_[2] = fz;
    Sample(listenerVelocity_, listenerSample_, listenerSampledAt_, listener_);
}

void RuntimeMixer::SetMasterGain(float gain) { std::lock_guard lock(mutex_); master_ = std::clamp(gain, 0.0f, 4.0f); }
void RuntimeMixer::SetBusGain(Bus bus, float gain) { std::lock_guard lock(mutex_); bus_[static_cast<int>(bus)] = std::clamp(gain, 0.0f, 4.0f); }

void RuntimeMixer::SetReverb(float roomSize, float damping, float wet, float width)
{
    std::lock_guard lock(mutex_);
    reverbSettings_ = {std::clamp(roomSize, 0.0f, 1.0f), std::clamp(damping, 0.0f, 1.0f), std::clamp(wet, 0.0f, 1.0f), std::clamp(width, 0.0f, 1.0f)};
}

RuntimeMixer::ReverbInfo RuntimeMixer::Reverb() const
{
    std::lock_guard lock(mutex_);
    return reverbSettings_;
}

void RuntimeMixer::SetDeviceRate(double sampleRate)
{
    std::lock_guard lock(mutex_);
    if (sampleRate > 0.0) deviceRate_ = sampleRate;
}

std::int64_t RuntimeMixer::Play(const std::string& clip, float x, float y, float z)
{
    Clip found;
    double rate = 48000.0;
    {
        std::lock_guard lock(mutex_);
        const auto entry = clips_.find(clip);
        if (entry == clips_.end()) return -1;
        found = entry->second;
        rate = deviceRate_;
        if (found.encoded) {
            const auto streaming = std::count_if(voices_.begin(), voices_.end(), [](const Voice& v) { return v.stream != nullptr; });
            if (static_cast<std::size_t>(streaming) >= maximumStreamingVoices) return -1;
        }
    }
    std::unique_ptr<Stream> stream;
    if (found.encoded) {
        // Prepared outside the lock: the buffer fills its first quarter second before this returns.
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        auto* reader = formats.createReaderFor(std::make_unique<juce::MemoryInputStream>(found.encoded->getData(), found.encoded->getSize(), false));
        if (reader == nullptr) return -1;
        stream = std::make_unique<Stream>();
        stream->encoded = found.encoded;
        stream->reader = std::make_unique<juce::AudioFormatReaderSource>(reader, true);
        stream->buffered = std::make_unique<juce::BufferingAudioSource>(stream->reader.get(), *streamThread_, false,
                                                                         static_cast<int>(found.sampleRate * 2.0), 2);
        stream->resampler = std::make_unique<juce::ResamplingAudioSource>(stream->buffered.get(), false, 2);
        stream->resampler->setResamplingRatio(found.sampleRate / rate);
        stream->resampler->prepareToPlay(1024, rate);
    }
    std::lock_guard lock(mutex_);
    if (voices_.size() >= maximumVoices) {
        // Steal the voice that is currently the quietest.
        const auto quietest = std::min_element(voices_.begin(), voices_.end(), [](const Voice& a, const Voice& b) {
            return a.levelLeft + a.levelRight < b.levelLeft + b.levelRight; });
        voices_.erase(quietest);
    }
    Voice voice;
    voice.handle = nextHandle_++;
    voice.clip = clip;
    voice.samples = found.samples;
    voice.stream = std::move(stream);
    voice.clipRate = found.sampleRate;
    voice.x = x; voice.y = y; voice.z = z;
    voice.sx = x; voice.sy = y; voice.sz = z;
    voice.sampledAt = Now();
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
        if (voice.handle == handle) {
            voice.x = x; voice.y = y; voice.z = z;
            float velocity[3]{voice.vx, voice.vy, voice.vz}, sample[3]{voice.sx, voice.sy, voice.sz};
            const float position[3]{x, y, z};
            Sample(velocity, sample, voice.sampledAt, position);
            voice.vx = velocity[0]; voice.vy = velocity[1]; voice.vz = velocity[2];
            voice.sx = sample[0]; voice.sy = sample[1]; voice.sz = sample[2];
            return true;
        }
    return false;
}

bool RuntimeMixer::Set(std::int64_t handle, const std::string& key, double value)
{
    if (!std::isfinite(value)) return false;
    std::lock_guard lock(mutex_);
    for (auto& voice : voices_) {
        if (voice.handle != handle) continue;
        const auto v = static_cast<float>(value);
        if (key == "gain") voice.gain = std::clamp(v, 0.0f, 4.0f);
        else if (key == "pitch") voice.pitch = std::clamp(v, 0.25f, 4.0f);
        else if (key == "loop") { voice.loop = value != 0.0; if (voice.stream) voice.stream->reader->setLooping(voice.loop); }
        else if (key == "spatial") voice.spatial = value != 0.0;
        else if (key == "min_distance") voice.minDistance = std::clamp(v, 0.1f, 1000.0f);
        else if (key == "max_distance") voice.maxDistance = std::clamp(v, 0.2f, 5000.0f);
        else if (key == "bus") { if (value < 0 || value >= busCount) return false; voice.bus = static_cast<Bus>(static_cast<int>(value)); }
        else if (key == "lowpass") voice.lowpass = std::clamp(v, 20.0f, 20000.0f);
        else if (key == "highpass") voice.highpass = std::clamp(v, 10.0f, 10000.0f);
        else if (key == "occlusion") voice.occlusionTarget = std::clamp(v, 0.0f, 1.0f);
        else if (key == "doppler") voice.dopplerScale = std::clamp(v, 0.0f, 4.0f);
        else if (key == "reverb") voice.reverbSend = std::clamp(v, 0.0f, 1.0f);
        else if (key == "fade_seconds") voice.fadeSeconds = std::clamp(v, 0.0f, 600.0f);
        else if (key == "fade_in") {
            if (v <= 0.0f) { voice.fade = voice.fadeTarget = 1.0f; voice.fadeRate = 0.0f; }
            else { voice.fade = 0.0f; voice.fadeTarget = 1.0f; voice.fadeRate = 1.0f / std::min(v, 600.0f); }
        } else if (key == "fade_out") {
            voice.fadeTarget = 0.0f;
            voice.stopAfterFade = true;
            voice.fadeRate = v <= 0.0f ? 1.0e6f : 1.0f / std::min(v, 600.0f);
        } else if (key == "fade_to") {
            voice.fadeTarget = std::clamp(v, 0.0f, 1.0f);
            voice.stopAfterFade = false;
            voice.fadeRate = voice.fadeSeconds <= 0.0f ? 1.0e6f : std::max(std::abs(voice.fadeTarget - voice.fade), 1.0e-3f) / voice.fadeSeconds;
        }
        else return false;
        if (voice.maxDistance <= voice.minDistance) voice.maxDistance = voice.minDistance + 0.1f;
        return true;
    }
    return false;
}

bool RuntimeMixer::SetZone(std::int64_t handle, float gain, float lowpassHz)
{
    std::lock_guard lock(mutex_);
    for (auto& voice : voices_)
        if (voice.handle == handle) {
            voice.zoneGain = std::clamp(gain, 0.0f, 1.0f);
            voice.zoneLowpass = std::clamp(lowpassHz, 20.0f, 20000.0f);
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

void RuntimeMixer::FadeOutBus(Bus bus, float seconds)
{
    std::lock_guard lock(mutex_);
    for (auto& voice : voices_)
        if (voice.bus == bus) {
            voice.fadeTarget = 0.0f;
            voice.stopAfterFade = true;
            voice.fadeRate = seconds <= 0.0f ? 1.0e6f : 1.0f / seconds;
        }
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

std::vector<RuntimeMixer::VoiceInfo> RuntimeMixer::Voices() const
{
    std::lock_guard lock(mutex_);
    std::vector<VoiceInfo> result;
    result.reserve(voices_.size());
    for (const auto& v : voices_) {
        VoiceInfo info;
        info.handle = v.handle; info.clip = v.clip;
        info.x = v.x; info.y = v.y; info.z = v.z;
        info.gain = v.gain; info.level = std::max(v.levelLeft, v.levelRight);
        info.occlusion = v.occlusion; info.doppler = v.doppler;
        info.lowpass = v.appliedLowpass > 0.0f ? v.appliedLowpass : v.lowpass;
        info.highpass = v.appliedHighpass > 0.0f ? v.appliedHighpass : v.highpass;
        info.reverb = v.lastSend; info.fade = v.fade;
        info.spatial = v.spatial; info.loop = v.loop; info.streamed = v.stream != nullptr; info.held = v.held;
        info.bus = static_cast<int>(v.bus);
        result.push_back(std::move(info));
    }
    return result;
}

bool RuntimeMixer::Finished(const Voice& voice)
{
    if (voice.held) return false;
    if (voice.stopAfterFade && voice.fade <= 0.0f) return true;
    if (voice.loop) return false;
    if (voice.stream) return voice.stream->buffered->getNextReadPosition() >= voice.stream->buffered->getTotalLength();
    return voice.samples && voice.position >= voice.samples->getNumSamples();
}

void RuntimeMixer::RenderVoice(Voice& voice, int frames, double sampleRate, float* outLeft, float* outRight, float* sendLeft, float* sendRight)
{
    voice.levelLeft = voice.levelRight = 0.0f;
    if (voice.held || (!voice.samples && !voice.stream)) return;
    const auto seconds = static_cast<float>(frames / sampleRate);
    const double now = Now();

    // Fades, occlusion and Doppler move once per block; the gains below glide across it.
    if (voice.fadeRate > 0.0f) {
        const float step = voice.fadeRate * seconds;
        voice.fade = voice.fade < voice.fadeTarget ? std::min(voice.fadeTarget, voice.fade + step) : std::max(voice.fadeTarget, voice.fade - step);
        if (voice.fade == voice.fadeTarget) voice.fadeRate = 0.0f;
    }
    voice.occlusion = Glide(voice.occlusion, voice.occlusionTarget, seconds * 8.0f);
    float dopplerTarget = 1.0f;
    if (voice.spatial && voice.dopplerScale > 0.0f) {
        const float dx = voice.x - listener_[0], dy = voice.y - listener_[1], dz = voice.z - listener_[2];
        const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (distance > 0.01f) {
            const float ux = dx / distance, uy = dy / distance, uz = dz / distance;   // listener -> voice
            const bool voiceMoving = now - voice.sampledAt < velocityStale;
            const bool listenerMoving = now - listenerSampledAt_ < velocityStale;
            // Positive: the voice moves away / the listener moves towards the voice.
            const float away = voiceMoving ? (voice.vx * ux + voice.vy * uy + voice.vz * uz) * voice.dopplerScale : 0.0f;
            const float towards = listenerMoving ? (listenerVelocity_[0] * ux + listenerVelocity_[1] * uy + listenerVelocity_[2] * uz) * voice.dopplerScale : 0.0f;
            const float limit = speedOfSound * 0.9f;
            dopplerTarget = std::clamp((speedOfSound + std::clamp(towards, -limit, limit)) / (speedOfSound + std::clamp(away, -limit, limit)), 0.5f, 2.0f);
        }
    }
    voice.doppler = Glide(voice.doppler, dopplerTarget, seconds * 10.0f);

    // Filters: the game's own cutoffs, occlusion's and the audio zones', whichever is lowest. Cutoffs glide.
    const float occlusionCutoff = 20000.0f * std::pow(occludedCutoff / 20000.0f, voice.occlusion);
    const float lowTarget = std::min({voice.lowpass, occlusionCutoff, voice.zoneLowpass});
    const float glide = std::clamp(seconds * 20.0f, 0.0f, 1.0f);
    voice.appliedLowpass = voice.appliedLowpass <= 0.0f ? lowTarget : voice.appliedLowpass * std::pow(lowTarget / voice.appliedLowpass, glide);
    voice.appliedHighpass = voice.appliedHighpass <= 0.0f ? voice.highpass : voice.appliedHighpass * std::pow(voice.highpass / voice.appliedHighpass, glide);
    const bool lowActive = voice.appliedLowpass < filterOpen, highActive = voice.appliedHighpass > highpassOff;
    if (lowActive) { if (!voice.lowActive) voice.low.Reset(); voice.low.Design(true, sampleRate, voice.appliedLowpass); }
    if (highActive) { if (!voice.highActive) voice.high.Reset(); voice.high.Design(false, sampleRate, voice.appliedHighpass); }
    voice.lowActive = lowActive;
    voice.highActive = highActive;

    float left = 1.0f, right = 1.0f, attenuation = 1.0f;
    if (voice.spatial) Gains(listener_, forward_, voice.x, voice.y, voice.z, voice.minDistance, voice.maxDistance, left, right, attenuation);
    const float occlusionGain = 1.0f - 0.75f * voice.occlusion;
    const float level = bus_[static_cast<int>(voice.bus)] * master_ * voice.gain * voice.fade * voice.zoneGain * occlusionGain;
    left *= level; right *= level;
    // The reverb hears a voice less quickly fading with distance than the dry sound, so far sounds are wetter.
    const bool defaultSend = voice.spatial && (voice.bus == Bus::sfx || voice.bus == Bus::ambient);
    const float send = (voice.reverbSend >= 0.0f ? voice.reverbSend : (defaultSend ? 1.0f : 0.0f)) * level * std::sqrt(attenuation);
    if (!voice.started) { voice.lastLeft = left; voice.lastRight = right; voice.lastSend = send; voice.started = true; }

    // The source block, before gain: stereo as recorded for a non-spatial stereo clip, else mono in both channels.
    auto* sourceLeft = voiceScratch_.getWritePointer(0);
    auto* sourceRight = voiceScratch_.getWritePointer(1);
    const double ratio = voice.clipRate / sampleRate * voice.pitch * voice.doppler;
    bool stereoSource = false;
    if (voice.stream) {
        voice.stream->resampler->setResamplingRatio(std::clamp(ratio, 0.05, 16.0));
        juce::AudioSourceChannelInfo info(&voiceScratch_, 0, frames);
        voice.stream->resampler->getNextAudioBlock(info);
        stereoSource = !voice.spatial;
    } else {
        const int length = voice.samples->getNumSamples();
        stereoSource = voice.samples->getNumChannels() > 1 && !voice.spatial;
        const auto* a = voice.samples->getReadPointer(0);
        const auto* b = voice.samples->getNumChannels() > 1 ? voice.samples->getReadPointer(1) : a;
        int i = 0;
        for (; i < frames; ++i) {
            auto index = static_cast<int>(voice.position);
            if (index >= length) {
                if (!voice.loop) { voice.position = length; break; }
                voice.position = std::fmod(voice.position, static_cast<double>(length));
                index = static_cast<int>(voice.position);
            }
            const auto next = voice.loop ? (index + 1) % length : std::min(index + 1, length - 1);
            const float fraction = static_cast<float>(voice.position - index);
            sourceLeft[i] = a[index] + (a[next] - a[index]) * fraction;
            sourceRight[i] = b[index] + (b[next] - b[index]) * fraction;
            voice.position += ratio;
        }
        for (; i < frames; ++i) sourceLeft[i] = sourceRight[i] = 0.0f;
    }

    for (int i = 0; i < frames; ++i) {
        float sl = sourceLeft[i], sr = sourceRight[i];
        if (!stereoSource) sl = sr = (sl + sr) * 0.5f;
        if (lowActive) voice.low.Process(sl, sr);
        if (highActive) voice.high.Process(sl, sr);
        const float ramp = static_cast<float>(i) / static_cast<float>(frames);   // gains glide over the block: no zipper noise
        const float l = sl * (voice.lastLeft + (left - voice.lastLeft) * ramp);
        const float r = sr * (voice.lastRight + (right - voice.lastRight) * ramp);
        const float s = voice.lastSend + (send - voice.lastSend) * ramp;
        outLeft[i] += l;
        outRight[i] += r;
        sendLeft[i] += sl * s;
        sendRight[i] += sr * s;
        voice.levelLeft = std::max(voice.levelLeft, std::abs(l));
        voice.levelRight = std::max(voice.levelRight, std::abs(r));
    }
    voice.lastLeft = left;
    voice.lastRight = right;
    voice.lastSend = send;
}

void RuntimeMixer::Render(juce::AudioBuffer<float>& output, int frames, double sampleRate)
{
    std::lock_guard lock(mutex_);
    frames = std::min(frames, output.getNumSamples());
    if (output.getNumChannels() < 2 || frames <= 0 || sampleRate <= 0.0) return;
    deviceRate_ = sampleRate;
    voiceScratch_.setSize(2, frames, false, false, true);
    sendScratch_.setSize(2, frames, false, false, true);
    sendScratch_.clear();
    auto* outLeft = output.getWritePointer(0);
    auto* outRight = output.getWritePointer(1);
    auto* sendLeft = sendScratch_.getWritePointer(0);
    auto* sendRight = sendScratch_.getWritePointer(1);
    for (auto& voice : voices_) RenderVoice(voice, frames, sampleRate, outLeft, outRight, sendLeft, sendRight);
    voices_.erase(std::remove_if(voices_.begin(), voices_.end(), [](const Voice& v) { return Finished(v); }), voices_.end());

    // The listener's space: one shared reverb fed by every voice's send (juce::dsp's FreeVerb design, as Station's Reverb
    // effect uses). Its parameters glide inside juce::Reverb, so zone changes do not click.
    if (reverbRate_ != sampleRate) { reverb_.setSampleRate(sampleRate); reverbRate_ = sampleRate; }
    juce::Reverb::Parameters parameters;
    parameters.roomSize = reverbSettings_.roomSize;
    parameters.damping = reverbSettings_.damping;
    parameters.wetLevel = reverbSettings_.wet;
    parameters.dryLevel = 0.0f;
    parameters.width = reverbSettings_.width;
    reverb_.setParameters(parameters);
    reverb_.processStereo(sendLeft, sendRight, frames);
    for (int i = 0; i < frames; ++i) { outLeft[i] += sendLeft[i]; outRight[i] += sendRight[i]; }

    float peak = 0.0f;
    for (int i = 0; i < frames; ++i) {
        outLeft[i] = std::clamp(outLeft[i], -1.0f, 1.0f);
        outRight[i] = std::clamp(outRight[i], -1.0f, 1.0f);
        peak = std::max({peak, std::abs(outLeft[i]), std::abs(outRight[i])});
    }
    lastPeak_ = peak;

    if (capturing_) {
        if (captureRate_ <= 0.0) {
            captureRate_ = sampleRate;
            capture_.setSize(2, static_cast<int>(captureSeconds_ * sampleRate), false, true, false);
            captureWritten_ = 0;
        }
        const int count = std::min(frames, capture_.getNumSamples() - captureWritten_);
        capture_.copyFrom(0, captureWritten_, outLeft, count);
        capture_.copyFrom(1, captureWritten_, outRight, count);
        captureWritten_ += count;
        if (captureWritten_ >= capture_.getNumSamples()) { capturing_ = false; captureReady_ = true; }
    }
}

bool RuntimeMixer::StartCapture(float seconds)
{
    if (!(seconds > 0.0f)) return false;
    std::lock_guard lock(mutex_);
    captureSeconds_ = std::min(seconds, 30.0f);
    captureRate_ = 0.0;   // sized by the first block, at the device's rate
    captureWritten_ = 0;
    captureReady_ = false;
    capturing_ = true;
    return true;
}

bool RuntimeMixer::TakeCapture(juce::AudioBuffer<float>& audio, double& sampleRate)
{
    std::lock_guard lock(mutex_);
    if (!captureReady_) return false;
    audio = std::move(capture_);
    capture_ = {};
    sampleRate = captureRate_;
    captureReady_ = false;
    return true;
}

bool RuntimeMixer::Capturing() const
{
    std::lock_guard lock(mutex_);
    return capturing_;
}
} // namespace ce::audio
