#include "Audio/RuntimeMixer.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <thread>

using ce::audio::Bus;
using ce::audio::RuntimeMixer;

static void Expect(bool condition, const char* message)
{
    if (!condition) { std::fprintf(stderr, "RuntimeAudioSmoke failure: %s\n", message); std::exit(1); }
}

// A one-second 440 Hz tone as a real WAV file in memory, so the decoder is exercised too.
static juce::MemoryBlock Tone(double rate, int channels, float level, double seconds = 1.0)
{
    juce::AudioBuffer<float> buffer(channels, static_cast<int>(rate * seconds));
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

    // Effects (Engine Step 5): filters, occlusion, fades, Doppler, reverb, streaming, capture.
    mixer.StopAll();
    mixer.SetListener(0, 0, 0, 0, 0, -1);
    const auto dry = mixer.Play("tone", 0, 0, -2);
    const auto muffled = mixer.Play("tone", 0, 0, -2);
    const auto occluded = mixer.Play("tone", 0, 0, -2);
    Expect(mixer.Set(muffled, "lowpass", 100) && mixer.Set(occluded, "occlusion", 1), "filters and occlusion are settings");
    Expect(!mixer.Set(dry, "lowpass", std::nan("")), "a filter refuses a non-number");
    mixer.Release();
    Pump(mixer, 60, block);
    float dl = 0, dr = 0, ml = 0, mr = 0, ol = 0, orr = 0;
    mixer.VoiceLevels(dry, dl, dr); mixer.VoiceLevels(muffled, ml, mr); mixer.VoiceLevels(occluded, ol, orr);
    Expect(ml < dl * 0.4f, "a 100 Hz low-pass takes most of a 440 Hz tone away");
    Expect(ol < dl * 0.3f, "an occluded voice is quieter and muffled");
    Expect(mixer.Set(dry, "fade_out", 0.1), "a voice fades out");
    Pump(mixer, 20, block);
    Expect(!mixer.VoiceLevels(dry, dl, dr), "a faded-out voice stops");
    const auto rising = mixer.Play("tone", 0, 0, -2);
    mixer.Set(rising, "fade_in", 0.5);
    mixer.Release();
    Pump(mixer, 2, block);
    float il = 0, ir = 0;
    mixer.VoiceLevels(rising, il, ir);
    Pump(mixer, 60, block);
    float jl = 0, jr = 0;
    mixer.VoiceLevels(rising, jl, jr);
    Expect(il < jl * 0.3f, "a fade-in starts quiet and rises");

    // Doppler from measured movement: a voice closing at ~50 m/s is pitched up, one leaving is pitched down.
    mixer.StopAll();
    const auto closing = mixer.Play("tone", 0, 0, -20);
    const auto leaving = mixer.Play("tone", 0, 0, -20);
    mixer.Release();
    for (int step = 1; step <= 6; ++step) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        mixer.Move(closing, 0, 0, -20.0f + static_cast<float>(step));
        mixer.Move(leaving, 0, 0, -20.0f - static_cast<float>(step));
        Pump(mixer, 2, block);
    }
    float closingPitch = 1, leavingPitch = 1;
    for (const auto& v : mixer.Voices()) { if (v.handle == closing) closingPitch = v.doppler; if (v.handle == leaving) leavingPitch = v.doppler; }
    Expect(closingPitch > 1.05f && leavingPitch < 0.95f, "Doppler raises an approaching voice and lowers a receding one");

    // Reverb: a short sound leaves a tail after it ends.
    mixer.StopAll();
    mixer.SetReverb(0.85f, 0.3f, 0.6f, 1.0f);
    juce::AudioBuffer<float> clickBuffer(1, 4410);
    for (int i = 0; i < 4410; ++i) clickBuffer.setSample(0, i, 0.8f * std::sin(0.06f * static_cast<float>(i)));
    juce::MemoryBlock click;
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(new juce::MemoryOutputStream(click, false), 44100.0, 1, 16, {}, 0));
        writer->writeFromAudioSampleBuffer(clickBuffer, 0, 4410);
    }
    Expect(mixer.LoadClip("click", click.getData(), click.getSize()), "a short clip decodes");
    mixer.Play("click", 0, 0, -3);
    mixer.Release();
    Pump(mixer, 15, block);   // 0.15 s: the 0.1 s click is over
    Expect(mixer.VoiceCount() == 0, "the click has ended");
    Pump(mixer, 2, block);
    Expect(mixer.LastPeak() > 0.001f, "the reverb tail rings on after the sound ends");
    mixer.SetReverb(0, 0, 0, 1);

    // Streaming: a 25 s clip is kept encoded and decoded as it plays.
    const auto longTone = Tone(44100.0, 1, 0.5f, 25.0);
    Expect(mixer.LoadClip("music", longTone.getData(), longTone.getSize()), "a long clip loads");
    Expect(mixer.IsStreamed("music") && !mixer.IsStreamed("tone"), "long clips stream, short ones are decoded");
    const auto song = mixer.Play("music", 0, 0, 0);
    Expect(song > 0 && mixer.Set(song, "spatial", 0) && mixer.Set(song, "bus", 1), "a streamed voice plays");
    mixer.Release();
    float sl = 0, sr = 0;
    for (int i = 0; i < 30; ++i) { Pump(mixer, 1, block); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
    Expect(mixer.VoiceLevels(song, sl, sr) && sl > 0.1f, "the streamed voice is heard");

    // Capture: the next tenth of a second of the mix.
    Expect(mixer.StartCapture(0.1f), "a capture starts");
    Pump(mixer, 12, block);
    juce::AudioBuffer<float> captured;
    double capturedRate = 0;
    Expect(mixer.TakeCapture(captured, capturedRate) && captured.getNumSamples() == 4800 && capturedRate == 48000.0, "the capture holds 0.1 s");
    Expect(captured.getMagnitude(0, captured.getNumSamples()) > 0.1f, "the capture recorded the music");
    mixer.StopAll();

    std::printf("RuntimeAudioSmoke ok\n");
    return 0;
}
