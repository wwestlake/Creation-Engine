#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <juce_audio_basics/juce_audio_basics.h>

namespace juce { class AudioFormatReaderSource; class TimeSliceThread; }

namespace ce::audio
{
// The game's runtime audio mixer (Order 005, Phase 6; effects in Engine Step 5). It owns no device: it turns the clips a game
// plays into stereo blocks, so it runs the same way under a speaker, a headset, a test, or a server-less probe. Voices are
// positioned in the world and heard from a listener (the player's camera); each belongs to a bus (sfx, music, ambient, ui) that
// the game can turn up or down. This is the game runtime's audio, separate from the editor's import-preview player.
//
// Per voice: low-pass and high-pass filters, occlusion (a muffled, quieter voice behind walls), Doppler (pitch from the closing
// speed of voice and listener, measured from their movement), a send to the reverb of the listener's space, and fades. A clip
// loaded for streaming (music, long ambience) is kept encoded and decoded as it plays, on a background thread.
enum class Bus : int { sfx = 0, music = 1, ambient = 2, ui = 3 };

class RuntimeMixer final
{
public:
    static constexpr int busCount = 4;
    static constexpr std::size_t maximumVoices = 64;
    static constexpr std::size_t maximumStreamingVoices = 4;
    static constexpr std::size_t maximumClips = 256;
    static constexpr float speedOfSound = 343.0f;

    RuntimeMixer();
    ~RuntimeMixer();
    RuntimeMixer(const RuntimeMixer&) = delete;
    RuntimeMixer& operator=(const RuntimeMixer&) = delete;

    // Decodes a clip (any registered format) from memory. False when it is not audio or is too long to hold (about 5 minutes).
    // With `stream` the clip is kept encoded and decoded while it plays (no length limit beyond the 128 MB file).
    bool LoadClip(const std::string& name, const void* data, std::size_t size, bool stream = false);
    bool HasClip(const std::string& name) const;
    [[nodiscard]] bool IsStreamed(const std::string& name) const;

    void SetListener(float x, float y, float z, float forwardX, float forwardY, float forwardZ);
    void SetMasterGain(float gain);
    void SetBusGain(Bus bus, float gain);

    // The reverb of the listener's space (a ReverbZone): room size and damping 0..1, wet level 0..1 (0 = dry), stereo width.
    // Changes glide. SetReverb(0, 0, 0, 1) turns it off.
    void SetReverb(float roomSize, float damping, float wet, float width);

    // A voice is created held, so a plugin can configure it before it is heard; Release() (once per frame) lets it play. Returns a
    // handle, or -1 if the clip is unknown (or a fifth streamed voice is asked for). At the voice limit the quietest voice is stolen.
    std::int64_t Play(const std::string& clip, float x, float y, float z);
    bool Stop(std::int64_t handle);
    bool Move(std::int64_t handle, float x, float y, float z);
    // keys: gain, pitch (0.25..4), loop (0/1), spatial (0/1), min_distance, max_distance, bus (0..3),
    // lowpass (Hz, 20..20000; 20000 = off), highpass (Hz, 10..10000; 10 = off), occlusion (0..1), doppler (0..4; 0 = off),
    // reverb (send 0..1), fade_in (seconds: starts silent and rises to its gain), fade_out (seconds, then the voice stops),
    // fade_to (target gain over 1 s; combine with fade_seconds for another length), fade_seconds.
    bool Set(std::int64_t handle, const std::string& key, double value);
    // The engine's own occlusion of a voice by audio zones (walls between it and the listener): a gain and a low-pass cutoff,
    // applied on top of what the game sets. Glides.
    bool SetZone(std::int64_t handle, float gain, float lowpassHz);
    void Release();
    void StopAll();
    // Fades every voice of a bus out over `seconds` and stops it (music crossfades: fade the old track, start the new one).
    void FadeOutBus(Bus bus, float seconds);

    // The device's rate, so streamed voices are prepared for it before the first block.
    void SetDeviceRate(double sampleRate);

    // Adds the next `frames` of the mix into `output` (2 channels, which the caller has cleared) at `sampleRate`.
    void Render(juce::AudioBuffer<float>& output, int frames, double sampleRate);

    // Records the next `seconds` of the mix (up to 30). TakeCapture() hands it over once it is complete (false until then).
    bool StartCapture(float seconds);
    bool TakeCapture(juce::AudioBuffer<float>& audio, double& sampleRate);
    [[nodiscard]] bool Capturing() const;

