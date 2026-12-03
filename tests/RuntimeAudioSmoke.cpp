#include "Audio/RuntimeMixer.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>

using ce::audio::Bus;
using ce::audio::RuntimeMixer;

static void Expect(bool condition, const char* message)
{
    if (!condition) { std::fprintf(stderr, "RuntimeAudioSmoke failure: %s\n", message); std::exit(1); }
}

// A one-second 440 Hz tone as a real WAV file in memory, so the decoder is exercised too.
static juce::MemoryBlock Tone(double rate, int channels, float level)
{
    juce::AudioBuffer<float> buffer(channels, static_cast<int>(rate));
    for (int c = 0; c < channels; ++c)
        for (int i = 0; i < buffer.getNumSamples(); ++i)
            buffer.setSample(c, i, level * std::sin(2.0f * juce::MathConstants<float>::pi * 440.0f * static_cast<float>(i) / static_cast<float>(rate)));
    juce::MemoryBlock block;
    juce::WavAudioFormat wav;
    {
        std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(new juce::MemoryOutputStream(block, false), rate, static_cast<unsigned>(channels), 16, {}, 0));
        Expect(writer != nullptr, "a wav writer is available");
        writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples());
        writer->flush();
    }
    return block;
}

static void Pump(RuntimeMixer& mixer, int blocks, juce::AudioBuffer<float>& block)
{
    for (int i = 0; i < blocks; ++i) { block.clear(); mixer.Render(block, block.getNumSamples(), 48000.0); }
}

int main()
{
    RuntimeMixer mixer;
    const auto tone = Tone(44100.0, 1, 0.8f);
    Expect(mixer.LoadClip("tone", tone.getData(), tone.getSize()), "a wav clip decodes");
    Expect(!mixer.LoadClip("junk", "not audio at all", 16), "junk is refused");
    Expect(mixer.Play("missing", 0, 0, 0) == -1, "an unknown clip has no voice");

    juce::AudioBuffer<float> block(2, 480);
    mixer.SetListener(0, 0, 0, 0, 0, -1); // facing -Z, so +X is on the right

    const auto right = mixer.Play("tone", 4, 0, 0);
    Expect(right > 0, "a voice is created");
    block.clear();
    mixer.Render(block, 480, 48000.0);
    Expect(mixer.LastPeak() == 0.0f, "a held voice is not heard until released");
    mixer.Release();
    Pump(mixer, 2, block);
    float l = 0, r = 0;
    Expect(mixer.VoiceLevels(right, l, r), "the voice is playing");
    Expect(r > l * 3.0f && r > 0.01f, "a source on the right is louder in the right ear");

    const auto left = mixer.Play("tone", -4, 0, 0);
    mixer.Release();
    Pump(mixer, 2, block);
    Expect(mixer.VoiceLevels(left, l, r) && l > r * 3.0f, "a source on the left is louder in the left ear");

    // Distance: the same source four times further away is quieter, and beyond the maximum it is silent.
    const auto near = mixer.Play("tone", 0, 0, -2);
    const auto far = mixer.Play("tone", 0, 0, -8);
    const auto gone = mixer.Play("tone", 0, 0, -100);
    mixer.Release();
    Pump(mixer, 2, block);
    float nl = 0, nr = 0, fl = 0, fr = 0, gl = 0, gr = 0;
    Expect(mixer.VoiceLevels(near, nl, nr) && mixer.VoiceLevels(far, fl, fr) && mixer.VoiceLevels(gone, gl, gr), "voices exist");
    Expect(nl > fl * 2.0f, "a distant source is quieter");
    Expect(gl == 0.0f && gr == 0.0f, "past the maximum distance a source is silent");

    // Turning the listener to face +X swaps the sides.
    mixer.StopAll();
    const auto swapped = mixer.Play("tone", 4, 0, 0);
    mixer.Release();
    mixer.SetListener(0, 0, 0, 1, 0, 0); // facing +X: a source on +X is now ahead, so centred
    Pump(mixer, 3, block);
    Expect(mixer.VoiceLevels(swapped, l, r) && std::fabs(l - r) < 0.2f * std::max(l, r), "a source straight ahead is centred");

    // Buses and master gain.
    mixer.StopAll();
    mixer.SetListener(0, 0, 0, 0, 0, -1);
    const auto music = mixer.Play("tone", 0, 0, 0);
    Expect(mixer.Set(music, "spatial", 0) && mixer.Set(music, "bus", 1) && mixer.Set(music, "loop", 1), "a voice can be configured");
    Expect(!mixer.Set(music, "bogus", 1) && !mixer.Set(music, "bus", 9), "unknown settings are refused");
    mixer.Release();
    Pump(mixer, 2, block);
    mixer.VoiceLevels(music, l, r);
    const float full = std::max(l, r);
    mixer.SetBusGain(Bus::music, 0.25f);
    Pump(mixer, 3, block);
    mixer.VoiceLevels(music, l, r);
    Expect(std::max(l, r) < full * 0.4f, "the music bus turns the voice down");
    mixer.SetBusGain(Bus::music, 1.0f);
    mixer.SetMasterGain(0.0f);
    Pump(mixer, 3, block);
    Expect(mixer.LastPeak() == 0.0f, "master gain of zero is silence");
    mixer.SetMasterGain(1.0f);

    // A looping voice lives on; a one-shot ends and is removed.
    Pump(mixer, 400, block); // ~4 s of audio against a 1 s clip
    Expect(mixer.VoiceCount() == 1, "the loop is still playing");
    mixer.StopAll();
    const auto shot = mixer.Play("tone", 0, 0, -1);
    mixer.Release();
    Pump(mixer, 150, block); // ~1.5 s
    float a = 0, b = 0;
    Expect(!mixer.VoiceLevels(shot, a, b) && mixer.VoiceCount() == 0, "a one-shot ends and frees its voice");

    // Stereo clips, pitch, and the voice limit.
    const auto stereo = Tone(22050.0, 2, 0.5f);
    Expect(mixer.LoadClip("stereo", stereo.getData(), stereo.getSize()), "a stereo clip at another rate decodes");
    const auto pitched = mixer.Play("stereo", 0, 0, 0);
    mixer.Set(pitched, "spatial", 0);
    mixer.Set(pitched, "pitch", 2.0);
    mixer.Release();
    Pump(mixer, 60, block); // 0.6 s at double speed: 22050 Hz clip of 1 s is done after 0.5 s
    Expect(mixer.VoiceCount() == 0, "a pitched-up voice finishes sooner");
    for (int i = 0; i < 100; ++i) mixer.Play("tone", static_cast<float>(i), 0, 0);
    Expect(mixer.VoiceCount() <= RuntimeMixer::maximumVoices, "the voice count is capped");

    std::printf("RuntimeAudioSmoke ok\n");
    return 0;
}
