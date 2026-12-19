#include "Runtime/LoadingScreen.h"

#if JUCE_WINDOWS
extern "C" __declspec(dllimport) int __stdcall PeekMessageW(void* message, void* window, unsigned min, unsigned max, unsigned remove);
#endif

namespace ce::runtime
{
namespace
{
juce::Colour ParseColour(const juce::String& hex, juce::Colour fallback)
{
    const auto clean = hex.trim().trimCharactersAtStart("#");
    if (clean.length() != 6 && clean.length() != 8) return fallback;
    if (!clean.containsOnly("0123456789abcdefABCDEF")) return fallback;
    return juce::Colour::fromString(clean.length() == 6 ? "ff" + clean : clean);
}
} // namespace

LoadingScreen::LoadingScreen()
{
    setOpaque(true);
    setInterceptsMouseClicks(false, false);
}

LoadingScreen::~LoadingScreen() { stopTimer(); }

juce::Image LoadingScreen::Decode(const Resolver& resolver, const juce::String& reference, juce::String& problem)
{
    if (reference.isEmpty()) return {};
    juce::MemoryBlock data;
    if (!resolver || !resolver(reference, data) || data.isEmpty()) {
        problem = "Loading screen image '" + reference + "' could not be read.";
        return {};
    }
    // Decoded by content, not by the file name's extension.
    auto image = juce::ImageFileFormat::loadFrom(data.getData(), data.getSize());
    if (!image.isValid()) problem = "Loading screen image '" + reference + "' is not a readable image.";
    return image;
}

void LoadingScreen::configure(const LoadingScreenSettings& settings, const Resolver& resolver)
{
    settings_ = settings;
    juce::String problem;
    background_ = Decode(resolver, settings.background, problem);
    if (problem.isNotEmpty()) { juce::Logger::writeToLog(problem); problem.clear(); }
    logo_ = Decode(resolver, settings.logo, problem);
    if (problem.isNotEmpty()) juce::Logger::writeToLog(problem);
    status_ = settings.status.isNotEmpty() ? settings.status : juce::String("Loading...");
    startTimerHz(30);
    repaint();
}

void LoadingScreen::setStatus(const juce::String& text)
{
    status_ = text;
    repaint();
}

void LoadingScreen::setProgress(float fraction)
{
    target_ = fraction < 0.0f ? -1.0f : juce::jlimit(0.0f, 1.0f, fraction);
    if (target_ >= 0.0f && shown_ > target_) shown_ = target_;
    repaint();
}

void LoadingScreen::present()
{
    // A step that blocks the message thread cannot wait for the timer's ease: show the true value.
    if (target_ >= 0.0f) shown_ = target_;
#if JUCE_WINDOWS
    // Looking at the message queue (without taking anything from it) is what tells Windows this thread is alive, so a
    // long synchronous load between two reports does not turn the window grey and "Not Responding" as quickly.
    alignas(8) char message[64];
    PeekMessageW(message, nullptr, 0, 0, 0 /* PM_NOREMOVE */);
#endif
    if (!isShowing()) return;
    repaint();
    if (auto* peer = getPeer(); peer != nullptr) peer->performAnyPendingRepaintsNow();
}

juce::Rectangle<float> LoadingScreen::FitRectangle(juce::Rectangle<float> window, int imageWidth, int imageHeight, bool cover)
{
    if (imageWidth <= 0 || imageHeight <= 0 || window.isEmpty()) return {};
    const float scaleX = window.getWidth() / static_cast<float>(imageWidth);
    const float scaleY = window.getHeight() / static_cast<float>(imageHeight);
    const float scale = cover ? juce::jmax(scaleX, scaleY) : juce::jmin(scaleX, scaleY);   // one scale for both axes
    const float w = static_cast<float>(imageWidth) * scale, h = static_cast<float>(imageHeight) * scale;
    return { window.getCentreX() - w * 0.5f, window.getCentreY() - h * 0.5f, w, h };
}

void LoadingScreen::timerCallback()
{
    phase_ += 1.0 / 30.0;
    if (target_ >= 0.0f) shown_ += (target_ - shown_) * 0.25f;   // ease towards the reported value
    repaint();
}

void LoadingScreen::paint(juce::Graphics& g)
{
    const auto backdrop = ParseColour(settings_.backdropColour, juce::Colour(0xff0b0e12));
    const auto accent = ParseColour(settings_.accentColour, juce::Colour(0xfff2b84b));
    const auto textColour = ParseColour(settings_.textColour, juce::Colour(0xfff4efe6));
    const auto window = getLocalBounds().toFloat();
    g.fillAll(backdrop);

    juce::Rectangle<float> art = window;
    if (background_.isValid()) {
        art = FitRectangle(window, background_.getWidth(), background_.getHeight(), settings_.fit == "cover");
        g.setImageResamplingQuality(juce::Graphics::highResamplingQuality);
        g.setOpacity(1.0f);
        g.drawImage(background_, art);   // art has the image's own aspect ratio, so this is a uniform scale
    }
    const auto visible = art.getIntersection(window);

    // Darken the lower part of the artwork so the status text and bar read on any picture.
    g.setGradientFill(juce::ColourGradient(juce::Colours::transparentBlack, 0.0f, window.getBottom() - window.getHeight() * 0.34f,
                                           backdrop.withAlpha(0.88f), 0.0f, window.getBottom(), false));
    g.fillRect(window.withTrimmedTop(window.getHeight() * 0.66f));

    // Logo: the image if the game gave one, otherwise the title as a wordmark.
    const float logoTop = visible.getY() + visible.getHeight() * settings_.logoTop;
    if (logo_.isValid()) {
        const float w = juce::jmin(visible.getWidth() * settings_.logoWidth, static_cast<float>(logo_.getWidth()) * 2.0f);
        const float h = w * static_cast<float>(logo_.getHeight()) / static_cast<float>(logo_.getWidth());
        g.drawImage(logo_, juce::Rectangle<float>(window.getCentreX() - w * 0.5f, logoTop, w, h));
    } else if (settings_.title.isNotEmpty()) {
        const float size = juce::jlimit(18.0f, 96.0f, visible.getWidth() * 0.055f);
        juce::Font font(juce::FontOptions(size, juce::Font::bold));
        font.setExtraKerningFactor(0.18f);
        g.setFont(font);
        const auto area = juce::Rectangle<float>(visible.getX(), logoTop, visible.getWidth(), size * 1.4f).toNearestInt();
        g.setColour(juce::Colours::black.withAlpha(0.55f));
        g.drawText(settings_.title.toUpperCase(), area.translated(2, 3), juce::Justification::centred, true);
        g.setColour(textColour);
        g.drawText(settings_.title.toUpperCase(), area, juce::Justification::centred, true);
    }

    // Status line and progress bar, centred near the bottom of the window.
    const float barWidth = juce::jlimit(240.0f, 760.0f, window.getWidth() * 0.5f);
    const float barHeight = juce::jlimit(8.0f, 14.0f, window.getHeight() * 0.014f);
    const float barX = window.getCentreX() - barWidth * 0.5f;
    const float barY = window.getBottom() - juce::jmax(48.0f, window.getHeight() * 0.09f);
    const float textSize = juce::jlimit(14.0f, 24.0f, window.getHeight() * 0.026f);
    g.setFont(juce::Font(juce::FontOptions(textSize)));
    g.setColour(textColour);
    const bool measurable = target_ >= 0.0f;
    const auto statusArea = juce::Rectangle<float>(barX, barY - textSize * 1.9f, barWidth, textSize * 1.5f).toNearestInt();
    g.drawText(status_, statusArea, juce::Justification::centredLeft, true);
    if (settings_.showProgress && settings_.showPercent && measurable)
        g.drawText(juce::String(juce::roundToInt(shown_ * 100.0f)) + "%", statusArea, juce::Justification::centredRight, false);

    if (settings_.showProgress) {
        const auto track = juce::Rectangle<float>(barX, barY, barWidth, barHeight);
        g.setColour(juce::Colours::black.withAlpha(0.55f));
        g.fillRoundedRectangle(track.expanded(2.0f), barHeight * 0.5f + 2.0f);
        g.setColour(textColour.withAlpha(0.16f));
        g.fillRoundedRectangle(track, barHeight * 0.5f);
        juce::Rectangle<float> fill;
        if (measurable) {
            fill = track.withWidth(juce::jmax(barHeight, track.getWidth() * shown_));
        } else {
            const float segment = track.getWidth() * 0.28f;
            const float travel = track.getWidth() - segment;
            const float t = static_cast<float>(std::fmod(phase_ * 0.9, 2.0));
            fill = { track.getX() + travel * (t < 1.0f ? t : 2.0f - t), track.getY(), segment, track.getHeight() };
        }
        g.setGradientFill(juce::ColourGradient(accent.brighter(0.35f), fill.getX(), 0.0f, accent.darker(0.25f), fill.getRight(), 0.0f, false));
        g.fillRoundedRectangle(fill, barHeight * 0.5f);
        g.setColour(juce::Colours::white.withAlpha(0.28f));
        g.fillRoundedRectangle(fill.withHeight(barHeight * 0.45f).reduced(barHeight * 0.3f, 0.0f), barHeight * 0.25f);
    }
}
} // namespace ce::runtime
