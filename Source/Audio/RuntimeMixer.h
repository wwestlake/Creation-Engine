#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <juce_audio_basics/juce_audio_basics.h>

namespace ce::audio
{
// The game's runtime audio mixer (Order 005, Phase 6). It owns no device: it turns the clips a game plays into stereo blocks, so it
// runs the same way under a speaker, a headset, a test, or a server-less probe. Voices are positioned in the world and heard from
// a listener (the player's camera); each belongs to a bus (sfx, music, ambient, ui) that the game can turn up or down. This is the
// game runtime's audio, separate from the editor's import-preview player.
enum class Bus : int { sfx = 0, music = 1, ambient = 2, ui = 3 };

class RuntimeMixer final
{
public:
    static constexpr int busCount = 4;
    static constexpr std::size_t maximumVoices = 64;
    static constexpr std::size_t maximumClips = 256;

    // Decodes a clip (any registered format) from memory. False when it is not audio or is too long to hold (about 5 minutes).
    bool LoadClip(const std::string& name, const void* data, std::size_t size);
    bool HasClip(const std::string& name) const;

    void SetListener(float x, float y, float z, float forwardX, float forwardY, float forwardZ);
    void SetMasterGain(float gain);
    void SetBusGain(Bus bus, float gain);

    // A voice is created held, so a plugin can configure it before it is heard; Release() (once per frame) lets it play. Returns a
    // handle, or -1 if the clip is unknown. At the voice limit the quietest voice is stolen.
    std::int64_t Play(const std::string& clip, float x, float y, float z);
    bool Stop(std::int64_t handle);
    bool Move(std::int64_t handle, float x, float y, float z);
    // keys: gain, pitch (0.25..4), loop (0/1), spatial (0/1), min_distance, max_distance, bus (0..3)
    bool Set(std::int64_t handle, const std::string& key, double value);
    void Release();
    void StopAll();

    // Adds the next `frames` of the mix into `output` (2 channels, which the caller has cleared) at `sampleRate`.
    void Render(juce::AudioBuffer<float>& output, int frames, double sampleRate);

    [[nodiscard]] std::size_t VoiceCount() const;
    [[nodiscard]] float LastPeak() const { return lastPeak_; }
    // The last block's left/right level of one voice (for tests and diagnostics); false if it is not playing.
    bool VoiceLevels(std::int64_t handle, float& left, float& right) const;

private:
    struct Clip
    {
        std::shared_ptr<juce::AudioBuffer<float>> samples;
        double sampleRate = 44100.0;
    };
    struct Voice
    {
        std::int64_t handle = 0;
        std::shared_ptr<juce::AudioBuffer<float>> samples;
        double clipRate = 44100.0;
        double position = 0.0;
        float x = 0, y = 0, z = 0;
        float gain = 1.0f, pitch = 1.0f;
        float minDistance = 1.0f, maxDistance = 60.0f;
        bool loop = false, spatial = true, held = true;
        Bus bus = Bus::sfx;
        float lastLeft = 0, lastRight = 0, levelLeft = 0, levelRight = 0;
        bool started = false;
    };
    mutable std::mutex mutex_;
    std::unordered_map<std::string, Clip> clips_;
    std::vector<Voice> voices_;
    std::int64_t nextHandle_ = 1;
    float listener_[3]{}, forward_[3]{0, 0, -1};
    float master_ = 1.0f, bus_[busCount]{1, 1, 1, 1};
    float lastPeak_ = 0.0f;
};
} // namespace ce::audio
