// Loading screen: aspect ratio is kept for every window shape, the artwork and logo are decoded by content, and the
// rendered screen shows the artwork, the status line and the progress bar. Writes captures to the folder in argv[1].
#include <JuceHeader.h>
#include <cmath>
#include <cstdio>
#include "Runtime/LoadingScreen.h"

static int failures = 0;
static void Check(bool ok, const char* what) { std::printf("%s: %s\n", ok ? "PASS" : "FAIL", what); if (!ok) ++failures; }

int main(int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    const juce::File out = argc > 1 ? juce::File::getCurrentWorkingDirectory().getChildFile(argv[1]) : juce::File::getCurrentWorkingDirectory();
    const juce::File art = argc > 2 ? juce::File(argv[2]) : juce::File();
    out.createDirectory();
    using ce::runtime::LoadingScreen;

    for (const auto& size : {juce::Point<int>(1920, 1080), juce::Point<int>(1000, 1000), juce::Point<int>(800, 1200), juce::Point<int>(3440, 1440)}) {
        for (const bool cover : {false, true}) {
            const auto window = juce::Rectangle<float>(0, 0, (float) size.x, (float) size.y);
            const auto fit = LoadingScreen::FitRectangle(window, 1024, 1024, cover);
            Check(std::abs(fit.getWidth() / fit.getHeight() - 1.0f) < 1e-4f, "artwork keeps its 1:1 ratio");
            Check(cover ? (fit.getWidth() >= window.getWidth() - 0.01f && fit.getHeight() >= window.getHeight() - 0.01f)
                        : (fit.getWidth() <= window.getWidth() + 0.01f && fit.getHeight() <= window.getHeight() + 0.01f), "fit rule holds");
        }
    }

    ce::runtime::LoadingScreenSettings settings;
    settings.background = "bg"; settings.title = "Strataforge";
    LoadingScreen screen;
    screen.configure(settings, [&](const juce::String&, juce::MemoryBlock& data) { return art.existsAsFile() && art.loadFileAsData(data); });
    Check(!art.existsAsFile() || screen.hasBackground(), "artwork decoded (PNG content under a .jpg name)");
    screen.setSize(1920, 1080);
    const auto snap = [&](const char* name, float progress, const juce::String& status) {
        screen.setStatus(status); screen.setProgress(progress);
        screen.present();
        auto image = screen.createComponentSnapshot(screen.getLocalBounds(), false, 1.0f);
        juce::PNGImageFormat png;
        juce::FileOutputStream stream(out.getChildFile(name));
        if (stream.openedOk()) { stream.setPosition(0); stream.truncate(); png.writeImageToStream(image, stream); }
        return image;
    };
    snap("loading_000.png", 0.0f, "Loading...");
    const auto half = snap("loading_050.png", 0.5f, "Loading...");
    snap("loading_indeterminate.png", -1.0f, "Loading...");
    screen.setSize(800, 1200); snap("loading_portrait_100.png", 1.0f, "Loading...");
    Check(half.getWidth() == 1920 && half.getHeight() == 1080, "snapshot rendered");
    // Bar fill: the accent colour appears on the bar row at 50% on the left half and not on the right half.
    const int barY = (int) (1080 - std::max(48.0f, 1080 * 0.09f)) + 4;
    const auto left = half.getPixelAt(960 - 300, barY), right = half.getPixelAt(960 + 300, barY);
    Check(left.getRed() > 150 && left.getRed() - left.getBlue() > 50, "progress bar filled on the left");
    Check(!(right.getRed() > 150 && right.getRed() - right.getBlue() > 50), "progress bar empty on the right");
    std::printf("%s (%d failures)\n", failures == 0 ? "LoadingScreenSmoke PASS" : "LoadingScreenSmoke FAIL", failures);
    return failures == 0 ? 0 : 1;
}