    [[nodiscard]] std::size_t VoiceCount() const;
    [[nodiscard]] float LastPeak() const { return lastPeak_; }
    // The last block's left/right level of one voice (for tests and diagnostics); false if it is not playing.
    bool VoiceLevels(std::int64_t handle, float& left, float& right) const;

    struct VoiceInfo
    {
        std::int64_t handle = 0;
        std::string clip;
        float x = 0, y = 0, z = 0;
        float gain = 1, level = 0, occlusion = 0, doppler = 1, lowpass = 20000, highpass = 10, reverb = 0, fade = 1;
        bool spatial = true, loop = false, streamed = false, held = false;
        int bus = 0;
    };
    [[nodiscard]] std::vector<VoiceInfo> Voices() const;
    struct ReverbInfo { float roomSize = 0, damping = 0, wet = 0, width = 1; };
    [[nodiscard]] ReverbInfo Reverb() const;

private:
    struct Clip
    {
        std::shared_ptr<juce::AudioBuffer<float>> samples;     // decoded clips
        std::shared_ptr<juce::MemoryBlock> encoded;            // streamed clips
        double sampleRate = 44100.0;
    };
    struct Stream;   // a streamed voice's decoder chain (reader, background buffer, resampler)
    struct Biquad    // one stereo second-order filter section (RBJ cookbook)
    {
        float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
        float l1 = 0, l2 = 0, r1 = 0, r2 = 0;
        void Design(bool lowPass, double sampleRate, double frequency);
        void Reset() { l1 = l2 = r1 = r2 = 0; }
        void Process(float& left, float& right);
    };
    struct Voice
    {
        std::int64_t handle = 0;
        std::string clip;
        std::shared_ptr<juce::AudioBuffer<float>> samples;
        std::unique_ptr<Stream> stream;
        double clipRate = 44100.0;
        double position = 0.0;
        float x = 0, y = 0, z = 0;
        float vx = 0, vy = 0, vz = 0;      // measured velocity (m/s), from Move()
        float sx = 0, sy = 0, sz = 0;      // the position at the last velocity sample
        double sampledAt = 0.0;            // when it was taken (seconds)
        float gain = 1.0f, pitch = 1.0f;
        float minDistance = 1.0f, maxDistance = 60.0f;
        bool loop = false, spatial = true, held = true;
        Bus bus = Bus::sfx;
        float lowpass = 20000.0f, highpass = 10.0f;
        float occlusionTarget = 0.0f, occlusion = 0.0f;
        float dopplerScale = 1.0f, doppler = 1.0f;
        float reverbSend = -1.0f;          // < 0: the default (spatial sfx and ambient voices send, others do not)
        float fade = 1.0f, fadeTarget = 1.0f, fadeRate = 0.0f;   // per second
        float fadeSeconds = 1.0f;
        bool stopAfterFade = false;
        float zoneGain = 1.0f, zoneLowpass = 20000.0f;
        float appliedLowpass = 0.0f, appliedHighpass = 0.0f;
        bool lowActive = false, highActive = false;
        Biquad low, high;
        float lastLeft = 0, lastRight = 0, lastSend = 0, levelLeft = 0, levelRight = 0;
        bool started = false;
    };
    static double Now();
    static bool Finished(const Voice& voice);
    static void Sample(float* velocity, float* sample, double& sampledAt, const float* position);
    void RenderVoice(Voice& voice, int frames, double sampleRate, float* outLeft, float* outRight, float* sendLeft, float* sendRight);

    mutable std::mutex mutex_;
    std::unordered_map<std::string, Clip> clips_;
    std::vector<Voice> voices_;
    std::int64_t nextHandle_ = 1;
    float listener_[3]{}, forward_[3]{0, 0, -1};
    float listenerVelocity_[3]{};
    float listenerSample_[3]{};
    double listenerSampledAt_ = 0.0;
    float master_ = 1.0f, bus_[busCount]{1, 1, 1, 1};
    float lastPeak_ = 0.0f;
    double deviceRate_ = 48000.0;
    juce::Reverb reverb_;
    ReverbInfo reverbSettings_;
    double reverbRate_ = 0.0;
    juce::AudioBuffer<float> voiceScratch_, sendScratch_;
    std::unique_ptr<juce::TimeSliceThread> streamThread_;
    juce::AudioBuffer<float> capture_;
    int captureWritten_ = 0;
    double captureRate_ = 0.0;
    bool capturing_ = false, captureReady_ = false;
    float captureSeconds_ = 0.0f;
};
} // namespace ce::audio
